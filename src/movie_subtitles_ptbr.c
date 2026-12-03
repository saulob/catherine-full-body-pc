#include "movie_subtitles_ptbr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof(*(a)))

/* localization/pt-BR/movie_subtitles.tsv, assembled in (CMakeLists.txt rebuilds this file when it changes). */
#ifdef CFB_MOVIE_SUBTITLES_PTBR_PATH
#ifdef _WIN32
__asm__(".section .rdata,\"dr\"\n.balign 16\n.global cfb_movie_subtitles_tsv\ncfb_movie_subtitles_tsv:\n.incbin \"" CFB_MOVIE_SUBTITLES_PTBR_PATH
        "\"\n.global cfb_movie_subtitles_tsv_end\ncfb_movie_subtitles_tsv_end:\n.text\n");
#else
__asm__(".section .rodata\n.balign 16\n.hidden cfb_movie_subtitles_tsv\n.global cfb_movie_subtitles_tsv\ncfb_movie_subtitles_tsv:\n.incbin \"" CFB_MOVIE_SUBTITLES_PTBR_PATH
        "\"\n.hidden cfb_movie_subtitles_tsv_end\n.global cfb_movie_subtitles_tsv_end\ncfb_movie_subtitles_tsv_end:\n.previous\n");
#endif
extern const char cfb_movie_subtitles_tsv[], cfb_movie_subtitles_tsv_end[];
const char *cfb_movie_subtitles_ptbr_table(size_t *size) {
    if (size) *size = (size_t)(cfb_movie_subtitles_tsv_end - cfb_movie_subtitles_tsv);
    return cfb_movie_subtitles_tsv;
}
#else
const char *cfb_movie_subtitles_ptbr_table(size_t *size) {
    if (size) *size = 0;
    return "";
}
#endif

static const char kHeader[] = "row\ten_sha256\tpt_br";

/* CUSA14836-1.00: the cue lookup (0x14d6a0) and the cue reader in the player's update (0x14dbf8, 0x14dc08). */
static const CfbMovieSubtitleCode kCode[] = {
    {0x14d6ab, 7, {0x48, 0x8d, 0x05, 0x6e, 0xf6, 0x9e, 0x00}}, /* lea rax, [language index] */
    {0x14d6cd, 7, {0x48, 0x63, 0x08, 0x48, 0x83, 0xf9, 0x03}}, /* movsxd rcx, [rax]; cmp rcx, 3 */
    {0x14d6dc, 5, {0x48, 0x85, 0xc9, 0x74, 0x3d}},             /* test rcx, rcx; je (English) */
    {0x14d71e, 9, {0x48, 0x8d, 0x1d, 0xab, 0xc5, 0x7a, 0x00, 0x31, 0xff}}, /* lea rbx, [English table] */
    /* cmp [rbx], movie; add rbx, 0x648; up to 60 records */
    {0x14d730, 23, {0x39, 0x13, 0x74, 0x62, 0x48, 0x81, 0xc3, 0x48, 0x06, 0x00, 0x00, 0x48, 0x83, 0xff, 0x3b, 0x48, 0x8d,
                    0x7f, 0x01, 0x72, 0xeb, 0xe9, 0x95}},
    /* the table from the language pointers; cue list = table + record * 0x648 + 8, kept as the current cue */
    {0x14d796, 38, {0x83, 0xf9, 0x02, 0x77, 0x0b, 0x48, 0x8d, 0x05, 0xae, 0x46, 0x6e, 0x00, 0x4c, 0x8b, 0x04, 0xc8, 0x48,
                    0x63, 0xc7, 0x48, 0x69, 0xc0, 0x48, 0x06, 0x00, 0x00, 0x49, 0x8d, 0x4c, 0x00, 0x08, 0x48, 0x89, 0x0d,
                    0x84, 0x44, 0x9f, 0x00}},
    {0x14dbf8, 7, {0x48, 0x8b, 0x05, 0x41, 0x40, 0x9f, 0x00}}, /* mov rax, [current cue] */
    /* start <= time <= end: strncpy(player + 0x5f5, cue->text, 0x100) */
    {0x14dc08, 55, {0x8b, 0x4b, 0x40, 0x8b, 0x50, 0x04, 0x39, 0x08, 0x0f, 0x8f, 0xde, 0x00, 0x00, 0x00, 0x39, 0xca, 0x0f,
                    0x8c, 0xd6, 0x00, 0x00, 0x00, 0x4c, 0x8b, 0x78, 0x08, 0x4d, 0x85, 0xff, 0x0f, 0x84, 0xf6, 0x00, 0x00,
                    0x00, 0x48, 0x8d, 0xbb, 0xf5, 0x05, 0x00, 0x00, 0xba, 0x00, 0x01, 0x00, 0x00, 0x4c, 0x89, 0xfe, 0xe8,
                    0x61, 0x5f, 0x43, 0x00}},
    {0x14dcf8, 4, {0x48, 0x8d, 0x48, 0x10}}, /* next cue: +16 */
};

static const CfbMovieSubtitleSites kSites = {
    0x831e50u, 0x8f9cd0u, 60, 1188, 0x5f0dd8u, 0x5fa090u, 931,
    {0x90, 0xa0, 0xda, 0x34, 0xec, 0xe3, 0x53, 0xf5, 0x9f, 0x9b, 0xd3, 0x83, 0x58, 0x5b, 0x75, 0xe9,
     0x69, 0x2d, 0x99, 0xb7, 0xfa, 0xe0, 0x30, 0xea, 0x0e, 0x5f, 0xe7, 0xf9, 0x71, 0x18, 0xc9, 0x06},
    {0x1d, 0x8a, 0xdf, 0xc7, 0x85, 0x46, 0x9b, 0xa1, 0xc0, 0x56, 0x95, 0x57, 0xa7, 0x69, 0x95, 0xc5,
     0xf6, 0x93, 0x56, 0x7a, 0x95, 0x4e, 0x5a, 0xf5, 0x6e, 0x7c, 0x2c, 0x96, 0x92, 0x16, 0x55, 0x48},
    kCode, COUNT(kCode),
};

const CfbMovieSubtitleSites *cfb_movie_subtitles_ptbr_sites(const char *build) {
    return build && strcmp(build, "CUSA14836-1.00") == 0 ? &kSites : NULL;
}

/* ---- SHA-256 (FIPS 180-4) ---- */

static const uint32_t kK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(uint32_t h[8], const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t t1 = k + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + kK[i] + w[i];
        const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        k = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += k;
}

void cfb_movie_subtitles_sha256(const void *data, size_t size, uint8_t out[32]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const uint8_t *p = data;
    size_t left = size;
    for (; left >= 64; left -= 64, p += 64) sha256_block(h, p);
    uint8_t tail[128] = {0};
    memcpy(tail, p, left);
    tail[left] = 0x80;
    const size_t blocks = left < 56 ? 1 : 2;
    const uint64_t bits = (uint64_t)size * 8;
    for (int i = 0; i < 8; ++i) tail[blocks * 64 - 1 - i] = (uint8_t)(bits >> (i * 8));
    for (size_t i = 0; i < blocks; ++i) sha256_block(h, tail + i * 64);
    for (int i = 0; i < 8; ++i) {
        out[i * 4] = (uint8_t)(h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)h[i];
    }
}

/* ---- the image ---- */

static int32_t read_i32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return (int32_t)v;
}

static uint64_t read_u64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static int fail(char *error, size_t error_size, const char *msg) {
    if (error && error_size) snprintf(error, error_size, "%s", msg);
    return 0;
}

static int in_image(uint64_t size, uint64_t at, uint64_t length) { return at <= size && length <= size - at; }

/* Calls `visit` for every cue's text slot (image offset) up to each record's terminator; 0 for a record without one or a
 * slot outside the image. */
typedef int (*CueVisit)(void *context, uint64_t slot, uint64_t text);
static int walk_cues(const uint8_t *image, uint64_t size, const CfbMovieSubtitleSites *sites, CueVisit visit,
                     void *context) {
    const uint64_t base = (uint64_t)(uintptr_t)image;
    for (uint32_t r = 0; r < sites->records; ++r) {
        const uint64_t record = sites->english + (uint64_t)r * CFB_MOVIE_SUBTITLE_RECORD;
        int ended = 0;
        for (uint32_t c = 0; c < CFB_MOVIE_SUBTITLE_CUES && !ended; ++c) {
            const uint64_t cue = record + 8 + (uint64_t)c * 16;
            const uint64_t value = read_u64(image + cue + 8);
            if (read_i32(image + cue) == -1 && read_i32(image + cue + 4) == -1 && value == 0) {
                ended = 1;
                break;
            }
            if (value < base || value - base >= size || !visit(context, cue + 8, value - base)) return 0;
        }
        if (!ended) return 0;
    }
    return 1;
}

typedef struct Normalize {
    uint8_t *copy;
    uint64_t start;
} Normalize;

static int normalize_slot(void *context, uint64_t slot, uint64_t text) {
    Normalize *n = context;
    memcpy(n->copy + (slot - n->start), &text, 8);
    return 1;
}

int cfb_movie_subtitles_ptbr_measure(const uint8_t *image, uint64_t size, const CfbMovieSubtitleSites *sites,
                                     uint8_t rows_sha256[32], uint8_t table_sha256[32]) {
    if (!image || !sites || sites->rows >= sites->rows_end || !in_image(size, sites->rows, sites->rows_end - sites->rows))
        return 0;
    const uint64_t table_size = (uint64_t)sites->records * CFB_MOVIE_SUBTITLE_RECORD;
    if (!sites->records || !in_image(size, sites->english, table_size)) return 0;
    Normalize n = {malloc((size_t)table_size), sites->english};
    if (!n.copy) return 0;
    memcpy(n.copy, image + sites->english, (size_t)table_size);
    const int ok = walk_cues(image, size, sites, normalize_slot, &n);
    if (ok) {
        cfb_movie_subtitles_sha256(image + sites->rows, (size_t)(sites->rows_end - sites->rows), rows_sha256);
        cfb_movie_subtitles_sha256(n.copy, (size_t)table_size, table_sha256);
    }
    free(n.copy);
    return ok;
}

/* ---- the Portuguese rows ---- */

typedef struct Row {
    uint64_t at;      /* image offset of the English row */
    const char *text; /* Portuguese, not terminated */
    size_t length;
    int used;
} Row;

/* Text the player copies and draws as-is: valid UTF-8 of U+0020..U+FFFF (mbstowcs makes UTF-16 of 1-3 byte sequences), at
 * most 255 bytes and three lines. */
static int usable_text(const char *s, size_t n) {
    if (!n || n > CFB_MOVIE_SUBTITLE_TEXT_MAX) return 0;
    int breaks = 0;
    for (size_t i = 0; i < n;) {
        const uint8_t c = (uint8_t)s[i];
        if (c < 0x20 || c == 0x7f) return 0;
        if (c < 0x80) {
            if (c == '<' && n - i >= 4 && memcmp(s + i, "<BR>", 4) == 0) ++breaks;
            ++i;
            continue;
        }
        uint32_t cp;
        size_t len;
        if (c >= 0xc2 && c <= 0xdf) cp = c & 0x1f, len = 2;
        else if (c >= 0xe0 && c <= 0xef) cp = c & 0x0f, len = 3;
        else return 0;
        if (n - i < len) return 0;
        for (size_t k = 1; k < len; ++k) {
            const uint8_t t = (uint8_t)s[i + k];
            if ((t & 0xc0) != 0x80) return 0;
            cp = cp << 6 | (t & 0x3f);
        }
        if ((len == 3 && cp < 0x800) || (cp >= 0xd800 && cp <= 0xdfff) || cp < 0xa0) return 0;
        i += len;
    }
    return breaks < CFB_MOVIE_SUBTITLE_LINES;
}

static int hex_digest(const char *s, size_t n, uint8_t out[32]) {
    if (n != 64) return 0;
    for (size_t i = 0; i < 64; ++i) {
        const char c = s[i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) return 0;
        if (i % 2 == 0) out[i / 2] = (uint8_t)(v << 4);
        else out[i / 2] |= (uint8_t)v;
    }
    return 1;
}

/* Fills rows[].text from the table; 0 when its header is not the expected one. */
static int read_table(const uint8_t *image, Row *rows, uint32_t row_count, const char *table, size_t size,
                      CfbMovieSubtitleStats *stats) {
    const char *p = table, *end = table + size;
    if (size >= 3 && memcmp(p, "\xef\xbb\xbf", 3) == 0) p += 3;
    for (int first = 1; p < end; first = 0) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        const char *line_end = eol ? eol : end;
        const char *next = eol ? eol + 1 : end;
        if (line_end > p && line_end[-1] == '\r') --line_end;
        const size_t n = (size_t)(line_end - p);
        if (first) {
            if (n != sizeof(kHeader) - 1 || memcmp(p, kHeader, n) != 0) return 0;
            p = next;
            continue;
        }
        if (!n) {
            p = next;
            continue;
        }
        const char *tab1 = memchr(p, '\t', n);
        const char *tab2 = tab1 ? memchr(tab1 + 1, '\t', (size_t)(line_end - tab1 - 1)) : NULL;
        uint8_t digest[32];
        uint32_t index = 0;
        int ok = tab1 && tab2 && tab1 > p && tab1 - p <= 6 &&
                 !memchr(tab2 + 1, '\t', (size_t)(line_end - tab2 - 1)) &&
                 hex_digest(tab1 + 1, (size_t)(tab2 - tab1 - 1), digest) &&
                 usable_text(tab2 + 1, (size_t)(line_end - tab2 - 1));
        for (const char *d = p; ok && d < tab1; ++d) {
            if (*d < '0' || *d > '9') ok = 0;
            else index = index * 10 + (uint32_t)(*d - '0');
        }
        if (!ok) {
            ++stats->rejected;
        } else if (index >= row_count) {
            ++stats->stale;
        } else {
            uint8_t english[32];
            const char *text = (const char *)image + rows[index].at;
            cfb_movie_subtitles_sha256(text, strlen(text), english);
            if (memcmp(english, digest, 32) != 0) {
                ++stats->stale;
            } else if (rows[index].text) {
                ++stats->rejected;
            } else {
                rows[index].text = tab2 + 1;
                rows[index].length = (size_t)(line_end - tab2 - 1);
            }
        }
        p = next;
    }
    return 1;
}

typedef struct Plan {
    Row *rows;
    uint32_t count;
    uint64_t cues;
    char **target; /* per row: its Portuguese copy, while writing */
    uint8_t *image;
    int written;
} Plan;

static Row *find_row(const Plan *plan, uint64_t at) {
    uint32_t lo = 0, hi = plan->count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (plan->rows[mid].at < at) lo = mid + 1;
        else hi = mid;
    }
    return lo < plan->count && plan->rows[lo].at == at ? &plan->rows[lo] : NULL;
}

static int mark_used(void *context, uint64_t slot, uint64_t text) {
    Plan *plan = context;
    (void)slot;
    Row *row = find_row(plan, text);
    if (row) row->used = 1;
    ++plan->cues;
    return 1;
}

static int redirect(void *context, uint64_t slot, uint64_t text) {
    Plan *plan = context;
    Row *row = find_row(plan, text);
    if (row && row->text) {
        const uint64_t value = (uint64_t)(uintptr_t)plan->target[row - plan->rows];
        memcpy(plan->image + slot, &value, 8);
        ++plan->written;
    }
    return 1;
}

int cfb_movie_subtitles_ptbr_apply(uint8_t *image, uint64_t size, const CfbMovieSubtitleSites *sites, const char *table,
                                   size_t table_size, CfbMovieSubtitleStats *stats, char *error, size_t error_size) {
    CfbMovieSubtitleStats local;
    if (!stats) stats = &local;
    memset(stats, 0, sizeof(*stats));
    if (!image || !sites) return fail(error, error_size, "unsupported build for pt-BR movie subtitles");
    if (!table) return fail(error, error_size, "no pt-BR movie subtitle table");
    for (size_t i = 0; i < sites->code_count; ++i) {
        const CfbMovieSubtitleCode *c = &sites->code[i];
        if (!in_image(size, c->rva, c->size) || memcmp(image + c->rva, c->bytes, c->size) != 0)
            return fail(error, error_size, "movie subtitle code mismatch");
    }
    if (!in_image(size, sites->language_table, 8) ||
        read_u64(image + sites->language_table) != (uint64_t)(uintptr_t)image + sites->english)
        return fail(error, error_size, "movie subtitle language table mismatch");
    uint8_t rows_sha[32], table_sha[32];
    if (!cfb_movie_subtitles_ptbr_measure(image, size, sites, rows_sha, table_sha))
        return fail(error, error_size, "movie subtitle cue table out of range");
    if (memcmp(rows_sha, sites->rows_sha256, 32) != 0) return fail(error, error_size, "movie subtitle rows mismatch");
    if (memcmp(table_sha, sites->table_sha256, 32) != 0) return fail(error, error_size, "movie subtitle cue table mismatch");
    if (image[sites->rows_end - 1] != 0) return fail(error, error_size, "movie subtitle rows unterminated");

    Plan plan = {calloc(sites->row_count ? sites->row_count : 1, sizeof(Row)), 0, 0, NULL, image, 0};
    if (!plan.rows) return fail(error, error_size, "out of memory");
    for (uint64_t at = sites->rows; at < sites->rows_end;) {
        const size_t n = strlen((const char *)image + at);
        if (n) {
            if (plan.count == sites->row_count) break;
            plan.rows[plan.count++].at = at;
        }
        at += n + 1;
    }
    int result = 0;
    if (plan.count != sites->row_count) {
        fail(error, error_size, "movie subtitle row count mismatch");
    } else if (!walk_cues(image, size, sites, mark_used, &plan) || plan.cues != sites->cues) {
        fail(error, error_size, "movie subtitle cue count mismatch");
    } else if (!read_table(image, plan.rows, plan.count, table, table_size, stats)) {
        fail(error, error_size, "pt-BR movie subtitle table header mismatch");
    } else {
        size_t bytes = 0;
        for (uint32_t i = 0; i < plan.count; ++i) {
            if (!plan.rows[i].used) {
                plan.rows[i].text = NULL;
                continue;
            }
            ++stats->rows;
            if (plan.rows[i].text) {
                ++stats->translated;
                bytes += plan.rows[i].length + 1;
            }
        }
        char *block = bytes ? malloc(bytes) : NULL;
        plan.target = calloc(plan.count, sizeof(char *));
        if (!bytes) {
            fail(error, error_size, "no usable pt-BR movie subtitle row");
        } else if (!block || !plan.target) {
            free(block);
            fail(error, error_size, "out of memory");
        } else {
            char *at = block;
            for (uint32_t i = 0; i < plan.count; ++i) {
                if (!plan.rows[i].text) continue;
                memcpy(at, plan.rows[i].text, plan.rows[i].length);
                at[plan.rows[i].length] = 0;
                plan.target[i] = at;
                at += plan.rows[i].length + 1;
            }
            walk_cues(image, size, sites, redirect, &plan);
            stats->cues = plan.written;
            result = plan.written;
        }
    }
    free(plan.target);
    free(plan.rows);
    return result;
}
