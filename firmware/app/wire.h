#ifndef TRIPOLE_FW_WIRE_H
#define TRIPOLE_FW_WIRE_H
#include <stdint.h>
#include <stddef.h>
#define FW_STATS_WORDS 58u
#define FW_FRAME_MAX 248u
#define FW_SIGNALS 10u
typedef struct { uint32_t time_us; uint8_t channel, level; } Signal;
typedef struct { uint32_t seq; uint8_t scenario, count; Signal samples[FW_SIGNALS]; } Reading;
typedef struct { uint16_t size; uint8_t data[FW_FRAME_MAX]; } Frame;
void acquire(Reading *raw, uint32_t seq, uint8_t scenario);
uint32_t filter(const Reading *raw, Reading *clean);
int encode(const Reading *clean, Frame *frame);
void diagnostic(const uint32_t stats[FW_STATS_WORDS], uint32_t seq, Frame *frame);
#endif
