// udpserver.cpp (FULL REPLACEABLE)

#include "udpserver.h"

#include <QCoreApplication>
#include <QDebug>
#include <QTcpSocket>
#include <QJsonObject>
#include <QJsonDocument>
#include <QTimer>
#include <QAbstractSocket>

#ifdef Q_OS_WIN
#include <winsock2.h>              // must be before <windows.h>
#pragma comment(lib, "Ws2_32.lib")
#endif

// -------------------- parsers --------------------
static QString parseRtspPath(const QString& msg){
    static QRegularExpression re(R"(rtsp_path\s*=\s*([^\s]+))",
                                 QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(msg);
    return m.hasMatch() ? m.captured(1).trimmed() : QString();
}

static int parseRtspPort(const QString& msg){
    static QRegularExpression re(R"(rtsp_port\s*=\s*(\d+))",
                                 QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(msg);
    return m.hasMatch() ? m.captured(1).toInt() : 0;
}

static QRegularExpression kReSn(R"(sn\s*=\s*([A-Za-z0-9\-_]+))",
                                QRegularExpression::CaseInsensitiveOption);

// -------------------- ctor/dtor --------------------
UdpDeviceManager::UdpDeviceManager(QObject* parent)
    : QObject(parent)
{
    // 创建设备超时检查定时器
    timeoutCheckTimer_ = new QTimer(this);
    connect(timeoutCheckTimer_, &QTimer::timeout, this, &UdpDeviceManager::checkDeviceTimeout);
    timeoutCheckTimer_->setInterval(5000);  // 每5秒检查一次

    // socket 健康检查定时器：绑定失效/异常断开时自动重新绑定
    socketCheckTimer_ = new QTimer(this);
    connect(socketCheckTimer_, &QTimer::timeout, this, &UdpDeviceManager::checkSocketHealth);
    socketCheckTimer_->setInterval(5000);
}

// -------------------- start/stop --------------------
bool UdpDeviceManager::start(quint16 discoverPort, quint16 heartbeatPort)
{
    stop();

    listenPort_ = discoverPort;
    hbPort_     = heartbeatPort;

    // DISC socket
    sock_ = new QUdpSocket(this);
    sock_->setSocketOption(QUdpSocket::ReceiveBufferSizeSocketOption, 1<<20);

    const bool ok1 = sock_->bind(QHostAddress::AnyIPv4,
                                 listenPort_,
                                 QUdpSocket::DontShareAddress);
    emit logLine(QString("[UDP-Mgr] bind DISC 0.0.0.0:%1 %2")
                     .arg(listenPort_)
                     .arg(ok1 ? "OK" : "FAIL"));

    if (!ok1) {
        sock_->deleteLater();
        sock_ = nullptr;
        if (socketCheckTimer_ && !socketCheckTimer_->isActive()) socketCheckTimer_->start();
        return false;
    }

    connect(sock_, &QUdpSocket::readyRead, this, &UdpDeviceManager::onReadyRead);

    // HB socket
    sockHb_ = new QUdpSocket(this);
    sockHb_->setSocketOption(QUdpSocket::ReceiveBufferSizeSocketOption, 1<<20);

    const bool ok2 = sockHb_->bind(QHostAddress::AnyIPv4,
                                   hbPort_,
                                   QUdpSocket::DontShareAddress);
    emit logLine(QString("[UDP-Mgr] bind HB   0.0.0.0:%1 %2")
                     .arg(hbPort_)
                     .arg(ok2 ? "OK" : "FAIL"));

    if (!ok2) {
        disconnect(sock_, nullptr, this, nullptr);
        sock_->close();
        sock_->deleteLater();
        sock_ = nullptr;

        sockHb_->deleteLater();
        sockHb_ = nullptr;
        if (socketCheckTimer_ && !socketCheckTimer_->isActive()) socketCheckTimer_->start();
        return false;
    }

    connect(sockHb_, &QUdpSocket::readyRead, this, &UdpDeviceManager::onReadyReadHb);

    // 启动设备超时检查定时器
    timeoutCheckTimer_->start();
    if (socketCheckTimer_ && !socketCheckTimer_->isActive()) socketCheckTimer_->start();

    return true;
}

void UdpDeviceManager::stop()
{
    // 停止超时检查定时器
    if (timeoutCheckTimer_) {
        timeoutCheckTimer_->stop();
    }
    if (socketCheckTimer_) {
        socketCheckTimer_->stop();
    }

    auto closeDel = [](QUdpSocket*& s){
        if (!s) return;
        QObject::disconnect(s, nullptr, nullptr, nullptr);
        s->close();
        s->deleteLater();
        s = nullptr;
    };
    closeDel(sock_);
    closeDel(sockHb_);
}

// -------------------- HB read --------------------
void UdpDeviceManager::onReadyReadHb()
{
    while (sockHb_ && sockHb_->hasPendingDatagrams()) {

        QHostAddress peer;
        quint16 peerPort = 0;

        QByteArray buf;
        buf.resize(int(sockHb_->pendingDatagramSize()));
        sockHb_->readDatagram(buf.data(), buf.size(), &peer, &peerPort);

        const QString msg = QString::fromUtf8(buf).trimmed();
        emit logLine(QString("[HB-SRV] <-- RECV '%1' from %2:%3")
                         .arg(msg, peer.toString()).arg(peerPort));

        // parse sn + upsert (msg may contain rtsp_port/rtsp_path)
        static const QRegularExpression kSnRe(R"(\bsn=([^\s]+))",
                                              QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch m = kSnRe.match(msg);
        QString sn;
        if (m.hasMatch()) {
            sn = m.captured(1).trimmed();
            if (!sn.isEmpty()) {
                upsertDevice(sn, peer, peerPort, msg);
                emit snDiscoveredOrUpdated(sn);
            }
        }

        // forward raw payload so MainWindow can parse JSON status packets (e.g. TRIGGER_STATUS)
        emit datagramReceived(sn, peer, peerPort, buf);

        // optional ACK for HB_PING
        if (msg.startsWith("HB_PING", Qt::CaseInsensitive)) {

            if (!sock_) {
                emit logLine("[HB-SRV] DISC socket not ready, skip ACK");
                continue;
            }

            QHostAddress local = pickLocalIpSameSubnet(peer);

            QByteArray rep = "DISCOVER_REPLY ";
            if (local.isNull() || local.isLoopback()) {
                rep += "port=" + QByteArray::number(hbPort_);
            } else {
                bool same = false;
                for (const auto& nic : QNetworkInterface::allInterfaces()) {
                    if (!(nic.flags() & QNetworkInterface::IsUp) ||
                        !(nic.flags() & QNetworkInterface::IsRunning)) continue;

                    for (const auto& e : nic.addressEntries()) {
                        if (e.ip() != local || e.ip().protocol()!=QAbstractSocket::IPv4Protocol) continue;
                        const auto mask = e.netmask().isNull()? 0u : e.netmask().toIPv4Address();
                        if (mask && ((local.toIPv4Address() & mask) == (peer.toIPv4Address() & mask))) {
                            same = true; break;
                        }
                    }
                    if (same) break;
                }
                if (same) {
                    rep += "host=" + local.toString().toUtf8()
                           +  " port=" + QByteArray::number(hbPort_);
                } else {
                    rep += "port=" + QByteArray::number(hbPort_);
                }
            }

            const qint64 n = sock_->writeDatagram(rep, peer, listenPort_);
            emit logLine(QString("[HB-SRV] --> ACK %1 bytes to %2:%3")
                             .arg(n).arg(peer.toString()).arg(peerPort));
        }
    }
}

// -------------------- DISC read --------------------
void UdpDeviceManager::onReadyRead()
{
    while (sock_ && sock_->hasPendingDatagrams()) {

        QHostAddress peer;
        quint16 peerPort = 0;

        QByteArray buf;
        buf.resize(int(sock_->pendingDatagramSize()));
        sock_->readDatagram(buf.data(), buf.size(), &peer, &peerPort);

        const QString msg = QString::fromUtf8(buf).trimmed();

        emit logLine(QString("[UDP-Mgr] <-- RECV '%1' from %2:%3")
                         .arg(msg, peer.toString()).arg(peerPort));

        // ① CMD_SET_IP_ACK — pre-ack from device (sent before IP switch)
        if (msg.startsWith("CMD_SET_IP_ACK", Qt::CaseInsensitive)) {
            static const QRegularExpression reStatus(R"(\bstatus\s*=\s*(\S+))",
                                                     QRegularExpression::CaseInsensitiveOption);
            const QRegularExpressionMatch ms = reStatus.match(msg);
            const QString status = ms.hasMatch() ? ms.captured(1).trimmed() : QStringLiteral("unknown");
            const QString ackSn  = parseSn(msg);
            emit logLine(QString("[IPCFG-PC] ack received from %1:%2 status=%3 sn=%4")
                             .arg(peer.toString()).arg(peerPort).arg(status, ackSn));
            emit setIpAckReceived(ackSn, status);
            emit datagramReceived(ackSn, peer, peerPort, buf);
            continue;
        }

        // ② discover request -> reply
        if (msg.startsWith("DISCOVER_REQUEST", Qt::CaseInsensitive)) {

            QHostAddress local = pickLocalIpSameSubnet(peer);
            if (local == QHostAddress::LocalHost || local.isNull() || local.isLoopback())
                local = peer;

            const QByteArray rep =
                QByteArray("DISCOVER_REPLY host=")
                + local.toString().toUtf8()
                + " port=" + QByteArray::number(hbPort_);

            emit logLine(QString("[UDP-Mgr] --> DISCOVER_REPLY '%1' to %2:%3 via %4")
                             .arg(QString::fromUtf8(rep), peer.toString())
                             .arg(listenPort_)
                             .arg(local.toString()));

            // critical: reply to fixed discover port
            const qint64 n = sock_->writeDatagram(rep, peer, listenPort_);

            emit logLine(QString("[UDP-Mgr] --> DISCOVER_REPLY (%1 bytes) to %2:%3 via %4")
                             .arg(n)
                             .arg(peer.toString())
                             .arg(listenPort_)
                             .arg(local.toString()));
        }

        // ② parse SN from any msg (DISCOVER_REQUEST/HB etc)
        const QString sn = parseSn(msg);
        if (!sn.isEmpty()) {
            upsertDevice(sn, peer, peerPort, msg);
            emit snDiscoveredOrUpdated(sn);
        }

        emit datagramReceived(sn, peer, peerPort, buf);
    }
}

// -------------------- device map --------------------
void UdpDeviceManager::upsertDevice(const QString& sn,
                                    const QHostAddress& ip,
                                    quint16 srcPort,
                                    const QString& rawMsg)
{
    QString log;

    {
        QMutexLocker lk(&mtx_);
        auto& d = devices_[sn];

        d.sn = sn;
        d.ip = ip;
        d.lastPort = srcPort;
        d.lastSeenMs = QDateTime::currentMSecsSinceEpoch();

        // parse rtsp endpoint if present
        const int rp = parseRtspPort(rawMsg);
        const QString rpath = parseRtspPath(rawMsg);

        if (rp > 0 && rp <= 65535) d.rtspPort = (quint16)rp;
        if (!rpath.isEmpty()) d.rtspPath = rpath;

        log = QString("[UDP-Mgr] device map: SN=%1 -> %2:%3 rtsp=%4%5")
                  .arg(sn)
                  .arg(ip.toString()).arg(srcPort)
                  .arg(d.rtspPort)
                  .arg(d.rtspPath);
    }

    // emit OUTSIDE lock (avoid deadlock)
    emit logLine(log);
}

QString UdpDeviceManager::parseSn(const QString& msg) const
{
    const QRegularExpressionMatch m = kReSn.match(msg);
    return m.hasMatch() ? m.captured(1).trimmed() : QString();
}

// -------------------- choose local ip --------------------
QHostAddress UdpDeviceManager::pickLocalIpSameSubnet(const QHostAddress& peer) const
{
    if (peer.protocol() != QAbstractSocket::IPv4Protocol) return QHostAddress::LocalHost;
    const quint32 peerIp = peer.toIPv4Address();

    // prefer same-subnet IPv4
    for (const auto& nic : QNetworkInterface::allInterfaces()) {
        if (!(nic.flags() & QNetworkInterface::IsUp) ||
            !(nic.flags() & QNetworkInterface::IsRunning))
            continue;

        for (const auto& e : nic.addressEntries()) {
            if (e.ip().protocol() != QAbstractSocket::IPv4Protocol) continue;
            const quint32 ip   = e.ip().toIPv4Address();
            const quint32 mask = e.netmask().isNull() ? 0u : e.netmask().toIPv4Address();
            if (mask && ((ip & mask) == (peerIp & mask)))
                return e.ip();
        }
    }

    // fallback: first non-loopback IPv4
    for (const auto& nic : QNetworkInterface::allInterfaces()) {
        for (const auto& e : nic.addressEntries()) {
            if (e.ip().protocol() == QAbstractSocket::IPv4Protocol &&
                e.ip() != QHostAddress::LocalHost)
                return e.ip();
        }
    }
    return QHostAddress::LocalHost;
}

// -------------------- send --------------------
qint64 UdpDeviceManager::sendCommandToSn(const QString& sn, const QByteArray& payload, quint16 port)
{
    QHostAddress ip;
    quint16 lastPort = 0;

    {
        QMutexLocker lk(&mtx_);
        auto it = devices_.find(sn);
        if (it == devices_.end()) {
            emit logLine(QString("[UDP-Mgr] send failed: SN=%1 not found").arg(sn));
            return -1;
        }
        ip = it->ip;
        lastPort = it->lastPort;
    }

    if (!sock_) {
        emit logLine("[UDP-Mgr] send failed: socket not started");
        return -2;
    }

    const quint16 dstPort = port ? port : (lastPort ? lastPort : defaultCmdPort_);
    const qint64 n = sock_->writeDatagram(payload, ip, dstPort);

    emit logLine(QString("[UDP-Mgr] send %1 bytes to %2:%3 (SN=%4)")
                     .arg(n).arg(ip.toString()).arg(dstPort).arg(sn));
    return n;
}

qint64 UdpDeviceManager::broadcastCommand(const QByteArray& payload, quint16 port)
{
    if (!sock_) return -1;
    const quint16 p = port ? port : defaultCmdPort_;
    return sock_->writeDatagram(payload, QHostAddress("255.255.255.255"), p);
}

QList<QString> UdpDeviceManager::allSns() const
{
    QMutexLocker lk(&mtx_);
    return devices_.keys();
}

bool UdpDeviceManager::getDevice(const QString& sn, DeviceInfo& out) const
{
    QMutexLocker lk(&mtx_);
    auto it = devices_.find(sn);
    if (it == devices_.end()) return false;
    out = it.value();
    return true;
}

// -------------------- 设备超时检查 --------------------
void UdpDeviceManager::checkDeviceTimeout()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QList<QString> offlineSns;

    {
        QMutexLocker lk(&mtx_);

        // 遍历所有设备，检查超时
        for (auto it = devices_.begin(); it != devices_.end(); ) {
            const QString& sn = it.key();
            const DeviceInfo& dev = it.value();

            // 检查设备是否超时（超过 15 秒未收到心跳）
            if (now - dev.lastSeenMs > kDeviceTimeoutMs) {
                qInfo() << "[UDP-Mgr] Device timeout:" << sn
                        << "last seen:" << (now - dev.lastSeenMs) << "ms ago";
                offlineSns.append(sn);
                it = devices_.erase(it);  // 从设备列表中移除
            } else {
                ++it;
            }
        }
    }

    // 在锁外发射信号，避免死锁
    for (const QString& sn : offlineSns) {
        emit logLine(QString("[UDP-Mgr] Device removed from list: %1").arg(sn));
        emit snOffline(sn);
    }
}

void UdpDeviceManager::checkSocketHealth()
{
    const bool discOk = sock_ && sock_->state() == QAbstractSocket::BoundState;
    const bool hbOk   = sockHb_ && sockHb_->state() == QAbstractSocket::BoundState;
    if (discOk && hbOk) return;

    const quint16 dp = listenPort_ ? listenPort_ : 7777;
    const quint16 hp = hbPort_ ? hbPort_ : 8888;
    emit logLine(QString("[UDP-Mgr] socket unhealthy (disc=%1 hb=%2), rebinding %3/%4")
                 .arg(discOk ? "ok" : "down")
                 .arg(hbOk ? "ok" : "down")
                 .arg(dp).arg(hp));
    start(dp, hp);
}

// -------------------- commands --------------------
qint64 UdpDeviceManager::sendSetIp(const QString& sn, const QString& ip, int mask, const QString& iface)
{
    QByteArray payload = "CMD_SET_IP sn=" + sn.toUtf8()
                         + " ip=" + ip.toUtf8()
                         + " mask=" + QByteArray::number(mask);
    if (!iface.isEmpty())
        payload += " iface=" + iface.toUtf8();

    DeviceInfo dev;
    if (!getDevice(sn, dev)) {
        emit logLine(QString("[IPCFG-PC] setip fail: SN '%1' not found in devices_").arg(sn));
        return -1;
    }
    if (!sock_) {
        emit logLine("[IPCFG-PC] setip fail: DISC socket not started");
        return -2;
    }

    const QHostAddress dstIp   = dev.ip;
    const quint16      dstPort = listenPort_;
    const quint32      dstIpV4 = dstIp.toIPv4Address();

    // --- 路由诊断：检查是否有本地接口在同网段 ---
    bool    hasDirectRoute = false;
    QString localIpStr, ifaceName;
    for (const auto& nic : QNetworkInterface::allInterfaces()) {
        if (!(nic.flags() & QNetworkInterface::IsUp) ||
            !(nic.flags() & QNetworkInterface::IsRunning)) continue;
        for (const auto& e : nic.addressEntries()) {
            if (e.ip().protocol() != QAbstractSocket::IPv4Protocol) continue;
            const quint32 lip  = e.ip().toIPv4Address();
            const quint32 nmask = e.netmask().isNull() ? 0u : e.netmask().toIPv4Address();
            if (nmask && ((lip & nmask) == (dstIpV4 & nmask))) {
                hasDirectRoute = true;
                localIpStr     = e.ip().toString();
                ifaceName      = nic.name();
                break;
            }
        }
        if (hasDirectRoute) break;
    }
    if (!hasDirectRoute) {
        // fallback: pick any non-loopback IPv4 for logging
        for (const auto& nic : QNetworkInterface::allInterfaces()) {
            for (const auto& e : nic.addressEntries()) {
                if (e.ip().protocol() == QAbstractSocket::IPv4Protocol &&
                    !e.ip().isLoopback()) {
                    localIpStr = e.ip().toString();
                    ifaceName  = nic.name();
                    break;
                }
            }
            if (!localIpStr.isEmpty()) break;
        }
    }

    emit logLine(QString("[IPCFG-PC] device current_ip=%1").arg(dstIp.toString()));
    emit logLine(QString("[IPCFG-PC] selected iface=%1 local_ip=%2").arg(ifaceName, localIpStr));
    emit logLine(QString("[IPCFG-PC] target new_ip=%1 mask=%2").arg(ip).arg(mask));
    if (!hasDirectRoute)
        emit logLine("[IPCFG-PC] warning: no local route to device subnet, direct unicast may fail");

    // 单播发送（同网段直达；跨网段时 OS 可能丢包）
    const qint64 n = sock_->writeDatagram(payload, dstIp, dstPort);
    emit logLine(QString("[IPCFG-PC] send CMD_SET_IP to %1:%2 from local=%3 iface=%4")
                     .arg(dstIp.toString()).arg(dstPort).arg(localIpStr, ifaceName));
    emit logLine(QString("[IPCFG-PC] datagram bytes=%1 send result=%2")
                     .arg(payload.size()).arg(n));

    // 跨网段广播回退：Windows 下 255.255.255.255 从 AnyIPv4 socket 发出会走所有网卡
    // 设备在同 L2 二层上均可收到；ACK 回包源端口为 7777，sock_ 正常接收
    if (!hasDirectRoute) {
        const qint64 nb = sock_->writeDatagram(payload, QHostAddress::Broadcast, dstPort);
        emit logLine(QString("[IPCFG-PC] broadcast fallback to 255.255.255.255:%1 bytes=%2")
                         .arg(dstPort).arg(nb));
    }

    emit logLine(QString("[IPCFG-PC] waiting pre-ack timeout=15000ms"));
    return n;
}

qint64 UdpDeviceManager::sendSetCameraParams(const QString& sn, int exposureUs, double gainDb)
{
    QByteArray payload = "CMD_SET_CAMERA sn=" + sn.toUtf8()
                         + " exposure_us=" + QByteArray::number(exposureUs)
                         + " gain_db=" + QByteArray::number(gainDb, 'f', 2);

    DeviceInfo dev;
    if (!getDevice(sn, dev)) {
        emit logLine(QString("[UDP-Mgr] set-camera fail: SN '%1' not found in devices_").arg(sn));
        return -1;
    }
    if (!sock_) {
        emit logLine("[UDP-Mgr] set-camera fail: DISC socket not started");
        return -2;
    }

    const QHostAddress dstIp   = dev.ip;
    const quint16      dstPort = listenPort_;

    const qint64 n = sock_->writeDatagram(payload, dstIp, dstPort);

    emit logLine(QString("[UDP-Mgr] CMD_SET_CAMERA SN=%1 exposure_us=%2 gain_db=%3 bytes=%4 -> %5:%6")
                     .arg(sn)
                     .arg(exposureUs)
                     .arg(gainDb, 0, 'f', 2)
                     .arg(static_cast<qlonglong>(n))
                     .arg(dstIp.toString())
                     .arg(dstPort));
    return n;
}

qint64 UdpDeviceManager::sendSetLed(const QString& sn, bool enable)
{
    const QByteArray payload = "CMD_SET_LED sn=" + sn.toUtf8()
                               + " enable=" + (enable ? "1" : "0");
    DeviceInfo dev;
    if (!getDevice(sn, dev)) { emit logLine("[UDP-Mgr] set-led fail: SN not found"); return -1; }
    if (!sock_)              { emit logLine("[UDP-Mgr] set-led fail: socket not started"); return -2; }
    const qint64 n = sock_->writeDatagram(payload, dev.ip, listenPort_);
    emit logLine(QString("[UDP-Mgr] CMD_SET_LED SN=%1 enable=%2 bytes=%3 -> %4:%5")
                     .arg(sn).arg(enable).arg(n).arg(dev.ip.toString()).arg(listenPort_));
    return n;
}

qint64 UdpDeviceManager::sendSetTrigger(const QString& sn, const QString& mode)
{
    const QByteArray payload = "CMD_SET_TRIGGER sn=" + sn.toUtf8()
                               + " mode=" + mode.toUtf8();
    DeviceInfo dev;
    if (!getDevice(sn, dev)) { emit logLine("[UDP-Mgr] set-trigger fail: SN not found"); return -1; }
    if (!sock_)              { emit logLine("[UDP-Mgr] set-trigger fail: socket not started"); return -2; }
    const qint64 n = sock_->writeDatagram(payload, dev.ip, listenPort_);
    emit logLine(QString("[UDP-Mgr] CMD_SET_TRIGGER SN=%1 mode=%2 bytes=%3 -> %4:%5")
                     .arg(sn, mode).arg(n).arg(dev.ip.toString()).arg(listenPort_));
    return n;
}

qint64 UdpDeviceManager::sendLensCommand(const QString& sn, const QString& cmdKey, int value)
{
    // 镜头命令走 TCP/JSON 通道（端口 9000）
    // 使用非阻塞 QTcpSocket + lambda，避免主线程阻塞卡 UI
    DeviceInfo dev;
    if (!getDevice(sn, dev)) { emit logLine("[TCP-Lens] lens-cmd fail: SN not found"); return -1; }

    QJsonObject obj;
    obj[cmdKey] = value;
    const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);

    auto* sock = new QTcpSocket();
    const QString logKey  = cmdKey;
    const int     logVal  = value;
    const QString logIp   = dev.ip.toString();

    // 连接成功后立即发送并关闭
    connect(sock, &QTcpSocket::connected, this, [sock, payload, logKey, logVal, logIp, this](){
        sock->write(payload);
        sock->disconnectFromHost();
        emit logLine(QString("[TCP-Lens] %1=%2 -> %3:9000").arg(logKey).arg(logVal).arg(logIp));
    });
    // 断开后自动释放
    connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
    // 连接失败也释放
    connect(sock, &QAbstractSocket::errorOccurred, this, [sock, logKey, logIp, this](QAbstractSocket::SocketError){
        emit logLine(QString("[TCP-Lens] connect fail: %1 -> %2:9000").arg(sock->errorString(), logIp));
        sock->deleteLater();
    });

    sock->connectToHost(dev.ip, 9000);
    return payload.size();
}
