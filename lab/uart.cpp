#include "uart.h"
#include "api.h"
#include "tripole/codec.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QTime>
#include <QTimer>
#include <QTcpSocket>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <deque>

namespace lab {
namespace {
constexpr int Header = 16;
constexpr int StatsBytes = 58 * 4;
constexpr int DataAge = 900, StatsAge = 1800, FragmentAge = 650; // мс на часах хоста
const QByteArray Magic("TP04");
const QStringList Scenarios{"O01","O02","G01","G02"};
const QStringList TaskNames{"acquire","filter","encode","uart","diagnostics"};
const QStringList QueueNames{"raw","filtered","tx","commands","diagnostic"};
const std::array<const char*, 18> Fields = {{
    nullptr, "uptime_ms", "tick_hz", "flash_used", "ram_used", "flash_total", "ram_total",
    "dropped", "watchdogs", "faults", "noise", "rx_irqs", "bad_commands", nullptr,
    "generated", "transmitted", "commands", "min_stack"
}};

QJsonObject emptyStats()
{
    QJsonObject data{{"tasks", QJsonArray{}}, {"queues", QJsonArray{}}, {"version", ""}, {"scenario", ""}};
    for (const auto* key : Fields)
        if (key) data[key] = QJsonValue::Null;
    return data;
}

// Все значения в отчёте принадлежат одному пакету. Неверное поле
// аннулирует весь отчёт, включая разрешение на сохранение измерения.
QJsonObject parseStats(const QByteArray& bytes)
{
    std::array<quint32, 58> v{};
    qFromBigEndian<quint32>(bytes.constData(), v.size(), v.data());
    if (v[0] != 0x00000400 || !v[2] || v[2] > 1000000 ||
        !v[3] || v[3] > v[5] || !v[4] || v[4] > v[6] || v[5] != 262144 || v[6] != 65536 ||
        v[9] > 31 || v[13] < 1 || v[13] > 4) return {};
    QJsonObject data{{"version", "0.4.0"}, {"scenario", Scenarios.at(v[13] - 1)}};
    for (size_t i = 0; i < Fields.size(); ++i)
        if (Fields[i]) data[Fields[i]] = qint64(v[i]);

    QJsonArray tasks, queues;
    quint32 spare = v[6], stacks = 0;
    for (int i = 0; i < 5; ++i) {
        const auto* t = v.data() + 18 + 5*i;
        if (t[0] >= 32 || !t[1] || t[1] > v[4] || t[2] > t[1]) return {};
        stacks += t[1];
        spare = std::min(spare, t[2]);
        tasks.append(QJsonObject{{"name", TaskNames.at(i)}, {"priority", qint64(t[0])},
            {"stack_bytes", qint64(t[1])}, {"free_min_bytes", qint64(t[2])},
            {"runs", qint64(t[3])}, {"age_ms", qint64(t[4])}});
        const auto* q = v.data() + 43 + 3*i;
        if (!q[1] || q[1] > v[4] || q[0] > q[2] || q[2] > q[1]) return {};
        queues.append(QJsonObject{{"name", QueueNames.at(i)}, {"depth", qint64(q[0])},
                                  {"capacity", qint64(q[1])}, {"peak", qint64(q[2])}});
    }
    if (spare != v[17] || stacks > v[4]) return {};
    data["tasks"] = tasks;
    data["queues"] = queues;
    return data;
}

// В обоих местах вызова уже известны сигнатура и наличие полного заголовка.
int payloadSize(const char* p)
{
    if (p[5] != 1 || !qFromBigEndian<quint32>(p + 8)) return 0;
    const auto n = qFromBigEndian<quint16>(p + 6);
    if (p[4] == 1 && (n == 42 || n == 54)) return n;
    if (p[4] == 2 && n == StatsBytes) return n;
    return 0;
}

bool correctCrc(const char* bytes, int payload)
{
    const auto* p = reinterpret_cast<const uint8_t*>(bytes);
    return trp_crc32(p, 12, p + Header, size_t(payload)) == qFromBigEndian<quint32>(p + 12);
}

qsizetype nextComplete(const QByteArray& input)
{
    // Между первым обрывом и целым пакетом возможны другие обрывы и ложные TP04.
    for (auto pos = input.indexOf(Magic, 1); pos >= 0; pos = input.indexOf(Magic, pos + 1)) {
        if (input.size() - pos < Header) break;
        const char* p = input.constData() + pos;
        const auto n = payloadSize(p);
        if (n && input.size() - pos >= Header + n && correctCrc(p, n)) return pos;
    }
    return -1;
}

// Счётчики обоих потоков независимы. Ноль зарезервирован под «нет пакета».
struct Sequence {
    quint32 last = 0;
    qint64 lost = 0;

    bool accept(quint32 next)
    {
        if (last) {
            const auto step = next > last ? next - last : (UINT32_MAX - last) + next;
            if (step > UINT32_MAX / 2) return false; // повтор или возврат назад
            lost += step - 1;
        }
        last = next;
        return true;
    }
};
} // namespace

struct Uart::Impl final : QObject {
    explicit Impl(quint16 p) : port(p)
    {
        if (!port) return;
        clock.start();
        socket.setReadBufferSize(4096);
        connect(&socket, &QTcpSocket::connected, this, [this] {
            if (everConnected) ++reconnects;
            everConnected = true;
            log("info", "UART подключён, ожидается отчёт");
        });
        connect(&socket, &QTcpSocket::disconnected, this, [this] {
            if (!input.isEmpty()) reject("Обрыв на середине пакета");
            input.clear();
            data.last = diagnostics.last = 0;
            restart = {};
            samples.clear();
            stats = {};
            active = {};
            desired.clear();
            paused = awaitingReport = false;
            log("error", "Соединение с UART потеряно");
        });
        connect(&socket, &QTcpSocket::readyRead, this, [this] { receive(); });
        connect(&timer, &QTimer::timeout, this, [this] {
            const bool discarded = discardBacklog();
            lastTick = clock.elapsed();
            if (discarded) return;
            expire();
            if (socket.state() == QAbstractSocket::UnconnectedState && clock.elapsed() >= retryAt) {
                retryAt = clock.elapsed() + 500;
                socket.connectToHost(QHostAddress::LocalHost, port);
            }
        });
        timer.start(100);
        socket.connectToHost(QHostAddress::LocalHost, port);
    }

    ~Impl() override { socket.disconnect(this); }

    const quint16 port;
    QElapsedTimer clock;
    QTimer timer;
    QTcpSocket socket;
    QByteArray input;
    Sequence data, diagnostics;
    quint32 lastUptime = 0;
    struct RestartProbe { quint32 seq, uptime; qint64 at; } restart{};
    qint64 received = 0, invalid = 0, crcErrors = 0, duplicates = 0, reconnects = 0;
    qint64 measurementAt = 0, statsAt = 0, fragmentAt = 0, retryAt = 0, lastTick = 0;
    std::deque<qint64> samples;
    QJsonArray events;
    QJsonObject stats;
    bool paused = false, awaitingReport = false, saved = false, everConnected = false;
    QString desired;
    struct Measurement { QByteArray frame; QString name; } active;

    void log(const QString& kind, const QString& message)
    {
        if (events.size() >= 24) events.removeLast();
        events.prepend(QJsonObject{{"at", QTime::currentTime().toString("HH:mm:ss")},
                                   {"kind", kind}, {"message", message}});
    }

    bool connected() const { return socket.state() == QAbstractSocket::ConnectedState; }
    bool discardBacklog()
    {
        // Готовность сокета может прийти раньше события таймера после долгой
        // блокировки цикла Qt. У накопившихся байтов нет меток времени приёма.
        if (!connected() || clock.elapsed() - lastTick < DataAge) return false;
        socket.abort();
        log("error", "Задержка обработки, буфер UART сброшен");
        return true;
    }

    bool live() const { return connected() && !stats.isEmpty(); }
    bool ready() const
    {
        return live() && input.isEmpty() && !paused && !awaitingReport
            && !stats["faults"].toInt() && !active.name.isEmpty()
            && stats["scenario"].toString() == active.name && desired.isEmpty();
    }

    void reject(const QString& message, bool crc = false)
    {
        restart = {};
        if (crc) ++crcErrors;
        else ++invalid;
        active = {};
        log("error", message);
    }

    void expire()
    {
        const auto now = clock.elapsed();
        if (!input.isEmpty() && now - fragmentAt >= FragmentAge) {
            reject("Тайм-аут неполного пакета");
            input.clear();
        }
        if (!active.frame.isEmpty() && now - measurementAt >= DataAge) {
            active = {};
            log("error", "Нет свежего измерения");
        }
        if (!stats.isEmpty() && now - statsAt >= StatsAge) {
            stats = {};
            active = {};
            log("error", "Телеметрия устарела");
        }
        while (!samples.empty() && now - samples.front() > 3000) samples.pop_front();
    }

    double frequency() const
    {
        if (samples.size() < 2 || clock.elapsed() - samples.back() >= DataAge) return 0;
        const auto elapsed = samples.back() - samples.front();
        return elapsed ? (samples.size() - 1) * 1000.0 / elapsed : 0;
    }

    bool advance(Sequence& stream, quint32 seq)
    {
        const auto before = stream.lost;
        if (!stream.accept(seq)) {
            ++duplicates;
            active = {};
            log("error", "Повтор или старый номер пакета");
            return false;
        }
        if (stream.lost != before)
            log("error", QString(&stream == &data ? "Пропущено измерений: %1" : "Пропущено отчётов: %1")
                             .arg(stream.lost - before));
        return true;
    }

    // system_reset в QEMU не обязательно закрывает сокет UART. Новый отсчёт
    // начинаем только в новом соединении. Старые отчёты не публикуем.
    void checkRestart(quint32 seq, quint32 uptime)
    {
        const auto now = clock.elapsed();
        if (now - statsAt < StatsAge || seq >= diagnostics.last || uptime >= lastUptime) {
            restart = {};
            return;
        }
        if (restart.seq && seq == restart.seq + 1 && uptime > restart.uptime &&
            now - restart.at < StatsAge) {
            input.clear();
            socket.abort();
            log("info", "Возможный перезапуск устройства, повторное подключение");
            return;
        }
        restart = {seq, uptime, now};
    }

    void report(quint32 seq, const QByteArray& body)
    {
        const auto next = parseStats(body);
        if (next.isEmpty()) {
            stats = {};
            reject("Неверные поля телеметрии");
            return;
        }
        // Старое время с новым номером не доказывает прогресс ядра.
        // Разность по модулю 2^32 учитывает перенос uptime через ~49 суток.
        const auto uptime = quint32(next["uptime_ms"].toInteger());
        Sequence probe = diagnostics;
        if (diagnostics.last && probe.accept(seq) &&
            (uptime == lastUptime || uptime - lastUptime > UINT32_MAX / 2)) {
            stats = {};
            reject("Неверное время работы устройства");
            return;
        }
        if (!advance(diagnostics, seq)) {
            checkRestart(seq, uptime);
            return;
        }
        restart = {};
        lastUptime = uptime;
        const bool first = stats.isEmpty();
        if (first) log("ok", "Получен отчёт FreeRTOS");
        const int mask = next["faults"].toInt();
        if (mask != stats.value("faults").toInt()) {
            log(mask ? "error" : "ok", mask ? "Watchdog: нет прогресса задач" : "Задачи восстановлены");
            active = {};
        }
        const auto drops = next["dropped"].toInteger() - stats.value("dropped").toInteger();
        if (!first && drops > 0)
            log("error", QString("Устройство отбросило сообщений: %1").arg(drops));
        if (next["min_stack"].toInt() < 128 && (first || stats["min_stack"].toInt() >= 128))
            log("error", "Запас стека ниже 128 байт");
        if (next["scenario"].toString() == desired) desired.clear();
        stats = next;
        awaitingReport = false;
        statsAt = clock.elapsed();
    }

    void measurement(quint32 seq, const QByteArray& body)
    {
        trp_header header{};
        const auto result = trp_check_frame(reinterpret_cast<const uint8_t*>(body.constData()),
                                            size_t(body.size()), &header);
        if (result == TRP_BAD_CRC) return reject("Ошибка CRC измерения", true);
        const auto name = frameScenario(body);
        if (result != TRP_OK || name.isEmpty()) return reject("Неверное содержимое измерения");
        if (!advance(data, seq)) return;
        ++received;
        measurementAt = clock.elapsed();
        if (samples.size() == 64) samples.pop_front();
        samples.push_back(measurementAt);
        active = {body, name};
        saved = false;
    }

    // Сохраняем до трёх байт префикса на границе двух чтений.
    void align(int from)
    {
        const auto at = input.indexOf(Magic, from);
        if (at >= 0) {
            input.remove(0, at);
            return;
        }
        int keep = 3;
        while (keep && !input.endsWith(Magic.left(keep))) --keep;
        input = input.right(keep);
    }

    void receive()
    {
        if (discardBacklog()) return;
        expire();
        if (input.isEmpty()) fragmentAt = clock.elapsed();
        input += socket.readAll(); // Qt ограничен 4096 байтами, остаток меньше одного пакета.
        while (input.size() >= 4) {
            if (!input.startsWith(Magic)) {
                reject("Потеря синхронизации UART");
                align(1);
            }
            if (input.size() < Header) return;
            const auto* p = input.constData();
            const int type = p[4];
            const int n = payloadSize(p);
            const auto seq = qFromBigEndian<quint32>(p+8);
            if (!n) {
                reject("Неверный заголовок UART");
                align(1);
                continue;
            }
            if (input.size() < Header+n) {
                // При усечении длинного отчёта за ним может уже лежать целое
                // измерение. Не ждём заполнения объявленных 232 байт мусором.
                const auto next = nextComplete(input);
                if (next < 0) return;
                reject("Неполный пакет UART");
                input.remove(0, next);
                fragmentAt = clock.elapsed();
                continue;
            }
            if (!correctCrc(p, n)) {
                const auto next = input.indexOf(Magic, 1);
                if (next > 0 && next < Header+n) reject("Неполный пакет UART");
                else reject("Ошибка CRC пакета UART", true);
                align(1);
            } else {
                const auto body = input.mid(Header, n);
                input.remove(0, Header+n);
                if (type == 1) measurement(seq, body);
                else report(seq, body);
            }
            fragmentAt = clock.elapsed();
        }
    }
};

Uart::Uart(quint16 port) : d(std::make_unique<Impl>(port)) {}
Uart::~Uart() = default;

QJsonObject Uart::status()
{
    if (d->port) d->expire();
    auto state = d->live() ? d->stats : emptyStats();
    state["enabled"] = d->port != 0;
    state["connected"] = d->connected();
    state["live"] = d->live();
    state["seq"] = qint64(d->data.last);
    state["diag_seq"] = qint64(d->diagnostics.last);
    state["rate_hz"] = d->frequency();
    state["received"] = d->received;
    state["crc_errors"] = d->crcErrors;
    state["lost"] = d->data.lost;
    state["diag_lost"] = d->diagnostics.lost;
    state["invalid"] = d->invalid;
    state["duplicates"] = d->duplicates;
    state["reconnects"] = d->reconnects;
    state["can_save"] = d->ready() && !d->saved;
    state["latest"] = d->active.name;
    state["events"] = d->events;
    return state;
}

QJsonObject Uart::command(const QJsonObject& body)
{
    const auto command = body["command"].toString();
    if (body.size() != 1 || command.size() != 1 || !QStringLiteral("1234ctbhr").contains(command))
        throw Error{400, "Неизвестная команда стенда"};
    if (!d->connected() || d->socket.bytesToWrite() >= 16 || d->socket.write(command.toLatin1()) != 1)
        throw Error{503, "UART не готов к отправке"};
    d->active = {};
    if (command == "h") d->paused = true;
    if (command == "r") {
        d->paused = false;
        d->awaitingReport = true; // Дождаться следующего отчёта от диагностики.
    }
    if (command.at(0).isDigit()) d->desired = Scenarios.at(command.toInt() - 1);
    d->log("info", "Команда UART отправлена: " + command);
    return {{"sent", true}};
}

QJsonObject Uart::save(Store& store, const QJsonObject& body)
{
    if (body.size() != 2 || body["asset_id"].toInt() < 1 || body["plan_id"].toInt() < 1)
        throw Error{400, "Укажите объект и план"};
    if (d->port) d->expire();
    if (!d->ready()) throw Error{503, "Нет свежего измерения с устройства"};
    if (d->saved) throw Error{409, "Этот пакет уже сохранён"};
    auto request = body;
    request["scenario"] = d->active.name;
    const auto run = store.record(request, d->active.frame, "firmware");
    d->saved = true;
    d->log("ok", QString("Кадр %1 сохранён в журнале").arg(d->data.last));
    return run;
}
} // namespace lab
