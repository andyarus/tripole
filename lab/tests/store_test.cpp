#include "api.h"
#include "tripole/report.hpp"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <stdexcept>

namespace {
using lab::Store;

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error( \
    "line " + std::to_string(__LINE__) + ": " #condition); } while (false)

template<typename F>
void expect(int status, F action)
{
    try {
        action();
    } catch (const lab::Error& error) {
        CHECK(error.status == status && !error.message.isEmpty());
        return;
    }
    throw std::runtime_error("expected error " + std::to_string(status));
}

QByteArray frame(const QString& vectors, const QString& scenario)
{
    QFile file(QDir(vectors).filePath(scenario + ".trp"));
    CHECK(file.open(QIODevice::ReadOnly));
    return file.readAll();
}

QJsonObject plan(int spread, int bounce)
{
    return {{"name","Измерение"},{"operation","open"},{"spread_us",spread},{"bounce_us",bounce}};
}

QJsonObject transfer(const QString& format, const QByteArray& bytes)
{
    return {{"format",format},{"data",QString::fromUtf8(bytes)}};
}

QJsonObject packet(const QJsonObject& root)
{
    return transfer("json", QJsonDocument(root).toJson(QJsonDocument::Compact));
}

void seedAndReopen(const QString& path, const QString& vectors)
{
    QByteArray copy;
    {
        Store db(path, vectors, true);
        CHECK(db.assets()["items"].toArray().size() == 3);
        CHECK(db.plans()["items"].toArray().size() == 3);
        CHECK(db.runs(0, 1, 0)["total"].toInt() == 8);
        const auto page = db.runs(1, 2, 0);
        CHECK(page["total"].toInt() == 5);
        const auto items = page["items"].toArray();
        CHECK(items.size() == 2 && items[0].toObject() == db.run(8));
        CHECK(items[1].toObject() == db.run(7));
        CHECK(db.run(8)["exceeded"].toBool() && !db.run(7)["exceeded"].toBool(true));
        CHECK(db.run(8)["report"].toObject()["result"].toObject()["spread_us"].toInt() == 6400);
        CHECK(db.runs(1, 1, 2)["items"].toArray().first().toObject() == db.run(5));
        CHECK(db.runs(1000, 10, 0)["items"].toArray().isEmpty());
        expect(404, [&] { db.run(999); });
        expect(400, [&] { db.runs(0, 201, 0); });
        expect(400, [&] { db.dump("xls"); });
        copy = db.dump("json");
    }
    Store reopened(path, vectors, true);
    Store second(path, vectors, false);
    CHECK(second.dump("json") == copy && reopened.dump("json") == copy);
    second.addPlan(plan(900, 1000));
    CHECK(reopened.plans()["items"].toArray().size() == 4);
}

void measure(const QString& vectors, Store& db)
{
    const QJsonObject asset{{"name","  =тест, \"выключатель\" "},{"serial","'А-7"},{"site","@ПС №1"}};
    const auto item = db.addAsset(asset);
    CHECK(item["id"].toInt() == 1 && item["name"].toString() == asset["name"].toString().trimmed());
    expect(409, [&] { db.addAsset(asset); });
    expect(400, [&] { db.addAsset(item); });
    auto invalid = asset;
    invalid["serial"] = QString(65, 'X');
    expect(400, [&] { db.addAsset(invalid); });
    invalid["serial"] = "A\nB";
    expect(400, [&] { db.addAsset(invalid); });
    invalid["serial"] = "A\u00adB";
    expect(400, [&] { db.addAsset(invalid); });
    invalid["serial"] = " ";
    expect(400, [&] { db.addAsset(invalid); });
    expect(400, [&] { db.addPlan(plan(0, 1)); });
    expect(400, [&] { db.addPlan(plan(1, 1000001)); });
    auto badPlan = plan(1, 1);
    badPlan["spread_us"] = 3.7;
    expect(400, [&] { db.addPlan(badPlan); });
    db.addPlan(plan(6400, 700));
    db.addPlan(plan(6400, 699));
    db.addPlan(plan(6399, 700));
    const auto data = frame(vectors, "O02");
    QJsonObject command{{"asset_id",1},{"plan_id",1},{"scenario","O02"}};
    expect(503, [&] { db.record(command, frame(vectors, "O01")); });
    expect(503, [&] { db.record(command, data.left(48)); });
    auto bad = command;
    bad["scenario"] = "G02";
    expect(400, [&] { db.record(bad, data); });
    bad["scenario"] = "E03";
    expect(400, [&] { db.record(bad, data); });
    bad = command;
    bad["asset_id"] = 99;
    expect(404, [&] { db.record(bad, data); });
    bad = command;
    bad["source"] = "demo";
    expect(400, [&] { db.record(bad, data); });
    CHECK(db.runs(0, 10, 0)["total"].toInt() == 0);
    for (int id = 1; id <= 3; ++id) {
        command["plan_id"] = id;
        const auto result = db.record(command, data);
        CHECK(result == db.run(id) && result["source"] == "modbus");
        CHECK(result["exceeded"].toBool() == (id != 1));
        CHECK(result["asset"].toObject() == item);
    }
    // Unreferenced entities must survive both formats as well.
    db.addAsset({{"name","№2"},{"serial","+1234"},{"site","-ПС-2"}});
    db.addPlan(plan(1, 1000000));
}

void roundTrip(const QString& vectors)
{
    Store original(":memory:", vectors, false);
    measure(vectors, original);
    const auto csv = original.dump("csv");
    const auto json = original.dump("json");
    CHECK(csv.contains("\"'=") && csv.contains("\"'@") && csv.contains("\"'+"));
    for (const auto& format : QStringList{"csv","json"}) {
        Store target(":memory:", vectors, false);
        const auto data = transfer(format, original.dump(format));
        CHECK(target.importData(data)["imported"].toInt() == 3);
        CHECK(original.runs(0, 200, 0) == target.runs(0, 200, 0));
        CHECK(target.dump("json") == json && target.dump("csv") == csv);
        expect(409, [&] { target.importData(data); });
        CHECK(target.dump("json") == json);
        CHECK(target.addPlan(plan(33, 44))["id"].toInt() == 5);
    }
    // Errors on the very last row must roll back runs, plans and assets.
    Store target(":memory:", vectors, false);
    const auto before = target.dump("json");
    const auto changeLast = [&](const QString& key, const QJsonValue& value, int status = 400) {
        auto doc = QJsonDocument::fromJson(json).object();
        auto rows = doc["runs"].toArray();
        auto row = rows.last().toObject();
        row[key] = value;
        rows[rows.size() - 1] = row;
        doc["runs"] = rows;
        expect(status, [&] { target.importData(packet(doc)); });
        CHECK(before == target.dump("json"));
    };
    changeLast("id", 1, 409);
    changeLast("id", 2147483647);
    changeLast("asset_id", 99);
    changeLast("plan_id", 99);
    changeLast("scenario", "G02");
    changeLast("measured_at", "2026-02-30T09:30:00.000Z");
    changeLast("measured_at", "2026-02-01T09:30:00+00:00");
    changeLast("source", "other");
    changeLast("frame_hex", "00");
    changeLast("bounce_c_us", 699);
    changeLast("exceeded", false);
    changeLast("unknown", 123);
    expect(400, [&] { target.importData(transfer("csv", csv + "\"broken")); });
    expect(400, [&] { target.importData(transfer("csv", csv.left(csv.size()-4))); });
    expect(400, [&] { target.importData(transfer("json", json.left(json.size()-1))); });
    expect(400, [&] { target.importData(transfer("json", "{\"schema\":\"other\"," + json.mid(1))); });
    for (const auto& format : QStringList{"json", "csv"}) {
        auto data = original.dump(format);
        data.replace("+1234", "+1\u00ad234");
        expect(400, [&] { target.importData(transfer(format, data)); });
    }
    CHECK(before == target.dump("json"));
    auto lf = csv;
    lf.replace("\r\n", "\n");
    CHECK(target.importData(transfer("csv", lf))["imported"].toInt() == 3);
}

void changedFixture(const QString& vectors)
{
    QTemporaryDir changed;
    CHECK(changed.isValid());
    for (const auto& name : QStringList{"G01.trp", "G02.trp", "O01.trp"})
        CHECK(QFile::copy(QDir(vectors).filePath(name), changed.filePath(name)));

    // O02 with the original edges, a 130 ms window and correctly recomputed CRC.
    const auto bytes = QByteArray::fromHex("54524f310000000a0001fbd0000000050000001e98f99cc0"
                                           "000079e0000000007d640100000092e002000000943e02010000959c0200");
    const auto report = tripole::analyze(tripole::Bytes(bytes.begin(), bytes.end()));
    CHECK(report.exit_code == 0 && report.json.find("\"window_us\":130000") != std::string::npos);
    QFile file(changed.filePath("O02.trp"));
    CHECK(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
    file.close();
    expect(500, [&] { Store db(":memory:", changed.path(), true); });
}

void lastId(const QString& vectors)
{
    Store db(":memory:", vectors, false);
    QJsonObject asset{{"id",2147483647},{"name","ВВ"},{"serial","Р-1"},{"site","ПС"}};
    const auto input = [&] {
        return packet({{"schema","tripole-lab/1"},{"assets",QJsonArray{asset}},
                       {"plans",QJsonArray{}},{"runs",QJsonArray{}}});
    };
    expect(400, [&] { db.importData(input()); });
    asset.remove("id");
    CHECK(db.addAsset(asset)["id"].toInt() == 1);
    asset["id"] = 2147483646;
    asset["serial"] = "Р-2";
    db.importData(input());
    asset.remove("id");
    asset["serial"] = "Р-3";
    CHECK(db.addAsset(asset)["id"].toInt() == 2147483647);
    asset["serial"] = "Р-4";
    expect(500, [&] { db.addAsset(asset); });
}

void execute(const QString& path, const QString& sql)
{
    {
        auto db = QSqlDatabase::addDatabase("QSQLITE", "fixture");
        db.setDatabaseName(path);
        CHECK(db.open());
        CHECK(QSqlQuery(db).exec(sql));
    }
    QSqlDatabase::removeDatabase("fixture");
}

void firmwareArchive(const QString& path, const QString& vectors)
{
    // Construct the 0.3 schema without using the current initializer. Include
    // gaps in ids and a genuine "import" entry unrelated to the firmware.
    const auto data = frame(vectors, "O02");
    {
        auto legacy = QSqlDatabase::addDatabase("QSQLITE", "legacy");
        legacy.setDatabaseName(path);
        CHECK(legacy.open());
        QSqlQuery q(legacy);
        CHECK(q.exec("PRAGMA application_id=0x5452504c"));
        CHECK(q.exec("PRAGMA user_version=1"));
        CHECK(q.exec("CREATE TABLE assets("
                     "id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(id BETWEEN 1 AND 2147483647),"
                     "name TEXT NOT NULL,serial TEXT NOT NULL UNIQUE,site TEXT NOT NULL)"));
        CHECK(q.exec("CREATE TABLE plans("
                     "id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(id BETWEEN 1 AND 2147483647),"
                     "name TEXT NOT NULL,operation TEXT NOT NULL CHECK(operation IN ('open','close')),"
                     "spread_us INTEGER NOT NULL CHECK(spread_us BETWEEN 1 AND 1000000),"
                     "bounce_us INTEGER NOT NULL CHECK(bounce_us BETWEEN 1 AND 1000000))"));
        CHECK(q.exec("CREATE TABLE runs("
                     "id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(id BETWEEN 1 AND 2147483647),"
                     "asset_id INTEGER NOT NULL REFERENCES assets(id),plan_id INTEGER NOT NULL REFERENCES plans(id),"
                     "measured_at TEXT NOT NULL,scenario TEXT NOT NULL CHECK(scenario IN ('G01','G02','O01','O02')),"
                     "source TEXT NOT NULL CHECK(source IN ('demo','modbus','import')),frame BLOB NOT NULL)"));
        CHECK(q.exec("CREATE INDEX by_asset ON runs(asset_id,measured_at DESC,id DESC)"));
        CHECK(q.exec("CREATE INDEX by_time ON runs(measured_at DESC,id DESC)"));
        CHECK(q.exec("INSERT INTO assets VALUES(7,'ВВ','А-117','Север')"));
        CHECK(q.exec("INSERT INTO plans VALUES(2,'Программа','open',5000,600)"));
        CHECK(q.prepare("INSERT INTO runs VALUES(44,7,2,'2026-02-03T04:05:06.007Z','O02','import',?)"));
        q.addBindValue(data);
        CHECK(q.exec());
    }
    QSqlDatabase::removeDatabase("legacy");

    const QJsonObject request{{"asset_id",7},{"plan_id",2},{"scenario","O02"}};
    for (const auto& code : QStringList{"O01","O02","G01","G02"})
        CHECK(lab::frameScenario(frame(vectors, code)) == code);
    CHECK(lab::frameScenario(data.chopped(1)).isEmpty());
    CHECK(lab::frameScenario(data + "x").isEmpty());
    {
        Store db(path, vectors, true);
        CHECK(db.runs(0, 20, 0)["total"].toInt() == 1);
        const auto prior = db.run(44);
        CHECK(prior["source"] == "import" && prior["measured_at"] == "2026-02-03T04:05:06.007Z");
        expect(400, [&] { db.record(request, data, "demo"); });
        expect(503, [&] { db.record(request, data.chopped(1), "firmware"); });
        const auto created = db.record(request, data, "firmware");
        CHECK(created["id"].toInt() == 45 && created["source"] == "firmware");
        CHECK(created["report"] == prior["report"] && created["exceeded"].toBool());
        CHECK(db.record(request, data)["id"].toInt() == 46);
    }
    // A 0.3 reader can still query all measurements using the same columns.
    {
        auto legacy = QSqlDatabase::addDatabase("QSQLITE", "legacy");
        legacy.setDatabaseName(path);
        CHECK(legacy.open());
        QSqlQuery q(legacy);
        CHECK(q.exec("PRAGMA user_version") && q.next() && q.value(0).toInt() == 1);
        CHECK(q.exec("SELECT id,source,frame FROM runs ORDER BY id"));
        for (int id = 44; id <= 46; ++id) {
            CHECK(q.next() && q.value(0).toInt() == id && q.value(2).toByteArray() == data);
            CHECK(q.value(1).toString() == (id == 46 ? "modbus" : "import"));
        }
        CHECK(!q.next());
    }
    QSqlDatabase::removeDatabase("legacy");
    {
        Store db(path, vectors, true);
        CHECK(db.run(44)["source"] == "import" && db.run(45)["source"] == "firmware");
        CHECK(db.run(46)["source"] == "modbus");
        for (const auto& format : QStringList{"json","csv"}) {
            Store target(":memory:", vectors, false);
            const auto encoded = db.dump(format);
            auto damaged = encoded;
            damaged.replace("modbus", "broken");
            expect(400, [&] { target.importData(transfer(format, damaged)); });
            CHECK(target.runs(0, 20, 0)["total"].toInt() == 0);
            CHECK(target.importData(transfer(format, encoded))["imported"].toInt() == 3);
            CHECK(target.dump(format) == encoded && target.run(45)["source"] == "firmware");
        }
    }
    execute(path, "UPDATE runs SET source='modbus' WHERE id=45");
    expect(500, [&] { Store db(path, vectors, false); });
}

void integrity(const QString& path, const QString& vectors)
{
    execute(path, "UPDATE plans SET spread_us=2000.5 WHERE id=1");
    {
        Store db(path, vectors, false);
        expect(500, [&] { db.plans(); });
        expect(500, [&] { db.run(8); });
    }
    execute(path, "UPDATE plans SET spread_us=5000 WHERE id=1");
    execute(path, "UPDATE runs SET frame=zeroblob(54) WHERE id=8");
    {
        Store db(path, vectors, true);
        expect(500, [&] { db.run(8); });
        expect(500, [&] { db.dump("json"); });
        CHECK(db.run(7)["id"].toInt() == 7);
    }
    execute(path, "PRAGMA user_version=2");
    expect(500, [&] { Store db(path, vectors, true); });
    execute(path, "PRAGMA user_version=1");
    execute(path, "PRAGMA application_id=0");
    expect(500, [&] { Store db(path, vectors, false); });
    const auto other = path + ".other";
    execute(other, "CREATE TABLE unrelated(id INTEGER)");
    expect(500, [&] { Store db(other, vectors, false); });
    expect(500, [&] { Store db(":memory:", path + ".missing", false); });
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        CHECK(app.arguments().size() == 2);
        const QString vectors = app.arguments().at(1);
        QTemporaryDir tmp;
        CHECK(tmp.isValid());
        const QString path = tmp.filePath("lab.sqlite");
        const auto connections = QSqlDatabase::connectionNames();
        seedAndReopen(path, vectors);
        roundTrip(vectors);
        changedFixture(vectors);
        lastId(vectors);
        firmwareArchive(tmp.filePath("legacy.sqlite"), vectors);
        integrity(path, vectors);
        CHECK(QSqlDatabase::connectionNames() == connections);
        qInfo() << "SQLite, thresholds, import rollback, JSON/CSV and persistence OK";
        return 0;
    } catch (const lab::Error& e) {
        qCritical() << e.status << e.message;
    } catch (const std::exception& e) {
        qCritical() << e.what();
    }
    return 1;
}
