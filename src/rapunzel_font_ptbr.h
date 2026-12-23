/* Portuguese (Brazil) accented letters for the Rapunzel arcade font (font/rapunzel_font02.dds in data/Base.cpk).
 *
 * The game draws Rapunzel's text from a 512 x 256 DXT5 sheet cut into 36 x 36 cells (14 x 7, row-major). Each cell's
 * UTF-16 code unit and advance come from a 94-entry {u16 code, u16 width} table in the executable's read-only data,
 * which the font setup copies into its glyph records; the text renderer finds a glyph by searching those records for the
 * code unit. pt-BR puts accented capitals (and two lowercase letters) into cells whose symbols no Rapunzel message uses,
 * composes them in the texture from the player's own sheet (launcher/rapunzel_font.cpp) and points the table, and the
 * text that preloads every glyph when Rapunzel opens, at them. */
#ifndef CFB_RAPUNZEL_FONT_PTBR_H
#define CFB_RAPUNZEL_FONT_PTBR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CFB_RAPUNZEL_CELL = 36,
    CFB_RAPUNZEL_COLUMNS = 14,
    CFB_RAPUNZEL_TABLE_ENTRIES = 94,
};

enum CfbRapunzelMark {
    CFB_RAPUNZEL_ACUTE = 1,
    CFB_RAPUNZEL_GRAVE,
    CFB_RAPUNZEL_CIRCUMFLEX,
    CFB_RAPUNZEL_TILDE,
    CFB_RAPUNZEL_CEDILLA,
};

typedef struct CfbRapunzelGlyph {
    uint16_t code;      /* the accented letter */
    uint8_t cell;       /* where it is drawn */
    uint16_t old_code;  /* the unused symbol the cell held (0: an empty cell) */
    uint16_t old_width;
    uint8_t base_cell;  /* the letter it is made from */
    uint16_t base_code;
    uint16_t width;     /* the base letter's advance */
    uint8_t mark;       /* CfbRapunzelMark */
} CfbRapunzelGlyph;

const CfbRapunzelGlyph *cfb_rapunzel_font_ptbr_glyphs(size_t *count);

/* Set by the pt-BR installation once the composed texture is in its overlay; the table is changed only then. */
void cfb_rapunzel_font_ptbr_set_ready(int ready);
int cfb_rapunzel_font_ptbr_ready(void);

/* Verifies the glyph table, its preload text and the font setup at the supported build's sites, then writes the accented
 * letters' codes and widths. Returns the number of glyphs added, or 0 without modifying memory when verification fails. */
int cfb_rapunzel_font_ptbr_apply(uint8_t *image, uint64_t size, const char *build, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
