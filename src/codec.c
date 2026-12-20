#include "tripole/codec.h"

#include <string.h>

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* CRC-32/ISO-HDLC. В расчёт входят первые 20 байт заголовка и всё тело. */
static uint32_t crc_update(uint32_t crc, const uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (int j = 0; j < 8; ++j) {
            crc = (crc >> 1) ^ ((crc & 1u) ? UINT32_C(0xedb88320) : 0u);
        }
    }
    return crc;
}

uint32_t trp_crc32(const uint8_t *head, size_t prefix,
                   const uint8_t *body, size_t length)
{
    return ~crc_update(crc_update(UINT32_MAX, head, prefix), body, length);
}

trp_status trp_parse_header(const uint8_t *bytes, size_t size, trp_header *out)
{
    if (!out) return TRP_ARGUMENT;
    *out = (trp_header){0};
    if (!bytes && size != 0) return TRP_ARGUMENT;
    if (size >= 4) {
        if (memcmp(bytes, "TRP1", 4) == 0) out->operation = TRP_CLOSE;
        else if (memcmp(bytes, "TRO1", 4) == 0) out->operation = TRP_OPEN;
    }
    if (size < TRP_HEADER_SIZE) return TRP_TRUNCATED;
    if (out->operation == TRP_UNKNOWN) return TRP_VERSION;

    const uint32_t session_id = read_be32(bytes + 4);
    const uint32_t window_us = read_be32(bytes + 8);
    const uint32_t count = read_be32(bytes + 12);
    const uint32_t payload = read_be32(bytes + 16);
    if (session_id == 0) return TRP_SESSION;
    if (window_us == 0 || window_us > TRP_MAX_WINDOW_US) return TRP_WINDOW;
    if (count > TRP_MAX_EDGES) return TRP_LIMIT;
    if (payload != count * TRP_EDGE_SIZE) return TRP_LENGTH;

    out->session_id = session_id;
    out->window_us = window_us;
    out->count = count;
    out->frame_size = TRP_HEADER_SIZE + payload;
    return TRP_OK;
}

trp_status trp_check_frame(const uint8_t *bytes, size_t size, trp_header *out)
{
    const trp_status status = trp_parse_header(bytes, size, out);
    if (status != TRP_OK) return status;
    if (size < out->frame_size) return TRP_TRUNCATED;
    if (size > out->frame_size) return TRP_TRAILING;

    uint32_t crc = trp_crc32(bytes, 20, bytes + TRP_HEADER_SIZE, size - TRP_HEADER_SIZE);
    return crc == read_be32(bytes + 20) ? TRP_OK : TRP_BAD_CRC;
}

trp_status trp_edge_at(const uint8_t *bytes, size_t size, size_t index, trp_edge *out)
{
    if (!out || !bytes) return TRP_ARGUMENT;
    if (index >= TRP_MAX_EDGES || size < TRP_HEADER_SIZE ||
        index >= (size - TRP_HEADER_SIZE) / TRP_EDGE_SIZE) return TRP_TRUNCATED;
    const uint8_t *p = bytes + TRP_HEADER_SIZE + index * TRP_EDGE_SIZE;
    *out = (trp_edge){read_be32(p), p[4], p[5]};
    return TRP_OK;
}

const char *trp_status_name(trp_status status)
{
    switch (status) {
    case TRP_OK:        return "OK";
    case TRP_TRUNCATED: return "TRUNCATED";
    case TRP_VERSION:   return "VERSION";
    case TRP_SESSION:   return "SESSION";
    case TRP_WINDOW:    return "WINDOW";
    case TRP_LIMIT:     return "LIMIT";
    case TRP_LENGTH:    return "LENGTH";
    case TRP_TRAILING:  return "TRAILING";
    case TRP_BAD_CRC:   return "BAD_CRC";
    case TRP_ARGUMENT:  return "ARGUMENT";
    }
    return "UNKNOWN";
}
