#include "rapunzel_font_ptbr.h"

#include <stdio.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof(*(a)))

enum {
    TABLE_RVA = 0x597ae0u, /* {u16 code, u16 width}[94], then 8 bytes of padding nothing else reads */
    PRELOAD_RVA = 0x637960u, /* the table's 94 codes as zero-terminated UTF-16BE text */
};

/* The font setup (CUSA14836-1.00, RVA 0x93f50): 0x62 glyph records for the sheet, filled from TABLE_RVA. */
static const struct {
    uint32_t rva;
    uint8_t bytes[8];
    uint8_t size;
} kSetupSites[] = {
    {0x94131u, {0xbf, 0x62, 0x00, 0x00, 0x00}, 5},                   /* mov edi, 0x62 (allocation) */
    {0x9413fu, {0x41, 0xc7, 0x47, 0x28, 0x62, 0x00, 0x00, 0x00}, 8}, /* mov dword [r15+0x28], 0x62 */
    {0x94272u, {0x48, 0x8d, 0x3d, 0x67, 0x38, 0x50, 0x00}, 7},       /* lea rdi, [TABLE_RVA] */
};

/* The replaced symbols: ♪ ♥ ♂ ED ★ ← × ℅ ○ □ △ and ';'. No Rapunzel message uses them; the preload text does. */
static const CfbRapunzelGlyph kGlyphs[] = {
    {0x00c0, 94, 0x0000, 0, 33, 'A', 27, CFB_RAPUNZEL_GRAVE},      /* À */
    {0x00c1, 95, 0x0000, 0, 33, 'A', 27, CFB_RAPUNZEL_ACUTE},      /* Á */
    {0x00c2, 3, '#', 28, 33, 'A', 27, CFB_RAPUNZEL_CIRCUMFLEX},    /* Â */
    {0x00c3, 4, '$', 31, 33, 'A', 27, CFB_RAPUNZEL_TILDE},         /* Ã */
    {0x00c7, 27, ';', 15, 35, 'C', 25, CFB_RAPUNZEL_CEDILLA},      /* Ç */
    {0x00c9, 28, '<', 31, 37, 'E', 27, CFB_RAPUNZEL_ACUTE},        /* É */
    {0x00ca, 30, '>', 34, 37, 'E', 27, CFB_RAPUNZEL_CIRCUMFLEX},   /* Ê */
    {0x00cd, 32, '@', 31, 41, 'I', 15, CFB_RAPUNZEL_ACUTE},        /* Í */
    {0x00d3, 61, ']', 33, 47, 'O', 27, CFB_RAPUNZEL_ACUTE},        /* Ó */
    {0x00d4, 63, '_', 28, 47, 'O', 27, CFB_RAPUNZEL_CIRCUMFLEX},   /* Ô */
    {0x00d5, 64, '`', 30, 47, 'O', 27, CFB_RAPUNZEL_TILDE},        /* Õ */
    {0x00da, 91, '{', 28, 53, 'U', 27, CFB_RAPUNZEL_ACUTE},        /* Ú */
    {0x00e1, 92, '|', 28, 65, 'a', 22, CFB_RAPUNZEL_ACUTE},        /* á */
    {0x00e3, 93, '}', 30, 65, 'a', 22, CFB_RAPUNZEL_TILDE},        /* ã */
};

static int g_ready;

const CfbRapunzelGlyph *cfb_rapunzel_font_ptbr_glyphs(size_t *count) {
    if (count) *count = COUNT(kGlyphs);
    return kGlyphs;
}

void cfb_rapunzel_font_ptbr_set_ready(int ready) { g_ready = ready != 0; }
int cfb_rapunzel_font_ptbr_ready(void) { return g_ready; }

static uint16_t read_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static uint16_t read_be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

static void write_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)(v >> 8);
}

static int fail(char *error, size_t error_size, const char *msg) {
    if (error && error_size) snprintf(error, error_size, "%s", msg);
    return 0;
}

int cfb_rapunzel_font_ptbr_apply(uint8_t *image, uint64_t size, const char *build, char *error, size_t error_size) {
    if (!image || !build || strcmp(build, "CUSA14836-1.00") != 0)
        return fail(error, error_size, "unsupported build for the pt-BR Rapunzel font");
    if (size < (uint64_t)TABLE_RVA + (CFB_RAPUNZEL_TABLE_ENTRIES + 2) * 4)
        return fail(error, error_size, "image too small for the Rapunzel glyph table");
    if (size < (uint64_t)PRELOAD_RVA + (CFB_RAPUNZEL_TABLE_ENTRIES + 1) * 2)
        return fail(error, error_size, "image too small for the Rapunzel preload text");
    for (size_t i = 0; i < COUNT(kSetupSites); ++i)
        if (memcmp(image + kSetupSites[i].rva, kSetupSites[i].bytes, kSetupSites[i].size) != 0)
            return fail(error, error_size, "Rapunzel font setup mismatch");

    uint8_t *table = image + TABLE_RVA;
    for (size_t i = 0; i < COUNT(kGlyphs); ++i) {
        const CfbRapunzelGlyph *g = &kGlyphs[i];
        const uint8_t *cell = table + (size_t)g->cell * 4;
        const uint8_t *base = table + (size_t)g->base_cell * 4;
        if (read_u16(cell) != g->old_code || read_u16(cell + 2) != g->old_width)
            return fail(error, error_size, "Rapunzel glyph table cell mismatch");
        if (read_u16(base) != g->base_code || read_u16(base + 2) != g->width)
            return fail(error, error_size, "Rapunzel glyph table letter mismatch");
    }
    uint8_t *preload = image + PRELOAD_RVA;
    for (size_t i = 0; i < CFB_RAPUNZEL_TABLE_ENTRIES; ++i)
        if (read_be16(preload + i * 2) != read_u16(table + i * 4))
            return fail(error, error_size, "Rapunzel preload text mismatch");
    if (read_be16(preload + CFB_RAPUNZEL_TABLE_ENTRIES * 2) != 0)
        return fail(error, error_size, "Rapunzel preload text mismatch");
    for (size_t i = 0; i < COUNT(kGlyphs); ++i) {
        uint8_t *cell = table + (size_t)kGlyphs[i].cell * 4;
        write_u16(cell, kGlyphs[i].code);
        write_u16(cell + 2, kGlyphs[i].width);
        /* The game preloads every glyph on entry and dereferences NULL for a code the table lacks. */
        if (kGlyphs[i].cell < CFB_RAPUNZEL_TABLE_ENTRIES) {
            preload[kGlyphs[i].cell * 2] = (uint8_t)(kGlyphs[i].code >> 8);
            preload[kGlyphs[i].cell * 2 + 1] = (uint8_t)(kGlyphs[i].code & 0xff);
        }
    }
    return (int)COUNT(kGlyphs);
}
