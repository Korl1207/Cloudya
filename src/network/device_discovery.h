#pragma once

#include "core/contracts.h"

#include <QHash>
#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <QUdpSocket>

namespace cloudya::network {

class DeviceDiscovery final : public QObject {
  Q_OBJECT
public:
  explicit DeviceDiscovery(QObject *parent = nullptr);
  OperationResult start(const QUuid &deviceId, quint16 tcpPort,
                        quint16 discoveryPort = 4243);
  void stop();
  void announce();
  QHash<QUuid, PeerEndpoint> peers() const;

signals:
  void peerFound(const cloudya::PeerEndpoint &endpoint);
  void peerLost(const QUuid &deviceId);
  void discoveryError(const QString &message);

private slots:
  void receiveDatagrams();
  void removeExpiredPeers();

private:
  struct SeenPeer {
    PeerEndpoint endpoint;
    qint64 lastSeenMs = 0;
  };
  QUuid deviceId_;
  quint16 tcpPort_ = 0;
  quint16 discoveryPort_ = 0;
  QUdpSocket socket_;
  QElapsedTimer clock_;
  QTimer announceTimer_;
  QTimer expiryTimer_;
  QHash<QUuid, SeenPeer> peers_;
};

} // namespace cloudya::network
