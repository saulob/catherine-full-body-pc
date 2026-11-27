#include "skip_intro.h"

#include <stdio.h>
#include <string.h>

#define ANY CFB_ANY
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static const CfbSkipIntroSites kSites[] = {
    {"CUSA14836-1.00", 0x3878be, 0x38792c, 0x387970, 0x3879ca, 0x387a31, 0x387cfd, 0x387f10, 0x388120, 0x387b43},
};

const CfbSkipIntroSites *cfb_skip_intro_sites(const char *build) {
    for (size_t i = 0; build && i < COUNT(kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

/* lea rdi, name; mov esi, 1; xor edx, edx; call (texture load) */
static const short kLogoLoad[] = {0x48, 0x8d, 0x3d, ANY, ANY, ANY, ANY, 0xbe, 0x01, 0x00,
                                  0x00, 0x00, 0x31, 0xd2, 0xe8, ANY, ANY, ANY, ANY};
/* show_logo(this, ATLUS texture), then the CRI texture is kept and the ATLUS one released. */
static const short kAtlusCall[] = {0x4c, 0x89, 0xe7, 0x48, 0x89, 0xde, 0x49, 0x89, 0xc5,
                                   0xe8, ANY,  ANY,  ANY,  ANY,  0x48, 0x89, 0xdf, 0xe8};
enum { kAtlusCallAt = 9 };
/* show_logo(this, CRI texture), then the CRI texture is released. */
static const short kCriCall[] = {0x4c, 0x89, 0xe7, 0x4c, 0x89, 0xee, 0xe8, ANY, ANY, ANY, ANY, 0x4c, 0x89, 0xef, 0xe8};
enum { kCriCallAt = 6 };
/* play_movie(this, 150, ..., skippable, 0xd0c, 723); a 0 result (played to its end) goes to after_movie. */
static const short kOpeningMovie[] = {
    0xbe, 0x96, 0x00, 0x00, 0x00, 0xc5, 0xf0, 0x57, 0xc9, 0xb9, 0x01, 0x00, 0x00, 0x00, 0x41, 0xb8,
    0x0c, 0x0d, 0x00, 0x00, 0x41, 0xb9, 0xd3, 0x02, 0x00, 0x00, 0x4c, 0x89, 0xe7, 0xc5, 0xfa, 0x11,
    0x45, 0x94, 0xc5, 0xfa, 0x10, 0x05, ANY,  ANY,  ANY,  ANY,  0xe8, ANY,  ANY,  ANY,  ANY,  0x4c,
    0x8b, 0x2d, ANY,  ANY,  ANY,  ANY,  0x84, 0xc0, 0x0f, 0x84, ANY,  ANY,  ANY,  ANY,
};
enum { kOpeningCallAt = 42, kOpeningBranchAt = 56 };
/* play_movie(this, 23, ...): the attract movie. */
static const short kAttractMovie[] = {
    0xbe, 0x17, 0x00, 0x00, 0x00, 0xc5, 0xf8, 0x57, 0xc0, 0xc5, 0xf0, 0x57, 0xc9, 0x31, 0xc9, 0x41, 0xb8, 0xff, 0xff,
    0xff, 0xff, 0x41, 0xb9, 0xff, 0xff, 0xff, 0xff, 0x4c, 0x89, 0xe7, 0x48, 0x89, 0xda, 0xe8, ANY,  ANY,  ANY,  ANY,
};
enum { kAttractCallAt = 33 };
/* The title menu's cursors are reset to none. */
static const short kAfterMovie[] = {0x48, 0x8d, 0x05, ANY,  ANY,  ANY,  ANY,  0x48, 0x8d, 0x0d, ANY,
                                    ANY,  ANY,  ANY,  0x66, 0xc7, 0x00, 0xff, 0xff, 0x66, 0xc7, 0x01, 0xff, 0xff};
static const short kShowLogoEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
                                       0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x58};
static const short kPlayMovieEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
                                        0x41, 0x54, 0x53, 0x48, 0x81, 0xec, 0xb8, 0x00, 0x00, 0x00};
/* The played-to-its-end path clears the result (xor r14d, r14d); the function returns it (mov eax, r14d). */
static const short kPlayedThrough[] = {0x48, 0x8d, 0x05, ANY,  ANY,  ANY,  ANY,  0x48, 0x8b, 0x95, 0x28, 0xff,
                                       0xff, 0xff, 0x31, 0xf6, 0xc5, 0xf8, 0x57, 0xc0, 0x45, 0x31, 0xf6};
enum { kPlayedThroughAt = 0x36a, kReturnAt = 0x461 };
static const uint8_t kReturn[] = {0x44, 0x89, 0xf0};

static const CfbLocator kLocators[] = {
    {"ATLUS logo call", kAtlusCall, COUNT(kAtlusCall)},
    {"CRI logo call", kCriCall, COUNT(kCriCall)},
    {"opening movie call", kOpeningMovie, COUNT(kOpeningMovie)},
    {"attract movie call", kAttractMovie, COUNT(kAttractMovie)},
};

const CfbLocator *cfb_skip_intro_locators(size_t *count) {
    *count = COUNT(kLocators);
    return kLocators;
}

static const uint8_t kNop5[] = {0x0f, 0x1f, 0x44, 0x00, 0x00};
static const uint8_t kPlayedToEnd[] = {0x31, 0xc0, 0x0f, 0x1f, 0x00}; /* xor eax, eax; nop */

static int fail(char *error, size_t size, const char *what) {
    if (error && size) snprintf(error, size, "%s", what);
    return 0;
}

static int unique_at(const uint8_t *image, uint64_t size, uint64_t start, const short *pattern, size_t count) {
    uint64_t first = 0;
    return cfb_pattern_at(image, size, start, pattern, count) &&
           cfb_pattern_count(image, size, pattern, count, 2, &first) == 1 && first == start;
}

static int names(const uint8_t *image, uint64_t size, uint64_t lea, const char *name) {
    if (!cfb_pattern_at(image, size, lea, kLogoLoad, COUNT(kLogoLoad))) return 0;
    const uint64_t at = cfb_rel32_target(image, size, lea, 7);
    const size_t length = strlen(name) + 1;
    return at != UINT64_MAX && size - at >= length && !memcmp(image + at, name, length);
}

static int calls(const uint8_t *image, uint64_t size, uint64_t call, uint64_t function) {
    return call < size && image[call] == 0xe8 && cfb_rel32_target(image, size, call, 5) == function;
}

int cfb_skip_intro_plan(const uint8_t *image, uint64_t size, const CfbSkipIntroSites *sites, CfbPatchSet *out,
                        char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (!sites) return fail(error, error_size, "not a supported game build");
    if (!cfb_pattern_at(image, size, sites->show_logo, kShowLogoEntry, COUNT(kShowLogoEntry)) ||
        !cfb_pattern_at(image, size, sites->play_movie, kPlayMovieEntry, COUNT(kPlayMovieEntry)))
        return fail(error, error_size, "the logo or movie player differs");
    if (!cfb_pattern_at(image, size, (uint64_t)sites->play_movie + kPlayedThroughAt, kPlayedThrough,
                        COUNT(kPlayedThrough)) ||
        size < sizeof(kReturn) || (uint64_t)sites->play_movie + kReturnAt > size - sizeof(kReturn) ||
        memcmp(image + sites->play_movie + kReturnAt, kReturn, sizeof(kReturn)))
        return fail(error, error_size, "the movie player's result differs");
    if (!names(image, size, sites->atlus_name, "title/ATLUS_logo.dds") ||
        !names(image, size, sites->cri_name, "title/cri_logo.dds"))
        return fail(error, error_size, "the logo textures differ");
    if (sites->atlus_logo < kAtlusCallAt ||
        !unique_at(image, size, sites->atlus_logo - kAtlusCallAt, kAtlusCall, COUNT(kAtlusCall)) ||
        !calls(image, size, sites->atlus_logo, sites->show_logo))
        return fail(error, error_size, "the ATLUS logo call differs");
    if (sites->cri_logo < kCriCallAt || !unique_at(image, size, sites->cri_logo - kCriCallAt, kCriCall, COUNT(kCriCall)) ||
        !calls(image, size, sites->cri_logo, sites->show_logo))
        return fail(error, error_size, "the CRI logo call differs");
    if (sites->opening_movie < kOpeningCallAt ||
        !unique_at(image, size, sites->opening_movie - kOpeningCallAt, kOpeningMovie, COUNT(kOpeningMovie)) ||
        !calls(image, size, sites->opening_movie, sites->play_movie))
        return fail(error, error_size, "the opening movie call differs");
    const uint64_t branch = (uint64_t)sites->opening_movie - kOpeningCallAt + kOpeningBranchAt;
    if (cfb_rel32_target(image, size, branch, 6) != sites->after_movie ||
        !cfb_pattern_at(image, size, sites->after_movie, kAfterMovie, COUNT(kAfterMovie)))
        return fail(error, error_size, "the title sequence after the movie differs");
    if (sites->attract_movie < kAttractCallAt ||
        !unique_at(image, size, sites->attract_movie - kAttractCallAt, kAttractMovie, COUNT(kAttractMovie)) ||
        !calls(image, size, sites->attract_movie, sites->play_movie))
        return fail(error, error_size, "the attract movie call differs");

    uint8_t atlus[5], cri[5], movie[5];
    memcpy(atlus, image + sites->atlus_logo, 5);
    memcpy(cri, image + sites->cri_logo, 5);
    memcpy(movie, image + sites->opening_movie, 5);
    CfbPatchSet set = {0};
    if (!cfb_patch_add(&set, "ATLUS logo", sites->atlus_logo, atlus, kNop5, 5, error, error_size) ||
        !cfb_patch_add(&set, "CRI logo", sites->cri_logo, cri, kNop5, 5, error, error_size) ||
        !cfb_patch_add(&set, "opening movie", sites->opening_movie, movie, kPlayedToEnd, 5, error, error_size) ||
        !cfb_patch_check(image, size, &set, error, error_size))
        return 0;
    *out = set;
    return 1;
}
