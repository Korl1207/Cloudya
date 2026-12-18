#pragma once

#include "core/contracts.h"

#include <QStringList>

namespace cloudya {

struct PathIssue {
    QString relativePath;
    QString code;
    QString message;
};

struct ScanReport {
    QVector<PathIssue> issues;
    int changed = 0;
};

struct SyncPreparation {
    ScanReport scan;
    QVector<FileVersion> entries;
};

struct StoredFolder {
    QUuid folderId;
    QString absoluteRoot;
};

// Own one SQLite connection. Create and use an instance on the same thread.
class LocalIndex {
public:
    explicit LocalIndex(QString profileDirectory);
    ~LocalIndex();
    LocalIndex(const LocalIndex &) = delete;
    LocalIndex &operator=(const LocalIndex &) = delete;

    OperationResult open();
    QUuid deviceId() const { return deviceId_; }
    OperationResult bindFolder(const QUuid &folderId, const QString &absoluteRoot);
    ValueResult<QVector<StoredFolder>> folders() const;
    ValueResult<ScanReport> scan(const QUuid &folderId);
    // Entry point for a manual sync: refresh disk state before exposing metadata.
    ValueResult<SyncPreparation> prepareForSync(const QUuid &folderId);
    ValueResult<QVector<FileVersion>> versions(const QUuid &folderId) const;
    // Receiver calls this only after atomically publishing and verifying bytes.
    OperationResult recordAccepted(const FileVersion &version);
    // Conflicting bytes live in the profile, outside the shared folder scan.
    QString archivedPath(const FileVersion &version) const;
    QString contentPath(const FileVersion &version) const;
    OperationResult archiveCurrent(const QUuid &folderId, const QString &path);
    OperationResult recordArchived(const FileVersion &version);
    OperationResult mergeKnownVersion(const FileVersion &version);
    OperationResult adoptEqualContent(const FileVersion &version);
    OperationResult resolveConflict(const QUuid &folderId, const QString &path,
                                    const QUuid &chosenVersion);
    OperationResult markPending(const FileVersion &version);
    OperationResult clearPending(const QUuid &versionId);
    static OperationResult validateRelativePath(const QString &path);

private:
    QString profileDirectory_;
    QString connectionName_;
    QUuid deviceId_;
    bool opened_ = false;
};

} // namespace cloudya
