#ifndef TRIPOLE_CODEC_H
#define TRIPOLE_CODEC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    TRP_HEADER_SIZE = 24,
    TRP_EDGE_SIZE = 6,
    TRP_MAX_EDGES = 16384,
    TRP_MAX_WINDOW_US = 10000000,
    TRP_MAX_FRAME = TRP_HEADER_SIZE + TRP_EDGE_SIZE * TRP_MAX_EDGES
};

typedef enum {
    TRP_OK,
    TRP_TRUNCATED,
    TRP_VERSION,
    TRP_SESSION,
    TRP_WINDOW,
    TRP_LIMIT,
    TRP_LENGTH,
    TRP_TRAILING,
    TRP_BAD_CRC,
    TRP_ARGUMENT
} trp_status;

typedef enum {
    TRP_UNKNOWN,
    TRP_CLOSE,
    TRP_OPEN
} trp_operation;

typedef struct {
    uint32_t session_id;
    uint32_t window_us;
    uint32_t count;
    size_t frame_size;
    trp_operation operation;
} trp_header;

typedef struct {
    uint32_t time_us;
    uint8_t channel;
    uint8_t state;
} trp_edge;

/* Все функции принимают невыровненные байты. Первые четыре байта
 * определяют операцию. До проверки всех полей frame_size равен нулю. */
trp_status trp_parse_header(const uint8_t *bytes, size_t size, trp_header *out);

/* CRC-32/ISO-HDLC двух последовательных областей без копирования.
 * Для ненулевой длины указатель должен обозначать доступную область. */
uint32_t trp_crc32(const uint8_t *head, size_t prefix,
                   const uint8_t *body, size_t length);

/* Проверка ровно одного кадра. При обрыве тела или ошибке CRC остаётся
 * доступен структурно корректный заголовок для диагностики. */
trp_status trp_check_frame(const uint8_t *bytes, size_t size, trp_header *out);

/* Извлекает байты перехода из уже проверенного кадра. Семантику проверяет модель. */
trp_status trp_edge_at(const uint8_t *bytes, size_t size, size_t index, trp_edge *out);
const char *trp_status_name(trp_status status);

#ifdef __cplusplus
}
#endif
#endif
