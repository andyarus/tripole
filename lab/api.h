#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QTcpServer>
#include <QUrl>
namespace lab {
struct Error { int status; QString message; };
struct Reply {
    int status;
    QByteArray body;
    QByteArray type = "application/json; charset=utf-8";
};
QString frameScenario(const QByteArray& frame);
class Uart;
class Store {
public:
    Store(const QString& dbPath, const QString& vectorsDir, bool seed);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    QJsonObject assets();
    QJsonObject plans();
    QJsonObject addAsset(const QJsonObject&);
    QJsonObject addPlan(const QJsonObject&);
    QJsonObject runs(int assetId, int limit, int offset); // 0 = all
    QJsonObject run(int id);
    QJsonObject record(const QJsonObject& request, const QByteArray& frame,
                       const QString& source = QStringLiteral("modbus"));
    QByteArray dump(const QString& format);
    QJsonObject importData(const QJsonObject& request);
private:
    struct Impl;
    Impl* d;
};
QByteArray readFrame(quint16 devicePort, const QString& scenario);
QJsonObject wave(const QJsonObject& run, int start, int end, int bins);
class HttpServer : public QTcpServer {
public:
    HttpServer(Store& db, quint16 devicePort, Uart& uart);
private:
    Uart& uart_;
    Store& db_;
    quint16 port_;
    Reply route(const QByteArray& method, const QUrl& url, const QByteArray& body);
};
}
