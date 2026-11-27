/* Skip Intro: the first title sequence shows the ATLUS and CRI logos, then the opening movie (mov150), then the title
 * screen. With the setting on, the two logo calls are removed and the opening movie call returns as a movie that played
 * to its end does, so the game's own path to the title screen follows. Its other call of the movie player (the attract
 * movie, mov023) and every other movie are left as they are. */
#ifndef CFB_SKIP_INTRO_H
#define CFB_SKIP_INTRO_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *build;      /* CfbGameBuild key */
    uint32_t atlus_name;    /* lea rdi, "title/ATLUS_logo.dds" */
    uint32_t cri_name;      /* lea rdi, "title/cri_logo.dds" */
    uint32_t atlus_logo;    /* call show_logo for title/ATLUS_logo.dds */
    uint32_t cri_logo;      /* call show_logo for title/cri_logo.dds */
    uint32_t opening_movie; /* call play_movie for movie 150 */
    uint32_t attract_movie; /* call play_movie for movie 23 */
    uint32_t show_logo;
    uint32_t play_movie;    /* returns 1 when the player skipped the movie, 0 when it played to its end */
    uint32_t after_movie;   /* where the title sequence continues after a movie that played to its end */
} CfbSkipIntroSites;

const CfbSkipIntroSites *cfb_skip_intro_sites(const char *build);

/* The patterns cfb_skip_intro_plan expects once each, for build diagnostics. */
const CfbLocator *cfb_skip_intro_locators(size_t *count);

/* The changes; 0 with a message when the title sequence is not the verified one (`out` is then empty). Reads only. */
int cfb_skip_intro_plan(const uint8_t *image, uint64_t size, const CfbSkipIntroSites *sites, CfbPatchSet *out,
                        char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
