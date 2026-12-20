#include "api.h"
#include <QJsonArray>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace lab {
namespace {
constexpr int count = 1'000'000;
constexpr int blockSize = 32;
using Sample = std::uint16_t; // мА

struct Range {
    Sample low = (std::numeric_limits<Sample>::max)();
    Sample high = 0;

    void add(Sample a, Sample b) {
        low = std::min(low, a);
        high = std::max(high, b);
    }
};

struct Point { int us; double amps; };

// Иллюстративная огибающая. Моменты переходов взяты из четырёх демозаписей.
// Канал тока не участвует в расчёте времени срабатывания или допусков.
std::vector<Point> envelope(bool opening, bool delayed, int last) {
    auto points = opening
        ? std::vector<Point>{{0, 0}, {1200, 0}, {10500, delayed ? 8.2 : 8.8},
                  {16300, delayed ? 4.7 : 5.5}, {28300, 10.4},
                  {30700, 10.2}, {31200, 8.2}, {31600, 9.5},
                  {32100, 7.6}, {32600, 8.5}}
        : std::vector<Point>{{0, 0}, {8500, 0}, {66000, delayed ? 9.5 : 10.1},
                  {118000, delayed ? 5.8 : 6.4}, {217000, 9.3},
                  {296000, 10.6}, {303100, 10.1}, {303680, 8.2},
                  {304500, 9.7}, {305280, 7.4}, {305580, 8.0}};
    points.push_back({last, delayed ? 11.1 : 10.2});
    if (delayed) {
        points.push_back({last + (opening ? 350 : 300), 6.7});
        points.push_back({last + (opening ? 700 : 800), 9.4});
    }
    points.push_back({last + 1400, 6.0});
    points.push_back({last + (opening ? 7700 : 3800), 1.7});
    points.push_back({last + (opening ? 22000 : 8200), 0.0});
    points.push_back({opening ? 80000 : 320000, 0.0});
    return points;
}

double smooth(double u) {
    return u * u * (3.0 - 2.0 * u);
}

class Trace {
public:
    Trace(bool opening, bool delayed)
        : samples(count), blocks((count + blockSize - 1) / blockSize) {
        const int last = opening ? (delayed ? 37600 : 33600) : (delayed ? 311020 : 306020);
        const auto shape = envelope(opening, delayed, last);
        const double step = double(shape.back().us) / count;
        const int peak = int(std::lround((last + 4) / step));
        const int radius = int(std::lround(4 / step));
        constexpr double cycle = 6.283185307179586;
        int right = 1;
        for (int i = 0; i < count; ++i) {
            const double t = i * step;
            while (t >= shape[right].us)
                ++right;
            const auto a = shape[right - 1];
            const auto b = shape[right];
            const double u = (t - a.us) / (b.us - a.us);
            double amps = a.amps + (b.amps - a.amps) * smooth(u);
            amps *= 1.0 + 0.012 * std::sin(t * (cycle / 2150))
                        + 0.004 * std::sin(t * (cycle / 177));
            // Узкий импульс специально смещён относительно последнего полюса.
            const int distance = std::abs(i - peak);
            if (distance < radius)
                amps += (13.8 - amps) * smooth(1.0 - double(distance) / radius);

            const Sample value = static_cast<Sample>(std::lround(amps * 1000));
            samples[i] = value;
            blocks[i / blockSize].add(value, value);
        }
    }

    Range extrema(int first, int stop) const {
        Range result;
        while (first < stop && first % blockSize != 0) {
            result.add(samples[first], samples[first]);
            ++first;
        }
        while (first + blockSize <= stop) {
            const auto& block = blocks[first / blockSize];
            result.add(block.low, block.high);
            first += blockSize;
        }
        while (first < stop) {
            result.add(samples[first], samples[first]);
            ++first;
        }
        return result;
    }

private:
    std::vector<Sample> samples;
    std::vector<Range> blocks;
};

// Один неизменяемый массив на сценарий независимо от числа протоколов и запросов.
const Trace& trace(const QString& scenario) {
    if (scenario == "O01") {
        static const Trace normalOpen(true, false);
        return normalOpen;
    }
    if (scenario == "O02") {
        static const Trace delayedOpen(true, true);
        return delayedOpen;
    }
    if (scenario == "G01") {
        static const Trace normalClose(false, false);
        return normalClose;
    }
    if (scenario == "G02") {
        static const Trace delayedClose(false, true);
        return delayedClose;
    }
    throw Error{400, QStringLiteral("Для этого сценария нет модели тока")};
}
} // namespace

QJsonObject wave(const QJsonObject& run, int start, int end, int bins) {
    if (start < 0 || start >= end || end > count || bins < 1 ||
        bins > 4096 || bins > end - start)
        throw Error{400, QStringLiteral("Некорректный диапазон или число столбцов осциллограммы")};
    const auto& data = trace(run.value("scenario").toString());
    QJsonArray low, high;
    int first = start;
    for (int i = 1; i <= bins; ++i) {
        const int stop = start + int(std::int64_t(end - start) * i / bins);
        const auto range = data.extrema(first, stop);
        low.append(range.low / 1000.0);
        high.append(range.high / 1000.0);
        first = stop;
    }
    return {{"count", count}, {"start", start}, {"end", end}, {"bins", bins},
            {"scenario", run.value("scenario")}, {"unit", "A"}, {"min", low}, {"max", high}};
}
} // namespace lab
