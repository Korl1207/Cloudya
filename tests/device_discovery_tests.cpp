#include "network/device_discovery.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest>

using namespace cloudya;

class DeviceDiscoveryTests final : public QObject {
  Q_OBJECT
private slots:
  void findsPeerByDeviceIdAndTcpPort() {
    network::DeviceDiscovery first;
    network::DeviceDiscovery second;
    QUdpSocket probe;
    QVERIFY(probe.bind(QHostAddress::AnyIPv4, 0));
    const auto port = probe.localPort();
    probe.close();
    const QUuid firstId = QUuid::createUuid();
    const QUuid secondId = QUuid::createUuid();
    QVERIFY(first.start(firstId, 43101, port).ok());
    QSignalSpy found(&second, &network::DeviceDiscovery::peerFound);
    QVERIFY(second.start(secondId, 43102, port).ok());
    first.announce();
    QTRY_VERIFY_WITH_TIMEOUT(found.size() > 0, 5000);
    bool matched = false;
    for (const auto &row : found) {
      const auto endpoint = qvariant_cast<PeerEndpoint>(row.at(0));
      if (endpoint.deviceId == firstId && endpoint.port == 43101 &&
          !endpoint.address.isNull()) matched = true;
    }
    QVERIFY(matched);
    QCOMPARE(second.peers().value(firstId).port, quint16(43101));
  }

  void rejectsInvalidPorts() {
    network::DeviceDiscovery discovery;
    QVERIFY(!discovery.start(QUuid::createUuid(), 0).ok());
    QVERIFY(!discovery.start({}, 43100).ok());
  }

  void refreshesEndpointFromDatagrams() {
    network::DeviceDiscovery discovery;
    QUdpSocket portProbe;
    QVERIFY(portProbe.bind(QHostAddress::AnyIPv4, 0));
    const auto port = portProbe.localPort();
    portProbe.close();
    const auto ownId = QUuid::createUuid();
    const auto peerId = QUuid::createUuid();
    QVERIFY(discovery.start(ownId, 43200, port).ok());
    QSignalSpy found(&discovery, &network::DeviceDiscovery::peerFound);
    QUdpSocket sender;
    QVERIFY(sender.bind(QHostAddress::AnyIPv4, 0));
    auto packet = [&](const QUuid &id, int tcpPort) {
      return QJsonDocument(QJsonObject{{"service", "cloudya-discovery"},
                                      {"version", 1},
                                      {"device_id", id.toString(QUuid::WithoutBraces)},
                                      {"tcp_port", tcpPort}})
          .toJson(QJsonDocument::Compact);
    };
    QCOMPARE(sender.writeDatagram(packet(peerId, 43201), QHostAddress::LocalHost, port),
             qint64(packet(peerId, 43201).size()));
    QTRY_COMPARE_WITH_TIMEOUT(found.size(), 1, 2000);
    QCOMPARE(discovery.peers().value(peerId).port, quint16(43201));
    QCOMPARE(sender.writeDatagram(packet(peerId, 43201), QHostAddress::LocalHost, port),
             qint64(packet(peerId, 43201).size()));
    QTest::qWait(50);
    QCOMPARE(found.size(), 1);
    QCOMPARE(sender.writeDatagram(packet(peerId, 43202), QHostAddress::LocalHost, port),
             qint64(packet(peerId, 43202).size()));
    QTRY_COMPARE_WITH_TIMEOUT(found.size(), 2, 2000);
    QCOMPARE(discovery.peers().value(peerId).port, quint16(43202));
    QCOMPARE(sender.writeDatagram(packet(ownId, 43203), QHostAddress::LocalHost, port),
             qint64(packet(ownId, 43203).size()));
    QTest::qWait(50);
    QCOMPARE(found.size(), 2);
  }
};

QTEST_GUILESS_MAIN(DeviceDiscoveryTests)
#include "device_discovery_tests.moc"
