#include "mainwindow.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QDebug>
#include <QStandardPaths>

int main(int argc, char *argv[]) {
  QApplication app(argc, argv);
  QCoreApplication::setApplicationName("Cloudya");
  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addOption({"profile",
                    "Profile directory (use a different path for each process)",
                    "directory"});
  parser.addOption({"listen-port", "Incoming TCP port (0 selects a free port)",
                    "port", "0"});
  parser.addOption({"disable-discovery", "Disable UDP LAN discovery"});
  parser.process(app);
  bool portOk = false;
  const auto listenPort = parser.value("listen-port").toUShort(&portOk);
  if (!portOk) {
    qCritical() << "Invalid --listen-port: expected a number from 0 to 65535";
    return 2;
  }
  const auto profile = parser.isSet("profile")
                           ? parser.value("profile")
                           : QStandardPaths::writableLocation(
                                 QStandardPaths::AppLocalDataLocation);

  MainWindow window(profile, listenPort, nullptr, !parser.isSet("disable-discovery"));

  window.show();

  return app.exec();
}
