/* The puzzle capture inside the session log: delimited sections with readable records and a lossless encoded payload
 * (scripts/puzzle_capture.py reads them back). */
#ifndef CFB_PUZZLE_LOG_H
#define CFB_PUZZLE_LOG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CFB_PUZZLE_LOG_FORMAT 1
#define CFB_PUZZLE_LOG_BEGIN "=== CFB PUZZLE CAPTURE BEGIN | "
#define CFB_PUZZLE_LOG_END "=== CFB PUZZLE CAPTURE END | "
#define CFB_PUZZLE_LOG_START "PUZZLE CAPTURE START | "
#define CFB_PUZZLE_LOG_DATA_CHARS 96

uint32_t cfb_puzzle_log_crc32(uint32_t crc, const void *data, size_t size);

/* One section:
 *   === CFB PUZZLE CAPTURE BEGIN | <kind> <index> | format 1 ===
 *   <visible text>
 *   PUZZLE PAYLOAD | format 1 | zlib+base64 | text <n> | fixture <m> | crc32 <hex> | encoded <k> in <lines> lines
 *   PUZZLE DATA <base64>...
 *   === CFB PUZZLE CAPTURE END | <kind> <index> | text crc32 <hex> ===
 * The payload is `payload_text` then `fixture`, compressed; the END line checks the visible text. Without a payload text
 * and fixture the PAYLOAD line says "none". `scratch` receives the compressed bytes. Returns the length written, or 0
 * when it does not fit `out` or `scratch` (nothing usable is written then). Allocates only inside zlib: never call it
 * from a crash handler. */
size_t cfb_puzzle_log_section(char *out, size_t size, const char *kind, unsigned index, const char *visible,
                              size_t visible_bytes, const char *payload_text, size_t payload_text_bytes,
                              const uint8_t *fixture, size_t fixture_bytes, uint8_t *scratch, size_t scratch_size);

/* The same delimiters around `visible` alone, with "PUZZLE PAYLOAD | none (<why>)": no allocation, compression or lock,
 * for the crash handler. */
size_t cfb_puzzle_log_plain_section(char *out, size_t size, const char *kind, unsigned index, const char *visible,
                                    size_t visible_bytes, const char *why);

#ifdef __cplusplus
}
#endif

#endif
