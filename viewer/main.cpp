#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJSValue>
#include <QMap>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <utility>

namespace {

constexpr int maxReports = 128;
constexpr int maxBytes = 1024 * 1024;
const auto directories = QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks;

struct Item {
    QByteArray raw;
    QJSValue object;
};

class Feed {
public:
    Feed(QQmlApplicationEngine& engine, QQuickWindow* window, const QString& root)
        : engine_(engine), root_(root), window_(engine.newQObject(window)),
          parse_(engine.globalObject().property("JSON").property("parse")),
          update_(window_.property("updateArchive")) {}

    bool refresh() {
        if (!update_.isCallable()) {
            qCritical("Main.qml requires updateArchive(items)");
            return false;
        }
        QMap<QString, Item> current;
        QStringList keys;
        bool changed = !initialized_;
        root_.refresh();
        const auto runs = root_.entryList({"run-*"}, directories, QDir::Name | QDir::Reversed);
        for (const auto& run : runs) {
            QDir folder(root_.filePath(run));
            auto numbers = folder.entryList(directories, QDir::Unsorted);
            std::sort(numbers.begin(), numbers.end(), [](const QString& a, const QString& b) {
                return a.size() == b.size() ? a > b : a.size() > b.size();
            });
            for (const auto& number : numbers) {
                if (!std::all_of(number.cbegin(), number.cend(), [](QChar c) {
                        return c >= QLatin1Char('0') && c <= QLatin1Char('9');
                    })) continue;

                const auto key = run + "/" + number;
                const auto path = folder.filePath(number + "/report.json");
                const QFileInfo info(path);
                if (!info.isFile() || info.isSymLink()) continue;
                QFile file(path);
                if (!file.open(QIODevice::ReadOnly)) continue;
                const auto raw = file.read(maxBytes + 1);
                if (file.error() != QFile::NoError || raw.size() > maxBytes) continue;
                const auto old = previous_.constFind(key);
                if (old != previous_.cend() && old->raw == raw) {
                    current.insert(key, *old);
                } else {
                    // Parse in the engine so null and array values reach QML intact.
                    if (!raw.isValidUtf8()) continue;
                    auto object = parse_.call({QJSValue(QString::fromUtf8(raw))});
                    if (object.isError() || !object.isObject() || object.isArray()) continue;
                    object.setProperty("key", key);
                    current.insert(key, Item{raw, object});
                    changed = true;
                }
                keys.append(key);
                if (keys.size() == maxReports) break;
            }
            if (keys.size() == maxReports) break;
        }
        if (!changed && current.size() == previous_.size()) return true;
        QJSValue array = engine_.newArray(static_cast<uint>(keys.size()));
        uint index = 0;
        for (auto it = keys.crbegin(); it != keys.crend(); ++it)
            array.setProperty(index++, current.value(*it).object);
        const auto result = update_.callWithInstance(window_, {array});
        if (result.isError()) {
            qCritical("%s", qPrintable(result.toString()));
            return false;
        }
        initialized_ = true;
        previous_ = std::move(current);
        return true;
    }

private:
    QQmlApplicationEngine& engine_;
    QDir root_;
    QJSValue window_;
    QJSValue parse_;
    QJSValue update_;
    QMap<QString, Item> previous_;
    bool initialized_ = false;
};

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addPositionalArgument("archive", "Корневой каталог архива измерений");
    parser.process(app);
    if (parser.positionalArguments().size() != 1) parser.showHelp(1);

    QQmlApplicationEngine engine;
    engine.load(QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + "/Main.qml"));
    const auto objects = engine.rootObjects();
    if (objects.isEmpty()) return 1;
    auto* window = qobject_cast<QQuickWindow*>(objects.first());
    if (!window) return 1;

    Feed feed(engine, window, parser.positionalArguments().first());
    if (!feed.refresh()) return 1;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &app, [&] {
        if (!feed.refresh()) app.exit(1);
    });
    timer.start(600);
    window->show();
    return app.exec();
}
