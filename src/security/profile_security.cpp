#include "security/profile_security.h"
#include "storage/local_index.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSqlError>
#include <QSqlQuery>
#include <memory>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509v3.h>
#include <vector>
#ifdef Q_OS_WIN
#include <aclapi.h>
#include <windows.h>
#endif

namespace cloudya {
namespace {
OperationResult error(const QString &code, const QString &message) {
  return {code, message};
}

bool restrictOwnerPath(const QString &path, bool directory) {
#ifdef Q_OS_WIN
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    return false;
  DWORD required = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &required);
  std::vector<BYTE> buffer(required);
  const bool found =
      GetTokenInformation(token, TokenUser, buffer.data(), required, &required);
  CloseHandle(token);
  if (!found)
    return false;
  const auto *user = reinterpret_cast<const TOKEN_USER *>(buffer.data());
  EXPLICIT_ACCESSW access{};
  access.grfAccessPermissions = FILE_ALL_ACCESS;
  access.grfAccessMode = SET_ACCESS;
  access.grfInheritance =
      directory ? SUB_CONTAINERS_AND_OBJECTS_INHERIT : NO_INHERITANCE;
  access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  access.Trustee.TrusteeType = TRUSTEE_IS_USER;
  access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(user->User.Sid);
  PACL acl = nullptr;
  if (SetEntriesInAclW(1, &access, nullptr, &acl) != ERROR_SUCCESS)
    return false;
  auto native = QDir::toNativeSeparators(path).toStdWString();
  const DWORD result = SetNamedSecurityInfoW(
      native.data(), SE_FILE_OBJECT,
      DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
      nullptr, acl, nullptr);
  LocalFree(acl);
  return result == ERROR_SUCCESS;
#else
  return QFile::setPermissions(
      path,
      QFileDevice::ReadOwner | QFileDevice::WriteOwner |
          (directory ? QFileDevice::ExeOwner : QFileDevice::Permissions{}));
#endif
}

template <typename T, auto Free>
using OpenSslPtr = std::unique_ptr<T, decltype(Free)>;

bool addExtension(X509 *certificate, X509V3_CTX *context, int nid,
                  const QByteArray &value) {
  X509_EXTENSION *extension = X509V3_EXT_conf_nid(
      nullptr, context, nid, const_cast<char *>(value.constData()));
  if (!extension)
    return false;
  const bool added = X509_add_ext(certificate, extension, -1) == 1;
  X509_EXTENSION_free(extension);
  return added;
}

ValueResult<QPair<QByteArray, QByteArray>> generateIdentity(const QUuid &id) {
  ValueResult<QPair<QByteArray, QByteArray>> result;
  OpenSslPtr<EVP_PKEY_CTX, EVP_PKEY_CTX_free> keyContext(
      EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr), EVP_PKEY_CTX_free);
  EVP_PKEY *rawKey = nullptr;
  if (!keyContext || EVP_PKEY_keygen_init(keyContext.get()) != 1 ||
      EVP_PKEY_CTX_set_rsa_keygen_bits(keyContext.get(), 3072) != 1 ||
      EVP_PKEY_keygen(keyContext.get(), &rawKey) != 1) {
    result.result = error("IDENTITY", "Cannot generate RSA key");
    return result;
  }
  OpenSslPtr<EVP_PKEY, EVP_PKEY_free> key(rawKey, EVP_PKEY_free);
  OpenSslPtr<X509, X509_free> certificate(X509_new(), X509_free);
  OpenSslPtr<BIGNUM, BN_free> serial(BN_new(), BN_free);
  unsigned char serialBytes[16];
  if (!certificate || !serial ||
      RAND_bytes(serialBytes, sizeof(serialBytes)) != 1 ||
      !BN_bin2bn(serialBytes, sizeof(serialBytes), serial.get())) {
    result.result = error("IDENTITY", "Cannot create certificate");
    return result;
  }
  BN_clear_bit(serial.get(), 127);
  if (X509_set_version(certificate.get(), 2) != 1 ||
      !BN_to_ASN1_INTEGER(serial.get(),
                          X509_get_serialNumber(certificate.get())) ||
      X509_gmtime_adj(X509_getm_notBefore(certificate.get()), -60) == nullptr ||
      X509_gmtime_adj(X509_getm_notAfter(certificate.get()),
                      5L * 365 * 24 * 3600) == nullptr ||
      X509_set_pubkey(certificate.get(), key.get()) != 1) {
    result.result = error("IDENTITY", "Cannot set certificate fields");
    return result;
  }
  const QByteArray idText = id.toString(QUuid::WithoutBraces).toUtf8();
  OpenSslPtr<X509_NAME, X509_NAME_free> name(X509_NAME_new(), X509_NAME_free);
  if (!name ||
      X509_NAME_add_entry_by_txt(
          name.get(), "CN", MBSTRING_ASC,
          reinterpret_cast<const unsigned char *>(idText.constData()),
          idText.size(), -1, 0) != 1 ||
      X509_set_subject_name(certificate.get(), name.get()) != 1 ||
      X509_set_issuer_name(certificate.get(), name.get()) != 1) {
    result.result = error("IDENTITY", "Cannot set certificate name");
    return result;
  }
  X509V3_CTX context;
  X509V3_set_ctx(&context, certificate.get(), certificate.get(), nullptr,
                 nullptr, 0);
  const QByteArray san = "URI:urn:cloudya:device:" + idText;
  if (!addExtension(certificate.get(), &context, NID_basic_constraints,
                    "critical,CA:FALSE") ||
      !addExtension(certificate.get(), &context, NID_key_usage,
                    "critical,digitalSignature,keyEncipherment") ||
      !addExtension(certificate.get(), &context, NID_ext_key_usage,
                    "serverAuth,clientAuth") ||
      !addExtension(certificate.get(), &context, NID_subject_alt_name, san) ||
      X509_sign(certificate.get(), key.get(), EVP_sha256()) <= 0) {
    result.result = error("IDENTITY", "Cannot sign certificate");
    return result;
  }
  OpenSslPtr<BIO, BIO_free> keyBio(BIO_new(BIO_s_mem()), BIO_free);
  OpenSslPtr<BIO, BIO_free> certBio(BIO_new(BIO_s_mem()), BIO_free);
  if (!keyBio || !certBio ||
      PEM_write_bio_PrivateKey(keyBio.get(), key.get(), nullptr, nullptr, 0,
                               nullptr, nullptr) != 1 ||
      PEM_write_bio_X509(certBio.get(), certificate.get()) != 1) {
    result.result = error("IDENTITY", "Cannot encode identity");
    return result;
  }
  const auto bytes = [](BIO *bio) {
    BUF_MEM *memory = nullptr;
    BIO_get_mem_ptr(bio, &memory);
    return QByteArray(memory->data, qsizetype(memory->length));
  };
  result.value = qMakePair(bytes(keyBio.get()), bytes(certBio.get()));
  return result;
}

OperationResult saveBytes(const QString &path, const QByteArray &bytes,
                          QFileDevice::Permissions permissions) {
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly))
    return error("IDENTITY", file.errorString());
  if (file.write(bytes) != bytes.size() || !file.commit())
    return error("IDENTITY", file.errorString());
  if (!QFile::setPermissions(path, permissions))
    return error("IDENTITY", "Cannot restrict identity file permissions");
  return {};
}

ValueResult<QUuid> inspectCertificate(const QSslCertificate &certificate) {
  ValueResult<QUuid> result;
  if (certificate.isNull()) {
    result.result = error("CERTIFICATE", "Invalid certificate");
    return result;
  }
  const auto der = certificate.toDer();
  const unsigned char *cursor =
      reinterpret_cast<const unsigned char *>(der.constData());
  OpenSslPtr<X509, X509_free> x509(d2i_X509(nullptr, &cursor, der.size()),
                                   X509_free);
  if (!x509 || cursor != reinterpret_cast<const unsigned char *>(
                             der.constData() + der.size())) {
    result.result = error("CERTIFICATE", "Invalid DER certificate");
    return result;
  }
  EVP_PKEY *rawPublic = X509_get_pubkey(x509.get());
  OpenSslPtr<EVP_PKEY, EVP_PKEY_free> publicKey(rawPublic, EVP_PKEY_free);
  const auto now = QDateTime::currentDateTimeUtc();
  if (!publicKey || X509_verify(x509.get(), publicKey.get()) != 1 ||
      X509_NAME_cmp(X509_get_subject_name(x509.get()),
                    X509_get_issuer_name(x509.get())) != 0 ||
      !certificate.effectiveDate().isValid() ||
      !certificate.expiryDate().isValid() ||
      certificate.effectiveDate() > now || certificate.expiryDate() < now) {
    result.result =
        error("CERTIFICATE",
              "Certificate is expired, not yet valid, or not self-signed");
    return result;
  }
  int critical = 0;
  auto *names = static_cast<GENERAL_NAMES *>(
      X509_get_ext_d2i(x509.get(), NID_subject_alt_name, &critical, nullptr));
  if (!names) {
    result.result = error("CERTIFICATE", "Certificate has no device ID");
    return result;
  }
  QUuid id;
  int uriCount = 0;
  for (int i = 0; i < sk_GENERAL_NAME_num(names); ++i) {
    const GENERAL_NAME *entry = sk_GENERAL_NAME_value(names, i);
    if (entry->type != GEN_URI)
      continue;
    ++uriCount;
#if OPENSSL_VERSION_NUMBER >= 0x40100000L
    const auto uriLength =
        ASN1_STRING_get_length(entry->d.uniformResourceIdentifier);
#else
    const auto uriLength =
        ASN1_STRING_length(entry->d.uniformResourceIdentifier);
#endif
    const QByteArray uri(reinterpret_cast<const char *>(ASN1_STRING_get0_data(
                             entry->d.uniformResourceIdentifier)),
                         uriLength);
    const QByteArray prefix = "urn:cloudya:device:";
    if (!uri.startsWith(prefix) || uri.contains('\0'))
      continue;
    id = QUuid(QString::fromUtf8(uri.mid(prefix.size())));
  }
  GENERAL_NAMES_free(names);
  if (uriCount != 1 || id.isNull()) {
    result.result =
        error("CERTIFICATE", "Certificate device ID is missing or ambiguous");
    return result;
  }
  result.value = id;
  return result;
}
} // namespace

ProfileSecurity::ProfileSecurity(QString profileDirectory)
    : profileDirectory_(std::move(profileDirectory)),
      connectionName_(QUuid::createUuid().toString(QUuid::WithoutBraces)) {}

ProfileSecurity::~ProfileSecurity() {
  if (!QSqlDatabase::contains(connectionName_))
    return;
  auto db = QSqlDatabase::database(connectionName_, false);
  db.close();
  db = QSqlDatabase();
  QSqlDatabase::removeDatabase(connectionName_);
}

OperationResult ProfileSecurity::open() {
  if (opened_)
    return {};
  LocalIndex index(profileDirectory_);
  auto result = index.open();
  if (!result.ok())
    return result;
  deviceId_ = index.deviceId();
  auto db = QSqlDatabase::addDatabase("QSQLITE", connectionName_);
  db.setDatabaseName(QDir(profileDirectory_).filePath("index.sqlite"));
  if (!db.open())
    return error("DATABASE", db.lastError().text());
  QSqlQuery query(db);
  for (const auto &sql :
       {"CREATE TABLE IF NOT EXISTS trusted_peers(device_id TEXT PRIMARY KEY, "
        "fingerprint TEXT NOT NULL, cert_pem BLOB NOT NULL)",
        "CREATE TABLE IF NOT EXISTS folder_access(folder_id TEXT NOT NULL, "
        "device_id TEXT NOT NULL, PRIMARY KEY(folder_id, device_id))",
        "CREATE TABLE IF NOT EXISTS local_identity(fingerprint TEXT NOT "
        "NULL)"}) {
    if (!query.exec(sql))
      return error("DATABASE", query.lastError().text());
  }
  if (!query.exec("SELECT fingerprint FROM local_identity LIMIT 1"))
    return error("DATABASE", query.lastError().text());
  const QString pinnedFingerprint =
      query.next() ? query.value(0).toString() : QString{};
  const auto identityDir = QDir(profileDirectory_).filePath("identity");
  if (!QDir().mkpath(identityDir))
    return error("IDENTITY", "Cannot create identity directory");
  if (!restrictOwnerPath(profileDirectory_, true) ||
      !restrictOwnerPath(identityDir, true))
    return error("IDENTITY", "Cannot restrict profile permissions");
  const auto keyPath = QDir(identityDir).filePath("device.key.pem");
  const auto certPath = QDir(identityDir).filePath("device.crt.pem");
  const bool keyExists = QFileInfo::exists(keyPath);
  const bool certExists = QFileInfo::exists(certPath);
  if (keyExists != certExists)
    return error("IDENTITY", "Identity is incomplete; refusing to replace it");
  if (!keyExists && !pinnedFingerprint.isEmpty())
    return error("IDENTITY",
                 "Saved identity is missing; refusing to replace it");
  if (!keyExists) {
    const auto generated = generateIdentity(deviceId_);
    if (!generated.ok())
      return generated.result;
    result = saveBytes(keyPath, generated.value->first,
                       QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (!result.ok())
      return result;
    result = saveBytes(certPath, generated.value->second,
                       QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (!result.ok())
      return result;
  }
  if (!restrictOwnerPath(keyPath, false) || !restrictOwnerPath(certPath, false))
    return error("IDENTITY", "Cannot restrict identity file permissions");
  QFile certFile(certPath), keyFile(keyPath);
  if (!certFile.open(QIODevice::ReadOnly) || !keyFile.open(QIODevice::ReadOnly))
    return error("IDENTITY", "Cannot read existing identity");
  certificate_ = QSslCertificate(certFile.readAll(), QSsl::Pem);
  key_ = QSslKey(keyFile.readAll(), QSsl::Rsa, QSsl::Pem, QSsl::PrivateKey);
  const auto certId = certificateDeviceId(certificate_);
  if (!certId.ok())
    return error("IDENTITY", certId.result.message);
  if (certId.value != deviceId_ || key_.isNull())
    return error("IDENTITY", "Saved identity does not match device ID");
  const auto certDer = certificate_.toDer();
  const unsigned char *certCursor =
      reinterpret_cast<const unsigned char *>(certDer.constData());
  OpenSslPtr<X509, X509_free> x509(
      d2i_X509(nullptr, &certCursor, certDer.size()), X509_free);
  const QByteArray keyPem = key_.toPem();
  OpenSslPtr<BIO, BIO_free> keyBio(
      BIO_new_mem_buf(keyPem.constData(), keyPem.size()), BIO_free);
  OpenSslPtr<EVP_PKEY, EVP_PKEY_free> opensslKey(
      keyBio ? PEM_read_bio_PrivateKey(keyBio.get(), nullptr, nullptr, nullptr)
             : nullptr,
      EVP_PKEY_free);
  if (!x509 || !opensslKey ||
      X509_check_private_key(x509.get(), opensslKey.get()) != 1)
    return error("IDENTITY", "Saved private key does not match certificate");
  if (!pinnedFingerprint.isEmpty()) {
    if (pinnedFingerprint != fingerprint())
      return error("IDENTITY",
                   "Saved certificate changed; explicit recovery required");
  } else {
    QSqlQuery insert(db);
    insert.prepare("INSERT INTO local_identity(fingerprint) VALUES(?)");
    insert.addBindValue(fingerprint());
    if (!insert.exec())
      return error("DATABASE", insert.lastError().text());
  }
  opened_ = true;
  return {};
}

QString
ProfileSecurity::certificateFingerprint(const QSslCertificate &certificate) {
  return QString::fromLatin1(
             certificate.digest(QCryptographicHash::Sha256).toHex())
      .toUpper();
}

QString ProfileSecurity::fingerprint() const {
  return certificateFingerprint(certificate_);
}

ValueResult<QUuid>
ProfileSecurity::certificateDeviceId(const QSslCertificate &certificate) {
  return inspectCertificate(certificate);
}

OperationResult
ProfileSecurity::exportPublicCertificate(const QString &path) const {
  if (!opened_)
    return error("IDENTITY", "Identity is not open");
  return saveBytes(path, certificate_.toPem(),
                   QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                       QFileDevice::ReadGroup | QFileDevice::ReadOther);
}

OperationResult
ProfileSecurity::trustCertificate(const QByteArray &pem,
                                  const QString &confirmedFingerprint,
                                  bool replaceExisting) {
  if (!opened_)
    return error("IDENTITY", "Identity is not open");
  const QSslCertificate certificate(pem, QSsl::Pem);
  const auto id = certificateDeviceId(certificate);
  if (!id.ok())
    return id.result;
  if (*id.value == deviceId_)
    return error("CERTIFICATE", "Cannot trust own certificate as peer");
  if (certificateFingerprint(certificate) !=
      confirmedFingerprint.trimmed().remove(':').toUpper())
    return error("FINGERPRINT",
                 "Certificate fingerprint does not match confirmation");
  auto db = QSqlDatabase::database(connectionName_);
  QSqlQuery query(db);
  query.prepare("SELECT fingerprint FROM trusted_peers WHERE device_id=?");
  query.addBindValue(id.value->toString(QUuid::WithoutBraces));
  if (!query.exec())
    return error("DATABASE", query.lastError().text());
  if (query.next()) {
    if (query.value(0).toString() == certificateFingerprint(certificate))
      return {};
    if (!replaceExisting)
      return error("CERTIFICATE_CHANGED",
                   "This device already has a different trusted certificate");
    if (!db.transaction())
      return error("DATABASE", db.lastError().text());
    QSqlQuery update(db);
    update.prepare(
        "UPDATE trusted_peers SET fingerprint=?,cert_pem=? WHERE device_id=?");
    update.addBindValue(certificateFingerprint(certificate));
    update.addBindValue(certificate.toPem());
    update.addBindValue(id.value->toString(QUuid::WithoutBraces));
    if (!update.exec()) {
      db.rollback();
      return error("DATABASE", update.lastError().text());
    }
    QSqlQuery clear(db);
    clear.prepare("DELETE FROM folder_access WHERE device_id=?");
    clear.addBindValue(id.value->toString(QUuid::WithoutBraces));
    if (!clear.exec()) {
      db.rollback();
      return error("DATABASE", clear.lastError().text());
    }
    return db.commit() ? OperationResult{}
                       : error("DATABASE", db.lastError().text());
  }
  QSqlQuery insert(db);
  insert.prepare("INSERT INTO trusted_peers(device_id,fingerprint,cert_pem) "
                 "VALUES(?,?,?)");
  insert.addBindValue(id.value->toString(QUuid::WithoutBraces));
  insert.addBindValue(certificateFingerprint(certificate));
  insert.addBindValue(certificate.toPem());
  return insert.exec() ? OperationResult{}
                       : error("DATABASE", insert.lastError().text());
}

ValueResult<QVector<TrustedPeer>> ProfileSecurity::trustedPeers() const {
  ValueResult<QVector<TrustedPeer>> result;
  if (!opened_) {
    result.result = error("DATABASE", "Security store is closed");
    return result;
  }
  QSqlQuery query(QSqlDatabase::database(connectionName_));
  if (!query.exec("SELECT device_id,fingerprint FROM trusted_peers ORDER BY "
                  "device_id")) {
    result.result = error("DATABASE", query.lastError().text());
    return result;
  }
  QVector<TrustedPeer> peers;
  while (query.next())
    peers.append({QUuid(query.value(0).toString()), query.value(1).toString()});
  result.value = peers;
  return result;
}

QSslCertificate ProfileSecurity::certificateForPeer(const QUuid &peerId) const {
  if (!opened_)
    return QSslCertificate{};
  QSqlQuery query(QSqlDatabase::database(connectionName_));
  query.prepare("SELECT cert_pem FROM trusted_peers WHERE device_id=?");
  query.addBindValue(peerId.toString(QUuid::WithoutBraces));
  return query.exec() && query.next()
             ? QSslCertificate(query.value(0).toByteArray(), QSsl::Pem)
             : QSslCertificate{};
}

QUuid ProfileSecurity::peerForCertificate(
    const QSslCertificate &certificate) const {
  const auto id = certificateDeviceId(certificate);
  if (!id.ok())
    return {};
  const auto pinned = certificateForPeer(*id.value);
  return !pinned.isNull() && pinned.toDer() == certificate.toDer() ? *id.value
                                                                   : QUuid{};
}

OperationResult ProfileSecurity::grantFolder(const QUuid &folderId,
                                             const QUuid &peerId) {
  if (!opened_ || folderId.isNull() || certificateForPeer(peerId).isNull())
    return error("ACCESS_DENIED", "Folder or trusted device is missing");
  QSqlQuery folder(QSqlDatabase::database(connectionName_));
  folder.prepare("SELECT 1 FROM folders WHERE folder_id=?");
  folder.addBindValue(folderId.toString(QUuid::WithoutBraces));
  if (!folder.exec() || !folder.next())
    return error("FOLDER", "Folder is not bound");
  QSqlQuery insert(QSqlDatabase::database(connectionName_));
  insert.prepare(
      "INSERT OR IGNORE INTO folder_access(folder_id,device_id) VALUES(?,?)");
  insert.addBindValue(folderId.toString(QUuid::WithoutBraces));
  insert.addBindValue(peerId.toString(QUuid::WithoutBraces));
  return insert.exec() ? OperationResult{}
                       : error("DATABASE", insert.lastError().text());
}

bool ProfileSecurity::hasFolderAccess(const QUuid &folderId,
                                      const QUuid &peerId) const {
  if (!opened_ || folderId.isNull() || peerId.isNull())
    return false;
  QSqlQuery query(QSqlDatabase::database(connectionName_));
  query.prepare(
      "SELECT 1 FROM folder_access a JOIN folders f ON f.folder_id=a.folder_id "
      "JOIN trusted_peers p ON p.device_id=a.device_id WHERE a.folder_id=? AND "
      "a.device_id=?");
  query.addBindValue(folderId.toString(QUuid::WithoutBraces));
  query.addBindValue(peerId.toString(QUuid::WithoutBraces));
  return query.exec() && query.next();
}
} // namespace cloudya
