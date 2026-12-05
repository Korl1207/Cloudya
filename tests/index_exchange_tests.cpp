#include "sync/index_exchange.h"
#include "storage/local_index.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace cloudya;

class IndexExchangeTests : public QObject {
  Q_OBJECT
private slots:
  void invitationAndFullIndexes() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto aProfile = temp.filePath("a-profile");
    const auto bProfile = temp.filePath("b-profile");
    const auto aRoot = temp.filePath("a-root");
    const auto bRoot = temp.filePath("b-root");
    QVERIFY(QDir().mkpath(aRoot));
    QVERIFY(QDir().mkpath(bRoot));
    QFile source(QDir(aRoot).filePath("note.txt"));
    QVERIFY(source.open(QIODevice::WriteOnly));
    QCOMPARE(source.write("hello"), qint64(5));
    source.close();

    ProfileSecurity aSecurity(aProfile), bSecurity(bProfile);
    QVERIFY(aSecurity.open().ok());
    QVERIFY(bSecurity.open().ok());
    QVERIFY(aSecurity.trustCertificate(bSecurity.certificate().toPem(),
                                       bSecurity.fingerprint()).ok());
    QVERIFY(bSecurity.trustCertificate(aSecurity.certificate().toPem(),
                                       aSecurity.fingerprint()).ok());
    const auto folder = QUuid::createUuid();
    LocalIndex aIndex(aProfile);
    QVERIFY(aIndex.open().ok());
    QVERIFY(aIndex.bindFolder(folder, aRoot).ok());
    QVERIFY(aSecurity.grantFolder(folder, bSecurity.deviceId()).ok());

    network::TlsPeerTransport aTransport(&aSecurity), bTransport(&bSecurity);
    QVERIFY(aTransport.listen(0).ok());
    QVERIFY(bTransport.listen(0).ok());
    IndexExchange a(aProfile, &aSecurity, &aTransport);
    IndexExchange b(bProfile, &bSecurity, &bTransport);
    int aFinished = 0, bFinished = 0, bPlans = 0, aRequests = 0;
    QObject::connect(&a, &IndexExchange::exchangeFinished, &a,
                     [&](const QUuid &, const QUuid &, int count) {
                       QCOMPARE(count, 0); ++aFinished;
                     });
    QObject::connect(&b, &IndexExchange::exchangeFinished, &b,
                     [&](const QUuid &, const QUuid &, int count) {
                       bPlans = count; ++bFinished;
                     });
    QObject::connect(&a, &IndexExchange::fileRequested, &a,
                     [&](const QUuid &, const QUuid &, const QString &path,
                         const QUuid &) { QCOMPARE(path, QString("note.txt")); ++aRequests; });
    QObject::connect(&b, &IndexExchange::invitationReceived, &b,
                     [&](const QUuid &peer, const QUuid &id, const QString &) {
                       QCOMPARE(peer, aSecurity.deviceId());
                       QCOMPARE(id, folder);
                       QVERIFY(b.accept(id, peer, bRoot).ok());
                     });

    QSignalSpy authenticated(&aTransport, &network::TlsPeerTransport::peerAuthenticated);
    QSignalSpy denied(&bTransport, &network::TlsPeerTransport::accessDenied);
    QSignalSpy beforeAcceptance(&bTransport, &network::TlsPeerTransport::frameReceived);
    QVERIFY(aTransport.connectTo({bSecurity.deviceId(), QHostAddress::LocalHost,
                                  bTransport.listeningPort()}).ok());
    QTRY_VERIFY_WITH_TIMEOUT(authenticated.size() >= 1, 5000);
    QVERIFY(aTransport.send(bSecurity.deviceId(),
      {network::MessageType::SyncStart,
       QJsonDocument(QJsonObject{{"folder_id", folder.toString(QUuid::WithoutBraces)}})
         .toJson(QJsonDocument::Compact)}).ok());
    QTRY_COMPARE_WITH_TIMEOUT(denied.size(), 1, 5000);
    QCOMPARE(beforeAcceptance.size(), 0);
    QVERIFY(a.invite(folder, bSecurity.deviceId()).ok());
    QTRY_COMPARE_WITH_TIMEOUT(aFinished, 1, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bFinished, 1, 5000);
    QCOMPARE(bPlans, 1);
    QTRY_COMPARE_WITH_TIMEOUT(aRequests, 1, 5000);

    LocalIndex bIndex(bProfile);
    QVERIFY(bIndex.open().ok());
    QVERIFY(QFile::copy(source.fileName(), QDir(bRoot).filePath("note.txt")));
    const auto versions = aIndex.versions(folder);
    QVERIFY(versions.ok());
    QCOMPARE(versions.value->size(), 1);
    QVERIFY(bIndex.recordAccepted(versions.value->first()).ok());
    QVERIFY(b.start(folder, aSecurity.deviceId()).ok());
    QTRY_COMPARE_WITH_TIMEOUT(aFinished, 2, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bFinished, 2, 5000);
    QCOMPARE(bPlans, 0);
    QCOMPARE(aRequests, 1);
  }
};

QTEST_GUILESS_MAIN(IndexExchangeTests)
#include "index_exchange_tests.moc"
