#include "mainwindow.h"
#include "storage/local_index.h"

#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QtConcurrent>

namespace {
struct ScanOutcome {
  cloudya::OperationResult error;
  cloudya::ScanReport report;
  int fileCount = 0;
};
} // namespace

MainWindow::MainWindow(QString profileDirectory, quint16 listenPort,
                       QWidget *parent)
    : QMainWindow(parent), profileDirectory_(std::move(profileDirectory)) {
  setWindowTitle(tr("Cloudya"));
  setMinimumSize(820, 560);
  auto *central = new QWidget(this);
  auto *columns = new QHBoxLayout(central);
  auto *sidebar = new QWidget(central);
  sidebar->setMinimumWidth(210);
  sidebar->setMaximumWidth(290);
  auto *sideLayout = new QVBoxLayout(sidebar);
  auto *sideTitle = new QLabel(tr("Folders"), sidebar);
  QFont titleFont = sideTitle->font();
  titleFont.setBold(true);
  sideTitle->setFont(titleFont);
  folderList_ = new QListWidget(sidebar);
  folderList_->setObjectName("folderList");
  auto *addButton = new QPushButton(tr("+ Add folder"), sidebar);
  addButton->setObjectName("addFolderButton");
  sideLayout->addWidget(sideTitle);
  sideLayout->addWidget(folderList_, 1);
  sideLayout->addWidget(addButton);

  auto *detail = new QWidget(central);
  auto *detailLayout = new QVBoxLayout(detail);
  folderTitle_ = new QLabel(tr("Select a folder"), detail);
  folderTitle_->setObjectName("folderTitle");
  folderTitle_->setFont(titleFont);
  folderPath_ = new QLabel(detail);
  folderPath_->setObjectName("folderPath");
  folderPath_->setWordWrap(true);
  scanButton_ = new QPushButton(tr("Scan folder"), detail);
  scanButton_->setObjectName("scanButton");
  syncButton_ = new QPushButton(tr("Sync now"), detail);
  syncButton_->setObjectName("syncButton");
  auto *folderActions = new QHBoxLayout;
  folderActions->addWidget(scanButton_);
  folderActions->addWidget(syncButton_);
  folderActions->addStretch();
  endpoint_ = new QLineEdit(detail);
  endpoint_->setObjectName("endpointEdit");
  endpoint_->setPlaceholderText(tr("192.168.1.10:4242"));
  connectButton_ = new QPushButton(tr("Connect"), detail);
  connectButton_->setObjectName("connectButton");
  auto *peerActions = new QHBoxLayout;
  peerActions->addWidget(endpoint_, 1);
  peerActions->addWidget(connectButton_);
  auto *securityNote = new QLabel(tr("TCP connection only. Secure pairing and "
                                     "file transfer are not available yet."),
                                  detail);
  securityNote->setWordWrap(true);
  listenPortLabel_ = new QLabel(detail);
  listenPortLabel_->setObjectName("listenPortLabel");
  status_ = new QLabel(detail);
  status_->setObjectName("syncStatus");
  status_->setWordWrap(true);
  status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  detailLayout->addWidget(folderTitle_);
  detailLayout->addWidget(folderPath_);
  detailLayout->addLayout(folderActions);
  detailLayout->addSpacing(20);
  detailLayout->addWidget(new QLabel(tr("Device address (IPv4:port)"), detail));
  detailLayout->addLayout(peerActions);
  detailLayout->addWidget(listenPortLabel_);
  detailLayout->addWidget(securityNote);
  detailLayout->addSpacing(20);
  detailLayout->addWidget(status_);
  detailLayout->addStretch();
  columns->addWidget(sidebar);
  columns->addWidget(detail, 1);
  setCentralWidget(central);

  connect(addButton, &QPushButton::clicked, this, [this] {
    const auto path = QFileDialog::getExistingDirectory(this, tr("Add folder"));
    if (!path.isEmpty())
      addFolder(path);
  });
  connect(folderList_, &QListWidget::currentRowChanged, this,
          &MainWindow::selectFolder);
  connect(scanButton_, &QPushButton::clicked, this, [this] { scanFolder(); });
  connect(syncButton_, &QPushButton::clicked, this,
          [this] { scanFolder(true); });
  connect(connectButton_, &QPushButton::clicked, this,
          &MainWindow::connectToPeer);
  connect(endpoint_, &QLineEdit::returnPressed, this,
          &MainWindow::connectToPeer);
  connect(&transport_, &cloudya::network::TcpTransport::sessionConnected, this,
          [this](const QUuid &id) {
            if (id == sessionId_)
              setSyncStatus(
                  {cloudya::SyncPhase::Pairing,
                   folderId_,
                   {},
                   0,
                   0,
                   {},
                   tr("TCP connected. Secure pairing is not available yet.")});
          });
  connect(
      &transport_, &cloudya::network::TcpTransport::sessionClosed, this,
      [this](const QUuid &id, const cloudya::network::TransportError &error) {
        if (id != sessionId_)
          return;
        sessionId_ = {};
        updateActions();
        setSyncStatus({cloudya::SyncPhase::Error,
                       folderId_,
                       {},
                       0,
                       0,
                       {},
                       error.message});
      });

  const auto listening = transport_.listen(QHostAddress::AnyIPv4, listenPort);
  listenPortLabel_->setText(
      listening.ok()
          ? tr("This device listens on TCP port %1")
                .arg(transport_.listeningPort())
          : tr("Cannot listen for connections: %1").arg(listening.message));

  cloudya::LocalIndex index(profileDirectory_);
  const auto opened = index.open();
  if (!opened.ok()) {
    setSyncStatus(
        {cloudya::SyncPhase::Error, {}, {}, 0, 0, opened.code, opened.message});
  } else {
    const auto saved = index.folders();
    if (!saved.ok()) {
      setSyncStatus({cloudya::SyncPhase::Error,
                     {},
                     {},
                     0,
                     0,
                     saved.result.code,
                     saved.result.message});
    } else {
      for (const auto &folder : *saved.value) {
        folders_.append({folder.folderId, folder.absoluteRoot, {}});
        auto *item = new QListWidgetItem(
            QFileInfo(folder.absoluteRoot).fileName(), folderList_);
        item->setToolTip(folder.absoluteRoot);
      }
      if (!folders_.isEmpty())
        folderList_->setCurrentRow(0);
    }
  }
  updateActions();
  if (!folderId_.isNull())
    scanFolder();
}

bool MainWindow::addFolder(const QString &path) {
  const auto canonical = QFileInfo(path).canonicalFilePath();
  for (int row = 0; row < folders_.size(); ++row) {
    if (folders_[row].absoluteRoot == canonical) {
      folderList_->setCurrentRow(row);
      return true;
    }
  }
  cloudya::LocalIndex index(profileDirectory_);
  auto result = index.open();
  const auto id = QUuid::createUuid();
  if (result.ok())
    result = index.bindFolder(id, path);
  if (!result.ok()) {
    setSyncStatus(
        {cloudya::SyncPhase::Error, {}, {}, 0, 0, result.code, result.message});
    return false;
  }
  folders_.append({id, canonical, {}});
  auto *item =
      new QListWidgetItem(QFileInfo(canonical).fileName(), folderList_);
  item->setToolTip(canonical);
  folderList_->setCurrentRow(folders_.size() - 1);
  scanFolder();
  return true;
}

void MainWindow::selectFolder(int row) {
  if (row < 0 || row >= folders_.size()) {
    folderId_ = {};
    folderTitle_->setText(tr("Select a folder"));
    folderPath_->clear();
  } else {
    const auto &folder = folders_[row];
    folderId_ = folder.folderId;
    folderTitle_->setText(QFileInfo(folder.absoluteRoot).fileName());
    folderPath_->setText(folder.absoluteRoot);
    setSyncStatus({cloudya::SyncPhase::Idle, folderId_});
  }
  updateActions();
}

void MainWindow::updateActions() {
  scanButton_->setEnabled(!folderId_.isNull() && !busy_);
  syncButton_->setEnabled(!folderId_.isNull() && !busy_);
  connectButton_->setText(sessionId_.isNull() ? tr("Connect")
                                              : tr("Disconnect"));
}

void MainWindow::setSyncStatus(const cloudya::SyncStatus &status) {
  QString label;
  switch (status.phase) {
  case cloudya::SyncPhase::Idle:
    label = tr("Ready");
    break;
  case cloudya::SyncPhase::Connecting:
    label = tr("Connecting");
    break;
  case cloudya::SyncPhase::Pairing:
    label = tr("Pairing");
    break;
  case cloudya::SyncPhase::Syncing:
    label = tr("Syncing");
    break;
  case cloudya::SyncPhase::Conflict:
    label = tr("Conflict");
    break;
  case cloudya::SyncPhase::Error:
    label = tr("Error");
    break;
  case cloudya::SyncPhase::Complete:
    label = tr("Complete");
    break;
  }
  if (!status.relativePath.isEmpty())
    label += tr(" — %1").arg(status.relativePath);
  if (!status.errorMessage.isEmpty())
    label += tr(": %1").arg(status.errorMessage);
  status_->setText(label);
  status_->setAccessibleName(label);
}

void MainWindow::scanFolder(bool forSync) {
  if (folderId_.isNull())
    return;
  if (busy_) {
    pendingScan_ = true;
    return;
  }
  busy_ = true;
  updateActions();
  const auto folder = folderId_;
  setSyncStatus(
      {cloudya::SyncPhase::Syncing,
       folder,
       {},
       0,
       0,
       {},
       forSync ? tr("Preparing local index…") : tr("Scanning folder…")});
  auto *watcher = new QFutureWatcher<ScanOutcome>(this);
  connect(
      watcher, &QFutureWatcher<ScanOutcome>::finished, this,
      [this, watcher, folder, forSync] {
        const auto outcome = watcher->result();
        busy_ = false;
        updateActions();
        watcher->deleteLater();
        if (pendingScan_) {
          pendingScan_ = false;
          QTimer::singleShot(0, this, [this] { scanFolder(); });
        }
        if (folder != folderId_)
          return;
        if (!outcome.error.ok()) {
          setSyncStatus({cloudya::SyncPhase::Error,
                         folder,
                         {},
                         0,
                         0,
                         outcome.error.code,
                         outcome.error.message});
          return;
        }
        if (!outcome.report.issues.isEmpty()) {
          QStringList details;
          for (const auto &issue : outcome.report.issues)
            details << issue.relativePath + ": " + issue.message;
          setSyncStatus({cloudya::SyncPhase::Error,
                         folder,
                         {},
                         0,
                         0,
                         {},
                         details.join('\n')});
          return;
        }
        const auto message =
            forSync
                ? tr("Local index ready (%1 files). Secure file transfer is "
                     "not available yet.")
                      .arg(outcome.fileCount)
                : tr("Scan complete: %1 changed").arg(outcome.report.changed);
        setSyncStatus(
            {forSync ? cloudya::SyncPhase::Error : cloudya::SyncPhase::Complete,
             folder,
             {},
             0,
             0,
             {},
             message});
      });
  const auto profile = profileDirectory_;
  watcher->setFuture(QtConcurrent::run([profile, folder, forSync] {
    cloudya::LocalIndex index(profile);
    const auto opened = index.open();
    if (!opened.ok())
      return ScanOutcome{opened, {}, 0};
    if (forSync) {
      const auto prepared = index.prepareForSync(folder);
      if (!prepared.ok())
        return ScanOutcome{prepared.result, {}, 0};
      return ScanOutcome{
          {}, prepared.value->scan, int(prepared.value->entries.size())};
    }
    const auto scanned = index.scan(folder);
    return ScanOutcome{scanned.result,
                       scanned.value.value_or(cloudya::ScanReport{}), 0};
  }));
}

void MainWindow::connectToPeer() {
  if (!sessionId_.isNull()) {
    const auto old = sessionId_;
    sessionId_ = {};
    transport_.disconnectFrom(old);
    updateActions();
    setSyncStatus({cloudya::SyncPhase::Idle, folderId_});
    return;
  }
  const auto value = endpoint_->text().trimmed();
  const auto separator = value.lastIndexOf(':');
  QHostAddress address;
  bool validPort = false;
  const auto port = value.mid(separator + 1).toUShort(&validPort);
  if (separator <= 0 || !address.setAddress(value.left(separator)) ||
      address.protocol() != QAbstractSocket::IPv4Protocol || !validPort ||
      port == 0) {
    setSyncStatus({cloudya::SyncPhase::Error,
                   folderId_,
                   {},
                   0,
                   0,
                   "INVALID_ENDPOINT",
                   tr("Enter an IPv4 address and a port from 1 to 65535, for "
                      "example 192.168.1.10:4242.")});
    return;
  }
  const auto result = transport_.connectTo(address, port);
  if (!result.ok()) {
    setSyncStatus({cloudya::SyncPhase::Error,
                   folderId_,
                   {},
                   0,
                   0,
                   {},
                   result.error.message});
    return;
  }
  sessionId_ = result.sessionId;
  updateActions();
  setSyncStatus(
      {cloudya::SyncPhase::Connecting, folderId_, {}, 0, 0, {}, value});
}
