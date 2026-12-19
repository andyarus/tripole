#include "tripole/report.hpp"
#include "tripole/codec.h"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <locale>
#include <string>

namespace {
using tripole::analyze;
using tripole::Bytes;
using tripole::Report;

#define CHECK(expr) do { \
    if (!(expr)) { \
        std::cerr << __FILE__ << ':' << __LINE__ << ": " #expr << '\n'; \
        return false; \
    } \
} while (0)

void append32(Bytes& bytes, std::uint32_t value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}

// Генератор задаёт корректный CRC и для намеренно ошибочных переходов.
Bytes frame(std::initializer_list<trp_edge> edges)
{
    Bytes bytes = {'T','R','P','1'};
    append32(bytes, 1);
    append32(bytes, 320000);
    append32(bytes, static_cast<std::uint32_t>(edges.size()));
    append32(bytes, static_cast<std::uint32_t>(edges.size()) * TRP_EDGE_SIZE);
    for (auto e : edges) {
        append32(bytes, e.time_us);
        bytes.push_back(e.channel);
        bytes.push_back(e.state);
    }
    std::uint32_t crc = UINT32_MAX;
    for (auto byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xedb88320u) : (crc >> 1);
    }
    Bytes checksum;
    append32(checksum, ~crc);
    bytes.insert(bytes.begin() + 20, checksum.begin(), checksum.end());
    return bytes;
}

bool has(const Report& r, const std::string& fragment)
{
    if (r.json.find(fragment) != std::string::npos) return true;
    std::cerr << "Нет поля " << fragment << " в " << r.json << '\n';
    return false;
}

bool measurements()
{
    const Bytes g01 = frame({{303680,2,1},{305280,1,1},{306020,0,1}});
    CHECK(tripole::frame_size(g01) == 42);
    const auto good = analyze(g01);
    CHECK(good.exit_code == 0 && has(good, R"("observation":"complete")"));
    CHECK(has(good, R"("pairs_us":{"AB":740,"BC":1600,"AC":2340})"));
    CHECK(has(good, R"("spread_us":2340,"own_us":306020)"));
    CHECK(has(good, R"("edges":[[303680,"C",1],[305280,"B",1],[306020,"A",1]])"));
    CHECK(has(good, R"("window_us":320000)"));
    CHECK(analyze(g01, true).json == good.json);
    CHECK(good.json.find('\n') == std::string::npos);

    const auto bounce = analyze(frame({
        {303680,2,1},{305280,1,1},{311020,0,1},{311320,0,0},{311820,0,1}}));
    CHECK(bounce.exit_code == 0 && has(bounce, R"("first_us":311020,"bounce_us":800)"));
    CHECK(has(bounce, R"("spread_us":7340,"own_us":311020)"));

    const auto simultaneous = analyze(frame({{320000,2,1},{320000,0,1},{320000,1,1}}));
    CHECK(has(simultaneous, R"("spread_us":0,"own_us":320000)"));
    const auto zero = analyze(frame({{0,0,1},{0,1,1},{0,2,1},{5,0,0},{7,0,1},{9,0,0},{13,0,1}}));
    CHECK(has(zero, R"("first_us":0,"bounce_us":13)"));
    CHECK(has(zero, R"("spread_us":0,"own_us":0)"));
    return true;
}

bool incomplete()
{
    const auto empty = analyze(frame({}));
    CHECK(empty.exit_code == 0 && has(empty, R"("observation":"not_observed")"));
    CHECK(has(empty, R"("edges":[])"));
    const auto missing = analyze(frame({{0,1,1},{10,2,1}}));
    CHECK(has(missing, R"("A":{"status":"not_observed","first_us":null,"bounce_us":null})"));
    CHECK(has(missing, R"("B":{"status":"closed","first_us":0,"bounce_us":0})"));
    CHECK(has(missing, R"("pairs_us":null,"spread_us":null,"own_us":null)"));
    const auto unstable = analyze(frame({{0,1,1},{1,1,0}}));
    CHECK(has(unstable, R"("observation":"unstable")"));
    CHECK(has(unstable, R"("B":{"status":"unstable","first_us":null,"bounce_us":null})"));

    Bytes bytes = frame({{303680,2,1},{305280,1,1},{306020,0,1}});
    bytes.resize(36);
    const auto cut = analyze(bytes);
    CHECK(cut.exit_code == 2 && has(cut, R"("observation":"unavailable")"));
    CHECK(has(cut, R"("poles":null)") && has(cut, R"("edges":null)"));
    CHECK(has(cut, R"("code":"TRUNCATED","stage":"body","received_bytes":36,"expected_bytes":42)"));
    CHECK(has(analyze(bytes, true), R"("code":"TIMEOUT")"));
    bytes.resize(23);
    CHECK(tripole::frame_size(bytes) == 0);
    CHECK(has(analyze(bytes), R"("session_id":null,"window_us":null)"));
    CHECK(has(analyze({}, true), R"("code":"TIMEOUT","stage":"header","received_bytes":0,"expected_bytes":24)"));
    return true;
}

bool invalid()
{
    for (const Bytes& bad : {
        frame({{1,3,1}}),                // неизвестный канал
        frame({{1,0,2}}),                // неизвестное состояние
        frame({{1,0,0}}),                // размыкание без замыкания
        frame({{1,0,1},{2,0,1}}),        // повторное замыкание
        frame({{1,0,1},{1,0,0}}),        // один канал, одна метка
        frame({{2,0,1},{1,1,1}}),        // общий порядок времени нарушен
        frame({{320001,0,1}})            // за пределами окна
    }) {
        const auto r = analyze(bad);
        CHECK(r.exit_code == 3 && has(r, R"("code":"BAD_TRANSITION")"));
        CHECK(has(r, R"("result":null,"edges":null)"));
    }
    auto bytes = frame({{0,0,1}});
    bytes.back() = 0;
    CHECK(has(analyze(bytes), R"("code":"BAD_CRC")"));
    bytes.push_back(0);
    CHECK(has(analyze(bytes), R"("code":"TRAILING")"));
    bytes.resize(TRP_HEADER_SIZE);
    bytes[12] = 0xff;
    CHECK(tripole::frame_size(bytes) == 0);
    CHECK(has(analyze(bytes), R"("code":"LIMIT")"));
    CHECK(tripole::io_error().exit_code == 4);
    return true;
}

class Grouping : public std::numpunct<char> {
    std::string do_grouping() const override { return "\3"; }
    char do_thousands_sep() const override { return ' '; }
};
} // namespace

int main()
{
    // У исполняющей программы может быть своя локаль.
    std::locale::global(std::locale(std::locale::classic(), new Grouping));
    return measurements() && incomplete() && invalid() ? 0 : 1;
}
