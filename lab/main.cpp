#include "api.h"
#include "uart.h"
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QNetworkProxy>
#include <cstdio>
#include <exception>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationVersion("0.4.0");
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOptions({
        {"db", "SQLite file", "path", "tripole.db"},
        {"port", "Loopback port, 0 selects a free port", "port", "8030"},
        {"device-port", "Local simulator port, 0 disables new readings", "port", "0"},
        {"uart-port", "Local QEMU UART port, 0 disables firmware", "port", "0"},
        {"vectors", "Fixtures directory", "path", "vectors"},
        {"seed", "Populate an empty database with demo sessions"}
    });
    parser.process(app);
    bool ok1 = false, ok2 = false, ok3 = false;
    const auto port = parser.value("port").toUShort(&ok1);
    const auto device = parser.value("device-port").toUShort(&ok2);
    const auto serial = parser.value("uart-port").toUShort(&ok3);
    if (!ok1 || !ok2 || !ok3 || parser.value("db").isEmpty() || !parser.positionalArguments().isEmpty())
        parser.showHelp(64);
    try {
        lab::Store store(parser.value("db"), parser.value("vectors"), parser.isSet("seed"));
        lab::Uart uart(serial);
        lab::HttpServer http(store, device, uart);
        if (!http.listen(QHostAddress::LocalHost, port)) {
            qCritical() << http.errorString();
            return 1;
        }
        std::printf("READY %u\n", static_cast<unsigned>(http.serverPort()));
        std::fflush(stdout);
        return app.exec();
    } catch (const lab::Error& e) {
        qCritical().noquote() << e.message;
    } catch (const std::exception& e) {
        qCritical() << e.what();
    }
    return 1;
}
