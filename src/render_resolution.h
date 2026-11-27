/* Internal render resolution: the size the game's GFD engine renders at, chosen in the launcher (render_resolution).
 * The game draws its 2D layer (menus, text, logos, movies, fades) in pixels of a 1920x1080 screen, and its 2D shaders turn
 * a pixel into a screen position with half the bound target's size. Above or below Native, the engine's screen size
 * getters keep answering 1920x1080 and a render-sized target takes that half size, so the 2D layer covers the picture
 * as it does at Native; every other target keeps its own pixels. */
#ifndef CFB_RENDER_RESOLUTION_H
#define CFB_RENDER_RESOLUTION_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *key;  /* render_resolution in cfb.ini */
    const char *name; /* launcher label */
    int width, height;
} CfbResolution;

#define CFB_RESOLUTION_COUNT 6
#define CFB_NATIVE_WIDTH 1920
#define CFB_NATIVE_HEIGHT 1080
extern const CfbResolution cfb_resolutions[CFB_RESOLUTION_COUNT];

/* The index of a key; -1 when it is not one. */
int cfb_resolution_find(const char *key);
/* The index of a key, 0 (Native) when it is not one. */
int cfb_resolution_index(const char *key);

/* Image offsets of one executable's verified sites. */
typedef struct {
    const char *build;        /* CfbGameBuild key */
    uint32_t config_load;     /* vmovups ymm0, [config]: the engine's start-up settings are copied from it */
    uint32_t config;          /* 0, width, height, 32, 30 (frame rate), 0, 1 GiB, 32 MiB */
    uint32_t reflection;      /* lea r8, "reflectionMap"; mov edi, 1920; mov esi, 1080; ...; call create_target */
    uint32_t create_target;   /* the engine's render target constructor */
    uint32_t heap_reader;     /* lea rcx, [heap]: the GPU heap's direct memory allocation */
    uint32_t system_heap_reader; /* lea rax, [heap]: the system heap takes the direct memory the GPU heap leaves */
    uint32_t heap;            /* uint64: the GPU heap's size, 2 GiB */
    uint32_t screen_getters;  /* the screen width and height getters, then the safe area query */
    uint32_t frame_screen;    /* lea r12, [graphics]: each frame's 2D half size, before any target is bound */
    uint32_t screen_setter;   /* the 2D half size and the pixel shaders' screen size, at each target bind */
    uint32_t graphics;        /* the engine's globals: render width at +0x50, height at +0x54 */
} CfbResolutionSites;

/* The verified sites of a build key; NULL for any other build. */
const CfbResolutionSites *cfb_resolution_sites(const char *build);

/* The patterns cfb_resolution_plan expects once each, for build diagnostics. */
const CfbLocator *cfb_resolution_locators(size_t *count);

/* Bytes the GPU heap needs beside its native 2 GiB for the targets of a width x height render, in 2 MiB steps; 0 at
 * or below the native pixel count and for an invalid size. */
uint64_t cfb_resolution_heap_growth(int width, int height);

/* The changes that make the engine render at `target`: none for Native. `screen_setter` is the address the engine's
 * target-bind screen size jumps to (cfb_ui_screen_size). 0 with a message when the image is not the verified one;
 * `out` is then empty. Reads only. */
int cfb_resolution_plan(const uint8_t *image, uint64_t size, const CfbResolutionSites *sites,
                        const CfbResolution *target, uint64_t screen_setter, CfbPatchSet *out, char *error,
                        size_t error_size);

#define CFB_UI_WIDTH CFB_NATIVE_WIDTH
#define CFB_UI_HEIGHT CFB_NATIVE_HEIGHT

#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
#define CFB_GUEST_ABI __attribute__((sysv_abi))
#else
#define CFB_GUEST_ABI
#endif

typedef void (*CfbUiLog)(const char *line);

/* Sets the render size whose targets the 2D layer covers from the 1920x1080 canvas; 0 x 0 turns that off. `log`, when
 * set, hears of each distinct target size once (16 at most). Before guest code runs. */
void cfb_ui_canvas_start(int render_width, int render_height, CfbUiLog log);

/* Half the size the 2D shaders divide a pixel by for a bound target of width x height; 1 when that is the canvas's. */
int cfb_ui_half_size(float width, float height, float half[2]);

/* Replaces the engine's target-bind screen size: the same shader constants, with cfb_ui_half_size's half size. */
CFB_GUEST_ABI void cfb_ui_screen_size(uint8_t *constants, float width, float height);

/* Shader constant offsets the engine's 2D and pixel shaders read. */
enum {
    CFB_SCREEN_SCALE = 0x10,   /* 1.0, 0.5 */
    CFB_SCREEN_HALF = 0x18,    /* the 2D shaders' half size */
    CFB_SCREEN_DIRTY = 0x314,  /* bit 0: upload the constants above */
    CFB_SCREEN_SIZE = 0x360,   /* the bound target: width, height, 1 / width, 1 / height */
    CFB_SCREEN_CONSTANTS = 0x370
};

#ifdef __cplusplus
}
#endif

#endif
