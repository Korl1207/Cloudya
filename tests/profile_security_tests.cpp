#include "security/profile_security.h"
#include "storage/local_index.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace cloudya;

class ProfileSecurityTests : public QObject {
  Q_OBJECT
private slots:
  void identityPersistsAndPartialIdentityFails() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto profile = temp.filePath("one");
    QUuid id;
    QString fingerprint;
    {
      ProfileSecurity security(profile);
      const auto opened = security.open();
      QVERIFY2(opened.ok(), qPrintable(opened.code + ": " + opened.message));
      id = security.deviceId();
      fingerprint = security.fingerprint();
      QCOMPARE(ProfileSecurity::certificateDeviceId(security.certificate())
                   .value.value(),
               id);
      const auto exported = temp.filePath("shared.pem");
      QVERIFY(security.exportPublicCertificate(exported).ok());
      QFile file(exported);
      QVERIFY(file.open(QIODevice::ReadOnly));
      const auto bytes = file.readAll();
      QVERIFY(bytes.contains("BEGIN CERTIFICATE"));
      QVERIFY(!bytes.contains("PRIVATE KEY"));
    }
    {
      ProfileSecurity security(profile);
      QVERIFY(security.open().ok());
      QCOMPARE(security.deviceId(), id);
      QCOMPARE(security.fingerprint(), fingerprint);
    }
    QVERIFY(QFile::remove(profile + "/identity/device.crt.pem"));
    ProfileSecurity broken(profile);
    QCOMPARE(broken.open().code, QString("IDENTITY"));
    QVERIFY(!QFile::exists(profile + "/identity/device.crt.pem"));
    QVERIFY(QFile::remove(profile + "/identity/device.key.pem"));
    ProfileSecurity missing(profile);
    QCOMPARE(missing.open().code, QString("IDENTITY"));
    QVERIFY(!QFile::exists(profile + "/identity/device.key.pem"));
  }

  void trustRequiresFingerprintAndFolderGrant() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    ProfileSecurity a(temp.filePath("a")), b(temp.filePath("b")),
        other(temp.filePath("other"));
    const auto opened = a.open();
    QVERIFY2(opened.ok(), qPrintable(opened.code + ": " + opened.message));
    QVERIFY(b.open().ok());
    QVERIFY(other.open().ok());
    const auto pem = b.certificate().toPem();
    QCOMPARE(a.trustCertificate(pem, QString("00")).code,
             QString("FINGERPRINT"));
    QVERIFY(a.trustCertificate(pem, b.fingerprint()).ok());
    QCOMPARE(a.peerForCertificate(b.certificate()), b.deviceId());
    QCOMPARE(a.peerForCertificate(other.certificate()), QUuid());
    const auto root = temp.filePath("shared");
    QVERIFY(QDir().mkpath(root));
    LocalIndex index(temp.filePath("a"));
    QVERIFY(index.open().ok());
    const auto folder = QUuid::createUuid();
    QVERIFY(index.bindFolder(folder, root).ok());
    QVERIFY(!a.hasFolderAccess(folder, b.deviceId()));
    QVERIFY(a.grantFolder(folder, b.deviceId()).ok());
    QVERIFY(a.hasFolderAccess(folder, b.deviceId()));
    ProfileSecurity reopened(temp.filePath("a"));
    QVERIFY(reopened.open().ok());
    QVERIFY(reopened.hasFolderAccess(folder, b.deviceId()));
    QVERIFY(!a.hasFolderAccess(QUuid::createUuid(), b.deviceId()));
    QVERIFY(!a.hasFolderAccess(folder, other.deviceId()));
    // A certificate with the same claimed ID but new key is never silently
    // accepted.
    QVERIFY(QFile::remove(temp.filePath("b/identity/device.key.pem")));
    QVERIFY(QFile::remove(temp.filePath("b/identity/device.crt.pem")));
    ProfileSecurity missing(temp.filePath("b"));
    QVERIFY(
        !missing.open().ok()); // Pinned local identity prevents regeneration.
  }
};

QTEST_MAIN(ProfileSecurityTests)
#include "profile_security_tests.moc"
