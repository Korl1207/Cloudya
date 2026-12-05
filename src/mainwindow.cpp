#include "mainwindow.h"
#include "storage/local_index.h"

#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPalette>
#include <QPushButton>
#include <QScrollArea>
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

QString windowStyle(bool dark) {
  const QString background = dark ? "#171717" : "#f3f3f3";
  const QString sidebar = dark ? "#202020" : "#e8e8e8";
  const QString card = dark ? "#282828" : "#ffffff";
  const QString border = dark ? "#414141" : "#d7d7d7";
  const QString text = dark ? "#f2f2f2" : "#242424";
  const QString muted = dark ? "#adadad" : "#686868";
  const QString accent = dark ? "#e0e0e0" : "#383838";
  const QString accentText = dark ? "#202020" : "#ffffff";
  const QString selected = dark ? "#3b3b3b" : "#d9d9d9";
  const QString input = dark ? "#222222" : "#f8f8f8";
  const QString errorBg = dark ? "#323232" : "#eeeeee";
  const QString errorText = dark ? "#c9c9c9" : "#555555";
  const QString successBg = dark ? "#303030" : "#e9e9e9";
  const QString successText = dark ? "#e1e1e1" : "#494949";
  const QString warningBg = dark ? "#353535" : "#e5e5e5";
  const QString warningText = dark ? "#bcbcbc" : "#606060";
  return QStringLiteral(R"QSS(
    QWidget#windowSurface, QWidget#content, QScrollArea#contentScroll { background: %1; }
    QWidget#sidebar { background: %2; border-right: 1px solid %4; }
    QFrame#card, QFrame#statusCard {
      background: %3; border: 1px solid %4; border-radius: 16px;
    }
    QLabel { color: %5; background: transparent; }
    QLabel#brand { font-size: 23px; font-weight: 750; letter-spacing: -0.5px; }
    QLabel#pageTitle { font-size: 25px; font-weight: 750; }
    QLabel#folderTitle { font-size: 21px; font-weight: 700; }
    QLabel#eyebrow { color: %6; font-size: 10px; font-weight: 750; letter-spacing: 1.5px; }
    QLabel#secondary, QLabel#folderPath, QLabel#listenPortLabel, QLabel#securityNote {
      color: %6; font-size: 12px;
    }
    QLabel#syncStatus { font-size: 14px; font-weight: 600; }
    QListWidget#folderList {
      background: transparent; border: none; outline: none; color: %5;
      font-size: 13px;
    }
    QListWidget#folderList::item { border-radius: 10px; padding: 11px 12px; margin: 3px 0; }
    QListWidget#folderList::item:hover { background: %9; }
    QListWidget#folderList::item:selected { background: %9; color: %5; font-weight: 700; }
    QLineEdit#endpointEdit {
      background: %10; color: %5; border: 1px solid %4; border-radius: 9px;
      padding: 10px 12px; selection-background-color: %7;
    }
    QLineEdit#endpointEdit:focus { border: 2px solid %7; padding: 9px 11px; }
    QPushButton {
      background: %10; color: %5; border: 1px solid %4; border-radius: 9px;
      padding: 10px 17px; font-weight: 650; min-height: 18px;
    }
    QPushButton:hover { border-color: %7; }
    QPushButton:pressed { background: %9; }
    QPushButton:disabled { color: %6; opacity: 0.6; }
    QPushButton#addFolderButton, QPushButton#syncButton {
      background: %7; color: %8; border-color: %7;
    }
    QPushButton#addFolderButton:hover, QPushButton#syncButton:hover { background: %9; color: %5; }
    QFrame#statusCard[phase="error"] { background: %11; border-color: %12; }
    QFrame#statusCard[phase="error"] QLabel#syncStatus { color: %12; }
    QFrame#statusCard[phase="complete"] { background: %13; border-color: %14; }
    QFrame#statusCard[phase="complete"] QLabel#syncStatus { color: %14; }
    QFrame#statusCard[phase="conflict"] { background: %15; border-color: %16; }
    QFrame#statusCard[phase="conflict"] QLabel#syncStatus { color: %16; }
  )QSS")
      .arg(background, sidebar, card, border, text, muted, accent, accentText,
           selected, input, errorBg, errorText, successBg, successText,
           warningBg, warningText);
}
} // namespace

MainWindow::MainWindow(QString profileDirectory, quint16 listenPort,
                       QWidget *parent)
    : QMainWindow(parent), profileDirectory_(std::move(profileDirectory)) {
  setWindowTitle(tr("Cloudya"));
  setMinimumSize(860, 590);
  resize(1040, 700);
  auto *central = new QWidget(this);
  central->setObjectName("windowSurface");
  central->setStyleSheet(
      windowStyle(palette().color(QPalette::Window).lightness() < 128));
  auto *columns = new QHBoxLayout(central);
  columns->setContentsMargins(0, 0, 0, 0);
  columns->setSpacing(0);
  auto *sidebar = new QWidget(central);
  sidebar->setObjectName("sidebar");
  sidebar->setFixedWidth(250);
  auto *sideLayout = new QVBoxLayout(sidebar);
  sideLayout->setContentsMargins(20, 28, 20, 22);
  sideLayout->setSpacing(12);
  auto *brand = new QLabel(tr("cloudya"), sidebar);
  brand->setObjectName("brand");
  auto *sideTitle = new QLabel(tr("Folders"), sidebar);
  sideTitle->setObjectName("eyebrow");
  QFont titleFont = sideTitle->font();
  titleFont.setBold(true);
  folderCount_ = new QLabel(tr("0 folders"), sidebar);
  folderCount_->setObjectName("secondary");
  folderList_ = new QListWidget(sidebar);
  folderList_->setObjectName("folderList");
  folderList_->setSpacing(3);
  auto *addButton = new QPushButton(tr("＋  Add folder"), sidebar);
  addButton->setObjectName("addFolderButton");
  sideLayout->addWidget(brand);
  sideLayout->addSpacing(26);
  sideLayout->addWidget(sideTitle);
  sideLayout->addWidget(folderCount_);
  sideLayout->addWidget(folderList_, 1);
  sideLayout->addWidget(addButton);

  auto *scroll = new QScrollArea(central);
  scroll->setObjectName("contentScroll");
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setWidgetResizable(true);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto *detail = new QWidget(scroll);
  detail->setObjectName("content");
  auto *detailLayout = new QVBoxLayout(detail);
  detailLayout->setContentsMargins(36, 30, 36, 30);
  detailLayout->setSpacing(18);
  auto *pageTitle = new QLabel(tr("Workspace"), detail);
  pageTitle->setObjectName("pageTitle");
  auto *pageSubtitle =
      new QLabel(tr("Your folders and devices, all in one place."), detail);
  pageSubtitle->setObjectName("secondary");
  auto *folderCard = new QFrame(detail);
  folderCard->setObjectName("card");
  auto *folderLayout = new QVBoxLayout(folderCard);
  folderLayout->setContentsMargins(24, 21, 24, 22);
  folderLayout->setSpacing(10);
  auto *folderEyebrow = new QLabel(tr("SELECTED FOLDER"), folderCard);
  folderEyebrow->setObjectName("eyebrow");
  folderTitle_ = new QLabel(tr("Select a folder"), folderCard);
  folderTitle_->setObjectName("folderTitle");
  folderPath_ = new QLabel(tr("Choose a folder from the sidebar, or add one."),
                           folderCard);
  folderPath_->setObjectName("folderPath");
  folderPath_->setWordWrap(true);
  scanButton_ = new QPushButton(tr("Scan folder"), folderCard);
  scanButton_->setObjectName("scanButton");
  syncButton_ = new QPushButton(tr("Sync now"), folderCard);
  syncButton_->setObjectName("syncButton");
  auto *folderActions = new QHBoxLayout;
  folderActions->setSpacing(10);
  folderActions->addWidget(scanButton_);
  folderActions->addWidget(syncButton_);
  folderActions->addStretch();
  folderLayout->addWidget(folderEyebrow);
  folderLayout->addWidget(folderTitle_);
  folderLayout->addWidget(folderPath_);
  folderLayout->addSpacing(8);
  folderLayout->addLayout(folderActions);

  auto *peerCard = new QFrame(detail);
  peerCard->setObjectName("card");
  auto *peerLayout = new QVBoxLayout(peerCard);
  peerLayout->setContentsMargins(24, 21, 24, 22);
  peerLayout->setSpacing(11);
  auto *peerTitle = new QLabel(tr("Connect a device"), peerCard);
  peerTitle->setObjectName("folderTitle");
  auto *peerDescription = new QLabel(
      tr("Enter the address shown on another device in your network."),
      peerCard);
  peerDescription->setObjectName("secondary");
  auto *peerEyebrow = new QLabel(tr("LOCAL NETWORK"), peerCard);
  peerEyebrow->setObjectName("eyebrow");
  endpoint_ = new QLineEdit(peerCard);
  endpoint_->setObjectName("endpointEdit");
  endpoint_->setPlaceholderText(tr("192.168.1.10:4242"));
  connectButton_ = new QPushButton(tr("Connect"), peerCard);
  connectButton_->setObjectName("connectButton");
  auto *peerActions = new QHBoxLayout;
  peerActions->setSpacing(10);
  peerActions->addWidget(endpoint_, 1);
  peerActions->addWidget(connectButton_);
  auto *securityNote = new QLabel(tr("TCP connection only. Secure pairing and "
                                     "file transfer are not available yet."),
                                  peerCard);
  securityNote->setObjectName("securityNote");
  securityNote->setWordWrap(true);
  listenPortLabel_ = new QLabel(peerCard);
  listenPortLabel_->setObjectName("listenPortLabel");
  peerLayout->addWidget(peerEyebrow);
  peerLayout->addWidget(peerTitle);
  peerLayout->addWidget(peerDescription);
  peerLayout->addSpacing(4);
  peerLayout->addLayout(peerActions);
  peerLayout->addWidget(listenPortLabel_);
  peerLayout->addWidget(securityNote);

  statusCard_ = new QFrame(detail);
  statusCard_->setObjectName("statusCard");
  statusCard_->setProperty("phase", "idle");
  auto *statusLayout = new QVBoxLayout(statusCard_);
  statusLayout->setContentsMargins(24, 18, 24, 19);
  statusLayout->setSpacing(7);
  auto *statusEyebrow = new QLabel(tr("ACTIVITY"), statusCard_);
  statusEyebrow->setObjectName("eyebrow");
  status_ = new QLabel(statusCard_);
  status_->setObjectName("syncStatus");
  status_->setWordWrap(true);
  status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  statusLayout->addWidget(statusEyebrow);
  statusLayout->addWidget(status_);
  detailLayout->addWidget(pageTitle);
  detailLayout->addWidget(pageSubtitle);
  detailLayout->addSpacing(5);
  detailLayout->addWidget(folderCard);
  detailLayout->addWidget(peerCard);
  detailLayout->addWidget(statusCard_);
  detailLayout->addStretch();
  scroll->setWidget(detail);
  columns->addWidget(sidebar);
  columns->addWidget(scroll, 1);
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
      folderCount_->setText(folders_.size() == 1
                                ? tr("1 folder")
                                : tr("%1 folders").arg(folders_.size()));
      if (!folders_.isEmpty())
        folderList_->setCurrentRow(0);
    }
  }
  updateActions();
  if (!folderId_.isNull())
    scanFolder();
  else if (status_->text().isEmpty())
    setSyncStatus({cloudya::SyncPhase::Idle,
                   {},
                   {},
                   0,
                   0,
                   {},
                   tr("Add a folder to get started.")});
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
  folderCount_->setText(folders_.size() == 1
                            ? tr("1 folder")
                            : tr("%1 folders").arg(folders_.size()));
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
    folderPath_->setText(tr("Choose a folder from the sidebar, or add one."));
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
  const char *phase = "idle";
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
    phase = "conflict";
    break;
  case cloudya::SyncPhase::Error:
    label = tr("Error");
    phase = "error";
    break;
  case cloudya::SyncPhase::Complete:
    label = tr("Complete");
    phase = "complete";
    break;
  }
  if (!status.relativePath.isEmpty())
    label += tr(" — %1").arg(status.relativePath);
  if (!status.errorMessage.isEmpty())
    label += tr(": %1").arg(status.errorMessage);
  status_->setText(label);
  status_->setAccessibleName(label);
  statusCard_->setProperty("phase", phase);
  statusCard_->style()->unpolish(statusCard_);
  statusCard_->style()->polish(statusCard_);
  statusCard_->update();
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
