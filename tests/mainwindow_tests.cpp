#include "mainwindow.h"
#include "storage/local_index.h"

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTemporaryDir>
#include <QtTest>

class MainWindowTests : public QObject {
  Q_OBJECT
private slots:
  void foldersPersistAndSelectionChanges() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto first = temp.filePath("first");
    const auto second = temp.filePath("second");
    QVERIFY(QDir().mkpath(first));
    QVERIFY(QDir().mkpath(second));
    const auto profile = temp.filePath("profile");
    {
      MainWindow window(profile);
      auto *list = window.findChild<QListWidget *>("folderList");
      auto *path = window.findChild<QLabel *>("folderPath");
      QVERIFY(list);
      QVERIFY(path);
      QCOMPARE(list->count(), 0);
      QVERIFY(window.addFolder(first));
      QVERIFY(window.addFolder(second));
      QCOMPARE(list->count(), 2);
      QCOMPARE(path->text(), second);
      QVERIFY(window.addFolder(first));
      QCOMPARE(list->count(), 2);
      QCOMPARE(list->currentRow(), 0);
      QCOMPARE(path->text(), first);
      list->setCurrentRow(1);
      QCOMPARE(path->text(), second);
      QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QLabel *>("syncStatus")
                                   ->text()
                                   .contains("Scan complete"),
                               5000);
      QVERIFY(window.findChild<QPushButton *>("scanButton")->isEnabled());
    }
    MainWindow reopened(profile);
    auto *list = reopened.findChild<QListWidget *>("folderList");
    QVERIFY(list);
    QCOMPARE(list->count(), 2);
    QCOMPARE(reopened.findChild<QLabel *>("folderPath")->text(), first);
    QTRY_VERIFY_WITH_TIMEOUT(
        reopened.findChild<QPushButton *>("scanButton")->isEnabled(), 5000);
    cloudya::LocalIndex index(profile);
    QVERIFY(index.open().ok());
    QCOMPARE(index.folders().value->size(), 2);
  }

  void statusAndActions() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto root = temp.filePath("root");
    QVERIFY(QDir().mkpath(root));
    cloudya::ProfileSecurity local(temp.filePath("profile"));
    cloudya::ProfileSecurity peer(temp.filePath("peer"));
    QVERIFY(local.open().ok());
    QVERIFY(peer.open().ok());
    QVERIFY(
        local.trustCertificate(peer.certificate().toPem(), peer.fingerprint())
            .ok());
    MainWindow window(temp.filePath("profile"));
    auto *status = window.findChild<QLabel *>("syncStatus");
    auto *sync = window.findChild<QPushButton *>("syncButton");
    auto *endpoint = window.findChild<QLineEdit *>("endpointEdit");
    auto *connect = window.findChild<QPushButton *>("connectButton");
    QVERIFY(status);
    QVERIFY(sync);
    QVERIFY(endpoint);
    QVERIFY(connect);
    QVERIFY(!sync->isEnabled());
    QVERIFY(window.addFolder(root));
    QTRY_VERIFY_WITH_TIMEOUT(sync->isEnabled(), 5000);
    window.setSyncStatus({cloudya::SyncPhase::Connecting});
    QVERIFY(status->text().contains("Connecting"));
    window.setSyncStatus({cloudya::SyncPhase::Syncing});
    QVERIFY(status->text().contains("Syncing"));
    window.setSyncStatus({cloudya::SyncPhase::Syncing, {}, "large.bin", 65536, 131072});
    QVERIFY(status->text().contains("50%"));
    window.setSyncStatus({cloudya::SyncPhase::Conflict, {}, "notes.txt"});
    QVERIFY(status->text().contains("Conflict"));
    QVERIFY(status->text().contains("notes.txt"));
    window.setSyncStatus({cloudya::SyncPhase::Error,
                          {},
                          "bad.txt",
                          0,
                          0,
                          "READ_ERROR",
                          "Permission denied"});
    QVERIFY(status->text().contains("bad.txt"));
    QVERIFY(status->text().contains("Permission denied"));
    window.setSyncStatus({cloudya::SyncPhase::Complete});
    QVERIFY(status->text().contains("Complete"));
    endpoint->setText("bad address");
    connect->click();
    QVERIFY(status->text().contains("IPv4"));
    sync->click();
    QTRY_VERIFY_WITH_TIMEOUT(sync->isEnabled(), 5000);
    QVERIFY(status->text().contains("Connect to a trusted device"));
  }

  void connectionReportsTransportEvents() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    cloudya::ProfileSecurity peerSecurity(temp.filePath("peer"));
    cloudya::ProfileSecurity localSecurity(temp.filePath("profile"));
    QVERIFY(peerSecurity.open().ok());
    QVERIFY(localSecurity.open().ok());
    QVERIFY(peerSecurity
                .trustCertificate(localSecurity.certificate().toPem(),
                                  localSecurity.fingerprint())
                .ok());
    QVERIFY(localSecurity
                .trustCertificate(peerSecurity.certificate().toPem(),
                                  peerSecurity.fingerprint())
                .ok());
    MainWindow peer(temp.filePath("peer"), 0, nullptr, false);
    auto *listenLabel = peer.findChild<QLabel *>("listenPortLabel");
    QVERIFY(listenLabel);
    QVERIFY(listenLabel->text().contains("discovery disabled"));
    bool portOk = false;
    const auto port = listenLabel->text().section(' ', -1).toUShort(&portOk);
    QVERIFY(portOk);
    QVERIFY(port > 0);
    MainWindow window(temp.filePath("profile"), 0, nullptr, false);
    auto *status = window.findChild<QLabel *>("syncStatus");
    auto *endpoint = window.findChild<QLineEdit *>("endpointEdit");
    auto *button = window.findChild<QPushButton *>("connectButton");
    QVERIFY(status);
    QVERIFY(endpoint);
    QVERIFY(button);
    QCOMPARE(window.findChild<QComboBox *>("peerList")->count(), 1);
    endpoint->setText(QString("127.0.0.1:%1").arg(port));
    button->click();
    QVERIFY(status->text().contains("Connecting"));
    QTRY_VERIFY_WITH_TIMEOUT(status->text().contains("Pairing"), 5000);
    QCOMPARE(button->text(), QString("Disconnect"));
    button->click();
    QCOMPARE(button->text(), QString("Connect"));
    QCOMPARE(status->text(), QString("Ready"));
  }

};

QTEST_MAIN(MainWindowTests)
#include "mainwindow_tests.moc"
