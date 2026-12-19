#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJSValue>
#include <QMap>
#include <QQmlApplicationEngine>
#include <QQmlError>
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
                    const auto text = QString::fromUtf8(raw);
                    if (text.toUtf8() != raw) continue;
                    auto object = parse_.call({QJSValue(text)});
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

    // Run on a fresh archive created by scripts/demo.py --seed. Drive the
    // same QML methods as the journal and compare buttons.
    bool checkSamples() {
        const auto records = window_.property("records");
        if (!records.isArray() || records.property("length").toInt() != 8) return false;
        for (int i = 0; i < 8; ++i) {
            auto select = window_.property("selectIndex");
            if (!select.isCallable() || select.callWithInstance(window_, {QJSValue(i)}).isError())
                return false;
            if (window_.property("selectedId").toInt() != i + 1 ||
                window_.property("valid").toBool() != (i != 3) ||
                window_.property("hasAll").toBool() != (i != 2 && i != 3 && i != 5))
                return false;
            const int delta = window_.property("cursorDelta").toInt();
            if ((i == 0 && delta != 2340) || (i == 1 && delta != 7340) ||
                (i == 4 && delta != 0))
                return false;
        }
        window_.property("selectIndex").callWithInstance(window_, {QJSValue(1)});
        auto compare = window_.property("compare");
        return compare.isCallable() && !compare.callWithInstance(window_).isError() &&
               window_.property("reference").property("session_id").toInt() == 1 &&
               window_.property("cursorDelta").toInt() == 5000;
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

bool captureComparison(QQuickWindow* window, const QString& destination) {
    const QImage shot = window->grabWindow();
    if (shot.isNull() || !shot.save(destination, "PNG")) return false;
    // All three channel traces must be visible inside the chart. A non-null
    // image alone would also accept a blank canvas or an empty window.
    int green = 0, blue = 0, orange = 0;
    for (int y = shot.height() * 38 / 100; y < shot.height() * 65 / 100; ++y) {
        for (int x = shot.width() / 3; x < shot.width() * 9 / 10; ++x) {
            const QRgb rgb = shot.pixel(x, y) & 0xffffff;
            green += rgb == 0x58e3bf;
            blue += rgb == 0x79b7ff;
            orange += rgb == 0xffbb71;
        }
    }
    qInfo("Rendered %dx%d, A/B/C trace pixels: %d/%d/%d", shot.width(), shot.height(),
          green, blue, orange);
    return green > 100 && blue > 100 && orange > 100;
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    QCommandLineParser parser;
    parser.addHelpOption();
    const QCommandLineOption smoke("smoke-test", "Проверить G01–G08 и сохранить сравнение", "png");
    parser.addOption(smoke);
    parser.addPositionalArgument("archive", "Корневой каталог архива измерений");
    parser.process(app);
    if (parser.positionalArguments().size() != 1) parser.showHelp(1);

    bool qmlWarning = false;
    QQmlApplicationEngine engine;
    if (parser.isSet(smoke)) {
        QObject::connect(&engine, &QQmlEngine::warnings, &app,
                         [&](const QList<QQmlError>&) { qmlWarning = true; });
    }
    engine.load(QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + "/Main.qml"));
    const auto objects = engine.rootObjects();
    if (objects.isEmpty()) return 1;
    auto* window = qobject_cast<QQuickWindow*>(objects.first());
    if (!window) return 1;

    Feed feed(engine, window, parser.positionalArguments().first());
    if (!feed.refresh()) return 1;
    window->show();
    if (parser.isSet(smoke)) {
        if (!feed.checkSamples()) {
            qCritical("Expected a fresh G01-G08 archive and a 5000 us comparison");
            return 1;
        }
        QTimer::singleShot(350, &app, [&] {
            const bool rendered = captureComparison(window, parser.value(smoke));
            if (!rendered || qmlWarning) qCritical("Native viewer smoke test failed");
            app.exit(rendered && !qmlWarning ? 0 : 1);
        });
        return app.exec();
    }
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &app, [&] {
        if (!feed.refresh()) app.exit(1);
    });
    timer.start(600);
    return app.exec();
}
