#include "network/tcp_transport.h"

#include <QCoreApplication>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTest>
#include <QTimer>
#include <QtEndian>

using namespace cloudya::network;

class TcpTransportTests : public QObject {
    Q_OBJECT
private slots:
    void twoProcessesExchangeBothWays();
    void invalidFrameDisconnectAndReconnect();
    void writeQueueIsBounded();
    void connectionFailureAndDisconnect();
};

void TcpTransportTests::twoProcessesExchangeBothWays() {
    TcpTransport parent;
    QVERIFY(parent.listen(QHostAddress::LocalHost, 0).ok());
    QSignalSpy connected(&parent, &TcpTransport::sessionConnected);
    QSignalSpy received(&parent, &TcpTransport::frameReceived);
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--child"), QString::number(parent.listeningPort())});
    QVERIFY(child.waitForStarted());
    QTRY_COMPARE(connected.size(), 1);
    const QUuid id = connected.first().first().toUuid();
    QTRY_COMPARE(received.size(), 1);
    QCOMPARE(qvariant_cast<Frame>(received.first().at(1)).type, MessageType::Hello);
    QCOMPARE(qvariant_cast<Frame>(received.first().at(1)).payload, QByteArray("from-child"));
    QVERIFY(parent.send(id, {MessageType::SyncStart, "from-parent"}).ok());
    QTRY_COMPARE(child.state(), QProcess::NotRunning);
    QCOMPARE(child.exitCode(), 0);
}

void TcpTransportTests::invalidFrameDisconnectAndReconnect() {
    TcpTransport transport;
    QVERIFY(transport.listen(QHostAddress::LocalHost, 0).ok());
    QSignalSpy closed(&transport, &TcpTransport::sessionClosed);
    QSignalSpy connected(&transport, &TcpTransport::sessionConnected);
    QSignalSpy received(&transport, &TcpTransport::frameReceived);
    QTcpSocket raw;
    raw.connectToHost(QHostAddress::LocalHost, transport.listeningPort());
    QVERIFY(raw.waitForConnected());
    QTRY_COMPARE(connected.size(), 1);
    QByteArray bad(4, '\0');
    qToBigEndian<quint32>(kMaxFrameBody + 1, reinterpret_cast<uchar *>(bad.data()));
    QCOMPARE(raw.write(bad), qint64(bad.size()));
    QTRY_COMPARE(closed.size(), 1);
    QCOMPARE(qvariant_cast<TransportError>(closed.first().at(1)).code,
             TransportErrorCode::InvalidFrame);
    QVERIFY(received.isEmpty());
    QTRY_COMPARE(raw.state(), QAbstractSocket::UnconnectedState);

    QTcpSocket fresh;
    fresh.connectToHost(QHostAddress::LocalHost, transport.listeningPort());
    QVERIFY(fresh.waitForConnected());
    QTRY_COMPARE(connected.size(), 2);
    const QByteArray valid = *encodeFrame({MessageType::Hello, "recovered"});
    QCOMPARE(fresh.write(valid.left(3)), qint64(3));
    QVERIFY(fresh.waitForBytesWritten());
    QTest::qWait(10);
    QVERIFY(received.isEmpty());
    const QByteArray next = *encodeFrame({MessageType::HelloAck, "second"});
    QCOMPARE(fresh.write(valid.mid(3) + next), qint64(valid.size() - 3 + next.size()));
    QTRY_COMPARE(received.size(), 2);
    QCOMPARE(qvariant_cast<Frame>(received.first().at(1)).payload, QByteArray("recovered"));
    QCOMPARE(qvariant_cast<Frame>(received.last().at(1)).payload, QByteArray("second"));
}

void TcpTransportTests::writeQueueIsBounded() {
    QTcpServer sink;
    QVERIFY(sink.listen(QHostAddress::LocalHost));
    TcpTransport sender;
    QSignalSpy connected(&sender, &TcpTransport::sessionConnected);
    const auto connection = sender.connectTo(QHostAddress::LocalHost, sink.serverPort());
    QVERIFY(connection.ok());
    QVERIFY(sink.waitForNewConnection());
    QTRY_COMPARE(connected.size(), 1);
    auto *blockedReader = sink.nextPendingConnection();
    blockedReader->setReadBufferSize(1);
    const Frame frame{MessageType::FileChunk, QByteArray(kMaxFrameBody - 2, 'x')};
    TransportError result;
    for (int i = 0; i < 2000; ++i) {
        result = sender.send(connection.sessionId, frame);
        if (!result.ok()) break;
    }
    QCOMPARE(result.code, TransportErrorCode::WriteQueueFull);
    QVERIFY(sender.queuedBytes(connection.sessionId) <= kMaxWriteQueue);
    sender.disconnectFrom(connection.sessionId);
}

void TcpTransportTests::connectionFailureAndDisconnect() {
    QTcpServer reservation;
    QVERIFY(reservation.listen(QHostAddress::LocalHost));
    const quint16 unusedPort = reservation.serverPort();
    reservation.close();
    TcpTransport transport;
    QSignalSpy closed(&transport, &TcpTransport::sessionClosed);
    const auto failed = transport.connectTo(QHostAddress::LocalHost, unusedPort);
    QVERIFY(failed.ok());
    QTRY_COMPARE(closed.size(), 1);
    QCOMPARE(qvariant_cast<TransportError>(closed.first().at(1)).code,
             TransportErrorCode::ConnectionFailed);
    QCOMPARE(transport.send(failed.sessionId, {MessageType::Hello, {}}).code,
             TransportErrorCode::NotConnected);

    QVERIFY(transport.listen(QHostAddress::LocalHost, 0).ok());
    QSignalSpy connected(&transport, &TcpTransport::sessionConnected);
    QTcpSocket peer;
    peer.connectToHost(QHostAddress::LocalHost, transport.listeningPort());
    QVERIFY(peer.waitForConnected());
    QTRY_COMPARE(connected.size(), 1);
    peer.disconnectFromHost();
    QTRY_COMPARE(peer.state(), QAbstractSocket::UnconnectedState);
    QTRY_COMPARE(closed.size(), 2);
    QCOMPARE(qvariant_cast<TransportError>(closed.last().at(1)).code,
             TransportErrorCode::RemoteClosed);
}

static int runChild(quint16 port) {
    TcpTransport transport;
    QTimer::singleShot(5000, &transport, [] { QCoreApplication::exit(2); });
    QObject::connect(&transport, &TcpTransport::sessionConnected, &transport,
                     [&transport](const QUuid &id) {
        if (!transport.send(id, {MessageType::Hello, "from-child"}).ok())
            QCoreApplication::exit(3);
    });
    QObject::connect(&transport, &TcpTransport::frameReceived, &transport,
                     [](const QUuid &, const Frame &frame) {
        QCoreApplication::exit(frame.type == MessageType::SyncStart
                                   && frame.payload == "from-parent" ? 0 : 4);
    });
    QObject::connect(&transport, &TcpTransport::sessionClosed, &transport,
                     [](const QUuid &, const TransportError &) { QCoreApplication::exit(5); });
    if (!transport.connectTo(QHostAddress::LocalHost, port).ok()) return 6;
    return QCoreApplication::exec();
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().size() == 3 && app.arguments().at(1) == QStringLiteral("--child")) {
        bool ok = false;
        const auto port = app.arguments().at(2).toUShort(&ok);
        return ok ? runChild(port) : 7;
    }
    TcpTransportTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tcp_transport_tests.moc"
