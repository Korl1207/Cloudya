#pragma once

#include "network/frame.h"

#include <QHash>
#include <QHostAddress>
#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUuid>

namespace cloudya::network {

constexpr qint64 kMaxWriteQueue = 8 * 1024 * 1024;

enum class TransportErrorCode {
    None, InvalidEndpoint, ListenFailed, ConnectionFailed, RemoteClosed,
    SocketFailed, InvalidFrame, InvalidMessage, WriteQueueFull, NotConnected
};

struct TransportError {
    TransportErrorCode code = TransportErrorCode::None;
    QString message;
    bool ok() const { return code == TransportErrorCode::None; }
};

struct ConnectResult {
    QUuid sessionId;
    TransportError error;
    bool ok() const { return error.ok(); }
};

// Plain TCP framing layer. Session IDs are local handles, not authenticated peer IDs.
// The TLS/trust layer must gate application messages before using a session.
class TcpTransport : public QObject {
    Q_OBJECT
public:
    explicit TcpTransport(QObject *parent = nullptr);
    ~TcpTransport() override;

    TransportError listen(const QHostAddress &address, quint16 port);
    void stopListening();
    quint16 listeningPort() const;
    ConnectResult connectTo(const QHostAddress &address, quint16 port);
    TransportError send(const QUuid &sessionId, const Frame &frame);
    void disconnectFrom(const QUuid &sessionId);
    qint64 queuedBytes(const QUuid &sessionId) const;

signals:
    void sessionConnected(const QUuid &sessionId);
    void frameReceived(const QUuid &sessionId, const cloudya::network::Frame &frame);
    void sessionWritable(const QUuid &sessionId);
    void sessionClosed(const QUuid &sessionId, const cloudya::network::TransportError &error);

private:
    struct Session {
        QTcpSocket *socket = nullptr;
        FrameDecoder decoder;
        TransportError failure;
        bool connected = false;
    };

    void addSocket(QTcpSocket *socket, bool incoming, const QUuid &id);
    void closeSession(const QUuid &id, const TransportError &error);

    QTcpServer server_;
    QHash<QUuid, Session *> sessions_;
};

} // namespace cloudya::network

Q_DECLARE_METATYPE(cloudya::network::TransportError)
