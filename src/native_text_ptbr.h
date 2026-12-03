/* Portuguese (Brazil) for the interface strings the executable carries itself: UTF-16 strings of the config menu, the
 * button captions, the online screens, the system messages and the story titles. English is language 0, which the pt-BR
 * text language reports; the other languages' strings are never read.
 *
 * localization/pt-BR/native_text.tsv, one row per English string: "rva\tenc\ten\tpt_br\tcap\trefs". enc is 'l' (UTF-16LE)
 * or 'b' (UTF-16BE); cap is the bytes the string may grow to in place (terminator included), 0 when another string points
 * into it and it must keep its bytes; refs lists what points at the string as "p<slot rva>" (an 8-byte pointer) or
 * "c<instruction rva>" (a RIP-relative lea), comma separated.
 * A Portuguese string that fits is written over the English one; a longer one is written to a pool the loader appends to
 * the image and every listed reference is pointed at it. A row whose English bytes or references are not what the table
 * says is skipped. */
#ifndef CFB_NATIVE_TEXT_PTBR_H
#define CFB_NATIVE_TEXT_PTBR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CFB_NATIVE_TEXT_POOL = 256 * 1024, /* bytes the loader appends to the image for longer strings */
};

typedef struct CfbNativeTextStats {
    int rows;       /* rows of the table */
    int in_place;   /* written over the English string */
    int redirected; /* written to the pool, references repointed */
    int stale;      /* the image does not hold the row's English string or references */
    int rejected;   /* unusable row: malformed, too long without references, pool full, unencodable */
} CfbNativeTextStats;

const char *cfb_native_text_ptbr_table(size_t *size);

/* After the relocations and before the segments are protected. `pool` is CFB_NATIVE_TEXT_POOL writable bytes directly
 * after the image. Returns the number of strings changed; 0 and nothing changed when the build is not supported. */
int cfb_native_text_ptbr_apply(uint8_t *image, uint64_t size, uint8_t *pool, uint64_t pool_size, const char *build,
                               const char *table, size_t table_size, CfbNativeTextStats *stats, char *error,
                               size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
