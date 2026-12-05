#include "network/tls_peer_transport.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

namespace cloudya::network {
namespace {
constexpr qint64 kMaxWriteQueue = 8 * 1024 * 1024;
OperationResult failure(const QString &code, const QString &message) {
  return {code, message};
}

QByteArray json(const QJsonObject &object) {
  return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

bool needsFolder(MessageType type) {
  switch (type) {
  case MessageType::SyncStart:
  case MessageType::IndexPage:
  case MessageType::IndexEnd:
  case MessageType::FileRequest:
  case MessageType::FileBegin:
  case MessageType::SyncComplete:
    return true;
  default:
    return false;
  }
}

bool unsupportedTransfer(MessageType type) {
  return type == MessageType::FileChunk || type == MessageType::FileEnd ||
         type == MessageType::FileStored;
}

bool expectedError(QSslError::SslError error) {
  switch (error) {
  case QSslError::SelfSignedCertificate:
  case QSslError::UnableToGetLocalIssuerCertificate:
  case QSslError::UnableToVerifyFirstCertificate:
  case QSslError::InvalidCaCertificate:
  case QSslError::CertificateUntrusted:
  case QSslError::HostNameMismatch:
    return true;
  default:
    return false;
  }
}
} // namespace

TlsPeerTransport::TlsPeerTransport(ProfileSecurity *security, QObject *parent)
    : PeerTransport(parent), security_(security) {
  server_.accepted = [this](QSslSocket *socket) {
    socket->setSslConfiguration(configuration());
    socket->setPeerVerifyMode(QSslSocket::VerifyPeer);
    socket->setReadBufferSize(kMaxReadBuffer);
    connect(socket, &QSslSocket::sslErrors, this,
            [this, socket](const QList<QSslError> &errors) {
              acceptSslErrors(socket, errors);
            });
    connect(socket, &QSslSocket::encrypted, this,
            [this, socket] { addEncryptedSocket(socket, {}); });
    connect(socket, &QSslSocket::disconnected, socket, &QObject::deleteLater);
    QTimer::singleShot(15000, socket, [socket] {
      if (!socket->isEncrypted())
        socket->abort();
    });
    socket->startServerEncryption();
  };
}

TlsPeerTransport::~TlsPeerTransport() {
  while (!sessions_.isEmpty())
    close(sessions_.begin().value(), "Transport stopped");
}

QSslConfiguration TlsPeerTransport::configuration() const {
  auto config = QSslConfiguration::defaultConfiguration();
  config.setLocalCertificate(security_->certificate());
  config.setPrivateKey(security_->privateKey());
  config.setPeerVerifyMode(QSslSocket::VerifyPeer);
  config.setProtocol(QSsl::TlsV1_2OrLater);
  QList<QSslCertificate> anchors;
  const auto peers = security_->trustedPeers();
  if (peers.ok()) {
    for (const auto &peer : *peers.value)
      anchors.append(security_->certificateForPeer(peer.deviceId));
  }
  config.setCaCertificates(anchors);
  return config;
}

OperationResult TlsPeerTransport::listen(quint16 port) {
  if (!QSslSocket::supportsSsl())
    return failure("TLS_UNAVAILABLE", "No TLS backend is available");
  if (security_->certificate().isNull())
    return failure("IDENTITY", "Identity is not open");
  refreshTrust();
  if (!server_.listen(QHostAddress::AnyIPv4, port))
    return failure("LISTEN_FAILED", server_.errorString());
  return {};
}

void TlsPeerTransport::refreshTrust() {
  // Incoming sockets read the latest pins when accepted.
}

quint16 TlsPeerTransport::listeningPort() const { return server_.serverPort(); }

OperationResult TlsPeerTransport::connectTo(const PeerEndpoint &endpoint) {
  if (!QSslSocket::supportsSsl())
    return failure("TLS_UNAVAILABLE", "No TLS backend is available");
  if (endpoint.deviceId.isNull() || endpoint.port == 0 ||
      endpoint.address.protocol() != QAbstractSocket::IPv4Protocol)
    return failure("INVALID_ENDPOINT",
                   "Expected trusted device, IPv4 address and TCP port");
  const auto pinned = security_->certificateForPeer(endpoint.deviceId);
  if (pinned.isNull())
    return failure("UNKNOWN_DEVICE", "Device certificate is not trusted");
  if (peers_.contains(endpoint.deviceId))
    return failure("CONNECTED", "Device is already connected");
  auto *socket = new QSslSocket(this);
  socket->setSslConfiguration(configuration());
  socket->setPeerVerifyMode(QSslSocket::VerifyPeer);
  socket->setPeerVerifyName(endpoint.deviceId.toString(QUuid::WithoutBraces));
  socket->setReadBufferSize(kMaxReadBuffer);
  connect(socket, &QSslSocket::sslErrors, this,
          [this, socket](const QList<QSslError> &errors) {
            acceptSslErrors(socket, errors);
          });
  connect(socket, &QSslSocket::encrypted, this, [this, socket, endpoint] {
    addEncryptedSocket(socket, endpoint.deviceId);
  });
  connect(socket, &QSslSocket::errorOccurred, this,
          [this, socket, endpoint](QAbstractSocket::SocketError) {
            if (!sessions_.contains(socket)) {
              emit connectionFailed(endpoint.deviceId, socket->errorString());
              socket->deleteLater();
            }
          });
  QTimer::singleShot(15000, socket, [this, socket, endpoint] {
    if (socket->isEncrypted())
      return;
    if (!sessions_.contains(socket))
      emit connectionFailed(endpoint.deviceId, "TLS handshake timed out");
    socket->abort();
    socket->deleteLater();
  });
  socket->connectToHostEncrypted(endpoint.address.toString(), endpoint.port);
  return {};
}

void TlsPeerTransport::acceptSslErrors(QSslSocket *socket,
                                       const QList<QSslError> &errors) {
  if (security_->peerForCertificate(socket->peerCertificate()).isNull() ||
      errors.isEmpty()) {
    socket->abort();
    return;
  }
  for (const auto &item : errors) {
    if (!expectedError(item.error()) ||
        (!item.certificate().isNull() &&
         item.certificate().toDer() != socket->peerCertificate().toDer())) {
      socket->abort();
      return;
    }
  }
  socket->ignoreSslErrors(errors);
}

void TlsPeerTransport::addEncryptedSocket(QSslSocket *socket,
                                          const QUuid &expectedPeer) {
  const auto peerId = security_->peerForCertificate(socket->peerCertificate());
  if (peerId.isNull() || (!expectedPeer.isNull() && expectedPeer != peerId)) {
    if (!expectedPeer.isNull())
      emit connectionFailed(expectedPeer,
                            "Peer certificate or device ID does not match");
    socket->abort();
    socket->deleteLater();
    return;
  }
  auto *session = new Session;
  session->socket = socket;
  session->peerId = peerId;
  socket->setParent(this);
  socket->setReadBufferSize(kMaxReadBuffer);
  if (auto *existing = peers_.value(peerId, nullptr))
    close(existing, "Replaced by new authenticated session");
  sessions_.insert(socket, session);
  peers_.insert(peerId, session);
  connect(socket, &QSslSocket::readyRead, this,
          [this, session] { consume(session); });
  connect(socket, &QSslSocket::disconnected, this,
          [this, session] { close(session, "Peer disconnected"); });
  connect(socket, &QSslSocket::errorOccurred, this,
          [this, session](QAbstractSocket::SocketError) {
            if (sessions_.contains(session->socket))
              close(session, session->socket->errorString());
          });
  write(session,
        {MessageType::Hello, json({{"protocol_version", 1},
                                   {"device_id", security_->deviceId().toString(
                                                     QUuid::WithoutBraces)}})});
  if (socket->bytesAvailable())
    consume(session);
}

OperationResult TlsPeerTransport::write(Session *session, const Frame &frame) {
  const auto encoded = encodeFrame(frame);
  if (!encoded)
    return failure("INVALID_MESSAGE", "Invalid frame");
  if (session->socket->bytesToWrite() +
          session->socket->encryptedBytesToWrite() >
      kMaxWriteQueue - encoded->size())
    return failure("WRITE_QUEUE_FULL", "Write queue limit exceeded");
  if (session->socket->write(*encoded) != encoded->size())
    return failure("SOCKET", session->socket->errorString());
  return {};
}

bool TlsPeerTransport::allowed(const QUuid &peerId, const Frame &frame,
                               QUuid *folderId) const {
  if (!needsFolder(frame.type))
    return true;
  QJsonParseError parseError;
  const auto document = QJsonDocument::fromJson(frame.payload, &parseError);
  if (parseError.error != QJsonParseError::NoError || !document.isObject())
    return false;
  const QUuid id(document.object().value("folder_id").toString());
  if (folderId)
    *folderId = id;
  return security_->hasFolderAccess(id, peerId);
}

void TlsPeerTransport::consume(Session *session) {
  if (security_->peerForCertificate(session->socket->peerCertificate()) !=
      session->peerId) {
    close(session, "Peer certificate is no longer trusted");
    return;
  }
  while (session->socket->bytesAvailable()) {
    const auto bytes = session->socket->read(64 * 1024);
    const auto decoded = session->decoder.feed(QByteArrayView(bytes));
    if (!decoded.ok()) {
      close(session, decoded.error);
      return;
    }
    for (const auto &frame : decoded.frames) {
      if (!session->helloReceived) {
        if (frame.type != MessageType::Hello) {
          close(session, "Expected protocol Hello");
          return;
        }
        QJsonParseError parseError;
        const auto hello =
            QJsonDocument::fromJson(frame.payload, &parseError).object();
        if (parseError.error != QJsonParseError::NoError ||
            hello.value("protocol_version").toInt() != 1 ||
            QUuid(hello.value("device_id").toString()) != session->peerId) {
          close(session, "Protocol version or device ID mismatch");
          return;
        }
        session->helloReceived = true;
        write(session,
              {MessageType::HelloAck, json({{"protocol_version", 1}})});
        continue;
      }
      if (!session->helloAckReceived) {
        if (frame.type != MessageType::HelloAck ||
            QJsonDocument::fromJson(frame.payload)
                    .object()
                    .value("protocol_version")
                    .toInt() != 1) {
          close(session, "Expected protocol HelloAck");
          return;
        }
        session->helloAckReceived = true;
        session->authenticated = true;
        auto *socket = session->socket;
        emit peerAuthenticated(session->peerId);
        if (!sessions_.contains(socket))
          return;
        continue;
      }
      if (frame.type == MessageType::Hello ||
          frame.type == MessageType::HelloAck) {
        close(session, "Duplicate protocol greeting");
        return;
      }
      if (unsupportedTransfer(frame.type)) {
        close(session, "File transfer is not available");
        return;
      }
      QUuid folderId;
      if (!allowed(session->peerId, frame, &folderId)) {
        write(session,
              {MessageType::Error,
               json({{"code", "ACCESS_DENIED"},
                     {"message", "Folder access is not granted"},
                     {"folder_id", folderId.toString(QUuid::WithoutBraces)}})});
        emit accessDenied(session->peerId, folderId);
        continue;
      }
      auto *socket = session->socket;
      emit frameReceived(session->peerId, frame);
      if (!sessions_.contains(socket))
        return;
    }
  }
}

OperationResult TlsPeerTransport::send(const QUuid &peerId,
                                       const Frame &frame) {
  auto *session = peers_.value(peerId, nullptr);
  if (!session || !session->authenticated)
    return failure("NOT_CONNECTED", "Peer is not authenticated");
  if (security_->peerForCertificate(session->socket->peerCertificate()) !=
      peerId) {
    close(session, "Peer certificate is no longer trusted");
    return failure("UNKNOWN_DEVICE", "Peer certificate is no longer trusted");
  }
  if (unsupportedTransfer(frame.type))
    return failure("UNSUPPORTED_MESSAGE", "File transfer is not available");
  if (!allowed(peerId, frame))
    return failure("ACCESS_DENIED", "Folder access is not granted");
  return write(session, frame);
}

void TlsPeerTransport::disconnectFrom(const QUuid &peerId) {
  if (auto *session = peers_.value(peerId, nullptr))
    close(session, "Disconnected locally");
}

void TlsPeerTransport::close(Session *session, const QString &reason) {
  if (!session || !sessions_.remove(session->socket))
    return;
  peers_.remove(session->peerId);
  session->socket->disconnect(this);
  session->socket->abort();
  session->socket->deleteLater();
  const auto peerId = session->peerId;
  delete session;
  emit peerDisconnected(peerId, reason);
}
} // namespace cloudya::network
