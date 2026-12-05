#pragma once

#include "core/types.h"
#include "network/tls_peer_transport.h"
#include "security/profile_security.h"
#include "sync/index_exchange.h"

#include <QMainWindow>
#include <QUuid>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QFrame;
class QComboBox;

class MainWindow : public QMainWindow {
public:
  explicit MainWindow(QString profileDirectory, quint16 listenPort = 0,
                      QWidget *parent = nullptr);
  bool addFolder(const QString &path);
  void setSyncStatus(const cloudya::SyncStatus &status);

private:
  void selectFolder(int row);
  void scanFolder(bool forSync = false);
  void connectToPeer();
  void syncFolder();
  void resolveConflicts();
  void refreshPeers();
  void updateActions();
  QString profileDirectory_;
  QVector<cloudya::LocalFolderBinding> folders_;
  QUuid folderId_;
  QUuid connectedPeerId_;
  QUuid pendingPeerId_;
  bool busy_ = false;
  bool pendingScan_ = false;
  cloudya::ProfileSecurity security_;
  cloudya::network::TlsPeerTransport transport_;
  cloudya::IndexExchange exchange_;
  QListWidget *folderList_ = nullptr;
  QLabel *folderTitle_ = nullptr;
  QLabel *folderPath_ = nullptr;
  QLabel *folderCount_ = nullptr;
  QLabel *listenPortLabel_ = nullptr;
  QLabel *status_ = nullptr;
  QFrame *statusCard_ = nullptr;
  QLineEdit *endpoint_ = nullptr;
  QComboBox *peerList_ = nullptr;
  QPushButton *connectButton_ = nullptr;
  QPushButton *grantButton_ = nullptr;
  QPushButton *scanButton_ = nullptr;
  QPushButton *syncButton_ = nullptr;
  QPushButton *resolveButton_ = nullptr;
};
