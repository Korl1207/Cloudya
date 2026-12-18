#include "sync/index_exchange.h"
#include "storage/local_index.h"

#include <QDir>
#include <QCryptographicHash>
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
    const auto nonemptyRoot = temp.filePath("nonempty-root");
    QVERIFY(QDir().mkpath(aRoot));
    QVERIFY(QDir().mkpath(bRoot));
    QVERIFY(QDir().mkpath(nonemptyRoot));
    QFile existingFile(QDir(nonemptyRoot).filePath("existing.txt"));
    QVERIFY(existingFile.open(QIODevice::WriteOnly));
    existingFile.close();
    QFile source(QDir(aRoot).filePath("note.txt"));
    QVERIFY(source.open(QIODevice::WriteOnly));
    QCOMPARE(source.write("hello"), qint64(5));
    source.close();
    const QByteArray large(180000, 'x');
    QFile largeSource(QDir(aRoot).filePath("large.bin"));
    QVERIFY(largeSource.open(QIODevice::WriteOnly));
    QCOMPARE(largeSource.write(large), qint64(large.size()));
    largeSource.close();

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
    int aFinished = 0, bFinished = 0, bPlans = 0, aRequests = 0, bRequests = 0;
    int aComplete = 0, bComplete = 0;
    int aConflictDone = 0, bConflictDone = 0;
    int aRejected = 0, bInvitations = 0;
    QObject::connect(&a, &IndexExchange::statusChanged, &a,
                     [&](const SyncStatus &status) {
                       if (status.phase == SyncPhase::Complete) ++aComplete;
                       if (status.phase == SyncPhase::Conflict && status.relativePath.isEmpty()) ++aConflictDone;
                       if (status.errorCode == "FOLDER_REJECTED") ++aRejected;
                     });
    QObject::connect(&b, &IndexExchange::statusChanged, &b,
                     [&](const SyncStatus &status) {
                       if (status.phase == SyncPhase::Complete) ++bComplete;
                       if (status.phase == SyncPhase::Conflict && status.relativePath.isEmpty()) ++bConflictDone;
                     });
    QObject::connect(&a, &IndexExchange::exchangeFinished, &a,
                     [&](const QUuid &, const QUuid &, int count) {
                       Q_UNUSED(count); ++aFinished;
                     });
    QObject::connect(&b, &IndexExchange::exchangeFinished, &b,
                     [&](const QUuid &, const QUuid &, int count) {
                       bPlans = count; ++bFinished;
                     });
    QObject::connect(&a, &IndexExchange::fileRequested, &a,
                     [&](const QUuid &, const QUuid &, const QString &path,
                         const QUuid &) { QVERIFY(path == "note.txt" || path == "large.bin"); ++aRequests; });
    QObject::connect(&b, &IndexExchange::fileRequested, &b,
                     [&](const QUuid &, const QUuid &, const QString &,
                         const QUuid &) { ++bRequests; });
    QObject::connect(&b, &IndexExchange::invitationReceived, &b,
                     [&](const QUuid &peer, const QUuid &id, const QString &) {
                       QCOMPARE(peer, aSecurity.deviceId());
                       QCOMPARE(id, folder);
                       if (++bInvitations == 1) {
                         const auto invalid = b.accept(id, peer, nonemptyRoot);
                         QVERIFY(!invalid.ok());
                         QCOMPARE(invalid.code, QString("FOLDER"));
                         return;
                       }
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
    QTRY_COMPARE_WITH_TIMEOUT(aRejected, 1, 5000);
    QVERIFY(a.invite(folder, bSecurity.deviceId()).ok());
    QTRY_COMPARE_WITH_TIMEOUT(aFinished, 1, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bFinished, 1, 5000);
    QCOMPARE(bPlans, 2);
    QTRY_COMPARE_WITH_TIMEOUT(aRequests, 2, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(aComplete, 1, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bComplete, 1, 5000);

    LocalIndex bIndex(bProfile);
    QVERIFY(bIndex.open().ok());
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(QDir(bRoot).filePath("note.txt")), 5000);
    QFile received(QDir(bRoot).filePath("note.txt"));
    QVERIFY(received.open(QIODevice::ReadOnly));
    const auto receivedNote = received.readAll();
    QCOMPARE(receivedNote, QByteArray("hello"));
    QCOMPARE(QCryptographicHash::hash(receivedNote, QCryptographicHash::Sha256),
             QCryptographicHash::hash(QByteArray("hello"),
                                      QCryptographicHash::Sha256));
    received.close();
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(QDir(bRoot).filePath("large.bin")), 5000);
    QFile largeReceived(QDir(bRoot).filePath("large.bin"));
    QVERIFY(largeReceived.open(QIODevice::ReadOnly));
    const auto receivedLarge = largeReceived.readAll();
    QCOMPARE(receivedLarge, large);
    QCOMPARE(QCryptographicHash::hash(receivedLarge, QCryptographicHash::Sha256),
             QCryptographicHash::hash(large, QCryptographicHash::Sha256));
    largeReceived.close();
    const auto versions = aIndex.versions(folder);
    QVERIFY(versions.ok());
    QCOMPARE(versions.value->size(), 2);
    for (const auto &version : *versions.value) {
      QFile snapshot(aIndex.archivedPath(version));
      QVERIFY(snapshot.open(QIODevice::ReadOnly));
      QCOMPARE(QCryptographicHash::hash(snapshot.readAll(), QCryptographicHash::Sha256),
               version.sha256);
    }
    const auto receivedVersions = bIndex.versions(folder);
    QVERIFY(receivedVersions.ok());
    QCOMPARE(receivedVersions.value->size(), 2);
    for (int i = 0; i < 2; ++i)
      QCOMPARE(receivedVersions.value->at(i).versionId, versions.value->at(i).versionId);
    QVERIFY(b.start(folder, aSecurity.deviceId()).ok());
    QTRY_COMPARE_WITH_TIMEOUT(aFinished, 2, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bFinished, 2, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(aComplete, 2, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bComplete, 2, 5000);
    QCOMPARE(bPlans, 0);
    QCOMPARE(aRequests, 2);

    const QByteArray reverseContent = "created on B and synchronized to A";
    QFile reverseSource(QDir(bRoot).filePath("from-b.txt"));
    QVERIFY(reverseSource.open(QIODevice::WriteOnly));
    QCOMPARE(reverseSource.write(reverseContent), qint64(reverseContent.size()));
    reverseSource.close();
    QVERIFY(b.start(folder, aSecurity.deviceId()).ok());
    QTRY_VERIFY_WITH_TIMEOUT([&] {
      QFile receivedOnA(QDir(aRoot).filePath("from-b.txt"));
      if (!receivedOnA.open(QIODevice::ReadOnly)) return false;
      const auto bytes = receivedOnA.readAll();
      return bytes == reverseContent &&
             QCryptographicHash::hash(bytes, QCryptographicHash::Sha256) ==
                 QCryptographicHash::hash(reverseContent,
                                          QCryptographicHash::Sha256);
    }(), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(aFinished, 3, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bFinished, 3, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(aComplete, 3, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bComplete, 3, 5000);

    const QByteArray updated(4 * 1024 * 1024, 'y');
    QVERIFY(largeSource.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(largeSource.write(updated), qint64(updated.size()));
    largeSource.close();
    bool interrupted = false;
    QObject::connect(&b, &IndexExchange::statusChanged, &b,
                     [&](const SyncStatus &status) {
                       if (!interrupted && status.relativePath == "large.bin" &&
                           status.bytesDone > 0) {
                         interrupted = true;
                         bTransport.disconnectFrom(aSecurity.deviceId());
                       }
                     });
    QVERIFY(a.start(folder, bSecurity.deviceId()).ok());
    QTRY_VERIFY_WITH_TIMEOUT(interrupted, 5000);
    QFile oldFile(QDir(bRoot).filePath("large.bin"));
    QVERIFY(oldFile.open(QIODevice::ReadOnly));
    QCOMPARE(oldFile.readAll(), large);
    oldFile.close();

    QVERIFY(aTransport.connectTo({bSecurity.deviceId(), QHostAddress::LocalHost,
                                  bTransport.listeningPort()}).ok());
    QTRY_VERIFY_WITH_TIMEOUT(authenticated.size() >= 2, 5000);
    QVERIFY(a.start(folder, bSecurity.deviceId()).ok());
    QTRY_VERIFY_WITH_TIMEOUT([&] {
      QFile file(QDir(bRoot).filePath("large.bin"));
      return file.open(QIODevice::ReadOnly) && file.size() == updated.size() &&
             file.readAll() == updated;
    }(), 10000);
    QTRY_COMPARE_WITH_TIMEOUT(aComplete, 4, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bComplete, 4, 5000);
    const QByteArray newer(4 * 1024 * 1024, 'z');
    QVERIFY(largeSource.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(largeSource.write(newer), qint64(newer.size()));
    largeSource.close();
    bool changedTarget = false;
    bool targetConflictReported = false;
    QObject::connect(&b, &IndexExchange::statusChanged, &b,
                     [&](const SyncStatus &status) {
                       if (status.relativePath == "large.bin" &&
                           status.errorCode == "VERSION_MISMATCH")
                         targetConflictReported = true;
                       if (!changedTarget && status.relativePath == "large.bin" &&
                           status.bytesDone > 0) {
                         changedTarget = true;
                         QFile target(QDir(bRoot).filePath("large.bin"));
                         QVERIFY(target.open(QIODevice::WriteOnly | QIODevice::Truncate));
                         QCOMPARE(target.write("local edit"), qint64(10));
                       }
                     });
    QVERIFY(a.start(folder, bSecurity.deviceId()).ok());
    QTRY_VERIFY_WITH_TIMEOUT(changedTarget, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(targetConflictReported, 5000);
    QTRY_VERIFY_WITH_TIMEOUT([&] {
      QFile target(QDir(bRoot).filePath("large.bin"));
      return target.open(QIODevice::ReadOnly) && target.readAll() == "local edit";
    }(), 5000);

    // Both devices now edit the same baseline independently while disconnected.
    QVERIFY(a.start(folder, bSecurity.deviceId()).ok());
    QTRY_VERIFY_WITH_TIMEOUT([&] {
      const auto left = aIndex.versions(folder);
      const auto right = bIndex.versions(folder);
      if (!left.ok() || !right.ok()) return false;
      int leftCount = 0;
      int rightCount = 0;
      for (const auto &v : *left.value) if (v.relativePath == "large.bin") ++leftCount;
      for (const auto &v : *right.value) if (v.relativePath == "large.bin") ++rightCount;
      return leftCount == 2 && rightCount == 2;
    }(), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(aConflictDone > 0 && bConflictDone > 0, 5000);
    const auto left = aIndex.versions(folder);
    const auto right = bIndex.versions(folder);
    QVERIFY(left.ok()); QVERIFY(right.ok());
    QVector<FileVersion> leftConflict, rightConflict;
    for (const auto &v : *left.value) if (v.relativePath == "large.bin") leftConflict.append(v);
    for (const auto &v : *right.value) if (v.relativePath == "large.bin") rightConflict.append(v);
    QCOMPARE(leftConflict.size(), 2);
    QCOMPARE(rightConflict.size(), 2);
    QCOMPARE(leftConflict.at(0).versionId, rightConflict.at(0).versionId);
    QCOMPARE(leftConflict.at(1).versionId, rightConflict.at(1).versionId);
    for (const auto &version : leftConflict) {
      QFile aCopy(aIndex.contentPath(version));
      QFile bCopy(bIndex.contentPath(version));
      QVERIFY(aCopy.open(QIODevice::ReadOnly));
      QVERIFY(bCopy.open(QIODevice::ReadOnly));
      QCOMPARE(aCopy.readAll(), bCopy.readAll());
    }
    const auto chosen = leftConflict.at(0);
    QVERIFY(a.resolveConflict(folder, "large.bin", chosen.versionId).ok());
    QVERIFY(a.start(folder, bSecurity.deviceId()).ok());
    QTRY_VERIFY_WITH_TIMEOUT([&] {
      QFile aFile(QDir(aRoot).filePath("large.bin"));
      QFile bFile(QDir(bRoot).filePath("large.bin"));
      return aFile.open(QIODevice::ReadOnly) && bFile.open(QIODevice::ReadOnly) &&
             aFile.readAll() == bFile.readAll();
    }(), 10000);
    QTRY_VERIFY_WITH_TIMEOUT([&] {
      const auto aVersions = aIndex.versions(folder);
      const auto bVersions = bIndex.versions(folder);
      if (!aVersions.ok() || !bVersions.ok()) return false;
      QVector<QUuid> aIds;
      QVector<QUuid> bIds;
      for (const auto &v : *aVersions.value) {
        if (v.relativePath != "large.bin") continue;
        if (v.sha256 != chosen.sha256) return false;
        aIds.append(v.versionId);
      }
      for (const auto &v : *bVersions.value) {
        if (v.relativePath != "large.bin") continue;
        if (v.sha256 != chosen.sha256) return false;
        bIds.append(v.versionId);
      }
      return aIds.size() >= 1 && aIds == bIds;
    }(), 10000);
    const int beforeRepeat = bFinished;
    const int beforeRepeatA = aComplete;
    const int beforeRepeatB = bComplete;
    QVERIFY(b.start(folder, aSecurity.deviceId()).ok());
    QTRY_VERIFY_WITH_TIMEOUT(bFinished > beforeRepeat, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(aComplete > beforeRepeatA && bComplete > beforeRepeatB, 5000);
    QCOMPARE(bPlans, 0);

    // Independent edits with identical bytes merge metadata without file transfer.
    const QByteArray identical("independent but identical");
    for (const auto &root : {aRoot, bRoot}) {
      QFile edit(QDir(root).filePath("large.bin"));
      QVERIFY(edit.open(QIODevice::WriteOnly | QIODevice::Truncate));
      QCOMPARE(edit.write(identical), qint64(identical.size()));
    }
    const int beforeSameA = aFinished;
    const int beforeSameB = bFinished;
    const int beforeRequestsA = aRequests;
    const int beforeRequestsB = bRequests;
    QVERIFY(a.start(folder, bSecurity.deviceId()).ok());
    QTRY_VERIFY_WITH_TIMEOUT(aFinished > beforeSameA && bFinished > beforeSameB, 5000);
    QCOMPARE(aRequests, beforeRequestsA);
    QCOMPARE(bRequests, beforeRequestsB);
    const auto sameA = aIndex.versions(folder);
    const auto sameB = bIndex.versions(folder);
    QVERIFY(sameA.ok()); QVERIFY(sameB.ok());
    QVector<FileVersion> aActive, bActive;
    for (const auto &v : *sameA.value) if (v.relativePath == "large.bin") aActive.append(v);
    for (const auto &v : *sameB.value) if (v.relativePath == "large.bin") bActive.append(v);
    QCOMPARE(aActive.size(), 2);
    QCOMPARE(bActive.size(), 2);
    for (int i = 0; i < 2; ++i) {
      QCOMPARE(aActive.at(i).versionId, bActive.at(i).versionId);
      QCOMPARE(aActive.at(i).vector, bActive.at(i).vector);
    }
  }
};

QTEST_GUILESS_MAIN(IndexExchangeTests)
#include "index_exchange_tests.moc"
