#pragma once

#include "core/types.h"
#include "network/tls_peer_transport.h"
#include "network/device_discovery.h"
#include "security/profile_security.h"
#include "sync/index_exchange.h"

#include <QMainWindow>
#include <QUuid>
#include <QHash>
#include <QElapsedTimer>
#include <QSet>
#include <QTimer>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QFrame;
class QComboBox;

class MainWindow : public QMainWindow {
public:
  explicit MainWindow(QString profileDirectory, quint16 listenPort = 0,
                      QWidget *parent = nullptr, bool discoveryEnabled = true);
  bool addFolder(const QString &path);
  void setSyncStatus(const cloudya::SyncStatus &status);

private:
  void selectFolder(int row);
  void scanFolder(bool forSync = false);
  void connectToPeer();
  void syncFolder();
  void resolveConflicts();
  void tryAutoConnect(const cloudya::PeerEndpoint &endpoint);
  void autoSyncConnectedPeer(const QUuid &peerId);
  void syncAcceptedFolder(const QUuid &peerId);
  void refreshPeers();
  void updateActions();
  QString profileDirectory_;
  QVector<cloudya::LocalFolderBinding> folders_;
  QUuid folderId_;
  QUuid connectedPeerId_;
  QUuid pendingPeerId_;
  QUuid autoConnectingPeer_;
  bool busy_ = false;
  bool pendingScan_ = false;
  bool discoveryEnabled_ = true;
  bool automaticSyncBusy_ = false;
  QUuid automaticSyncPeer_;
  QUuid automaticSyncFolder_;
  QHash<QUuid, cloudya::PeerEndpoint> discoveredPeers_;
  QHash<QUuid, qint64> nextAutoAttemptMs_;
  QElapsedTimer autoAttemptClock_;
  QSet<QUuid> suppressedAutoPeers_;
  cloudya::ProfileSecurity security_;
  cloudya::network::TlsPeerTransport transport_;
  cloudya::network::DeviceDiscovery discovery_;
  cloudya::IndexExchange exchange_;
  QTimer automaticSyncTimer_;
  QTimer autoConnectRetryTimer_;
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
