#include "mainwindow.h"
#include "storage/local_index.h"

#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPalette>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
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
    QLabel#secondary, QLabel#folderPath, QLabel#listenPortLabel, QLabel#securityNote,
    QLabel#identityLabel {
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
    QComboBox#peerList {
      background: %10; color: %5; border: 1px solid %4; border-radius: 9px;
      padding: 9px 12px; min-height: 20px;
    }
    QComboBox#peerList QAbstractItemView {
      background: %3; color: %5; border: 1px solid %4;
      selection-background-color: %9;
    }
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
                       QWidget *parent, bool discoveryEnabled)
    : QMainWindow(parent), profileDirectory_(std::move(profileDirectory)),
      discoveryEnabled_(discoveryEnabled),
      security_(profileDirectory_), transport_(&security_),
      exchange_(profileDirectory_, &security_, &transport_, this) {
  autoAttemptClock_.start();
  setWindowTitle(tr("Cloudya"));
  setMinimumSize(860, 590);
  resize(1080, 850);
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
  resolveButton_ = new QPushButton(tr("Resolve conflicts"), folderCard);
  resolveButton_->setObjectName("resolveConflictsButton");
  auto *folderActions = new QHBoxLayout;
  folderActions->setSpacing(10);
  folderActions->addWidget(scanButton_);
  folderActions->addWidget(syncButton_);
  folderActions->addWidget(resolveButton_);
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
      tr("Confirm certificates on both devices, then enter the peer address."),
      peerCard);
  peerDescription->setObjectName("secondary");
  auto *peerEyebrow = new QLabel(tr("LOCAL NETWORK"), peerCard);
  peerEyebrow->setObjectName("eyebrow");
  endpoint_ = new QLineEdit(peerCard);
  endpoint_->setObjectName("endpointEdit");
  endpoint_->setPlaceholderText(tr("192.168.1.10:4242"));
  connectButton_ = new QPushButton(tr("Connect"), peerCard);
  connectButton_->setObjectName("connectButton");
  peerList_ = new QComboBox(peerCard);
  peerList_->setObjectName("peerList");
  peerList_->setMinimumWidth(210);
  auto *exportButton = new QPushButton(tr("Share my certificate"), peerCard);
  exportButton->setObjectName("exportCertificateButton");
  auto *importButton =
      new QPushButton(tr("Trust device certificate"), peerCard);
  importButton->setObjectName("importCertificateButton");
  grantButton_ = new QPushButton(tr("Allow folder access"), peerCard);
  grantButton_->setObjectName("grantFolderButton");
  auto *certificateActions = new QHBoxLayout;
  certificateActions->setSpacing(10);
  certificateActions->addWidget(exportButton);
  certificateActions->addWidget(importButton);
  certificateActions->addStretch();
  auto *identityLabel = new QLabel(peerCard);
  identityLabel->setObjectName("identityLabel");
  identityLabel->setWordWrap(true);
  identityLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  auto *trustActions = new QHBoxLayout;
  trustActions->setSpacing(10);
  trustActions->addWidget(peerList_, 1);
  trustActions->addWidget(grantButton_);
  auto *peerActions = new QHBoxLayout;
  peerActions->setSpacing(10);
  peerActions->addWidget(endpoint_, 1);
  peerActions->addWidget(connectButton_);
  auto *securityNote =
      new QLabel(tr("TLS protects this connection. Folder indexes are exchanged "
                    "after an invitation is accepted."), peerCard);
  securityNote->setObjectName("securityNote");
  securityNote->setWordWrap(true);
  listenPortLabel_ = new QLabel(peerCard);
  listenPortLabel_->setObjectName("listenPortLabel");
  peerLayout->addWidget(peerEyebrow);
  peerLayout->addWidget(peerTitle);
  peerLayout->addWidget(peerDescription);
  peerLayout->addWidget(identityLabel);
  peerLayout->addLayout(certificateActions);
  peerLayout->addLayout(trustActions);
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
  connect(syncButton_, &QPushButton::clicked, this, &MainWindow::syncFolder);
  connect(resolveButton_, &QPushButton::clicked, this, &MainWindow::resolveConflicts);
  connect(&exchange_, &cloudya::IndexExchange::statusChanged, this,
          [this](const cloudya::SyncStatus &status) {
            setSyncStatus(status);
          });
  connect(&exchange_, &cloudya::IndexExchange::exchangeEnded, this,
          [this](const QUuid &peer, const QUuid &folder) {
            if (peer == automaticSyncPeer_ && folder == automaticSyncFolder_)
              automaticSyncBusy_ = false;
          });
  connect(&exchange_, &cloudya::IndexExchange::invitationReceived, this,
          [this](const QUuid &peer, const QUuid &folder, const QString &name) {
            if (QMessageBox::question(this, tr("Folder invitation"),
                  tr("Device %1 offers folder %2. Choose an empty local folder?")
                    .arg(peer.toString(QUuid::WithoutBraces), name)) !=
                QMessageBox::Yes) {
              exchange_.reject(folder, peer, tr("Invitation declined"));
              return;
            }
            const auto root = QFileDialog::getExistingDirectory(
                this, tr("Choose empty folder for %1").arg(name));
            if (root.isEmpty()) {
              exchange_.reject(folder, peer, tr("No folder selected"));
              return;
            }
            const auto result = exchange_.accept(folder, peer, root);
            if (!result.ok()) {
              setSyncStatus({cloudya::SyncPhase::Error, folder, {}, 0, 0,
                             result.code, result.message});
              return;
            }
            folders_.append({folder, QFileInfo(root).canonicalFilePath(), {peer}});
            auto *item = new QListWidgetItem(QFileInfo(root).fileName(), folderList_);
            item->setToolTip(root);
            folderCount_->setText(tr("%1 folders").arg(folders_.size()));
            folderList_->setCurrentRow(folders_.size() - 1);
            setSyncStatus({cloudya::SyncPhase::Syncing, folder, {}, 0, 0, {},
                           tr("Exchanging folder indexes…")});
          });
  connect(&exchange_, &cloudya::IndexExchange::exchangeStarted, this,
          [this](const QUuid &peer, const QUuid &folder) {
            if (!discoveredPeers_.contains(peer)) return;
            automaticSyncPeer_ = peer;
            automaticSyncFolder_ = folder;
            automaticSyncBusy_ = true;
          });
  connect(connectButton_, &QPushButton::clicked, this,
          &MainWindow::connectToPeer);
  connect(endpoint_, &QLineEdit::returnPressed, this,
          &MainWindow::connectToPeer);
  connect(peerList_, &QComboBox::currentIndexChanged, this, [this] {
    const QUuid peer(peerList_->currentData().toString());
    if (discoveredPeers_.contains(peer)) {
      const auto endpoint = discoveredPeers_.value(peer);
      endpoint_->setText(endpoint.address.toString() + ":" + QString::number(endpoint.port));
    }
  });
  connect(&discovery_, &cloudya::network::DeviceDiscovery::peerFound, this,
          [this](const cloudya::PeerEndpoint &endpoint) {
            discoveredPeers_.insert(endpoint.deviceId, endpoint);
            refreshPeers();
            tryAutoConnect(endpoint);
          });
  connect(&discovery_, &cloudya::network::DeviceDiscovery::peerLost, this,
          [this](const QUuid &peer) {
            const auto previous = discoveredPeers_.value(peer);
            discoveredPeers_.remove(peer);
            nextAutoAttemptMs_.remove(peer);
            suppressedAutoPeers_.remove(peer);
            if (QUuid(peerList_->currentData().toString()) == peer &&
                endpoint_->text() == previous.address.toString() + ":" +
                                         QString::number(previous.port))
              endpoint_->clear();
            refreshPeers();
          });
  connect(&discovery_, &cloudya::network::DeviceDiscovery::discoveryError, this,
          [this](const QString &message) {
            listenPortLabel_->setText(tr("LAN discovery warning: %1").arg(message));
          });
  automaticSyncTimer_.setInterval(30000);
  connect(&automaticSyncTimer_, &QTimer::timeout, this, [this] {
    if (!automaticSyncPeer_.isNull() && !automaticSyncBusy_ &&
        automaticSyncPeer_ == connectedPeerId_)
      syncAcceptedFolder(automaticSyncPeer_);
  });
  autoConnectRetryTimer_.setInterval(2000);
  connect(&autoConnectRetryTimer_, &QTimer::timeout, this, [this] {
    const auto peers = discovery_.peers();
    for (auto it = peers.cbegin(); it != peers.cend(); ++it)
      tryAutoConnect(it.value());
  });
  connect(&transport_, &cloudya::network::TlsPeerTransport::peerAuthenticated,
          this, [this](const QUuid &id) {
            connectedPeerId_ = id;
            pendingPeerId_ = {};
            autoConnectingPeer_ = {};
            updateActions();
            setSyncStatus({cloudya::SyncPhase::Pairing,
                           folderId_,
                           {},
                           0,
                           0,
                           {},
                           tr("Securely connected to trusted device.")});
          });
  connect(&transport_, &cloudya::network::TlsPeerTransport::peerConnectionInitiated,
          this, [this](const QUuid &id) {
            if (discoveredPeers_.contains(id)) {
              autoSyncConnectedPeer(id);
            }
          });
  connect(&transport_, &cloudya::network::TlsPeerTransport::peerDisconnected,
          this, [this](const QUuid &id, const QString &reason) {
            if (id != connectedPeerId_)
              return;
            connectedPeerId_ = {};
            if (id == automaticSyncPeer_) {
              automaticSyncPeer_ = {};
              automaticSyncFolder_ = {};
              automaticSyncBusy_ = false;
              automaticSyncTimer_.stop();
            }
            if (id == autoConnectingPeer_) autoConnectingPeer_ = {};
            updateActions();
            setSyncStatus(
                {cloudya::SyncPhase::Error, folderId_, {}, 0, 0, {}, reason});
          });
  connect(&transport_, &cloudya::network::TlsPeerTransport::connectionFailed,
          this, [this](const QUuid &id, const QString &reason) {
            if (id != pendingPeerId_)
              return;
            pendingPeerId_ = {};
            if (id == autoConnectingPeer_) autoConnectingPeer_ = {};
            updateActions();
            setSyncStatus(
                {cloudya::SyncPhase::Error, folderId_, {}, 0, 0, {}, reason});
          });
  connect(&transport_, &cloudya::network::TlsPeerTransport::accessDenied, this,
          [this](const QUuid &peer, const QUuid &folder) {
            if (peer == automaticSyncPeer_ && folder == automaticSyncFolder_)
              automaticSyncBusy_ = false;
            setSyncStatus({cloudya::SyncPhase::Error,
                           folder,
                           {},
                           0,
                           0,
                           "ACCESS_DENIED",
                           tr("Device has no access to this folder.")});
          });
  connect(exportButton, &QPushButton::clicked, this, [this] {
    const auto path = QFileDialog::getSaveFileName(
        this, tr("Share public certificate"), {}, tr("Certificates (*.pem)"));
    if (path.isEmpty())
      return;
    const auto result = security_.exportPublicCertificate(path);
    if (!result.ok())
      setSyncStatus({cloudya::SyncPhase::Error,
                     folderId_,
                     {},
                     0,
                     0,
                     result.code,
                     result.message});
  });
  connect(importButton, &QPushButton::clicked, this, [this] {
    const auto path = QFileDialog::getOpenFileName(
        this, tr("Trust device certificate"), {}, tr("Certificates (*.pem)"));
    if (path.isEmpty())
      return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
      setSyncStatus({cloudya::SyncPhase::Error,
                     folderId_,
                     {},
                     0,
                     0,
                     "CERTIFICATE",
                     file.errorString()});
      return;
    }
    const QByteArray pem = file.readAll();
    const QSslCertificate cert(pem, QSsl::Pem);
    const auto id = cloudya::ProfileSecurity::certificateDeviceId(cert);
    if (!id.ok()) {
      setSyncStatus({cloudya::SyncPhase::Error,
                     folderId_,
                     {},
                     0,
                     0,
                     id.result.code,
                     id.result.message});
      return;
    }
    const auto fingerprint =
        cloudya::ProfileSecurity::certificateFingerprint(cert);
    if (QMessageBox::question(
            this, tr("Confirm device fingerprint"),
            tr("Device: %1\nSHA-256: %2\n\nCompare this fingerprint "
               "with the one shown on the other device. Trust it?")
                .arg(id.value->toString(QUuid::WithoutBraces), fingerprint)) !=
        QMessageBox::Yes)
      return;
    auto result = security_.trustCertificate(pem, fingerprint);
    bool replaced = false;
    if (result.code == "CERTIFICATE_CHANGED" &&
        QMessageBox::warning(
            this, tr("Replace trusted certificate"),
            tr("This device's certificate has changed. Replace the old trust "
               "record? "
               "Folder access will be removed and must be granted again."),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No) == QMessageBox::Yes) {
      result = security_.trustCertificate(pem, fingerprint, true);
      replaced = result.ok();
    }
    if (!result.ok()) {
      setSyncStatus({cloudya::SyncPhase::Error,
                     folderId_,
                     {},
                     0,
                     0,
                     result.code,
                     result.message});
      return;
    }
    if (replaced)
      transport_.disconnectFrom(*id.value);
    transport_.refreshTrust();
    refreshPeers();
  });
  connect(grantButton_, &QPushButton::clicked, this, [this] {
    const QUuid peer(peerList_->currentData().toString());
    const auto result = security_.grantFolder(folderId_, peer);
    setSyncStatus(
        {result.ok() ? cloudya::SyncPhase::Complete : cloudya::SyncPhase::Error,
         folderId_,
         {},
         0,
         0,
         result.code,
         result.ok() ? tr("Folder access granted to selected device.")
                     : result.message});
  });

  const auto securityResult = security_.open();
  identityLabel->setText(
      securityResult.ok()
          ? tr("This device: %1\nSHA-256: %2")
                .arg(security_.deviceId().toString(QUuid::WithoutBraces),
                     security_.fingerprint())
          : tr("Identity error: %1").arg(securityResult.message));
  if (securityResult.ok())
    refreshPeers();
  const auto listening =
      securityResult.ok() ? transport_.listen(listenPort) : securityResult;
  if (!listening.ok()) {
    listenPortLabel_->setText(tr("Cannot listen for connections: %1").arg(listening.message));
  } else if (discoveryEnabled_) {
    const auto discoveryResult = discovery_.start(security_.deviceId(), transport_.listeningPort());
    listenPortLabel_->setText(discoveryResult.ok()
        ? tr("LAN discovery on UDP 4243 · listening on TCP %1").arg(transport_.listeningPort())
        : tr("LAN discovery unavailable: %1 · listening on TCP %2")
              .arg(discoveryResult.message)
              .arg(transport_.listeningPort()));
    if (discoveryResult.ok()) {
      automaticSyncTimer_.start();
      autoConnectRetryTimer_.start();
    }
  } else {
    listenPortLabel_->setText(tr("LAN discovery disabled · listening on TCP %1")
                                  .arg(transport_.listeningPort()));
  }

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
  resolveButton_->setEnabled(!folderId_.isNull() && !busy_);
  const bool selectedPeer =
      !QUuid(peerList_->currentData().toString()).isNull();
  grantButton_->setEnabled(!folderId_.isNull() && selectedPeer);
  connectButton_->setText(!connectedPeerId_.isNull() ? tr("Disconnect")
                          : pendingPeerId_.isNull()  ? tr("Connect")
                                                     : tr("Connecting…"));
  connectButton_->setEnabled(pendingPeerId_.isNull() && selectedPeer);
}

void MainWindow::refreshPeers() {
  const QSignalBlocker blocker(peerList_);
  const auto currentPeer = peerList_->currentData().toString();
  peerList_->clear();
  const auto peers = security_.trustedPeers();
  if (!peers.ok())
    return;
  if (peers.value->isEmpty())
    peerList_->addItem(tr("No trusted devices"));
  for (const auto &peer : *peers.value) {
    QString label = peer.deviceId.toString(QUuid::WithoutBraces).left(8) +
                    "  ·  " + peer.fingerprint.left(12);
    if (discoveredPeers_.contains(peer.deviceId)) {
      const auto endpoint = discoveredPeers_.value(peer.deviceId);
      label += tr("  ·  online at %1:%2").arg(endpoint.address.toString()).arg(endpoint.port);
    }
    peerList_->addItem(label, peer.deviceId.toString(QUuid::WithoutBraces));
    if (currentPeer == peer.deviceId.toString(QUuid::WithoutBraces))
      peerList_->setCurrentIndex(peerList_->count() - 1);
  }
  const QUuid selected(peerList_->currentData().toString());
  if (discoveredPeers_.contains(selected)) {
    const auto endpoint = discoveredPeers_.value(selected);
    endpoint_->setText(endpoint.address.toString() + ":" + QString::number(endpoint.port));
  }
  updateActions();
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
  if (status.phase == cloudya::SyncPhase::Syncing && status.bytesTotal > 0)
    label += tr(" (%1/%2 bytes, %3%)")
                 .arg(status.bytesDone)
                 .arg(status.bytesTotal)
                 .arg(int(double(status.bytesDone) * 100.0 /
                          double(status.bytesTotal)));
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
  if (!connectedPeerId_.isNull()) {
    const auto old = connectedPeerId_;
    suppressedAutoPeers_.insert(old);
    connectedPeerId_ = {};
    automaticSyncPeer_ = {};
    automaticSyncFolder_ = {};
    automaticSyncBusy_ = false;
    automaticSyncTimer_.stop();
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
  const QUuid peer(peerList_->currentData().toString());
  const auto result = transport_.connectTo({peer, address, port});
  if (!result.ok()) {
    setSyncStatus(
        {cloudya::SyncPhase::Error, folderId_, {}, 0, 0, {}, result.message});
    return;
  }
  pendingPeerId_ = peer;
  updateActions();
  setSyncStatus(
      {cloudya::SyncPhase::Connecting, folderId_, {}, 0, 0, {}, value});
}

void MainWindow::syncFolder() {
  if (folderId_.isNull() || connectedPeerId_.isNull()) {
    setSyncStatus({cloudya::SyncPhase::Error, folderId_, {}, 0, 0,
                   "NOT_CONNECTED", tr("Connect to a trusted device first.")});
    return;
  }
  const auto result = exchange_.isAccepted(folderId_, connectedPeerId_)
      ? exchange_.start(folderId_, connectedPeerId_)
      : exchange_.invite(folderId_, connectedPeerId_);
  if (!result.ok())
    setSyncStatus({cloudya::SyncPhase::Error, folderId_, {}, 0, 0,
                   result.code, result.message});
}

void MainWindow::tryAutoConnect(const cloudya::PeerEndpoint &endpoint) {
  if (endpoint.deviceId.isNull() || suppressedAutoPeers_.contains(endpoint.deviceId) ||
      !connectedPeerId_.isNull() || !pendingPeerId_.isNull() ||
      security_.deviceId().toString(QUuid::WithoutBraces) >=
          endpoint.deviceId.toString(QUuid::WithoutBraces)) return;
  const auto now = autoAttemptClock_.elapsed();
  if (nextAutoAttemptMs_.value(endpoint.deviceId, 0) > now) return;
  const auto trusted = security_.trustedPeers();
  if (!trusted.ok()) return;
  bool isTrusted = false;
  for (const auto &peer : *trusted.value)
    if (peer.deviceId == endpoint.deviceId) isTrusted = true;
  if (!isTrusted) return;
  bool hasAcceptedFolder = false;
  for (const auto &folder : folders_)
    if (exchange_.isAccepted(folder.folderId, endpoint.deviceId) &&
        security_.hasFolderAccess(folder.folderId, endpoint.deviceId))
      hasAcceptedFolder = true;
  if (!hasAcceptedFolder) return;
  nextAutoAttemptMs_.insert(endpoint.deviceId, now + 8000);
  const auto result = transport_.connectTo(endpoint);
  if (!result.ok()) return;
  pendingPeerId_ = endpoint.deviceId;
  autoConnectingPeer_ = endpoint.deviceId;
  updateActions();
  setSyncStatus({cloudya::SyncPhase::Connecting, folderId_, {}, 0, 0, {},
                 tr("Connecting to trusted device at %1:%2")
                     .arg(endpoint.address.toString()).arg(endpoint.port)});
}

void MainWindow::autoSyncConnectedPeer(const QUuid &peerId) {
  automaticSyncPeer_ = peerId;
  automaticSyncFolder_ = {};
  automaticSyncBusy_ = false;
  for (const auto &folder : folders_) {
    if (exchange_.isAccepted(folder.folderId, peerId) &&
        security_.hasFolderAccess(folder.folderId, peerId)) {
      automaticSyncFolder_ = folder.folderId;
      break;
    }
  }
  if (automaticSyncFolder_.isNull()) return;
  syncAcceptedFolder(peerId);
}

void MainWindow::syncAcceptedFolder(const QUuid &peerId) {
  if (peerId.isNull() || peerId != connectedPeerId_ ||
      automaticSyncBusy_ || automaticSyncFolder_.isNull()) return;
  automaticSyncBusy_ = true;
  const auto result = exchange_.start(automaticSyncFolder_, peerId);
  if (!result.ok()) {
    automaticSyncBusy_ = false;
    setSyncStatus({cloudya::SyncPhase::Error, automaticSyncFolder_, {}, 0, 0,
                   result.code, result.message});
  }
}

void MainWindow::resolveConflicts() {
  cloudya::LocalIndex index(profileDirectory_);
  auto result = index.open();
  if (!result.ok()) {
    setSyncStatus({cloudya::SyncPhase::Error, folderId_, {}, 0, 0,
                   result.code, result.message});
    return;
  }
  const auto entries = index.versions(folderId_);
  if (!entries.ok()) {
    setSyncStatus({cloudya::SyncPhase::Error, folderId_, {}, 0, 0,
                   entries.result.code, entries.result.message});
    return;
  }
  QHash<QString, QVector<cloudya::FileVersion>> paths;
  for (const auto &version : *entries.value) paths[version.relativePath].append(version);
  QStringList conflicts;
  for (auto it = paths.cbegin(); it != paths.cend(); ++it) {
    QSet<QByteArray> hashes;
    for (const auto &version : it.value()) hashes.insert(version.sha256);
    if (hashes.size() > 1) conflicts.append(it.key());
  }
  conflicts.sort();
  if (conflicts.isEmpty()) {
    setSyncStatus({cloudya::SyncPhase::Complete, folderId_, {}, 0, 0, {},
                   tr("No conflicts in this folder.")});
    return;
  }
  bool accepted = false;
  const auto path = QInputDialog::getItem(this, tr("Resolve conflict"),
      tr("Choose a file"), conflicts, 0, false, &accepted);
  if (!accepted || path.isEmpty()) return;
  QStringList labels;
  const auto versions = paths.value(path);
  for (const auto &version : versions)
    labels.append(version.versionId.toString(QUuid::WithoutBraces) + "  SHA-256 " +
                  QString::fromLatin1(version.sha256.toHex()) + "\n" +
                  index.contentPath(version));
  const auto label = QInputDialog::getItem(this, tr("Choose final version"),
      tr("Both copies remain available at these paths. Choose the content to keep:"),
      labels, 0, false, &accepted);
  if (!accepted || label.isEmpty()) return;
  const int selected = labels.indexOf(label);
  if (selected < 0) return;
  result = exchange_.resolveConflict(folderId_, path, versions.at(selected).versionId);
  if (!result.ok()) setSyncStatus({cloudya::SyncPhase::Error, folderId_, path,
                                   0, 0, result.code, result.message});
}
