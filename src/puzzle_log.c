#include "puzzle_log.h"

#include <stdio.h>
#include <string.h>
#include <zlib.h>

/* Bitwise, without tables: the crash handler calls it too. The CRC-32 of zlib and Python's zlib.crc32. */
uint32_t cfb_puzzle_log_crc32(uint32_t crc, const void *data, size_t size) {
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) {
        crc ^= p[i];
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

typedef struct {
    char *out;
    size_t size, used;
    int full;
} Sink;

static void put_bytes(Sink *s, const char *text, size_t bytes) {
    if (s->full || bytes >= s->size - s->used) {
        s->full = 1;
        return;
    }
    memcpy(s->out + s->used, text, bytes);
    s->used += bytes;
    s->out[s->used] = 0;
}

static void put_text(Sink *s, const char *text) { put_bytes(s, text, strlen(text)); }

static void put_number(Sink *s, uint64_t value) {
    char digits[24];
    size_t n = 0;
    do {
        digits[sizeof(digits) - 1 - n++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && n < sizeof(digits));
    put_bytes(s, digits + sizeof(digits) - n, n);
}

static void put_hex32(Sink *s, uint32_t value) {
    static const char hex[] = "0123456789abcdef";
    char text[8];
    for (int i = 0; i < 8; ++i) text[i] = hex[(value >> (28 - 4 * i)) & 15];
    put_bytes(s, text, 8);
}

static void put_heading(Sink *s, const char *mark, const char *kind, unsigned index) {
    put_text(s, mark);
    put_text(s, kind);
    put_text(s, " ");
    put_number(s, index);
    put_text(s, " | ");
}

/* The visible text, ending with a newline; its CRC covers exactly what was written. */
static uint32_t put_visible(Sink *s, const char *visible, size_t bytes) {
    uint32_t crc = cfb_puzzle_log_crc32(0, visible, bytes);
    put_bytes(s, visible, bytes);
    if (bytes && visible[bytes - 1] != '\n') {
        put_text(s, "\n");
        crc = cfb_puzzle_log_crc32(crc, "\n", 1);
    }
    return crc;
}

static void put_end(Sink *s, const char *kind, unsigned index, uint32_t crc) {
    put_heading(s, CFB_PUZZLE_LOG_END, kind, index);
    put_text(s, "text crc32 ");
    put_hex32(s, crc);
    put_text(s, " ===\n");
}

size_t cfb_puzzle_log_plain_section(char *out, size_t size, const char *kind, unsigned index, const char *visible,
                                    size_t visible_bytes, const char *why) {
    if (!out || !size) return 0;
    Sink s = {out, size, 0, 0};
    out[0] = 0;
    put_heading(&s, CFB_PUZZLE_LOG_BEGIN, kind, index);
    put_text(&s, "format 1 ===\n");
    const uint32_t crc = put_visible(&s, visible ? visible : "", visible ? visible_bytes : 0);
    put_text(&s, "PUZZLE PAYLOAD | format 1 | none (");
    put_text(&s, why ? why : "no capture");
    put_text(&s, ")\n");
    put_end(&s, kind, index, crc);
    if (s.full) out[0] = 0;
    return s.full ? 0 : s.used;
}

static size_t compress_payload(const char *text, size_t text_bytes, const uint8_t *fixture, size_t fixture_bytes,
                               uint8_t *scratch, size_t scratch_size) {
    z_stream z;
    memset(&z, 0, sizeof(z));
    if (deflateInit(&z, 9) != Z_OK) return 0;
    z.next_out = scratch;
    z.avail_out = (uInt)(scratch_size > 0xffffffffu ? 0xffffffffu : scratch_size);
    z.next_in = (Bytef *)(uintptr_t)text;
    z.avail_in = (uInt)text_bytes;
    int status = deflate(&z, Z_NO_FLUSH);
    if (status == Z_OK) {
        z.next_in = (Bytef *)(uintptr_t)fixture;
        z.avail_in = (uInt)fixture_bytes;
        status = deflate(&z, Z_FINISH);
    }
    const size_t produced = status == Z_STREAM_END ? (size_t)z.total_out : 0;
    deflateEnd(&z);
    return produced;
}

size_t cfb_puzzle_log_section(char *out, size_t size, const char *kind, unsigned index, const char *visible,
                              size_t visible_bytes, const char *payload_text, size_t payload_text_bytes,
                              const uint8_t *fixture, size_t fixture_bytes, uint8_t *scratch, size_t scratch_size) {
    if (!payload_text_bytes && !fixture_bytes)
        return cfb_puzzle_log_plain_section(out, size, kind, index, visible, visible_bytes, "no capture");
    if (!out || !size || !scratch || payload_text_bytes > 0x40000000u || fixture_bytes > 0x40000000u) return 0;
    out[0] = 0;
    const size_t packed = compress_payload(payload_text, payload_text_bytes, fixture, fixture_bytes, scratch, scratch_size);
    if (!packed) return 0;
    uint32_t crc = cfb_puzzle_log_crc32(0, payload_text, payload_text_bytes);
    crc = cfb_puzzle_log_crc32(crc, fixture, fixture_bytes);
    const size_t encoded = (packed + 2) / 3 * 4;
    const size_t lines = (encoded + CFB_PUZZLE_LOG_DATA_CHARS - 1) / CFB_PUZZLE_LOG_DATA_CHARS;

    Sink s = {out, size, 0, 0};
    put_heading(&s, CFB_PUZZLE_LOG_BEGIN, kind, index);
    put_text(&s, "format 1 ===\n");
    const uint32_t visible_crc = put_visible(&s, visible ? visible : "", visible ? visible_bytes : 0);
    put_text(&s, "PUZZLE PAYLOAD | format 1 | zlib+base64 | text ");
    put_number(&s, payload_text_bytes);
    put_text(&s, " | fixture ");
    put_number(&s, fixture_bytes);
    put_text(&s, " | crc32 ");
    put_hex32(&s, crc);
    put_text(&s, " | encoded ");
    put_number(&s, encoded);
    put_text(&s, " in ");
    put_number(&s, lines);
    put_text(&s, " lines\n");

    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char line[CFB_PUZZLE_LOG_DATA_CHARS + 16];
    size_t column = 0;
    for (size_t at = 0; at < packed && !s.full; at += 3) {
        const uint32_t a = scratch[at], b = at + 1 < packed ? scratch[at + 1] : 0, c = at + 2 < packed ? scratch[at + 2] : 0;
        const uint32_t triple = a << 16 | b << 8 | c;
        if (!column) {
            memcpy(line, "PUZZLE DATA ", 12);
            column = 12;
        }
        line[column++] = alphabet[triple >> 18 & 63];
        line[column++] = alphabet[triple >> 12 & 63];
        line[column++] = at + 1 < packed ? alphabet[triple >> 6 & 63] : '=';
        line[column++] = at + 2 < packed ? alphabet[triple & 63] : '=';
        if (column - 12 == CFB_PUZZLE_LOG_DATA_CHARS || at + 3 >= packed) {
            line[column++] = '\n';
            put_bytes(&s, line, column);
            column = 0;
        }
    }
    put_end(&s, kind, index, visible_crc);
    if (s.full) out[0] = 0;
    return s.full ? 0 : s.used;
}
