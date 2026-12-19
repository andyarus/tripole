#include "tripole/report.hpp"
#include "tripole/codec.h"

#include <algorithm>
#include <array>
#include <locale>
#include <sstream>

namespace tripole {
namespace {

// Для обеих операций полюс изначально вне целевого состояния.
// Нулевая метка допустима. В отчёте сохраняются исходные уровни сигнала.
struct Pole {
    bool seen = false;
    bool reached = false;
    std::uint32_t first = 0;
    std::uint32_t last_event = 0;

    bool apply(const trp_edge& edge, trp_operation operation)
    {
        const bool at_target = edge.state == (operation == TRP_OPEN ? 0 : 1);
        if (edge.state > 1 || at_target == reached ||
            (seen && edge.time_us <= last_event)) return false;
        if (!seen) first = edge.time_us;
        seen = true;
        reached = at_target;
        last_event = edge.time_us;
        return true;
    }
};

using Poles = std::array<Pole, 3>;

std::uint32_t distance_us(std::uint32_t a, std::uint32_t b)
{
    return a > b ? a - b : b - a;
}

void write_result(std::ostream& out, const Poles& poles, trp_operation operation)
{
    const char* observation = "complete";
    bool complete = true;
    for (const Pole& pole : poles) {
        if (pole.reached) continue;
        complete = false;
        observation = pole.seen ? "unstable" : "not_observed";
        if (pole.seen) break; // Возврат в исходное состояние важнее отсутствия фронта.
    }
    out << "{\"observation\":\"" << observation << "\",\"poles\":{";
    for (std::size_t i = 0; i < poles.size(); ++i) {
        const Pole& pole = poles[i];
        if (i) out << ',';
        out << '"' << "ABC"[i] << "\":{\"status\":\"";
        if (pole.reached) {
            out << (operation == TRP_OPEN ? "open" : "closed") << "\",\"first_us\":" << pole.first
                << ",\"bounce_us\":" << (pole.last_event - pole.first);
        } else {
            out << (pole.seen ? "unstable" : "not_observed")
                << "\",\"first_us\":null,\"bounce_us\":null";
        }
        out << '}';
    }
    out << "},\"pairs_us\":";
    if (!complete) {
        out << "null,\"spread_us\":null,\"own_us\":null}";
        return;
    }
    const auto a = poles[0].first;
    const auto b = poles[1].first;
    const auto c = poles[2].first;
    const auto latest = std::max({a, b, c});
    out << "{\"AB\":" << distance_us(a, b)
        << ",\"BC\":" << distance_us(b, c)
        << ",\"AC\":" << distance_us(a, c)
        << "},\"spread_us\":" << latest - std::min({a, b, c})
        << ",\"own_us\":" << latest << '}';
}

// JSON содержит лишь фиксированные строки и целые числа.
void write_header(std::ostream& out, const trp_header& header)
{
    out.imbue(std::locale::classic());
    out << "{\"schema_version\":1,\"algorithm_version\":1,\"session_id\":";
    if (header.frame_size) {
        out << header.session_id << ",\"window_us\":" << header.window_us;
    } else {
        out << "null,\"window_us\":null";
    }
    if (header.operation == TRP_OPEN) out << ",\"operation\":\"open\"";
}

Report failure(const trp_header& header, std::size_t received, int exit_code,
               const char* code, const char* stage)
{
    const bool interrupted = exit_code == 2;
    std::ostringstream out;
    write_header(out, header);
    out << ",\"transfer\":\"" << (interrupted ? "interrupted" : "rejected")
        << "\",\"result\":";
    if (interrupted) {
        out << "{\"observation\":\"unavailable\",\"poles\":null,"
               "\"pairs_us\":null,\"spread_us\":null,\"own_us\":null}";
    } else {
        out << "null";
    }
    out << ",\"edges\":null,\"error\":{\"code\":\"" << code
        << "\",\"stage\":\"" << stage << "\",\"received_bytes\":" << received
        << ",\"expected_bytes\":";
    if (header.frame_size) out << header.frame_size;
    else if (interrupted) out << TRP_HEADER_SIZE;
    else out << "null";
    out << "}}";
    return {exit_code, out.str()};
}

} // namespace

std::size_t frame_size(const Bytes& bytes)
{
    trp_header header{};
    return trp_parse_header(bytes.data(), bytes.size(), &header) == TRP_OK
        ? header.frame_size : 0;
}

Report analyze(const Bytes& frame, bool timed_out)
{
    trp_header header{};
    const trp_status status = trp_check_frame(frame.data(), frame.size(), &header);
    if (status != TRP_OK) {
        const bool partial = status == TRP_TRUNCATED;
        const char* stage = !header.frame_size ? "header"
                          : status == TRP_BAD_CRC ? "crc" : "body";
        return failure(header, frame.size(), partial ? 2 : 3,
                       partial && timed_out ? "TIMEOUT" : trp_status_name(status), stage);
    }

    std::ostringstream out;
    write_header(out, header);
    out << ",\"transfer\":\"complete\",\"edges\":[";
    Poles poles{};
    std::uint32_t previous = 0;
    for (std::size_t i = 0; i < header.count; ++i) {
        trp_edge e{};
        if (trp_edge_at(frame.data(), frame.size(), i, &e) != TRP_OK ||
            e.channel >= poles.size() || e.time_us > header.window_us ||
            e.time_us < previous || !poles[e.channel].apply(e, header.operation)) {
            return failure(header, frame.size(), 3, "BAD_TRANSITION", "model");
        }
        previous = e.time_us;
        if (i) out << ',';
        out << '[' << e.time_us << ",\"" << "ABC"[e.channel] << "\","
            << static_cast<unsigned>(e.state) << ']';
    }
    out << "],\"result\":";
    write_result(out, poles, header.operation);
    out << ",\"error\":null}";
    return {0, out.str()};
}

Report io_error()
{
    return failure({}, 0, 4, "IO", "io");
}

} // namespace tripole
