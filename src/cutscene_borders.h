/* Remove Cutscene Borders: real-time cutscenes draw two black bars over a full 16:9 picture, and the screen fade keeps
 * to the area between them. The game skips both when its game flag 4 is set; these changes always take that path. */
#ifndef CFB_CUTSCENE_BORDERS_H
#define CFB_CUTSCENE_BORDERS_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *build;     /* CfbGameBuild key */
    uint32_t bars;         /* the canvas size, game flag 4, then the two bars */
    uint32_t fade;         /* the bar amount, the canvas size, game flag 4, then the fade's rectangle */
    uint32_t bar_amount;   /* float: 0 without bars, 1 with whole bars */
    uint32_t canvas_width; /* int, followed by the height */
    uint32_t game_flags;   /* returns the flags object */
    uint32_t flag_is_set;  /* (flags object, flag) */
    uint32_t draw_rect;
} CfbCutsceneBordersSites;

const CfbCutsceneBordersSites *cfb_cutscene_borders_sites(const char *build);

/* The patterns cfb_cutscene_borders_plan expects once each, for build diagnostics. */
const CfbLocator *cfb_cutscene_borders_locators(size_t *count);

/* The changes; 0 with a message when the bars or the fade are not the verified ones (`out` is then empty). */
int cfb_cutscene_borders_plan(const uint8_t *image, uint64_t size, const CfbCutsceneBordersSites *sites,
                              CfbPatchSet *out, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
