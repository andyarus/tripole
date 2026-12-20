#include "api.h"
#include "json.h"
#include "tripole/report.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <memory>

namespace lab {
namespace {

const QString schema = "tripole-lab/1";
constexpr int maxId = 2147483647;

// Pin the four generated fixtures of exchange version 1. A valid CRC alone
// cannot identify a scenario if someone replaces its vector and updates the CRC.
struct Reference {
    int session;
    QByteArray frame;
};
const QMap<QString, Reference> references{
    {"G01", {1, QByteArray::fromHex("54525031000000010004e200000000030000001239f3dbae"
                                   "0004a24002010004a88001010004ab640001")}},
    {"G02", {2, QByteArray::fromHex("54525031000000020004e200000000050000001e63110076"
                                   "0004a24002010004a88001010004beec00010004c01800000004c20c0001")}},
    {"O01", {9, QByteArray::fromHex("54524f3100000009000138800000000300000012ee2a076b"
                                   "000079e0000000007d640100000083400200")}},
    {"O02", {10, QByteArray::fromHex("54524f310000000a00013880000000050000001ee0ab3a88"
                                    "000079e0000000007d640100000092e002000000943e02010000959c0200")}}
};

void require(bool ok, const QString& message, int status = 400)
{
    if (!ok) throw Error{status, message};
}

int positive(QJsonValue value, int high = maxId)
{
    const int n = value.toInt();
    require(n > 0 && n <= high, "Ожидается целое число от 1 до " + QString::number(high));
    return n;
}

int importId(QJsonValue value)
{
    const int id = positive(value);
    require(id < maxId, "Импорт последнего доступного идентификатора заблокирует добавление записей");
    return id;
}

QString label(QJsonValue value, int max = 100)
{
    const QString raw = value.toString();
    const QString s = raw.trimmed();
    require(!s.isEmpty() && s.size() <= max && raw.isValidUtf16(),
            "Ожидается строка длиной от 1 до " + QString::number(max));
    for (const auto ch : raw.toUcs4()) {
        const auto category = QChar::category(ch);
        if (category == QChar::Other_Control || category == QChar::Other_Format ||
            category == QChar::Separator_Line || category == QChar::Separator_Paragraph)
            throw Error{400, "Управляющие символы и скрытое форматирование недопустимы"};
    }
    return s;
}

QJsonObject assetInput(const QJsonObject& a)
{
    require(a.size() == 3, "Укажите название, заводской номер и место установки");
    return {{"name", label(a["name"])}, {"serial", label(a["serial"], 64)}, {"site", label(a["site"])}};
}

QJsonObject planInput(const QJsonObject& p)
{
    require(p.size() == 4 && (p["operation"] == "open" || p["operation"] == "close"),
            "Укажите название, операцию open или close и два предела");
    return {{"name", label(p["name"])}, {"operation", p["operation"]},
            {"spread_us", positive(p["spread_us"], 1000000)},
            {"bounce_us", positive(p["bounce_us"], 1000000)}};
}

QString operation(const QString& scenario)
{
    require(references.contains(scenario), "Неизвестный сценарий");
    return scenario.startsWith('O') ? "open" : "close";
}

QJsonObject analyze(const QString& scenario, const QByteArray& frame)
{
    const auto analysis = tripole::analyze(tripole::Bytes(frame.begin(), frame.end()));
    const auto report = QJsonDocument::fromJson(QByteArray::fromStdString(analysis.json)).object();
    require(analysis.exit_code == 0 && report["session_id"].toInt() == references.value(scenario).session &&
            report["operation"].toString("close") == operation(scenario) &&
            report["result"].toObject()["observation"] == "complete",
            "Повреждён кадр сценария " + scenario, 500);
    return report;
}

// Both REST results and exchange rows use the same comparison, including equality.
QJsonObject evaluate(QJsonObject run, const QJsonObject& plan, const QByteArray& frame)
{
    const auto report = analyze(run["scenario"].toString(), frame);
    const auto result = report["result"].toObject();
    bool exceeded = result["spread_us"].toInt() > plan["spread_us"].toInt();
    for (const auto pole : result["poles"].toObject())
        if (pole.toObject()["bounce_us"].toInt() > plan["bounce_us"].toInt()) exceeded = true;
    run["plan"] = plan;
    run["report"] = report;
    run["exceeded"] = exceeded;
    return run;
}

QJsonObject exchangeRow(QJsonObject run, const QByteArray& frame)
{
    const auto result = run.take("report").toObject()["result"].toObject();
    run.remove("plan");
    run.remove("asset");
    run["frame_hex"] = QString::fromLatin1(frame.toHex());
    run["spread_us"] = result["spread_us"];
    run["own_us"] = result["own_us"];
    for (QChar pole : QString("ABC")) {
        const auto measurements = result["poles"].toObject()[QString(pole)].toObject();
        run["first_" + QString(pole.toLower()) + "_us"] = measurements["first_us"];
        run["bounce_" + QString(pole.toLower()) + "_us"] = measurements["bounce_us"];
    }
    return run;
}

bool validRun(const QJsonObject& run, const QJsonObject& plan)
{
    const QString scenario = run["scenario"].toString();
    const QString time = run["measured_at"].toString();
    const auto date = QDateTime::fromString(time, Qt::ISODateWithMs);
    const auto source = run["source"];
    return date.isValid() && date.toUTC().toString(Qt::ISODateWithMs) == time &&
           (source == "demo" || source == "modbus" || source == "import" || source == "firmware") &&
           references.contains(scenario) && operation(scenario) == plan["operation"].toString();
}

// The CSV projection of the same document has one record per entity, even for
// devices and plans with no runs. User-entered labels cannot contain line breaks.
const QStringList columns = QString("kind,id,name,serial,site,operation,spread_us,bounce_us,"
                                    "asset_id,plan_id,measured_at,scenario,source,frame_hex,own_us,"
                                    "first_a_us,bounce_a_us,first_b_us,bounce_b_us,first_c_us,"
                                    "bounce_c_us,exceeded").split(',');
const QStringList kinds = {"asset", "plan", "run"};

bool quotePrefix(const QString& text)
{
    return !text.isEmpty() && QString("=+-@'").contains(text.front());
}

QByteArray csv(const QJsonObject& document)
{
    QByteArray out = columns.join(',').toUtf8() + "\r\n";
    for (const auto& kind : kinds) {
        for (const auto entry : document[kind + 's'].toArray()) {
            const auto row = entry.toObject();
            out += kind.toLatin1();
            for (int n = 1; n < columns.size(); ++n) {
                out += ',';
                const auto value = row[columns[n]];
                if (value.isUndefined()) continue;
                if (value.isString()) {
                    auto field = value.toString();
                    if (quotePrefix(field)) field.prepend('\'');
                    out += '"' + field.replace("\"", "\"\"").toUtf8() + '"';
                } else {
                    out += value.toVariant().toString().toLatin1();
                }
            }
            out += "\r\n";
        }
    }
    return out;
}

QStringList csvFields(const QString& line)
{
    QStringList cells;
    qsizetype pos = 0;
    const auto end = line.size();
    while (true) {
        QString field;
        if (pos < end && line[pos] == '"') {
            ++pos;
            while (true) {
                require(pos < end, "Не закрыты кавычки CSV");
                if (line[pos] == '"') {
                    ++pos;
                    if (pos == end || line[pos] != '"') break;
                }
                field += line[pos++];
            }
        } else {
            while (pos < end && line[pos] != ',') {
                require(line[pos] != '"', "Неожиданные кавычки CSV");
                field += line[pos++];
            }
        }
        cells.append(field);
        if (pos == end) break;
        require(line[pos++] == ',' && cells.size() < columns.size(), "Ошибка разделителя CSV");
    }
    require(cells.size() == columns.size(), "Неверное число столбцов CSV");
    return cells;
}

QJsonObject parseCsv(const QString& data)
{
    QMap<QString, QJsonArray> records;
    qsizetype start = 0;
    int lineNo = 0;
    while (start < data.size()) {
        auto end = data.indexOf('\n', start);
        if (end < 0) end = data.size();
        require(end - start <= 4096, "Слишком длинная строка CSV");
        auto line = data.mid(start, end - start);
        start = end + 1;
        if (line.endsWith('\r')) line.chop(1);
        const auto cells = csvFields(line);
        if (++lineNo == 1) {
            require(cells == columns, "Неверный заголовок CSV");
            continue;
        }
        require(kinds.contains(cells[0]), "Неизвестный тип записи CSV");
        QJsonObject row;
        for (int n = 1; n < cells.size(); ++n) {
            const auto& key = columns[n];
            auto text = cells[n];
            if (text.isEmpty()) continue;
            if (key == "id" || key.endsWith("_id") || key.endsWith("_us")) {
                bool ok;
                const int value = text.toInt(&ok);
                require(ok && QString::number(value) == text, "Ошибка числа CSV в поле " + key);
                row[key] = value;
            } else if (key == "exceeded") {
                require(text == "true" || text == "false", "Ожидается true или false");
                row[key] = text == "true";
            } else {
                if (text.startsWith('\'') && quotePrefix(text.mid(1))) text.remove(0, 1);
                row[key] = text;
            }
        }
        records[cells[0]].append(row);
    }
    require(lineNo > 0, "Пустой CSV");
    return {{"schema", schema}, {"assets", records["asset"]},
            {"plans", records["plan"]}, {"runs", records["run"]}};
}

[[noreturn]] void sqlError(const QSqlError& error)
{
    const int code = error.nativeErrorCode().toInt() & 255;
    if (code == 19) throw Error{409, "Совпадение идентификатора или заводского номера"};
    if (code == 5 || code == 6) throw Error{503, "База данных занята"};
    throw Error{500, "Ошибка SQLite при работе с архивом"};
}

QSqlQuery query(const QSqlDatabase& db, const QString& sql, const QVariantList& values = {})
{
    QSqlQuery q(db);
    q.setForwardOnly(true);
    if (!q.prepare(sql)) sqlError(q.lastError());
    for (const auto& value : values) q.addBindValue(value);
    if (!q.exec()) sqlError(q.lastError());
    return q;
}

bool advance(QSqlQuery& q)
{
    if (q.next()) return true;
    if (q.lastError().isValid()) sqlError(q.lastError());
    return false;
}

int scalar(const QSqlDatabase& db, const QString& sql, const QVariantList& values = {})
{
    auto q = query(db, sql, values);
    require(advance(q), "Нет ответа SQLite", 500);
    return q.value(0).toInt();
}

class Transaction {
public:
    explicit Transaction(const QSqlDatabase& db, bool write = true) : db_(db)
    {
        query(db_, write ? "BEGIN IMMEDIATE" : "BEGIN");
    }
    ~Transaction() { if (!committed_) db_.rollback(); }
    void commit()
    {
        if (!db_.commit()) sqlError(db_.lastError());
        committed_ = true;
    }
private:
    QSqlDatabase db_;
    bool committed_ = false;
};

// Called under the same write lock as the following automatic INSERT.
void requireFreeId(const QSqlDatabase& db, const QString& table)
{
    require(!scalar(db, "SELECT EXISTS(SELECT 1 FROM sqlite_sequence WHERE name=? AND seq>=?)",
                    {table, maxId}), "В архиве исчерпаны идентификаторы. Создайте новую базу данных", 500);
}

void initialize(const QSqlDatabase& db)
{
    query(db, "PRAGMA foreign_keys=ON");
    require(scalar(db, "PRAGMA foreign_keys") == 1, "Не включён контроль связей SQLite", 500);
    Transaction tx(db);
    const int app = scalar(db, "PRAGMA application_id");
    const int version = scalar(db, "PRAGMA user_version");
    if (!app && !version && !scalar(db, "SELECT count(*) FROM sqlite_master")) {
        query(db, "CREATE TABLE assets("
                  "id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(id BETWEEN 1 AND 2147483647),"
                  "name TEXT NOT NULL,serial TEXT NOT NULL UNIQUE,site TEXT NOT NULL)");
        query(db, "CREATE TABLE plans("
                  "id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(id BETWEEN 1 AND 2147483647),"
                  "name TEXT NOT NULL,operation TEXT NOT NULL CHECK(operation IN ('open','close')),"
                  "spread_us INTEGER NOT NULL CHECK(spread_us BETWEEN 1 AND 1000000),"
                  "bounce_us INTEGER NOT NULL CHECK(bounce_us BETWEEN 1 AND 1000000))");
        query(db, "CREATE TABLE runs("
                  "id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(id BETWEEN 1 AND 2147483647),"
                  "asset_id INTEGER NOT NULL REFERENCES assets(id),plan_id INTEGER NOT NULL REFERENCES plans(id),"
                  "measured_at TEXT NOT NULL,scenario TEXT NOT NULL CHECK(scenario IN ('G01','G02','O01','O02')),"
                  "source TEXT NOT NULL CHECK(source IN ('demo','modbus','import')),frame BLOB NOT NULL)");
        query(db, "CREATE INDEX by_asset ON runs(asset_id,measured_at DESC,id DESC)");
        query(db, "CREATE INDEX by_time ON runs(measured_at DESC,id DESC)");
        query(db, "PRAGMA application_id=0x5452504c"); // TRPL
        query(db, "PRAGMA user_version=1");
    } else {
        require(app == 0x5452504c && version == 1, "Неизвестный формат или версия базы данных", 500);
        query(db, "SELECT id,name,serial,site FROM assets LIMIT 0");
        query(db, "SELECT id,name,operation,spread_us,bounce_us FROM plans LIMIT 0");
        query(db, "SELECT id,asset_id,plan_id,measured_at,scenario,source,frame FROM runs LIMIT 0");
        auto check = query(db, "PRAGMA foreign_key_check");
        require(!advance(check), "Нарушены связи записей архива", 500);
    }
    // SQLite v1 restricts runs.source to the original three values. Add an
    // optional relation so 0.3 still opens this file and keeps old identities.
    query(db, "CREATE TABLE IF NOT EXISTS firmware_runs("
              "run_id INTEGER PRIMARY KEY REFERENCES runs(id) ON DELETE CASCADE)");
    require(!scalar(db, "SELECT EXISTS(SELECT 1 FROM firmware_runs f JOIN runs r ON r.id=f.run_id"
                         " WHERE r.source<>'import')"), "Нарушена метка источника измерения", 500);
    tx.commit();
}

int storedId(const QSqlQuery& q, int column)
{
    const int id = QJsonValue::fromVariant(q.value(column)).toInt();
    require(id > 0, "Повреждён идентификатор в архиве", 500);
    return id;
}

// Don't silently round a fractional threshold or export a damaged label if
// the underlying database was modified outside the service.
QJsonObject readEntity(const QSqlQuery& q, int first, const QStringList& fields,
                       QJsonObject (*validate)(const QJsonObject&))
{
    QJsonObject row;
    int column = first;
    for (const auto& field : fields) row[field] = QJsonValue::fromVariant(q.value(++column));
    try {
        require(validate(row) == row, "Лишние пробелы");
    } catch (const Error& e) {
        throw Error{500, "Повреждены данные архива. " + e.message};
    }
    row["id"] = storedId(q, first);
    return row;
}

QJsonObject assetRow(const QSqlQuery& q, int n = 0)
{
    static const QStringList fields{"name", "serial", "site"};
    return readEntity(q, n, fields, assetInput);
}

QJsonObject planRow(const QSqlQuery& q, int n = 0)
{
    static const QStringList fields{"name", "operation", "spread_us", "bounce_us"};
    return readEntity(q, n, fields, planInput);
}

QJsonObject insertAsset(const QSqlDatabase& db, QJsonObject asset, QVariant id = {})
{
    const auto q = query(db, "INSERT INTO assets(id,name,serial,site) VALUES(?,?,?,?)",
                         {id, asset["name"].toString(), asset["serial"].toString(), asset["site"].toString()});
    asset["id"] = q.lastInsertId().toInt();
    return asset;
}

QJsonObject insertPlan(const QSqlDatabase& db, QJsonObject plan, QVariant id = {})
{
    const auto q = query(db, "INSERT INTO plans(id,name,operation,spread_us,bounce_us) VALUES(?,?,?,?,?)",
                         {id, plan["name"].toString(), plan["operation"].toString(),
                          plan["spread_us"].toInt(), plan["bounce_us"].toInt()});
    plan["id"] = q.lastInsertId().toInt();
    return plan;
}

int insertRun(const QSqlDatabase& db, const QJsonObject& run, const QByteArray& frame)
{
    const auto source = run["source"].toString();
    const bool firmware = source == "firmware";
    const auto q = query(db, "INSERT INTO runs(id,asset_id,plan_id,measured_at,scenario,source,frame)"
                             " VALUES(?,?,?,?,?,?,?)",
                         {run["id"].toVariant(), run["asset_id"].toInt(), run["plan_id"].toInt(),
                          run["measured_at"].toString(), run["scenario"].toString(),
                          firmware ? QStringLiteral("import") : source, frame});
    const int id = q.lastInsertId().toInt();
    // The caller's transaction covers both statements, including bulk import.
    if (firmware) query(db, "INSERT INTO firmware_runs(run_id) VALUES(?)", {id});
    return id;
}

const QString joinedRuns =
    "SELECT r.id,r.asset_id,r.plan_id,r.measured_at,r.scenario,"
    "CASE WHEN f.run_id IS NULL THEN r.source WHEN r.source='import' THEN 'firmware' END,r.frame,"
    "a.id,a.name,a.serial,a.site,p.id,p.name,p.operation,p.spread_us,p.bounce_us "
    "FROM runs r LEFT JOIN firmware_runs f ON f.run_id=r.id "
    "LEFT JOIN assets a ON a.id=r.asset_id LEFT JOIN plans p ON p.id=r.plan_id ";

} // namespace

QString frameScenario(const QByteArray& frame)
{
    for (auto it = references.cbegin(); it != references.cend(); ++it)
        if (frame == it.value().frame) return it.key();
    return {};
}

struct Store::Impl {
    const QString connection = QUuid::createUuid().toString();
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", connection);

    ~Impl()
    {
        db.close();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(connection);
    }

    void seed()
    {
        Transaction tx(db);
        if (scalar(db, "SELECT EXISTS(SELECT 1 FROM assets) OR EXISTS(SELECT 1 FROM plans)"
                       " OR EXISTS(SELECT 1 FROM runs)")) {
            tx.commit();
            return;
        }
        insertAsset(db, {{"name","ВВ-110"},{"serial","ВВ-110-027"},{"site","ПС Северная · Ячейка 04"}});
        insertAsset(db, {{"name","ВВ-35"},{"serial","ВВ-35-012"},{"site","ПС Западная · Ячейка 08"}});
        insertAsset(db, {{"name","ВВ-10"},{"serial","ВВ-10-019"},{"site","ПС Южная · Ячейка 02"}});
        insertPlan(db, {{"name","Контроль отключения"},{"operation","open"},
                        {"spread_us",5000},{"bounce_us",600}});
        insertPlan(db, {{"name","Контроль включения"},{"operation","close"},
                        {"spread_us",6000},{"bounce_us",700}});
        insertPlan(db, {{"name","Отключение после ремонта"},{"operation","open"},
                        {"spread_us",3000},{"bounce_us",500}});
        auto add = [&](int asset, int plan, const QString& day, const QString& scenario) {
            insertRun(db, {{"asset_id",asset},{"plan_id",plan},{"scenario",scenario},
                           {"source","demo"},{"measured_at","2026-" + day + "T06:00:00.000Z"}},
                      references.value(scenario).frame);
        };
        add(1, 2, "07-20", "G01");
        add(2, 2, "08-03", "G02");
        add(1, 1, "09-17", "O01");
        add(3, 3, "10-08", "O01");
        add(1, 2, "10-19", "G01");
        add(2, 2, "11-05", "G01");
        add(1, 1, "11-27", "O01");
        add(1, 1, "12-14", "O02");
        tx.commit();
    }

    QJsonObject readRun(const QSqlQuery& q) const
    {
        auto asset = assetRow(q, 7);
        auto plan = planRow(q, 11);
        const auto scenario = q.value(4).toString();
        const auto frame = q.value(6).toByteArray();
        QJsonObject row{{"id", storedId(q, 0)}, {"asset_id", storedId(q, 1)},
                        {"plan_id", storedId(q, 2)}, {"measured_at", q.value(3).toString()},
                        {"scenario", scenario}, {"source", q.value(5).toString()}, {"asset", asset}};
        require(asset["id"] == row["asset_id"] && plan["id"] == row["plan_id"] &&
                validRun(row, plan) && frame == references.value(scenario).frame,
                "Нарушена целостность измерения № " + QString::number(row["id"].toInt()), 500);
        return evaluate(row, plan, frame);
    }
};

Store::Store(const QString& dbPath, const QString& vectorsDir, bool seed) : d(nullptr)
{
    // Also remove the named Qt connection on constructor failure.
    auto impl = std::make_unique<Impl>();
    for (const auto& scenario : references.keys()) {
        QFile vector(QDir(vectorsDir).filePath(scenario + ".trp"));
        require(vector.open(QIODevice::ReadOnly), "Не удалось прочитать сценарий " + scenario, 500);
        const auto expected = references.value(scenario).frame;
        const auto frame = vector.read(expected.size() + 1);
        require(frame == expected, "Файл не совпадает с эталоном сценария " + scenario, 500);
        analyze(scenario, frame);
    }
    impl->db.setDatabaseName(dbPath);
    impl->db.setConnectOptions("QSQLITE_BUSY_TIMEOUT=1500");
    require(impl->db.open(), "Не удалось открыть архив SQLite", 500);
    initialize(impl->db);
    if (seed) impl->seed();
    d = impl.release();
}

Store::~Store() { delete d; }

QJsonObject Store::assets()
{
    QJsonArray items;
    auto q = query(d->db, "SELECT id,name,serial,site FROM assets ORDER BY id");
    while (advance(q)) items.append(assetRow(q));
    return {{"items", items}};
}

QJsonObject Store::plans()
{
    QJsonArray items;
    auto q = query(d->db, "SELECT id,name,operation,spread_us,bounce_us FROM plans ORDER BY id");
    while (advance(q)) items.append(planRow(q));
    return {{"items", items}};
}

QJsonObject Store::addAsset(const QJsonObject& input)
{
    const auto asset = assetInput(input);
    Transaction tx(d->db);
    requireFreeId(d->db, "assets");
    auto saved = insertAsset(d->db, asset);
    tx.commit();
    return saved;
}

QJsonObject Store::addPlan(const QJsonObject& input)
{
    const auto plan = planInput(input);
    Transaction tx(d->db);
    requireFreeId(d->db, "plans");
    auto saved = insertPlan(d->db, plan);
    tx.commit();
    return saved;
}

QJsonObject Store::runs(int assetId, int limit, int offset)
{
    require(assetId >= 0 && limit > 0 && limit <= 200 && offset >= 0, "Неверный диапазон архива");
    Transaction tx(d->db, false);
    QString filter;
    QVariantList args;
    if (assetId) {
        filter = " WHERE r.asset_id=?";
        args.append(assetId);
    }
    const int count = scalar(d->db, "SELECT COUNT(*) FROM runs r" + filter, args);
    args << limit << offset;
    auto q = query(d->db, joinedRuns + filter + " ORDER BY r.measured_at DESC,r.id DESC LIMIT ? OFFSET ?", args);
    QJsonArray items;
    while (advance(q)) items.append(d->readRun(q));
    tx.commit();
    return {{"items", items}, {"total", count}};
}

QJsonObject Store::run(int id)
{
    auto q = query(d->db, joinedRuns + " WHERE r.id=?", {positive(id)});
    require(advance(q), "Измерение не найдено", 404);
    return d->readRun(q);
}

QJsonObject Store::record(const QJsonObject& request, const QByteArray& frame, const QString& source)
{
    require(source == "modbus" || source == "firmware", "Неизвестный канал измерения");
    require(request.size() == 3, "Укажите объект, план и сценарий");
    const int asset = positive(request["asset_id"]);
    const int plan = positive(request["plan_id"]);
    const auto scenario = request["scenario"].toString();
    const auto expected = operation(scenario);
    Transaction tx(d->db);
    auto q = query(d->db, "SELECT operation FROM plans,assets WHERE plans.id=? AND assets.id=?", {plan, asset});
    require(advance(q), "Объект или план не найден", 404);
    require(q.value(0).toString() == expected, "Сценарий не соответствует операции плана");
    q.finish();
    require(references.value(scenario).frame == frame, "Кадр устройства не соответствует сценарию", 503);
    requireFreeId(d->db, "runs");
    auto row = request;
    row["source"] = source;
    row["measured_at"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    const auto saved = run(insertRun(d->db, row, frame));
    tx.commit();
    return saved;
}

QByteArray Store::dump(const QString& format)
{
    require(format == "json" || format == "csv", "Ожидается формат json или csv");
    Transaction tx(d->db, false);
    QJsonArray rows;
    auto q = query(d->db, joinedRuns + " ORDER BY r.id");
    while (advance(q)) rows.append(exchangeRow(d->readRun(q), q.value(6).toByteArray()));
    QJsonObject document{{"schema", schema}, {"assets", assets()["items"]},
                         {"plans", plans()["items"]}, {"runs", rows}};
    tx.commit();
    return format == "json" ? QJsonDocument(document).toJson(QJsonDocument::Compact) : csv(document);
}

QJsonObject Store::importData(const QJsonObject& request)
{
    const auto format = request["format"];
    require(request.size() == 2 && (format == "json" || format == "csv") && request["data"].isString(),
            "Укажите формат json или csv и строку данных");
    const auto text = request["data"].toString();
    require(text.isValidUtf16(), "Некорректная строка данных");
    const auto doc = format == "json" ? strictObject(text.toUtf8()) : parseCsv(text);
    require(doc.size() == 4 && doc["schema"] == schema && doc["assets"].isArray() &&
            doc["plans"].isArray() && doc["runs"].isArray(), "Неизвестный формат архива");
    Transaction tx(d->db);
    QSet<int> assetIds;
    QMap<int, QJsonObject> importedPlans;
    for (auto value : doc["assets"].toArray()) {
        auto row = value.toObject();
        const int id = importId(row.take("id"));
        require(assetInput(row) == row, "В полях объекта есть крайние пробелы");
        insertAsset(d->db, row, id);
        assetIds.insert(id);
    }
    for (auto value : doc["plans"].toArray()) {
        auto row = value.toObject();
        const int id = importId(row.take("id"));
        require(planInput(row) == row, "В названии плана есть крайние пробелы");
        importedPlans.insert(id, insertPlan(d->db, row, id));
    }
    const auto rows = doc["runs"].toArray();
    for (auto value : rows) {
        const auto row = value.toObject();
        const int id = importId(row["id"]);
        const int assetId = positive(row["asset_id"]);
        const int planId = positive(row["plan_id"]);
        const auto plan = importedPlans.value(planId);
        require(assetIds.contains(assetId) && !plan.isEmpty() && validRun(row, plan),
                "Некорректные данные или ссылки измерения № " + QString::number(id));
        const QJsonObject metadata{{"id", id}, {"asset_id", assetId}, {"plan_id", planId},
                                   {"measured_at", row["measured_at"]}, {"scenario", row["scenario"]},
                                   {"source", row["source"]}};
        // Only the four known simulator frames can be imported. This comparison
        // checks even hex syntax and every derived field, without trusting either.
        const auto frame = references.value(row["scenario"].toString()).frame;
        require(row == exchangeRow(evaluate(metadata, plan, frame), frame),
                "Кадр или расчёт не совпадает для измерения № " + QString::number(id));
        insertRun(d->db, row, frame);
    }
    tx.commit();
    return {{"imported", rows.size()}};
}

} // namespace lab
