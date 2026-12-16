/* No Clothes: hides the remaining clothing geometries of the character models (Vincent's boxers and the clothing and
 * outline parts left in the body models the launcher substitutes), through the engine's own geometry visibility flag.
 * The geometry reader's slot of the attachment table points at a host wrapper that sets the flag on identified
 * geometries as they load; the game's clones inherit it. Models loaded while it is off keep their clothes until the
 * game loads them again, and the other way round. */
#ifndef CFB_NO_CLOTHES_H
#define CFB_NO_CLOTHES_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *build;        /* CfbGameBuild key */
    uint32_t table;           /* the geometry entry of the attachment type table: name at +0, reader at +0x38 */
    uint32_t type_name;       /* "geometry" */
    uint32_t read;            /* the geometry reader */
    uint32_t set_visible;     /* the visibility setter: flag 0x20 at +0x20 hides */
    uint32_t clone_hidden;    /* the clone copies the hidden flag */
    uint32_t material_store;  /* the reader keeps the material at +0x60 */
    uint32_t authored_hidden; /* the file's hidden flag becomes the same flag */
    uint32_t counts;          /* attributes at +0x30, vertex count at +0x34 */
    uint32_t material_name;   /* the material lookup compares the name string at +0x90 */
    uint32_t string_text;     /* a name string keeps its text at +8 */
} CfbNoClothesSites;

const CfbNoClothesSites *cfb_no_clothes_sites(const char *build);

/* The code patterns the feature expects once each, for build diagnostics. */
const CfbLocator *cfb_no_clothes_locators(size_t *count);

/* One clothing geometry of the original models: material, vertex count and vertex attributes. */
typedef struct {
    const char *material;
    uint32_t vertices;
    uint32_t attributes;
    const char *model;
} CfbNoClothesPart;

const CfbNoClothesPart *cfb_no_clothes_parts(size_t *count);
/* The part's index, or -1. */
int cfb_no_clothes_identify(const char *material, uint32_t vertices, uint32_t attributes);

/* Checks the code sites and the relocated table, then points the reader slot at `handler`; nothing is written when a
 * check fails. After the relocations. */
int cfb_no_clothes_install(uint8_t *image, uint64_t size, const CfbNoClothesSites *sites, uint64_t handler,
                           char *error, size_t error_size);
/* Puts the game's reader back when the slot still holds `handler`. */
int cfb_no_clothes_uninstall(uint8_t *image, uint64_t size, const CfbNoClothesSites *sites, uint64_t handler);
int cfb_no_clothes_installed(void);

void cfb_no_clothes_set_enabled(int enabled);
int cfb_no_clothes_enabled(void);
/* Online Play: the option is off. */
void cfb_no_clothes_set_online(int online);
int cfb_no_clothes_online_locked(void);

typedef struct {
    uint32_t hidden;       /* identified geometries loaded hidden */
    uint32_t kept;         /* identified geometries loaded while off */
    uint32_t incompatible; /* clothing-named geometries that are no known part */
} CfbNoClothesCounts;
void cfb_no_clothes_counts(CfbNoClothesCounts *out);

/* The reader slot's host side. */
CFB_GUEST_ABI void *cfb_no_clothes_read_geometry(void *reader);
/* What the wrapper does with a geometry the game's reader returned. */
void cfb_no_clothes_inspect(uint8_t *geometry);

/* For tests: forget everything; and stand `reader` in for the game's geometry reader. */
void cfb_no_clothes_reset(void);
void cfb_no_clothes_set_reader(uint64_t reader);

#ifdef __cplusplus
}
#endif

#endif
