#include "protocol.h"
#include "api.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QPainter>
#include <QPainterPath>
#include <QPdfWriter>
#include <QTemporaryFile>

#include <algorithm>
#include <array>
#include <cmath>

namespace lab {
namespace {
constexpr int bins = 1000;

struct Pole {
    QString name;
    QList<int> times;
    int first() const { return times.first(); }
    int bounce() const { return times.last() - first(); }
};

struct Run {
    QJsonObject asset, plan;
    int id, session, window, spreadLimit, bounceLimit;
    QString scenario, source;
    QDateTime date;
    bool opening;
    std::array<Pole, 3> poles{{{"A", {}}, {"B", {}}, {"C", {}}}};
    int first, own, spread, bounce;

    bool exceeded() const { return spread > spreadLimit || bounce > bounceLimit; }
    QString operation() const { return opening ? "Отключение" : "Включение"; }
    QString timestamp() const { return date.toString("dd.MM.yyyy   HH:mm:ss.zzz 'UTC'"); }
};

void require(bool valid, const QString& message = "Данные протокола не согласуются с кадром")
{
    if (!valid)
        throw Error{400, message};
}

void checkField(const QJsonValue& value, int length = 100)
{
    const QString text = value.toString();
    require(!text.trimmed().isEmpty() && text.size() <= length && text.isValidUtf16(),
            "Проверьте реквизиты протокола");
    for (const QChar c : text)
        require(c.category() != QChar::Other_Control && c.category() != QChar::Separator_Line
                && c.category() != QChar::Separator_Paragraph && c.category() != QChar::Other_Format,
                "Недопустимый символ в реквизитах протокола");
}

// Reconstruct timings from the original edges before trusting the summary.
Run checkedRun(const QJsonObject& run)
{
    Run r{};
    r.asset = run["asset"].toObject();
    r.plan = run["plan"].toObject();
    r.id = run["id"].toInt();
    require(r.id > 0 && r.asset["id"].toInt() > 0 && r.plan["id"].toInt() > 0
            && run["asset_id"] == r.asset["id"] && run["plan_id"] == r.plan["id"],
            "Неверная ссылка на выключатель или план");
    checkField(r.asset["name"]);
    checkField(r.asset["serial"], 64);
    checkField(r.asset["site"]);
    checkField(r.plan["name"]);
    r.date = QDateTime::fromString(run["measured_at"].toString(), Qt::ISODateWithMs);
    require(r.date.isValid() && run["measured_at"] == r.date.toUTC().toString(Qt::ISODateWithMs),
            "Неверная дата измерения");
    r.source = run["source"].toString();
    require(r.source == "demo" || r.source == "modbus" || r.source == "import" || r.source == "firmware",
            "Неизвестный источник измерения");
    r.scenario = run["scenario"].toString();
    r.opening = r.scenario == "O01" || r.scenario == "O02";
    require(r.opening || r.scenario == "G01" || r.scenario == "G02", "Неизвестный сценарий");
    r.spreadLimit = r.plan["spread_us"].toInt();
    r.bounceLimit = r.plan["bounce_us"].toInt();
    require(r.spreadLimit > 0 && r.spreadLimit <= 1000000
            && r.bounceLimit > 0 && r.bounceLimit <= 1000000, "Некорректные пороги плана");

    const auto report = run["report"].toObject();
    const auto result = report["result"].toObject();
    r.session = report["session_id"].toInt();
    r.window = report["window_us"].toInt();
    require(report["schema_version"].toInt() == 1 && report["algorithm_version"].toInt() == 1
            && report["transfer"] == "complete" && report["error"].isNull()
            && result["observation"] == "complete", "Требуется полный кадр без ошибок");
    const QString operation = r.opening ? "open" : "close";
    require(r.plan["operation"] == operation && (report["operation"] == operation
            || (!r.opening && !report.contains("operation"))), "Операция не совпадает с планом");
    require(r.session == (r.opening ? 8 : 0) + r.scenario.right(1).toInt()
            && r.window == (r.opening ? 80000 : 320000), "Кадр не соответствует сценарию");

    const auto edges = report["edges"].toArray();
    require(edges.size() == (r.scenario.endsWith('1') ? 3 : 5));
    int last = -1;
    for (const auto& value : edges) {
        const auto e = value.toArray();
        require(e.size() == 3);
        const int t = e.at(0).toInt(-1);
        auto pole = std::find_if(r.poles.begin(), r.poles.end(),
                                 [&e](const Pole& p) { return e.at(1) == p.name; });
        require(pole != r.poles.end() && t >= 0 && t >= last && t <= r.window);
        require(pole->times.isEmpty() || t > pole->times.last());
        const int nextState = (pole->times.size() % 2 == 0) ? !r.opening : r.opening;
        require(e.at(2).toInt(-1) == nextState);
        pole->times.append(t);
        last = t;
    }
    const auto values = result["poles"].toObject();
    const auto pairs = result["pairs_us"].toObject();
    require(values.size() == 3 && pairs.size() == 3);
    r.first = r.window;
    for (const auto& p : r.poles) {
        require(p.times.size() % 2 == 1);
        const auto pole = values[p.name].toObject();
        require(pole["status"] == (r.opening ? "open" : "closed")
                && pole["first_us"].toInt(-1) == p.first()
                && pole["bounce_us"].toInt(-1) == p.bounce());
        r.first = std::min(r.first, p.first());
        r.own = std::max(r.own, p.first());
        r.bounce = std::max(r.bounce, p.bounce());
    }
    for (const auto& a : r.poles)
        for (const auto& b : r.poles)
            if (a.name < b.name)
                require(pairs[a.name + b.name].toInt(-1) == std::abs(a.first() - b.first()));
    r.spread = r.own - r.first;
    require(result["spread_us"].toInt(-1) == r.spread && result["own_us"].toInt(-1) == r.own
            && run["exceeded"].isBool() && run["exceeded"].toBool() == r.exceeded());
    return r;
}

struct Wave {
    QJsonArray low, high;
    double minimum = 16, maximum = -16;

    explicit Wave(const QJsonObject& data)
        : low(data["min"].toArray()), high(data["max"].toArray())
    {
        require(data["count"].toInt() == 1000000 && data["start"].toInt(-1) == 0
                && data["end"].toInt() == 1000000 && data["bins"].toInt() == bins
                && low.size() == bins && high.size() == bins && data["unit"] == "A",
                "Нужна полная осциллограмма в 1 000 интервалов");
        for (int i = 0; i < bins; ++i) {
            const double a = low.at(i).toDouble(17), b = high.at(i).toDouble(-17);
            require(a >= -16 && b <= 16 && a <= b, "Неверные границы тока на осциллограмме");
            minimum = std::min(minimum, a);
            maximum = std::max(maximum, b);
        }
    }
};

QString ms(int us)
{
    return QString::number(us / 1000.0, 'f', 3).replace('.', ',');
}

QString delta(int us)
{
    return (us > 0 ? "+" : "") + ms(us);
}

const QColor ink("#172d41"), muted("#476478"), teal("#006e73"), orange("#a5460b");
const QColor rule("#cfdee4"), tint("#edf4f6"), white("#ffffff");
const std::array<QColor, 3> traces{{teal, QColor("#335f9d"), QColor("#75458b")}};

// Coordinates in half-points on an A4 page at 144 dpi.
struct Page {
    QPainter& p;
    const Run& r;

    void rect(int x, int y, int w, int h, QColor color)
    {
        p.fillRect(QRect(x, y, w, h), color);
    }

    void line(double x, double y, double x1, double y1, QColor color = rule, double width = 1.5)
    {
        p.setPen(QPen(color, width));
        p.drawLine(QPointF(x, y), QPointF(x1, y1));
    }

    // Anchor horizontally and centre vertically. Keep the text searchable.
    void text(double x, double y, const QString& value, int size = 21, QColor color = ink,
              bool bold = false, Qt::Alignment align = Qt::AlignLeft)
    {
        QFont font;
        font.setFamilies({"Segoe UI", "Noto Sans", "DejaVu Sans"});
        font.setPixelSize(size);
        font.setBold(bold);
        p.setFont(font);
        p.setPen(color);
        const QFontMetricsF fm = p.fontMetrics();
        if (align == Qt::AlignRight) x -= fm.horizontalAdvance(value);
        if (align == Qt::AlignHCenter) x -= fm.horizontalAdvance(value) / 2;
        p.drawText(QPointF(x, y + (fm.ascent() - fm.descent()) / 2), value);
    }

    void field(int y, const QString& label, const QString& value)
    {
        text(72, y, label, 19, muted);
        const QRect area(284, y - 26, 834, 52);
        const int flags = Qt::AlignVCenter | Qt::TextWrapAnywhere | Qt::TextWordWrap;
        QFont font = p.font();
        for (int size = 22; size >= 12; --size) {
            font.setPixelSize(size);
            p.setFont(font);
            if (p.boundingRect(area, flags, value).height() <= area.height()) {
                p.setPen(ink);
                p.drawText(area, flags, value);
                return;
            }
        }
        throw Error{400, "Реквизиты не помещаются в протокол"};
    }

    void header(int page)
    {
        for (int i = 0; i < 3; ++i)
            rect(72 + i * 14, 78 - i * 9, 8, 18 + i * 9, teal);
        text(131, 79, "ТРИ ПОЛЮСА", 22, teal, true);
        text(316, 79, "0.4.0", 19, muted);
        text(1118, 79, "ДЕМОНСТРАЦИОННЫЕ ДАННЫЕ", 18, muted, true, Qt::AlignRight);
        line(72, 117, 1118, 117);
        line(72, 1552, 1118, 1552);
        text(72, 1596, QString("Протокол № %1    /    %2    /    %3").arg(r.id).arg(r.scenario, r.operation()),
             19, muted);
        text(1118, 1596, QString("Лист %1 из 2").arg(page), 19, ink, true, Qt::AlignRight);
    }

    void metrics()
    {
        rect(72, 475, 1046, 179, ink);
        auto metric = [&](int x, const QString& label, int value, int limit) {
            const bool over = limit && value > limit;
            text(x, 514, label, 21, QColor("#dce9ef"));
            const QColor color = over ? QColor("#ffbd82") : white;
            text(x, 566, ms(value) + " мс", 36, color, true);
            const auto detail = !limit ? QString("До последнего полюса") :
                ((over ? "Выше порога " : "Порог ") + ms(limit) + " мс");
            text(x, 618, detail, 18, over ? color : QColor("#a7dfdc"));
        };
        line(421, 505, 421, 625, QColor("#445b6e"));
        line(770, 505, 770, 625, QColor("#445b6e"));
        metric(98, "Разновременность", r.spread, r.spreadLimit);
        metric(447, "Макс. дребезг", r.bounce, r.bounceLimit);
        metric(796, "Собственное время", r.own, 0);
    }

    void contacts()
    {
        text(72, 725, "Результаты по полюсам", 29, ink, true);
        text(1118, 725, r.exceeded() ? "Есть превышения" : "В пределах плана",
             22, r.exceeded() ? orange : teal, true, Qt::AlignRight);
        rect(72, 769, 1046, 59, tint);
        text(96, 798, "Полюс", 19, muted, true);
        text(437, 798, "Первый переход, мс", 19, muted, true, Qt::AlignRight);
        text(711, 798, "Последний переход, мс", 19, muted, true, Qt::AlignRight);
        text(915, 798, "Дребезг, мс", 19, muted, true, Qt::AlignRight);
        text(1094, 798, "Контакт", 19, muted, true, Qt::AlignRight);
        for (int i = 0; i < 3; ++i) {
            const int y = 860 + i * 62;
            const auto& pole = r.poles[i];
            text(96, y, pole.name, 23, traces[i], true);
            text(437, y, ms(pole.first()), 22, ink, false, Qt::AlignRight);
            text(711, y, ms(pole.times.last()), 22, ink, false, Qt::AlignRight);
            const bool over = pole.bounce() > r.bounceLimit;
            text(915, y, (over ? "↑  " : "") + ms(pole.bounce()), 22,
                 over ? orange : ink, over, Qt::AlignRight);
            text(1094, y, r.opening ? "Разомкнут" : "Замкнут", 20, ink, false, Qt::AlignRight);
            line(72, y + 31, 1118, y + 31);
        }
        text(72, 1057, "Разница по парам", 20, muted);
        int x = 462;
        for (const auto& a : r.poles)
            for (const auto& b : r.poles)
                if (a.name < b.name) {
                    text(x, 1057, a.name + b.name + "   " + ms(std::abs(a.first() - b.first())) + " мс",
                         20, ink, true, Qt::AlignHCenter);
                    x += 260;
                }
    }

    void comparison(const Run* previous)
    {
        if (!previous) {
            text(72, 1140, "Сравнение с предыдущим измерением", 29, ink, true);
            text(72, 1204, "Нет более ранней записи для этого выключателя и операции.", 22, muted);
            text(72, 1306, "Как читать результаты", 22, ink, true);
            text(72, 1355, "Разновременность — разница между первым и последним сработавшим полюсом.");
            text(72, 1398, "Дребезг — время между первым и последним переходами одного полюса.");
            text(72, 1441, "Превышением считается только значение строго выше порога плана.");
            return;
        }
        const auto& prev = *previous;
        text(72, 1140, "Сравнение измерений", 29, ink, true);
        text(1118, 1140, "Разница = сейчас − ранее", 19, muted, false, Qt::AlignRight);
        text(72, 1193, QString("Предыдущее измерение № %1    /    %2    /    План № %3")
             .arg(prev.id).arg(prev.timestamp()).arg(prev.plan["id"].toInt()), 19, muted);
        rect(72, 1232, 1046, 54, tint);
        text(96, 1259, "Показатель", 19, muted, true);
        text(592, 1259, "Ранее, мс", 19, muted, true, Qt::AlignRight);
        text(850, 1259, "Сейчас, мс", 19, muted, true, Qt::AlignRight);
        text(1094, 1259, "Разница, мс", 19, muted, true, Qt::AlignRight);
        auto row = [&](int y, const QString& name, int oldValue, int current) {
            text(96, y, name);
            text(592, y, ms(oldValue), 21, muted, false, Qt::AlignRight);
            text(850, y, ms(current), 21, ink, false, Qt::AlignRight);
            text(1094, y, delta(current - oldValue), 21, ink, true, Qt::AlignRight);
            line(72, y + 29, 1118, y + 29);
        };
        row(1315, "Разновременность", prev.spread, r.spread);
        row(1373, "Макс. дребезг", prev.bounce, r.bounce);
        row(1431, "Собственное время", prev.own, r.own);
    }

    void summary(const Run* previous)
    {
        header(1);
        text(72, 180, QString("Протокол № %1").arg(r.id), 42, ink, true);
        text(1118, 180, r.timestamp(), 22, ink, false, Qt::AlignRight);
        text(72, 237, r.operation(), 26, teal, true);
        const QString source = r.source == "modbus" ? "Симулятор Modbus TCP" :
                               r.source == "firmware" ? "FreeRTOS · QEMU · UART" :
                               r.source == "import" ? "Импорт" : "Учебный архив";
        text(1118, 237, r.scenario + "    /    " + source, 20, muted, false, Qt::AlignRight);
        field(289, "Выключатель", r.asset["name"].toString());
        field(341, "Заводской №", r.asset["serial"].toString());
        field(393, "Объект", r.asset["site"].toString());
        field(445, QString("План № %1").arg(r.plan["id"].toInt()), r.plan["name"].toString());
        metrics();
        contacts();
        comparison(previous);
        text(72, 1507, "Пороги заданы учебным планом. Протокол непригоден для допуска оборудования.",
             19, muted);
    }

    static constexpr int left = 163, right = 1059;
    void contactPlot()
    {
        text(72, 323, "Состояние контактов", 28, ink, true);
        text(1118, 323, "1   замкнут       0   разомкнут", 20, muted, false, Qt::AlignRight);
        int last = 0;
        for (const auto& pole : r.poles) last = std::max(last, pole.times.last());
        const int start = std::max(0, r.first / 1000 - 1) * 1000;
        const int end = std::min(r.window, ((last + 999) / 1000 + 1) * 1000);
        auto x = [=](int t) { return left + double(t - start) * (right - left) / (end - start); };
        p.fillRect(QRectF(x(r.first), 383, x(r.own) - x(r.first), 336),
                   r.spread > r.spreadLimit ? QColor("#fdf0df") : QColor("#e2f4f2"));
        for (int i = 0; i <= 4; ++i) {
            const int t = start + (end - start) * i / 4;
            line(x(t), 383, x(t), 719);
            text(x(t), 751, ms(t), 18, muted, false, Qt::AlignHCenter);
        }
        for (int i = 0; i < 3; ++i) {
            const auto& pole = r.poles[i];
            const int top = 410 + i * 112, bottom = top + 58;
            text(72, top + 29, pole.name, 27, traces[i], true);
            text(127, top, "1", 17, muted);
            text(127, bottom, "0", 17, muted);
            line(left, top, right, top);
            line(left, bottom, right, bottom);
            int y = r.opening ? top : bottom;
            QPainterPath step(QPointF(left, y));
            for (const int t : pole.times) {
                step.lineTo(x(t), y);
                y = y == top ? bottom : top;
                step.lineTo(x(t), y);
            }
            step.lineTo(right, y);
            p.strokePath(step, QPen(traces[i], 4));
            p.setPen(Qt::NoPen);
            p.setBrush(traces[i]);
            p.drawEllipse(QPointF(x(pole.first()), r.opening ? bottom : top), 7, 7);
        }
        text(611, 794, "Время от начала записи, мс   ·   увеличенный фрагмент", 19, muted,
             false, Qt::AlignHCenter);
        text(72, 855, "Точки отмечают первые переходы. Заливка показывает разновременность.", 20);
    }

    void currentPlot(const Wave& wave)
    {
        text(72, 952, "Ток катушки, А", 28, ink, true);
        const QString peak = QString::number(wave.maximum, 'f', 3).replace('.', ',');
        text(1118, 952, "Максимум   " + peak + " А", 22, teal, true, Qt::AlignRight);
        constexpr int top = 1010, bottom = 1310;
        const int low = std::min(0, int(std::floor(wave.minimum / 4)) * 4);
        auto y = [=](double value) { return bottom - (value - low) * (bottom - top) / (16 - low); };
        for (int a = low; a <= 16; a += 4) {
            text(134, y(a), QString::number(a), 18, muted, false, Qt::AlignRight);
            line(left, y(a), right, y(a));
        }
        for (int i = 0; i <= 8; ++i) {
            const int x = left + i * (right - left) / 8;
            line(x, top, x, bottom);
            text(x, bottom + 32, QString::number(r.window * i / 8000), 18, muted, false,
                 Qt::AlignHCenter);
        }

        // A vertical segment per bin preserves narrow spikes in the printed trace.
        QPainterPath trace;
        for (int i = 0; i < bins; ++i) {
            const double x = left + (i + 0.5) * (right - left) / bins;
            const double lo = y(wave.low.at(i).toDouble());
            const double hi = y(wave.high.at(i).toDouble());
            trace.moveTo(x, lo + 0.1);
            trace.lineTo(x, hi - 0.1);
        }
        p.strokePath(trace, QPen(teal, 3, Qt::SolidLine, Qt::RoundCap));
        text(611, 1386, "Время от начала записи, мс   ·   полное окно", 19, muted, false,
             Qt::AlignHCenter);
        text(72, 1450, "Показаны минимумы и максимумы для 1 000 интервалов по 1 000 отсчётов.", 20);
        text(72, 1497, "Ток смоделирован отдельно и не участвует в проверке порогов.", 20, muted);
    }

    void plots(const Wave& wave)
    {
        header(2);
        text(72, 180, "Осциллограммы", 42, ink, true);
        text(1118, 180, QString("Протокол № %1").arg(r.id), 22, ink, false, Qt::AlignRight);
        text(72, 237, QString("%1    /    Кадр № %2    /    Алгоритм 1    /    Окно %3 мс")
             .arg(r.operation()).arg(r.session).arg(ms(r.window)), 20, muted);
        contactPlot();
        line(72, 900, 1118, 900);
        currentPlot(wave);
    }
};
} // namespace

void writeProtocol(const QString& filename, const QJsonObject& run,
                   const QJsonObject& previous, const QJsonObject& fullWave)
{
    const auto current = checkedRun(run);
    Run earlier{};
    if (!previous.isEmpty()) {
        earlier = checkedRun(previous);
        require(earlier.id != current.id && earlier.asset == current.asset
                && earlier.opening == current.opening
                && (earlier.plan["id"] != current.plan["id"] || earlier.plan == current.plan)
                && (earlier.date < current.date
                    || (earlier.date == current.date && earlier.id < current.id)),
                "Для сравнения нужно предыдущее измерение той же операции и выключателя");
    }
    const Wave wave(fullWave);
    require(fullWave["scenario"] == current.scenario,
            "Осциллограмма относится к другому сценарию");

    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
        throw Error{500, "Для протокола требуется графическое приложение Qt"};
    QFont font;
    font.setFamilies({"Segoe UI", "Noto Sans", "DejaVu Sans"});
    const QFontMetricsF metrics(font);
    if (!metrics.inFont(QChar(0x0416)) || !metrics.inFont(QChar(0x044F)))
        throw Error{500, "Для протокола нужен шрифт с кириллицей"};
    const QFileInfo destination(filename);
    require(!filename.trimmed().isEmpty() && !filename.contains(QChar::Null)
            && !destination.fileName().isEmpty(), "Укажите имя файла протокола");
    if (destination.exists() || destination.isSymLink())
        throw Error{409, "Файл уже существует. Выберите другое имя"};
    // Same directory for atomic publication. QTemporaryFile::rename never replaces
    // a concurrent writer's result. Keep auto-removal enabled until it succeeds.
    QTemporaryFile file(destination.absoluteDir().filePath(".tripole-XXXXXX"));
    if (!file.open())
        throw Error{500, "Не удалось создать временный файл протокола"};
    {
        QPdfWriter pdf(&file);
        pdf.setTitle(QString("Три полюса · Протокол № %1").arg(current.id));
        pdf.setCreator("Три полюса 0.4.0");
        pdf.setResolution(144);
        pdf.setPageSize(QPageSize(QPageSize::A4));
        pdf.setPageMargins(QMarginsF());
        QPainter painter;
        if (!painter.begin(&pdf)) throw Error{500, "Не удалось начать запись PDF"};
        painter.setRenderHint(QPainter::Antialiasing);
        Page page{painter, current};
        page.summary(previous.isEmpty() ? nullptr : &earlier);
        if (!pdf.newPage()) throw Error{500, "Не удалось добавить страницу осциллограмм"};
        page.plots(wave);
        if (!painter.end()) throw Error{500, "Не удалось завершить запись PDF"};
    }
    if (file.error() != QFileDevice::NoError || !file.flush() || file.size() < 16
        || !file.seek(file.size() - 16) || !file.readAll().trimmed().endsWith("%%EOF"))
        throw Error{500, "Ошибка записи протокола"};
    if (!file.rename(destination.absoluteFilePath())) {
        if (QFileInfo::exists(destination.absoluteFilePath()))
            throw Error{409, "Файл уже существует. Выберите другое имя"};
        throw Error{500, "Не удалось сохранить протокол. Проверьте имя и права доступа"};
    }
    file.setAutoRemove(false);
}
} // namespace lab
