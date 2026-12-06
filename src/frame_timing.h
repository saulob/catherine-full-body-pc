/* The game's own frame timing: the engine asks for 30 frames a second at start, requests flip rate 1 (every second
 * 60 Hz vblank) for each frame, and steps its game processes once a frame without elapsed time. The frame rates
 * above 30 FPS change it by one byte of the flip rate setter. */
#ifndef CFB_FRAME_TIMING_H
#define CFB_FRAME_TIMING_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *build;          /* CfbGameBuild key */
    uint32_t startup_request;   /* movabs rax with the start-up settings' frame rate (30) in its high half */
    uint32_t engine_default;    /* the engine keeps that rate, or 30 when it is 0 */
    uint32_t flip_rate_request; /* each frame: flip_rate_setter(this, engine rate) */
    uint32_t flip_rate_setter;  /* 30 -> sceVideoOutSetFlipRate 1, 15 -> 2, anything else -> 0 */
    uint32_t process_step;      /* the shared task that steps a game process, without elapsed time */
    uint32_t framework;         /* the engine's frame state; its frame rate is at +0x2c */
} CfbFrameTimingSites;

const CfbFrameTimingSites *cfb_frame_timing_sites(const char *build);

/* The patterns cfb_frame_timing_check expects once each, for build diagnostics. */
const CfbLocator *cfb_frame_timing_locators(size_t *count);

/* 1 when the image has the verified original timing; 0 with the first difference in `error`. Reads only. */
int cfb_frame_timing_check(const uint8_t *image, uint64_t size, const CfbFrameTimingSites *sites, char *error,
                           size_t error_size);

/* Above 30 FPS: the setter compares the engine's rate with 31 instead of 30, so it asks for flip rate 0 and the whole
 * original engine frame (logic, fibers, render) runs every vblank, at the engine rate; src/game_timing.h keeps the
 * game's authored timing. 0 with a message and `out` empty when the timing is not the verified one. */
int cfb_frame_timing_plan_every_vblank(const uint8_t *image, uint64_t size, const CfbFrameTimingSites *sites,
                                       CfbPatchSet *out, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
