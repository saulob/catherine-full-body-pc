#include "frame_timing.h"

#include <stdio.h>
#include <string.h>

#define ANY CFB_ANY
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static const CfbFrameTimingSites kSites[] = {
    {"CUSA14836-1.00", 0xe17b6, 0x40a058, 0x40ce0c, 0x4157a0, 0xdff6e, 0xd45740},
};

const CfbFrameTimingSites *cfb_frame_timing_sites(const char *build) {
    for (size_t i = 0; build && i < COUNT(kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

/* movabs rax, 0x0000001e04000000 (64 MiB, then 30 frames a second); vmovq xmm1, rcx */
static const short kStartupRequest[] = {0x48, 0xb8, 0x00, 0x00, 0x00, 0x04, 0x1e, 0x00,
                                        0x00, 0x00, 0xc4, 0xe1, 0xf9, 0x6e, 0xc9};
/* mov eax, [r14+0xc]; lea rbx, framework; mov ecx, 30; ...; test eax, eax; ...; cmovne ecx, eax; mov [rbx+0x2c], ecx */
static const short kEngineDefault[] = {0x41, 0x8b, 0x46, 0x0c, 0x48, 0x8d, 0x1d, ANY,  ANY,  ANY,  ANY,  0xb9,
                                       0x1e, 0x00, 0x00, 0x00, 0xba, 0x18, 0x00, 0x00, 0x00, 0x4c, 0x89, 0xe6,
                                       0x85, 0xc0, 0x48, 0x8d, 0x7b, 0x14, 0x0f, 0x45, 0xc8, 0x89, 0x4b, 0x2c};
enum { kEngineFrameworkLea = 4 };
/* lea rcx, framework; mov esi, [rcx+0x2c]; call flip_rate_setter */
static const short kFlipRateRequest[] = {0x48, 0x8d, 0x0d, ANY, ANY, ANY, ANY, 0x8b, 0x71, 0x2c, 0xe8, ANY, ANY, ANY, ANY};
enum { kRequestCallAt = 10 };
/* mov edi, [rdi+0x20]; xor eax, eax; cmp esi, 30; sete al; cmp esi, 15; mov esi, 2; cmovne esi, eax; jmp import */
static const short kFlipRateSetter[] = {0x8b, 0x7f, 0x20, 0x31, 0xc0, 0x83, 0xfe, 0x1e, 0x0f, 0x94, 0xc0, 0x83, 0xfe, 0x0f,
                                        0xbe, 0x02, 0x00, 0x00, 0x00, 0x0f, 0x45, 0xf0, 0xe9, ANY,  ANY,  ANY,  ANY};
enum { kSetterJumpAt = 22 };
/* mov rcx, [rdi+0x48]; mov rax, [rcx+0x150]; test rax, rax; je; test byte [rcx+0x120], 1; jne: the process's step,
 * later called with only its context (call rax). */
static const short kProcessStep[] = {0x48, 0x8b, 0x4f, 0x48, 0x48, 0x8b, 0x81, 0x50, 0x01, 0x00, 0x00,
                                     0x48, 0x85, 0xc0, 0x0f, 0x84, ANY,  ANY,  ANY,  ANY,  0xf6, 0x81,
                                     0x20, 0x01, 0x00, 0x00, 0x01, 0x0f, 0x85, ANY,  ANY,  ANY,  ANY};

static const CfbLocator kLocators[] = {
    {"start-up frame rate request", kStartupRequest, COUNT(kStartupRequest)},
    {"engine frame rate default", kEngineDefault, COUNT(kEngineDefault)},
    {"flip rate request", kFlipRateRequest, COUNT(kFlipRateRequest)},
    {"flip rate setter", kFlipRateSetter, COUNT(kFlipRateSetter)},
    {"game process step", kProcessStep, COUNT(kProcessStep)},
};

const CfbLocator *cfb_frame_timing_locators(size_t *count) {
    *count = COUNT(kLocators);
    return kLocators;
}

static int fail(char *error, size_t size, const char *what) {
    if (error && size) snprintf(error, size, "%s", what);
    return 0;
}

static int unique_at(const uint8_t *image, uint64_t size, uint64_t start, const CfbLocator *locator) {
    uint64_t first = 0;
    return cfb_pattern_at(image, size, start, locator->pattern, locator->count) &&
           cfb_pattern_count(image, size, locator->pattern, locator->count, 2, &first) == 1 && first == start;
}

int cfb_frame_timing_check(const uint8_t *image, uint64_t size, const CfbFrameTimingSites *sites, char *error,
                           size_t error_size) {
    if (!sites) return fail(error, error_size, "not a supported game build");
    if (!unique_at(image, size, sites->startup_request, &kLocators[0]))
        return fail(error, error_size, "the start-up frame rate request differs");
    if (!unique_at(image, size, sites->engine_default, &kLocators[1]) ||
        cfb_rel32_target(image, size, (uint64_t)sites->engine_default + kEngineFrameworkLea, 7) != sites->framework)
        return fail(error, error_size, "the engine's frame rate default differs");
    if (!unique_at(image, size, sites->flip_rate_request, &kLocators[2]) ||
        cfb_rel32_target(image, size, sites->flip_rate_request, 7) != sites->framework ||
        cfb_rel32_target(image, size, (uint64_t)sites->flip_rate_request + kRequestCallAt, 5) != sites->flip_rate_setter)
        return fail(error, error_size, "the per-frame flip rate request differs");
    const uint64_t stub = cfb_rel32_target(image, size, (uint64_t)sites->flip_rate_setter + kSetterJumpAt, 5);
    if (!unique_at(image, size, sites->flip_rate_setter, &kLocators[3]) || stub == UINT64_MAX || size - stub < 2 ||
        image[stub] != 0xff || image[stub + 1] != 0x25)
        return fail(error, error_size, "the flip rate setter differs");
    if (!unique_at(image, size, sites->process_step, &kLocators[4]))
        return fail(error, error_size, "the game process step differs");
    return 1;
}

int cfb_frame_timing_plan_every_vblank(const uint8_t *image, uint64_t size, const CfbFrameTimingSites *sites,
                                       CfbPatchSet *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (!cfb_frame_timing_check(image, size, sites, error, error_size)) return 0;
    const uint8_t thirty = 0x1e, never = 0x1f;
    CfbPatchSet set = {0};
    if (!cfb_patch_add(&set, "flip rate 0 (every vblank)", (uint64_t)sites->flip_rate_setter + 7, &thirty, &never, 1, error,
                       error_size) ||
        !cfb_patch_check(image, size, &set, error, error_size))
        return 0;
    *out = set;
    return 1;
}
