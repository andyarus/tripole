#include "../api.h"
#include <QJsonArray>
#include <algorithm>
#include <climits>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
constexpr int count = 1'000'000;

void check(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

void reject(const QJsonObject& run, int start, int end, int bins) {
    try {
        lab::wave(run, start, end, bins);
    } catch (const lab::Error& e) {
        check(e.status == 400 && !e.message.isEmpty(), "wrong error response");
        return;
    }
    throw std::runtime_error("invalid wave request accepted");
}

struct Columns {
    QJsonArray low;
    QJsonArray high;
};

Columns query(const QJsonObject& run, int start, int end, int bins) {
    const auto result = lab::wave(run, start, end, bins);
    check(result.value("scenario") == run.value("scenario")
          && result.value("count").toInt(-1) == count && result.value("unit") == "A"
          && result.value("start").toInt(-1) == start && result.value("end").toInt(-1) == end
          && result.value("bins").toInt(-1) == bins, "incorrect response metadata");
    Columns data{result.value("min").toArray(), result.value("max").toArray()};
    check(data.low.size() == bins && data.high.size() == bins, "column count");
    return data;
}

// Если на столбец приходится ровно один отсчёт, блоки для поиска экстремумов не нужны.
std::vector<double> expand(const QJsonObject& run) {
    std::vector<double> samples(count);
    for (int start = 0; start < count; start += 4096) {
        const int end = std::min(start + 4096, count);
        const auto raw = query(run, start, end, end - start);
        for (int i = 0; i < end - start; ++i) {
            const double amps = raw.low.at(i).toDouble(-1);
            check(amps >= 0 && amps <= 14 && amps == raw.high.at(i).toDouble(-1),
                  "invalid single sample");
            samples[start + i] = amps;
        }
    }
    return samples;
}

// Независимое разбиение с накоплением остатка. Просматриваем каждый отсчёт.
void compare(const QJsonObject& run, const std::vector<double>& samples,
             int start, int end, int bins) {
    const auto data = query(run, start, end, bins);
    int first = start;
    int carry = 0;
    for (int i = 0; i < bins; ++i) {
        carry += end - start;
        const int stop = first + carry / bins;
        carry %= bins;
        const auto expected = std::minmax_element(samples.begin() + first, samples.begin() + stop);
        if (*expected.first != data.low.at(i).toDouble(-1) ||
            *expected.second != data.high.at(i).toDouble(-1)) {
            std::cerr << "range [" << start << ", " << end << "), column " << i
                      << " of " << bins << '\n';
            throw std::runtime_error("extrema differ from direct scan");
        }
        first = stop;
    }
    check(first == end, "incomplete reference scan");
}

void verify(const char* scenario, int peak) {
    const QJsonObject run{{"scenario", scenario}};
    const auto samples = expand(run);
    check(samples.front() == 0 && samples.back() == 0, "baseline");
    check(samples[peak] == 13.8 && samples[peak - 1] < samples[peak]
          && samples[peak + 1] < samples[peak], "short transient misplaced");
    check(std::count(samples.begin(), samples.end(), 13.8) == 1, "expected a unique maximum");
    check(query(run, 0, count, 1000).high.at(peak / 1000).toDouble() == 13.8,
          "peak lost at overview scale");

    for (int bins : {1, 2, 31, 32, 33, 997, 1000, 4095, 4096}) {
        compare(run, samples, 0, count, bins);
        compare(run, samples, 13, count - 1, bins);
    }
    compare(run, samples, 0, 1, 1);
    compare(run, samples, count - 1, count, 1);
    compare(run, samples, peak - 64, peak, 1);
    compare(run, samples, peak, peak + 64, 1);
    // Все сочетания выравнивания левой и правой границ вокруг пика.
    for (int start = peak - 63; start <= peak; ++start)
        for (int stop = peak + 1; stop <= peak + 64; ++stop)
            compare(run, samples, start, stop, 1);
    for (int width = 1; width <= 33; ++width)
        for (int bins = 1; bins <= width; ++bins)
            compare(run, samples, peak - 16, peak - 16 + width, bins);

    std::mt19937 rng(423);
    for (int i = 0; i < 120; ++i) {
        const int start = std::uniform_int_distribution<int>(0, count - 1)(rng);
        const int end = std::uniform_int_distribution<int>(start + 1, count)(rng);
        const int bins = std::uniform_int_distribution<int>(1, std::min(4096, end - start))(rng);
        compare(run, samples, start, end, bins);
    }
    std::cout << scenario << " OK, 1000000 samples, peak at " << peak << '\n';
}
} // namespace

int main() {
    try {
        const QJsonObject run{{"scenario", "O01"}};
        reject({}, 0, count, 1000);
        reject({{"scenario", "G03"}}, 0, count, 1000);
        reject(run, -1, 1, 1);
        reject(run, 1, 1, 1);
        reject(run, 2, 1, 1);
        reject(run, 0, count + 1, 1);
        reject(run, 0, 1, 0);
        reject(run, 0, 1, 2);
        reject(run, 0, count, 4097);
        reject(run, INT_MIN, INT_MAX, INT_MAX);
        reject(run, 0, count, INT_MIN);
        verify("O01", 420050);
        verify("O02", 470050);
        verify("G01", 956325);
        verify("G02", 971950);
    } catch (const lab::Error& error) {
        std::cerr << "unexpected wave error " << error.status << ' '
                  << error.message.toStdString() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
