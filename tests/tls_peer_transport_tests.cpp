#include "network/tls_peer_transport.h"
#include "storage/local_index.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSslConfiguration>
#include <QTemporaryDir>
#include <QtTest>

using namespace cloudya;
using namespace cloudya::network;

class TlsPeerTransportTests : public QObject {
  Q_OBJECT
private slots:
  void mutualTrustAndFolderGate() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileSecurity a(temp.filePath("a")), b(temp.filePath("b"));
    QVERIFY(a.open().ok());
    QVERIFY(b.open().ok());
    QVERIFY(a.trustCertificate(b.certificate().toPem(), b.fingerprint()).ok());
    QVERIFY(b.trustCertificate(a.certificate().toPem(), a.fingerprint()).ok());
    TlsPeerTransport server(&a), client(&b);
    QSignalSpy serverAuth(&server, &PeerTransport::peerAuthenticated);
    QSignalSpy clientAuth(&client, &PeerTransport::peerAuthenticated);
    QSignalSpy clientInitiated(&client, &TlsPeerTransport::peerConnectionInitiated);
    QSignalSpy serverInitiated(&server, &TlsPeerTransport::peerConnectionInitiated);
    QSignalSpy denied(&server, &TlsPeerTransport::accessDenied);
    QSignalSpy received(&server, &PeerTransport::frameReceived);
    QVERIFY(server.listen(0).ok());
    QVERIFY(client
                .connectTo({a.deviceId(), QHostAddress::LocalHost,
                            server.listeningPort()})
                .ok());
    QTRY_COMPARE_WITH_TIMEOUT(serverAuth.size(), 1, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(clientAuth.size(), 1, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(clientInitiated.size(), 1, 3000);
    QCOMPARE(serverInitiated.size(), 0);
    QCOMPARE(serverAuth.first().first().toUuid(), b.deviceId());
    const auto folder = QUuid::createUuid();
    const auto root = temp.filePath("shared");
    QVERIFY(QDir().mkpath(root));
    LocalIndex index(temp.filePath("b"));
    QVERIFY(index.open().ok());
    QVERIFY(index.bindFolder(folder, root).ok());
    QVERIFY(b.grantFolder(folder, a.deviceId()).ok());
    Frame request{
        MessageType::SyncStart,
        QJsonDocument(
            QJsonObject{{"folder_id", folder.toString(QUuid::WithoutBraces)}})
            .toJson(QJsonDocument::Compact)};
    QVERIFY(client.send(a.deviceId(), request).ok());
    QTRY_COMPARE_WITH_TIMEOUT(denied.size(), 1, 5000);
    QCOMPARE(received.size(), 0);
    QCOMPARE(denied.first().at(1).toUuid(), folder);
    Frame fileRequest{
        MessageType::FileRequest,
        QJsonDocument(
            QJsonObject{{"folder_id", folder.toString(QUuid::WithoutBraces)},
                        {"relative_path", "secret.txt"},
                        {"version_id",
                         QUuid::createUuid().toString(QUuid::WithoutBraces)}})
            .toJson(QJsonDocument::Compact)};
    QVERIFY(client.send(a.deviceId(), fileRequest).ok());
    QTRY_COMPARE_WITH_TIMEOUT(denied.size(), 2, 5000);
    QCOMPARE(received.size(), 0);
    Frame indexPage{
        MessageType::IndexPage,
        QJsonDocument(
            QJsonObject{{"folder_id", folder.toString(QUuid::WithoutBraces)},
                        {"entries", QJsonArray{}}})
            .toJson(QJsonDocument::Compact)};
    QVERIFY(client.send(a.deviceId(), indexPage).ok());
    QTRY_COMPARE_WITH_TIMEOUT(denied.size(), 3, 5000);
    QCOMPARE(received.size(), 0);
    // A separate local grant is required before either index or file request is
    // exposed.
    LocalIndex serverIndex(temp.filePath("a"));
    QVERIFY(serverIndex.open().ok());
    const auto serverRoot = temp.filePath("server-shared");
    QVERIFY(QDir().mkpath(serverRoot));
    QVERIFY(serverIndex.bindFolder(folder, serverRoot).ok());
    QVERIFY(a.grantFolder(folder, b.deviceId()).ok());
    QVERIFY(client.send(a.deviceId(), request).ok());
    QTRY_COMPARE_WITH_TIMEOUT(received.size(), 1, 5000);
  }

  void unknownCertificateNeverAuthenticates() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileSecurity known(temp.filePath("known")),
        unknown(temp.filePath("unknown"));
    QVERIFY(known.open().ok());
    QVERIFY(unknown.open().ok());
    QVERIFY(
        unknown
            .trustCertificate(known.certificate().toPem(), known.fingerprint())
            .ok());
    TlsPeerTransport server(&known), client(&unknown);
    QSignalSpy serverAuth(&server, &PeerTransport::peerAuthenticated);
    QVERIFY(server.listen(0).ok());
    QVERIFY(client
                .connectTo({known.deviceId(), QHostAddress::LocalHost,
                            server.listeningPort()})
                .ok());
    QTest::qWait(1500);
    QCOMPARE(serverAuth.size(), 0);
  }

  void replacedCertificateNeverAuthenticates() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileSecurity known(temp.filePath("known")),
        original(temp.filePath("original"));
    QVERIFY(known.open().ok());
    QVERIFY(original.open().ok());
    QVERIFY(known
                .trustCertificate(original.certificate().toPem(),
                                  original.fingerprint())
                .ok());
    const auto replacementPath = temp.filePath("replacement");
    {
      LocalIndex index(replacementPath);
      QVERIFY(index.open().ok());
    }
    {
      auto db = QSqlDatabase::addDatabase("QSQLITE", "replacement-setup");
      db.setDatabaseName(replacementPath + "/index.sqlite");
      QVERIFY(db.open());
      {
        QSqlQuery update(db);
        QVERIFY(update.exec("UPDATE profile SET device_id='" +
                            original.deviceId().toString(QUuid::WithoutBraces) +
                            "'"));
      }
      db.close();
      db = QSqlDatabase();
      QSqlDatabase::removeDatabase("replacement-setup");
    }
    ProfileSecurity replacement(replacementPath);
    QVERIFY(replacement.open().ok());
    QCOMPARE(replacement.deviceId(), original.deviceId());
    QVERIFY(replacement.certificate().toDer() !=
            original.certificate().toDer());
    QVERIFY(
        replacement
            .trustCertificate(known.certificate().toPem(), known.fingerprint())
            .ok());
    TlsPeerTransport server(&known), client(&replacement);
    QSignalSpy authenticated(&server, &PeerTransport::peerAuthenticated);
    QVERIFY(server.listen(0).ok());
    QVERIFY(client
                .connectTo({known.deviceId(), QHostAddress::LocalHost,
                            server.listeningPort()})
                .ok());
    QTest::qWait(1500);
    QCOMPARE(authenticated.size(), 0);
    const auto folder = QUuid::createUuid();
    const auto root = temp.filePath("known-folder");
    QVERIFY(QDir().mkpath(root));
    LocalIndex index(temp.filePath("known"));
    QVERIFY(index.open().ok());
    QVERIFY(index.bindFolder(folder, root).ok());
    QVERIFY(known.grantFolder(folder, original.deviceId()).ok());
    QCOMPARE(known
                 .trustCertificate(replacement.certificate().toPem(),
                                   replacement.fingerprint())
                 .code,
             QString("CERTIFICATE_CHANGED"));
    QVERIFY(known.hasFolderAccess(folder, original.deviceId()));
    QVERIFY(known
                .trustCertificate(replacement.certificate().toPem(),
                                  replacement.fingerprint(), true)
                .ok());
    QVERIFY(!known.hasFolderAccess(folder, original.deviceId()));
    QVERIFY(client
                .connectTo({known.deviceId(), QHostAddress::LocalHost,
                            server.listeningPort()})
                .ok());
    QTRY_COMPARE_WITH_TIMEOUT(authenticated.size(), 1, 5000);
  }

  void wrongHelloDeviceIdNeverAuthenticates() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileSecurity a(temp.filePath("a")), b(temp.filePath("b"));
    QVERIFY(a.open().ok());
    QVERIFY(b.open().ok());
    QVERIFY(a.trustCertificate(b.certificate().toPem(), b.fingerprint()).ok());
    TlsPeerTransport server(&a);
    QSignalSpy authenticated(&server, &PeerTransport::peerAuthenticated);
    QSignalSpy disconnected(&server, &PeerTransport::peerDisconnected);
    QVERIFY(server.listen(0).ok());
    QSslSocket raw;
    auto config = QSslConfiguration::defaultConfiguration();
    config.setLocalCertificate(b.certificate());
    config.setPrivateKey(b.privateKey());
    config.setCaCertificates({a.certificate()});
    config.setPeerVerifyMode(QSslSocket::VerifyPeer);
    raw.setSslConfiguration(config);
    raw.setPeerVerifyName(a.deviceId().toString(QUuid::WithoutBraces));
    connect(&raw, &QSslSocket::encrypted, &raw, [&raw] {
      const auto payload =
          QJsonDocument(QJsonObject{{"protocol_version", 1},
                                    {"device_id", QUuid::createUuid().toString(
                                                      QUuid::WithoutBraces)}})
              .toJson(QJsonDocument::Compact);
      raw.write(*encodeFrame({MessageType::Hello, payload}));
    });
    raw.connectToHostEncrypted("127.0.0.1", server.listeningPort());
    QTRY_COMPARE_WITH_TIMEOUT(disconnected.size(), 1, 5000);
    QCOMPARE(authenticated.size(), 0);
  }
};

QTEST_MAIN(TlsPeerTransportTests)
#include "tls_peer_transport_tests.moc"
