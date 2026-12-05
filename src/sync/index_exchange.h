#pragma once

#include "core/contracts.h"
#include "network/tls_peer_transport.h"
#include "security/profile_security.h"

#include <QSqlDatabase>
#include <QJsonObject>
#include <QTimer>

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
};

} // namespace cloudya
