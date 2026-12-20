// Тот же код фильтра и упаковщика выполняется на ПК без ядра.
#include "wire.h"
#include "tripole/codec.h"
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "wire_test:%d: %s\n", __LINE__, #x); return 1; } } while (0)
static uint32_t word(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

int main(void)
{
    static const char *files[] = {
        "vectors/O01.trp", "vectors/O02.trp", "vectors/G01.trp", "vectors/G02.trp"
    };
    CHECK(trp_crc32((const uint8_t *)"123",3,(const uint8_t *)"456789",6) == 0xcbf43926u);
    Frame out;
    Reading raw, clean;
    for (uint8_t i = 1; i <= 4; ++i) {
        acquire(&raw, UINT32_MAX, i);
        CHECK(filter(&raw, &clean) == 1);
        CHECK(clean.count == raw.count - 2);
        CHECK(encode(&clean, &out));
        const uint8_t *w = out.data;
        CHECK(!memcmp(w, "TP04", 4) && w[4] == 1 && w[5] == 1 && word(w+8) == UINT32_MAX);
        CHECK(word(w+12) == trp_crc32(w,12,w+16,out.size-16));
        FILE *f = fopen(files[i-1],"rb");
        CHECK(f != NULL);
        uint8_t expected[128];
        const size_t n = fread(expected,1,sizeof(expected),f);
        CHECK(feof(f) && fclose(f) == 0);
        CHECK(n+16 == out.size && w[6] == 0 && w[7] == n && !memcmp(w+16,expected,n));
        trp_header header;
        CHECK(trp_check_frame(w+16,n,&header) == TRP_OK);
        out.data[out.size-1] ^= 1;
        CHECK(trp_check_frame(w+16,n,&header) == TRP_BAD_CRC);
        clean.samples[1].time_us = 0;
        CHECK(!encode(&clean,&out) && !out.size);
        clean.count = FW_SIGNALS + 1;
        CHECK(!encode(&clean,&out));
    }
    acquire(&raw, 1, 0);
    CHECK(!encode(&raw,&out));
    acquire(&raw, 0, 2);
    CHECK(filter(&raw,&clean) == 1 && !encode(&clean,&out));
    acquire(&raw, 7, 1);
    raw.samples[1].time_us = 1050;
    CHECK(!filter(&raw,&clean) && clean.count == raw.count);
    raw.samples[1].time_us--;
    CHECK(filter(&raw,&clean) == 1 && clean.count == 3);
    raw.samples[0].channel = 3;
    CHECK(!filter(&raw,&clean) && !clean.count);
    raw.count = FW_SIGNALS+1;
    CHECK(!filter(&raw,&clean) && !clean.count);
    raw = (Reading){.count=3,.samples={{100,0,1},{110,1,1},{115,0,0}}};
    CHECK(filter(&raw,&clean) == 1 && clean.count == 1 && clean.samples[0].channel == 1);
    uint32_t stats[FW_STATS_WORDS] = {0x400,3456};
    stats[FW_STATS_WORDS-1] = 17;
    diagnostic(stats,8,&out);
    CHECK(out.size == 248 && out.data[4] == 2 && word(out.data+244) == 17);
    CHECK(word(out.data+12) == trp_crc32(out.data,12,out.data+16,232));
    puts("4/4 payloads identical; CRC, boundaries, filter and telemetry OK");
    return 0;
}
