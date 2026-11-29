#include "cameraview.h"
#include <QDateTime>
#include <QPainter>
#include <QDebug>
#include <cstring>

static int calcNextPullIntervalMs(int streak)
{
    if (streak <= 2)  return 0;
    if (streak <= 8)  return 2;
    if (streak <= 20) return 8;
    if (streak <= 60) return 16;
    return 33;
}

static void applyOverlayInto(QImage& dst, const QImage& src, const QString& topText)
{
    if (dst.size() != src.size() || dst.format() != src.format())
        dst = QImage(src.size(), src.format());
    std::memcpy(dst.bits(), src.constBits(),
                static_cast<size_t>(src.sizeInBytes()));

    // 无需 detach()：dst 是独立三缓冲槽，src 是帧池，两者不共享像素数据。
    // 显式 detach() 在 setImage 深拷贝后反而触发多余的写时复制分配。

    QPainter p(&dst);
    p.setRenderHint(QPainter::TextAntialiasing);
    // static：字体对象只构造一次，避免每帧在堆上分配 QFont/QFontMetrics
    static const QFont font("Arial", 20, QFont::Bold);
    static const QFontMetrics fm(font);
    p.setFont(font);
    const int pad = 6;
    const QString line = QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss")
                       + (topText.isEmpty() ? "" : "  " + topText);
    const int w = fm.horizontalAdvance(line) + pad * 2;
    const int h = fm.height() + pad * 2;
    const QRect bg((dst.width() - w) / 2, 6, w, h);
    p.fillRect(bg, Qt::black);
    p.setPen(Qt::white);
    p.drawText(bg, Qt::AlignCenter, line);
}

CameraView::CameraView(const QString& sn, QWidget* parentWidget, QObject* parent)
    : QObject(parent)
    , sn_(sn)
    , parentWidget_(parentWidget)
{
    // 创建视图
    view_ = new ZoomPanImageView(parentWidget);
    view_->setZoomRange(1.0, 3.0);
    view_->setDisplayCrop(290, 290);
    view_->hide(); // 初始隐藏，布局时显示

    // 创建录像器和线程
    recorder_ = new VideoRecorder;
    recThread_ = new QThread(this);
    recorder_->moveToThread(recThread_);
    recThread_->start();

    // 设置录像器的 SN（用于按 SN 分文件夹保存录像和截图）
    QMetaObject::invokeMethod(recorder_, "setSn", Qt::QueuedConnection, Q_ARG(QString, sn));

    // 创建拉帧定时器
    pullTimer_ = new QTimer(this);
    pullTimer_->setTimerType(Qt::PreciseTimer);
    pullTimer_->setSingleShot(true);
    connect(pullTimer_, &QTimer::timeout, this, &CameraView::onPullFrame);

    // 连接录像信号
    connect(recorder_, &VideoRecorder::recordingStarted, this, [this](const QString& path){
        isRecording_ = true;
        emit recordingStarted(path);
        // 不要在这里发送 logMessage，CameraManager 会转发 recordingStarted 信号
    });
    connect(recorder_, &VideoRecorder::recordingStopped, this, [this](const QString& path){
        isRecording_ = false;
        emit recordingStopped(path);
        // 不要在这里发送 logMessage，CameraManager 会转发 recordingStopped 信号
    });
    connect(recorder_, &VideoRecorder::recordingDurationUpdate, this, &CameraView::recordingDurationUpdate);
    connect(recorder_, &VideoRecorder::snapshotSaved, this, [this](const QString& path){
        emit snapshotSaved(path);
        // 不要在这里发送 logMessage，CameraManager 会转发 snapshotSaved 信号
    });
}

CameraView::~CameraView()
{
    qDebug() << "[CameraView] Destructor called for SN:" << sn_;

    // *** 关键修复：先断开所有信号连接，避免在析构时触发信号导致崩溃 ***
    QObject::disconnect(this, nullptr, nullptr, nullptr);
    qDebug() << "[CameraView] All signals disconnected, SN:" << sn_;

    // 1. 先停止录像(如果正在录像)
    if (isRecording_) {
        qDebug() << "[CameraView] Stopping recording before cleanup, SN:" << sn_;
        stopRecording();
        QThread::msleep(100);  // 给一点时间让停止操作完成
    }

    // 2. 断开RTSP连接(停止拉流) - 现在不会触发信号了
    if (viewer_) {
        qDebug() << "[CameraView] Calling disconnect (no signals will be emitted), SN:" << sn_;

        stopPullTimer();

        // 与 disconnect() 一致：分离旧拉流线程并异步回收，不阻塞、不 terminate()。
        RtspViewerQt* oldViewer = viewer_;
        viewer_ = nullptr;
        QObject::disconnect(oldViewer, nullptr, nullptr, nullptr);
        oldViewer->setParent(nullptr);
        QObject::connect(oldViewer, &QThread::finished, oldViewer, &QObject::deleteLater);
        oldViewer->stop();
        if (!oldViewer->isRunning()) {
            oldViewer->deleteLater();
        }

        connected_ = false;
        if (view_) {
            view_->setImage(QImage());
        }
    }

    // 3. 停止并等待录像线程结束
    if (recThread_ && recThread_->isRunning()) {
        qDebug() << "[CameraView] Quitting recorder thread, SN:" << sn_;
        recThread_->quit();

        // 不再 terminate()：强杀正在编码/写文件的线程会留下损坏的 MP4 和未释放的锁。
        // 给足时间让其自行收尾；仍未退出则放弃回收（有意泄漏），避免删除运行中的线程导致崩溃。
        if (!recThread_->wait(15000)) {
            qWarning() << "[CameraView] Recorder thread still running after 15s, leaking it instead of terminate, SN:" << sn_;
            // recThread_ 以 this 为父对象，必须先摘出父子关系，否则 QObject 析构会连带删除仍在运行的线程。
            recThread_->setParent(nullptr);
            recorder_ = nullptr;
            recThread_ = nullptr;
        } else {
            qDebug() << "[CameraView] Recorder thread stopped, SN:" << sn_;
        }
    }

    // 4. 删除录像器(现在线程已经停止,可以安全删除)
    if (recorder_) {
        delete recorder_;
        recorder_ = nullptr;
    }

    // 5. 删除录像线程
    if (recThread_) {
        delete recThread_;
        recThread_ = nullptr;
    }

    // 6. 删除视图
    if (view_) {
        delete view_;
        view_ = nullptr;
    }

    qDebug() << "[CameraView] Destructor finished, SN:" << sn_;
}

void CameraView::connectToCamera(const QString& rtspUrl)
{
    if (connected_) {
        disconnect();
    }

    viewer_ = new RtspViewerQt(this);
    viewer_->setLatencyMs(300);
    viewer_->setUrl(rtspUrl);

    connect(viewer_, &RtspViewerQt::logLine, this, [this](const QString& msg){
        emit logMessage(sn_, msg);
    });

    viewer_->start();
    connected_ = true;
    startPullTimer();

    emit this->connected();
    emit logMessage(sn_, QString("Connecting to %1").arg(rtspUrl));
}

void CameraView::disconnect()
{
    qDebug() << "[CameraView] disconnect() called for SN:" << sn_ << "viewer_:" << viewer_;

    if (!viewer_) {
        qDebug() << "[CameraView] No viewer to disconnect, SN:" << sn_;
        return;
    }

    qDebug() << "[CameraView] Stopping pull timer, SN:" << sn_;
    stopPullTimer();

    qDebug() << "[CameraView] Calling viewer_->stop(), SN:" << sn_;
    viewer_->stop();

    // 异步回收旧拉流线程：不在 UI 线程等待，也绝不 terminate()。
    // 断网时 GStreamer 停管线可能阻塞数秒，强杀线程会让 GStreamer 内部锁/管线残留，
    // 导致同一相机重连后崩溃。线程自行停止，结束后由 finished 信号触发 deleteLater。
    qDebug() << "[CameraView] Detaching viewer for async stop, SN:" << sn_;
    RtspViewerQt* oldViewer = viewer_;
    viewer_ = nullptr;
    QObject::disconnect(oldViewer, nullptr, nullptr, nullptr);  // 不再向本对象发信号
    oldViewer->setParent(nullptr);                              // 不随 CameraView 销毁
    QObject::connect(oldViewer, &QThread::finished, oldViewer, &QObject::deleteLater);
    oldViewer->stop();
    if (!oldViewer->isRunning()) {
        oldViewer->deleteLater();  // 已结束则不会再发 finished
    }

    connected_ = false;
    view_->setImage(QImage());

    qDebug() << "[CameraView] Emitting disconnected signal, SN:" << sn_;
    emit disconnected();
    emit logMessage(sn_, "Disconnected");

    qDebug() << "[CameraView] disconnect() finished, SN:" << sn_;
}

void CameraView::startRecording()
{
    if (!connected_ || !recorder_) return;

    // 立即设置 isRecording_ 为 true，这样下一帧就会被发送给录像器
    isRecording_ = true;

    QMetaObject::invokeMethod(recorder_, &VideoRecorder::startRecording, Qt::QueuedConnection);
}

void CameraView::stopRecording()
{
    if (!recorder_) return;

    QMetaObject::invokeMethod(recorder_, &VideoRecorder::stopRecording, Qt::QueuedConnection);
}

void CameraView::captureSnapshot()
{
    pendingSnapshot_ = true;
}

void CameraView::setRecordOptions(const myRecordOptions& options)
{
    if (!recorder_) {
        qWarning() << "[CameraView] Cannot set record options: no recorder";
        return;
    }

    // 通过信号槽将录像选项传递给 VideoRecorder（在另一个线程中）
    QMetaObject::invokeMethod(recorder_, "receiveRecordOptions",
                              Qt::QueuedConnection,
                              Q_ARG(myRecordOptions, options));

    qDebug() << "[CameraView] Record options set for SN:" << sn_
             << "recordPath:" << options.recordPath
             << "capturePath:" << options.capturePath;
}

void CameraView::startPullTimer()
{
    noFrameStreak_ = 0;
    lastNewFrameMs_ = 0;
    pullTimer_->start(0);
}

void CameraView::stopPullTimer()
{
    pullTimer_->stop();
    noFrameStreak_ = 0;
}

void CameraView::onPullFrame()
{
    if (!viewer_ || !connected_) {
        stopPullTimer();
        return;
    }

    QSharedPointer<QImage> img = viewer_->takeLatestFrameIfNew();
    if (img && !img->isNull()) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        lastNewFrameMs_ = now;
        lastFrameMs_ = now;
        noFrameStreak_ = 0;

        // 帧率统计
        if (fpsWindowStart_ == 0) fpsWindowStart_ = now;
        fpsFrameCount_++;
        if (now - fpsWindowStart_ >= 1000) {
            lastFps_ = fpsFrameCount_;
            currentFps_ = static_cast<double>(fpsFrameCount_);
            fpsFrameCount_ = 0;
            fpsWindowStart_ = now;
            emit fpsUpdated(lastFps_);
        }

        // 清理已销毁的额外视图（独立窗口关闭后 QPointer 变空），避免列表长期累积
        if (!extraViews_.isEmpty()) extraViews_.removeAll(QPointer<ZoomPanImageView>());

        // 显示
        if (view_ && overlayEnabled_) {
            QImage& disp = overlayDispBuf_[overlayDispIdx_];
            overlayDispIdx_ = (overlayDispIdx_ + 1) % 3;
            applyOverlayInto(disp, *img, overlayTopText_);
            view_->setImage(disp);
            for (const QPointer<ZoomPanImageView>& ev : extraViews_) if (ev) ev->setImage(disp);
        } else if (view_) {
            view_->setImage(*img);
            for (const QPointer<ZoomPanImageView>& ev : extraViews_) if (ev) ev->setImage(*img);
        }

        // 录像
        if (isRecording_ && recorder_) {
            QSharedPointer<QImage> recImg;
            if (overlayEnabled_) {
                recImg = QSharedPointer<QImage>::create();
                applyOverlayInto(*recImg, *img, overlayTopText_);
            } else {
                recImg = img;
            }
            QMetaObject::invokeMethod(recorder_, "receiveFrame2Record", Qt::QueuedConnection,
                                      Q_ARG(QSharedPointer<QImage>, recImg));
        }

        // 截图
        if (pendingSnapshot_ && recorder_) {
            QSharedPointer<QImage> snapImg;
            if (overlayEnabled_) {
                snapImg = QSharedPointer<QImage>::create();
                applyOverlayInto(*snapImg, *img, overlayTopText_);
            } else {
                snapImg = img;
            }
            QMetaObject::invokeMethod(recorder_, "receiveFrame2Save", Qt::QueuedConnection,
                                      Q_ARG(QSharedPointer<QImage>, snapImg));
            pendingSnapshot_ = false;
        }
    } else {
        noFrameStreak_++;
    }

    const int nextMs = (lastNewFrameMs_ == 0)
                     ? qMin(calcNextPullIntervalMs(noFrameStreak_), 8)
                     : qMax(calcNextPullIntervalMs(noFrameStreak_), 16);
    pullTimer_->start(nextMs);
}
