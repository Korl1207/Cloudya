#include "storage/local_index.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace cloudya;

static void put(const QString &path, const QByteArray &data) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(data), qint64(data.size()));
}

class LocalIndexTests : public QObject {
    Q_OBJECT
private slots:
    void createEditRestartAndProfiles() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("shared");
        QVERIFY(QDir().mkpath(root));
        const auto folder = QUuid::createUuid();
        QUuid device, firstVersion;
        put(root + "/a.txt", "one");
        {
            LocalIndex index(temp.filePath("profile-a"));
            QVERIFY(index.open().ok());
            QVERIFY(index.bindFolder(folder, root).ok());
            device = index.deviceId();
            auto scan = index.scan(folder);
            QVERIFY(scan.ok());
            QCOMPARE(scan.value->changed, 1);
            auto versions = index.versions(folder);
            QVERIFY(versions.ok());
            QCOMPARE(versions.value->size(), 1);
            firstVersion = versions.value->first().versionId;
            QCOMPARE(versions.value->first().vector.value(device), quint64(1));
            QCOMPARE(versions.value->first().sha256, QCryptographicHash::hash("one", QCryptographicHash::Sha256));
            QCOMPARE(index.scan(folder).value->changed, 0);
            put(root + "/a.txt", "two");
            QCOMPARE(index.scan(folder).value->changed, 1);
            versions = index.versions(folder);
            QVERIFY(versions.value->first().versionId != firstVersion);
            QCOMPARE(versions.value->first().vector.value(device), quint64(2));
        }
        {
            LocalIndex index(temp.filePath("profile-a"));
            QVERIFY(index.open().ok());
            QCOMPARE(index.deviceId(), device);
            QCOMPARE(index.scan(folder).value->changed, 0);
            QCOMPARE(index.versions(folder).value->first().vector.value(device), quint64(2));
        }
        LocalIndex other(temp.filePath("profile-b"));
        QVERIFY(other.open().ok());
        QVERIFY(other.deviceId() != device);
        QVERIFY(other.bindFolder(folder, root).ok());
        QCOMPARE(other.scan(folder).value->changed, 1);
    }

    void pathsAndPerFileErrors() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("shared");
        QVERIFY(QDir().mkpath(root + "/nested"));
        put(root + "/nested/valid.txt", "ok");
#ifndef Q_OS_WIN
        put(root + "/CON.txt", "bad");
        put(root + "/trailing.", "bad");
#endif
        QVERIFY(QDir().mkpath(root + "/.cloudya"));
        put(root + "/.cloudya/hidden", "secret");
        QVERIFY(!LocalIndex::validateRelativePath("../escape").ok());
        QVERIFY(!LocalIndex::validateRelativePath("a\\b").ok());
        QVERIFY(!LocalIndex::validateRelativePath("a//b").ok());
        QVERIFY(!LocalIndex::validateRelativePath(".cloudya/file").ok());
        QVERIFY(!LocalIndex::validateRelativePath("CON.txt").ok());
        QVERIFY(!LocalIndex::validateRelativePath("trailing.").ok());
#ifndef Q_OS_WIN
        QVERIFY(QFile::link(root + "/nested/valid.txt", root + "/link.txt"));
#endif
        const auto folder = QUuid::createUuid();
        LocalIndex index(temp.filePath("profile"));
        QVERIFY(index.open().ok());
        QVERIFY(index.bindFolder(folder, root).ok());
        const auto scan = index.scan(folder);
        QVERIFY(scan.ok());
#ifndef Q_OS_WIN
        QVERIFY(scan.value->issues.size() >= 3);
        QSet<QString> problemPaths;
        for (const auto &issue : scan.value->issues) problemPaths.insert(issue.relativePath);
        QVERIFY(problemPaths.contains("CON.txt"));
        QVERIFY(problemPaths.contains("trailing."));
        QVERIFY(problemPaths.contains("link.txt"));
#endif
        QCOMPARE(scan.value->changed, 1);
        const auto entries = index.versions(folder);
        QCOMPARE(entries.value->size(), 1);
        QCOMPARE(entries.value->first().relativePath, QString("nested/valid.txt"));
    }

    void acceptedVersionDoesNotIncrement() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("shared");
        QVERIFY(QDir().mkpath(root));
        put(root + "/received", "remote");
        LocalIndex index(temp.filePath("profile"));
        QVERIFY(index.open().ok());
        const auto folder = QUuid::createUuid();
        QVERIFY(index.bindFolder(folder, root).ok());
        FileVersion accepted;
        accepted.folderId = folder;
        accepted.versionId = QUuid::createUuid();
        accepted.relativePath = "received";
        accepted.size = 6;
        accepted.sha256 = QCryptographicHash::hash("remote", QCryptographicHash::Sha256);
        accepted.vector.insert(QUuid::createUuid(), 4);
        accepted.availability = ContentAvailability::Available;
        FileVersion wrong = accepted;
        wrong.sha256 = QByteArray(32, 'x');
        QVERIFY(!index.recordAccepted(wrong).ok());
        QVERIFY(index.recordAccepted(accepted).ok());
        QCOMPARE(index.scan(folder).value->changed, 0);
        QCOMPARE(index.versions(folder).value->first().versionId, accepted.versionId);
        put(root + "/received", "local");
        QCOMPARE(index.scan(folder).value->changed, 1);
        QCOMPARE(index.versions(folder).value->first().vector.value(index.deviceId()), quint64(1));
    }

    void missingFileIsUnavailableAndCanReturn() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("shared");
        QVERIFY(QDir().mkpath(root));
        put(root + "/file", "content");
        LocalIndex index(temp.filePath("profile"));
        QVERIFY(index.open().ok());
        const auto folder = QUuid::createUuid();
        QVERIFY(index.bindFolder(folder, root).ok());
        QCOMPARE(index.scan(folder).value->changed, 1);
        const auto original = index.versions(folder).value->first();
        QVERIFY(QFile::remove(root + "/file"));
        QCOMPARE(index.scan(folder).value->changed, 0);
        QCOMPARE(index.versions(folder).value->first().availability, ContentAvailability::Missing);
        put(root + "/file", "content");
        QVERIFY(index.recordAccepted(original).ok());
        QCOMPARE(index.versions(folder).value->first().availability, ContentAvailability::Available);
        QCOMPARE(index.scan(folder).value->changed, 0);
        QCOMPARE(index.versions(folder).value->first().versionId, original.versionId);
    }

    void prepareForSyncRefreshesIndex() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("shared");
        QVERIFY(QDir().mkpath(root));
        LocalIndex index(temp.filePath("profile"));
        QVERIFY(index.open().ok());
        const auto folder = QUuid::createUuid();
        QVERIFY(index.bindFolder(folder, root).ok());
        const auto empty = index.prepareForSync(folder);
        QVERIFY(empty.ok());
        QVERIFY(empty.value->entries.isEmpty());
        put(root + "/new", "first");
        const auto created = index.prepareForSync(folder);
        QVERIFY(created.ok());
        QCOMPARE(created.value->scan.changed, 1);
        QCOMPARE(created.value->entries.size(), 1);
        const auto id = created.value->entries.first().versionId;
        put(root + "/new", "second");
        const auto edited = index.prepareForSync(folder);
        QVERIFY(edited.ok());
        QCOMPARE(edited.value->scan.changed, 1);
        QVERIFY(edited.value->entries.first().versionId != id);
        QCOMPARE(index.prepareForSync(folder).value->scan.changed, 0);
    }

    void profileMustStayOutsideSharedRoot() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("shared");
        QVERIFY(QDir().mkpath(root));
        LocalIndex inside(root + "/profile");
        QVERIFY(inside.open().ok());
        QVERIFY(!inside.bindFolder(QUuid::createUuid(), root).ok());
    }

    void caseCollisionRejectsBothPaths() {
#ifndef Q_OS_WIN
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("shared");
        QVERIFY(QDir().mkpath(root));
        put(root + "/Name", "one");
        put(root + "/name", "two");
        LocalIndex index(temp.filePath("profile"));
        QVERIFY(index.open().ok());
        const auto folder = QUuid::createUuid();
        QVERIFY(index.bindFolder(folder, root).ok());
        const auto scan = index.scan(folder);
        QVERIFY(scan.ok());
        QCOMPARE(scan.value->issues.size(), 2);
        QCOMPARE(scan.value->changed, 0);
        QVERIFY(index.versions(folder).value->isEmpty());
#endif
    }

    void acceptedVersionRejectsRedirectedParent() {
#ifndef Q_OS_WIN
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("shared");
        QVERIFY(QDir().mkpath(root + "/real"));
        put(root + "/real/file", "data");
        QVERIFY(QFile::link(root + "/real", root + "/alias"));
        LocalIndex index(temp.filePath("profile"));
        QVERIFY(index.open().ok());
        const auto folder = QUuid::createUuid();
        QVERIFY(index.bindFolder(folder, root).ok());
        FileVersion version;
        version.versionId = QUuid::createUuid();
        version.folderId = folder;
        version.relativePath = "alias/file";
        version.size = 4;
        version.sha256 = QCryptographicHash::hash("data", QCryptographicHash::Sha256);
        version.availability = ContentAvailability::Available;
        QCOMPARE(index.recordAccepted(version).code, QString("REDIRECTED_PATH"));
#endif
    }

    void pendingPublicationRecoversAfterRestart() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("shared");
        const auto profile = temp.filePath("profile");
        QVERIFY(QDir().mkpath(root));
        const auto folder = QUuid::createUuid();
        FileVersion version;
        version.versionId = QUuid::createUuid();
        version.folderId = folder;
        version.relativePath = "recovered.txt";
        version.size = 9;
        version.sha256 = QCryptographicHash::hash("recovered", QCryptographicHash::Sha256);
        version.availability = ContentAvailability::Available;
        {
            LocalIndex index(profile);
            QVERIFY(index.open().ok());
            QVERIFY(index.bindFolder(folder, root).ok());
            QVERIFY(index.markPending(version).ok());
        }
        {
            LocalIndex index(profile);
            QVERIFY(index.open().ok());
            QVERIFY(index.versions(folder).value->isEmpty());
            QVERIFY(index.markPending(version).ok());
        }
        put(root + "/recovered.txt", "recovered");
        {
            LocalIndex index(profile);
            QVERIFY(index.open().ok());
            const auto versions = index.versions(folder);
            QVERIFY(versions.ok());
            QCOMPARE(versions.value->size(), 1);
            QCOMPARE(versions.value->first().versionId, version.versionId);
            QVERIFY(index.recordAccepted(version).ok());
            QCOMPARE(index.versions(folder).value->size(), 1);
        }
    }

    void equalContentMergesVectorsWithoutLosingIds() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("shared");
        QVERIFY(QDir().mkpath(root));
        put(root + "/same.txt", "same bytes");
        LocalIndex index(temp.filePath("profile"));
        QVERIFY(index.open().ok());
        const auto folder = QUuid::createUuid();
        QVERIFY(index.bindFolder(folder, root).ok());
        FileVersion first;
        first.versionId = QUuid::createUuid();
        first.folderId = folder;
        first.relativePath = "same.txt";
        first.size = 10;
        first.sha256 = QCryptographicHash::hash("same bytes", QCryptographicHash::Sha256);
        first.vector.insert(index.deviceId(), 1);
        first.availability = ContentAvailability::Available;
        QVERIFY(index.recordAccepted(first).ok());
        QVERIFY(index.archiveCurrent(folder, first.relativePath).ok());
        auto second = first;
        second.versionId = QUuid::createUuid();
        const auto remote = QUuid::createUuid();
        second.vector.clear();
        second.vector.insert(remote, 3);
        QVERIFY(index.recordAccepted(second).ok());
        auto versions = index.versions(folder);
        QVERIFY(versions.ok());
        QCOMPARE(versions.value->size(), 2);
        for (const auto &version : *versions.value) {
            QCOMPARE(version.vector.value(index.deviceId()), quint64(1));
            QCOMPARE(version.vector.value(remote), quint64(3));
        }
        second.vector[remote] = 4;
        QVERIFY(index.mergeKnownVersion(second).ok());
        versions = index.versions(folder);
        for (const auto &version : *versions.value)
            QCOMPARE(version.vector.value(remote), quint64(4));
        auto third = first;
        third.versionId = QUuid::createUuid();
        third.vector.clear();
        third.vector.insert(QUuid::createUuid(), 2);
        QVERIFY(index.adoptEqualContent(third).ok());
        QFile archived(index.contentPath(third));
        QVERIFY(archived.open(QIODevice::ReadOnly));
        QCOMPARE(archived.readAll(), QByteArray("same bytes"));
        QCOMPARE(index.versions(folder).value->size(), 3);
    }
};

QTEST_MAIN(LocalIndexTests)
#include "local_index_tests.moc"
