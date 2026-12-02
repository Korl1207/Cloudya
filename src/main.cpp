#include <QApplication>
#include <QCommandLineParser>
#include <QStandardPaths>
#include "mainwindow.h"

int main(int argc, char* argv[]) {
  QApplication app(argc, argv);
  QCoreApplication::setApplicationName("Cloudya");
  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addOption({"profile", "Profile directory (use a different path for each process)", "directory"});
  parser.process(app);
  const auto profile = parser.isSet("profile") ? parser.value("profile")
      : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);

  MainWindow window(profile);

  window.show();

  return app.exec();
}
