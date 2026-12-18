#include "network/device_discovery.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkDatagram>
#include <QNetworkInterface>

namespace cloudya::network {
namespace {
constexpr int kMaxAnnouncementBytes = 1024;
constexpr int kAnnouncementIntervalMs = 2000;
constexpr qint64 kPeerExpiryMs = 8000;
constexpr int kMaxTrackedPeers = 128;

OperationResult failure(const QString &code, const QString &message) {
  return {code, message};
}

QString canonicalId(const QUuid &id) {
  return id.toString(QUuid::WithoutBraces);
}
} // namespace

DeviceDiscovery::DeviceDiscovery(QObject *parent) : QObject(parent) {
  clock_.start();
  connect(&socket_, &QUdpSocket::readyRead, this,
          &DeviceDiscovery::receiveDatagrams);
  announceTimer_.setInterval(kAnnouncementIntervalMs);
  connect(&announceTimer_, &QTimer::timeout, this, &DeviceDiscovery::announce);
  expiryTimer_.setInterval(kAnnouncementIntervalMs);
  connect(&expiryTimer_, &QTimer::timeout, this,
          &DeviceDiscovery::removeExpiredPeers);
}

OperationResult DeviceDiscovery::start(const QUuid &deviceId, quint16 tcpPort,
                                       quint16 discoveryPort) {
  if (deviceId.isNull() || tcpPort == 0 || discoveryPort == 0)
    return failure("DISCOVERY_CONFIG", "A device ID and nonzero ports are required");
  stop();
  if (!socket_.bind(QHostAddress::AnyIPv4, discoveryPort,
                    QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint))
    return failure("DISCOVERY_BIND", socket_.errorString());
  deviceId_ = deviceId;
  tcpPort_ = tcpPort;
  discoveryPort_ = discoveryPort;
  announce();
  announceTimer_.start();
  expiryTimer_.start();
  return {};
}

void DeviceDiscovery::stop() {
  announceTimer_.stop();
  expiryTimer_.stop();
  socket_.close();
  for (const auto &id : peers_.keys()) emit peerLost(id);
  peers_.clear();
  deviceId_ = {};
  tcpPort_ = 0;
  discoveryPort_ = 0;
}

void DeviceDiscovery::announce() {
  if (socket_.state() != QAbstractSocket::BoundState || deviceId_.isNull() || tcpPort_ == 0) return;
  const QJsonObject object{{"service", "cloudya-discovery"},
                           {"version", 1},
                           {"device_id", canonicalId(deviceId_)},
                           {"tcp_port", int(tcpPort_)}};
  const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
  QSet<QHostAddress> targets{QHostAddress::Broadcast, QHostAddress::LocalHost};
  for (const auto &interface : QNetworkInterface::allInterfaces()) {
    if (!(interface.flags() & QNetworkInterface::IsUp) ||
        (interface.flags() & QNetworkInterface::IsLoopBack)) continue;
    for (const auto &entry : interface.addressEntries()) {
      const auto address = entry.ip();
      const auto broadcast = entry.broadcast();
      if (address.protocol() == QAbstractSocket::IPv4Protocol &&
          !address.isLoopback() && !broadcast.isNull()) targets.insert(broadcast);
    }
  }
  for (const auto &target : targets) {
    if (socket_.writeDatagram(bytes, target, discoveryPort_) != bytes.size())
      emit discoveryError(socket_.errorString());
  }
}

QHash<QUuid, PeerEndpoint> DeviceDiscovery::peers() const {
  QHash<QUuid, PeerEndpoint> result;
  for (auto it = peers_.cbegin(); it != peers_.cend(); ++it)
    result.insert(it.key(), it->endpoint);
  return result;
}

void DeviceDiscovery::receiveDatagrams() {
  while (socket_.hasPendingDatagrams()) {
    QNetworkDatagram datagram = socket_.receiveDatagram(kMaxAnnouncementBytes + 1);
    const auto bytes = datagram.data();
    if (bytes.isEmpty() || bytes.size() > kMaxAnnouncementBytes ||
        datagram.senderAddress().protocol() != QAbstractSocket::IPv4Protocol)
      continue;
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) continue;
    const auto object = document.object();
    const auto idValue = object.value("device_id");
    const auto portValue = object.value("tcp_port");
    if (object.value("service").toString() != "cloudya-discovery" ||
        object.value("version").toInt(-1) != 1 || !idValue.isString() ||
        !portValue.isDouble() || portValue.toDouble() < 1 ||
        portValue.toDouble() > 65535 || portValue.toDouble() != int(portValue.toDouble()))
      continue;
    const QUuid id(idValue.toString());
    if (id.isNull() || canonicalId(id) != idValue.toString() || id == deviceId_) continue;
    const auto sender = datagram.senderAddress();
    if (sender.isNull() || sender == QHostAddress::AnyIPv4) continue;
    PeerEndpoint endpoint{id, sender, quint16(portValue.toInt())};
    auto existing = peers_.constFind(id);
    if (existing == peers_.cend() && peers_.size() >= kMaxTrackedPeers) continue;
    const bool changed = existing == peers_.cend() ||
        existing->endpoint.address != endpoint.address ||
        existing->endpoint.port != endpoint.port;
    peers_.insert(id, SeenPeer{endpoint, clock_.elapsed()});
    if (changed) emit peerFound(endpoint);
  }
}

void DeviceDiscovery::removeExpiredPeers() {
  const auto now = clock_.elapsed();
  for (auto it = peers_.begin(); it != peers_.end();) {
    if (now - it->lastSeenMs > kPeerExpiryMs) {
      const auto id = it.key();
      it = peers_.erase(it);
      emit peerLost(id);
    } else ++it;
  }
}

} // namespace cloudya::network
