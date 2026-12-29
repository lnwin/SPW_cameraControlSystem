#include "videorecorder.h"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QDebug>
#include <QMutexLocker>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>     // av_gettime_relative
#include <libswscale/swscale.h>
}
// ========== 构造 / 析构 ==========

VideoRecorder::VideoRecorder(QObject* parent)
    : QObject(parent)
{
}

VideoRecorder::~VideoRecorder()
{
    QMutexLocker lk(&mutex_);
    if (encoderOpened_) {
        closeEncoderLocked();
    }
}

// ========== 路径配置 ==========

void VideoRecorder::receiveRecordOptions(myRecordOptions myOptions)
{
    QMutexLocker lk(&mutex_);

    videoRootDir_    = myOptions.recordPath;
    snapshotRootDir_ = myOptions.capturePath;

    myCaptureType = static_cast<ImageFormat>(myOptions.capturType);
    myRecordType  = static_cast<VideoContainer>(myOptions.recordType);

    currentOptions_.container = myRecordType;
    // fps/bitrate 仍用 currentOptions_ 默认（你需要的话可在 myRecordOptions 里补字段再同步）

    qDebug() << "[VideoRecorder] receiveRecordOptions:"
             << "videoRootDir =" << videoRootDir_
             << "snapshotRootDir =" << snapshotRootDir_
             << "captureType =" << int(myCaptureType)
             << "recordType =" << int(myRecordType)
             << "fps =" << currentOptions_.fps
             << "bitrateKbps =" << currentOptions_.bitrateKbps;
}

// ========== 单帧保存 ==========

void VideoRecorder::receiveFrame2Save(QImage img)
{
    QMutexLocker lk(&mutex_);
    if (img.isNull()) {
        qWarning() << "[VideoRecorder] receiveFrame2Save: empty image, skip.";
        return;
    }
    const QImage& ref = img;

    if (snapshotRootDir_.isEmpty()) {
        emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + tr("单帧保存失败：截图根目录未设置"));
        return;
    }

    ImageFormat fmt = myCaptureType;
    QString path = makeSnapshotFilePathLocked(fmt);
    if (path.isEmpty()) {
        emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + tr("单帧保存失败：生成文件路径失败"));
        return;
    }

    const char* fmtStr = imageFormatToQtString(fmt);
    if (!ref.save(path, fmtStr)) {
        emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + tr("单帧保存失败：%1").arg(path));
        return;
    }

    emit snapshotSaved(path);
    emit sendMSG2ui(QStringLiteral("[VideoRecorder] saved snapshot to %1").arg(path));
}

// ========== 录制帧输入 ==========

void VideoRecorder::receiveFrame2Record(QImage img)
{
    QMutexLocker lk(&mutex_);

    if (!recording_) { emit frameConsumed(); return; }
    if (img.isNull()) { emit frameConsumed(); return; }

    if (!encoderOpened_) {
        frameIndex_ = 0;
        lastPtsMs_ = 0;
        recStartUs_ = 0;
        lastDurationUpdateMs_ = 0;  // 重置时长更新计数器

        if (!openEncoderLockedForImage(img)) {
            recording_ = false;
            encoderOpened_ = false;
            const QString r = tr("视频录制初始化失败（编码器打开失败，请检查路径/磁盘/H264支持）");
            qWarning() << "[REC-START-FAIL]" << r;
            emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + r);
            emit recordingFailed(r);   // ← notify MainWindow to reset isRecording_
            emit frameConsumed();
            return;
        }

        encoderOpened_ = true;
        emit recordingStarted(currentRecordingPath_);
        emit recordingDurationUpdate(0, 0);  // 开始录像时重置时长为0
    } else if (lastPtsMs_ >= kMaxSegmentMs) {
        // 超过 10 秒，切换到新文件
        QString finishedPath = currentRecordingPath_;

        // 累加总录像时长
        totalRecordedMs_ += lastPtsMs_;

        // flush & 关闭旧文件
        avcodec_send_frame(codecCtx_, nullptr);
        while (true) {
            int r = avcodec_receive_packet(codecCtx_, pkt_);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) break;
            if (r < 0) break;
            pkt_->duration = qMax<int64_t>(1, (int64_t)(1000.0 / encFps_));
            av_packet_rescale_ts(pkt_, codecCtx_->time_base, videoStream_->time_base);
            pkt_->stream_index = videoStream_->index;
            av_interleaved_write_frame(fmtCtx_, pkt_);
            av_packet_unref(pkt_);
        }
        closeEncoderLocked();
        emit recordingStopped(finishedPath);
        emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + tr("录像已保存到：%1").arg(finishedPath));

        // 立即开新文件
        frameIndex_ = 0;
        lastPtsMs_ = 0;
        recStartUs_ = 0;
        lastDurationUpdateMs_ = 0;  // 重置时长更新计数器
        if (!openEncoderLockedForImage(img)) {
            recording_ = false;
            encoderOpened_ = false;
            const QString r = tr("新段录制初始化失败");
            qWarning() << "[REC-START-FAIL]" << r;
            emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + r);
            emit recordingFailed(r);
            emit frameConsumed();
            return;
        }
        encoderOpened_ = true;
        emit recordingStarted(currentRecordingPath_);
    }

    if (!encodeImageLocked(img)) {
        // 写入失败（磁盘满/存储设备异常等）：必须结束本次录像并通知上层，
        // 否则会停留在录制状态且每帧重复报错。
        const QString failedPath = currentRecordingPath_;
        const QString r = tr("录像写入失败（存储设备异常或磁盘空间不足），已停止录像");
        qWarning().noquote() << "[REC-WRITE-FAIL]" << r << failedPath;
        closeEncoderLocked();
        recording_ = false;
        encoderOpened_ = false;
        currentRecordingPath_.clear();
        if (!failedPath.isEmpty()) emit recordingStopped(failedPath);
        emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + r);
        emit recordingFailed(r);
        emit frameConsumed();
        return;
    }

    // 每秒发送一次时长更新（用于更新 UI 的录像时长显示）
    if (lastPtsMs_ - lastDurationUpdateMs_ >= 1000) {
        int segmentSec = static_cast<int>(lastPtsMs_ / 1000);
        int totalSec = static_cast<int>((totalRecordedMs_ + lastPtsMs_) / 1000);
        emit recordingDurationUpdate(segmentSec, totalSec);
        lastDurationUpdateMs_ = lastPtsMs_;
    }

    emit frameConsumed();
}

// ========== 路径生成 ==========

QString VideoRecorder::makeVideoFilePathLocked(const VideoOptions& opt) const
{
    if (videoRootDir_.isEmpty())
        return QString();

    const QDate today = QDate::currentDate();
    const QString dateStr = today.toString("yyyy-MM-dd");

    QDir root(videoRootDir_);
    if (!root.exists()) {
        if (!root.mkpath(".")) {
            qWarning() << "[VideoRecorder] mkpath video root failed:" << videoRootDir_;
            return QString();
        }
    }

    // 先创建日期子目录
    QDir dateDir(root.filePath(dateStr));
    if (!dateDir.exists()) {
        if (!dateDir.mkpath(".")) {
            qWarning() << "[VideoRecorder] mkpath date dir failed:" << dateDir.absolutePath();
            return QString();
        }
    }

    // 如果设置了 SN，在日期目录下创建 SN 子目录
    QDir snDir = dateDir;
    if (!sn_.isEmpty()) {
        snDir = QDir(dateDir.filePath(sn_));
        if (!snDir.exists()) {
            if (!snDir.mkpath(".")) {
                qWarning() << "[VideoRecorder] mkpath video SN dir failed:" << snDir.absolutePath();
                return QString();
            }
        }
    }

    const QDateTime now = QDateTime::currentDateTime();
    const QString prefix = now.toString("yyyy-MM-dd_hh-mm-ss");
    const QString ext = containerToExtension(opt.container);

    return snDir.filePath(prefix + "." + ext);
}

QString VideoRecorder::makeSnapshotFilePathLocked(ImageFormat fmt) const
{
    if (snapshotRootDir_.isEmpty())
        return QString();

    const QDate today = QDate::currentDate();
    const QString dateStr = today.toString("yyyy-MM-dd");

    QDir root(snapshotRootDir_);
    if (!root.exists()) {
        if (!root.mkpath(".")) {
            qWarning() << "[VideoRecorder] mkpath snapshot root failed:" << snapshotRootDir_;
            return QString();
        }
    }

    // 先创建日期子目录
    QDir dateDir(root.filePath(dateStr));
    if (!dateDir.exists()) {
        if (!dateDir.mkpath(".")) {
            qWarning() << "[VideoRecorder] mkpath snapshot date dir failed:" << dateDir.absolutePath();
            return QString();
        }
    }

    // 如果设置了 SN，在日期目录下创建 SN 子目录
    QDir snDir = dateDir;
    if (!sn_.isEmpty()) {
        snDir = QDir(dateDir.filePath(sn_));
        if (!snDir.exists()) {
            if (!snDir.mkpath(".")) {
                qWarning() << "[VideoRecorder] mkpath snapshot SN dir failed:" << snDir.absolutePath();
                return QString();
            }
        }
    }

    const QDateTime now = QDateTime::currentDateTime();
    const QString prefix = now.toString("yyyy-MM-dd_hh-mm-ss_zzz");

    QString ext = "png";
    if (fmt == ImageFormat::JPG) ext = "jpg";
    else if (fmt == ImageFormat::BMP) ext = "bmp";

    return snDir.filePath(prefix + "." + ext);
}

const char* VideoRecorder::imageFormatToQtString(ImageFormat fmt)
{
    switch (fmt) {
    case ImageFormat::PNG: return "PNG";
    case ImageFormat::JPG: return "JPG";
    case ImageFormat::BMP: return "BMP";
    }
    return "PNG";
}

QString VideoRecorder::containerToExtension(VideoContainer c)
{
    switch (c) {
    case VideoContainer::MP4: return QStringLiteral("mp4");
    case VideoContainer::AVI: return QStringLiteral("avi");
    }
    return QStringLiteral("mp4");
}

// ========== start/stop ==========

void VideoRecorder::startRecording()
{
    QMutexLocker lk(&mutex_);

    qInfo() << "[REC-STATE] startRecording called: recording_=" << recording_
            << "encoderOpened_=" << encoderOpened_
            << "videoRootDir_=" << videoRootDir_;

    if (videoRootDir_.isEmpty()) {
        const QString r = tr("视频根目录未设置");
        qWarning() << "[REC-START-FAIL]" << r;
        emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + r);
        emit recordingFailed(r);
        return;
    }
    if (recording_) {
        qWarning() << "[REC-START-FAIL] already recording, ignore";
        emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + tr("当前已在录制中"));
        return;
    }

    currentOptions_.container = myRecordType;

    if (currentOptions_.container == VideoContainer::AVI) {
        emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + tr("AVI 容器兼容性较差，已自动切换为 MP4"));
        currentOptions_.container = VideoContainer::MP4;
    }

    recording_ = true;
    encoderOpened_ = false;
    currentRecordingPath_.clear();
    totalRecordedMs_ = 0;  // 重置总录像时长

    qInfo() << "[REC-STATE] startRecording done: recording_=true, waiting first frame to open encoder";
    emit sendMSG2ui(QStringLiteral("[VideoRecorder] startRecording"));
}

void VideoRecorder::stopRecording()
{
    QMutexLocker lk(&mutex_);

    if (!recording_) return;

    // flush
    if (encoderOpened_ && codecCtx_) {
        avcodec_send_frame(codecCtx_, nullptr);

        while (true) {
            int ret = avcodec_receive_packet(codecCtx_, pkt_);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
            if (ret < 0) break;

            // packet duration（毫秒 time_base）
            pkt_->duration = qMax<int64_t>(1, (int64_t)(1000.0 / encFps_));

            av_packet_rescale_ts(pkt_, codecCtx_->time_base, videoStream_->time_base);
            pkt_->stream_index = videoStream_->index;
            av_interleaved_write_frame(fmtCtx_, pkt_);
            av_packet_unref(pkt_);
        }
    }

    QString finishedPath = currentRecordingPath_;
    closeEncoderLocked();

    recording_ = false;
    encoderOpened_ = false;
    currentRecordingPath_.clear();

    if (!finishedPath.isEmpty()) {
        emit recordingStopped(finishedPath);
        emit sendMSG2ui(QStringLiteral("[VideoRecorder] ") + tr("录像已保存到：%1").arg(finishedPath));
    }
}

// ========== 核心：打开编码器 ==========

bool VideoRecorder::openEncoderLockedForImage(const QImage &img)
{
    static bool ffInited = false;
    if (!ffInited) {
        av_log_set_level(AV_LOG_ERROR);
        avformat_network_init();
        ffInited = true;
    }

    encWidth_  = img.width();
    encHeight_ = img.height();
    if (encWidth_ <= 0 || encHeight_ <= 0) {
        qWarning() << "[VideoRecorder] invalid frame size" << encWidth_ << "x" << encHeight_;
        return false;
    }
    if (encWidth_ != 1920 || encHeight_ != 1080)
        qWarning() << "[VideoRecorder] unexpected frame size" << encWidth_ << "x" << encHeight_ << "(expected 1920x1080)";

    encFps_    = (currentOptions_.fps > 0) ? currentOptions_.fps : 25.0;

    currentRecordingPath_ = makeVideoFilePathLocked(currentOptions_);
    if (currentRecordingPath_.isEmpty()) {
        qWarning() << "[VideoRecorder] makeVideoFilePathLocked failed.";
        return false;
    }

    int ret = avformat_alloc_output_context2(
        &fmtCtx_, nullptr, nullptr,
        currentRecordingPath_.toUtf8().constData()
        );
    if (!fmtCtx_) {
        qWarning() << "[VideoRecorder] avformat_alloc_output_context2 failed, ret =" << ret;
        return false;
    }

    // codec：MP4 走 H264
    AVCodecID codecId = AV_CODEC_ID_H264;

    // 如果你未来要真的支持 AVI，把 startRecording 的强制 MP4 去掉，然后这里用 MPEG4：
    // if (currentOptions_.container == VideoContainer::AVI) codecId = AV_CODEC_ID_MPEG4;

    const AVCodec *codec = avcodec_find_encoder(codecId);
    if (!codec) {
        qWarning() << "[VideoRecorder] cannot find encoder.";
        closeEncoderLocked();
        return false;
    }

    videoStream_ = avformat_new_stream(fmtCtx_, codec);
    if (!videoStream_) {
        qWarning() << "[VideoRecorder] avformat_new_stream failed.";
        closeEncoderLocked();
        return false;
    }
    videoStream_->id = fmtCtx_->nb_streams - 1;

    codecCtx_ = avcodec_alloc_context3(codec);
    if (!codecCtx_) {
        qWarning() << "[VideoRecorder] avcodec_alloc_context3 failed.";
        closeEncoderLocked();
        return false;
    }

    codecCtx_->codec_id = codecId;
    codecCtx_->width    = encWidth_;
    codecCtx_->height   = encHeight_;
    codecCtx_->pix_fmt  = AV_PIX_FMT_YUV420P;
    codecCtx_->bit_rate = (int64_t)currentOptions_.bitrateKbps * 1000LL;

    // 关键修复：用毫秒 time_base，后续 pts 用真实时间（避免时长漂）
    codecCtx_->time_base = AVRational{1, 1000}; // 1 tick = 1ms
    codecCtx_->framerate = AVRational{(int)encFps_, 1};

    codecCtx_->gop_size = 25;  // 每 25 帧一个 I 帧（降低 CPU 负荷，防止长时降频）
    codecCtx_->max_b_frames = 0;
    // 限制 libx264 线程数：默认 auto 在高核数机器上会为每路分配大量线程池内存
    // （实测 2 路录像启动瞬间工作集约 1.5GB），4 线程足以编码 1080p25 veryfast。
    codecCtx_->thread_count = 4;

    if (codecCtx_->codec_id == AV_CODEC_ID_H264) {
        av_opt_set(codecCtx_->priv_data, "preset", "veryfast", 0);
    }

    if (fmtCtx_->oformat->flags & AVFMT_GLOBALHEADER) {
        codecCtx_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }

    ret = avcodec_open2(codecCtx_, codec, nullptr);
    if (ret < 0) {
        qWarning() << "[VideoRecorder] avcodec_open2 failed, ret =" << ret;
        closeEncoderLocked();
        return false;
    }

    ret = avcodec_parameters_from_context(videoStream_->codecpar, codecCtx_);
    if (ret < 0) {
        qWarning() << "[VideoRecorder] avcodec_parameters_from_context failed, ret =" << ret;
        closeEncoderLocked();
        return false;
    }

    // stream 时间基/帧率提示（播放器推时长更稳）
    videoStream_->time_base = codecCtx_->time_base;
    videoStream_->avg_frame_rate = AVRational{(int)encFps_, 1};
    videoStream_->r_frame_rate   = AVRational{(int)encFps_, 1};

    // frame / packet
    frame_ = av_frame_alloc();
    pkt_   = av_packet_alloc();
    if (!frame_ || !pkt_) {
        qWarning() << "[VideoRecorder] alloc frame/packet failed.";
        closeEncoderLocked();
        return false;
    }

    frame_->format = codecCtx_->pix_fmt;
    frame_->width  = codecCtx_->width;
    frame_->height = codecCtx_->height;

    ret = av_frame_get_buffer(frame_, 32);
    if (ret < 0) {
        qWarning() << "[VideoRecorder] av_frame_get_buffer failed, ret =" << ret;
        closeEncoderLocked();
        return false;
    }

    // BGRA 直接送 sws，省掉每帧 convertToFormat(RGB888)
    swsCtx_ = sws_getContext(encWidth_, encHeight_, AV_PIX_FMT_BGRA,
                             encWidth_, encHeight_, AV_PIX_FMT_YUV420P,
                             SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!swsCtx_) {
        qWarning() << "[VideoRecorder] sws_getContext failed.";
        closeEncoderLocked();
        return false;
    }

    if (!(fmtCtx_->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&fmtCtx_->pb, currentRecordingPath_.toUtf8().constData(), AVIO_FLAG_WRITE);
        if (ret < 0) {
            qWarning() << "[VideoRecorder] avio_open failed, ret =" << ret;
            closeEncoderLocked();
            return false;
        }
    }

    // MP4 faststart（可选，增强兼容性）
    AVDictionary* muxOpts = nullptr;
    if (currentOptions_.container == VideoContainer::MP4) {
        av_dict_set(&muxOpts, "movflags", "+faststart", 0);
    }

    ret = avformat_write_header(fmtCtx_, &muxOpts);
    av_dict_free(&muxOpts);

    if (ret < 0) {
        qWarning() << "[VideoRecorder] avformat_write_header failed, ret =" << ret;
        closeEncoderLocked();
        return false;
    }
    headerWritten_ = true;

    // 初始化真实时间基准
    recStartUs_ = (qint64)av_gettime_relative();
    lastPtsMs_ = 0;

    qDebug().noquote() << "[VideoRecorder] start writing to " << currentRecordingPath_
                       << "enc=" << encWidth_ << "x" << encHeight_
                       << "fps(meta)=" << encFps_;
    return true;
}

// ========== 核心：编码一帧 ==========

bool VideoRecorder::encodeImageLocked(const QImage &img)
{
    if (!fmtCtx_ || !codecCtx_ || !frame_ || !swsCtx_ || !videoStream_)
        return false;

    // 确保 BGRA（与 sws 输入格式一致，省掉 RGB888 转换）
    QImage src = img;
    if (src.format() != QImage::Format_ARGB32 && src.format() != QImage::Format_ARGB32_Premultiplied)
        src = src.convertToFormat(QImage::Format_ARGB32);

    if (src.isNull() || src.width() != encWidth_ || src.height() != encHeight_) {
        qWarning() << "[VideoRecorder] unexpected frame size"
                   << src.width() << "x" << src.height()
                   << "expected" << encWidth_ << "x" << encHeight_;
        return false;
    }

    // 关键修复2：复用 AVFrame 前必须可写（避免偶发黑帧）
    int ret = av_frame_make_writable(frame_);
    if (ret < 0) {
        qWarning() << "[VideoRecorder] av_frame_make_writable failed, ret =" << ret;
        return false;
    }

    const uint8_t *srcData[1] = { src.bits() };
    int srcStride[1]          = { src.bytesPerLine() };

    // BGRA -> YUV420P
    ret = sws_scale(swsCtx_,
                    srcData, srcStride,
                    0, encHeight_,
                    frame_->data, frame_->linesize);
    if (ret <= 0) {
        qWarning() << "[VideoRecorder] sws_scale failed, ret =" << ret;
        return false;
    }

    // 关键修复3：真实时间 PTS（毫秒），解决“10秒显示1分钟”
    if (recStartUs_ <= 0) recStartUs_ = (qint64)av_gettime_relative();
    qint64 nowUs = (qint64)av_gettime_relative();
    qint64 ms = (nowUs - recStartUs_) / 1000;   // 毫秒

    // 单调递增（避免相等/倒退导致播放器时长计算异常）
    if (ms <= lastPtsMs_) ms = lastPtsMs_ + 1;
    lastPtsMs_ = ms;

    frame_->pts = (int64_t)ms;

    // 4) 编码
    ret = avcodec_send_frame(codecCtx_, frame_);
    if (ret < 0) {
        qWarning() << "[VideoRecorder] avcodec_send_frame failed, ret =" << ret;
        return false;
    }

    while (true) {
        ret = avcodec_receive_packet(codecCtx_, pkt_);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
            break;
        if (ret < 0) {
            qWarning() << "[VideoRecorder] avcodec_receive_packet failed, ret =" << ret;
            return false;
        }

        // 给 packet 补 duration（毫秒 time_base）
        pkt_->duration = qMax<int64_t>(1, (int64_t)(1000.0 / encFps_));

        av_packet_rescale_ts(pkt_, codecCtx_->time_base, videoStream_->time_base);
        pkt_->stream_index = videoStream_->index;

        ret = av_interleaved_write_frame(fmtCtx_, pkt_);
        av_packet_unref(pkt_);
        if (ret < 0) {
            qWarning() << "[VideoRecorder] av_interleaved_write_frame failed, ret =" << ret;
            return false;
        }
    }

    frameIndex_++;
    return true;
}

// ========== 关闭编码器 ==========

void VideoRecorder::closeEncoderLocked()
{
    if (fmtCtx_ && headerWritten_) {
        av_write_trailer(fmtCtx_);
    }
    headerWritten_ = false;

    if (swsCtx_) {
        sws_freeContext(swsCtx_);
        swsCtx_ = nullptr;
    }

    if (frame_) {
        av_frame_free(&frame_);
        frame_ = nullptr;
    }

    if (pkt_) {
        av_packet_free(&pkt_);
        pkt_ = nullptr;
    }

    if (codecCtx_) {
        avcodec_free_context(&codecCtx_);
        codecCtx_ = nullptr;
    }

    if (fmtCtx_) {
        if (!(fmtCtx_->oformat->flags & AVFMT_NOFILE) && fmtCtx_->pb) {
            avio_closep(&fmtCtx_->pb);
        }
        avformat_free_context(fmtCtx_);
        fmtCtx_ = nullptr;
    }

    videoStream_ = nullptr;

    recStartUs_ = 0;
    lastPtsMs_ = 0;

    qDebug() << "[VideoRecorder] encoder closed.";
}
