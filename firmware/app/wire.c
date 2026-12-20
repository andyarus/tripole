#include "wire.h"
#include "tripole/codec.h"
#include <string.h>

enum { HEADER = 16, GLITCH_US = 50 };
_Static_assert(FW_FRAME_MAX >= HEADER + 4 * FW_STATS_WORDS, "diagnostic capacity");
_Static_assert(FW_FRAME_MAX >= HEADER + TRP_HEADER_SIZE + TRP_EDGE_SIZE * FW_SIGNALS,
               "measurement capacity");

static void be32(uint8_t *p, uint32_t n)
{
    p[0] = (uint8_t)(n >> 24);
    p[1] = (uint8_t)(n >> 16);
    p[2] = (uint8_t)(n >> 8);
    p[3] = (uint8_t)n;
}

static void packet(Frame *out, uint8_t type, uint32_t seq, uint16_t size)
{
    uint8_t *p = out->data;
    memcpy(p, "TP04", 4);
    p[4] = type;
    p[5] = 1;
    p[6] = (uint8_t)(size >> 8);
    p[7] = (uint8_t)size;
    be32(p + 8, seq);
    be32(p + 12, trp_crc32(p, 12, p + HEADER, size));
    out->size = HEADER + size;
}

static void push(Reading *r, uint32_t t, uint8_t channel, uint8_t state)
{
    r->samples[r->count++] = (Signal){t, channel, state};
}

// Временная модель на стороне MCU. События внутри окна не зависят от
// длительности системного тика. Момент фиксации задан в микросекундах.
void acquire(Reading *raw, uint32_t seq, uint8_t scenario)
{
    *raw = (Reading){.seq=seq, .scenario=scenario};
    if (scenario < 1 || scenario > 4) return;
    const uint8_t closing = (scenario > 2);
    const uint8_t late = (scenario % 2 == 0);
    push(raw, 1000, 1, closing);
    push(raw, 1015, 1, !closing);
    if (closing) {
        push(raw, 303680, 2, 1);
        push(raw, 305280, 1, 1);
        push(raw, late ? 311020 : 306020, 0, 1);
        if (late) {
            push(raw, 311320, 0, 0);
            push(raw, 311820, 0, 1);
        }
    } else {
        push(raw, 31200, 0, 0);
        push(raw, 32100, 1, 0);
        push(raw, late ? 37600 : 33600, 2, 0);
        if (late) {
            push(raw, 37950, 2, 1);
            push(raw, 38300, 2, 0);
        }
    }
}

// Отбрасываем пару обратных переходов только одного и того же полюса.
// Порядок переходов остальных полюсов не меняется.
uint32_t filter(const Reading *raw, Reading *clean)
{
    *clean = (Reading){.seq=raw->seq, .scenario=raw->scenario};
    if (raw->count > FW_SIGNALS) return 0;
    uint32_t rejected = 0;
    for (unsigned i = 0; i < raw->count; ++i) {
        const Signal sample = raw->samples[i];
        if (sample.channel > 2 || sample.level > 1 ||
            (i && sample.time_us < raw->samples[i-1].time_us)) {
            clean->count = 0;
            return 0;
        }
        unsigned pos = clean->count;
        while (pos && clean->samples[pos-1].channel != sample.channel) --pos;
        if (pos && sample.level != clean->samples[pos-1].level &&
            sample.time_us - clean->samples[pos-1].time_us < GLITCH_US) {
            for (unsigned j = pos; j < clean->count; ++j)
                clean->samples[j-1] = clean->samples[j];
            --clean->count;
            ++rejected;
        } else {
            clean->samples[clean->count++] = sample;
        }
    }
    return rejected;
}

int encode(const Reading *clean, Frame *out)
{
    static const uint8_t sessions[] = {9,10,1,2};
    out->size = 0;
    if (clean->scenario < 1 || clean->scenario > 4 || !clean->seq ||
        !clean->count || clean->count > FW_SIGNALS) return 0;
    uint8_t *p = out->data + HEADER;
    const int closing = clean->scenario > 2;
    const uint32_t window = closing ? 320000u : 80000u;
    const uint32_t size = TRP_EDGE_SIZE * clean->count;
    memcpy(p, closing ? "TRP1" : "TRO1", 4);
    be32(p + 4, sessions[clean->scenario - 1]);
    be32(p + 8, window);
    be32(p + 12, clean->count);
    be32(p + 16, size);
    uint8_t state = closing ? 0u : 7u;
    for (unsigned i = 0; i < clean->count; ++i) {
        const Signal e = clean->samples[i];
        if (e.channel > 2 || e.level > 1 || e.time_us > window ||
            (i && e.time_us < clean->samples[i-1].time_us) ||
            ((state >> e.channel) & 1u) == e.level) return 0;
        state ^= (uint8_t)(1u << e.channel);
        uint8_t *b = p + TRP_HEADER_SIZE + i * TRP_EDGE_SIZE;
        be32(b, e.time_us);
        b[4] = e.channel;
        b[5] = e.level;
    }
    if (state != (closing ? 7u : 0u)) return 0;
    be32(p + 20, trp_crc32(p, 20, p + TRP_HEADER_SIZE, size));
    trp_header h;
    if (trp_check_frame(p, TRP_HEADER_SIZE + size, &h) != TRP_OK) return 0;
    packet(out, 1, clean->seq, (uint16_t)h.frame_size);
    return 1;
}

void diagnostic(const uint32_t stats[FW_STATS_WORDS], uint32_t seq, Frame *out)
{
    for (unsigned i = 0; i < FW_STATS_WORDS; ++i)
        be32(out->data + HEADER + i * 4, stats[i]);
    packet(out, 2, seq, 4 * FW_STATS_WORDS);
}
