/* Portuguese (Brazil) subtitles for the movies (cutscenes).
 *
 * The movie player draws a subtitle row from a per-language cue table in the executable's data: 60 records of
 * {int32 movie, int32 0, {int32 start_us, int32 end_us, char *text}[100]}, each ended by {-1, -1, NULL}. The language
 * index (0 = English, which the pt-BR text language reports) selects the table through a pointer array. The text pointers
 * are relocated slots into a UTF-8 row list in read-only data; the player copies the row with strncpy(buf, text, 256),
 * splits it at "<BR>" into at most three lines and draws them with font/Catherine.ttf (mbstowcs: UTF-8 to UTF-16).
 * pt-BR points the English slots at Portuguese rows the loader owns; no byte of the rows is changed. */
#ifndef CFB_MOVIE_SUBTITLES_PTBR_H
#define CFB_MOVIE_SUBTITLES_PTBR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CFB_MOVIE_SUBTITLE_RECORD = 0x648,
    CFB_MOVIE_SUBTITLE_CUES = 100,
    CFB_MOVIE_SUBTITLE_TEXT_MAX = 255, /* the player's 256-byte strncpy buffer, NUL included */
    CFB_MOVIE_SUBTITLE_LINES = 3,      /* the player splits at the first two "<BR>" */
};

typedef struct CfbMovieSubtitleCode {
    uint32_t rva;
    uint8_t size;
    uint8_t bytes[56];
} CfbMovieSubtitleCode;

typedef struct CfbMovieSubtitleSites {
    uint64_t language_table; /* pointer slot of language 0 */
    uint64_t english;        /* the English cue table */
    uint32_t records;
    uint32_t cues;           /* cues in all records, terminators excluded */
    uint64_t rows, rows_end; /* the English rows: NUL-terminated, consecutive; row n is the n-th non-empty one */
    uint32_t row_count;
    uint8_t rows_sha256[32];  /* of [rows, rows_end) */
    uint8_t table_sha256[32]; /* of the cue table with each text slot as the row's image offset */
    const CfbMovieSubtitleCode *code;
    size_t code_count;
} CfbMovieSubtitleSites;

typedef struct CfbMovieSubtitleStats {
    int rows;       /* English rows the cue table uses */
    int translated; /* of those, rows with a usable Portuguese row */
    int cues;       /* text slots redirected */
    int rejected;   /* table lines not usable: malformed, too long, more than three lines, invalid UTF-8, duplicate */
    int stale;      /* table lines whose English text is not the row's (or no such row) */
} CfbMovieSubtitleStats;

/* The supported build's sites, or NULL. */
const CfbMovieSubtitleSites *cfb_movie_subtitles_ptbr_sites(const char *build);

/* localization/pt-BR/movie_subtitles.tsv as built in: "row\ten_sha256\tpt_br" lines after that header. */
const char *cfb_movie_subtitles_ptbr_table(size_t *size);

/* SHA-256 of [data, data + size). */
void cfb_movie_subtitles_sha256(const void *data, size_t size, uint8_t out[32]);

/* The rows' and the cue table's fingerprints as `sites` defines them, on a relocated image; 0 when out of range. */
int cfb_movie_subtitles_ptbr_measure(const uint8_t *image, uint64_t size, const CfbMovieSubtitleSites *sites,
                                     uint8_t rows_sha256[32], uint8_t table_sha256[32]);

/* After the relocations: verifies the code sites, the language pointer, the rows and the cue table, then points every
 * English cue whose row has a usable Portuguese row at a copy of it (allocated here and never freed: the game keeps the
 * pointers). Returns the number of slots changed, or 0 without modifying memory when verification fails or no row is
 * usable. */
int cfb_movie_subtitles_ptbr_apply(uint8_t *image, uint64_t size, const CfbMovieSubtitleSites *sites, const char *table,
                                   size_t table_size, CfbMovieSubtitleStats *stats, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
