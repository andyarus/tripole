#include "api.h"
#include "protocol.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QDebug>

namespace {
void check(bool ok, const QString& info)
{
    if (!ok) throw lab::Error{500, info};
}

QByteArray read(const QString& filename)
{
    QFile f(filename);
    check(f.open(QIODevice::ReadOnly), "Could not read " + filename);
    return f.readAll();
}

QJsonObject json(const QString& filename)
{
    const auto doc = QJsonDocument::fromJson(read(filename));
    check(doc.isObject() && !doc.object().isEmpty(), "Invalid JSON in " + filename);
    return doc.object();
}

QJsonObject changed(QJsonObject obj, const QString& key, const QJsonValue& value)
{
    obj[key] = value;
    return obj;
}

void checkPdf(const QString& file)
{
    const auto data = read(file);
    check(data.startsWith("%PDF-") && data.trimmed().endsWith("%%EOF")
          && data.contains("/Count 2") && data.contains("/ToUnicode"), "Expected a complete two-page PDF");
}

void test()
{
    QTemporaryDir temp;
    check(temp.isValid(), "Cannot create test directory");
    const QString file = temp.filePath("Протокол 2.pdf");
    const auto run = QJsonDocument::fromJson(R"({
      "id":2,"asset_id":1,"plan_id":1,"source":"demo","scenario":"O02",
      "measured_at":"2026-12-01T10:13:25.011Z","exceeded":true,
      "asset":{"id":1,"name":"ВВ-110","serial":"ВВ-110-027","site":"ПС Северная · Ячейка 04"},
      "plan":{"id":1,"name":"Контроль отключения","operation":"open","spread_us":5000,"bounce_us":600},
      "report":{"schema_version":1,"algorithm_version":1,"session_id":10,"window_us":80000,
        "operation":"open","transfer":"complete","error":null,
        "edges":[[31200,"A",0],[32100,"B",0],[37600,"C",0],[37950,"C",1],[38300,"C",0]],
        "result":{"observation":"complete","poles":{
            "A":{"status":"open","first_us":31200,"bounce_us":0},
            "B":{"status":"open","first_us":32100,"bounce_us":0},
            "C":{"status":"open","first_us":37600,"bounce_us":700}},
          "pairs_us":{"AB":900,"BC":5500,"AC":6400},"spread_us":6400,"own_us":37600}}})").object();
    const auto prior = changed(changed(run, "id", 1), "measured_at", "2026-11-30T09:00:00.000Z");
    // Legacy TRP1 reports have no operation field. Only a closing plan may accept them.
    auto closing = changed(changed(prior, "scenario", "G01"), "exceeded", false);
    closing["plan_id"] = 2;
    closing["plan"] = QJsonObject{{"id", 2}, {"name", "Контроль включения"}, {"operation", "close"},
                                  {"spread_us", 5000}, {"bounce_us", 600}};
    closing["report"] = QJsonDocument::fromJson(R"({
        "schema_version":1,"algorithm_version":1,"session_id":1,"window_us":320000,
        "transfer":"complete","error":null,"edges":[[303680,"C",1],[305280,"B",1],[306020,"A",1]],
        "result":{"observation":"complete","poles":{
            "A":{"status":"closed","first_us":306020,"bounce_us":0},
            "B":{"status":"closed","first_us":305280,"bounce_us":0},
            "C":{"status":"closed","first_us":303680,"bounce_us":0}},
          "pairs_us":{"AB":740,"BC":1600,"AC":2340},"spread_us":2340,"own_us":306020}})").object();
    QJsonArray low, high;
    for (int i = 0; i < 1000; ++i) {
        low.append(0.0);
        high.append(i == 470 ? 13.8 : 1.0);
    }
    const QJsonObject wave{{"count", 1000000}, {"start", 0}, {"end", 1000000}, {"bins", 1000},
                           {"scenario", "O02"}, {"unit", "A"}, {"min", low}, {"max", high}};

    auto reject = [&](const QJsonObject& current, const QJsonObject& previous,
                      const QJsonObject& data, int expected = 400) {
        try {
            lab::writeProtocol(file, current, previous, data);
        } catch (const lab::Error& e) {
            check(e.status == expected, "Unexpected error " + e.message);
            return;
        }
        throw lab::Error{500, "Invalid report data accepted"};
    };
    reject(run, run, wave);
    reject(prior, run, wave);
    reject(run, closing, wave);
    reject(run, changed(run, "id", 3), wave);
    const auto other = changed(prior["asset"].toObject(), "serial", "ВВ-110-028");
    reject(run, changed(prior, "asset", other), wave);
    reject(changed(run, "exceeded", false), {}, wave);
    reject(changed(run, "asset_id", 5), {}, wave);
    reject(changed(run, "source", "unknown"), {}, wave);
    reject(changed(run, "measured_at", "2026-02-30T00:00:00.000Z"), {}, wave);
    const auto report = run["report"].toObject();
    reject(changed(run, "report", changed(report, "error", "bad_crc")), {}, wave);
    auto edges = report["edges"].toArray();
    edges[4] = QJsonArray{38301, "C", 0};
    reject(changed(run, "report", changed(report, "edges", edges)), {}, wave);
    reject(run, prior, changed(wave, "scenario", "O01"));
    reject(run, prior, changed(wave, "end", 999999));
    reject(run, prior, changed(wave, "unit", "mA"));
    reject(run, prior, changed(wave, "max", QJsonArray{}));
    low[999] = 5;
    reject(run, prior, changed(wave, "min", low));
    check(QDir(temp.path()).entryList(QDir::Files | QDir::Hidden).isEmpty(), "Unexpected output");

    lab::writeProtocol(file, run, prior, wave);
    checkPdf(file);
    const auto original = read(file);
    reject(run, {}, wave, 409);
    check(original == read(file), "Existing report overwritten");

    // At *both* limits equality must pass, including for a run with no predecessor.
    auto plan = changed(changed(run["plan"].toObject(), "spread_us", 6400), "bounce_us", 700);
    plan["name"] = QString(100, QChar('W'));
    const auto equal = changed(changed(run, "plan", plan), "exceeded", false);
    const QString second = temp.filePath("equal.pdf");
    lab::writeProtocol(second, equal, {}, wave);
    checkPdf(second);
    const QString third = temp.filePath("closing.pdf");
    lab::writeProtocol(third, closing, {}, changed(wave, "scenario", "G01"));
    checkPdf(third);
    const QString fourth = temp.filePath("firmware.pdf");
    lab::writeProtocol(fourth, changed(run, "source", "firmware"), prior, wave);
    checkPdf(fourth);
    check(QDir(temp.path()).entryList(QDir::Files | QDir::Hidden).size() == 4, "Temporary file left");
}
} // namespace

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    try {
        test();
        const auto args = app.arguments();
        if (args.size() == 5) {
            const QJsonObject prior = args[2] == "-" ? QJsonObject{} : json(args[2]);
            lab::writeProtocol(args[4], json(args[1]), prior, json(args[3]));
            checkPdf(args[4]);
        } else if (args.size() != 1) {
            qCritical("Usage: lab_protocol_test [run.json previous.json|- wave.json output.pdf]");
            return 2;
        }
        qInfo("PDF acceptance OK");
        return 0;
    } catch (const lab::Error& e) {
        qCritical().noquote() << e.status << e.message;
        return 1;
    }
}
