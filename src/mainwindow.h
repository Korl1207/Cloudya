#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QUuid>

class QLabel;
class QPushButton;

class MainWindow : public QMainWindow {
 public:
  explicit MainWindow(QString profileDirectory, QWidget *parent=nullptr);

 private:
  void scanFolder();
  QString profileDirectory_;
  QString root_;
  QUuid folderId_;
  QLabel *status_ = nullptr;
  QPushButton *scanButton_ = nullptr;
};

#endif // MAINWINDOW_H
