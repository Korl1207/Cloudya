#pragma once

#include "core/contracts.h"

#include <QSqlDatabase>
#include <QSslCertificate>
#include <QSslKey>

namespace cloudya {

struct TrustedPeer {
  QUuid deviceId;
  QString fingerprint;
};

// Owns one SQLite connection; use on the thread that opened it.
class ProfileSecurity {
public:
  explicit ProfileSecurity(QString profileDirectory);
  ~ProfileSecurity();
  ProfileSecurity(const ProfileSecurity &) = delete;
  ProfileSecurity &operator=(const ProfileSecurity &) = delete;

  OperationResult open();
  QUuid deviceId() const { return deviceId_; }
  QSslCertificate certificate() const { return certificate_; }
  QSslKey privateKey() const { return key_; }
  QString fingerprint() const;
  OperationResult exportPublicCertificate(const QString &path) const;
  // The fingerprint must have been shown to and confirmed by the user.
  OperationResult trustCertificate(const QByteArray &pem,
                                   const QString &confirmedFingerprint,
                                   bool replaceExisting = false);
  ValueResult<QVector<TrustedPeer>> trustedPeers() const;
  QSslCertificate certificateForPeer(const QUuid &peerId) const;
  QUuid peerForCertificate(const QSslCertificate &certificate) const;
  OperationResult grantFolder(const QUuid &folderId, const QUuid &peerId);
  bool hasFolderAccess(const QUuid &folderId, const QUuid &peerId) const;

  static ValueResult<QUuid>
  certificateDeviceId(const QSslCertificate &certificate);
  static QString certificateFingerprint(const QSslCertificate &certificate);

private:
  QString profileDirectory_;
  QString connectionName_;
  QUuid deviceId_;
  QSslCertificate certificate_;
  QSslKey key_;
  bool opened_ = false;
};

} // namespace cloudya
