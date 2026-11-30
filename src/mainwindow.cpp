#include "mainwindow.h"
#include "storage/local_index.h"

#include <QFileDialog>
#include <QFutureWatcher>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>
#include <QtConcurrent>

namespace {
struct ScanOutcome {
    cloudya::OperationResult error;
    cloudya::ScanReport report;
};
}

MainWindow::MainWindow(QString profileDirectory, QWidget* parent)
    : QMainWindow(parent), profileDirectory_(std::move(profileDirectory)) {
  setMinimumSize(800,600);
  auto *panel = new QWidget(this);
  auto *layout = new QVBoxLayout(panel);
  auto *rootLabel = new QLabel(tr("No shared folder selected"), panel);
  auto *choose = new QPushButton(tr("Choose shared folder"), panel);
  scanButton_ = new QPushButton(tr("Scan folder"), panel);
  status_ = new QLabel(panel);
  status_->setWordWrap(true);
  layout->addWidget(rootLabel);
  layout->addWidget(choose);
  layout->addWidget(scanButton_);
  layout->addWidget(status_);
  layout->addStretch();
  setCentralWidget(panel);

  cloudya::LocalIndex index(profileDirectory_);
  const auto opened = index.open();
  if (!opened.ok()) status_->setText(opened.message);
  else {
      const auto folders = index.folders();
      if (!folders.ok()) status_->setText(folders.result.message);
      else if (!folders.value->isEmpty()) {
          folderId_ = folders.value->first().folderId;
          root_ = folders.value->first().absoluteRoot;
          rootLabel->setText(root_);
      }
  }
  scanButton_->setEnabled(!folderId_.isNull());
  connect(choose, &QPushButton::clicked, this, [this, rootLabel] {
      const auto selected = QFileDialog::getExistingDirectory(this, tr("Shared folder"), root_);
      if (selected.isEmpty()) return;
      cloudya::LocalIndex index(profileDirectory_);
      auto result = index.open();
      if (!result.ok()) { status_->setText(result.message); return; }
      const auto id = root_ == selected && !folderId_.isNull() ? folderId_ : QUuid::createUuid();
      result = index.bindFolder(id, selected);
      if (!result.ok()) { status_->setText(result.message); return; }
      folderId_ = id;
      root_ = selected;
      rootLabel->setText(root_);
      scanButton_->setEnabled(true);
      scanFolder();
  });
  connect(scanButton_, &QPushButton::clicked, this, &MainWindow::scanFolder);
  if (!folderId_.isNull()) scanFolder();
}

void MainWindow::scanFolder() {
    scanButton_->setEnabled(false);
    status_->setText(tr("Scanning…"));
    auto *watcher = new QFutureWatcher<ScanOutcome>(this);
    connect(watcher, &QFutureWatcher<ScanOutcome>::finished, this, [this, watcher] {
        const auto outcome = watcher->result();
        if (!outcome.error.ok()) status_->setText(outcome.error.message);
        else {
            QString message = tr("Scan complete: %1 changed").arg(outcome.report.changed);
            for (const auto &issue : outcome.report.issues)
                message += "\n" + issue.relativePath + ": " + issue.message;
            status_->setText(message);
        }
        scanButton_->setEnabled(true);
        watcher->deleteLater();
    });
    const auto profile = profileDirectory_;
    const auto folder = folderId_;
    watcher->setFuture(QtConcurrent::run([profile, folder] {
        cloudya::LocalIndex index(profile);
        auto opened = index.open();
        if (!opened.ok()) return ScanOutcome{opened, {}};
        const auto scanned = index.scan(folder);
        return ScanOutcome{scanned.result, scanned.value.value_or(cloudya::ScanReport{})};
    }));
}
