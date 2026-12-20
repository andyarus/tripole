// Small HTTP/1.1 endpoint for the local laboratory. One request per
// connection. The simulator is a separate TCP peer, never a URL from a client.
#include "api.h"
#include "uart.h"
#include "json.h"
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QTcpSocket>
#include <QTimer>
#include <functional>
#include <limits>
#include <utility>

namespace lab {
namespace {
constexpr int MaxHeader = 16384;
constexpr int MaxBody = 8 * 1024 * 1024;
constexpr int MaxConnections = 12;
constexpr int MaxInt = (std::numeric_limits<int>::max)();

[[noreturn]] void bad(const QString& message) { throw Error{400, message}; }

Reply json(const QJsonObject& object, int status = 200)
{
    return {status, QJsonDocument(object).toJson(QJsonDocument::Compact)};
}

Reply error(int status, const QString& message)
{
    return json({{"error", message}}, status);
}

const char* reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 413: return "Content Too Large";
    case 503: return "Service Unavailable";
    default: return "Internal Server Error";
    }
}

bool digits(const QByteArray& text)
{
    if (text.isEmpty()) return false;
    for (char c : text) if (c < '0' || c > '9') return false;
    return true;
}

struct Request {
    QByteArray method;
    QUrl url;
    int size;
};

Request parseHeader(const QByteArray& header, quint16 port)
{
    const auto lines = header.split('\n');
    if (lines.size() > 65) bad("Слишком много заголовков");
    const auto first = lines.first().split(' ');
    if (first.size() != 3 || first.at(2) != "HTTP/1.1\r" ||
        (first.at(0) != "GET" && first.at(0) != "POST"))
        bad("Ожидается GET или POST по HTTP/1.1");
    const auto target = first.at(1);
    // All path segments and query values of v1 are ASCII tokens.
    if (!target.startsWith('/') || target.contains('%') || target.contains('#') ||
        target.contains("//") || target.contains('\\') || target.count('?') > 1)
        bad("Некорректный адрес");
    const auto url = QUrl::fromEncoded(target, QUrl::StrictMode);
    if (!url.isValid() || url.toEncoded() != target) bad("Некорректный адрес");

    QMap<QByteArray, QByteArray> fields;
    for (qsizetype i = 1; i < lines.size(); ++i) {
        auto line = lines.at(i);
        if (i + 1 < lines.size()) {
            if (!line.endsWith('\r')) bad("Неверный конец заголовка");
            line.chop(1);
        }
        const auto split = line.indexOf(':');
        if (split < 1) bad("Неверный заголовок");
        const auto name = line.left(split).toLower();
        for (char c : name) {
            if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-')
                bad("Неверное имя заголовка");
        }
        const auto value = line.mid(split + 1);
        for (unsigned char c : value) {
            if ((c < 32 && c != '\t') || c == 127) bad("Неверное значение заголовка");
        }
        if (fields.contains(name)) bad("Повтор заголовка");
        fields.insert(name, value.trimmed());
    }
    const auto host = fields.value("host");
    if (host != "127.0.0.1" && host != "127.0.0.1:" + QByteArray::number(port))
        bad("Разрешён только локальный адрес 127.0.0.1");
    if ((fields.contains("origin") && fields.value("origin") != "null") ||
        (fields.contains("sec-fetch-site") && fields.value("sec-fetch-site") != "same-origin"
         && fields.value("sec-fetch-site") != "none"))
        bad("Внешние источники не поддерживаются");
    if (fields.contains("transfer-encoding") || fields.contains("content-encoding") ||
        fields.contains("expect"))
        bad("Передавайте несжатое тело с известной длиной");

    const auto length = fields.value("content-length", "0");
    if (!digits(length)) bad("Неверная длина тела");
    bool ok = false;
    const qulonglong size = length.toULongLong(&ok);
    if (!ok || size > MaxBody) throw Error{413, "Размер тела превышает 8 МиБ"};
    if (first.at(0) == "POST") {
        const auto mime = fields.value("content-type").toLower().split(';');
        if (mime.first().trimmed() != "application/json" || mime.size() > 2 ||
            (mime.size() == 2 && mime.last().trimmed() != "charset=utf-8"))
            bad("Нужен Content-Type application/json в UTF-8");
        if (!size) bad("Нет тела JSON");
    } else if (size) {
        bad("У запроса GET не должно быть тела");
    }
    return {first.at(0), url, static_cast<int>(size)};
}

using Dispatch = std::function<Reply(const QByteArray&, const QUrl&, const QByteArray&)>;

class Connection final : public QObject {
public:
    Connection(QTcpSocket* socket, Dispatch dispatch)
        : QObject(socket), socket_(socket), dispatch_(std::move(dispatch))
    {
        socket->setReadBufferSize(65536);
        connect(socket, &QTcpSocket::readyRead, this, [this] { receive(); });
        timer_.setSingleShot(true);
        timer_.setTimerType(Qt::PreciseTimer);
        connect(&timer_, &QTimer::timeout, this, [this] {
            if (done_) socket_->abort();
            else finish(error(408, "Истекло время приёма запроса"));
        });
        timer_.start(5000); // Absolute deadline, including fragmented headers.
        if (socket->bytesAvailable()) receive();
    }
private:
    void receive()
    {
        if (done_) return;
        try {
            if (timer_.remainingTime() == 0) throw Error{408, "Истекло время приёма запроса"};
            buffer_.append(socket_->readAll());
            if (request_.method.isEmpty()) {
                const auto boundary = buffer_.indexOf("\r\n\r\n");
                if (boundary > MaxHeader || (boundary < 0 && buffer_.size() > MaxHeader + 3))
                    throw Error{413, "Слишком длинный заголовок"};
                if (boundary < 0) return;
                request_ = parseHeader(buffer_.left(boundary), socket_->localPort());
                buffer_.remove(0, boundary + 4);
            }
            if (buffer_.size() < request_.size) return;
            if (buffer_.size() > request_.size) bad("Лишние байты после запроса");
            finish(dispatch_(request_.method, request_.url, buffer_));
        } catch (const Error& e) {
            finish(error(e.status, e.message));
        } catch (...) {
            finish(error(500, "Ошибка обработки запроса"));
        }
    }

    void finish(const Reply& result)
    {
        done_ = true;
        timer_.start(5000); // Bound lifetime for a peer that does not read.
        const QByteArray header = "HTTP/1.1 " + QByteArray::number(result.status) + ' ' +
            reason(result.status) + "\r\nContent-Type: " + result.type +
            "\r\nContent-Length: " + QByteArray::number(result.body.size()) +
            "\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff"
            "\r\nCross-Origin-Resource-Policy: same-origin\r\nConnection: close\r\n\r\n";
        socket_->write(header);
        socket_->write(result.body);
        socket_->disconnectFromHost();
    }

    QTcpSocket* socket_;
    Dispatch dispatch_;
    QTimer timer_;
    Request request_{};
    QByteArray buffer_;
    bool done_ = false;
};

int number(const QString& value, int minValue, int maxValue)
{
    bool ok = false;
    const auto parsed = value.toInt(&ok);
    if (!ok || !digits(value.toLatin1()) || parsed < minValue || parsed > maxValue)
        bad("Недопустимое целое число");
    return parsed;
}

class Params {
public:
    explicit Params(const QUrl& url)
    {
        if (!url.hasQuery()) return;
        for (const auto& part : url.query().split('&')) {
            const auto pair = part.split('=');
            if (pair.size() != 2 || pair.first().isEmpty() || pair.last().isEmpty() ||
                fields_.contains(pair.first())) bad("Пустой или повторяющийся параметр");
            fields_.insert(pair.first(), pair.last());
        }
    }
    int get(const QString& key, int low, int high, int fallback)
    {
        return fields_.contains(key) ? number(fields_.take(key), low, high) : fallback;
    }
    QString format()
    {
        const auto value = fields_.take("format");
        if (value != "csv" && value != "json") bad("Выберите csv или json");
        return value;
    }
    void finish() const
    {
        if (!fields_.isEmpty()) bad("Неизвестный параметр запроса");
    }
private:
    QMap<QString, QString> fields_;
};

QJsonObject flatObject(const QByteArray& bytes)
{
    const auto object = strictObject(bytes);
    for (const auto v : object) {
        if (!v.isString() && !v.isDouble()) bad("Ожидается строка или число");
    }
    return object;
}

QJsonObject lookup(const QJsonObject& collection, int id)
{
    const auto items = collection.value("items").toArray();
    for (const auto& item : items) {
        const auto obj = item.toObject();
        if (obj.value("id").toInt() == id) return obj;
    }
    throw Error{404, "Объект или программа не найдены"};
}
} // namespace

HttpServer::HttpServer(Store& db, quint16 devicePort, Uart& uart) : uart_(uart), db_(db), port_(devicePort)
{
    connect(this, &QTcpServer::newConnection, this, [this] {
        while (auto* socket = nextPendingConnection()) {
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            if (socket->peerAddress() != QHostAddress::LocalHost ||
                findChildren<QTcpSocket*>(QString(), Qt::FindDirectChildrenOnly).size() > MaxConnections) {
                socket->abort();
                continue;
            }
            new Connection(socket, [this](const auto& method, const auto& url, const auto& body) {
                return route(method, url, body);
            });
        }
    });
}

Reply HttpServer::route(const QByteArray& method, const QUrl& url, const QByteArray& body)
{
    const QString prefix = "/api/v1/";
    const auto path = url.path();
    if (!path.startsWith(prefix)) throw Error{404, "Неизвестный маршрут"};
    const auto route = path.mid(prefix.size());
    Params query(url);
    if (method == "POST") {
        query.finish();
        const auto obj = flatObject(body);
        if (route == "assets") return json(db_.addAsset(obj), 201);
        if (route == "plans") return json(db_.addPlan(obj), 201);
        if (route == "firmware/command") return json(uart_.command(obj), 201);
        if (route == "firmware/save") return json(uart_.save(db_, obj), 201);
        if (route == "import") return json(db_.importData(obj), 201);
        if (route == "runs") {
            const int assetId = obj.value("asset_id").toInt();
            const int planId = obj.value("plan_id").toInt();
            const auto scenario = obj.value("scenario").toString();
            if (obj.size() != 3 || assetId <= 0 || planId <= 0 ||
                (scenario != "O01" && scenario != "O02" && scenario != "G01" && scenario != "G02"))
                bad("Проверьте объект, программу и сценарий");
            lookup(db_.assets(), assetId);
            const auto plan = lookup(db_.plans(), planId);
            if (plan.value("operation").toString() != (scenario.startsWith('O') ? "open" : "close"))
                bad("Сценарий не соответствует программе");
            if (port_ == 0) throw Error{503, "Симулятор не подключён"};
            const auto frame = readFrame(port_, scenario);
            return json(db_.record(obj, frame), 201);
        }
    } else if (route == "runs") {
        const int asset = query.get("asset_id", 1, MaxInt, 0);
        const int limit = query.get("limit", 1, 200, 100);
        const int offset = query.get("offset", 0, MaxInt, 0);
        query.finish();
        return json(db_.runs(asset, limit, offset));
    } else if (route.startsWith("runs/")) {
        const auto parts = route.split('/');
        const bool curve = parts.size() == 3 && parts.at(2) == "wave";
        if (parts.size() != 2 && !curve) throw Error{404, "Неизвестный маршрут"};
        const int id = number(parts.at(1), 1, MaxInt);
        if (curve) {
            const int start = query.get("start", 0, 999999, 0);
            const int end = query.get("end", start + 1, 1000000, 1000000);
            const int bins = query.get("bins", 1, qMin(4096, end - start), 1000);
            query.finish();
            if (bins > end - start) bad("Диапазон короче числа столбцов");
            return json(wave(db_.run(id), start, end, bins));
        }
        query.finish();
        return json(db_.run(id));
    } else if (route == "export") {
        const auto format = query.format();
        query.finish();
        return {200, db_.dump(format), format == "csv" ?
                "text/csv; charset=utf-8" : "application/json; charset=utf-8"};
    } else {
        query.finish();
        if (route == "firmware") return json(uart_.status());
        if (route == "health") return json({{"status","ok"}, {"version", "0.4.0"}});
        if (route == "assets") return json(db_.assets());
        if (route == "plans") return json(db_.plans());
    }
    throw Error{404, "Неизвестный маршрут"};
}
} // namespace lab
