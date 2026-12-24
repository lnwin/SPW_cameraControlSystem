// rtspviewerqt.h  (FULL REPLACEABLE FILE)
#pragma once

#include <QThread>
#include <QSharedPointer>
#include <QImage>
#include <QString>
#include <atomic>
#include <mutex>

class RtspViewerQt : public QThread
{
    Q_OBJECT
public:
    explicit RtspViewerQt(QObject* parent = nullptr);
    ~RtspViewerQt() override;

    void setUrl(const QString& url);

    // latency hint (ms). If <=0, viewer will choose a sane default.
    void setLatencyMs(int ms) { latencyMs_ = ms; }

    // Non-blocking stop (thread exits by itself)
    void stop();

    // UI thread calls this periodically (e.g., 60Hz).
    // 返回最新帧（仅当有新帧时）
    QImage takeLatestFrameIfNew();

    // 拉流线程最近一次活动时间（ms，epoch）。用于外部看门狗判断线程是否卡死。
    qint64 lastActivityMs() const { return lastActivityMs_.load(std::memory_order_acquire); }

signals:
    void logLine(const QString& s);

protected:
    void run() override;

private:
    QString url_;
    std::atomic<bool> stopFlag_{false};
    int latencyMs_ = 0;

    // latest frame handoff
    std::mutex latestMtx_;
    QImage latest_;
    std::atomic<uint64_t> latestSeq_{0};
    std::atomic<uint64_t> takenSeq_{0};
    std::atomic<qint64> lastActivityMs_{0};   // 拉流线程活动心跳，供 CameraView 看门狗检测卡死
};
