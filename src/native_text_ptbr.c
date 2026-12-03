#include "native_text_ptbr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* localization/pt-BR/native_text.tsv, assembled in (CMakeLists.txt rebuilds this file when it changes). */
#ifdef CFB_NATIVE_TEXT_PTBR_PATH
#ifdef _WIN32
__asm__(".section .rdata,\"dr\"\n.balign 16\n.global cfb_native_text_tsv\ncfb_native_text_tsv:\n.incbin \"" CFB_NATIVE_TEXT_PTBR_PATH
        "\"\n.global cfb_native_text_tsv_end\ncfb_native_text_tsv_end:\n.text\n");
#else
__asm__(".section .rodata\n.balign 16\n.hidden cfb_native_text_tsv\n.global cfb_native_text_tsv\ncfb_native_text_tsv:\n.incbin \"" CFB_NATIVE_TEXT_PTBR_PATH
        "\"\n.hidden cfb_native_text_tsv_end\n.global cfb_native_text_tsv_end\ncfb_native_text_tsv_end:\n.previous\n");
#endif
extern const char cfb_native_text_tsv[], cfb_native_text_tsv_end[];
const char *cfb_native_text_ptbr_table(size_t *size) {
    if (size) *size = (size_t)(cfb_native_text_tsv_end - cfb_native_text_tsv);
    return cfb_native_text_tsv;
}
#else
const char *cfb_native_text_ptbr_table(size_t *size) {
    if (size) *size = 0;
    return "";
}
#endif

enum { MAX_UNITS = 512, MAX_REFS = 16 };

static uint64_t read_u64(const uint8_t *p) {
    uint64_t v = 0;
    memcpy(&v, p, 8);
    return v;
}

static int fail(char *error, size_t error_size, const char *msg) {
    if (error && error_size) snprintf(error, error_size, "%s", msg);
    return 0;
}

/* One UTF-8 character; 0 at the end, -1 when malformed. */
static int next_code_point(const char **s, const char *end, uint32_t *cp) {
    const uint8_t *p = (const uint8_t *)*s;
    if ((const char *)p >= end) return 0;
    if (*p < 0x80) {
        *cp = *p++;
    } else if ((*p & 0xe0) == 0xc0 && (const char *)p + 1 < end && (p[1] & 0xc0) == 0x80) {
        *cp = ((uint32_t)(*p & 0x1f) << 6) | (p[1] & 0x3f);
        p += 2;
    } else if ((*p & 0xf0) == 0xe0 && (const char *)p + 2 < end && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
        *cp = ((uint32_t)(*p & 0x0f) << 12) | ((uint32_t)(p[1] & 0x3f) << 6) | (p[2] & 0x3f);
        p += 3;
    } else {
        return -1;
    }
    *s = (const char *)p;
    return 1;
}

static int to_units(const char *s, size_t n, uint16_t *out, size_t cap) {
    const char *end = s + n;
    size_t count = 0;
    uint32_t cp;
    int r;
    while ((r = next_code_point(&s, end, &cp)) > 0) {
        if (cp == 0 || cp >= 0xd800 || count >= cap) return -1;
        out[count++] = (uint16_t)cp;
    }
    return r < 0 ? -1 : (int)count;
}

static void put_unit(uint8_t *at, int big, uint16_t u) {
    at[big ? 0 : 1] = (uint8_t)(u >> 8);
    at[big ? 1 : 0] = (uint8_t)(u & 0xff);
}

static int image_matches(const uint8_t *at, int big, const uint16_t *units, int count) {
    for (int i = 0; i <= count; ++i) {
        const uint16_t u = i < count ? units[i] : 0;
        const uint16_t have = big ? (uint16_t)((at[2 * i] << 8) | at[2 * i + 1]) : (uint16_t)(at[2 * i] | (at[2 * i + 1] << 8));
        if (have != u) return 0;
    }
    return 1;
}

typedef struct Ref {
    char kind;
    uint32_t at;
} Ref;

static int parse_refs(const char *s, size_t n, Ref *refs) {
    int count = 0;
    const char *end = s + n;
    while (s < end) {
        if (count == MAX_REFS || (*s != 'p' && *s != 'c')) return -1;
        refs[count].kind = *s++;
        char *stop;
        const unsigned long v = strtoul(s, &stop, 16);
        if (stop == s || stop > end) return -1;
        refs[count++].at = (uint32_t)v;
        s = stop;
        if (s < end) {
            if (*s != ',') return -1;
            ++s;
        }
    }
    return count;
}

static int lea_at(const uint8_t *image, uint64_t size, uint32_t at, uint32_t target) {
    if ((uint64_t)at + 7 > size) return 0;
    const uint8_t *p = image + at;
    if ((p[0] != 0x48 && p[0] != 0x4c) || p[1] != 0x8d || (p[2] & 0xc7) != 5) return 0;
    int32_t disp;
    memcpy(&disp, p + 3, 4);
    return (int64_t)at + 7 + disp == (int64_t)target;
}

int cfb_native_text_ptbr_apply(uint8_t *image, uint64_t size, uint8_t *pool, uint64_t pool_size, const char *build,
                               const char *table, size_t table_size, CfbNativeTextStats *stats, char *error,
                               size_t error_size) {
    CfbNativeTextStats local;
    if (!stats) stats = &local;
    memset(stats, 0, sizeof(*stats));
    if (!image || !build || strcmp(build, "CUSA14836-1.00") != 0)
        return fail(error, error_size, "unsupported build for pt-BR native text");
    if (!table || !table_size) return fail(error, error_size, "no pt-BR native text table");
    uint64_t used = 0;
    const char *p = table, *end = table + table_size;
    const char *eol = memchr(p, '\n', (size_t)(end - p));
    if (!eol || strncmp(p, "rva\tenc\ten\tpt_br\tcap\trefs", (size_t)(eol - p)) != 0)
        return fail(error, error_size, "pt-BR native text table header mismatch");
    p = eol + 1;
    for (; p < end; p = eol + 1) {
        eol = memchr(p, '\n', (size_t)(end - p));
        if (!eol) eol = end;
        const char *f[6];
        size_t len[6];
        const char *q = p;
        int fields = 0;
        for (; fields < 6; ++fields) {
            const char *tab = memchr(q, '\t', (size_t)(eol - q));
            f[fields] = q;
            len[fields] = (size_t)((tab ? tab : eol) - q);
            q = tab ? tab + 1 : eol;
            if (!tab) {
                ++fields;
                break;
            }
        }
        if (len[0] == 0 && fields == 1) continue;
        ++stats->rows;
        if (fields < 5) {
            ++stats->rejected;
            continue;
        }
        char *stop;
        const uint32_t rva = (uint32_t)strtoul(f[0], &stop, 16);
        const int big = len[1] == 1 && f[1][0] == 'b';
        if (stop == f[0] || (len[1] != 1 || (f[1][0] != 'b' && f[1][0] != 'l'))) {
            ++stats->rejected;
            continue;
        }
        const uint32_t cap = (uint32_t)strtoul(f[4], NULL, 10);
        uint16_t en[MAX_UNITS], pt[MAX_UNITS];
        const int en_count = to_units(f[2], len[2], en, MAX_UNITS);
        const int pt_count = to_units(f[3], len[3], pt, MAX_UNITS);
        Ref refs[MAX_REFS];
        const int ref_count = fields > 5 ? parse_refs(f[5], len[5], refs) : 0;
        if (en_count <= 0 || pt_count <= 0 || ref_count < 0) {
            ++stats->rejected;
            continue;
        }
        const uint64_t old_bytes = (uint64_t)(en_count + 1) * 2, new_bytes = (uint64_t)(pt_count + 1) * 2;
        if ((uint64_t)rva + old_bytes > size || !image_matches(image + rva, big, en, en_count)) {
            ++stats->stale;
            continue;
        }
        if (cap && new_bytes <= (cap > old_bytes ? cap : old_bytes)) {
            const uint64_t span = cap > old_bytes ? cap : old_bytes;
            if ((uint64_t)rva + span > size) {
                ++stats->rejected;
                continue;
            }
            memset(image + rva, 0, (size_t)span);
            for (int i = 0; i < pt_count; ++i) put_unit(image + rva + 2 * i, big, pt[i]);
            ++stats->in_place;
            continue;
        }
        if (!ref_count || !pool || used + new_bytes > pool_size) {
            ++stats->rejected;
            continue;
        }
        uint8_t *copy = pool + used;
        int ok = 1;
        for (int i = 0; i < ref_count && ok; ++i) {
            if (refs[i].kind == 'p') {
                ok = (uint64_t)refs[i].at + 8 <= size &&
                     read_u64(image + refs[i].at) == (uint64_t)(uintptr_t)image + rva;
            } else {
                const int64_t disp = (int64_t)(intptr_t)(copy - (image + refs[i].at + 7));
                ok = lea_at(image, size, refs[i].at, rva) && disp == (int32_t)disp;
            }
        }
        if (!ok) {
            ++stats->stale;
            continue;
        }
        memset(copy, 0, (size_t)new_bytes);
        for (int i = 0; i < pt_count; ++i) put_unit(copy + 2 * i, big, pt[i]);
        used += (new_bytes + 1) & ~(uint64_t)1;
        for (int i = 0; i < ref_count; ++i) {
            if (refs[i].kind == 'p') {
                const uint64_t value = (uint64_t)(uintptr_t)copy;
                memcpy(image + refs[i].at, &value, 8);
            } else {
                const int32_t disp = (int32_t)(copy - (image + refs[i].at + 7));
                memcpy(image + refs[i].at + 3, &disp, 4);
            }
        }
        ++stats->redirected;
    }
    return stats->in_place + stats->redirected;
}
