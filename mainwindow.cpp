#include "mainwindow.h"
#include "ui_mainwindow.h"
#include "themedmessagedialog.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QProgressDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>
#include <QStorageInfo>
#include <QUrl>

#include <cstring>

// ── 静态帧状态表（避免污染头文件）──────────────────────────────────────────
static QHash<const MainWindow*, qint64> g_dropUntilMs;
static QHash<const MainWindow*, int>    g_noFrameStreak;
static QHash<const MainWindow*, qint64> g_lastNewFrameMs;
static QHash<const MainWindow*, bool>   g_previewLoopOn;
static QHash<const MainWindow*, qint64> g_streamStartMs;
static QHash<const MainWindow*, qint64> g_viewerStartMs;

static int calcNextPullIntervalMs(int streak)
{
    if (streak <= 2)  return 0;
    if (streak <= 8)  return 2;
    if (streak <= 20) return 8;
    if (streak <= 60) return 16;
    return 33;
}

// ── 磁盘空间检查辅助 ────────────────────────────────────────────────────────
// 按目标路径所在卷查询存储信息。QStorageInfo(path) 在目录尚未创建、网络盘未就绪
// 等情况下可能无法解析卷，此时会返回无效对象，进而被误判成“空间不足”。
// 这里先按已挂载卷的根路径做前缀匹配（不要求目标目录已存在），匹配不到再回退。
static QStorageInfo storageForPath(const QString& path)
{
    const QString abs = QDir::cleanPath(QDir(path).absolutePath());
    const QList<QStorageInfo> volumes = QStorageInfo::mountedVolumes();
    for (const QStorageInfo& v : volumes) {
        if (!v.isValid() || !v.isReady()) continue;
        QString root = QDir::cleanPath(v.rootPath());
        if (root.endsWith('/')) root.chop(1);
        if (root.isEmpty()) continue;
        if (abs.compare(root, Qt::CaseInsensitive) == 0
            || abs.startsWith(root + '/', Qt::CaseInsensitive)) {
            return v;
        }
    }
    return QStorageInfo(path);
}

// 校验存储路径所在磁盘/卷是否可用，并确保目录存在。
// 用于录像/截图开始前拦截“磁盘不存在/未就绪”的情况，避免开始后才失败。
// 返回值：true 表示路径可用；false 时 errOut 为面向操作人员的原因说明。
static bool ensureStoragePathReady(const QString& path,
                                   QString* errOut,
                                   bool* volumeKnown = nullptr,
                                   qint64* availableBytes = nullptr,
                                   QString* volumeRoot = nullptr)
{
    if (volumeKnown) *volumeKnown = false;
    if (availableBytes) *availableBytes = -1;
    if (volumeRoot) volumeRoot->clear();

    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        if (errOut) *errOut = QCoreApplication::translate("MainWindow", "未配置存储路径");
        return false;
    }

    const QString clean = QDir::cleanPath(trimmed);
    const bool isDrivePath = (clean.size() >= 2 && clean.at(1) == ':');

    // 盘符路径必须先确认驱动器存在：盘符不存在时 QStorageInfo 无法解析，
    // 以前会被当成“卷未知”直接跳过检查，导致录像启动后才失败。
    if (isDrivePath) {
        const QString root = clean.left(3); // 例如 "Z:/"
        QStorageInfo rootInfo(root);
        if (!QDir(root).exists() || !rootInfo.isValid() || !rootInfo.isReady()) {
            if (errOut) *errOut = QCoreApplication::translate("MainWindow", "存储磁盘 %1 不存在或未就绪").arg(root);
            return false;
        }
    }

    const QStorageInfo storage = storageForPath(clean);
    if (storage.isValid() && storage.isReady()) {
        if (volumeKnown) *volumeKnown = true;
        if (availableBytes) *availableBytes = storage.bytesAvailable();
        if (volumeRoot) *volumeRoot = storage.rootPath();
    } else if (isDrivePath) {
        if (errOut) *errOut = QCoreApplication::translate("MainWindow", "存储磁盘 %1 未就绪").arg(clean.left(3));
        return false;
    }
    // 非盘符路径（如网络共享）卷信息无法解析时，继续尝试创建目录来判断可用性

    QDir dir(clean);
    if (!dir.exists()) {
        if (!dir.mkpath(".")) {
            if (errOut) *errOut = QCoreApplication::translate("MainWindow", "无法创建存储目录：%1").arg(clean);
            return false;
        }
    }
    if (!QFileInfo(clean).isDir()) {
        if (errOut) *errOut = QCoreApplication::translate("MainWindow", "存储路径不是文件夹：%1").arg(clean);
        return false;
    }
    return true;
}

// ── 叠加时间文字 ─────────────────────────────────────────────────────────────
// 将 src 叠加时间戳后写入 dst（复用 dst 缓冲，避免每帧分配 8MB）
static void applyOverlayInto(QImage& dst, const QImage& src, const QString& topText)
{
    // 仅在尺寸/格式不匹配时才重新分配，稳态下零分配
    if (dst.size() != src.size() || dst.format() != src.format())
        dst = QImage(src.size(), src.format());
    // 复制像素到复用缓冲（内存已就位，仅 memcpy，无堆分配）
    // dst 是独立分配的缓冲（三缓冲之一），src 来自帧池，两者从不共享像素数据，
    // 无需 detach()——调用它反而在 QImage 被 setImage 再次持有后触发不必要的写时复制。
    std::memcpy(dst.bits(), src.constBits(),
                static_cast<size_t>(src.sizeInBytes()));

    QPainter p(&dst);
    p.setRenderHint(QPainter::TextAntialiasing);
    // static：字体对象只构造一次，避免每帧在堆上分配 QFont/QFontMetrics
    static const QFont font("Arial", 20, QFont::Bold);
    static const QFontMetrics fm(font);
    p.setFont(font);
    const int pad = 6;
    static qint64 lastSec = -1;
    static QString tsText;
    const qint64 sec = QDateTime::currentSecsSinceEpoch();
    if (sec != lastSec) {
        lastSec = sec;
        tsText = QDateTime::fromSecsSinceEpoch(sec).toString("yyyy-MM-dd HH:mm:ss");
    }
    const QString line = tsText
                       + (topText.isEmpty() ? QString() : QStringLiteral("  ") + topText);
    const int w = fm.horizontalAdvance(line) + pad * 2;
    const int h = fm.height() + pad * 2;
    const QRect bg((dst.width() - w) / 2, 6, w, h);
    p.fillRect(bg, Qt::black);
    p.setPen(Qt::white);
    p.drawText(bg, Qt::AlignCenter, line);
}

// ── 构造 ─────────────────────────────────────────────────────────────────────
MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowSystemMenuHint);
    qRegisterMetaType<QSharedPointer<QImage>>("QSharedPointer<QImage>");

    ui->setupUi(this);

    // 用 ZoomPanImageView 替换 .ui 里的占位 label
    if (ui->label) {
        view_ = new ZoomPanImageView(ui->label->parentWidget());
        view_->setObjectName(ui->label->objectName());
        view_->setZoomRange(1.0, 3.0);
        view_->setDisplayCrop(290, 290);
        if (auto* lay = ui->label->parentWidget()->layout())
            lay->replaceWidget(ui->label, view_);
        ui->label->hide();
        ui->label->deleteLater();
        ui->label = nullptr;
    }
    if (view_) view_->installEventFilter(this);

    // 录像线程
    myVideoRecorder = new VideoRecorder;
    recThread_ = new QThread(this);
    myVideoRecorder->moveToThread(recThread_);
    recThread_->start();

    // 恢复 overlay 设置
    {
        QSettings s("SPwater", "CameraControl");
        overlayEnabled_ = s.value("overlay/enabled", true).toBool();
        overlayTopText_ = s.value("overlay/topText", tr("双击改动文字信息")).toString();
    }

    connect(this, &MainWindow::sendFrame2Capture, myVideoRecorder, &VideoRecorder::receiveFrame2Save);
    connect(this, &MainWindow::sendFrame2Record,  myVideoRecorder, &VideoRecorder::receiveFrame2Record);
    connect(this, &MainWindow::startRecord,       myVideoRecorder, &VideoRecorder::startRecording);
    connect(this, &MainWindow::stopRecord,        myVideoRecorder, &VideoRecorder::stopRecording);

    // UDP 设备发现
    mgr_ = new UdpDeviceManager(this);
    mgr_->setDefaultCmdPort(10000);
    if (!mgr_->start(7777, 8888))
        qWarning() << "UdpDeviceManager start failed";

    connect(mgr_, &UdpDeviceManager::snDiscoveredOrUpdated, this, [this](const QString& sn){
        QMetaObject::invokeMethod(this, [this, sn]{
            if (!camOnlineSinceMs_.contains(sn))
                camOnlineSinceMs_.insert(sn, QDateTime::currentMSecsSinceEpoch());
        }, Qt::QueuedConnection);
    });
    connect(mgr_, &UdpDeviceManager::snDiscoveredOrUpdated, this, &MainWindow::onSnUpdatedForIpChange);
    connect(mgr_, &UdpDeviceManager::setIpAckReceived, this, &MainWindow::onSetIpAckReceived);
    connect(this, &MainWindow::sendCameraExporeGain, mgr_, &UdpDeviceManager::sendSetCameraParams);
    connect(this, &MainWindow::sendLensCmd, mgr_, &UdpDeviceManager::sendLensCommand);

    // 多相机系统初始化
    qInfo() << "[MultiCam] Multi-camera system initialized";

    // 创建布局管理器
    layoutMgr_ = new MultiCameraLayoutManager(this);
    layoutMgr_->setSpacing(4);
    layoutMgr_->setMargin(2);  // 修正方法名：setMargin 而不是 setMargins

    // 创建相机管理器，绑定到设备管理器
    cameraMgr_ = new CameraManager(nullptr, this);
    cameraMgr_->bindDeviceManager(mgr_);

    // 创建视频网格
    videoGrid_ = new MultiCameraVideoGrid(this);
    videoGrid_->setLayoutManager(layoutMgr_);

    // 点击视频画面选中相机：同步到 CameraManager，触发 onCameraSelected 刷新 IP/状态
    connect(videoGrid_, &MultiCameraVideoGrid::cameraSelected, cameraMgr_, &CameraManager::setSelectedCamera);

    // 连接相机管理器信号
    connect(cameraMgr_, &CameraManager::cameraAdded, this, [this](const QString& sn){
        qInfo() << "[MultiCam] Camera added:" << sn;
        CameraView* cam = cameraMgr_->getCamera(sn);
        if (cam) {
            videoGrid_->addCameraWindow(cam);
            qInfo() << "[MultiCam] Camera window added to grid:" << sn;

            // *** 关键修复：为新创建的相机立即应用当前的录像选项 ***
            cam->setRecordOptions(currentRecordOptions_);
            qInfo() << "[MultiCam] Applied record options to new camera:" << sn
                    << "recordPath:" << currentRecordOptions_.recordPath
                    << "capturePath:" << currentRecordOptions_.capturePath;

            // 连接 FPS 更新信号，更新 UI
            connect(cam, &CameraView::fpsUpdated, this, [this, sn](int fps){
                if (sn == curSelectedSn_ && uiCtrl_) {
                    uiCtrl_->setCurrentFps(fps);
                }
            });

            // 连接录像开始信号，更新 UI 状态（用于分段录像）
            connect(cam, &CameraView::recordingStarted, this, [this, sn](const QString& path){
                if (sn == curSelectedSn_ && uiCtrl_ && isRecording_) {
                    // 分段录像：增加 segment 计数
                    int currentSegment = uiCtrl_->recordSegmentIndex() + 1;
                    uiCtrl_->setRecordSegmentIndex(currentSegment);
                    uiCtrl_->setRecordFileName(QFileInfo(path).fileName());
                }
            });

            // 录像失败（编码器打开失败/写入失败/磁盘异常等）：
            // 必须退出录像状态并提示，避免界面停留在“录像中”且持续空转。
            connect(cam, &CameraView::recordingFailed, this, [this, sn](const QString& reason){
                qWarning().noquote() << "[REC-FAIL]" << sn << reason;
                if (uiCtrl_) {
                    uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                        + tr("录像失败 [%1]：%2").arg(sn, reason));
                }
                if (!isRecording_) return;

                isRecording_ = false;
                // 停止其余相机的录像，保持所有相机状态一致
                if (cameraMgr_) {
                    const QList<QString> allSns = cameraMgr_->allCameraSns();
                    for (const QString& otherSn : allSns) {
                        if (otherSn == sn) continue;
                        if (CameraView* other = cameraMgr_->getCamera(otherSn))
                            other->stopRecording();
                    }
                }
                if (uiCtrl_) {
                    uiCtrl_->setRecording(false);
                    uiCtrl_->setRecordSegmentIndex(0);
                    uiCtrl_->setRecordSegmentElapsed("00:00");
                    uiCtrl_->setRecordTotalElapsed("00:00");
                }
                ThemedMessageDialog::warning(this, tr("录像失败"), reason);
            });

            // 连接录像时长更新信号
            connect(cam, &CameraView::recordingDurationUpdate, this, [this, sn](int segmentSec, int totalSec){
                if (sn == curSelectedSn_ && uiCtrl_ && isRecording_) {
                    // 更新 UI 的录像时长显示
                    int segMin = segmentSec / 60;
                    int segSec = segmentSec % 60;
                    int totalMin = totalSec / 60;
                    int totalSecRem = totalSec % 60;

                    uiCtrl_->setRecordSegmentElapsed(QString("%1:%2").arg(segMin, 2, 10, QChar('0')).arg(segSec, 2, 10, QChar('0')));
                    uiCtrl_->setRecordTotalElapsed(QString("%1:%2").arg(totalMin, 2, 10, QChar('0')).arg(totalSecRem, 2, 10, QChar('0')));
                }
            });

            // 注意：录像和截图信号已经在 CameraManager 中转发为 logMessage，
            // 不需要在这里重复连接，避免日志重复输出
        }
    });

    connect(cameraMgr_, &CameraManager::cameraConnected, this, [this](const QString& sn){
        qInfo() << "[MultiCam] Camera connected:" << sn;
        if (sn == curSelectedSn_ && uiCtrl_) {
            CameraView* cam = cameraMgr_->getCamera(sn);
            if (cam) {
                uiCtrl_->setCurrentFps(static_cast<int>(cam->currentFps()));
                uiCtrl_->setRtspConnected(true);
            }
        }
    });

    connect(cameraMgr_, &CameraManager::cameraDisconnected, this, [this](const QString& sn){
        qInfo() << "[MultiCam] Camera disconnected:" << sn;
        if (sn == curSelectedSn_ && uiCtrl_) {
            uiCtrl_->setCurrentFps(0);
            uiCtrl_->setRtspConnected(false);
        }
    });

    // 相机离线被 CameraManager 移除时，同步移除视频网格里对应的窗口；
    // 否则旧窗口持有已销毁 CameraView 的悬空指针，同一相机重连后会崩溃。
    connect(cameraMgr_, &CameraManager::cameraRemoved, this, [this](const QString& sn){
        qInfo() << "[MultiCam] Camera removed:" << sn;
        if (videoGrid_) videoGrid_->removeCameraWindow(sn);
    });

    connect(cameraMgr_, &CameraManager::selectedCameraChanged, this, &MainWindow::onCameraSelected);
    connect(cameraMgr_, &CameraManager::activeStreamingCountChanged, this, &MainWindow::onActiveStreamingCountChanged);
    connect(cameraMgr_, &CameraManager::logMessage, this, &MainWindow::onCameraLogMessage);

    // 设备存活定时器
    devAliveTimer_ = new QTimer(this);
    devAliveTimer_->setInterval(1000);
    connect(devAliveTimer_, &QTimer::timeout, this, &MainWindow::onCheckDeviceAlive);
    devAliveTimer_->start();

    // 自适应拉帧定时器
    previewPullTimer_ = new QTimer(this);
    previewPullTimer_->setTimerType(Qt::PreciseTimer);
    previewPullTimer_->setSingleShot(true);
    connect(previewPullTimer_, &QTimer::timeout, this, [this](){
        if (!viewer_ || !g_previewLoopOn.value(this, false)) {
            g_previewLoopOn[this] = false;
            g_noFrameStreak[this] = 0;
            return;
        }

        QImage img = viewer_->takeLatestFrameIfNew();
        if (!img.isNull()) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            const qint64 until = g_dropUntilMs.value(this, 0);
            if (!(until > 0 && now < until)) {
                g_lastNewFrameMs[this] = now;
                g_noFrameStreak[this] = 0;
                lastFrameMs_ = now;
                if (g_streamStartMs.value(this, 0) == 0) g_streamStartMs[this] = now;

                // 帧率统计（1秒窗口）
                if (fpsWindowStart_ == 0) fpsWindowStart_ = now;
                fpsFrameCount_++;
                if (now - fpsWindowStart_ >= 1000) {
                    lastFps_ = fpsFrameCount_;
                    fpsFrameCount_ = 0;
                    fpsWindowStart_ = now;
                }

                if (view_) {
                    auto& slot = overlayDispBuf_[overlayDispIdx_];
                    overlayDispIdx_ = (overlayDispIdx_ + 1) % 3;
                    if (!slot || slot->size() != img.size() || slot->format() != img.format()
                        || !slot->isDetached()) {
                        slot = QSharedPointer<QImage>::create(img.size(), img.format());
                    }
                    applyOverlayInto(*slot, img, overlayTopText_);
                    view_->setImage(*slot);
                }

                if (isRecording_) {
                    if (overlayEnabled_) {
                        // 录像跨线程：每帧独立分配一帧，避免与录像线程读缓冲竞争
                        // （仍比原来 copy+create 少一次分配）
                        auto rec = QSharedPointer<QImage>::create();
                        applyOverlayInto(*rec, img, overlayTopText_);
                        emit sendFrame2Record(*rec);
                    } else {
                        // 浅拷贝 QImage 头（共享像素），避免跨线程期间帧池槽被覆盖
                        emit sendFrame2Record(img);
                    }
                }
                if (iscapturing_) {
                    if (overlayEnabled_) {
                        // 截图非热路径，单独分配一帧即可
                        auto snap = QSharedPointer<QImage>::create();
                        applyOverlayInto(*snap, img, overlayTopText_);
                        emit sendFrame2Capture(*snap);
                    } else {
                        emit sendFrame2Capture(img);
                    }
                    iscapturing_ = false;
                }
            } else {
                g_noFrameStreak[this] = g_noFrameStreak.value(this, 0) + 1;
            }
        } else {
            g_noFrameStreak[this] = g_noFrameStreak.value(this, 0) + 1;
        }

        const int nextMs = (g_lastNewFrameMs.value(this, 0) == 0)
                         ? qMin(calcNextPullIntervalMs(g_noFrameStreak.value(this, 0)), 8)
                         : qMax(calcNextPullIntervalMs(g_noFrameStreak.value(this, 0)), 8);
        if (g_previewLoopOn.value(this, false)) previewPullTimer_->start(nextMs);
    });

    // IP 修改超时定时器
    ipChangeTimer_ = new QTimer(this);
    ipChangeTimer_->setSingleShot(true);
    connect(ipChangeTimer_, &QTimer::timeout, this, &MainWindow::onIpChangeTimeout);
}

MainWindow::~MainWindow() {
    // 清理全局QHash中的条目，避免内存泄漏累积
    g_dropUntilMs.remove(this);
    g_noFrameStreak.remove(this);
    g_lastNewFrameMs.remove(this);
    g_previewLoopOn.remove(this);
    g_streamStartMs.remove(this);
    g_viewerStartMs.remove(this);

    // 清理可能未释放的 QProgressDialog
    if (recSaveDlg_) {
        recSaveDlg_->close();
        delete recSaveDlg_;
        recSaveDlg_ = nullptr;
    }

    shutdownAllThreads();
    delete ui;
}

void MainWindow::closeEvent(QCloseEvent* e) { shutdownAllThreads(); e->accept(); }

void MainWindow::applyRecordOptions(const myRecordOptions& opt)
{
    overlayEnabled_ = opt.overlayEnabled;

    // 保存当前录像选项配置
    currentRecordOptions_ = opt;

    // 多相机模式：为所有相机设置录像选项
    if (cameraMgr_) {
        QList<QString> allSns = cameraMgr_->allCameraSns();
        for (const QString& sn : allSns) {
            CameraView* cam = cameraMgr_->getCamera(sn);
            if (cam) {
                cam->setRecordOptions(opt);
            }
        }
        qInfo() << "[MultiCam] Applied record options to" << allSns.size() << "cameras"
                << "recordPath:" << opt.recordPath
                << "capturePath:" << opt.capturePath;
    }
}

bool MainWindow::eventFilter(QObject* obj, QEvent* event)
{
    if (obj == view_ && event->type() == QEvent::MouseButtonDblClick) {
        QInputDialog dlg(this);
        dlg.setWindowTitle(tr("编辑顶部文字"));
        dlg.setLabelText(tr("顶部叠加文字："));
        dlg.setTextValue(overlayTopText_);
        dlg.setStyleSheet("QLineEdit { color: black; background: white; }");
        if (dlg.exec() == QDialog::Accepted) {
            overlayTopText_ = dlg.textValue();
            QSettings s("SPwater", "CameraControl");
            s.setValue("overlay/topText", overlayTopText_);
        }
        return true;
    }
    return QMainWindow::eventFilter(obj, event);
}

// ── 拉帧定时器 ───────────────────────────────────────────────────────────────
void MainWindow::startPreviewPullTimer()
{
    g_previewLoopOn[this] = true;
    g_noFrameStreak[this] = 0;
    if (!previewPullTimer_->isActive()) previewPullTimer_->start(0);
}

void MainWindow::stopPreviewPullTimer()
{
    if (previewPullTimer_) previewPullTimer_->stop();
    g_previewLoopOn[this] = false;
    g_noFrameStreak[this] = 0;
}

// ── 设备存活检测 ─────────────────────────────────────────────────────────────
void MainWindow::onCheckDeviceAlive()
{
    // 多相机模式：提前返回，由多相机系统自己处理状态更新
    if (cameraMgr_) {
        return;
    }

    // 单相机模式逻辑
    if (curSelectedSn_.isEmpty()) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const bool viewerRunning = (viewer_ != nullptr);
    const bool everGotFrame  = (g_streamStartMs.value(this, 0) > 0);
    const bool videoAlive    = (lastFrameMs_ > 0 && (now - lastFrameMs_) <= 1200);
    const bool controlOnline = isControlOnline(curSelectedSn_);
    const bool uiOnline      = controlOnline && (!viewerRunning || videoAlive);
    const qint64 viewerStartMs = g_viewerStartMs.value(this, 0);
    const bool neverGotFrameTimeout = viewerRunning && !everGotFrame
                                   && viewerStartMs > 0 && (now - viewerStartMs) > 8000;

    if (viewerRunning && (everGotFrame || neverGotFrameTimeout) && !uiOnline) {
        // 硬件触发切换期间无帧是预期行为，不弹视频中断
        if (uiCtrl_ && uiCtrl_->triggerWaitingAck()) {
            qInfo("[TRIGGER_UI] suppress video lost dialog during trigger switching");
            return;
        }
        if (isRecording_) on_action_stopRecord_triggered();
        // 停掉持有旧 URL 的 viewer，下次相机上线后用户直接点"开相机"即可，
        // 无需先手动关闭再重开；同时重置上线时间戳，确保 3 秒缓冲期重新计算。
        doStopViewer();
        camOnlineSinceMs_.remove(curSelectedSn_);
        if (!offlinePopupShown_.value(curSelectedSn_, false)) {
            offlinePopupShown_[curSelectedSn_] = true;
            QString dur = QStringLiteral("Unknown");
            const qint64 t0 = g_streamStartMs.value(this, 0);
            if (t0 > 0) {
                const qint64 m = (now - t0) / 60000;
                dur = QString("%1h %2m").arg(m / 60).arg(m % 60);
            }
            ThemedMessageDialog::openNonModal(this, QStringLiteral("Notice"),
                QString("Device [%1] lost its network connection or video stream.\n\n"
                        "Duration: %2.\n\n"
                        "Please check the network connection and reopen the camera.")
                    .arg(curSelectedSn_, dur));
        }
    }
}

// ── 相机控制 ─────────────────────────────────────────────────────────────────
bool MainWindow::isControlOnline(const QString& sn, DeviceInfo* outDev) const
{
    if (!mgr_) return false;
    DeviceInfo dev;
    if (!mgr_->getDevice(sn, dev)) return false;
    const bool online = (QDateTime::currentMSecsSinceEpoch() - dev.lastSeenMs) <= 10000;
    if (outDev) *outDev = dev;
    return online;
}

bool MainWindow::openCameraForSelected(bool showMsgBox)
{
    try {
        g_noFrameStreak[this] = 0; g_lastNewFrameMs[this] = 0;
        g_streamStartMs[this] = 0; g_viewerStartMs[this]  = 0;
        if (viewer_) return true;

        if (curSelectedSn_.isEmpty()) {
            if (showMsgBox && uiCtrl_) {
                uiCtrl_->showMessage(tr("提示"), tr("请先在列表中选择一台相机。"));
            }
            return false;
        }
        DeviceInfo dev;
        if (!isControlOnline(curSelectedSn_, &dev)) {
            if (showMsgBox && uiCtrl_) {
                uiCtrl_->showMessage(tr("提示"), tr("设备离线，请确认心跳在线后再打开。"));
            }
            return false;
        }

        // 设备刚上线时 RTSP 服务尚未就绪（相机心跳早于 RTSP 服务就绪，通常差 2~5 s），
        // 立即开流会让 rtspsrc 反复握手超时、长时间无画面，表现为"一点就卡"。
        // 要求设备至少连续上线 3 秒再允许开流。
        const qint64 sinceMs = camOnlineSinceMs_.value(curSelectedSn_, 0);
        if (sinceMs > 0 && (QDateTime::currentMSecsSinceEpoch() - sinceMs) < 3000) {
            if (showMsgBox && uiCtrl_) {
                uiCtrl_->showMessage(tr("提示"),
                    tr("设备刚上线，RTSP 服务尚未就绪，请稍候约 3 秒后再开启。"));
            }
            return false;
        }

        const QString url = QString("rtsp://%1:8554/%2").arg(dev.ip.toString(), curSelectedSn_);
        qInfo().noquote() << "[UI] open rtsp url =" << url;

        viewer_ = new RtspViewerQt(this);
        lastFrameMs_ = 0;
        g_noFrameStreak[this] = 0; g_lastNewFrameMs[this] = 0;
        g_dropUntilMs[this]   = QDateTime::currentMSecsSinceEpoch() + 800;
        g_viewerStartMs[this] = QDateTime::currentMSecsSinceEpoch();

        connect(viewer_, &RtspViewerQt::logLine, this, [](const QString& s){ qInfo().noquote() << s; });
        viewer_->setUrl(url);
        viewer_->start();
        startPreviewPullTimer();
        return true;
    } catch (const std::exception& e) {
        qCritical() << "[UI] openCameraForSelected exception:" << e.what();
        viewer_ = nullptr;
        if (showMsgBox && uiCtrl_) {
            uiCtrl_->showMessage(tr("错误"),
                tr("连接相机失败：%1\n请检查相机网络、GStreamer 运行库和发布包完整性。").arg(e.what()));
        }
        return false;
    } catch (...) {
        qCritical() << "[UI] openCameraForSelected unknown exception";
        viewer_ = nullptr;
        if (showMsgBox && uiCtrl_) {
            uiCtrl_->showMessage(tr("错误"),
                tr("连接相机时发生未知异常，请检查发布包完整性并查看 logs/runtime.log。"));
        }
        return false;
    }
}

void MainWindow::doStopViewer()
{
    stopPreviewPullTimer();
    if (!viewer_) return;
    RtspViewerQt* v = viewer_;
    viewer_ = nullptr;
    lastFrameMs_ = 0;
    g_streamStartMs[this] = 0;
    g_viewerStartMs[this] = 0;
    connect(v, &QThread::finished, v, &QObject::deleteLater);
    v->stop(); v->quit(); v->wait(1200);
}

void MainWindow::on_action_openCamera_triggered()  { openCameraForSelected(true); }

void MainWindow::on_action_closeCamera_triggered()
{
    doStopViewer();
    g_previewLoopOn[this] = false;
    g_noFrameStreak[this] = 0;
    g_lastNewFrameMs[this] = 0;
}

void MainWindow::on_action_grap_triggered()
{
    // 多相机模式：为所有拉流成功的相机截图
    if (cameraMgr_) {
        QList<QString> activeSns = cameraMgr_->activeStreamingSns();

        if (activeSns.isEmpty()) {
            if (uiCtrl_) {
                uiCtrl_->showMessage(tr("提示"), tr("没有相机正在拉流，无法截图。"));
            }
            return;
        }

        // 截图前校验截图存储磁盘：磁盘不存在/未就绪时提示操作人员更换存储磁盘，
        // 避免截图静默失败仍提示“截图保存”。
        QString capturePath = uiCtrl_ ? uiCtrl_->screenshotPath() : QString();
        if (capturePath.isEmpty()) capturePath = currentRecordOptions_.capturePath;
        if (capturePath.isEmpty()) capturePath = "D:/SP_camera_capture";

        QString storageErr;
        if (!ensureStoragePathReady(capturePath, &storageErr)) {
            const QString msg = tr("无法截图：%1。\n\n当前截图保存路径：%2\n\n请更换存储磁盘，或在“系统设置”中修改截图保存路径后重试。")
                                    .arg(storageErr, capturePath);
            qWarning().noquote() << "[SNAPSHOT] Storage unavailable:" << capturePath << storageErr;
            if (uiCtrl_) {
                uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                    + tr("截图失败：%1").arg(storageErr));
            }
            ThemedMessageDialog::warning(this, tr("截图存储磁盘不可用"), msg);
            return;
        }

        qInfo() << "[SNAPSHOT] Multi-camera snapshot for" << activeSns.size() << "cameras:" << activeSns;

        int snapshotCount = 0;
        // 为每个拉流成功的相机截图
        for (const QString& sn : activeSns) {
            CameraView* cam = cameraMgr_->getCamera(sn);
            if (cam) {
                qint64 now = QDateTime::currentMSecsSinceEpoch();
                qint64 lastFrame = cam->lastFrameMs();
                bool hasVideoStream = (lastFrame > 0 && (now - lastFrame) <= 1200);

                if (hasVideoStream) {
                    cam->captureSnapshot();
                    snapshotCount++;
                    qInfo() << "[SNAPSHOT] Captured snapshot for camera:" << sn;
                }
            }
        }

        if (uiCtrl_) {
            uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                + tr("截图保存：共 %1 个相机").arg(snapshotCount));
        }

        return;
    }

    // 单相机模式
    QString capturePath = uiCtrl_ ? uiCtrl_->screenshotPath() : QString();
    if (capturePath.isEmpty()) capturePath = currentRecordOptions_.capturePath;
    if (capturePath.isEmpty()) capturePath = "D:/SP_camera_capture";
    QString storageErr;
    if (!ensureStoragePathReady(capturePath, &storageErr)) {
        const QString msg = tr("无法截图：%1。\n\n当前截图保存路径：%2\n\n请更换存储磁盘，或在“系统设置”中修改截图保存路径后重试。")
                                .arg(storageErr, capturePath);
        qWarning().noquote() << "[SNAPSHOT] Storage unavailable:" << capturePath << storageErr;
        ThemedMessageDialog::warning(this, tr("截图存储磁盘不可用"), msg);
        return;
    }
    iscapturing_ = true;
}

void MainWindow::on_action_startRecord_triggered()
{
    qInfo() << "[REC-UI] record button clicked isRecording_=" << isRecording_
            << "viewer=" << (viewer_ != nullptr) << "cameraMgr_=" << (cameraMgr_ != nullptr);

    if (isRecording_) {
        qWarning() << "[REC-START-FAIL] isRecording_ already true, ignoring click";
        return;
    }

    // 多相机模式：为所有拉流成功的相机开始录像
    if (cameraMgr_) {
        QList<QString> activeSns = cameraMgr_->activeStreamingSns();

        if (activeSns.isEmpty()) {
            if (uiCtrl_) {
                uiCtrl_->showMessage(tr("提示"), tr("没有相机正在拉流，无法开始录像。"));
            }
            return;
        }

        // 检查磁盘空间：必须使用设置页实际配置的录像路径。
        // 原来这里写死 "D:/SP_camera_record"，当录像目录配置在其他盘、
        // 或本机没有 D: 盘时，会检查错误的卷（甚至得到无效卷），从而误报空间不足。
        QString recordPath = uiCtrl_ ? uiCtrl_->recordSavePath() : QString();
        if (recordPath.isEmpty()) recordPath = currentRecordOptions_.recordPath;
        if (recordPath.isEmpty()) recordPath = "D:/SP_camera_record";

        // 先校验存储磁盘是否真实存在/就绪，不可用时明确提示操作人员更换存储磁盘，
        // 绝不进入“录像中”状态后再失败（否则界面会卡在录像状态）。
        QString storageErr;
        bool volumeKnown = false;
        qint64 availableBytes = -1;
        QString volumeRoot;
        if (!ensureStoragePathReady(recordPath, &storageErr, &volumeKnown, &availableBytes, &volumeRoot)) {
            const QString msg = tr("无法开始录像：%1。\n\n当前录像保存路径：%2\n\n请更换存储磁盘，或在“系统设置”中修改录像保存路径后重试。")
                                    .arg(storageErr, recordPath);
            qWarning().noquote() << "[REC-START] Storage unavailable:" << recordPath << storageErr;
            if (uiCtrl_) {
                uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                    + tr("无法开始录像：%1").arg(storageErr));
            }
            ThemedMessageDialog::warning(this, tr("录像存储磁盘不可用"), msg);
            return;
        }

        qint64 requiredBytes = 1LL * 1024 * 1024 * 1024; // 1GB

        qInfo() << "[REC-START] Disk space check: path=" << recordPath
                << "volume=" << (volumeKnown ? volumeRoot : QString("<unresolved>"))
                << "available=" << (availableBytes >= 0 ? availableBytes / 1024 / 1024 : -1) << "MB"
                << "required=" << (requiredBytes / 1024 / 1024) << "MB";

        if (volumeKnown && availableBytes >= 0 && availableBytes < requiredBytes) {
            QString msg = tr("警告：录像磁盘 %1 剩余空间不足 1GB（当前剩余：%2 MB），可能导致录像失败。\n\n是否继续录像？")
                            .arg(recordPath)
                            .arg(availableBytes / 1024 / 1024);

            // 阻塞式询问：选择取消则不开始录像
            if (!ThemedMessageDialog::question(this, tr("磁盘空间不足"), msg)) {
                qInfo() << "[REC-START] User cancelled recording due to low disk space";
                return;
            }
            qInfo() << "[REC-START] User chose to continue despite low disk space";
        }

        qInfo() << "[REC-START] Multi-camera recording started for" << activeSns.size() << "cameras:" << activeSns;

        int startedCount = 0;
        // 为每个拉流成功的相机开始录像
        for (const QString& sn : activeSns) {
            CameraView* cam = cameraMgr_->getCamera(sn);
            if (cam) {
                qint64 now = QDateTime::currentMSecsSinceEpoch();
                qint64 lastFrame = cam->lastFrameMs();
                bool hasVideoStream = (lastFrame > 0 && (now - lastFrame) <= 1200);
                bool isConnected = cam->isConnected();

                qInfo() << "[REC-START] Camera" << sn << "- connected:" << isConnected
                        << "hasVideoStream:" << hasVideoStream
                        << "lastFrame:" << lastFrame;

                if (hasVideoStream && isConnected) {
                    cam->startRecording();
                    startedCount++;
                    qInfo() << "[REC-START] Started recording for camera:" << sn;
                } else {
                    qWarning() << "[REC-START] Skipping camera" << sn
                              << "- not ready for recording (connected:" << isConnected
                              << "hasVideoStream:" << hasVideoStream << ")";
                }
            }
        }

        if (startedCount == 0) {
            if (uiCtrl_) {
                uiCtrl_->showMessage(tr("提示"), tr("没有相机准备好录像。"));
            }
            return;
        }

        isRecording_ = true;

        // 更新 UI 状态
        if (uiCtrl_) {
            uiCtrl_->setRecording(true);
            uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                + tr("开始录像：共 %1 个相机").arg(startedCount));
        }
        return;
    }

    // 单相机模式：检查 viewer_ 是否存在
    if (!viewer_) {
        if (uiCtrl_) {
            uiCtrl_->showMessage(tr("提示"), tr("请先打开相机预览再开始录制。"));
        }
        return;
    }

    {
        QString recordPath = uiCtrl_ ? uiCtrl_->recordSavePath() : QString();
        if (recordPath.isEmpty()) recordPath = currentRecordOptions_.recordPath;
        if (recordPath.isEmpty()) recordPath = "D:/SP_camera_record";
        QString storageErr;
        if (!ensureStoragePathReady(recordPath, &storageErr)) {
            const QString msg = tr("无法开始录像：%1。\n\n当前录像保存路径：%2\n\n请更换存储磁盘，或在“系统设置”中修改录像保存路径后重试。")
                                    .arg(storageErr, recordPath);
            qWarning().noquote() << "[REC-START] Storage unavailable:" << recordPath << storageErr;
            if (uiCtrl_) {
                uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                    + tr("无法开始录像：%1").arg(storageErr));
            }
            ThemedMessageDialog::warning(this, tr("录像存储磁盘不可用"), msg);
            return;
        }
    }

    isRecording_ = true;
    emit startRecord();
}

void MainWindow::on_action_stopRecord_triggered()
{
    if (!isRecording_) return;
    isRecording_ = false;

    // 多相机模式：停止所有正在录像的相机
    if (cameraMgr_) {
        QList<QString> allSns = cameraMgr_->allCameraSns();
        int stoppedCount = 0;

        qInfo() << "[REC-STOP] Multi-camera recording stop requested for all cameras";

        // 停止所有相机的录像
        for (const QString& sn : allSns) {
            CameraView* cam = cameraMgr_->getCamera(sn);
            if (cam) {
                cam->stopRecording();
                stoppedCount++;
                qInfo() << "[REC-STOP] Stopped recording for camera:" << sn;
            }
        }

        // 更新 UI 状态
        if (uiCtrl_) {
            uiCtrl_->setRecording(false);
            uiCtrl_->setRecordSegmentIndex(0);
            uiCtrl_->setRecordSegmentElapsed("00:00");
            uiCtrl_->setRecordTotalElapsed("00:00");
            uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                + tr("停止录像：共 %1 个相机").arg(stoppedCount));
        }

        qInfo() << "[REC-STOP] Multi-camera recording stopped successfully, count:" << stoppedCount;
        return;
    }

    // 单相机模式：使用原有逻辑
    recSaveDlg_ = new QProgressDialog(tr("正在保存录像，请稍候..."), QString(), 0, 0, this);
    recSaveDlg_->setWindowModality(Qt::WindowModal);
    recSaveDlg_->setCancelButton(nullptr);
    recSaveDlg_->show();

    auto* conn = new QMetaObject::Connection;
    *conn = connect(myVideoRecorder, &VideoRecorder::recordingStopped, this, [this, conn](){
        if (recSaveDlg_) { recSaveDlg_->close(); recSaveDlg_->deleteLater(); recSaveDlg_ = nullptr; }
        disconnect(*conn); delete conn;
    });
    emit stopRecord();
}

// ── IP 修改 ──────────────────────────────────────────────────────────────────
void MainWindow::changeIp(const QString& sn, const QString& newIp)
{
    static const QRegularExpression re(R"(^((25[0-5]|2[0-4]\d|1?\d?\d)\.){3}(25[0-5]|2[0-4]\d|1?\d?\d)$)");
    if (!re.match(newIp).hasMatch()) {
        if (uiCtrl_) {
            uiCtrl_->showMessage(tr("错误"), tr("IP 地址格式不正确。"));
        }
        return;
    }
    if (curSelectedSn_ == sn && viewer_) doStopViewer();

    const qint64 n = mgr_->sendSetIp(sn, newIp, 16);
    if (n <= 0) {
        if (uiCtrl_) {
            uiCtrl_->showMessage(tr("错误"), tr("发送改 IP 命令失败。"));
        }
        return;
    }

    pendingIpSn_ = sn; pendingIpNew_ = newIp; ipChangeWaiting_ = true;

    if (uiCtrl_) {
        uiCtrl_->notifyIpWaiting(tr("正在将 [%1] 的 IP 修改为 %2...").arg(sn, newIp));
        uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ") + tr("正在修改 IP：%1 → %2").arg(sn, newIp));
    }
    if (ipChangeTimer_) ipChangeTimer_->start(15000);
}

void MainWindow::onSnUpdatedForIpChange(const QString& sn)
{
    if (!ipChangeWaiting_ || sn != pendingIpSn_ || !mgr_) return;
    DeviceInfo dev;
    if (mgr_->getDevice(sn, dev) && dev.ip.toString() == pendingIpNew_)
        finishIpChange(true, tr("设备 [%1] 的 IP 已成功修改为 %2。").arg(sn, pendingIpNew_));
}

void MainWindow::onIpChangeTimeout()
{
    const QString finalMsg = ipAckAccepted_
        ? tr("设备 [%1] 已接受 IP 修改，但使用新 IP [%2] 重连超时，请检查网线或网段配置。").arg(pendingIpSn_, pendingIpNew_)
        : tr("等待设备 [%1] 使用新 IP [%2] 上线超时。").arg(pendingIpSn_, pendingIpNew_);
    if (uiCtrl_)
        uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                           + QString("[IPCFG-PC] final state=fail reason=%1")
                                 .arg(ipAckAccepted_ ? "reconnect_timeout" : "no_ack"));
    finishIpChange(false, finalMsg);
}

void MainWindow::onSetIpAckReceived(const QString& sn, const QString& status)
{
    if (!ipChangeWaiting_ || sn != pendingIpSn_) return;
    if (uiCtrl_)
        uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                           + QString("[IPCFG-PC] ack received sn=%1 status=%2").arg(sn, status));

    if (status == QLatin1String("accepted") || status == QLatin1String("applying")) {
        ipAckAccepted_ = true;
        // 设备已接受指令并开始切换IP，延长等待至20秒供设备重启网络
        if (ipChangeTimer_) ipChangeTimer_->start(20000);
        if (uiCtrl_) {
            uiCtrl_->notifyIpWaiting(tr("设备已接受 IP 修改请求，正在切换网络..."));
            uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                               + QString("[IPCFG-PC] accepted, begin reconnect by new_ip=%1").arg(pendingIpNew_));
        }
    } else if (status == QLatin1String("success")) {
        if (uiCtrl_)
            uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                               + "[IPCFG-PC] final state=success");
        finishIpChange(true, tr("设备 [%1] IP 修改成功：%2").arg(sn, pendingIpNew_));
    } else if (status == QLatin1String("failed")) {
        if (uiCtrl_)
            uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
                               + "[IPCFG-PC] final state=fail reason=device_rejected");
        finishIpChange(false, tr("设备 [%1] IP 修改失败（下位机返回 failed）。").arg(sn));
    }
}

void MainWindow::finishIpChange(bool ok, const QString& msg)
{
    ipChangeWaiting_ = false;
    ipAckAccepted_   = false;
    if (ipChangeTimer_) ipChangeTimer_->stop();
    if (uiCtrl_) {
        uiCtrl_->notifyIpDone(msg, ok);
        uiCtrl_->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ") + msg);
    }

    // IP 修改成功后，更新选中 SN 并自动重连
    if (ok && !pendingIpSn_.isEmpty()) {
        curSelectedSn_ = pendingIpSn_;
        // 延迟 1 秒等设备用新 IP 稳定后再拉流
        QTimer::singleShot(1000, this, [this](){
            openCameraForSelected(false);
        });
    }
}

// ── bindUiController ─────────────────────────────────────────────────────────
void MainWindow::bindUiController(UiController* ctrl)
{
    if (!ctrl) return;
    uiCtrl_ = ctrl;

    connect(ctrl, &UiController::requestOpenCamera, this, [this, ctrl](){
        ctrl->setConnecting(true);
        ctrl->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ") + tr("正在连接相机..."));
        on_action_openCamera_triggered();
        // 30 秒超时：若仍未收到第一帧则复原
        QTimer::singleShot(30000, this, [this, ctrl](){
            if (ctrl->connecting()) {
                ctrl->setConnecting(false);
                ctrl->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ") + tr("连接超时，请检查设备和网络"));
                doStopViewer();
            }
        });
    });
    connect(ctrl, &UiController::requestCloseCamera, this, [this, ctrl](){
        ctrl->setConnecting(false);
        ctrl->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ") + tr("断开相机连接"));
        on_action_closeCamera_triggered();
    });
    connect(ctrl, &UiController::requestStartRecord,   this, &MainWindow::on_action_startRecord_triggered);
    connect(ctrl, &UiController::requestStopRecord,    this, &MainWindow::on_action_stopRecord_triggered);
    connect(ctrl, &UiController::requestSnapshot,      this, &MainWindow::on_action_grap_triggered);
    connect(ctrl, &UiController::requestRefreshDevices, this, [this](){ if (mgr_) mgr_->start(7777, 8888); });
    connect(ctrl, &UiController::requestSelectDevice,  this, [this](const QString& sn){
        // 切换到不同相机时先停旧流，避免旧 viewer 占用时新流打不开
        if (viewer_ && curSelectedSn_ != sn) doStopViewer();
        curSelectedSn_ = sn;
        offlinePopupShown_.remove(sn);
        // 多相机模式：同步 CameraManager 选中状态（触发 onCameraSelected），并立即刷新设备名/IP
        if (cameraMgr_) cameraMgr_->setSelectedCamera(sn);
        if (uiCtrl_ && mgr_) {
            DeviceInfo dev;
            if (mgr_->getDevice(sn, dev)) {
                uiCtrl_->setDeviceName(sn);
                uiCtrl_->setDeviceIp(dev.ip.toString());
            }
        }
    });
    connect(ctrl, &UiController::requestOpenFolder, this, [this, ctrl](){
        // 打开实际配置的录像目录，避免写死默认路径导致打开错误位置
        QString dir = ctrl->recordSavePath();
        if (dir.isEmpty()) dir = currentRecordOptions_.recordPath;
        if (dir.isEmpty()) dir = "D:/SP_camera_record";
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    connect(ctrl, &UiController::brightnessChanged, this, [this, ctrl](){
        emit sendCameraExporeGain(curSelectedSn_, ctrl->exposureUs(), ctrl->brightness());
    });
    connect(ctrl, &UiController::exposureUsChanged, this, [this, ctrl](){
        emit sendCameraExporeGain(curSelectedSn_, ctrl->exposureUs(), ctrl->brightness());
    });
    connect(ctrl, &UiController::lensZoomChanged, this, [this, ctrl](){
        emit sendLensCmd(curSelectedSn_, "lensZoom", ctrl->lensZoom());
    });
    connect(ctrl, &UiController::lensFocusChanged, this, [this, ctrl](){
        emit sendLensCmd(curSelectedSn_, "lensFocus", ctrl->lensFocus());
    });
    connect(ctrl, &UiController::lensIrisChanged, this, [this, ctrl](){
        emit sendLensCmd(curSelectedSn_, "lensIris", ctrl->lensIris());
    });
    connect(ctrl, &UiController::requestToggleCrosshair, this, [this](bool en){
        // 多相机模式（包括单个相机）：设置到当前选中的相机视图
        if (cameraMgr_ && !curSelectedSn_.isEmpty()) {
            CameraView* cam = cameraMgr_->getCamera(curSelectedSn_);
            if (cam && cam->view()) {
                cam->view()->setCrosshairEnabled(en);
                return;
            }
        }
        // 后备方案：单相机模式的 view_
        if (view_) {
            view_->setCrosshairEnabled(en);
        }
    });

    connect(ctrl, &UiController::requestSetLed, this, [this, ctrl](bool en){
        if (curSelectedSn_.isEmpty() || !isControlOnline(curSelectedSn_)) {
            if (ctrl) {
                ctrl->showMessage(tr("提示"), tr("设备未连接，无法下发控制命令。"));
            }
            return;
        }
        const qint64 n = mgr_->sendSetLed(curSelectedSn_, en);
        ctrl->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
            + tr("LED %1").arg(en ? tr("开") : tr("关")) + QString(" bytes=%1").arg(n));
    });

    connect(ctrl, &UiController::requestSetTrigger, this, [this, ctrl](int mode){
        if (curSelectedSn_.isEmpty() || !isControlOnline(curSelectedSn_)) {
            if (ctrl) {
                ctrl->showMessage(tr("提示"), tr("设备未连接，无法下发控制命令。"));
                ctrl->handleTriggerTimeout(); // 解锁 UI
            }
            return;
        }
        const QString modeStr = (mode == 0) ? "software" : "hardware";
        const qint64 n = mgr_->sendSetTrigger(curSelectedSn_, modeStr);
        ctrl->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ")
            + tr("触发模式: %1").arg(modeStr) + QString(" bytes=%1").arg(n));
        if (triggerAckTimer_) triggerAckTimer_->start(5000); // 5s 超时保护
    });

    connect(ctrl, &UiController::noHardwareTriggerFallback, this, [this, ctrl](){
        qDebug("[TRIGGER_UI] show no hardware trigger dialog");
        if (ctrl) {
            ctrl->showMessage(tr("提示"), tr("当前相机不具备硬件触发功能，已退回软件触发。"));
        }
    });

    // 触发模式确认定时器（5s 超时保护）
    triggerAckTimer_ = new QTimer(this);
    triggerAckTimer_->setSingleShot(true);
    connect(triggerAckTimer_, &QTimer::timeout, this, [ctrl](){
        ctrl->handleTriggerTimeout();
    });

    // 解析下位机回传的 TRIGGER_STATUS
    connect(mgr_, &UdpDeviceManager::datagramReceived, this,
            [this, ctrl](const QString&, const QHostAddress& ip, quint16 port, const QByteArray& payload){
        // 只把 JSON 类报文转发到 UI 日志，心跳文本包跳过，避免日志刷屏
        if (payload.trimmed().startsWith('{')) {
            ctrl->appendLog(QString("[UDP_RAW] from=%1:%2 size=%3 data=%4")
                .arg(ip.toString()).arg(port).arg(payload.size())
                .arg(QString::fromUtf8(payload.left(100)).trimmed()));
        }
        const QJsonDocument doc = QJsonDocument::fromJson(payload);
        if (!doc.isObject()) return;
        const QJsonObject json = doc.object();
        if (json.value("cmd").toString() != "TRIGGER_STATUS") return;

        ctrl->appendLog(QString("[TRIGGER_UI] TRIGGER_STATUS: requested=%1 current=%2 fallback=%3")
            .arg(json["requested_mode"].toString(), json["current_mode"].toString())
            .arg(json["fallback"].toBool() ? "true" : "false"));

        if (triggerAckTimer_) triggerAckTimer_->stop();
        offlinePopupShown_[curSelectedSn_] = false;
        ctrl->handleTriggerStatus(json);
    });

    connect(myVideoRecorder, &VideoRecorder::recordingStarted, ctrl, [ctrl](const QString& path){
        ctrl->setRecording(true);
        ctrl->setRecordFileName(QFileInfo(path).fileName());
        ctrl->setRecordSegmentIndex(ctrl->recordSegmentIndex() + 1);
        ctrl->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ") + tr("开始录像：") + QFileInfo(path).fileName());
    });
    connect(myVideoRecorder, &VideoRecorder::recordingStopped, ctrl, [ctrl](const QString& path){
        ctrl->setRecording(false);
        ctrl->setRecordSegmentIndex(0);
        ctrl->setRecordSegmentElapsed("00:00");
        ctrl->setRecordTotalElapsed("00:00");
        ctrl->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ") + tr("录像已保存：") + QFileInfo(path).fileName());
    });
    // Reset isRecording_ when encoder init fails so the user can retry
    connect(myVideoRecorder, &VideoRecorder::recordingFailed, this, [this](const QString& reason){
        qWarning() << "[REC-STATE] recordingFailed, resetting isRecording_. reason=" << reason;
        isRecording_ = false;
    });
    connect(myVideoRecorder, &VideoRecorder::sendMSG2ui, ctrl, [ctrl](const QString& msg){
        ctrl->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ") + msg);
    });

    connect(devAliveTimer_, &QTimer::timeout, ctrl, [this, ctrl](){
        // 多相机模式：更新设备列表和选中相机状态
        if (cameraMgr_) {
            // 更新设备列表
            QList<QString> allSns = cameraMgr_->allCameraSns();
            ctrl->setDeviceList(allSns);
            ctrl->setSelectedSn(curSelectedSn_);

            // 刷新选中相机的设备名/IP（多相机分支此前不更新，导致切换后 IP 不变）
            if (!curSelectedSn_.isEmpty() && mgr_) {
                DeviceInfo selDev;
                if (mgr_->getDevice(curSelectedSn_, selDev)) {
                    ctrl->setDeviceName(curSelectedSn_);
                    ctrl->setDeviceIp(selDev.ip.toString());
                }
            }

            // 更新当前选中相机的连接状态和 FPS
            if (!curSelectedSn_.isEmpty()) {
                CameraView* cam = cameraMgr_->getCamera(curSelectedSn_);
                if (cam) {
                    qint64 now = QDateTime::currentMSecsSinceEpoch();
                    qint64 lastFrame = cam->lastFrameMs();
                    bool videoAlive = (lastFrame > 0 && (now - lastFrame) <= 1200);
                    // 设备在线以心跳为准，视频状态单独展示，避免视频被抢占/抖动时误报设备离线
                    bool devOnline = false;
                    if (mgr_) {
                        DeviceInfo selDev;
                        if (mgr_->getDevice(curSelectedSn_, selDev))
                            devOnline = (now - selDev.lastSeenMs) <= 10000;
                    }
                    ctrl->setRtspConnected(videoAlive);
                    ctrl->setDeviceOnline(devOnline);

                    if (videoAlive) {
                        ctrl->setCurrentFps(static_cast<int>(cam->currentFps()));
                    } else {
                        ctrl->setCurrentFps(0);
                    }
                }
            }
            return;
        }

        // 单相机模式逻辑
        DeviceInfo dev;
        const bool online = !curSelectedSn_.isEmpty() && isControlOnline(curSelectedSn_, &dev);
        ctrl->setDeviceOnline(online);
        ctrl->setRtspConnected(viewer_ != nullptr && lastFrameMs_ > 0
                               && (QDateTime::currentMSecsSinceEpoch() - lastFrameMs_) <= 1200);
        ctrl->setDeviceName(online ? dev.sn : (curSelectedSn_.isEmpty() ? tr("未连接") : curSelectedSn_));
        if (online) ctrl->setDeviceIp(dev.ip.toString());
        if (mgr_) ctrl->setDeviceList(mgr_->allSns());
        ctrl->setSelectedSn(curSelectedSn_);
        ctrl->setCurrentFps(lastFps_);
        // 收到第一帧后清除 connecting 状态
        if (ctrl->connecting() && lastFrameMs_ > 0
            && (QDateTime::currentMSecsSinceEpoch() - lastFrameMs_) <= 1200) {
            ctrl->setConnecting(false);
            ctrl->appendLog(QDateTime::currentDateTime().toString("[hh:mm:ss] ") + tr("相机连接成功，视频流已建立"));
        }
    });
}

// ── 关闭 ─────────────────────────────────────────────────────────────────────
void MainWindow::shutdownAllThreads()
{
    if (previewPullTimer_) previewPullTimer_->stop();
    if (devAliveTimer_)    devAliveTimer_->stop();
    if (ipChangeTimer_)    ipChangeTimer_->stop();

    if (viewer_) {
        RtspViewerQt* v = viewer_; viewer_ = nullptr;
        v->stop(); v->quit(); v->wait(2000); v->deleteLater();
    }
    if (recThread_) {
        if (isRecording_ && myVideoRecorder) {
            QProgressDialog dlg(tr("正在保存录像..."), QString(), 0, 0, this);
            dlg.setWindowModality(Qt::WindowModal);
            dlg.setCancelButton(nullptr); dlg.show();
            QApplication::processEvents();
            QMetaObject::invokeMethod(myVideoRecorder, "stopRecording", Qt::BlockingQueuedConnection);
        }
        recThread_->quit(); recThread_->wait(5000); recThread_ = nullptr;
    }
    g_dropUntilMs.remove(this); g_previewLoopOn.remove(this);
    g_noFrameStreak.remove(this); g_lastNewFrameMs.remove(this);
    g_streamStartMs.remove(this); g_viewerStartMs.remove(this);
    offlinePopupShown_.clear();
}

// ── 多相机槽函数实现 ─────────────────────────────────────────────────────────
void MainWindow::onCameraSelected(const QString& sn)
{
    qInfo() << "[MultiCam] Camera selected:" << sn;
    qDebug() << "[MainWindow] onCameraSelected called, SN:" << sn << "videoGrid_:" << videoGrid_;

    curSelectedSn_ = sn;

    if (videoGrid_) {
        qDebug() << "[MainWindow] Calling videoGrid_->setSelectedCamera(" << sn << ")";
        videoGrid_->setSelectedCamera(sn);
    }

    // 更新 UI 状态：连接状态、FPS、设备信息
    if (uiCtrl_ && cameraMgr_) {
        CameraView* cam = cameraMgr_->getCamera(sn);
        if (cam) {
            // 更新连接状态（基于最后帧时间戳）
            qint64 now = QDateTime::currentMSecsSinceEpoch();
            qint64 lastFrame = cam->lastFrameMs();
            bool videoAlive = (lastFrame > 0 && (now - lastFrame) <= 1200);
            uiCtrl_->setRtspConnected(videoAlive);

            // 更新 FPS
            if (videoAlive) {
                uiCtrl_->setCurrentFps(static_cast<int>(cam->currentFps()));
            } else {
                uiCtrl_->setCurrentFps(0);
            }

            // 更新设备名称和 IP
            if (mgr_) {
                DeviceInfo dev;
                if (mgr_->getDevice(sn, dev)) {
                    uiCtrl_->setDeviceName(sn);
                    uiCtrl_->setDeviceIp(dev.ip.toString());
                    uiCtrl_->setDeviceOnline(true);
                }
            }

            qDebug() << "[MainWindow] Updated UI for selected camera:" << sn
                     << "videoAlive=" << videoAlive
                     << "fps=" << cam->currentFps();
        }
    }
}

void MainWindow::onActiveStreamingCountChanged(int count)
{
    qInfo() << "[MultiCam] Active streaming count changed:" << count;

    if (cameraMgr_ && videoGrid_) {
        // 获取所有活跃拉流的相机 SN 列表
        QList<QString> activeSns = cameraMgr_->activeStreamingSns();

        // 更新视频网格布局
        videoGrid_->updateLayout(activeSns);
    }

    // 更新当前选中相机的 UI 状态（连接状态和 FPS）
    if (uiCtrl_ && !curSelectedSn_.isEmpty() && cameraMgr_) {
        CameraView* cam = cameraMgr_->getCamera(curSelectedSn_);
        if (cam) {
            qint64 now = QDateTime::currentMSecsSinceEpoch();
            qint64 lastFrame = cam->lastFrameMs();
            bool videoAlive = (lastFrame > 0 && (now - lastFrame) <= 1200);
            uiCtrl_->setRtspConnected(videoAlive);

            if (videoAlive) {
                uiCtrl_->setCurrentFps(static_cast<int>(cam->currentFps()));
            } else {
                uiCtrl_->setCurrentFps(0);
            }
        }
    }
}

void MainWindow::onCameraLogMessage(const QString& sn, const QString& msg)
{
    // 过滤 [GST] 类型的日志信息
    if (msg.contains("[GST]", Qt::CaseInsensitive)) {
        return;
    }

    if (uiCtrl_) {
        QString logMsg = QString("[%1] %2").arg(sn).arg(msg);
        uiCtrl_->appendLog(logMsg);
    }
}
