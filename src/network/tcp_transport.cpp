#include "network/tcp_transport.h"

#include <QAbstractSocket>
#include <QByteArrayView>

namespace cloudya::network {

TcpTransport::TcpTransport(QObject *parent) : QObject(parent) {
    connect(&server_, &QTcpServer::newConnection, this, [this] {
        while (server_.hasPendingConnections()) {
            auto *socket = server_.nextPendingConnection();
            addSocket(socket, true, QUuid::createUuid());
        }
    });
}

TcpTransport::~TcpTransport() {
    for (auto *session : sessions_) {
        session->socket->disconnect(this);
        session->socket->abort();
        delete session;
    }
}

TransportError TcpTransport::listen(const QHostAddress &address, quint16 port) {
    if (address.isNull() || address.protocol() != QAbstractSocket::IPv4Protocol)
        return {TransportErrorCode::InvalidEndpoint, QStringLiteral("Expected an IPv4 listen address")};
    if (server_.isListening())
        return {TransportErrorCode::ListenFailed, QStringLiteral("Already listening")};
    if (!server_.listen(address, port))
        return {TransportErrorCode::ListenFailed, server_.errorString()};
    return {};
}

void TcpTransport::stopListening() { server_.close(); }

quint16 TcpTransport::listeningPort() const { return server_.serverPort(); }

ConnectResult TcpTransport::connectTo(const QHostAddress &address, quint16 port) {
    if (address.isNull() || address.protocol() != QAbstractSocket::IPv4Protocol || port == 0)
        return {{}, {TransportErrorCode::InvalidEndpoint, QStringLiteral("Expected an IPv4 address and nonzero port")}};
    const QUuid id = QUuid::createUuid();
    auto *socket = new QTcpSocket(this);
    addSocket(socket, false, id);
    socket->connectToHost(address, port);
    return {id, {}};
}

TransportError TcpTransport::send(const QUuid &id, const Frame &frame) {
    const auto it = sessions_.constFind(id);
    if (it == sessions_.cend() || !(*it)->connected)
        return {TransportErrorCode::NotConnected, QStringLiteral("Session is not connected")};
    const auto encoded = encodeFrame(frame);
    if (!encoded)
        return {TransportErrorCode::InvalidMessage, QStringLiteral("Invalid type or payload exceeds frame limit")};
    auto *socket = (*it)->socket;
    if (socket->bytesToWrite() > kMaxWriteQueue - encoded->size())
        return {TransportErrorCode::WriteQueueFull, QStringLiteral("Write queue limit exceeded; retry when writable")};
    const qint64 accepted = socket->write(*encoded);
    if (accepted != encoded->size()) {
        const TransportError error{TransportErrorCode::SocketFailed, socket->errorString()};
        closeSession(id, error);
        return error;
    }
    return {};
}

void TcpTransport::disconnectFrom(const QUuid &id) {
    closeSession(id, {TransportErrorCode::RemoteClosed, QStringLiteral("Session closed locally")});
}

qint64 TcpTransport::queuedBytes(const QUuid &id) const {
    const auto it = sessions_.constFind(id);
    return it == sessions_.cend() ? 0 : (*it)->socket->bytesToWrite();
}

void TcpTransport::addSocket(QTcpSocket *socket, bool incoming, const QUuid &id) {
    socket->setParent(this);
    socket->setReadBufferSize(kMaxReadBuffer);
    auto *session = new Session;
    session->socket = socket;
    session->connected = incoming;
    sessions_.insert(id, session);

    connect(socket, &QTcpSocket::connected, this, [this, id] {
        const auto it = sessions_.find(id);
        if (it == sessions_.end()) return;
        (*it)->connected = true;
        emit sessionConnected(id);
    });
    connect(socket, &QTcpSocket::readyRead, this, [this, id] {
        const auto it = sessions_.find(id);
        if (it == sessions_.end()) return;
        auto *session = *it;
        while (session->socket->bytesAvailable() > 0) {
            const QByteArray bytes = session->socket->read(64 * 1024);
            const auto decoded = session->decoder.feed(QByteArrayView(bytes));
            if (!decoded.ok()) {
                closeSession(id, {TransportErrorCode::InvalidFrame, decoded.error});
                return;
            }
            for (const Frame &frame : decoded.frames) {
                emit frameReceived(id, frame);
                if (!sessions_.contains(id)) return;
            }
        }
    });
    connect(socket, &QTcpSocket::bytesWritten, this, [this, id](qint64) {
        if (sessions_.contains(id)) emit sessionWritable(id);
    });
    connect(socket, &QTcpSocket::errorOccurred, this, [this, id](QAbstractSocket::SocketError error) {
        if (error == QAbstractSocket::RemoteHostClosedError) return;
        const auto it = sessions_.find(id);
        if (it == sessions_.end()) return;
        closeSession(id, {(*it)->connected ? TransportErrorCode::SocketFailed
                                          : TransportErrorCode::ConnectionFailed,
                          (*it)->socket->errorString()});
    });
    connect(socket, &QTcpSocket::disconnected, this, [this, id] {
        closeSession(id, {TransportErrorCode::RemoteClosed, QStringLiteral("Peer disconnected")});
    });
    if (incoming) emit sessionConnected(id);
}

void TcpTransport::closeSession(const QUuid &id, const TransportError &error) {
    auto *session = sessions_.take(id);
    if (!session) return;
    session->socket->disconnect(this);
    session->socket->abort();
    session->socket->deleteLater();
    delete session;
    emit sessionClosed(id, error);
}

} // namespace cloudya::network
