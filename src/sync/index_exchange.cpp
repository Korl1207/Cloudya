#include "sync/index_exchange.h"

#include "storage/local_index.h"

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSqlError>
#include <QSqlQuery>
#include <QSet>
#include <QtConcurrent>
#include <limits>

namespace cloudya {
namespace {
constexpr int kMaxMetadataBytes = 64 * 1024;
constexpr int kMaxPageEntries = 256;
OperationResult error(const QString &code, const QString &message) {
  return {code, message};
}
QString id(const QUuid &value) { return value.toString(QUuid::WithoutBraces); }
QByteArray json(const QJsonObject &value) {
  return QJsonDocument(value).toJson(QJsonDocument::Compact);
}
bool uuid(const QJsonValue &value, QUuid *out) {
  if (!value.isString()) return false;
  *out = QUuid(value.toString());
  return !out->isNull() && id(*out) == value.toString();
}
bool number(const QJsonValue &value, quint64 *out) {
  if (!value.isString()) return false;
  const QString text = value.toString();
  if (text.isEmpty() || (text.size() > 1 && text[0] == '0')) return false;
  for (const auto c : text) if (c < '0' || c > '9') return false;
  bool ok = false;
  *out = text.toULongLong(&ok);
  return ok;
}
QJsonObject vectorObject(const QHash<QUuid, quint64> &vector) {
  QJsonObject object;
  for (auto it = vector.cbegin(); it != vector.cend(); ++it)
    object.insert(id(it.key()), QString::number(it.value()));
  return object;
}
bool parseVector(const QJsonValue &value, QHash<QUuid, quint64> *out) {
  if (!value.isObject() || value.toObject().size() > 2) return false;
  const auto object = value.toObject();
  for (auto it = object.begin(); it != object.end(); ++it) {
    QUuid device;
    quint64 count = 0;
    if (!uuid(it.key(), &device) || !number(it.value(), &count) || !count)
      return false;
    out->insert(device, count);
  }
  return true;
}
QJsonObject entryObject(const FileVersion &v) {
  return {{"relative_path", v.relativePath}, {"version_id", id(v.versionId)},
          {"size", QString::number(v.size)},
          {"sha256", QString::fromLatin1(v.sha256.toHex())},
          {"vector", vectorObject(v.vector)},
          {"available", v.availability == ContentAvailability::Available}};
}
bool parseEntry(const QJsonValue &value, const QUuid &folder, FileVersion *v) {
  if (!value.isObject()) return false;
  const auto object = value.toObject();
  v->folderId = folder;
  if (!uuid(object.value("version_id"), &v->versionId) ||
      !object.value("relative_path").isString() ||
      !number(object.value("size"), &v->size) ||
      !object.value("sha256").isString() ||
      !object.value("available").isBool()) return false;
  v->relativePath = object.value("relative_path").toString();
  if (v->relativePath.toUtf8().size() > 4096 ||
      !LocalIndex::validateRelativePath(v->relativePath).ok()) return false;
  const auto sha = object.value("sha256").toString().toLatin1();
  if (sha.size() != 64 || sha != sha.toLower()) return false;
  v->sha256 = QByteArray::fromHex(sha);
  if (v->sha256.size() != 32 || v->sha256.toHex() != sha ||
      !parseVector(object.value("vector"), &v->vector)) return false;
  v->availability = object.value("available").toBool()
                        ? ContentAvailability::Available
                        : ContentAvailability::Missing;
  return true;
}
QByteArray sortKey(const FileVersion &v) {
  return v.relativePath.toUtf8() + '\0' + id(v.versionId).toUtf8();
}
FileVersion dbVersion(const QSqlQuery &query, const QUuid &folder) {
  FileVersion v;
  v.folderId = folder;
  v.relativePath = query.value(0).toString();
  v.versionId = QUuid(query.value(1).toString());
  v.size = query.value(2).toULongLong();
  v.sha256 = query.value(3).toByteArray();
  const auto object = QJsonDocument::fromJson(query.value(4).toByteArray()).object();
  for (auto it = object.begin(); it != object.end(); ++it)
    v.vector.insert(QUuid(it.key()), it.value().toString().toULongLong());
  v.availability = query.value(5).toInt() ? ContentAvailability::Available
                                           : ContentAvailability::Missing;
  return v;
}
bool dominates(const QHash<QUuid, quint64> &a,
               const QHash<QUuid, quint64> &b) {
  bool greater = false;
  QSet<QUuid> keys;
  for (auto it = a.cbegin(); it != a.cend(); ++it) keys.insert(it.key());
  for (auto it = b.cbegin(); it != b.cend(); ++it) keys.insert(it.key());
  for (const auto &key : keys) {
    if (a.value(key) < b.value(key)) return false;
    if (a.value(key) > b.value(key)) greater = true;
  }
  return greater;
}
} // namespace

IndexExchange::IndexExchange(QString profileDirectory, ProfileSecurity *security,
                             network::TlsPeerTransport *transport, QObject *parent)
    : SyncController(parent), profileDirectory_(std::move(profileDirectory)),
      connectionName_(id(QUuid::createUuid())), security_(security),
      transport_(transport) {
  connect(transport_, &network::TlsPeerTransport::frameReceived, this,
          &IndexExchange::receive);
  connect(transport_, &network::TlsPeerTransport::peerDisconnected, this,
          [this](const QUuid &peer, const QString &) {
            if (session_.peerId == peer || pendingInvitePeer_ == peer) clear();
          });
}

IndexExchange::~IndexExchange() {
  if (db_.isValid()) {
    db_.close();
    db_ = QSqlDatabase();
    QSqlDatabase::removeDatabase(connectionName_);
  }
}

OperationResult IndexExchange::open() {
  if (db_.isOpen()) return {};
  db_ = QSqlDatabase::addDatabase("QSQLITE", connectionName_);
  db_.setDatabaseName(QDir(profileDirectory_).filePath("index.sqlite"));
  if (!db_.open()) return error("DATABASE", db_.lastError().text());
  QSqlQuery query(db_);
  for (const auto &sql : {
           "CREATE TEMP TABLE IF NOT EXISTS local_snapshot(path TEXT NOT NULL,version_id TEXT NOT NULL,size INTEGER NOT NULL,sha BLOB NOT NULL,vector BLOB NOT NULL,available INTEGER NOT NULL)",
           "CREATE INDEX IF NOT EXISTS temp.local_path ON local_snapshot(path,version_id)",
           "CREATE TEMP TABLE IF NOT EXISTS remote_snapshot(path TEXT NOT NULL,version_id TEXT NOT NULL,size INTEGER NOT NULL,sha BLOB NOT NULL,vector BLOB NOT NULL,available INTEGER NOT NULL,PRIMARY KEY(path,version_id))",
           "CREATE TABLE IF NOT EXISTS accepted_folders(folder_id TEXT NOT NULL,peer_id TEXT NOT NULL,PRIMARY KEY(folder_id,peer_id))",
           "CREATE TEMP TABLE IF NOT EXISTS pending_requests(path TEXT NOT NULL,version_id TEXT NOT NULL,PRIMARY KEY(path,version_id))"})
    if (!query.exec(sql)) return error("DATABASE", query.lastError().text());
  return {};
}

QString IndexExchange::rootFor(const QUuid &folderId) const {
  if (!db_.isOpen()) return {};
  QSqlQuery query(db_);
  query.prepare("SELECT root FROM folders WHERE folder_id=?");
  query.addBindValue(id(folderId));
  return query.exec() && query.next() ? query.value(0).toString() : QString{};
}

bool IndexExchange::isAccepted(const QUuid &folderId, const QUuid &peerId) {
  if (!open().ok()) return false;
  QSqlQuery query(db_);
  query.prepare("SELECT 1 FROM accepted_folders WHERE folder_id=? AND peer_id=?");
  query.addBindValue(id(folderId));
  query.addBindValue(id(peerId));
  return query.exec() && query.next();
}

OperationResult IndexExchange::markAccepted(const QUuid &folderId,
                                             const QUuid &peerId) {
  QSqlQuery query(db_);
  query.prepare("INSERT OR IGNORE INTO accepted_folders(folder_id,peer_id) VALUES(?,?)");
  query.addBindValue(id(folderId));
  query.addBindValue(id(peerId));
  return query.exec() ? OperationResult{} : error("DATABASE", query.lastError().text());
}

OperationResult IndexExchange::invite(const QUuid &folderId,
                                      const QUuid &peerId) {
  auto result = open();
  if (!result.ok()) return result;
  const auto root = rootFor(folderId);
  if (root.isEmpty()) return error("FOLDER", "Folder is not bound");
  if (!security_->hasFolderAccess(folderId, peerId))
    return error("ACCESS_DENIED", "Grant this trusted device folder access first");
  if (session_.active || !pendingInvitePeer_.isNull())
    return error("TRANSFER_STATE", "Another folder exchange is active");
  result = transport_->send(peerId,
      {network::MessageType::FolderInvite,
       json({{"folder_id", id(folderId)},
             {"owner_device_id", id(security_->deviceId())},
             {"display_name", QFileInfo(root).fileName().left(256)}})});
  if (result.ok()) {
    pendingInvitePeer_ = peerId;
    pendingInviteFolder_ = folderId;
    emit statusChanged({SyncPhase::Pairing, folderId, {}, 0, 0, {},
                        "Waiting for folder invitation acceptance"});
  }
  return result;
}

OperationResult IndexExchange::accept(const QUuid &folderId, const QUuid &peerId,
                                      const QString &emptyRoot) {
  if (pendingInvitePeer_ != peerId || pendingInviteFolder_ != folderId)
    return error("TRANSFER_STATE", "No matching invitation");
  const QFileInfo info(emptyRoot);
  if (!info.isDir() || info.isSymLink() ||
      !QDir(info.absoluteFilePath()).entryList(QDir::AllEntries | QDir::Hidden |
        QDir::System | QDir::NoDotAndDotDot).isEmpty())
    return error("FOLDER", "Choose an empty real directory");
  LocalIndex index(profileDirectory_);
  auto result = index.open();
  if (result.ok()) result = index.bindFolder(folderId, emptyRoot);
  if (result.ok()) result = security_->grantFolder(folderId, peerId);
  if (result.ok()) result = markAccepted(folderId, peerId);
  if (!result.ok()) return result;
  pendingInvitePeer_ = {};
  pendingInviteFolder_ = {};
  result = transport_->send(peerId,
      {network::MessageType::FolderAccept, json({{"folder_id", id(folderId)}})});
  if (result.ok()) result = begin(folderId, peerId);
  return result;
}

OperationResult IndexExchange::reject(const QUuid &folderId, const QUuid &peerId,
                                      const QString &reason) {
  if (pendingInvitePeer_ != peerId || pendingInviteFolder_ != folderId)
    return error("TRANSFER_STATE", "No matching invitation");
  pendingInvitePeer_ = {};
  pendingInviteFolder_ = {};
  return transport_->send(peerId,
      {network::MessageType::FolderReject,
       json({{"folder_id", id(folderId)}, {"reason", reason.left(256)}})});
}

OperationResult IndexExchange::start(const QUuid &folderId,
                                     const QUuid &peerId) {
  auto result = open();
  if (!result.ok()) return result;
  if (rootFor(folderId).isEmpty() ||
      !security_->hasFolderAccess(folderId, peerId))
    return error("ACCESS_DENIED", "Folder is not bound or peer has no access");
  if (!isAccepted(folderId, peerId))
    return error("INVITATION_REQUIRED", "Folder invitation must be accepted first");
  if (session_.active && session_.folderId == folderId &&
      session_.peerId == peerId && !session_.planned) return {};
  if (session_.active && session_.planned) clear();
  if (session_.active) return error("TRANSFER_STATE", "Another exchange is active");
  result = transport_->send(peerId,
      {network::MessageType::SyncStart, json({{"folder_id", id(folderId)}})});
  if (result.ok()) result = begin(folderId, peerId);
  return result;
}

OperationResult IndexExchange::begin(const QUuid &folderId,
                                     const QUuid &peerId) {
  if (session_.active) return error("TRANSFER_STATE", "Another exchange is active");
  auto result = open();
  if (!result.ok()) return result;
  if (rootFor(folderId).isEmpty() ||
      !security_->hasFolderAccess(folderId, peerId))
    return error("ACCESS_DENIED", "Folder is not bound or peer has no access");
  QSqlQuery query(db_);
  if (!query.exec("DELETE FROM local_snapshot") ||
      !query.exec("DELETE FROM remote_snapshot") ||
      !query.exec("DELETE FROM pending_requests"))
    return error("DATABASE", query.lastError().text());
  session_ = Session{};
  session_.peerId = peerId;
  session_.folderId = folderId;
  session_.active = true;
  session_.scanning = true;
  emit statusChanged({SyncPhase::Syncing, folderId, {}, 0, 0, {},
                      "Scanning local folder"});
  scanAndSnapshot();
  return {};
}

void IndexExchange::scanAndSnapshot() {
  const auto folder = session_.folderId;
  const auto peer = session_.peerId;
  auto *watcher = new QFutureWatcher<ValueResult<ScanReport>>(this);
  connect(watcher, &QFutureWatcher<ValueResult<ScanReport>>::finished, this,
          [this, watcher, folder, peer] {
    const auto report = watcher->result();
    watcher->deleteLater();
    if (!session_.active || session_.folderId != folder || session_.peerId != peer)
      return;
    if (!report.ok()) { fail(report.result.code, report.result.message); return; }
    if (!report.value->issues.isEmpty()) {
      const auto &issue = report.value->issues.first();
      fail(issue.code, issue.relativePath + ": " + issue.message); return;
    }
    QSqlQuery query(db_);
    query.prepare("INSERT INTO local_snapshot(path,version_id,size,sha,vector,available) "
                  "SELECT v.path,v.version_id,v.size,v.sha256,v.vector,v.available "
                  "FROM current_files c JOIN versions v ON v.version_id=c.version_id "
                  "WHERE c.folder_id=? ORDER BY CAST(v.path AS BLOB),v.version_id");
    query.addBindValue(id(folder));
    if (!query.exec()) { fail("DATABASE", query.lastError().text()); return; }
    session_.localSnapshot = QUuid::createUuid();
    session_.scanning = false;
    QTimer::singleShot(0, this, &IndexExchange::sendNextPage);
  });
  const auto profile = profileDirectory_;
  watcher->setFuture(QtConcurrent::run([profile, folder] {
    LocalIndex index(profile);
    const auto opened = index.open();
    if (!opened.ok()) return ValueResult<ScanReport>{{}, opened};
    return index.scan(folder);
  }));
}

void IndexExchange::sendNextPage() {
  if (!session_.active || session_.scanning || session_.localEnd) return;
  QSqlQuery query(db_);
  query.prepare("SELECT path,version_id,size,sha,vector,available FROM "
                "local_snapshot ORDER BY CAST(path AS BLOB),version_id LIMIT ? OFFSET ?");
  query.addBindValue(kMaxPageEntries);
  query.addBindValue(QVariant::fromValue<qulonglong>(session_.localOffset));
  if (!query.exec()) { fail("DATABASE", query.lastError().text()); return; }
  QVector<FileVersion> entries;
  while (query.next()) entries.append(dbVersion(query, session_.folderId));
  if (entries.isEmpty()) {
    const auto result = transport_->send(session_.peerId,
        {network::MessageType::IndexEnd,
         json({{"folder_id", id(session_.folderId)},
               {"snapshot_id", id(session_.localSnapshot)},
               {"page_count", int(session_.nextLocalPage)}})});
    if (result.code == "WRITE_QUEUE_FULL") {
      QTimer::singleShot(20, this, &IndexExchange::sendNextPage); return;
    }
    if (!result.ok()) { fail(result.code, result.message); return; }
    session_.localEnd = true;
    if (session_.remoteEnd) plan();
    return;
  }
  QJsonArray page;
  QByteArray payload;
  for (const auto &entry : entries) {
    page.append(entryObject(entry));
    const auto candidate = json({{"folder_id", id(session_.folderId)},
      {"snapshot_id", id(session_.localSnapshot)},
      {"page_number", int(session_.nextLocalPage)}, {"entries", page}});
    if (candidate.size() > kMaxMetadataBytes) {
      page.removeAt(page.size() - 1);
      if (page.isEmpty()) { fail("INVALID_MESSAGE", "Index entry exceeds page limit"); return; }
      break;
    }
    payload = candidate;
  }
  const auto result = transport_->send(session_.peerId,
      {network::MessageType::IndexPage, payload});
  if (result.code == "WRITE_QUEUE_FULL") {
    QTimer::singleShot(20, this, &IndexExchange::sendNextPage); return;
  }
  if (!result.ok()) { fail(result.code, result.message); return; }
  session_.localOffset += quint64(page.size());
  ++session_.nextLocalPage;
  QTimer::singleShot(0, this, &IndexExchange::sendNextPage);
}

void IndexExchange::receive(const QUuid &peerId, const network::Frame &frame) {
  const auto opened = open();
  if (!opened.ok()) { fail(opened.code, opened.message); return; }
  if (frame.payload.size() > kMaxMetadataBytes) {
    fail("INVALID_MESSAGE", "Metadata frame exceeds 64 KiB"); return;
  }
  QJsonParseError parseError;
  const auto document = QJsonDocument::fromJson(frame.payload, &parseError);
  if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
    fail("INVALID_MESSAGE", "Expected JSON object"); return;
  }
  const auto object = document.object();
  if (frame.type == network::MessageType::Error) {
    const auto code = object.value("code").toString();
    const auto message = object.value("message").toString();
    if (code.isEmpty() || message.isEmpty()) {
      fail("INVALID_MESSAGE", "Invalid peer error"); return;
    }
    emit statusChanged({SyncPhase::Error, session_.folderId,
                        object.value("relative_path").toString(), 0, 0,
                        code, message});
    return;
  }
  QUuid folder;
  if (!uuid(object.value("folder_id"), &folder)) {
    fail("INVALID_MESSAGE", "Invalid folder ID"); return;
  }
  if (frame.type == network::MessageType::FolderInvite) {
    QUuid owner;
    const auto name = object.value("display_name");
    if (!uuid(object.value("owner_device_id"), &owner) || owner != peerId ||
        !name.isString() || name.toString().toUtf8().size() > 256 ||
        session_.active || !pendingInvitePeer_.isNull()) {
      fail("INVALID_MESSAGE", "Invalid folder invitation"); return;
    }
    if (!rootFor(folder).isEmpty()) {
      fail("INVALID_MESSAGE", "Folder is already bound"); return;
    }
    pendingInvitePeer_ = peerId;
    pendingInviteFolder_ = folder;
    emit invitationReceived(peerId, folder, name.toString());
    return;
  }
  if (frame.type == network::MessageType::FolderAccept) {
    if (peerId != pendingInvitePeer_ || folder != pendingInviteFolder_ ||
        !security_->hasFolderAccess(folder, peerId)) {
      fail("INVALID_MESSAGE", "Unexpected folder acceptance"); return;
    }
    pendingInvitePeer_ = {};
    pendingInviteFolder_ = {};
    const auto accepted = markAccepted(folder, peerId);
    if (!accepted.ok()) { fail(accepted.code, accepted.message); return; }
    const auto result = begin(folder, peerId);
    if (!result.ok()) fail(result.code, result.message);
    return;
  }
  if (frame.type == network::MessageType::FolderReject) {
    if (peerId == pendingInvitePeer_ && folder == pendingInviteFolder_) {
      pendingInvitePeer_ = {};
      pendingInviteFolder_ = {};
      emit statusChanged({SyncPhase::Error, folder, {}, 0, 0, "FOLDER_REJECTED",
                          "Folder invitation was declined"});
    }
    return;
  }
  if (frame.type == network::MessageType::SyncStart) {
    if (session_.active && session_.peerId == peerId &&
        session_.folderId == folder) {
      if (!session_.planned) return;
      clear();
    }
    if (!isAccepted(folder, peerId)) {
      fail("ACCESS_DENIED", "Folder invitation has not been accepted"); return;
    }
    const auto result = begin(folder, peerId);
    if (!result.ok()) fail(result.code, result.message);
    return;
  }
  if (!session_.active || session_.peerId != peerId || session_.folderId != folder) {
    fail("TRANSFER_STATE", "No exchange for this folder"); return;
  }
  if (frame.type == network::MessageType::IndexPage) receivePage(object);
  else if (frame.type == network::MessageType::IndexEnd) receiveEnd(object);
  else if (frame.type == network::MessageType::FileRequest) receiveRequest(object);
}

void IndexExchange::receivePage(const QJsonObject &object) {
  QUuid snapshot;
  const auto pageNumber = object.value("page_number");
  const auto entries = object.value("entries");
  if (session_.remoteEnd || !uuid(object.value("snapshot_id"), &snapshot) ||
      (!session_.remoteSnapshot.isNull() && snapshot != session_.remoteSnapshot) ||
      !pageNumber.isDouble() || pageNumber.toDouble() != session_.nextRemotePage ||
      !entries.isArray() || entries.toArray().isEmpty() ||
      entries.toArray().size() > kMaxPageEntries) {
    fail("INVALID_MESSAGE", "Invalid index page sequence"); return;
  }
  if (!db_.transaction()) { fail("DATABASE", db_.lastError().text()); return; }
  QByteArray last = session_.lastKey;
  for (const auto &value : entries.toArray()) {
    FileVersion version;
    if (!parseEntry(value, session_.folderId, &version) ||
        (!last.isEmpty() && sortKey(version) <= last)) {
      db_.rollback(); fail("INVALID_MESSAGE", "Invalid or unsorted index entry"); return;
    }
    last = sortKey(version);
    QSqlQuery insert(db_);
    insert.prepare("INSERT INTO remote_snapshot(path,version_id,size,sha,vector,available) VALUES(?,?,?,?,?,?)");
    insert.addBindValue(version.relativePath);
    insert.addBindValue(id(version.versionId));
    insert.addBindValue(QVariant::fromValue<qulonglong>(version.size));
    insert.addBindValue(version.sha256);
    insert.addBindValue(json(vectorObject(version.vector)));
    insert.addBindValue(version.availability == ContentAvailability::Available ? 1 : 0);
    if (!insert.exec()) {
      db_.rollback(); fail("INVALID_MESSAGE", insert.lastError().text()); return;
    }
  }
  if (!db_.commit()) { fail("DATABASE", db_.lastError().text()); return; }
  session_.remoteSnapshot = snapshot;
  session_.lastKey = last;
  ++session_.nextRemotePage;
}

void IndexExchange::receiveEnd(const QJsonObject &object) {
  QUuid snapshot;
  const auto count = object.value("page_count");
  if (session_.remoteEnd || !uuid(object.value("snapshot_id"), &snapshot) ||
      (!session_.remoteSnapshot.isNull() && snapshot != session_.remoteSnapshot) ||
      !count.isDouble() || count.toDouble() != session_.nextRemotePage) {
    fail("INVALID_MESSAGE", "Invalid index end or page count"); return;
  }
  session_.remoteSnapshot = snapshot;
  session_.remoteEnd = true;
  if (session_.localEnd) plan();
}

void IndexExchange::plan() {
  if (!session_.active || !session_.localEnd || !session_.remoteEnd ||
      session_.planned) return;
  int requests = 0;
  QSqlQuery remote(db_);
  if (!remote.exec("SELECT path,version_id,size,sha,vector,available FROM remote_snapshot ORDER BY CAST(path AS BLOB),version_id")) {
    fail("DATABASE", remote.lastError().text()); return;
  }
  while (remote.next()) {
    const auto candidate = dbVersion(remote, session_.folderId);
    QSqlQuery local(db_);
    local.prepare("SELECT path,version_id,size,sha,vector,available FROM local_snapshot WHERE path=? ORDER BY version_id");
    local.addBindValue(candidate.relativePath);
    if (!local.exec()) { fail("DATABASE", local.lastError().text()); return; }
    bool haveBytes = false;
    bool dominated = false;
    bool mismatch = false;
    while (local.next()) {
      const auto existing = dbVersion(local, session_.folderId);
      if (existing.versionId == candidate.versionId &&
          existing.sha256 != candidate.sha256) mismatch = true;
      if (existing.sha256 == candidate.sha256 &&
          existing.availability == ContentAvailability::Available) haveBytes = true;
      if (existing.sha256 != candidate.sha256 &&
          existing.vector == candidate.vector) mismatch = true;
      if (existing.sha256 != candidate.sha256 &&
          dominates(existing.vector, candidate.vector)) dominated = true;
    }
    if (mismatch) {
      fail("VERSION_MISMATCH", candidate.relativePath); return;
    }
    if (!haveBytes && !dominated &&
        candidate.availability == ContentAvailability::Available) {
      ++requests;
      QSqlQuery insert(db_);
      insert.prepare("INSERT OR IGNORE INTO pending_requests(path,version_id) VALUES(?,?)");
      insert.addBindValue(candidate.relativePath);
      insert.addBindValue(id(candidate.versionId));
      if (!insert.exec()) { fail("DATABASE", insert.lastError().text()); return; }
      emit requestPlanned(session_.peerId, candidate);
    }
  }
  const auto peer = session_.peerId;
  const auto folder = session_.folderId;
  session_.planned = true;
  emit statusChanged({SyncPhase::Complete, folder, {}, 0, 0, {},
                      QString("Index exchange complete; %1 file transfers requested. "
                              "File transfer is not available yet")
                          .arg(requests)});
  emit exchangeFinished(peer, folder, requests);
  QTimer::singleShot(0, this, &IndexExchange::sendNextRequest);
}

void IndexExchange::sendNextRequest() {
  if (!session_.active || !session_.planned) return;
  QSqlQuery query(db_);
  if (!query.exec("SELECT path,version_id FROM pending_requests ORDER BY CAST(path AS BLOB),version_id LIMIT 1")) {
    fail("DATABASE", query.lastError().text()); return;
  }
  if (!query.next()) return;
  const QString path = query.value(0).toString();
  const QString version = query.value(1).toString();
  const auto result = transport_->send(session_.peerId,
      {network::MessageType::FileRequest,
       json({{"folder_id", id(session_.folderId)},
             {"relative_path", path}, {"version_id", version}})});
  if (result.code == "WRITE_QUEUE_FULL") {
    QTimer::singleShot(20, this, &IndexExchange::sendNextRequest); return;
  }
  if (!result.ok()) { fail(result.code, result.message); return; }
  QSqlQuery remove(db_);
  remove.prepare("DELETE FROM pending_requests WHERE path=? AND version_id=?");
  remove.addBindValue(path);
  remove.addBindValue(version);
  if (!remove.exec()) { fail("DATABASE", remove.lastError().text()); return; }
  QTimer::singleShot(0, this, &IndexExchange::sendNextRequest);
}

void IndexExchange::receiveRequest(const QJsonObject &object) {
  QUuid version;
  const auto pathValue = object.value("relative_path");
  if (!session_.localEnd || !session_.remoteEnd || !session_.planned ||
      !uuid(object.value("version_id"), &version) ||
      !pathValue.isString() ||
      !LocalIndex::validateRelativePath(pathValue.toString()).ok()) {
    fail("INVALID_MESSAGE", "FileRequest before both IndexEnd or invalid path");
    return;
  }
  const auto path = pathValue.toString();
  QSqlQuery query(db_);
  query.prepare("SELECT available FROM local_snapshot WHERE path=? AND version_id=?");
  query.addBindValue(path);
  query.addBindValue(id(version));
  if (!query.exec()) { fail("DATABASE", query.lastError().text()); return; }
  if (!query.next() || !query.value(0).toBool()) {
    transport_->send(session_.peerId,
      {network::MessageType::Error,
       json({{"code", "CONTENT_UNAVAILABLE"},
             {"message", "Requested version is unavailable"},
             {"folder_id", id(session_.folderId)},
             {"relative_path", path}})});
    return;
  }
  emit fileRequested(session_.peerId, session_.folderId, path, version);
}

void IndexExchange::fail(const QString &code, const QString &message) {
  const auto folder = session_.folderId;
  const auto peer = session_.peerId;
  emit statusChanged({SyncPhase::Error, folder, {}, 0, 0, code, message});
  clear();
  if (!peer.isNull()) transport_->disconnectFrom(peer);
}

void IndexExchange::clear() {
  session_ = Session{};
  pendingInvitePeer_ = {};
  pendingInviteFolder_ = {};
  if (db_.isOpen()) {
    QSqlQuery query(db_);
    query.exec("DELETE FROM local_snapshot");
    query.exec("DELETE FROM remote_snapshot");
    query.exec("DELETE FROM pending_requests");
  }
}

OperationResult IndexExchange::resolveConflict(const QUuid &, const QString &,
                                                const QUuid &) {
  return error("UNSUPPORTED_MESSAGE", "Conflict resolution is not implemented");
}
} // namespace cloudya
