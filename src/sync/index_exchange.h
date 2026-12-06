#pragma once

#include "core/contracts.h"
#include "network/tls_peer_transport.h"
#include "security/profile_security.h"

#include <QSqlDatabase>
#include <QJsonObject>
#include <QTimer>
#include <QFile>
#include <QSaveFile>
#include <QCryptographicHash>
#include <memory>

namespace cloudya {

// One folder exchange per authenticated peer. Metadata is staged in SQLite;
// only one bounded page is materialized at a time.
class IndexExchange final : public SyncController {
  Q_OBJECT
public:
  IndexExchange(QString profileDirectory, ProfileSecurity *security,
                network::TlsPeerTransport *transport, QObject *parent = nullptr);
  ~IndexExchange() override;
  OperationResult invite(const QUuid &folderId, const QUuid &peerId) override;
  OperationResult start(const QUuid &folderId, const QUuid &peerId) override;
  OperationResult resolveConflict(const QUuid &, const QString &,
                                  const QUuid &) override;
  OperationResult accept(const QUuid &folderId, const QUuid &peerId,
                         const QString &emptyRoot);
  OperationResult reject(const QUuid &folderId, const QUuid &peerId,
                         const QString &reason);
  bool isAccepted(const QUuid &folderId, const QUuid &peerId);

signals:
  void exchangeStarted(const QUuid &peerId, const QUuid &folderId);
  void exchangeEnded(const QUuid &peerId, const QUuid &folderId);
  void invitationReceived(const QUuid &peerId, const QUuid &folderId,
                          const QString &displayName);
  // A transfer engine may consume this only after both IndexEnd messages.
  void requestPlanned(const QUuid &peerId, const FileVersion &version);
  void fileRequested(const QUuid &peerId, const QUuid &folderId,
                     const QString &relativePath, const QUuid &versionId);
  void exchangeFinished(const QUuid &peerId, const QUuid &folderId,
                        int plannedRequests);

private:
  struct Session {
    QUuid peerId;
    QUuid folderId;
    QUuid localSnapshot;
    QUuid remoteSnapshot;
    QByteArray lastKey;
    quint32 nextLocalPage = 0;
    quint32 nextRemotePage = 0;
    quint64 localOffset = 0;
    bool localEnd = false;
    bool remoteEnd = false;
    bool scanning = false;
    bool active = false;
    bool planned = false;
  };

  OperationResult open();
  OperationResult begin(const QUuid &folderId, const QUuid &peerId);
  void scanAndSnapshot();
  void sendNextPage();
  void receive(const QUuid &peerId, const network::Frame &frame);
  void receivePage(const QJsonObject &object);
  void receiveEnd(const QJsonObject &object);
  void plan();
  void sendNextRequest();
  void receiveRequest(const QJsonObject &object);
  void sendChunk();
  void receiveBegin(const QJsonObject &object);
  void receiveChunk(const QByteArray &payload);
  void receiveFileEnd(const QJsonObject &object);
  void receiveStored(const QJsonObject &object);
  void transferError(const QString &code, const QString &message,
                     const QString &path, const QUuid &transferId = {});
  void finishIfReady();
  int conflictCount() const;
  void fail(const QString &code, const QString &message);
  void clear();
  QString rootFor(const QUuid &folderId) const;
  OperationResult markAccepted(const QUuid &folderId, const QUuid &peerId);
  QString profileDirectory_;
  QString connectionName_;
  ProfileSecurity *security_;
  network::TlsPeerTransport *transport_;
  QSqlDatabase db_;
  Session session_;
  QUuid pendingInvitePeer_;
  QUuid pendingInviteFolder_;
  QFile outgoing_;
  FileVersion outgoingVersion_;
  QUuid outgoingId_;
  quint64 outgoingOffset_ = 0;
  bool awaitingStored_ = false;
  std::unique_ptr<QSaveFile> incoming_;
  std::unique_ptr<QCryptographicHash> incomingHash_;
  FileVersion incomingVersion_;
  QUuid incomingId_;
  QUuid rejectedId_;
  quint64 incomingOffset_ = 0;
  QByteArray targetBaseline_;
  bool incomingConflict_ = false;
  bool incomingArchiveOnly_ = false;
  QString requestedPath_;
  QUuid requestedVersion_;
  int failedCount_ = 0;
  quint64 remoteFailedCount_ = 0;
  bool remoteComplete_ = false;
  bool localComplete_ = false;
  bool finalReported_ = false;
};

} // namespace cloudya
