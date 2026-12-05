#pragma once

#include "core/types.h"
#include "network/tcp_transport.h"

#include <QMainWindow>
#include <QUuid>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QFrame;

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
  void updateActions();
  QString profileDirectory_;
  QVector<cloudya::LocalFolderBinding> folders_;
  QUuid folderId_;
  QUuid sessionId_;
  bool busy_ = false;
  bool pendingScan_ = false;
  cloudya::network::TcpTransport transport_;
  QListWidget *folderList_ = nullptr;
  QLabel *folderTitle_ = nullptr;
  QLabel *folderPath_ = nullptr;
  QLabel *folderCount_ = nullptr;
  QLabel *listenPortLabel_ = nullptr;
  QLabel *status_ = nullptr;
  QFrame *statusCard_ = nullptr;
  QLineEdit *endpoint_ = nullptr;
  QPushButton *connectButton_ = nullptr;
  QPushButton *scanButton_ = nullptr;
  QPushButton *syncButton_ = nullptr;
};
