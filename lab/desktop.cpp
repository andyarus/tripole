#include "api.h"
#include "protocol.h"
#include <QCommandLineParser>
#include <QDateTime>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QTimer>

class Bridge final : public QObject {
    Q_OBJECT
    QNetworkAccessManager network;
    QString base;
    QDir out, shots;
public:
    QQuickWindow* window = nullptr;

    Bridge(quint16 port, QString dir, QString images)
        : base(QString("http://127.0.0.1:%1/api/v1/").arg(port)), out(dir), shots(images) {}

    Q_INVOKABLE void request(int token, const QString& path, const QString& body) {
        QNetworkRequest req{QUrl(base + path)};
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        req.setTransferTimeout(8000);
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        auto* reply = body.isEmpty() ? network.get(req) : network.post(req, body.toUtf8());
        connect(reply, &QNetworkReply::finished, this, [this, reply, token] {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto data = QJsonDocument::fromJson(reply->readAll());
            reply->deleteLater();
            emit received(token, data.isObject() ? status : 0, data.object().toVariantMap());
        });
    }

    Q_INVOKABLE QString protocol(const QVariantMap& run, const QVariantMap& before, const QVariantMap& wave) {
        QString name = QString("Tripole-%1-%2.pdf").arg(run.value("id").toInt())
                     .arg(QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmsszzz"));
        try {
            lab::writeProtocol(out.filePath(name), QJsonObject::fromVariantMap(run),
                               QJsonObject::fromVariantMap(before), QJsonObject::fromVariantMap(wave));
            return out.absoluteFilePath(name);
        } catch (const lab::Error& e) {
            qWarning().noquote() << e.message;
            return {};
        }
    }

    Q_INVOKABLE void capture(int index) {
        if (!window || !window->grabWindow().save(shots.filePath(QString("%1.png").arg(index, 2, 10, QChar('0')))))
            QCoreApplication::exit(3);
    }

    Q_INVOKABLE void finish(bool success) { QCoreApplication::exit(success ? 0 : 2); }
signals:
    void received(int token, int status, QVariantMap data);
};

int main(int argc, char** argv) {
    qputenv("QT_QUICK_CONTROLS_STYLE", "Basic");
    QGuiApplication app(argc, argv);
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    QCommandLineParser cli;
    cli.addHelpOption();
    cli.addOptions({{"port", "Local HTTP port", "port", "8030"},
                    {"out", "Protocol directory", "path", "protocols"},
                    {"firmware-test", "Verify the embedded dashboard in story mode"},
                    {"film", "Capture live intermediate frames during firmware test"},
                    {"story", "Exercise a temporary demo and save screenshots", "path"}});
    cli.process(app);
    bool ok = false;
    auto port = cli.value("port").toUShort(&ok);
    const bool testing = cli.isSet("story");
    if (!ok || !port || !QDir().mkpath(cli.value("out")) ||
        (testing && !QDir().mkpath(cli.value("story")))) return 64;
    Bridge bridge(port, cli.value("out"), cli.value("story"));
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("bridge", &bridge);
    engine.rootContext()->setContextProperty("automated", testing);
    engine.rootContext()->setContextProperty("firmwareTest", testing && cli.isSet("firmware-test"));
    engine.rootContext()->setContextProperty("firmwareVideo", testing && cli.isSet("film"));
    engine.load(QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + "/ui/Main.qml"));
    if (engine.rootObjects().isEmpty()) return 1;
    bridge.window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    if (testing) QTimer::singleShot(60000, &app, [] { QCoreApplication::exit(4); });
    return app.exec();
}

#include "desktop.moc"
