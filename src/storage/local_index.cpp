#include "storage/local_index.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>

namespace cloudya {
namespace {
OperationResult failure(const QString &code, const QString &message) { return {code, message}; }

bool execute(QSqlQuery &q, const QString &sql) { return q.exec(sql); }

bool redirected(const QFileInfo &info) {
    return info.isSymbolicLink()
#ifdef Q_OS_WIN
           || info.isJunction()
#endif
        ;
}

bool safeComponents(const QString &root, const QString &path) {
    const QFileInfo base(root);
    if (!base.isDir() || redirected(base) || base.canonicalFilePath() != root) return false;
    QString current = root;
    for (const auto &part : path.split('/')) {
        current = QDir(current).filePath(part);
        if (redirected(QFileInfo(current))) return false;
    }
    return true;
}

QByteArray vectorJson(const QHash<QUuid, quint64> &vector) {
    QJsonObject object;
    for (auto it = vector.cbegin(); it != vector.cend(); ++it)
        object.insert(it.key().toString(QUuid::WithoutBraces), QString::number(it.value()));
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QHash<QUuid, quint64> parseVector(const QByteArray &bytes) {
    QHash<QUuid, quint64> vector;
    const auto object = QJsonDocument::fromJson(bytes).object();
    for (auto it = object.begin(); it != object.end(); ++it)
        vector.insert(QUuid(it.key()), it.value().toString().toULongLong());
    return vector;
}

FileVersion readVersion(const QSqlQuery &q) {
    FileVersion v;
    v.versionId = QUuid(q.value(0).toString());
    v.folderId = QUuid(q.value(1).toString());
    v.relativePath = q.value(2).toString();
    v.size = q.value(3).toULongLong();
    v.sha256 = q.value(4).toByteArray();
    v.vector = parseVector(q.value(5).toByteArray());
    v.availability = q.value(6).toInt() ? ContentAvailability::Available : ContentAvailability::Missing;
    return v;
}

OperationResult saveVersion(QSqlDatabase &db, const FileVersion &v, bool primary = true) {
    QSqlQuery q(db);
    q.prepare("INSERT INTO versions(version_id,folder_id,path,size,sha256,vector,available) "
              "VALUES(?,?,?,?,?,?,?)");
    q.addBindValue(v.versionId.toString(QUuid::WithoutBraces));
    q.addBindValue(v.folderId.toString(QUuid::WithoutBraces));
    q.addBindValue(v.relativePath);
    q.addBindValue(QVariant::fromValue<qulonglong>(v.size));
    q.addBindValue(v.sha256);
    q.addBindValue(vectorJson(v.vector));
    q.addBindValue(v.availability == ContentAvailability::Available ? 1 : 0);
    if (!q.exec()) return failure("DATABASE", q.lastError().text());
    if (!primary) return {};
    QSqlQuery current(db);
    current.prepare("INSERT INTO current_files(folder_id,path,version_id) VALUES(?,?,?) "
                    "ON CONFLICT(folder_id,path) DO UPDATE SET version_id=excluded.version_id");
    current.addBindValue(v.folderId.toString(QUuid::WithoutBraces));
    current.addBindValue(v.relativePath);
    current.addBindValue(v.versionId.toString(QUuid::WithoutBraces));
    if (!current.exec()) return failure("DATABASE", current.lastError().text());
    return {};
}

OperationResult verifyFile(const QString &name, const FileVersion &version) {
    QFile file(name);
    if (!file.open(QIODevice::ReadOnly)) return failure("CONTENT_UNAVAILABLE", file.errorString());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    quint64 size = 0;
    while (!file.atEnd()) {
        const auto block = file.read(1024 * 1024);
        if (block.isEmpty() && file.error() != QFileDevice::NoError)
            return failure("CONTENT_UNAVAILABLE", file.errorString());
        size += quint64(block.size());
        hash.addData(block);
    }
    return size == version.size && hash.result() == version.sha256
        ? OperationResult{} : failure("VERSION_MISMATCH", "Stored bytes differ from version");
}

OperationResult copyAtomically(const QString &source, const QString &target) {
    QFile input(source);
    if (!input.open(QIODevice::ReadOnly)) return failure("CONTENT_UNAVAILABLE", input.errorString());
    if (!QDir().mkpath(QFileInfo(target).absolutePath()))
        return failure("WRITE_FAILED", "Cannot create version directory");
    QSaveFile output(target);
    if (!output.open(QIODevice::WriteOnly)) return failure("WRITE_FAILED", output.errorString());
    while (!input.atEnd()) {
        const auto block = input.read(1024 * 1024);
        if (block.isEmpty() && input.error() != QFileDevice::NoError)
            return failure("CONTENT_UNAVAILABLE", input.errorString());
        if (output.write(block) != block.size()) return failure("WRITE_FAILED", output.errorString());
    }
    return output.commit() ? OperationResult{} : failure("WRITE_FAILED", output.errorString());
}

OperationResult mergeContentVectors(QSqlDatabase &db, const FileVersion &version) {
    QHash<QUuid, quint64> merged = version.vector;
    QSqlQuery q(db);
    q.prepare("SELECT vector FROM versions WHERE folder_id=? AND path=? AND sha256=?");
    q.addBindValue(version.folderId.toString(QUuid::WithoutBraces));
    q.addBindValue(version.relativePath);
    q.addBindValue(version.sha256);
    if (!q.exec()) return failure("DATABASE", q.lastError().text());
    while (q.next()) {
        const auto vector = parseVector(q.value(0).toByteArray());
        for (auto it = vector.cbegin(); it != vector.cend(); ++it)
            merged[it.key()] = qMax(merged.value(it.key()), it.value());
    }
    QSqlQuery update(db);
    update.prepare("UPDATE versions SET vector=? WHERE folder_id=? AND path=? AND sha256=?");
    update.addBindValue(vectorJson(merged));
    update.addBindValue(version.folderId.toString(QUuid::WithoutBraces));
    update.addBindValue(version.relativePath);
    update.addBindValue(version.sha256);
    return update.exec() ? OperationResult{} : failure("DATABASE", update.lastError().text());
}
} // namespace

LocalIndex::LocalIndex(QString profileDirectory)
    : profileDirectory_(QFileInfo(profileDirectory).absoluteFilePath()),
      connectionName_(QUuid::createUuid().toString(QUuid::WithoutBraces)) {}

LocalIndex::~LocalIndex() {
    if (opened_) {
        { auto db = QSqlDatabase::database(connectionName_, false); db.close(); }
        QSqlDatabase::removeDatabase(connectionName_);
    }
}

OperationResult LocalIndex::open() {
    if (opened_) return {};
    if (!QDir().mkpath(profileDirectory_)) return failure("PROFILE", "Cannot create profile directory");
    auto db = QSqlDatabase::addDatabase("QSQLITE", connectionName_);
    db.setDatabaseName(QDir(profileDirectory_).filePath("index.sqlite"));
    if (!db.open()) {
        const auto error = db.lastError().text();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(connectionName_);
        return failure("DATABASE", error);
    }
    QSqlQuery q(db);
    const QStringList schema = {
        "PRAGMA foreign_keys=ON",
        "CREATE TABLE IF NOT EXISTS profile(device_id TEXT NOT NULL)",
        "CREATE TABLE IF NOT EXISTS folders(folder_id TEXT PRIMARY KEY, root TEXT NOT NULL)",
        "CREATE TABLE IF NOT EXISTS versions(version_id TEXT PRIMARY KEY,folder_id TEXT NOT NULL,path TEXT NOT NULL,size INTEGER NOT NULL,sha256 BLOB NOT NULL,vector BLOB NOT NULL,available INTEGER NOT NULL)",
        "CREATE INDEX IF NOT EXISTS versions_path ON versions(folder_id,path)",
        "CREATE TABLE IF NOT EXISTS current_files(folder_id TEXT NOT NULL,path TEXT NOT NULL,version_id TEXT NOT NULL,PRIMARY KEY(folder_id,path))",
        "CREATE TABLE IF NOT EXISTS pending_publications(version_id TEXT PRIMARY KEY,folder_id TEXT NOT NULL,path TEXT NOT NULL,size INTEGER NOT NULL,sha256 BLOB NOT NULL,vector BLOB NOT NULL)"
    };
    for (const auto &sql : schema) {
        if (!execute(q, sql)) return failure("DATABASE", q.lastError().text());
    }
    if (!q.exec("SELECT device_id FROM profile LIMIT 1")) return failure("DATABASE", q.lastError().text());
    if (q.next()) {
        deviceId_ = QUuid(q.value(0).toString());
        if (deviceId_.isNull()) return failure("PROFILE", "Invalid saved device ID");
    } else {
        deviceId_ = QUuid::createUuid();
        QSqlQuery insert(db);
        insert.prepare("INSERT INTO profile(device_id) VALUES(?)");
        insert.addBindValue(deviceId_.toString(QUuid::WithoutBraces));
        if (!insert.exec()) return failure("DATABASE", insert.lastError().text());
    }
    opened_ = true;
    QSqlQuery pending(db);
    if (!pending.exec("SELECT version_id,folder_id,path,size,sha256,vector FROM pending_publications"))
        return failure("DATABASE", pending.lastError().text());
    while (pending.next()) {
        FileVersion version;
        version.versionId = QUuid(pending.value(0).toString());
        version.folderId = QUuid(pending.value(1).toString());
        version.relativePath = pending.value(2).toString();
        version.size = pending.value(3).toULongLong();
        version.sha256 = pending.value(4).toByteArray();
        version.vector = parseVector(pending.value(5).toByteArray());
        version.availability = ContentAvailability::Available;
        // A crash can happen before or after QSaveFile::commit(). Only a matching
        // published file is promoted; otherwise the prior indexed version stays.
        const auto foldersResult = folders();
        if (!foldersResult.ok()) return foldersResult.result;
        QString root;
        for (const auto &folder : *foldersResult.value)
            if (folder.folderId == version.folderId) root = folder.absoluteRoot;
        if (!root.isEmpty() && validateRelativePath(version.relativePath).ok()) {
            const auto target = QDir(root).filePath(version.relativePath);
            if (QFileInfo::exists(target)) {
                const auto accepted = recordAccepted(version);
                if (!accepted.ok() && accepted.code == "DATABASE") return accepted;
            }
        }
        const auto cleared = clearPending(version.versionId);
        if (!cleared.ok()) return cleared;
    }
    return {};
}

OperationResult LocalIndex::validateRelativePath(const QString &path) {
    if (path.isEmpty() || path.startsWith('/') || path.contains('\\') || path.contains(QChar::Null))
        return failure("INVALID_PATH", "Path must be a relative /-separated path");
    for (const auto &part : path.split('/')) {
        if (part.isEmpty() || part == "." || part == ".." || part.compare(".cloudya", Qt::CaseInsensitive) == 0)
            return failure("INVALID_PATH", "Reserved or invalid path component");
        if (part.endsWith(' ') || part.endsWith('.') || part.contains(QRegularExpression("[<>:\"|?*\\x00-\\x1f]")))
            return failure("INVALID_PATH", "Name is incompatible with Windows");
        const auto stem = part.section('.', 0, 0).toUpper();
        if (QStringList{"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"}.contains(stem))
            return failure("INVALID_PATH", "Reserved Windows device name");
    }
    return {};
}

OperationResult LocalIndex::bindFolder(const QUuid &folderId, const QString &absoluteRoot) {
    if (!opened_ || folderId.isNull()) return failure("FOLDER", "Index is closed or folder ID is empty");
    QFileInfo root(absoluteRoot);
    if (!root.isAbsolute() || !root.isDir() || redirected(root)) return failure("FOLDER", "Root must be a real directory");
    const auto canonical = root.canonicalFilePath();
    const auto profile = QFileInfo(profileDirectory_).canonicalFilePath();
    if (canonical == profile || canonical.startsWith(profile + '/') || profile.startsWith(canonical + '/'))
        return failure("FOLDER", "Profile and shared root must be separate");
    auto db = QSqlDatabase::database(connectionName_);
    QSqlQuery q(db);
    q.prepare("INSERT INTO folders(folder_id,root) VALUES(?,?) ON CONFLICT(folder_id) DO UPDATE SET root=excluded.root");
    q.addBindValue(folderId.toString(QUuid::WithoutBraces));
    q.addBindValue(canonical);
    return q.exec() ? OperationResult{} : failure("DATABASE", q.lastError().text());
}

ValueResult<QVector<StoredFolder>> LocalIndex::folders() const {
    ValueResult<QVector<StoredFolder>> result;
    if (!opened_) { result.result = failure("DATABASE", "Index is closed"); return result; }
    QSqlQuery q(QSqlDatabase::database(connectionName_));
    if (!q.exec("SELECT folder_id,root FROM folders ORDER BY rowid")) {
        result.result = failure("DATABASE", q.lastError().text()); return result;
    }
    QVector<StoredFolder> entries;
    while (q.next()) entries.append({QUuid(q.value(0).toString()), q.value(1).toString()});
    result.value = entries;
    return result;
}

ValueResult<ScanReport> LocalIndex::scan(const QUuid &folderId) {
    ValueResult<ScanReport> result;
    if (!opened_) { result.result = failure("DATABASE", "Index is closed"); return result; }
    auto db = QSqlDatabase::database(connectionName_);
    QSqlQuery folder(db);
    folder.prepare("SELECT root FROM folders WHERE folder_id=?");
    folder.addBindValue(folderId.toString(QUuid::WithoutBraces));
    if (!folder.exec() || !folder.next()) { result.result = failure("FOLDER", "Folder is not bound"); return result; }
    const QString root = folder.value(0).toString();
    if (!QFileInfo(root).isDir() || redirected(QFileInfo(root))) { result.result = failure("FOLDER", "Root is unavailable or redirected"); return result; }
    ScanReport report;
    QSet<QString> seen;
    // Find every participant in a case collision before writing any version.
    QHash<QString, QString> folded;
    QSet<QString> collisions;
    QStringList inspect{QString()};
    while (!inspect.isEmpty()) {
        const auto prefix = inspect.takeLast();
        const QDir dir(QDir(root).filePath(prefix));
        for (const auto &info : dir.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
            const auto path = prefix.isEmpty() ? info.fileName() : prefix + '/' + info.fileName();
            if (info.fileName().compare(".cloudya", Qt::CaseInsensitive) == 0 ||
                !validateRelativePath(path).ok() || redirected(info)) continue;
            const auto key = path.toCaseFolded();
            if (folded.contains(key) && folded.value(key) != path) {
                collisions.insert(folded.value(key));
                collisions.insert(path);
            } else folded.insert(key, path);
            if (info.isDir()) inspect.append(path);
        }
    }
    QStringList directories{QString()};
    while (!directories.isEmpty()) {
        const auto prefix = directories.takeLast();
        const QDir dir(QDir(root).filePath(prefix));
        for (const auto &info : dir.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
            const auto path = prefix.isEmpty() ? info.fileName() : prefix + '/' + info.fileName();
            if (info.fileName().compare(".cloudya", Qt::CaseInsensitive) == 0) continue;
            const auto valid = validateRelativePath(path);
            if (!valid.ok()) { report.issues.append({path, valid.code, valid.message}); continue; }
            if (redirected(info)) { report.issues.append({path, "REDIRECTED_PATH", "Symbolic link or reparse point"}); continue; }
            const auto target = info.canonicalFilePath();
            if (target.isEmpty() || !target.startsWith(root + '/')) {
                report.issues.append({path, "REDIRECTED_PATH", "Path escapes the shared root"}); continue;
            }
            if (collisions.contains(path)) {
                report.issues.append({path, "CASE_COLLISION", "Name collides with another path when case is ignored"});
                continue;
            }
            if (info.isDir()) { directories.append(path); continue; }
            if (!info.isFile()) { report.issues.append({path, "INVALID_PATH", "Not a regular file"}); continue; }
            QFile file(info.filePath());
            if (!file.open(QIODevice::ReadOnly)) { report.issues.append({path, "READ_ERROR", file.errorString()}); continue; }
            QCryptographicHash hash(QCryptographicHash::Sha256);
            quint64 size = 0;
            bool readOk = true;
            while (!file.atEnd()) {
                const auto bytes = file.read(1024 * 1024);
                if (bytes.isEmpty() && file.error() != QFileDevice::NoError) { readOk = false; break; }
                size += quint64(bytes.size());
                hash.addData(bytes);
            }
            file.close();
            const QFileInfo after(info.filePath());
            if (!readOk || redirected(after) || after.size() != qint64(size) || after.lastModified() != info.lastModified()) {
                report.issues.append({path, "READ_ERROR", "File changed or became unreadable during scan"}); continue;
            }
            seen.insert(path);
            QSqlQuery current(db);
            current.prepare("SELECT v.version_id,v.folder_id,v.path,v.size,v.sha256,v.vector,v.available FROM current_files c JOIN versions v ON v.version_id=c.version_id WHERE c.folder_id=? AND c.path=?");
            current.addBindValue(folderId.toString(QUuid::WithoutBraces));
            current.addBindValue(path);
            if (!current.exec()) { result.result = failure("DATABASE", current.lastError().text()); return result; }
            const bool known = current.next();
            auto previous = known ? readVersion(current) : FileVersion{};
            if (known && previous.sha256 == hash.result() && previous.size == size) {
                if (previous.availability != ContentAvailability::Available) {
                    QSqlQuery available(db);
                    available.prepare("UPDATE versions SET available=1 WHERE version_id=?");
                    available.addBindValue(previous.versionId.toString(QUuid::WithoutBraces));
                    if (!available.exec()) { result.result = failure("DATABASE", available.lastError().text()); return result; }
                }
                continue;
            }
            FileVersion version;
            version.versionId = QUuid::createUuid();
            version.folderId = folderId;
            version.relativePath = path;
            version.size = size;
            version.sha256 = hash.result();
            version.vector = previous.vector;
            version.vector[deviceId_] = version.vector.value(deviceId_) + 1;
            version.availability = ContentAvailability::Available;
            auto saved = saveVersion(db, version);
            if (!saved.ok()) { result.result = saved; return result; }
            ++report.changed;
        }
    }
    QSqlQuery active(db);
    active.prepare("SELECT c.path,c.version_id FROM current_files c WHERE c.folder_id=?");
    active.addBindValue(folderId.toString(QUuid::WithoutBraces));
    if (!active.exec()) { result.result = failure("DATABASE", active.lastError().text()); return result; }
    while (active.next()) {
        if (seen.contains(active.value(0).toString())) continue;
        QSqlQuery missing(db);
        missing.prepare("UPDATE versions SET available=0 WHERE version_id=?");
        missing.addBindValue(active.value(1).toString());
        if (!missing.exec()) { result.result = failure("DATABASE", missing.lastError().text()); return result; }
    }
    result.value = report;
    return result;
}

ValueResult<QVector<FileVersion>> LocalIndex::versions(const QUuid &folderId) const {
    ValueResult<QVector<FileVersion>> result;
    if (!opened_) { result.result = failure("DATABASE", "Index is closed"); return result; }
    QSqlQuery q(QSqlDatabase::database(connectionName_));
    q.prepare("SELECT version_id,folder_id,path,size,sha256,vector,available FROM versions WHERE folder_id=? ORDER BY path,version_id");
    q.addBindValue(folderId.toString(QUuid::WithoutBraces));
    if (!q.exec()) { result.result = failure("DATABASE", q.lastError().text()); return result; }
    QVector<FileVersion> entries;
    while (q.next()) entries.append(readVersion(q));
    QVector<FileVersion> active;
    for (int first = 0; first < entries.size();) {
        int last = first + 1;
        while (last < entries.size() && entries[last].relativePath == entries[first].relativePath)
            ++last;
        for (int i = first; i < last; ++i) {
            const auto &candidate = entries[i];
            bool superseded = false;
            for (int j = first; j < last; ++j) {
                const auto &other = entries[j];
                if (candidate.versionId == other.versionId) continue;
                bool greater = false, smaller = false;
                for (auto it = candidate.vector.cbegin(); it != candidate.vector.cend(); ++it) {
                    if (it.value() > other.vector.value(it.key())) greater = true;
                    if (it.value() < other.vector.value(it.key())) smaller = true;
                }
                for (auto it = other.vector.cbegin(); it != other.vector.cend(); ++it)
                    if (it.value() > candidate.vector.value(it.key())) smaller = true;
                if (smaller && !greater) { superseded = true; break; }
            }
            if (!superseded) active.append(candidate);
        }
        first = last;
    }
    result.value = active;
    return result;
}

QString LocalIndex::archivedPath(const FileVersion &version) const {
    return QDir(profileDirectory_).filePath("conflicts/" +
        version.folderId.toString(QUuid::WithoutBraces) + "/" +
        version.versionId.toString(QUuid::WithoutBraces));
}

QString LocalIndex::contentPath(const FileVersion &version) const {
    if (!opened_) return {};
    QSqlQuery q(QSqlDatabase::database(connectionName_));
    q.prepare("SELECT f.root FROM current_files c JOIN folders f ON f.folder_id=c.folder_id "
              "WHERE c.folder_id=? AND c.path=? AND c.version_id=?");
    q.addBindValue(version.folderId.toString(QUuid::WithoutBraces));
    q.addBindValue(version.relativePath);
    q.addBindValue(version.versionId.toString(QUuid::WithoutBraces));
    if (q.exec() && q.next()) return QDir(q.value(0).toString()).filePath(version.relativePath);
    return archivedPath(version);
}

OperationResult LocalIndex::archiveCurrent(const QUuid &folderId, const QString &path) {
    if (!opened_) return failure("DATABASE", "Index is closed");
    if (!validateRelativePath(path).ok()) return failure("INVALID_PATH", path);
    QSqlQuery q(QSqlDatabase::database(connectionName_));
    q.prepare("SELECT v.version_id,v.folder_id,v.path,v.size,v.sha256,v.vector,v.available "
              "FROM current_files c JOIN versions v ON v.version_id=c.version_id "
              "WHERE c.folder_id=? AND c.path=?");
    q.addBindValue(folderId.toString(QUuid::WithoutBraces));
    q.addBindValue(path);
    if (!q.exec()) return failure("DATABASE", q.lastError().text());
    if (!q.next()) return {};
    const auto version = readVersion(q);
    const auto source = contentPath(version);
    QSqlQuery folder(QSqlDatabase::database(connectionName_));
    folder.prepare("SELECT root FROM folders WHERE folder_id=?");
    folder.addBindValue(folderId.toString(QUuid::WithoutBraces));
    if (!folder.exec() || !folder.next() || !safeComponents(folder.value(0).toString(), path))
        return failure("REDIRECTED_PATH", "Current path is unavailable or redirected");
    const auto archive = archivedPath(version);
    const auto valid = verifyFile(source, version);
    if (!valid.ok()) return valid;
    if (QFileInfo::exists(archive)) return verifyFile(archive, version);
    return copyAtomically(source, archive);
}

OperationResult LocalIndex::recordArchived(const FileVersion &version) {
    if (!opened_ || version.versionId.isNull() || version.folderId.isNull() ||
        version.sha256.size() != 32 || !validateRelativePath(version.relativePath).ok())
        return failure("VERSION", "Invalid archived version");
    const auto checked = verifyFile(archivedPath(version), version);
    if (!checked.ok()) return checked;
    auto db = QSqlDatabase::database(connectionName_);
    QSqlQuery q(db);
    q.prepare("SELECT folder_id,path,size,sha256 FROM versions WHERE version_id=?");
    q.addBindValue(version.versionId.toString(QUuid::WithoutBraces));
    if (!q.exec()) return failure("DATABASE", q.lastError().text());
    if (q.next()) {
        if (q.value(0).toString() != version.folderId.toString(QUuid::WithoutBraces) ||
            q.value(1).toString() != version.relativePath ||
            q.value(2).toULongLong() != version.size || q.value(3).toByteArray() != version.sha256)
            return failure("VERSION_MISMATCH", "Version ID already has different content");
        QSqlQuery available(db);
        available.prepare("UPDATE versions SET available=1 WHERE version_id=?");
        available.addBindValue(version.versionId.toString(QUuid::WithoutBraces));
        if (!available.exec()) return failure("DATABASE", available.lastError().text());
        return mergeContentVectors(db, version);
    }
    const auto saved = saveVersion(db, version, false);
    return saved.ok() ? mergeContentVectors(db, version) : saved;
}

OperationResult LocalIndex::mergeKnownVersion(const FileVersion &version) {
    if (!opened_) return failure("DATABASE", "Index is closed");
    auto db = QSqlDatabase::database(connectionName_);
    QSqlQuery q(db);
    q.prepare("SELECT folder_id,path,size,sha256 FROM versions WHERE version_id=?");
    q.addBindValue(version.versionId.toString(QUuid::WithoutBraces));
    if (!q.exec()) return failure("DATABASE", q.lastError().text());
    if (!q.next()) return failure("VERSION", "Version ID is unknown");
    if (q.value(0).toString() != version.folderId.toString(QUuid::WithoutBraces) ||
        q.value(1).toString() != version.relativePath ||
        q.value(2).toULongLong() != version.size || q.value(3).toByteArray() != version.sha256)
        return failure("VERSION_MISMATCH", "Version ID already has different content");
    return mergeContentVectors(db, version);
}

OperationResult LocalIndex::adoptEqualContent(const FileVersion &version) {
    if (!opened_ || !validateRelativePath(version.relativePath).ok() ||
        version.sha256.size() != 32 || version.versionId.isNull())
        return failure("VERSION", "Invalid matching version");
    auto db = QSqlDatabase::database(connectionName_);
    QSqlQuery existing(db);
    existing.prepare("SELECT 1 FROM versions WHERE version_id=?");
    existing.addBindValue(version.versionId.toString(QUuid::WithoutBraces));
    if (!existing.exec()) return failure("DATABASE", existing.lastError().text());
    if (existing.next()) return mergeKnownVersion(version);
    QSqlQuery matching(db);
    matching.prepare("SELECT version_id,folder_id,path,size,sha256,vector,available FROM versions "
                     "WHERE folder_id=? AND path=? AND sha256=? AND size=? AND available=1");
    matching.addBindValue(version.folderId.toString(QUuid::WithoutBraces));
    matching.addBindValue(version.relativePath);
    matching.addBindValue(version.sha256);
    matching.addBindValue(QVariant::fromValue<qulonglong>(version.size));
    if (!matching.exec()) return failure("DATABASE", matching.lastError().text());
    while (matching.next()) {
        const auto local = readVersion(matching);
        const auto source = contentPath(local);
        if (!verifyFile(source, local).ok()) continue;
        const auto archive = archivedPath(version);
        const auto copied = QFileInfo::exists(archive)
            ? verifyFile(archive, version) : copyAtomically(source, archive);
        if (!copied.ok()) return copied;
        FileVersion available = version;
        available.availability = ContentAvailability::Available;
        return recordArchived(available);
    }
    return failure("CONTENT_UNAVAILABLE", "No matching local content");
}

OperationResult LocalIndex::resolveConflict(const QUuid &folderId, const QString &path,
                                             const QUuid &chosenVersion) {
    if (!opened_ || !validateRelativePath(path).ok()) return failure("INVALID_PATH", path);
    const auto all = versions(folderId);
    if (!all.ok()) return all.result;
    QVector<FileVersion> choices;
    FileVersion chosen;
    QSet<QByteArray> distinctHashes;
    for (const auto &version : *all.value) {
        if (version.relativePath != path) continue;
        choices.append(version);
        distinctHashes.insert(version.sha256);
        if (version.versionId == chosenVersion) chosen = version;
    }
    if (distinctHashes.size() < 2 || chosen.versionId.isNull())
        return failure("CONFLICT", "No active conflict or chosen version is missing");
    const auto source = contentPath(chosen);
    auto checked = verifyFile(source, chosen);
    if (!checked.ok()) return checked;
    QHash<QUuid, quint64> merged;
    for (const auto &version : choices)
        for (auto it = version.vector.cbegin(); it != version.vector.cend(); ++it)
            merged[it.key()] = qMax(merged.value(it.key()), it.value());
    merged[deviceId_] = merged.value(deviceId_) + 1;
    FileVersion resolved = chosen;
    resolved.versionId = QUuid::createUuid();
    resolved.vector = merged;
    checked = archiveCurrent(folderId, path);
    if (!checked.ok()) return checked;
    QSqlQuery folder(QSqlDatabase::database(connectionName_));
    folder.prepare("SELECT root FROM folders WHERE folder_id=?");
    folder.addBindValue(folderId.toString(QUuid::WithoutBraces));
    if (!folder.exec() || !folder.next()) return failure("FOLDER", "Folder is not bound");
    const auto target = QDir(folder.value(0).toString()).filePath(path);
    if (!safeComponents(folder.value(0).toString(), path))
        return failure("REDIRECTED_PATH", "Target contains redirected component");
    auto pending = markPending(resolved);
    if (!pending.ok()) return pending;
    if (source != target) {
        checked = copyAtomically(source, target);
        if (!checked.ok()) { clearPending(resolved.versionId); return checked; }
    }
    checked = recordAccepted(resolved);
    return checked.ok() ? clearPending(resolved.versionId) : checked;
}

ValueResult<SyncPreparation> LocalIndex::prepareForSync(const QUuid &folderId) {
    ValueResult<SyncPreparation> result;
    const auto scanned = scan(folderId);
    if (!scanned.ok()) { result.result = scanned.result; return result; }
    const auto entries = versions(folderId);
    if (!entries.ok()) { result.result = entries.result; return result; }
    result.value = SyncPreparation{*scanned.value, *entries.value};
    return result;
}

OperationResult LocalIndex::recordAccepted(const FileVersion &version) {
    if (!opened_ || version.versionId.isNull() || version.folderId.isNull() ||
        version.sha256.size() != 32 || version.availability != ContentAvailability::Available)
        return failure("VERSION", "Invalid accepted version");
    const auto valid = validateRelativePath(version.relativePath);
    if (!valid.ok()) return valid;
    auto db = QSqlDatabase::database(connectionName_);
    QSqlQuery existing(db);
    existing.prepare("SELECT folder_id,path,sha256,size,vector FROM versions WHERE version_id=?");
    existing.addBindValue(version.versionId.toString(QUuid::WithoutBraces));
    if (!existing.exec()) return failure("DATABASE", existing.lastError().text());
    const bool alreadyStored = existing.next();
    if (alreadyStored) {
        if (existing.value(0).toString() != version.folderId.toString(QUuid::WithoutBraces) ||
            existing.value(1).toString() != version.relativePath ||
            existing.value(2).toByteArray() != version.sha256 ||
            existing.value(3).toULongLong() != version.size)
            return failure("VERSION_MISMATCH", "Version ID already has different content");
    }
    QSqlQuery folder(db);
    folder.prepare("SELECT root FROM folders WHERE folder_id=?");
    folder.addBindValue(version.folderId.toString(QUuid::WithoutBraces));
    if (!folder.exec()) return failure("DATABASE", folder.lastError().text());
    if (!folder.next()) return failure("FOLDER", "Folder is not bound");
    const auto root = folder.value(0).toString();
    QString current = root;
    for (const auto &part : version.relativePath.split('/')) {
        current = QDir(current).filePath(part);
        const QFileInfo component(current);
        if (redirected(component))
            return failure("REDIRECTED_PATH", "Accepted path contains a symbolic link or reparse point");
    }
    const auto name = QDir(root).filePath(version.relativePath);
    QFileInfo info(name);
    if (!info.isFile() || redirected(info) || !info.canonicalFilePath().startsWith(root + '/'))
        return failure("CONTENT_UNAVAILABLE", "Accepted file is unavailable or redirected");
    QFile file(name);
    if (!file.open(QIODevice::ReadOnly)) return failure("CONTENT_UNAVAILABLE", file.errorString());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    quint64 size = 0;
    while (!file.atEnd()) {
        const auto block = file.read(1024 * 1024);
        if (block.isEmpty() && file.error() != QFileDevice::NoError)
            return failure("CONTENT_UNAVAILABLE", file.errorString());
        size += quint64(block.size());
        hash.addData(block);
    }
    if (size != version.size || hash.result() != version.sha256)
        return failure("VERSION_MISMATCH", "Accepted file differs from its declared size or SHA-256");
    if (!db.transaction()) return failure("DATABASE", db.lastError().text());
    OperationResult saved;
    if (alreadyStored) {
        QSqlQuery update(db);
        update.prepare("UPDATE versions SET available=1 WHERE version_id=?");
        update.addBindValue(version.versionId.toString(QUuid::WithoutBraces));
        if (!update.exec()) saved = failure("DATABASE", update.lastError().text());
    } else saved = saveVersion(db, version);
    if (saved.ok()) saved = mergeContentVectors(db, version);
    if (!saved.ok()) { db.rollback(); return saved; }
    if (!db.commit()) return failure("DATABASE", db.lastError().text());
    return {};
}

OperationResult LocalIndex::markPending(const FileVersion &version) {
    if (!opened_) return failure("DATABASE", "Index is closed");
    QSqlQuery q(QSqlDatabase::database(connectionName_));
    q.prepare("INSERT OR REPLACE INTO pending_publications(version_id,folder_id,path,size,sha256,vector) VALUES(?,?,?,?,?,?)");
    q.addBindValue(version.versionId.toString(QUuid::WithoutBraces));
    q.addBindValue(version.folderId.toString(QUuid::WithoutBraces));
    q.addBindValue(version.relativePath);
    q.addBindValue(QVariant::fromValue<qulonglong>(version.size));
    q.addBindValue(version.sha256);
    q.addBindValue(vectorJson(version.vector));
    return q.exec() ? OperationResult{} : failure("DATABASE", q.lastError().text());
}

OperationResult LocalIndex::clearPending(const QUuid &versionId) {
    if (!opened_) return failure("DATABASE", "Index is closed");
    QSqlQuery q(QSqlDatabase::database(connectionName_));
    q.prepare("DELETE FROM pending_publications WHERE version_id=?");
    q.addBindValue(versionId.toString(QUuid::WithoutBraces));
    return q.exec() ? OperationResult{} : failure("DATABASE", q.lastError().text());
}

} // namespace cloudya
