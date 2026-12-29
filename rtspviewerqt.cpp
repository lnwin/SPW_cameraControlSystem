// rtspviewerqt.cpp  (FULL REPLACEABLE FILE)
// Windows/Qt + GStreamer RTSP client (TCP/UDP adaptive) + sample-interval jitter stats.
//
// Stability upgrades WITHOUT lowering latency:
// - Force rtspsrc pad selection via "rtspsrc name=src ... src. !" to avoid linking to wrong pad (NO VIDEO bug).
// - Add isolation queue after rtspsrc.
// - appsink max-buffers=2 (drop=true) to tolerate short copy/UI jitter.
// - pullTimeout 40ms reduces busy polling jitter (does not add media latency).
// - nominalGap derived from negotiated caps framerate.
//
// Reconnect on ERROR/EOS or prolonged no-sample.

#include "rtspviewerqt.h"

#include <QElapsedTimer>
#include <QDateTime>
#include <QThread>
#include <QDebug>
#include <cstring>
#include <algorithm>
#include <functional>
#include <mutex>
#include <array>
#include <vector>
#include <cmath>

extern "C" {
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
}

// 把所有硬件视频解码器（klass 含 "Hardware"：d3d11/d3d12/nvcodec/qsv/amf 等）rank 降为 NONE。
// 仅影响本进程内存中的 registry，不落盘。这样即使走 decodebin 兜底，
// 自动选型也只会选到软解，杜绝任何 GPU 显存分配。
static void demoteHardwareVideoDecoders()
{
    GList* list = gst_element_factory_list_get_elements(
        (GstElementFactoryListType)(GST_ELEMENT_FACTORY_TYPE_DECODER |
                                    GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO),
        GST_RANK_MARGINAL);
    int demoted = 0;
    for (GList* l = list; l; l = l->next) {
        GstElementFactory* f = GST_ELEMENT_FACTORY(l->data);
        const gchar* klass = gst_element_factory_get_metadata(f, GST_ELEMENT_METADATA_KLASS);
        if (klass && strstr(klass, "Hardware")) {
            gst_plugin_feature_set_rank(GST_PLUGIN_FEATURE(f), GST_RANK_NONE);
            ++demoted;
        }
    }
    gst_plugin_feature_list_free(list);
    qInfo("[GST] demoted %d hardware video decoders to RANK_NONE (software decode only)", demoted);
}

static void gst_init_once()
{
    static std::once_flag f;
    std::call_once(f, []{
        gst_init(nullptr, nullptr);
        demoteHardwareVideoDecoders();
    });
}

static inline QString qstr(const char* s){ return QString::fromUtf8(s ? s : ""); }

static QString capsToString(GstCaps* caps)
{
    if (!caps) return {};
    gchar* s = gst_caps_to_string(caps);
    QString out = qstr(s);
    if (s) g_free(s);
    return out;
}

static bool hasFactory(const char* name)
{
    GstElementFactory* f = gst_element_factory_find(name);
    if (f) { gst_object_unref(f); return true; }
    return false;
}

static void pump_bus(GstElement* pipeline,
                     const std::function<void(const QString&)>& logFn,
                     bool* needReconnect)
{
    GstBus* bus = gst_element_get_bus(pipeline);
    while (gst_bus_have_pending(bus)) {
        GstMessage* msg = gst_bus_pop(bus);
        if (!msg) break;

        switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_ERROR: {
            GError* err = nullptr;
            gchar* dbg = nullptr;
            gst_message_parse_error(msg, &err, &dbg);
            logFn(QString("[GST][ERR] %1 | %2")
                      .arg(qstr(err ? err->message : ""))
                      .arg(qstr(dbg)));
            if (err) g_error_free(err);
            if (dbg) g_free(dbg);
            if (needReconnect) *needReconnect = true;
        } break;
        case GST_MESSAGE_EOS: {
            logFn("[GST][EOS] end of stream");
            if (needReconnect) *needReconnect = true;
        } break;
        case GST_MESSAGE_WARNING: {
            GError* err = nullptr;
            gchar* dbg = nullptr;
            gst_message_parse_warning(msg, &err, &dbg);
            logFn(QString("[GST][WRN] %1 | %2")
                      .arg(qstr(err ? err->message : ""))
                      .arg(qstr(dbg)));
            if (err) g_error_free(err);
            if (dbg) g_free(dbg);
        } break;
        case GST_MESSAGE_STATE_CHANGED: {
            if (GST_MESSAGE_SRC(msg) == GST_OBJECT(pipeline)) {
                GstState oldS, newS, pend;
                gst_message_parse_state_changed(msg, &oldS, &newS, &pend);
                logFn(QString("[GST] state: %1 -> %2")
                          .arg(gst_element_state_get_name(oldS))
                          .arg(gst_element_state_get_name(newS)));
            }
        } break;
        default:
            break;
        }

        gst_message_unref(msg);
    }
    gst_object_unref(bus);
}

// -------------------------- Pipeline Builders (TCP/UDP adaptive) --------------------------
static constexpr int  kUdpRcvBufBytes = 16 * 1024 * 1024; // 16MB
// drop-on-latency 作用于 rtspjitterbuffer（RTP 域，按整帧丢弃，解码安全）
// 用于抑制长时延迟累积；如仍怀疑启动异常可临时置 false 回退。
static constexpr bool kDropOnLatency  = true;

// 传输协议自适应候选：
//   udp+tcp : 默认。rtspsrc 先试 UDP，SETUP 失败自动回退 TCP（兼容只支持 TCP 的服务端）
//   tcp     : 强制 TCP（UDP 被网络静默丢弃、管线 PLAYING 但收不到 RTP 时兜底）
//   udp     : 强制 UDP（TCP 连通但服务端只推 UDP 时兜底）
static const char* const kTransportCandidates[] = { "udp+tcp", "tcp", "udp" };
static constexpr int kTransportCandidateCount = 3;
// 管线进入 PLAYING 后等待首帧的上限，超过视为该传输方式不通，自动切换下一个候选
static constexpr int kFirstFrameTimeoutMs = 5000;
// 已出帧后无解码样本的判定上限：弱网断流时尽快重建管线（原实现为固定 250 次×40ms≈10s）
static constexpr int kNoSampleTimeoutMs = 3000;
// 会话连续出帧达到该数量才视为健康会话（25fps 约 5 秒），此时才重置重连退避，
// 避免反复“连上几帧就断”的会话把重连间隔一直压在最小值造成高频重连
static constexpr int kHealthySessionFrames = 125;
// 拆管线等待上限：现在全程软解，无需再等待历史 D3D11 资源释放，缩短以便快速重连
static constexpr int kTeardownWaitMs = 1000;
// RTSP 控制通道请求超时（微秒）。弱网拥塞下 5s 容易误判超时（Could not read from resource），放宽到 10s；
// 数据面断流由 kNoSampleTimeoutMs 负责检测，不受此值影响。
static constexpr int kRtspTimeoutUs = 10000000;

static QString makeRtspSrc(const QString& url, int latencyMs, const char* protocols)
{
    return QString(
               "rtspsrc name=src location=%1 protocols=%2 latency=%3 buffer-mode=auto "
               "udp-buffer-size=%4 do-retransmission=false drop-on-latency=%5 timeout=%6 "
               "src. ! ")
        .arg(url)
        .arg(QString::fromLatin1(protocols))
        .arg(latencyMs)
        .arg(kUdpRcvBufBytes)
        .arg(kDropOnLatency ? "true" : "false")
        .arg(kRtspTimeoutUs);
}

// 压缩域队列：绝不能 leaky（丢压缩帧会破坏 H264 参考链 → 绿屏/花屏）。
// leaky=no + 时间上限，满时对上游产生背压由 jitterbuffer 的 drop-on-latency 兜底。
static const char* kPostSrcQueue =
    "queue max-size-time=200000000 max-size-buffers=0 max-size-bytes=0 leaky=no";

// Pre-decode queue（同为压缩域，leaky=no）
static const char* kPreDecodeQueue =
    "queue max-size-time=200000000 max-size-buffers=0 max-size-bytes=0 min-threshold-time=0 leaky=no";

static QString build_hw_d3d11_pipeline_udp(const QString& url, int latencyMs, const char* protocols)
{
    return makeRtspSrc(url, latencyMs, protocols) +
           QString(
               "%1 "
               "! rtph264depay "
               "! h264parse "
               "! %2 "
               "! d3d11h264dec "
               "! d3d11convert "
               "! video/x-raw(memory:D3D11Memory),format=BGRA "
               "! d3d11download "
               "! video/x-raw,format=BGRA "
               "! queue leaky=downstream max-size-buffers=2 max-size-time=0 max-size-bytes=0 "
               "! appsink name=sink drop=true max-buffers=2 sync=false"
               ).arg(kPostSrcQueue)
                .arg(kPreDecodeQueue);
}

static QString build_sw_pipeline_udp(const QString& url, int latencyMs, const char* protocols, const char* decoder)
{
    return makeRtspSrc(url, latencyMs, protocols) +
           QString(
               "%1 "
               "! rtph264depay "
               "! h264parse "
               "! %2 "
               "! %3 "
               "! videoconvert "
               "! video/x-raw,format=BGRA "
               "! queue leaky=downstream max-size-buffers=2 max-size-time=0 max-size-bytes=0 "
               "! appsink name=sink drop=true max-buffers=2 sync=false"
               ).arg(kPostSrcQueue)
                .arg(kPreDecodeQueue)
                .arg(QLatin1String(decoder));
}

static QString build_fallback_decodebin_udp(const QString& url, int latencyMs, const char* protocols)
{
    return makeRtspSrc(url, latencyMs, protocols) +
           QString(
               "%1 "
               "! decodebin "
               "! videoconvert "
               "! video/x-raw,format=BGRA "
               "! queue leaky=downstream max-size-buffers=2 max-size-time=0 max-size-bytes=0 "
               "! appsink name=sink drop=true max-buffers=2 sync=false"
               ).arg(kPostSrcQueue);
}

// 分段轮询：每 100 ms 检查一次 stopFlag，使 stop() 能立即打断，
// 避免单次 2 s 阻塞调用导致 doStopViewer 的 wait() 超时。
static bool wait_playing_or_fail(GstElement* pipeline, int timeout_ms,
                                  QString& errOut, const std::atomic<bool>& stopFlag)
{
    constexpr int kStep = 100; // ms per poll
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        if (stopFlag.load(std::memory_order_acquire)) {
            errOut = "[GST] interrupted by stop";
            return false;
        }
        GstState state = GST_STATE_NULL, pending = GST_STATE_NULL;
        GstStateChangeReturn r = gst_element_get_state(
            pipeline, &state, &pending, (GstClockTime)kStep * GST_MSECOND);
        if (r == GST_STATE_CHANGE_FAILURE) {
            errOut = "[GST] state change failure";
            return false;
        }
        if (state == GST_STATE_PLAYING) return true;
        // PAUSED 允许：某些 pipeline 会短暂停留在此态，仅在超时末尾才接受
        if (state == GST_STATE_PAUSED && elapsed + kStep >= timeout_ms) return true;
        elapsed += kStep;
    }
    GstState state = GST_STATE_NULL, pending = GST_STATE_NULL;
    gst_element_get_state(pipeline, &state, &pending, 0);
    errOut = QString("[GST] not playing after %1ms, state=%2 pending=%3")
                 .arg(timeout_ms)
                 .arg(gst_element_state_get_name(state))
                 .arg(gst_element_state_get_name(pending));
    return (state == GST_STATE_PLAYING || state == GST_STATE_PAUSED);
}

// --------- jitter helpers ----------
static inline double clampd(double v, double lo, double hi){
    return std::max(lo, std::min(hi, v));
}

static double percentile_ms(std::vector<double>& v, double p01)
{
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const double p = clampd(p01, 0.0, 1.0);
    const double idx = p * (double)(v.size() - 1);
    const size_t i0 = (size_t)std::floor(idx);
    const size_t i1 = (size_t)std::ceil(idx);
    if (i0 == i1) return v[i0];
    const double t = idx - (double)i0;
    return v[i0] * (1.0 - t) + v[i1] * t;
}

static double caps_fps(const GstCaps* caps, double fallbackFps)
{
    if (!caps || gst_caps_is_empty(caps)) return fallbackFps;
    GstStructure* st = gst_caps_get_structure((GstCaps*)caps, 0);
    if (!st) return fallbackFps;

    int n = 0, d = 1;
    if (gst_structure_get_fraction(st, "framerate", &n, &d)) {
        if (d != 0 && n > 0) return (double)n / (double)d;
    }
    return fallbackFps;
}

// ---------------------------------------------------------------------------

RtspViewerQt::RtspViewerQt(QObject* parent)
    : QThread(parent)
{
    gst_init_once();
}

RtspViewerQt::~RtspViewerQt()
{
    stop();
    wait(1500);
}

void RtspViewerQt::setUrl(const QString& url)
{
    url_ = url;
}

void RtspViewerQt::stop()
{
    stopFlag_.store(true, std::memory_order_release);
    requestInterruption();
}

QImage RtspViewerQt::takeLatestFrameIfNew()
{
    const uint64_t cur = latestSeq_.load(std::memory_order_acquire);
    const uint64_t last = takenSeq_.load(std::memory_order_acquire);
    if (cur == 0 || cur == last) return {};

    std::lock_guard<std::mutex> lk(latestMtx_);
    const uint64_t cur2 = latestSeq_.load(std::memory_order_acquire);
    const uint64_t last2 = takenSeq_.load(std::memory_order_acquire);
    if (cur2 == 0 || cur2 == last2) return {};
    takenSeq_.store(cur2, std::memory_order_release);
    QImage ret = latest_;              // 浅拷贝 QImage 头（共享像素）
    latest_ = QImage();                // 释放 viewer 引用，帧池槽可尽早复用
    return ret;
}

void RtspViewerQt::run()
{
    if (url_.isEmpty()) {
        emit logLine("[GST] url is empty");
        return;
    }

    stopFlag_.store(false, std::memory_order_release);

    // 拉流线程活动心跳：正常循环每 40ms 刷新一次，重连退避最长 5s 刷新一次。
    // 外部看门狗（CameraView）据此判断线程是否卡死。
    auto touchActivity = [this]() {
        lastActivityMs_.store(QDateTime::currentMSecsSinceEpoch(), std::memory_order_release);
    };
    touchActivity();

    // 连续失败/无帧时指数退避重连，避免多客户端抢占场景下高频互抢
    int reconnectDelayMs = 200;

    // 传输方式自适应：0=udp+tcp(自动协商) 1=tcp 2=udp。
    // 本轮会话收不到首帧/握手失败时轮换到下一个候选，已出帧则保持当前方式重连。
    int transportIdx = 0;

RECONNECT:
    touchActivity();
    if (stopFlag_.load(std::memory_order_acquire) || isInterruptionRequested()) return;
    const char* transportProtocols = kTransportCandidates[transportIdx];
    const QString transportTag = QString::fromLatin1(transportProtocols);

    int latency = latencyMs_;
    if (latency <= 0) latency = 800;
    latency = std::clamp(latency, 500, 2000);

    // Only loop wait-time, not media latency.
    const GstClockTime pullTimeout = 40 * GST_MSECOND;

    // D3D11 硬解在长时间运行时因 NVIDIA 驱动 VRAM 延迟释放会阶梯式累积显存，
    // 最终触发驱动 OOM (error 6)。强制使用 avdec_h264 软解，CPU 占用约 8-15%，
    // 完全消除 GPU 显存增长，重连多少次显存都不变。
    // 注意：avdec_h264 来自 gstlibav.dll，部署包中未必存在；缺失时依次回退到
    // openh264dec（同为纯软解）。最后的 decodebin 兜底也只会选到软解，
    // 因为 gst_init_once() 已把全部硬件解码器 rank 降为 NONE。
    const bool haveBase =
        hasFactory("rtph264depay") &&
        hasFactory("h264parse") &&
        hasFactory("videoconvert");

    const char* swDecoder = nullptr;
    if (haveBase) {
        if (hasFactory("avdec_h264"))       swDecoder = "avdec_h264";
        else if (hasFactory("openh264dec")) swDecoder = "openh264dec";
    }

    QString pipeStr;
    QString decoderTag;

    if (swDecoder) {
        pipeStr = build_sw_pipeline_udp(url_, latency, transportProtocols, swDecoder);
        decoderTag = QLatin1String(swDecoder);
    } else {
        pipeStr = build_fallback_decodebin_udp(url_, latency, transportProtocols);
        decoderTag = "decodebin(fallback, sw-only)";
    }
    qInfo().noquote() << "[GST] decoder selected:" << decoderTag;

    emit logLine(QString("[GST] pipeline: %1").arg(pipeStr));
    emit logLine(QString("[GST] started (%1) | decoder=%2 | latency=%3ms | drop-on-latency=%4 | udpbuf=%5MB")
                     .arg(transportTag)
                     .arg(decoderTag)
                     .arg(latency)
                     .arg(kDropOnLatency ? "true" : "false")
                     .arg(kUdpRcvBufBytes / (1024 * 1024)));

    GError* err = nullptr;
    GstElement* pipeline = gst_parse_launch(pipeStr.toUtf8().constData(), &err);
    if (!pipeline) {
        emit logLine(QString("[GST] parse_launch failed: %1").arg(err ? qstr(err->message) : "unknown"));
        if (err) g_error_free(err);
        reconnectDelayMs = std::min(5000, reconnectDelayMs * 2);
        emit logLine(QString("[GST] reconnect backoff %1ms").arg(reconnectDelayMs));
        QThread::msleep(reconnectDelayMs);
        touchActivity();
        goto RECONNECT;
    }
    if (err) g_error_free(err);

    GstElement* sinkElem = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
    if (!sinkElem) {
        emit logLine("[GST] appsink not found");
        gst_object_unref(pipeline);
        reconnectDelayMs = std::min(5000, reconnectDelayMs * 2);
        emit logLine(QString("[GST] reconnect backoff %1ms").arg(reconnectDelayMs));
        QThread::msleep(reconnectDelayMs);
        touchActivity();
        goto RECONNECT;
    }

    GstAppSink* appsink = GST_APP_SINK(sinkElem);
    gst_app_sink_set_emit_signals(appsink, FALSE);
    gst_app_sink_set_drop(appsink, TRUE);
    gst_app_sink_set_max_buffers(appsink, 2);

    // Force caps to BGRA
    {
        GstCaps* caps = gst_caps_new_simple("video/x-raw",
                                            "format", G_TYPE_STRING, "BGRA",
                                            NULL);
        gst_app_sink_set_caps(appsink, caps);
        gst_caps_unref(caps);
    }

    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    touchActivity();

    QString stateErr;
    if (!wait_playing_or_fail(pipeline, 8000, stateErr, stopFlag_)) {
        touchActivity();
        emit logLine(QString("[GST] failed to reach PLAYING: %1").arg(stateErr));
        if (stopFlag_.load(std::memory_order_acquire)) {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(sinkElem);
            gst_object_unref(pipeline);
            return;
        }
        pump_bus(pipeline, [&](const QString& s){ emit logLine(s); }, nullptr);
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(sinkElem);
        gst_object_unref(pipeline);
        // 显式 tcp/udp 握手失败说明当前传输方式不被服务端支持，换下一个候选；
        // 自动模式(udp+tcp)本身已含 UDP→TCP SETUP 回退，失败多为服务端未就绪，保持重试。
        if (transportIdx != 0) {
            transportIdx = (transportIdx + 1) % kTransportCandidateCount;
            emit logLine(QString("[GST] transport %1 failed, reconnect with %2")
                             .arg(transportTag)
                             .arg(QString::fromLatin1(kTransportCandidates[transportIdx])));
        }
        reconnectDelayMs = std::min(5000, reconnectDelayMs * 2);
        emit logLine(QString("[GST] reconnect backoff %1ms").arg(reconnectDelayMs));
        QThread::msleep(reconnectDelayMs);
        touchActivity();
        goto RECONNECT;
    }

    bool needReconnect = false;
    bool printedCaps = false;
    int  busPumpTick = 0;
    int  warmupSkip = 2;   // 丢弃前 2 帧，规避解码器首帧未初始化（绿帧）
    bool gotFirstFrame = false;
    qint64 sessionFrames = 0;   // 本次会话累计解码帧数（独立于性能统计的 frames）
    QElapsedTimer firstFrameTimer; firstFrameTimer.start();
    QElapsedTimer noSampleTimer;   // 已出帧后距上次样本的时间，用于断流判定

    std::array<QSharedPointer<QImage>, 5> pool;
    int poolIdx = 0;
    int poolW = 0, poolH = 0;

    auto ensurePool = [&](int w, int h) {
        bool ok = (w == poolW && h == poolH);
        if (ok) for (auto& p : pool) if (!p) { ok = false; break; }
        if (ok) return;
        poolW = w; poolH = h;
        for (auto& p : pool)
            p = QSharedPointer<QImage>::create(poolW, poolH, QImage::Format_ARGB32);
        poolIdx = 0;
        emit logLine(QString("[GST] QImage pool recreated: %1x%2").arg(poolW).arg(poolH));
    };

    QElapsedTimer tPerf; tPerf.start();
    qint64 frames = 0;
#ifndef QT_NO_DEBUG
    qint64 copyNsAcc = 0;
    QElapsedTimer tWall; tWall.start();
    qint64 lastSampleWallMs = -1;
    qint64 lastAnyWallMs = tWall.elapsed();
    qint64 stallMaxMs = 0;
    std::vector<double> gapsMs; gapsMs.reserve(256);
    double gapSum = 0.0;
    double jitterSqSum = 0.0;
    int gapGt80 = 0;
    int gapGt120 = 0;
    double gapMin = 1e9;
    double gapMax = 0.0;
    double nominalGap = 1000.0 / 25.0;
#endif

    while (!stopFlag_.load(std::memory_order_acquire) && !isInterruptionRequested()) {
        touchActivity();

#ifndef QT_NO_DEBUG
        const qint64 nowAny = tWall.elapsed();
        const qint64 stall = nowAny - lastAnyWallMs;
        if (stall > stallMaxMs) stallMaxMs = stall;
#endif

        if ((busPumpTick++ & 7) == 0) {
            pump_bus(pipeline, [&](const QString& s){ emit logLine(s); }, &needReconnect);
            if (needReconnect) break;
        }

        GstSample* sample = gst_app_sink_try_pull_sample(appsink, pullTimeout);

#ifndef QT_NO_DEBUG
        lastAnyWallMs = tWall.elapsed();
#endif

        if (!sample) {
            // 管线已进入 PLAYING 但超过时限仍无首帧：典型为 UDP 被网络/防火墙静默丢弃
            // 或服务端未推流，换下一个传输候选重连（auto → tcp → udp → auto）。
            if (!gotFirstFrame) {
                if (firstFrameTimer.elapsed() > kFirstFrameTimeoutMs) {
                    emit logLine(QString("[GST] transport %1 got no first frame within %2ms, reconnect with next transport")
                                     .arg(transportTag)
                                     .arg(kFirstFrameTimeoutMs));
                    break;
                }
            } else if (noSampleTimer.elapsed() > kNoSampleTimeoutMs) {
                // 已出帧后断流：按时间判定，缩短弱网下从丢包到开始重连的延迟
                emit logLine(QString("[GST] no samples for %1ms on transport %2, reconnect...")
                                 .arg(noSampleTimer.elapsed())
                                 .arg(transportTag));
                break;
            }
            continue;
        }
        gotFirstFrame = true;
        noSampleTimer.restart();

#ifndef QT_NO_DEBUG
        const qint64 nowMs = tWall.elapsed();
        if (lastSampleWallMs >= 0) {
            const double gap = (double)(nowMs - lastSampleWallMs);
            gapsMs.push_back(gap);
            gapSum += gap;
            gapMin = std::min(gapMin, gap);
            gapMax = std::max(gapMax, gap);
            if (gap > 80.0)  ++gapGt80;
            if (gap > 120.0) ++gapGt120;
            const double j = gap - nominalGap;
            jitterSqSum += j * j;
        }
        lastSampleWallMs = nowMs;
#endif

        GstCaps* caps = gst_sample_get_caps(sample);
        if (!caps) { gst_sample_unref(sample); continue; }

        if (!printedCaps) {
#ifndef QT_NO_DEBUG
            const double fpsFromCaps = caps_fps(caps, 25.0);
            if (fpsFromCaps > 1.0 && fpsFromCaps < 240.0) nominalGap = 1000.0 / fpsFromCaps;
#endif
        }

        GstVideoInfo vinfo;
        if (!gst_video_info_from_caps(&vinfo, caps)) {
            emit logLine(QString("[GST] gst_video_info_from_caps failed, caps=%1").arg(capsToString(caps)));
            gst_sample_unref(sample);
            continue;
        }

        const int w = (int)GST_VIDEO_INFO_WIDTH(&vinfo);
        const int h = (int)GST_VIDEO_INFO_HEIGHT(&vinfo);
        const int srcStride = (int)GST_VIDEO_INFO_PLANE_STRIDE(&vinfo, 0);

        if (!printedCaps) {
            printedCaps = true;
            emit logLine(QString("[GST] negotiated caps: %1").arg(capsToString(caps)));
            emit logLine(QString("[GST] w=%1 h=%2 srcStride=%3 rowBytes=%4")
                             .arg(w).arg(h).arg(srcStride).arg(w * 4));
        }

        // 预热：丢弃解码器首几帧（IDR 到达前可能输出未初始化绿帧）
        if (warmupSkip > 0) {
            --warmupSkip;
            gst_sample_unref(sample);
            continue;
        }

        ensurePool(w, h);

        GstBuffer* buffer = gst_sample_get_buffer(sample);
        GstMapInfo map;
        if (buffer && gst_buffer_map(buffer, &map, GST_MAP_READ)) {

#ifndef QT_NO_DEBUG
            QElapsedTimer tCopy; tCopy.start();
#endif
            // 5 槽轮转：只复用未被 latest_/UI/录像线程持有的槽，避免覆盖正在读取的帧
            QSharedPointer<QImage> img;
            const int nPool = (int)pool.size();
            for (int i = 0; i < nPool; ++i) {
                const int idx = (poolIdx + i) % nPool;
                auto& cand = pool[idx];
                if (cand && cand->size() == QSize(w, h)
                    && cand->format() == QImage::Format_ARGB32
                    && cand->isDetached()) {
                    img = cand;
                    poolIdx = (idx + 1) % nPool;
                    break;
                }
            }
            if (!img) {
                // 所有槽都被消费者持有（消费者长期落后）：临时分配一帧，不覆盖正在读取的缓冲
                img = QSharedPointer<QImage>::create(w, h, QImage::Format_ARGB32);
            }

            const int dstStride = img->bytesPerLine();
            const uchar* src = reinterpret_cast<const uchar*>(map.data);
            uchar* dst0 = img->bits();

            const int rowBytes = w * 4;

            if (srcStride == dstStride && srcStride == rowBytes) {
                memcpy(dst0, src, (size_t)rowBytes * (size_t)h);
            } else {
                for (int y = 0; y < h; ++y) {
                    memcpy(dst0 + y * dstStride, src + y * srcStride, rowBytes);
                }
            }

#ifndef QT_NO_DEBUG
            copyNsAcc += tCopy.nsecsElapsed();
#endif
            gst_buffer_unmap(buffer, &map);

            {
                std::lock_guard<std::mutex> lk(latestMtx_);
                // 浅拷贝 QImage 头（共享像素，无堆分配），使帧池槽在消费者持有期间
                // isDetached()==false，拉流线程据此跳过该槽，避免覆盖正在显示/录像的帧。
                latest_ = *img;
                latestSeq_.fetch_add(1, std::memory_order_release);
            }

            ++frames;
            ++sessionFrames;
            // 会话稳定出帧一段时间后才视为健康（重置退避）；闪断会话保持递增退避
            if (sessionFrames == kHealthySessionFrames) reconnectDelayMs = 200;

        } else {
            emit logLine("[GST] buffer_map failed");
        }

        gst_sample_unref(sample);

        if ((busPumpTick & 15) == 0) {
            pump_bus(pipeline, [&](const QString& s){ emit logLine(s); }, &needReconnect);
            if (needReconnect) break;
        }

        if (tPerf.elapsed() > 2000) {
#ifndef QT_NO_DEBUG
            const double sec = std::max(0.001, tPerf.elapsed() / 1000.0);
            const double fps = frames / sec;
            const double copyMs = (copyNsAcc / 1e6) / std::max<qint64>(1, frames);

            double gapAvg = 0.0;
            double p50 = 0.0, p90 = 0.0, p99 = 0.0;
            double jitterRms = 0.0;
            const int nGap = (int)gapsMs.size();
            if (nGap > 0) {
                gapAvg = gapSum / (double)nGap;
                std::vector<double> tmp = gapsMs;
                p50 = percentile_ms(tmp, 0.50);
                p90 = percentile_ms(tmp, 0.90);
                p99 = percentile_ms(tmp, 0.99);
                jitterRms = std::sqrt(jitterSqSum / (double)nGap);
            } else {
                gapMin = 0.0;
                gapMax = 0.0;
            }

            emit logLine(QString("[PERF] fps=%1 copy=%2ms decoder=%3 transport=%4 latency=%5ms | "
                                 "gap_avg=%6ms p50=%7 p90=%8 p99=%9 min=%10 max=%11 gt80=%12 gt120=%13 "
                                 "stall_max=%14ms jitter_rms=%15ms nominalGap=%16ms")
                             .arg(fps, 0, 'f', 1)
                             .arg(copyMs, 0, 'f', 3)
                             .arg(decoderTag)
                             .arg(transportTag)
                             .arg(latency)
                             .arg(gapAvg, 0, 'f', 1)
                             .arg(p50, 0, 'f', 1)
                             .arg(p90, 0, 'f', 1)
                             .arg(p99, 0, 'f', 1)
                             .arg(gapMin, 0, 'f', 1)
                             .arg(gapMax, 0, 'f', 1)
                             .arg(gapGt80)
                             .arg(gapGt120)
                             .arg(stallMaxMs)
                             .arg(jitterRms, 0, 'f', 1)
                             .arg(nominalGap, 0, 'f', 2));
#endif
            tPerf.restart();
            frames = 0;
#ifndef QT_NO_DEBUG
            copyNsAcc = 0;
            gapsMs.clear();
            gapSum = 0.0;
            jitterSqSum = 0.0;
            gapGt80 = 0;
            gapGt120 = 0;
            gapMin = 1e9;
            gapMax = 0.0;
            stallMaxMs = 0;
#endif
        }
    }

    gst_element_set_state(pipeline, GST_STATE_NULL);
    // 现已全程软解，无 GPU/D3D11 资源需要等待；缩短等待上限以便弱网下快速重连
    GstState state = GST_STATE_NULL, pending = GST_STATE_NULL;
    gst_element_get_state(pipeline, &state, &pending, (GstClockTime)kTeardownWaitMs * GST_MSECOND);
    QThread::msleep(100);
    gst_object_unref(sinkElem);
    gst_object_unref(pipeline);
    emit logLine("[GST] stopped");

    if (!stopFlag_.load(std::memory_order_acquire) && !isInterruptionRequested()) {
        if (gotFirstFrame) {
            // 会话出过帧但中途异常结束（断流超时/总线错误/EOS）：弱网下 UDP 丢包是主因，
            // 优先升级并保持在 TCP，避免原逻辑在 UDP 上反复“连上-卡死-重连”。
            if (transportIdx != 1) {   // 1 = tcp
                transportIdx = 1;
                emit logLine(QString("[GST] transport %1 lost after %2 frames, reconnect with tcp")
                                 .arg(transportTag)
                                 .arg(sessionFrames));
            }
        } else {
            // 整场一帧未出：视为当前传输候选不通，按候选顺序轮换
            transportIdx = (transportIdx + 1) % kTransportCandidateCount;
            emit logLine(QString("[GST] transport %1 produced no frame, reconnect with %2")
                             .arg(transportTag)
                             .arg(QString::fromLatin1(kTransportCandidates[transportIdx])));
        }
        reconnectDelayMs = std::min(5000, reconnectDelayMs * 2);
        emit logLine(QString("[GST] reconnect backoff %1ms").arg(reconnectDelayMs));
        QThread::msleep(reconnectDelayMs);
        touchActivity();
        goto RECONNECT;
    }
}
