#include "tripole/codec.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        return 1; \
    } \
} while (0)

/* G01. Контрольные суммы эталонов рассчитаны независимо через zlib.crc32. */
static const uint8_t sample[] = {
    0x54,0x52,0x50,0x31, 0,0,0,1, 0,4,0xe2,0,
    0,0,0,3, 0,0,0,18, 0x39,0xf3,0xdb,0xae,
    0,4,0xa2,0x40,2,1, 0,4,0xa8,0x80,1,1, 0,4,0xab,0x64,0,1
};

static int bounds(void)
{
    trp_header h;
    trp_edge e;
    CHECK(trp_check_frame(NULL, 0, &h) == TRP_TRUNCATED);
    CHECK(trp_check_frame(NULL, 1, &h) == TRP_ARGUMENT);
    CHECK(trp_check_frame(sample, sizeof sample, NULL) == TRP_ARGUMENT);
    CHECK(trp_edge_at(NULL, sizeof sample, 0, &e) == TRP_ARGUMENT);
    CHECK(trp_edge_at(sample, sizeof sample, 0, NULL) == TRP_ARGUMENT);
    for (size_t n = 0; n < sizeof sample; ++n) {
        CHECK(trp_check_frame(sample, n, &h) == TRP_TRUNCATED);
        CHECK(h.frame_size == (n < TRP_HEADER_SIZE ? 0 : sizeof sample));
        CHECK(trp_edge_at(sample, n, 2, &e) == TRP_TRUNCATED);
    }
    CHECK(trp_edge_at(sample, sizeof sample, 3, &e) == TRP_TRUNCATED);
    CHECK(trp_edge_at(sample, sizeof sample, SIZE_MAX, &e) == TRP_TRUNCATED);
    uint8_t unaligned[sizeof sample + 8] = {0};
    for (size_t offset = 0; offset < 8; ++offset) {
        uint8_t *p = unaligned + offset;
        memcpy(p, sample, sizeof sample);
        CHECK(trp_check_frame(p, sizeof sample, &h) == TRP_OK);
        CHECK(h.frame_size == 42 && h.count == 3 && h.window_us == 320000 && h.session_id == 1);
        CHECK(trp_edge_at(p, sizeof sample, 0, &e) == TRP_OK);
        CHECK(e.time_us == 303680 && e.channel == 2 && e.state == 1);
        CHECK(trp_edge_at(p, sizeof sample, 2, &e) == TRP_OK);
        CHECK(e.time_us == 306020 && e.channel == 0 && e.state == 1);
        CHECK(trp_check_frame(p, sizeof sample + 1, &h) == TRP_TRAILING);
    }
    return 0;
}

static int invalid_fields(void)
{
    trp_header h;
    uint8_t bytes[sizeof sample];
    memcpy(bytes, sample, sizeof sample);
    bytes[3] = '2';
    CHECK(trp_check_frame(bytes, TRP_HEADER_SIZE, &h) == TRP_VERSION);
    memcpy(bytes, sample, sizeof sample);
    bytes[7] = 0;
    CHECK(trp_check_frame(bytes, sizeof bytes, &h) == TRP_SESSION);
    memcpy(bytes, sample, sizeof sample);
    memset(bytes + 8, 0, 4);
    CHECK(trp_check_frame(bytes, sizeof bytes, &h) == TRP_WINDOW);
    memset(bytes + 8, 0xff, 4);
    CHECK(trp_check_frame(bytes, sizeof bytes, &h) == TRP_WINDOW);
    memcpy(bytes, sample, sizeof sample);
    memset(bytes + 12, 0xff, 4);
    CHECK(trp_check_frame(bytes, TRP_HEADER_SIZE, &h) == TRP_LIMIT);
    memcpy(bytes, sample, sizeof sample);
    ++bytes[19];
    CHECK(trp_check_frame(bytes, TRP_HEADER_SIZE, &h) == TRP_LENGTH);
    CHECK(h.frame_size == 0);
    /* Повреждение допустимого номера, самой суммы или тела. */
    for (size_t i = 0; i < sizeof bytes; ++i) {
        if (i != 4 && i < 20) continue;
        memcpy(bytes, sample, sizeof sample);
        bytes[i] ^= 1;
        CHECK(trp_check_frame(bytes, sizeof bytes, &h) == TRP_BAD_CRC);
        CHECK(h.frame_size == sizeof bytes);
    }
    CHECK(strcmp(trp_status_name(TRP_BAD_CRC), "BAD_CRC") == 0);
    return 0;
}

static int extremes(void)
{
    trp_header h;
    static const uint8_t empty[] = {
        'T','R','P','1', 0,0,0,1, 0,0,0,1, 0,0,0,0, 0,0,0,0, 0x5e,0x6f,0x2b,0x4e
    };
    CHECK(trp_check_frame(empty, sizeof empty, &h) == TRP_OK);
    CHECK(h.count == 0 && h.window_us == 1 && h.frame_size == TRP_HEADER_SIZE);

    static uint8_t full[TRP_MAX_FRAME] = {
        'T','R','P','1', 0xff,0xff,0xff,0xff, 0,0x98,0x96,0x80,
        0,0,0x40,0, 0,1,0x80,0, 0x4d,0x4a,0x66,0xee
    };
    for (size_t i = 0; i < TRP_MAX_EDGES; ++i) {
        uint8_t *p = full + TRP_HEADER_SIZE + i * TRP_EDGE_SIZE;
        p[2] = (uint8_t)(i >> 8);
        p[3] = (uint8_t)i;
        p[5] = (uint8_t)(1 - i % 2);
    }
    CHECK(trp_check_frame(full, sizeof full, &h) == TRP_OK);
    CHECK(h.count == TRP_MAX_EDGES && h.session_id == UINT32_MAX);
    CHECK(h.window_us == TRP_MAX_WINDOW_US && h.frame_size == sizeof full);
    trp_edge e;
    CHECK(trp_edge_at(full, sizeof full, TRP_MAX_EDGES - 1, &e) == TRP_OK);
    CHECK(e.time_us == TRP_MAX_EDGES - 1 && e.state == 0);
    ++full[11];
    CHECK(trp_parse_header(full, TRP_HEADER_SIZE, &h) == TRP_WINDOW);
    --full[11];
    ++full[15];
    full[19] += TRP_EDGE_SIZE;
    CHECK(trp_parse_header(full, TRP_HEADER_SIZE, &h) == TRP_LIMIT);
    return 0;
}

int main(void)
{
    return bounds() || invalid_fields() || extremes();
}
