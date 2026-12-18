#pragma once

#include "core/contracts.h"
#include "security/profile_security.h"

#include <QHash>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QTcpServer>
#include <functional>

namespace cloudya::network {

class IncomingTlsServer : public QTcpServer {
public:
  using QTcpServer::QTcpServer;
  std::function<void(QSslSocket *)> accepted;

protected:
  void incomingConnection(qintptr descriptor) override {
    auto *socket = new QSslSocket(this);
    if (!socket->setSocketDescriptor(descriptor)) {
      socket->deleteLater();
      return;
    }
    accepted(socket);
  }
};

// Only authenticated and folder-authorized frames are exposed to consumers.
class TlsPeerTransport : public PeerTransport {
  Q_OBJECT
public:
  explicit TlsPeerTransport(ProfileSecurity *security,
                            QObject *parent = nullptr);
  ~TlsPeerTransport() override;
  OperationResult listen(quint16 port) override;
  void refreshTrust();
  quint16 listeningPort() const;
  OperationResult connectTo(const PeerEndpoint &endpoint) override;
  OperationResult send(const QUuid &peerId, const Frame &frame) override;
  void disconnectFrom(const QUuid &peerId) override;

signals:
  void peerConnectionInitiated(const QUuid &peerId);
  void connectionFailed(const QUuid &peerId, const QString &reason);
  void accessDenied(const QUuid &peerId, const QUuid &folderId);

private:
  struct Session {
    QSslSocket *socket = nullptr;
    QUuid peerId;
    FrameDecoder decoder;
    bool helloReceived = false;
    bool helloAckReceived = false;
    bool authenticated = false;
  };

  QSslConfiguration configuration() const;
  void acceptSslErrors(QSslSocket *socket, const QList<QSslError> &errors);
  void addEncryptedSocket(QSslSocket *socket, const QUuid &expectedPeer);
  void consume(Session *session);
  void close(Session *session, const QString &reason);
  bool allowed(const QUuid &peerId, const Frame &frame,
               QUuid *folderId = nullptr) const;
  OperationResult write(Session *session, const Frame &frame);

  ProfileSecurity *security_;
  IncomingTlsServer server_;
  QHash<QSslSocket *, Session *> sessions_;
  QHash<QUuid, Session *> peers_;
};

} // namespace cloudya::network
