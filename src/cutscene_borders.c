#include "cutscene_borders.h"

#include <stdio.h>
#include <string.h>

#define ANY CFB_ANY
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static const CfbCutsceneBordersSites kSites[] = {
    {"CUSA14836-1.00", 0x7f771, 0xc785b, 0xb3b0e4, 0xb3cd30, 0xdd180, 0xdbab0, 0xb1100},
};

const CfbCutsceneBordersSites *cfb_cutscene_borders_sites(const char *build) {
    for (size_t i = 0; build && i < COUNT(kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

/* Unless flag 4 is set, a rectangle 131 * amount high at the top and one 132 * amount high at the bottom. */
static const short kBars[] = {
    0x48, 0x8d, 0x05, ANY,  ANY,  ANY,  ANY,  0x48, 0x8d, 0x0d, ANY,  ANY,  ANY,  ANY,  0xc5, 0xfa, 0x11,
    0x55, 0xb0, 0xc5, 0xe2, 0x2a, 0x00, 0x8b, 0x19, 0xc5, 0xfa, 0x11, 0x45, 0xb4, 0xe8, ANY,  ANY,  ANY,
    ANY,  0xbe, 0x04, 0x00, 0x00, 0x00, 0x48, 0x89, 0xc7, 0xe8, ANY,  ANY,  ANY,  ANY,  0xc5, 0xfa, 0x10,
    0x55, 0xb0, 0x84, 0xc0, 0x75, 0x6b, 0xc5, 0xea, 0x59, 0x1d, ANY,  ANY,  ANY,  ANY,  0xc5, 0xfa, 0x10,
    0x55, 0xb4, 0xc5, 0xda, 0x2a, 0xc3, 0xc5, 0xf0, 0x57, 0xc9, 0xc5, 0xd8, 0x57, 0xe4, 0xbf, 0xff, 0x00,
    0x00, 0x00, 0xbe, 0x01, 0x00, 0x00, 0x00, 0x31, 0xd2, 0x31, 0xc9, 0xc5, 0xfa, 0x11, 0x45, 0xac, 0xc5,
    0xf8, 0x57, 0xc0, 0xe8, ANY,  ANY,  ANY,  ANY,  0xc5, 0xfa, 0x10, 0x45, 0xb0, 0xc5, 0xfa, 0x10, 0x55,
    0xb4, 0xc5, 0xd8, 0x57, 0xe4, 0xbf, 0xff, 0x00, 0x00, 0x00, 0xbe, 0x01, 0x00, 0x00, 0x00, 0x31, 0xd2,
    0x31, 0xc9, 0xc5, 0xfa, 0x59, 0x1d, ANY,  ANY,  ANY,  ANY,  0xc5, 0xfa, 0x10, 0x45, 0xac, 0xc5, 0xfa,
    0x5c, 0xcb, 0xc5, 0xf8, 0x57, 0xc0, 0xe8, ANY,  ANY,  ANY,  ANY,
};
enum {
    kBarsWidthAt = 0, kBarsHeightAt = 7, kBarsFlagsAt = 30, kBarsFlagAt = 43, kBarsBranchAt = 55, kBarsTopSizeAt = 57,
    kBarsTopAt = 105, kBarsBottomSizeAt = 138, kBarsBottomAt = 159
};
/* flag_is_set(game_flags(), 4) ? the whole canvas : the area between the bars; the branch goes to the second one. */
static const short kFade[] = {
    0x48, 0x8d, 0x05, ANY,  ANY,  ANY,  ANY,  0xc5, 0xfa, 0x10, 0x00, 0x48, 0x8d, 0x05, ANY,  ANY,  ANY,  ANY,  0xc5,
    0xfa, 0x11, 0x45, 0xbc, 0xc5, 0xda, 0x2a, 0x00, 0x48, 0x8d, 0x05, ANY,  ANY,  ANY,  ANY,  0xc5, 0xfa, 0x11, 0x45,
    0xc0, 0xc5, 0xda, 0x2a, 0x00, 0xc5, 0xfa, 0x11, 0x45, 0xc4, 0xe8, ANY,  ANY,  ANY,  ANY,  0xbe, 0x04, 0x00, 0x00,
    0x00, 0x48, 0x89, 0xc7, 0xe8, ANY,  ANY,  ANY,  ANY,  0x84, 0xc0, 0x74, 0x4c, 0xc5, 0xfa, 0x10, 0x05, ANY,  ANY,
    ANY,  ANY,  0x8b, 0x73, 0x08, 0xc5, 0xfa, 0x10, 0x55, 0xc0, 0xc5, 0xfa, 0x10, 0x5d, 0xc4, 0xc5, 0xd8, 0x57, 0xe4,
    0x31, 0xd2, 0xc5, 0xfa, 0x59, 0x4b, 0x58, 0xc5, 0xfa, 0x2c, 0xc1, 0xc5, 0xfa, 0x59, 0x4b, 0x5c, 0xc1, 0xe0, 0x18,
    0xc5, 0xfa, 0x2c, 0xc9, 0xc5, 0xfa, 0x59, 0x4b, 0x60, 0xc5, 0xfa, 0x59, 0x43, 0x64, 0x0f, 0xb6, 0xc9, 0xc1, 0xe1,
    0x10, 0x09, 0xc1, 0xc5, 0xfa, 0x2c, 0xc1, 0xc5, 0xf0, 0x57, 0xc9, 0xeb, 0x5b,
};
enum {
    kFadeAmountAt = 0, kFadeWidthAt = 11, kFadeHeightAt = 27, kFadeFlagsAt = 48, kFadeFlagAt = 61, kFadeBranchAt = 68,
    kFadeAreaAt = 165, kFadeDrawAt = 260
};

static const CfbLocator kLocators[] = {
    {"cutscene bars", kBars, COUNT(kBars)},
    {"screen fade area", kFade, COUNT(kFade)},
};

const CfbLocator *cfb_cutscene_borders_locators(size_t *count) {
    *count = COUNT(kLocators);
    return kLocators;
}

static int fail(char *error, size_t size, const char *what) {
    if (error && size) snprintf(error, size, "%s", what);
    return 0;
}

static int unique_at(const uint8_t *image, uint64_t size, uint64_t start, const short *pattern, size_t count) {
    uint64_t first = 0;
    return cfb_pattern_at(image, size, start, pattern, count) &&
           cfb_pattern_count(image, size, pattern, count, 2, &first) == 1 && first == start;
}

static int calls(const uint8_t *image, uint64_t size, uint64_t call, uint64_t function) {
    return call < size && image[call] == 0xe8 && cfb_rel32_target(image, size, call, 5) == function;
}

/* `instruction`, 8 bytes with a rip-relative operand at its end, multiplies by the float `value`. */
static int scales_by(const uint8_t *image, uint64_t size, uint64_t instruction, float value) {
    const uint64_t at = cfb_rel32_target(image, size, instruction, 8);
    return at != UINT64_MAX && size - at >= sizeof(value) && !memcmp(image + at, &value, sizeof(value));
}

int cfb_cutscene_borders_plan(const uint8_t *image, uint64_t size, const CfbCutsceneBordersSites *sites,
                              CfbPatchSet *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (!sites) return fail(error, error_size, "not a supported game build");
    const uint64_t bars = sites->bars, fade = sites->fade, width = sites->canvas_width, height = width + 4;
    if (!unique_at(image, size, bars, kBars, COUNT(kBars)) ||
        cfb_rel32_target(image, size, bars + kBarsWidthAt, 7) != width ||
        cfb_rel32_target(image, size, bars + kBarsHeightAt, 7) != height ||
        !calls(image, size, bars + kBarsFlagsAt, sites->game_flags) ||
        !calls(image, size, bars + kBarsFlagAt, sites->flag_is_set) ||
        !calls(image, size, bars + kBarsTopAt, sites->draw_rect) ||
        !calls(image, size, bars + kBarsBottomAt, sites->draw_rect) ||
        !scales_by(image, size, bars + kBarsTopSizeAt, 131.0f) ||
        !scales_by(image, size, bars + kBarsBottomSizeAt, 132.0f))
        return fail(error, error_size, "the cutscene bars differ");
    if (!unique_at(image, size, fade, kFade, COUNT(kFade)) ||
        cfb_rel32_target(image, size, fade + kFadeAmountAt, 7) != sites->bar_amount ||
        cfb_rel32_target(image, size, fade + kFadeWidthAt, 7) != width ||
        cfb_rel32_target(image, size, fade + kFadeHeightAt, 7) != height ||
        !calls(image, size, fade + kFadeFlagsAt, sites->game_flags) ||
        !calls(image, size, fade + kFadeFlagAt, sites->flag_is_set) ||
        !calls(image, size, fade + kFadeDrawAt, sites->draw_rect) ||
        !scales_by(image, size, fade + kFadeAreaAt, 131.0f))
        return fail(error, error_size, "the screen fade differs");

    static const uint8_t kSkipIfSet[] = {0x75, 0x6b}, kSkip[] = {0xeb, 0x6b};
    static const uint8_t kAreaIfClear[] = {0x74, 0x4c}, kWholeCanvas[] = {0x66, 0x90};
    CfbPatchSet set = {0};
    if (!cfb_patch_add(&set, "cutscene bars", bars + kBarsBranchAt, kSkipIfSet, kSkip, 2, error, error_size) ||
        !cfb_patch_add(&set, "screen fade area", fade + kFadeBranchAt, kAreaIfClear, kWholeCanvas, 2, error,
                       error_size) ||
        !cfb_patch_check(image, size, &set, error, error_size))
        return 0;
    *out = set;
    return 1;
}
