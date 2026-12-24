#include "cameramanager.h"
#include "mainwindow.h"
#include <QTimer>
#include <QDebug>
#include <QNetworkInterface>
#include <QHostAddress>

CameraManager::CameraManager(QWidget* parentWidget, QObject* parent)
    : QObject(parent)
    , parentWidget_(parentWidget)
{
}

CameraManager::~CameraManager()
{
    qDebug() << "[CameraManager] Destructor called, cleaning up" << cameras_.size() << "cameras";

    // 先停止所有录像和拉流
    for (auto* cam : cameras_) {
        if (cam) {
            if (cam->isRecording()) {
                cam->stopRecording();
            }
            cam->disconnect();
        }
    }

    // 清空列表，但不要手动删除 - Qt 父子关系会自动清理
    // 因为 CameraView 的父对象是 CameraManager (this)，Qt 会自动删除它们
    cameras_.clear();

    qDebug() << "[CameraManager] Destructor finished";
}

void CameraManager::bindDeviceManager(UdpDeviceManager* mgr)
{
    if (deviceMgr_) {
        disconnect(deviceMgr_, nullptr, this, nullptr);
    }

    deviceMgr_ = mgr;

    if (deviceMgr_) {
        connect(deviceMgr_, &UdpDeviceManager::snDiscoveredOrUpdated,
                this, &CameraManager::onDeviceDiscovered);

        // 监听设备离线信号（新增）
        connect(deviceMgr_, &UdpDeviceManager::snOffline,
                this, &CameraManager::onDeviceOffline);
    }
}

CameraView* CameraManager::getCamera(const QString& sn) const
{
    return cameras_.value(sn, nullptr);
}

QList<QString> CameraManager::allCameraSns() const
{
    return cameras_.keys();
}

QList<CameraView*> CameraManager::allCameras() const
{
    return cameras_.values();
}

QList<QString> CameraManager::activeStreamingSns() const
{
    QList<QString> result;
    for (auto it = cameras_.constBegin(); it != cameras_.constEnd(); ++it) {
        CameraView* cam = it.value();
        // 判断条件：已连接 && 当前有帧率（说明有有效视频帧）
        if (cam && cam->isConnected() && cam->currentFps() > 0) {
            result.append(it.key());
        }
    }
    return result;
}

int CameraManager::activeStreamingCount() const
{
    return activeStreamingSns().count();
}

void CameraManager::setSelectedCamera(const QString& sn)
{
    qDebug() << "[CameraManager] setSelectedCamera called, SN:" << sn << "current selectedSn_:" << selectedSn_;

    if (selectedSn_ == sn) {
        qDebug() << "[CameraManager] Same camera already selected, returning";
        return;
    }

    selectedSn_ = sn;
    qDebug() << "[CameraManager] Emitting selectedCameraChanged signal for SN:" << sn;
    emit selectedCameraChanged(sn);
}

CameraView* CameraManager::selectedCamera() const
{
    return getCamera(selectedSn_);
}

void CameraManager::addCamera(const QString& sn, const QString& rtspUrl)
{
    if (cameras_.contains(sn)) {
        // 已存在，不重复创建
        return;
    }

    // 创建新的 CameraView
    CameraView* cam = new CameraView(sn, parentWidget_, this);

    // 连接信号
    connect(cam, &CameraView::connected, this, &CameraManager::onCameraConnected);
    connect(cam, &CameraView::disconnected, this, &CameraManager::onCameraDisconnected);
    connect(cam, &CameraView::fpsUpdated, this, &CameraManager::onCameraFpsUpdated);
    connect(cam, &CameraView::logMessage, this, &CameraManager::onCameraLogMessage);

    // 转发录像和截图信号
    connect(cam, &CameraView::recordingStarted, this, [this, sn](const QString& path){
        emit logMessage(sn, QString("Recording started: %1").arg(path));
    });
    connect(cam, &CameraView::recordingStopped, this, [this, sn](const QString& path){
        emit logMessage(sn, QString("Recording stopped: %1").arg(path));
    });
    connect(cam, &CameraView::snapshotSaved, this, [this, sn](const QString& path){
        emit logMessage(sn, QString("Snapshot saved: %1").arg(path));
    });

    cameras_[sn] = cam;
    offlineSns_.remove(sn);
    emit cameraAdded(sn);

    // 自动建立 RTSP 连接
    cam->connectToCamera(rtspUrl);

    // 如果是第一台相机，自动选中
    if (selectedSn_.isEmpty()) {
        setSelectedCamera(sn);
    }
}

void CameraManager::removeCamera(const QString& sn)
{
    CameraView* cam = cameras_.value(sn, nullptr);
    if (!cam) {
        return;
    }

    // 断开连接
    cam->disconnect();

    // 从映射中移除
    cameras_.remove(sn);
    emit cameraRemoved(sn);

    // 清理 FPS 映射表，防止悬空指针累积
    lastFpsMap_.remove(cam);

    // 清理警告记录，允许设备重新上线后再次检测
    warnedDevices_.remove(sn);
    offlineSns_.remove(sn);

    // 如果移除的是当前选中的相机，选中其他相机
    if (selectedSn_ == sn) {
        if (!cameras_.isEmpty()) {
            setSelectedCamera(cameras_.firstKey());
        } else {
            selectedSn_.clear();
            emit selectedCameraChanged(QString());
        }
    }

    // 延迟删除
    cam->deleteLater();

    // 更新活跃流计数
    updateActiveStreamingCount();
}

QString CameraManager::buildRtspUrl(const QString& sn)
{
    if (!deviceMgr_) {
        return QString();
    }

    DeviceInfo dev;
    if (!deviceMgr_->getDevice(sn, dev)) {
        return QString();
    }

    // 构建 RTSP URL: rtsp://{ip}:8554/{sn}
    // 优先使用设备信息中的 rtspPath，如果没有则使用 SN
    QString path = dev.rtspPath.isEmpty() ? sn : dev.rtspPath;
    if (!path.startsWith("/")) {
        path = "/" + path;
    }

    return QString("rtsp://%1:%2%3")
        .arg(dev.ip.toString())
        .arg(dev.rtspPort)
        .arg(path);
}

void CameraManager::checkIpSubnet(const QString& cameraIp, const QString& sn)
{
    // 获取本机所有网络接口的 IP 地址
    QList<QHostAddress> localAddresses = QNetworkInterface::allAddresses();

    bool inSameSubnet = false;

    QHostAddress camAddr(cameraIp);
    if (camAddr.isNull()) {
        return; // 无效的相机 IP
    }

    // 检查是否在同一网段（简化检查：前三段相同）
    for (const QHostAddress& localAddr : localAddresses) {
        if (localAddr.protocol() != QAbstractSocket::IPv4Protocol) {
            continue; // 只检查 IPv4
        }

        if (localAddr == QHostAddress::LocalHost) {
            continue; // 跳过 127.0.0.1
        }

        // 比较前三段是否相同（假设 /24 子网掩码）
        quint32 camIp = camAddr.toIPv4Address();
        quint32 locIp = localAddr.toIPv4Address();

        // 前 24 位相同表示在同一 /24 网段
        if ((camIp & 0xFFFFFF00) == (locIp & 0xFFFFFF00)) {
            inSameSubnet = true;
            break;
        }
    }

    // 如果不在同一网段，弹窗提示（只提示一次）
    if (!inSameSubnet && !warnedDevices_.contains(sn)) {
        warnedDevices_.insert(sn);

        QString localIps;
        for (const QHostAddress& localAddr : localAddresses) {
            if (localAddr.protocol() == QAbstractSocket::IPv4Protocol
                && localAddr != QHostAddress::LocalHost) {
                if (!localIps.isEmpty()) localIps += ", ";
                localIps += localAddr.toString();
            }
        }

        QString msg = QString(tr("警告：相机 [%1] 的 IP 地址 %2 与本机 IP (%3) 不在同一网段，"
                              "可能无法正常通信。请检查网络配置。"))
                            .arg(sn)
                            .arg(cameraIp)
                            .arg(localIps.isEmpty() ? tr("未知") : localIps);

        emit logMessage(sn, msg);

        // 使用 QTimer 延迟弹窗，避免阻塞设备发现流程
        // 注意：弹窗功能已移至 UiController，这里仅记录日志
        QTimer::singleShot(500, this, [this, sn, msg](){
            emit logMessage(sn, tr("[网段警告] %1").arg(msg));
        });
    }
}

void CameraManager::updateActiveStreamingCount()
{
    int current = activeStreamingCount();
    if (current != lastActiveCount_) {
        lastActiveCount_ = current;
        emit activeStreamingCountChanged(current);
    }
}

void CameraManager::onDeviceDiscovered(const QString& sn)
{
    // 获取设备信息
    if (!deviceMgr_) return;

    DeviceInfo dev;
    if (!deviceMgr_->getDevice(sn, dev)) {
        return;
    }

    // 检查 IP 网段
    checkIpSubnet(dev.ip.toString(), sn);

    // 检查是否已经创建了该相机的 CameraView
    if (cameras_.contains(sn)) {
        CameraView* cam = cameras_[sn];
        const QString rtspUrl = buildRtspUrl(sn);
        if (rtspUrl.isEmpty()) return;

        const bool wasOffline = offlineSns_.contains(sn) || cam->isDeviceOffline();
        const bool urlChanged = (rtspUrl != cam->rtspUrl());
        const bool needReconnect = wasOffline || urlChanged || !cam->isConnected();

        if (needReconnect) {
            // 设备重新上线 / IP 变化 / 连接已断开：重建 RTSP 连接
            cam->connectToCamera(rtspUrl);
            offlineSns_.remove(sn);
            cam->setDeviceOffline(false);
            if (wasOffline) {
                emit logMessage(sn, QString("Device back online, reconnecting..."));
            } else if (urlChanged) {
                emit logMessage(sn, QString("Device address changed, reconnecting to %1").arg(rtspUrl));
            }
        } else {
            offlineSns_.remove(sn);
            cam->setDeviceOffline(false);
        }
        return;
    }

    // 新设备：创建 CameraView 并自动连接
    CameraView* cam = new CameraView(sn, parentWidget_, this);

    // 连接信号
    connect(cam, &CameraView::connected, this, &CameraManager::onCameraConnected);
    connect(cam, &CameraView::disconnected, this, &CameraManager::onCameraDisconnected);
    connect(cam, &CameraView::fpsUpdated, this, &CameraManager::onCameraFpsUpdated);
    connect(cam, &CameraView::logMessage, this, &CameraManager::onCameraLogMessage);

    // 转发录像和截图信号
    connect(cam, &CameraView::recordingStarted, this, [this, sn](const QString& path){
        emit logMessage(sn, QString("Recording started: %1").arg(path));
    });
    connect(cam, &CameraView::recordingStopped, this, [this, sn](const QString& path){
        emit logMessage(sn, QString("Recording stopped: %1").arg(path));
    });
    connect(cam, &CameraView::snapshotSaved, this, [this, sn](const QString& path){
        emit logMessage(sn, QString("Snapshot saved: %1").arg(path));
    });

    cameras_[sn] = cam;
    emit cameraAdded(sn);

    // 自动建立 RTSP 连接
    QString rtspUrl = buildRtspUrl(sn);
    if (!rtspUrl.isEmpty()) {
        cam->connectToCamera(rtspUrl);
        emit logMessage(sn, QString("Camera discovered, connecting to %1").arg(rtspUrl));
    } else {
        emit logMessage(sn, QString("Camera discovered but failed to build RTSP URL"));
    }

    // 如果是第一台相机，自动选中
    if (selectedSn_.isEmpty()) {
        setSelectedCamera(sn);
    }
}

void CameraManager::onCameraConnected()
{
    CameraView* cam = qobject_cast<CameraView*>(sender());
    if (!cam) return;

    QString sn = cam->sn();
    emit cameraConnected(sn);
    emit cameraStreamingStatusChanged(sn, true);

    // 连接成功后可能会影响活跃流计数，延迟检查（等待第一帧到达）
    QTimer::singleShot(1000, this, [this](){
        updateActiveStreamingCount();
    });
}

void CameraManager::onCameraDisconnected()
{
    CameraView* cam = qobject_cast<CameraView*>(sender());
    if (!cam) return;

    QString sn = cam->sn();
    emit cameraDisconnected(sn);
    emit cameraStreamingStatusChanged(sn, false);

    // 更新活跃流计数
    updateActiveStreamingCount();
}

void CameraManager::onCameraFpsUpdated(int fps)
{
    CameraView* cam = qobject_cast<CameraView*>(sender());
    if (!cam) return;

    // FPS 变化可能影响活跃流状态（从0变为>0，或从>0变为0）
    // 改用成员变量存储，避免静态 QHash 累积悬空指针（CameraView 销毁后未清理）
    int lastFps = lastFpsMap_.value(cam, 0);

    if ((lastFps == 0 && fps > 0) || (lastFps > 0 && fps == 0)) {
        updateActiveStreamingCount();
    }

    lastFpsMap_[cam] = fps;
}

// 处理设备离线事件：心跳超时不再销毁 CameraView，仅标记离线并保留自动重连
void CameraManager::onDeviceOffline(const QString& sn)
{
    qInfo() << "[CameraManager] Device offline:" << sn;

    CameraView* cam = cameras_.value(sn, nullptr);
    if (cam) {
        offlineSns_.insert(sn);
        cam->setDeviceOffline(true);
        // 保留 CameraView 及其 RTSP viewer（viewer 内部会继续重连），
        // 等设备重新上线或 IP 变化时由 onDeviceDiscovered 重建连接。
        emit cameraDisconnected(sn);
        emit cameraStreamingStatusChanged(sn, false);
        emit logMessage(sn, tr("设备 [%1] 心跳超时，已标记离线，保留自动重连").arg(sn));
    }

    // 更新活跃流计数，触发 UI 布局自适应
    updateActiveStreamingCount();
}

void CameraManager::onCameraLogMessage(const QString& sn, const QString& msg)
{
    emit logMessage(sn, msg);
}
