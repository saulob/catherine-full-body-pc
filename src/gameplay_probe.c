#include "gameplay_probe.h"

#include "cfbgpu.h"
#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "game_timing.h"
#include "timing_validation.h"

#define ANY CFB_ANY
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static const CfbProbeSites kSites[] = {
    {"CUSA14836-1.00", 0xd45740, 0x195210, 0x195230,
     {0x199310, 0x19e9c0, 0x234e70, 0x234f80, 0x3f22f0, 0xdff50, 0x3a9ad0, 0x3e3460, 0x39cea0, 0x430cc0},
     {17, 20, 14, 16, 17, 15, 15, 20, 20, 14},
     0xb5dcf0, 0xb55540, 0x833490, 0xb5ca48, 0x1a023c, 0x228310},
};
enum { kUpdateCallsStep = 0x23, kStepManagerLea = 0x1b, kStepToUpdate = 0x19e7c0 };

const CfbProbeSites *cfb_probe_sites(const char *build) {
    for (size_t i = 0; build && i < COUNT(kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

/* +0x17c = 0; +0x178 = esi; ret; 15 nops; +0x17c += 1; ret; 9 nops */
static const short kHelpers[] = {
    0xc7, 0x87, 0x7c, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x89, 0xb7, 0x78, 0x01, 0x00, 0x00, 0xc3,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0x87,
    0x7c, 0x01, 0x00, 0x00, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
};
/* The character update: prologue, the stack guard, then the action-step loop's caller. */
static const short kUpdate[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec,
    0x18, 0x4c, 0x8b, 0x2d, ANY, ANY, ANY, ANY, 0x49, 0x89, 0xfe, 0x49, 0x8b, 0x45, 0x00, 0x48,
    0x89, 0x45, 0xd0, 0xe8, ANY, ANY, ANY, ANY, 0x41, 0xb7, 0x01, 0x84, 0xc0, 0x74, 0x20,
};
/* The action step: prologue with its 0xc78-byte frame, the stack guard and the puzzle manager. */
static const short kStep[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xec,
    0x78, 0x0c, 0x00, 0x00, 0x48, 0x8b, 0x05, ANY, ANY, ANY, ANY, 0x4c, 0x8d, 0x25, ANY, ANY,
    ANY, ANY, 0x4c, 0x8d, 0x3d, ANY, ANY, ANY, ANY, 0x49, 0x89, 0xfd, 0x49, 0x89, 0xf6, 0x48,
    0x8b, 0x00, 0x49, 0x83, 0xc7, 0x10, 0x48, 0x89, 0x45, 0xd0,
};
/* The climb's support check: rdi = &board owner, its +0x78260 grid, the cell under the target, its solid bit. */
static const short kSupportCheck[] = {
    0x48, 0x8d, 0x3d, ANY, ANY, ANY, ANY, 0x0d, 0x00, 0x00, 0x01, 0x00, 0x4c, 0x8d, 0x85, 0xb0, 0xf5, 0xff, 0xff,
    0x41, 0x89, 0x45, 0x10, 0x41, 0x8b, 0x95, 0x3c, 0x01, 0x00, 0x00, 0x41, 0x8b, 0xb5, 0x38, 0x01, 0x00, 0x00,
    0x41, 0x8b, 0x8d, 0x40, 0x01, 0x00, 0x00, 0x48, 0x8b, 0x07, 0xff, 0xca, 0x48, 0x8b, 0xb8, 0x60, 0x82, 0x07,
    0x00, 0xc6, 0x85, 0xb0, 0xf5, 0xff, 0xff, 0x00, 0xe8, ANY, ANY, ANY, ANY, 0xf6, 0x40, 0x10, 0x01,
};
enum { kSupportLookupCall = 63, kBoardGrid = 0x78260 };
/* The lookup's wrap of x, and its address: grid + 0x38 + y * 0x2800 + z * 0x280 + x * 0x28. */
static const short kLookupHead[] = {0x89, 0xf0, 0xc1, 0xf8, 0x1f, 0xc4, 0x62, 0x78, 0xf2, 0xd6, 0x41,
                                    0x83, 0xc2, 0x0f, 0x41, 0x29, 0xf2, 0x41, 0x83, 0xe2, 0xf0};
static const short kLookupTail[] = {0x48, 0x8d, 0x0c, 0x89, 0x48, 0x8d, 0x04, 0x80, 0x48, 0xc1, 0xe1, 0x0b,
                                    0x48, 0x01, 0xcf, 0x48, 0xc1, 0xe0, 0x07, 0x48, 0x8d, 0x0c, 0x92, 0x48,
                                    0x01, 0xf8, 0x48, 0x8d, 0x44, 0xc8, 0x38, 0xc3};
/* Its wrap of y by 48 and of z by 16. */
static const short kLookupWrap[] = {
    0x89,0xd0,0xbe,0xab,0xaa,0xaa,0xaa,0x45,0x88,0x08,0xc1,0xf8,0x1f,0xc4,0xe2,0x78,0xf2,0xc2,0x83,0xc0,0x2f,0x29,0xd0,
    0x48,0x0f,0xaf,0xc6,0x48,0xc1,0xe8,0x25,0x44,0x8d,0x04,0x40,0xb8,0xd0,0xff,0xff,0xff,0x41,0xc1,0xe0,0x04,0x41,0x01,
    0xd0,0x44,0x89,0xc2,0xf7,0xd2,0x83,0xfa,0xcf,0x0f,0x4f,0xc2,0x42,0x8d,0x44,0x00,0x30,0x48,0x0f,0xaf,0xf0,0x41,0x89,
    0xc1,0x48,0xc1,0xee,0x25,0xc1,0xe6,0x04,0x8d,0x14,0x76,0x41,0x29,0xd1,0xba,0xf0,0xff,0xff,0xff,0x41,0x29,0xc1,0x89,
    0xc8,0xc1,0xf8,0x1f,0x45,0x01,0xc1,0xc4,0xe2,0x78,0xf2,0xc1,0x83,0xc0,0x0f,0x29,0xc8,0x83,0xe0,0xf0,0x01,0xc8,0x89,
    0xc1,0xf7,0xd1,0x83,0xf9,0xef,0x0f,0x4f,0xd1,0x8d,0x4c,0x02,0x10,0x49,0x63,0xd2,0x83,0xe1,0xf0,0x29,0xc8,0x49,0x63,
    0xc9,0x48,0x98};
enum { kLookupWrapAt = 0x4b, kLookupTailAt = 0xd8 };

static int32_t wrap_axis(int32_t value, int32_t size) {
    const int32_t rest = value % size;
    return rest < 0 ? rest + size : rest;
}

/* As the game's lookup: the board is a ring on every axis, so a coordinate past an edge is the cell it wraps to. */
int64_t cfb_puzzle_cell_offset(int32_t x, int32_t y, int32_t z) {
    x = wrap_axis(x, CFB_PUZZLE_WIDTH);
    y = wrap_axis(y, CFB_PUZZLE_HEIGHT);
    z = wrap_axis(z, CFB_PUZZLE_DEPTH);
    return 0x38 + ((int64_t)y * CFB_PUZZLE_DEPTH + z) * CFB_PUZZLE_WIDTH * CFB_PUZZLE_CELL_BYTES +
           (int64_t)x * CFB_PUZZLE_CELL_BYTES;
}

/* push rbp; mov rbp, rsp; push r15; push r14; push r12; push rbx; mov rbx, rdi */
static const uint8_t kDonePrologue[14] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x89, 0xfb};
/* push rbp; mov rbp, rsp; push r15; push r14; push rbx; push rax; mov rbx, rdi; mov r14d, esi */
static const uint8_t kLengthPrologue[16] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
                                            0x53, 0x50, 0x48, 0x89, 0xfb, 0x41, 0x89, 0xf6};

static const short kTaskUpdate[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
                                    0x48, 0x83, 0xec, 0x18, 0x4c, 0x8d, 0x25, ANY, ANY, ANY, ANY,
                                    0xc5, 0xfa, 0x11, 0x45, 0xc4, 0x41, 0x80, 0x8c, 0x24, 0xa0, 0x1d, 0x00, 0x00, 0x01};
static const short kProcess[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec,
                                 0x20, 0x4c, 0x8b, 0x25, ANY, ANY, ANY, ANY, 0x49, 0x8b, 0x04, 0x24, 0x48, 0x89, 0x45,
                                 0xd8, 0x48, 0x8b, 0x4f, 0x48, 0x48, 0x8b, 0x81, 0x50, 0x01, 0x00, 0x00};
static const short kRender[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec,
                                0x50, 0x4c, 0x8b, 0x3d, ANY, ANY, ANY, ANY, 0x4c, 0x8d, 0x25, ANY, ANY, ANY, ANY,
                                0x49, 0x8b, 0x07, 0x48, 0x89, 0x45, 0xd8};
static const short kSceneDraw[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
                                   0x48, 0x81, 0xec, 0xf8, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x1d, ANY, ANY, ANY, ANY,
                                   0x49, 0x89, 0xfc, 0x48, 0x8b, 0x03, 0x48, 0x89, 0x45, 0xd0, 0x41, 0x8b, 0x44, 0x24, 0x04};
static const short kAnimation[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
                                    0x48, 0x81, 0xec, 0x28, 0x01, 0x00, 0x00, 0x48, 0x8b, 0x05, ANY, ANY, ANY, ANY,
                                    0xc5, 0xfa, 0x11, 0x85, 0xc4, 0xfe, 0xff, 0xff, 0x49, 0x89, 0xf8};
static const short kRenderWorker[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x4c, 0x8b,
                                     0x37, 0x48, 0x8b, 0x5f, 0x08, 0x44, 0x89, 0xf7, 0x45, 0x89, 0xf7, 0xe8, 0xf3,
                                     0xab, 0xfd, 0xff, 0x44, 0x89, 0xf7};

static const struct {
    int entry;
    uint8_t prologue;
    CfbLocator locator;
} kPhases[] = {
    {CFB_PROBE_TASK_UPDATE, 17, {"probe: task scheduler", kTaskUpdate, COUNT(kTaskUpdate)}},
    {CFB_PROBE_PROCESS, 15, {"probe: game process dispatcher", kProcess, COUNT(kProcess)}},
    {CFB_PROBE_RENDER, 15, {"probe: render pass", kRender, COUNT(kRender)}},
    {CFB_PROBE_SCENE_DRAW, 20, {"probe: scene draw", kSceneDraw, COUNT(kSceneDraw)}},
    {CFB_PROBE_ANIMATION, 20, {"probe: animation evaluator", kAnimation, COUNT(kAnimation)}},
    {CFB_PROBE_RENDER_WORKER, 14, {"probe: final render worker", kRenderWorker, COUNT(kRenderWorker)}},
};

static const CfbLocator kLocators[] = {
    {"probe: action helpers", kHelpers, COUNT(kHelpers)},
    {"probe: character update", kUpdate, COUNT(kUpdate)},
    {"probe: action step", kStep, COUNT(kStep)},
};

const CfbLocator *cfb_probe_locators(size_t *count) {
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

int cfb_probe_check(const uint8_t *image, uint64_t size, const CfbProbeSites *s, char *error, size_t error_size) {
    if (!s) return fail(error, error_size, "not a supported game build");
    const CfbTimingSites *timing = cfb_timing_sites(s->build);
    CfbPatchSet unused;
    /* The completion and length routines, the counter helpers and the frame timing are the timing sites. */
    if (!timing || timing->action_done != s->entries[CFB_PROBE_DONE] ||
        timing->action_length != s->entries[CFB_PROBE_LENGTH] || timing->action_counter != s->action_reset ||
        !cfb_timing_plan(image, size, timing, 0, &unused, error, error_size))
        return error && *error ? 0 : fail(error, error_size, "probe: timing sites");
    if (s->action_tick != s->action_reset + 0x20 || !unique_at(image, size, s->action_reset, &kLocators[0]))
        return fail(error, error_size, kLocators[0].name);
    const uint64_t update = s->entries[CFB_PROBE_UPDATE], step = s->entries[CFB_PROBE_STEP];
    if (!unique_at(image, size, update, &kLocators[1]) ||
        cfb_rel32_target(image, size, update + kUpdateCallsStep, 5) != kStepToUpdate)
        return fail(error, error_size, kLocators[1].name);
    if (!unique_at(image, size, step, &kLocators[2]) ||
        cfb_rel32_target(image, size, step + kStepManagerLea, 7) != s->puzzle_manager)
        return fail(error, error_size, kLocators[2].name);
    if (s->player_table >= size || s->player_vtable >= size || s->board_owner >= size)
        return fail(error, error_size, "probe: player sites outside the image");
    if (!cfb_pattern_at(image, size, s->support_check, kSupportCheck, COUNT(kSupportCheck)) ||
        cfb_rel32_target(image, size, s->support_check, 7) != s->board_owner ||
        cfb_rel32_target(image, size, s->support_check + kSupportLookupCall, 5) != s->cell_lookup ||
        !cfb_pattern_at(image, size, s->cell_lookup, kLookupHead, COUNT(kLookupHead)) ||
        !cfb_pattern_at(image, size, s->cell_lookup + kLookupWrapAt, kLookupWrap, COUNT(kLookupWrap)) ||
        !cfb_pattern_at(image, size, s->cell_lookup + kLookupTailAt, kLookupTail, COUNT(kLookupTail)))
        return fail(error, error_size, "probe: puzzle support check");
    if (memcmp(image + s->entries[CFB_PROBE_DONE], kDonePrologue, sizeof(kDonePrologue)) ||
        memcmp(image + s->entries[CFB_PROBE_LENGTH], kLengthPrologue, sizeof(kLengthPrologue)) ||
        s->prologue[CFB_PROBE_DONE] != sizeof(kDonePrologue) || s->prologue[CFB_PROBE_LENGTH] != sizeof(kLengthPrologue) ||
        s->prologue[CFB_PROBE_UPDATE] != 17 || s->prologue[CFB_PROBE_STEP] != 20)
        return fail(error, error_size, "probe: entry prologues");
    for (size_t i = 0; i < COUNT(kPhases); ++i) {
        const int entry = kPhases[i].entry;
        const CfbLocator *locator = &kPhases[i].locator;
        if (s->prologue[entry] != kPhases[i].prologue || !unique_at(image, size, s->entries[entry], locator))
            return fail(error, error_size, locator->name);
    }
    return 1;
}

enum { kThunkCode = 16 };
static const uint8_t leave_red_zone[] = {0x48, 0x8d, 0x64, 0x24, 0x80};
static const uint8_t restore_stack[] = {0x48, 0x8d, 0xa4, 0x24, 0x80, 0x00, 0x00, 0x00};

uint64_t cfb_probe_thunk_code(uint64_t block_address, int entry) {
    return block_address + (uint64_t)entry * CFB_PROBE_THUNK_BYTES + kThunkCode;
}

static void put32(uint8_t *at, int64_t value) {
    const int32_t v = (int32_t)value;
    memcpy(at, &v, 4);
}

int cfb_probe_build_thunks(uint8_t *block, uint64_t block_address, const uint8_t *image, const CfbProbeSites *s) {
    memset(block, 0xcc, CFB_PROBE_BLOCK_BYTES);
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        uint8_t *thunk = block + e * CFB_PROBE_THUNK_BYTES;
        const uint64_t base = block_address + (uint64_t)e * CFB_PROBE_THUNK_BYTES;
        memset(thunk, 0, kThunkCode);
        uint8_t *code = thunk + kThunkCode;
        size_t at = 0;
        memcpy(code + at, leave_red_zone, sizeof(leave_red_zone));
        at += sizeof(leave_red_zone);
        code[at++] = 0x9c; /* pushfq */
        static const uint8_t add_calls[4] = {0xf0, 0x48, 0x83, 0x05}, keep_rdi[3] = {0x48, 0x89, 0x3d};
        memcpy(code + at, add_calls, 4);
        put32(code + at + 4, (int64_t)base - (int64_t)(base + kThunkCode + at + 9));
        code[at + 8] = 1;
        at += 9;
        memcpy(code + at, keep_rdi, 3);
        put32(code + at + 3, (int64_t)(base + 8) - (int64_t)(base + kThunkCode + at + 7));
        at += 7;
        code[at++] = 0x9d; /* popfq */
        memcpy(code + at, restore_stack, sizeof(restore_stack));
        at += sizeof(restore_stack);
        const uint8_t length = s->prologue[e];
        memcpy(code + at, image + s->entries[e], length);
        at += length;
        static const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
        memcpy(code + at, jump, 6);
        const uint64_t back = (uint64_t)(uintptr_t)(image + s->entries[e] + length);
        memcpy(code + at + 6, &back, 8);
        at += 14;
        if (kThunkCode + at > CFB_PROBE_THUNK_BYTES) return 0;
    }
    return 1;
}

static void build_action_thunk(uint8_t *out, const uint8_t *native, size_t length, uint64_t observe) {
    /* The leaf's callers can keep volatile registers live. Preserve the PS4 x87/SSE/AVX state across the observer. */
    static const uint8_t save[] = {
        0x9c, 0x50, 0x51, 0x52, 0x56, 0x57, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, 0x41, 0x54,
        0x49, 0x89, 0xe4,                               /* mov r12, rsp */
        0x48, 0x81, 0xec, 0x40, 0x03, 0, 0,             /* sub rsp, 832 */
        0x48, 0x83, 0xe4, 0xc0,                         /* and rsp, -64 */
        0x48, 0x8d, 0xbc, 0x24, 0, 2, 0, 0,             /* lea rdi, [rsp+512] */
        0x31, 0xc0, 0xb9, 8, 0, 0, 0, 0xfc, 0xf3, 0x48, 0xab, /* clear the XSAVE header */
        0xb8, 7, 0, 0, 0, 0x31, 0xd2, 0x48, 0x0f, 0xae, 0x24, 0x24, /* xsave64 [rsp] */
        0x49, 0x8b, 0x7c, 0x24, 0x28,                   /* actor from saved rdi */
        0x49, 0x8b, 0xb4, 0x24, 0xd8, 0, 0, 0,          /* guest return address */
        0x49, 0x8b, 0x54, 0x24, 0x48,                   /* saved rax */
        0xff, 0x15, 2, 0, 0, 0, 0xeb, 8,                /* call [rip+2]; skip the pointer */
    };
    static const uint8_t restore[] = {
        0xb8, 7, 0, 0, 0, 0x31, 0xd2, 0x48, 0x0f, 0xae, 0x2c, 0x24, /* xrstor64 [rsp] */
        0x4c, 0x89, 0xe4, 0x41, 0x5c, 0x41, 0x5b, 0x41, 0x5a, 0x41, 0x59, 0x41, 0x58,
        0x5f, 0x5e, 0x5a, 0x59, 0x58, 0x9d,
    };
    _Static_assert(16 + sizeof(leave_red_zone) + sizeof(save) + 8 + sizeof(restore) + sizeof(restore_stack) + 1
                   <= CFB_PROBE_ACTION_THUNK_BYTES, "action thunk storage");
    memset(out, 0xcc, CFB_PROBE_ACTION_THUNK_BYTES);
    memcpy(out, native, length);
    uint8_t *p = out + length;
    memcpy(p, leave_red_zone, sizeof(leave_red_zone));
    p += sizeof(leave_red_zone);
    memcpy(p, save, sizeof(save));
    p += sizeof(save);
    memcpy(p, &observe, sizeof(observe));
    p += sizeof(observe);
    memcpy(p, restore, sizeof(restore));
    p += sizeof(restore);
    memcpy(p, restore_stack, sizeof(restore_stack));
    p += sizeof(restore_stack);
    *p = native[length];
}

void cfb_probe_build_action_thunks(uint8_t *block, const uint8_t *image, const CfbProbeSites *s) {
    build_action_thunk(block, image + s->action_reset, 16, (uintptr_t)cfb_probe_action_reset);
    build_action_thunk(block + CFB_PROBE_ACTION_THUNK_BYTES, image + s->action_tick, 6, (uintptr_t)cfb_probe_action_tick);
}

static void trampoline(uint8_t bytes[14], uint64_t target) {
    static const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(bytes, jump, 6);
    memcpy(bytes + 6, &target, 8);
}

static struct {
    CFB_GUEST_ABI uint64_t (*original)(const uint8_t *);
    CfbProbeRead read;
    CfbMorphSink sink;
    atomic_int sampling;
} g_morph;

static int morph_read(uint64_t address, void *out, size_t bytes) {
    return address && g_morph.read(address, out, bytes, NULL);
}

static int morph_sample(const uint8_t *cursor, CfbGpuMorphSample *out) {
    uint64_t command = 0, base = 0;
    uint8_t descriptor[0xba];
    if (!morph_read((uintptr_t)cursor + 8, &command, 8) || !command ||
        !morph_read(command + 8, &out->descriptor, 8) ||
        !morph_read(out->descriptor, descriptor, sizeof(descriptor))) return 0;
    uint16_t stride, uses;
    uint32_t count;
    memcpy(&base, descriptor, 8);
    memcpy(&stride, descriptor + 0x92, 2);
    memcpy(&out->vertices, descriptor + 0xa0, 8);
    memcpy(&uses, descriptor + 0xa8, 2);
    memcpy(&out->binding, descriptor + 0xb0, 8);
    if (uses || stride < 12 || !out->vertices || !base || !morph_read(base + 4, &count, 4) || !count)
        return 0;
    out->written_bytes = (uint64_t)(count - 1) * stride + 12;
    return out->written_bytes <= UINT64_MAX - out->vertices;
}

/* The guest command keeps its RAX: the stream walker is not visible statically. */
static CFB_GUEST_ABI uint64_t capture_morph(const uint8_t *cursor) {
    CfbGpuMorphSample sample = {0};
    const int sampled = atomic_load_explicit(&g_morph.sampling, memory_order_relaxed) && morph_sample(cursor, &sample);
    const uint64_t result = g_morph.original(cursor);
    if (sampled && !g_morph.sink(&sample))
        atomic_store_explicit(&g_morph.sampling, 0, memory_order_relaxed);
    return result;
}

void cfb_morph_start(const uint8_t *thunk, CfbProbeRead read, CfbMorphSink sink) {
    g_morph.original = (CFB_GUEST_ABI uint64_t (*)(const uint8_t *))(uintptr_t)thunk;
    g_morph.read = read;
    g_morph.sink = sink;
    atomic_store_explicit(&g_morph.sampling, read && sink, memory_order_relaxed);
}

int cfb_morph_plan(const uint8_t *image, uint64_t size, const CfbProbeSites *sites, uint8_t *thunk,
                   CfbPatchSet *out, char *error, size_t error_size) {
    const uint64_t entry = 0x3ff180;
    const short pattern[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x49, 0x89, 0xfe, 0x49, 0x8b, 0x46, 0x08,
        0x48, 0x8b, 0x58, 0x08, 0x66, 0x8b, 0x83, 0xa8, 0, 0, 0, 0x66, 0x85, 0xc0, 0x75, 0x2d,
        0x48, 0x8b, 0xbb, 0xa0, 0, 0, 0, 0x48, 0x8b, 0x13, 0x48, 0x8b, 0x4b, 0x08,
        0x0f, 0xb7, 0xb3, 0x92, 0, 0, 0, 0x44, 0x0f, 0xb7, 0x8b, 0x90, 0, 0, 0,
        0x4c, 0x8d, 0x43, 0x10, 0xe8, 0x7c, 0x6b, 0x01, 0x00,
    };
    const CfbLocator locator = {"native morph opcode", pattern, COUNT(pattern)};
    const short binding[] = {
        0x66, 0x89, 0x83, 0xa8, 0, 0, 0, 0x4c, 0x8b, 0x83, 0xb0, 0, 0, 0, 0x0f, 0xb7, 0x8b, 0xb8, 0, 0, 0,
        0x49, 0x03, 0xb9, 0x40, 0x01, 0, 0, 0xe8, 0xcf, 0x8f, 0x07, 0x00,
    };
    memset(out, 0, sizeof(*out));
    if (!sites || sites != cfb_probe_sites("CUSA14836-1.00") || !thunk || !unique_at(image, size, entry, &locator) ||
        !cfb_pattern_at(image, size, entry + 0x60, binding, COUNT(binding)))
        return fail(error, error_size, locator.name);

    uint8_t jump[14];
    _Static_assert(2 * sizeof(jump) <= CFB_MORPH_THUNK_BYTES, "native morph trampoline size");
    trampoline(jump, (uintptr_t)capture_morph);
    if (!cfb_patch_add(out, locator.name, entry, image + entry, jump, sizeof(jump), error, error_size)) return 0;
    memcpy(thunk, image + entry, sizeof(jump));
    trampoline(thunk + sizeof(jump), (uintptr_t)(image + entry + sizeof(jump)));
    return 1;
}

int cfb_probe_plan(const uint8_t *image, uint64_t size, const CfbProbeSites *s, const CfbProbeHooks *hooks,
                   CfbPatchSet *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (!hooks || !hooks->block_address || !!hooks->action_reset != !!hooks->action_tick)
        return fail(error, error_size, "probe: no hooks");
    if (!cfb_probe_check(image, size, s, error, error_size)) return 0;
    if (hooks->action_step) {
        static const short climb_complete[] = {0x41, 0x80, 0xa5, 0x8c, 0x01, 0, 0, 0xee};
        static const short walk_complete[] = {0x41, 0x81, 0xa5, 0x8c, 0x01, 0, 0, 0xfe, 0xdf, 0xff, 0xff};
        static const short difficulty[] = {0x8a, 0x98, 0x5c, 0xce, 0, 0, 0xe8, ANY, ANY, ANY, ANY,
                                           0x48, 0x8d, 0x88, 0x58, 0x9b, 0, 0};
        if (cfb_rel32_target(image, size, 0x1a0189, 5) != s->action_tick ||
            cfb_rel32_target(image, size, 0x19f7c1, 5) != s->action_tick ||
            !cfb_pattern_at(image, size, 0x1a02c6, climb_complete, COUNT(climb_complete)) ||
            !cfb_pattern_at(image, size, 0x1a081d, walk_complete, COUNT(walk_complete)) ||
            !cfb_pattern_at(image, size, 0xab72b, difficulty, COUNT(difficulty)) ||
            cfb_rel32_target(image, size, 0xdd180, 7) != 0xb3cce8)
            return fail(error, error_size, "probe: action boundaries or difficulty data");
    }
    CfbPatchSet set = {0};
    uint8_t jump[14];
    if (hooks->action_reset) {
        trampoline(jump, hooks->action_reset);
        if (!cfb_patch_add(&set, "probe: action reset", s->action_reset, image + s->action_reset, jump, 14, error,
                           error_size))
            return 0;
        trampoline(jump, hooks->action_tick);
        if (!cfb_patch_add(&set, "probe: action tick", s->action_tick, image + s->action_tick, jump, 14, error,
                           error_size))
            return 0;
    }
    static const char *const names[CFB_PROBE_ENTRIES] = {"probe: character update calls", "probe: action step calls",
                                                         "probe: completion check calls", "probe: motion length calls",
                                                         "probe: task scheduler calls", "probe: game process calls",
                                                         "probe: render pass calls", "probe: scene draw calls",
                                                         "probe: animation evaluator calls", "probe: final render worker calls"};
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        trampoline(jump, e == CFB_PROBE_STEP && hooks->action_step ? hooks->action_step :
                   cfb_probe_thunk_code(hooks->block_address, e));
        if (!cfb_patch_add(&set, names[e], s->entries[e], image + s->entries[e], jump, 14, error, error_size)) return 0;
    }
    if (!cfb_patch_check(image, size, &set, error, error_size)) return 0;
    *out = set;
    return 1;
}

/* ---- Measurements: the hooks write on the game thread, the report reads on the vblank thread. ---- */

typedef struct {
    uint64_t object;
    uint64_t vtable;
    int32_t id;
    uint32_t ticks, resets;
} CfbProbeCharacter;

enum { kCharacters = 8, kCallers = 4 };

typedef struct {
    CfbActionSample sample;
    CfbActionPoint previous;
    uint32_t step_mask;
    int open;
} CfbProbeInterval;

/* Each pull or push of player 1 freezes the steps before it and records the steps after it. The newest episodes are
 * kept; when full, the oldest one without an anomaly is dropped first. Cells carry their status: an unreadable or
 * refused cell is never an empty one. */
enum {
    kCaptureEpisodes = 6, kCaptureBefore = 12, kCaptureAfter = 90, kCaptureEvents = 24,
    kActionPush = 2, kActionPull = 3, kActorBytes = 0x900, kSnapshotCells = 45,
};
typedef enum { kCellUnset, kCellValid, kCellNoBoard, kCellOutside, kCellUnreadable } CfbCellStatus;
enum { kCellActor, kCellBelowActor, kCellTarget, kCellBelowTarget, kCellBlock, kCellBelowBlock, kCells };

typedef struct {
    uint8_t status, occupant_valid;
    uint32_t flags;
    uint64_t primary, secondary;
    int32_t occupant_kind;
} CfbPuzzleCell;

typedef struct {
    CfbActionPoint point;
    int valid;
    uint32_t action, counter, block_kind;
    int32_t previous[3], target[3], block[3], origin[3];
    uint64_t board;
    CfbPuzzleCell cells[kCells];
} CfbPuzzleFrame;

typedef struct {
    uint32_t frame, action, caller;
    uint64_t rax;
} CfbPuzzleEvent;

typedef struct {
    uint64_t actor, board, frame, cells_valid;
    int32_t center[3];
    uint32_t actor_valid;
    uint8_t actor_bytes[kActorBytes];
    uint8_t cells[kSnapshotCells][CFB_PUZZLE_CELL_BYTES];
} CfbPuzzleSnapshot;

typedef struct {
    uint64_t actor;
    uint32_t trigger;
    unsigned number, before, after, event_count, events_dropped;
    int transition_taken, anomaly;
    CfbPuzzleFrame frames[kCaptureBefore + kCaptureAfter];
    CfbPuzzleEvent events[kCaptureEvents];
    CfbPuzzleSnapshot start, transition;
} CfbPuzzleEpisode;

/* The block a push or pull moves: the primary object of its source cell, which reserves its destination as the
 * secondary object when the move starts; the board commits it there, and clears the source, when the move ends. */
typedef struct {
    CfbActionSample sample;
    CfbActionPoint previous;
    uint64_t block;
    int32_t source[3], dest[3];
    uint32_t steps, steps_after_player;
    int open, pull, reserved;
} CfbBlockMove;

typedef struct {
    uint32_t moves, at_completion, premature, late, source_cleared, rejected, unobserved;
} CfbBlockSync;

typedef struct {
    CfbPuzzleFrame history[kCaptureBefore];
    unsigned history_count, episode_count, recording, started, evicted, evicted_pulls;
    CfbPuzzleEpisode episodes[kCaptureEpisodes];
} CfbPuzzleCapture;

static struct {
    CfbProbeContext ctx;
    atomic_int active;
    atomic_flag lock;
    uint64_t entry_last[CFB_PROBE_ENTRIES];
    uint32_t frame_last;
    float clock_last;
    int clock_valid;
    uint64_t loops_last[3];
    uint64_t idle_last;
    uint64_t command_run_last, command_hold_last, command_fallback_last;
    /* window */
    CfbProbeCharacter characters[kCharacters];
    int character_count;
    uint32_t callers[kCallers];
    int caller_count;
    uint32_t ticks, primary_ticks, resets, primary_resets, overflow;
    CfbProbeInterval movement, phase;
    CfbBlockMove block_move;
    CfbBlockSync block_sync;
    CfbPuzzleCapture capture;
    CfbProbeInterval waits[4];
    uint32_t wait_frame[4], wait_pc[4];
    uint64_t first_step, last_step, step_calls, first_idle, last_idle;
    uint32_t stage, floor;
    CfbTimingSample first_timing, last_timing;
} g;

typedef CFB_GUEST_ABI void (*ActionStep)(uint8_t *, uint8_t *);
static ActionStep original_step;

static void lock(void) {
    while (atomic_flag_test_and_set_explicit(&g.lock, memory_order_acquire)) {
    }
}
static void unlock(void) { atomic_flag_clear_explicit(&g.lock, memory_order_release); }

static int read_at(uint64_t address, void *out, size_t size) {
    return address && g.ctx.read && g.ctx.read(address, out, size, g.ctx.read_context);
}

static void clear_window(void) {
    memset(g.characters, 0, sizeof(g.characters));
    g.character_count = 0;
    memset(g.callers, 0, sizeof(g.callers));
    g.caller_count = 0;
    g.ticks = g.primary_ticks = g.resets = g.primary_resets = g.overflow = 0;
}

static int engine_now(uint32_t *frame, float *seconds) {
    *frame = 0;
    *seconds = 0.0f;
    read_at(g.ctx.base + g.ctx.sites->framework + 0xc, frame, 4);
    return read_at(g.ctx.base + g.ctx.sites->framework + 4, seconds, 4) && isfinite(*seconds);
}

void cfb_probe_start(const CfbProbeContext *context) {
    atomic_store_explicit(&g.active, 0, memory_order_release);
    lock();
    g.ctx = *context;
    original_step = (ActionStep)(uintptr_t)cfb_probe_thunk_code((uintptr_t)context->block, CFB_PROBE_STEP);
    memset(g.entry_last, 0, sizeof(g.entry_last));
    memset(g.loops_last, 0, sizeof(g.loops_last));
    g.idle_last = cfb_timing_idle_passes();
    cfb_timing_puzzle_commands(&g.command_run_last, &g.command_hold_last, &g.command_fallback_last);
    clear_window();
    memset(&g.movement, 0, sizeof(g.movement));
    memset(&g.phase, 0, sizeof(g.phase));
    memset(&g.block_move, 0, sizeof(g.block_move));
    memset(&g.block_sync, 0, sizeof(g.block_sync));
    memset(&g.capture, 0, sizeof(g.capture));
    memset(g.waits, 0, sizeof(g.waits));
    g.first_step = g.last_step = g.step_calls = g.first_idle = g.last_idle = 0;
    g.clock_valid = engine_now(&g.frame_last, &g.clock_last);
    unlock();
    atomic_store_explicit(&g.active, 1, memory_order_release);
}

int cfb_probe_active(void) { return atomic_load_explicit(&g.active, memory_order_acquire); }

/* The most engine frames between two action steps: ceil(rate / 30), so 144 FPS steps 4 or 5 frames apart. */
static void block_reject(CfbSampleReason reason);

static unsigned step_cadence(void) {
    return (g.ctx.native_hz + 29) / 30;
}

static void reject_interval(CfbProbeInterval *interval, CfbSampleReason reason) {
    if (interval->open) cfb_validation_reject(interval->sample.behavior, reason);
    interval->open = 0;
}

void cfb_probe_stop(void) {
    if (!atomic_exchange_explicit(&g.active, 0, memory_order_acq_rel)) return;
    lock();
    reject_interval(&g.movement, CFB_SAMPLE_OPEN_AT_EXIT);
    reject_interval(&g.phase, CFB_SAMPLE_OPEN_AT_EXIT);
    block_reject(CFB_SAMPLE_OPEN_AT_EXIT);
    for (size_t i = 0; i < COUNT(g.waits); ++i) reject_interval(&g.waits[i], CFB_SAMPLE_OPEN_AT_EXIT);
    unlock();
}

/* The puzzle character class and its player id (+0xe0: 0 for player 1); its object need not be the manager's. */
static int classify(uint64_t object, uint64_t *vtable, int32_t *id) {
    *vtable = 0;
    *id = -1;
    return read_at(object, vtable, 8) && read_at(object + 0xe0, id, 4);
}

static int is_primary(uint64_t vtable, int32_t id) {
    return vtable == g.ctx.base + g.ctx.sites->player_vtable && id == 0;
}

static void animation_time(uint64_t model, CfbActionPoint *point) {
    uint64_t gfd = 0, controller = 0, set = 0, clip = 0;
    uint16_t mask = 0, bit = 0, index = 0;
    uint32_t active = 0;
    if (!read_at(model + 0x468, &gfd, 8) || !gfd ||
        !read_at(gfd + 0x70, &controller, 8) || !controller || !read_at(controller + 0x64, &mask, 2) ||
        !read_at(controller + 0x66, &bit, 2) || bit >= 16 || !((mask >> bit) & 1) || !read_at(controller + 8, &set, 8) ||
        !set || !read_at(controller + (uint64_t)bit * 16 + 0x24, &index, 2) || index >= 32 ||
        !read_at(set + 0x400, &active, 4) || !((active >> index) & 1))
        return;
    const uint64_t slot = set + (uint64_t)index * 32;
    if (read_at(slot + 8, &clip, 8) && clip && read_at(clip + 4, &point->animation_length, 4) &&
        read_at(slot + 4, &point->animation_time, 4) && isfinite(point->animation_length) &&
        isfinite(point->animation_time) && point->animation_length > 0 && point->animation_time >= 0 &&
        point->animation_time <= point->animation_length) {
        point->animation_slot = slot;
        point->animation_clip = clip;
    }
}

static unsigned gameplay_condition(void) {
    uint64_t data = 0;
    uint8_t alternate = 0;
    if (read_at(g.ctx.base + 0xb3cce8, &data, 8) && data) read_at(data + 0xce5c, &alternate, 1);
    return alternate != 0;
}

static int action_point(CfbActionPoint *point, uint64_t actor, uint32_t actor_class) {
    *point = (CfbActionPoint){0};
    point->actor = actor;
    point->actor_class = actor_class;
    point->ns = cfb_validation_now_ns();
    point->rendered = g.ctx.rendered_frames ? g.ctx.rendered_frames() : 0;
    point->difficulty = UINT32_MAX;
    uint64_t manager = 0, data = 0;
    uint32_t stage[2] = {0};
    if (read_at(g.ctx.base + g.ctx.sites->puzzle_manager, &manager, 8) && manager &&
        read_at(manager + 0x668, &point->scene, 8) && point->scene &&
        read_at(point->scene + 0x18, stage, sizeof(stage))) {
        point->stage = stage[0];
        point->floor = stage[1];
    }
    uint16_t difficulty = UINT16_MAX;
    if (read_at(g.ctx.base + 0xb3cce8, &data, 8) && data &&
        read_at(data + (gameplay_condition() ? 0xce60 : 0x9b58), &difficulty, sizeof(difficulty)) &&
        difficulty <= 8) point->difficulty = difficulty;
    return read_at(g.ctx.base + g.ctx.sites->framework + 0xc, &point->frame, 4);
}

static int movement_point(CfbActionPoint *point, uint64_t object) {
    uint64_t model = 0;
    if (!action_point(point, object, g.ctx.sites->player_vtable) || !point->scene ||
        !read_at(object + 0x18c, &point->state, 4) || !read_at(object + 0x190, &point->state2, 4) ||
        !read_at(object + 0xf0, point->cell, sizeof(point->cell)) ||
        !read_at(object + 0x20, &model, 8) || !model ||
        !read_at(model + 0x5d0, point->world, sizeof(point->world))) return 0;
    animation_time(model, point);
    return 1;
}

static int in_image(uint64_t address);

static uint64_t puzzle_board(void) {
    uint64_t owner = 0, board = 0;
    return read_at(g.ctx.base + g.ctx.sites->board_owner, &owner, sizeof(owner)) && owner &&
           read_at(owner + kBoardGrid, &board, sizeof(board)) ? board : 0;
}

static void read_cell(uint64_t board, int32_t x, int32_t y, int32_t z, CfbPuzzleCell *out) {
    *out = (CfbPuzzleCell){0};
    const int64_t offset = cfb_puzzle_cell_offset(x, y, z);
    if (!board) {
        out->status = kCellNoBoard;
    } else if (offset < 0) {
        out->status = kCellOutside;
    } else if (!read_at(board + (uint64_t)offset + 0x10, &out->flags, sizeof(out->flags)) ||
               !read_at(board + (uint64_t)offset + 0x18, &out->primary, sizeof(out->primary)) ||
               !read_at(board + (uint64_t)offset + 0x20, &out->secondary, sizeof(out->secondary))) {
        out->status = kCellUnreadable;
    } else {
        out->status = kCellValid;
        /* As the game's occupant getter: the primary object, else the secondary one; its kind at +0xe0. */
        const uint64_t occupant = out->primary ? out->primary : out->secondary;
        out->occupant_valid = occupant && read_at(occupant + 0xe0, &out->occupant_kind, sizeof(out->occupant_kind));
    }
}

static void capture_frame(uint64_t object, CfbPuzzleFrame *out) {
    *out = (CfbPuzzleFrame){0};
    out->valid = movement_point(&out->point, object) &&
                 read_at(object + 0x108, out->previous, sizeof(out->previous)) &&
                 read_at(object + 0x138, out->target, sizeof(out->target)) &&
                 read_at(object + 0x178, &out->action, sizeof(out->action)) &&
                 read_at(object + 0x17c, &out->counter, sizeof(out->counter)) &&
                 read_at(object + 0x718, out->origin, sizeof(out->origin)) &&
                 read_at(object + 0x868, out->block, sizeof(out->block)) &&
                 read_at(object + 0x878, &out->block_kind, sizeof(out->block_kind));
    out->point.actor = object;
    if (!out->valid) return;
    out->board = puzzle_board();
    const int32_t *at[] = {out->point.cell, out->target, out->block};
    for (int i = 0; i < kCells; ++i) {
        const int32_t *cell = at[i / 2];
        read_cell(out->board, cell[0], cell[1] - (i & 1), cell[2], &out->cells[i]);
    }
}

static void take_snapshot(uint64_t object, const CfbPuzzleFrame *frame, CfbPuzzleSnapshot *out) {
    memset(out, 0, sizeof(*out));
    out->actor = object;
    out->board = frame->board;
    out->frame = frame->point.frame;
    memcpy(out->center, frame->point.cell, sizeof(out->center));
    out->actor_valid = read_at(object, out->actor_bytes, sizeof(out->actor_bytes));
    for (int i = 0; frame->valid && out->board && i < kSnapshotCells; ++i) {
        /* x-1..x+1, z-1..z+1, y-3..y+1 around the actor: its footing, the cell it backs into and the edge below. */
        const int64_t offset = cfb_puzzle_cell_offset(out->center[0] + i % 3 - 1, out->center[1] + i / 9 - 3,
                                                      out->center[2] + (i / 3) % 3 - 1);
        if (offset >= 0 && read_at(out->board + (uint64_t)offset, out->cells[i], CFB_PUZZLE_CELL_BYTES))
            out->cells_valid |= UINT64_C(1) << i;
    }
}

static CfbPuzzleEpisode *recording_episode(uint64_t object) {
    CfbPuzzleCapture *c = &g.capture;
    return c->recording && c->episodes[c->recording - 1].actor == object ? &c->episodes[c->recording - 1] : NULL;
}

/* The newest episode saw something the game should not do: it is dropped last. */
static void capture_mark_anomaly(void) {
    CfbPuzzleCapture *c = &g.capture;
    if (c->episode_count) c->episodes[c->episode_count - 1].anomaly = 1;
}

/* Never the episode being recorded. */
static void capture_make_room(void) {
    CfbPuzzleCapture *c = &g.capture;
    if (c->episode_count < kCaptureEpisodes) return;
    unsigned victim = kCaptureEpisodes;
    for (unsigned pass = 0; pass < 2 && victim == kCaptureEpisodes; ++pass)
        for (unsigned i = 0; i < c->episode_count; ++i)
            if (i + 1 != c->recording && (pass || !c->episodes[i].anomaly)) {
                victim = i;
                break;
            }
    ++c->evicted;
    c->evicted_pulls += c->episodes[victim].trigger == kActionPull;
    memmove(&c->episodes[victim], &c->episodes[victim + 1], (c->episode_count - victim - 1) * sizeof(c->episodes[0]));
    --c->episode_count;
    if (c->recording > victim + 1) --c->recording;
}

static void capture_reset(uint64_t object, uint64_t caller, uint64_t rax) {
    CfbPuzzleCapture *c = &g.capture;
    CfbPuzzleFrame frame;
    capture_frame(object, &frame);
    CfbPuzzleEpisode *episode = recording_episode(object);
    const CfbPuzzleEvent event = {frame.point.frame, frame.action, in_image(caller) ? (uint32_t)(caller - g.ctx.base) : 0,
                                  rax};
    if (!episode && (frame.action == kActionPull || frame.action == kActionPush)) {
        if (c->recording) c->episodes[c->recording - 1].anomaly = 1;
        capture_make_room();
        episode = &c->episodes[c->episode_count++];
        memset(episode, 0, sizeof(*episode));
        episode->number = ++c->started;
        episode->actor = object;
        episode->trigger = frame.action;
        const unsigned kept = c->history_count < kCaptureBefore ? c->history_count : kCaptureBefore;
        for (unsigned i = 0; i < kept; ++i)
            episode->frames[i] = c->history[(c->history_count - kept + i) % kCaptureBefore];
        episode->before = kept;
        take_snapshot(object, &frame, &episode->start);
        c->recording = c->episode_count;
    } else if (episode && !episode->transition_taken) {
        take_snapshot(object, &frame, &episode->transition);
        episode->transition_taken = 1;
    }
    if (!episode) return;
    if (episode->event_count < kCaptureEvents) {
        episode->events[episode->event_count++] = event;
    } else {
        ++episode->events_dropped;
        episode->anomaly = 1;
    }
}

static void capture_step_locked(uint64_t object) {
    CfbPuzzleCapture *c = &g.capture;
    CfbPuzzleFrame frame;
    capture_frame(object, &frame);
    c->history[c->history_count++ % kCaptureBefore] = frame;
    CfbPuzzleEpisode *episode = recording_episode(object);
    if (!episode) return;
    episode->frames[episode->before + episode->after++] = frame;
    if (episode->after == kCaptureAfter) c->recording = 0;
}

static CfbProbeCharacter *note_character(uint64_t object, uint64_t vtable, int32_t id) {
    for (int i = 0; i < g.character_count; ++i)
        if (g.characters[i].object == object) return &g.characters[i];
    if (g.character_count == kCharacters) {
        g.overflow++;
        return NULL;
    }
    CfbProbeCharacter *c = &g.characters[g.character_count++];
    c->object = object;
    c->vtable = vtable;
    c->id = id;
    return c;
}

static int in_image(uint64_t address) { return address >= g.ctx.base && address - g.ctx.base < 0x20000000u; }

static void note_caller(uint64_t return_address) {
    if (!in_image(return_address)) return;
    const uint64_t offset = return_address - g.ctx.base;
    for (int i = 0; i < g.caller_count; ++i)
        if (g.callers[i] == (uint32_t)offset) return;
    if (g.caller_count < kCallers) g.callers[g.caller_count++] = (uint32_t)offset;
}

static int regular_step(void) {
    CfbTimingSample timing;
    return cfb_timing_sample(&timing) && timing.has_app && !(timing.app_flags & 1) &&
           isfinite(timing.step) && fabsf(timing.step - timing.base_step) < 0.001f && timing.step > 0;
}

static void movement_tick(uint64_t object, uint64_t caller, uint32_t counter) {
    CfbProbeInterval *interval = &g.movement;
    uint32_t action;
    if (!read_at(object + 0x178, &action, 4)) return;
    const uint64_t site = caller - g.ctx.base;
    const int climb = site == 0x1a018e && action == 4;
    const int walk = site == 0x19f7c6 && action == 0xd;
    if (!climb && !walk) {
        reject_interval(interval, CFB_SAMPLE_INTERRUPTED);
        return;
    }
    CfbActionPoint point;
    if (!movement_point(&point, object) || point.stage != 1 || point.floor != 1) {
        reject_interval(interval, CFB_SAMPLE_UNREADABLE);
        return;
    }
    const uint32_t mask = climb ? 0x11 : 0x2001;
    if (point.state != mask || point.state2 != 0) {
        reject_interval(interval, CFB_SAMPLE_INTERRUPTED);
        return;
    }
    if (!regular_step()) {
        reject_interval(interval, CFB_SAMPLE_PAUSE);
        return;
    }
    if (interval->open &&
        (!cfb_validation_contiguous(&interval->previous, &point, step_cadence()) ||
         interval->sample.action != action || interval->sample.authored_ticks + 1 != counter))
        reject_interval(interval, CFB_SAMPLE_DISCONTINUITY);
    if (!interval->open && counter == 1) {
        *interval = (CfbProbeInterval){.sample = {.behavior = climb ? CFB_TIMING_CLIMB : CFB_TIMING_WALK,
            .first = point, .action = action, .condition = gameplay_condition(), .has_position = 1},
            .step_mask = mask, .open = 1};
    }
    if (interval->open) {
        interval->previous = point;
        ++interval->sample.authored_ticks;
    }
}

static void movement_step_return(uint64_t object) {
    CfbProbeInterval *interval = &g.movement;
    if (!interval->open || interval->sample.first.actor != object) return;
    CfbActionPoint end;
    uint32_t counter;
    if (!movement_point(&end, object) || !read_at(object + 0x17c, &counter, 4)) {
        reject_interval(interval, CFB_SAMPLE_UNREADABLE);
        return;
    }
    if ((end.state & interval->step_mask) == interval->step_mask) return;
    CfbActionSample *a = &interval->sample;
    const CfbSampleReason reason = cfb_validation_movement_boundary(a, &interval->previous, &end,
                                                                   interval->step_mask, counter);
    if (reason != CFB_SAMPLE_COMPLETE) {
        reject_interval(interval, reason);
        return;
    }
    cfb_validation_record(a);
    interval->open = 0;
}

static int hang_state2(uint32_t state2) {
    return state2 == 0x10000000 || state2 == 0x20000000 || state2 == 0x40000000 || state2 == 0x80000000;
}

int cfb_probe_phase_behavior(uint32_t state, uint32_t state2) {
    if (state2 == 0) return state == 5 ? CFB_TIMING_PUSH : state == 0xb ? CFB_TIMING_PULL : -1;
    if (state == 0xc1 && state2 == 0x40000000) return CFB_TIMING_HANG;
    if (!hang_state2(state2)) return -1;
    return state == 0x4081 || state == 0x8081 ? CFB_TIMING_HANG_MOVE : state == 0x281 ? CFB_TIMING_PULL_UP : -1;
}

static void block_reject(CfbSampleReason reason) {
    CfbBlockMove *m = &g.block_move;
    if (!m->open) return;
    if (m->reserved) {
        cfb_validation_reject(CFB_TIMING_BLOCK, reason);
        ++g.block_sync.rejected;
    } else {
        ++g.block_sync.unobserved;
    }
    capture_mark_anomaly();
    m->open = 0;
}

/* The source is the cell at +0x868; a pull moves the block into the cell the player leaves, a push one cell on. */
static int block_reservation(uint64_t object, const CfbActionPoint *point, CfbBlockMove *m) {
    const uint64_t board = puzzle_board();
    CfbPuzzleCell source, dest;
    if (!board || !read_at(object + 0x868, m->source, sizeof(m->source))) return 0;
    for (int i = 0; i < 3; ++i)
        m->dest[i] = m->pull ? point->cell[i] : 2 * m->source[i] - point->cell[i];
    read_cell(board, m->source[0], m->source[1], m->source[2], &source);
    read_cell(board, m->dest[0], m->dest[1], m->dest[2], &dest);
    if (source.status != kCellValid || !source.primary || dest.status != kCellValid || !(dest.flags & 2) ||
        dest.secondary != source.primary || dest.primary == source.primary)
        return 0;
    m->block = source.primary;
    return 1;
}

static void block_open(uint64_t object, const CfbActionPoint *point, uint32_t action, int behavior) {
    block_reject(CFB_SAMPLE_INTERRUPTED);
    CfbBlockMove *m = &g.block_move;
    *m = (CfbBlockMove){.sample = {.behavior = CFB_TIMING_BLOCK, .first = *point, .action = action,
        .variant = point->state | point->state2, .condition = gameplay_condition()}, .previous = *point, .open = 1,
        .pull = behavior == CFB_TIMING_PULL};
    ++g.block_sync.moves;
    m->reserved = block_reservation(object, point, m);
}

/* One player action step (a 30 Hz tick at either rate) of an open move: the commit is the step that first sees the
 * block as its destination's primary object; at 30 FPS that is the step that completes the player's action. */
static void block_step(uint64_t object, const CfbActionPoint *point, int player_done) {
    CfbBlockMove *m = &g.block_move;
    if (!m->open) return;
    if (!cfb_validation_contiguous(&m->previous, point, step_cadence())) {
        block_reject(CFB_SAMPLE_DISCONTINUITY);
        return;
    }
    if (!regular_step()) {
        block_reject(CFB_SAMPLE_PAUSE);
        return;
    }
    m->previous = *point;
    ++m->steps;
    m->steps_after_player += player_done != 0;
    if (!m->reserved) {
        if (m->steps_after_player) {
            block_reject(CFB_SAMPLE_INTERRUPTED);
        } else if (block_reservation(object, point, m)) {
            m->reserved = 1;
            m->sample.first = *point;
            m->steps = 0;
        }
        return;
    }
    const uint64_t board = puzzle_board();
    CfbPuzzleCell dest, source;
    read_cell(board, m->dest[0], m->dest[1], m->dest[2], &dest);
    if (dest.status != kCellValid) {
        block_reject(CFB_SAMPLE_UNREADABLE);
        return;
    }
    if (dest.primary != m->block) {
        if (m->steps > 4 * 30) block_reject(CFB_SAMPLE_INTERRUPTED);
        return;
    }
    read_cell(board, m->source[0], m->source[1], m->source[2], &source);
    CfbBlockSync *sync = &g.block_sync;
    const int cleared = source.status == kCellValid && source.primary != m->block && source.secondary != m->block;
    sync->source_cleared += cleared;
    if (cleared || !m->steps_after_player) capture_mark_anomaly();
    if (!m->steps_after_player) ++sync->premature;
    else if (m->steps_after_player == 1) ++sync->at_completion;
    else ++sync->late;
    m->sample.last = *point;
    m->sample.authored_ticks = m->steps;
    cfb_validation_record(&m->sample);
    m->open = 0;
}

/* An authored state of player 1 from its first tick to the step that leaves it, as 30 FPS captures record it. */
static void phase_step(uint64_t object) {
    CfbProbeInterval *interval = &g.phase;
    CfbActionPoint point;
    uint32_t action, counter;
    if (!movement_point(&point, object) || !read_at(object + 0x178, &action, 4) ||
        !read_at(object + 0x17c, &counter, 4)) {
        reject_interval(interval, CFB_SAMPLE_UNREADABLE);
        block_reject(CFB_SAMPLE_UNREADABLE);
        return;
    }
    CfbActionSample *a = &interval->sample;
    const unsigned cadence = step_cadence();
    if (interval->open) {
        const int same = point.state == a->first.state && point.state2 == a->first.state2;
        if (!cfb_validation_contiguous(&interval->previous, &point, cadence) || action != a->action ||
            (same && counter != a->authored_ticks && counter != a->authored_ticks + 1)) {
            reject_interval(interval, CFB_SAMPLE_DISCONTINUITY);
            block_reject(CFB_SAMPLE_DISCONTINUITY);
        } else if (!regular_step()) {
            reject_interval(interval, CFB_SAMPLE_PAUSE);
            block_reject(CFB_SAMPLE_PAUSE);
        } else if (same) {
            interval->previous = point;
            a->authored_ticks = counter;
            block_step(object, &point, 0);
            return;
        } else {
            a->last = point;
            const double x = point.world[0] - a->first.world[0], y = point.world[1] - a->first.world[1],
                         z = point.world[2] - a->first.world[2];
            const double world = sqrt(x * x + y * y + z * z);
            a->has_position = world > 0.5 && world <= 300;
            cfb_validation_record(a);
            interval->open = 0;
            block_step(object, &point, 1);
        }
    } else {
        block_step(object, &point, 1);
    }
    const int behavior = cfb_probe_phase_behavior(point.state, point.state2);
    if (behavior < 0 || counter != 1 || !cadence || !regular_step()) return;
    *interval = (CfbProbeInterval){.sample = {.behavior = (CfbTimingBehavior)behavior, .first = point,
        .action = action, .variant = point.state | point.state2, .condition = gameplay_condition(),
        .authored_ticks = 1}, .previous = point, .open = 1};
    if (behavior == CFB_TIMING_PUSH || behavior == CFB_TIMING_PULL) block_open(object, &point, action, behavior);
}

void cfb_probe_observe_step(uint64_t object) {
    if (!cfb_probe_active()) return;
    lock();
    if (cfb_probe_active()) {
        uint64_t vtable;
        int32_t id;
        CfbActionPoint point;
        CfbTimingSample timing;
        const int primary = classify(object, &vtable, &id) && is_primary(vtable, id);
        if (primary) capture_step_locked(object);
        if (primary && action_point(&point, object, g.ctx.sites->player_vtable) && point.scene &&
            cfb_timing_sample(&timing)) {
            if (!g.step_calls || g.stage != point.stage || g.floor != point.floor) {
                g.first_step = point.ns;
                g.first_idle = cfb_timing_idle_passes();
                g.first_timing = timing;
                g.stage = point.stage;
                g.floor = point.floor;
                g.step_calls = 0;
            }
            g.last_step = point.ns;
            g.last_idle = cfb_timing_idle_passes();
            g.last_timing = timing;
            ++g.step_calls;
        }
        movement_step_return(object);
        if (primary) phase_step(object);
    }
    unlock();
}

CFB_GUEST_ABI void cfb_probe_action_step(uint8_t *character, uint8_t *busy) {
    original_step(character, busy);
    cfb_probe_observe_step((uint64_t)(uintptr_t)character);
}

size_t cfb_probe_session(char *out, size_t size) {
    if (!out || !size) return 0;
    lock();
    int written;
    const double seconds = (double)(g.last_step - g.first_step) * 1e-9;
    if (!g.step_calls || seconds <= 0) {
        written = snprintf(out, size, "Stage: unobserved | Gameplay action ticks: unavailable");
    } else {
        char timing[768] = "";
        cfb_timing_format(&g.first_timing, &g.last_timing, seconds, g.ctx.timing_groups, timing, sizeof(timing));
        const uint64_t idle = g.last_idle - g.first_idle;
        const uint64_t intervals = g.step_calls - 1;
        written = snprintf(out, size, "Stage: %u floor %u (last observed) | Gameplay action ticks: %.2f/s "
                           "(player step entries, excluding extra idle); %.2f s observed\n%s",
                           g.stage, g.floor, (double)(intervals > idle ? intervals - idle : 0) / seconds, seconds,
                           timing);
    }
    const CfbBlockSync *b = &g.block_sync;
    if (written > 0 && (size_t)written < size && b->moves) {
        const int more = snprintf(out + written, size - (size_t)written,
            "\nBlock occupancy: %u push/pull moves | destination committed at the player's completion %u, before it %u "
            "(premature), after it %u | source cleared by then %u | rejected after reservation %u | reservation or commit "
            "unobserved %u | open %u",
            b->moves, b->at_completion, b->premature, b->late, b->source_cleared, b->rejected, b->unobserved,
            (unsigned)(g.block_move.open != 0));
        if (more > 0) written += more;
    }
    unlock();
    return written > 0 ? ((size_t)written < size ? (size_t)written : size - 1) : 0;
}

static void put(char *out, size_t size, size_t *used, const char *format, ...) {
    if (*used + 1 >= size) return;
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(out + *used, size - *used, format, args);
    va_end(args);
    if (n > 0) *used = *used + (size_t)n < size ? *used + (size_t)n : size - 1;
}

static void put_cell(char *out, size_t size, size_t *used, const char *name, const CfbPuzzleCell *c) {
    static const char *const reasons[] = {"unset", "valid", "no-grid", "outside-grid", "unreadable"};
    if (c->status != kCellValid)
        put(out, size, used, " %s=unavailable:%s", name, reasons[c->status < 5 ? c->status : 0]);
    else if (!c->primary && !c->secondary)
        put(out, size, used, " %s=%x/none", name, c->flags);
    else if (c->occupant_valid)
        put(out, size, used, " %s=%x/%llx/%llx/kind%d", name, c->flags, (unsigned long long)c->primary,
            (unsigned long long)c->secondary, c->occupant_kind);
    else
        put(out, size, used, " %s=%x/%llx/%llx/kind?", name, c->flags, (unsigned long long)c->primary,
            (unsigned long long)c->secondary);
}

static void put_frame(char *out, size_t size, size_t *used, const CfbPuzzleFrame *f, const char *phase) {
    const CfbActionPoint *p = &f->point;
    if (!f->valid) {
        put(out, size, used, "  %s actor=%llx unreadable\n", phase, (unsigned long long)p->actor);
        return;
    }
    put(out, size, used,
        "  %s frame=%u ns=%llu rendered=%llu action=%x tick=%u state=%x/%x grid=(%d,%d,%d) previous=(%d,%d,%d)"
        " target=(%d,%d,%d) origin=(%d,%d,%d) model=(%.3f,%.3f,%.3f) block=(%d,%d,%d)/%u animation=%llx:%.5f grid@%llx",
        phase, p->frame, (unsigned long long)p->ns, (unsigned long long)p->rendered, f->action, f->counter, p->state,
        p->state2, p->cell[0], p->cell[1], p->cell[2], f->previous[0], f->previous[1], f->previous[2], f->target[0],
        f->target[1], f->target[2], f->origin[0], f->origin[1], f->origin[2], p->world[0], p->world[1], p->world[2],
        f->block[0], f->block[1], f->block[2], f->block_kind, (unsigned long long)p->animation_clip,
        p->animation_time, (unsigned long long)f->board);
    static const char *const names[kCells] = {"actor", "below_actor", "target", "below_target", "block",
                                              "below_block"};
    for (int i = 0; i < kCells; ++i) put_cell(out, size, used, names[i], &f->cells[i]);
    put(out, size, used, "\n");
}

static unsigned bits(uint64_t value) {
    unsigned n = 0;
    for (; value; value &= value - 1) ++n;
    return n;
}

static void put_snapshot(char *out, size_t size, size_t *used, const char *name, const CfbPuzzleSnapshot *s) {
    put(out, size, used, "%s frame %llu actor %s, grid@%llx, cells %u/%u around (%d,%d,%d)", name,
        (unsigned long long)s->frame, s->actor_valid ? "read" : "unreadable", (unsigned long long)s->board,
        bits(s->cells_valid), (unsigned)kSnapshotCells, s->center[0], s->center[1], s->center[2]);
}

/* NULL when a pull episode holds the player's state and the cells under the player and its target. */
static const char *capture_unusable(const CfbPuzzleCapture *c) {
    int pull = 0, grid = 0;
    for (unsigned e = 0; e < c->episode_count; ++e) {
        const CfbPuzzleEpisode *episode = &c->episodes[e];
        if (episode->trigger != kActionPull) continue;
        pull = 1;
        for (unsigned i = episode->before; i < episode->before + episode->after; ++i) {
            const CfbPuzzleFrame *f = &episode->frames[i];
            grid |= f->valid && f->board;
            if (f->valid && f->cells[kCellBelowActor].status == kCellValid &&
                f->cells[kCellBelowTarget].status == kCellValid && episode->start.actor_valid)
                return NULL;
        }
    }
    return !pull ? "no pull observed" : !grid ? "puzzle grid unreadable" : "actor or cells unreadable";
}

/* Bounded, for the exports a hang report also calls: the game thread may be stopped while it holds the lock. */
static int lock_for(unsigned long spins) {
    for (unsigned long i = 0; atomic_flag_test_and_set_explicit(&g.lock, memory_order_acquire); ++i)
        if (i == spins) return 0;
    return 1;
}
enum { kExportSpins = 1u << 26 };

static unsigned completed_episodes(const CfbPuzzleCapture *c) {
    return c->started - (c->recording ? 1u : 0u);
}

/* Episodes are asked for by absolute index (number - 1); NULL once the ring has dropped one. */
static const CfbPuzzleEpisode *episode_at(const CfbPuzzleCapture *c, unsigned index) {
    for (unsigned i = 0; i < c->episode_count; ++i)
        if (c->episodes[i].number == index + 1) return &c->episodes[i];
    return NULL;
}

static void put_capture_header(char *out, size_t size, size_t *used, const CfbPuzzleCapture *c) {
    unsigned pulls = 0;
    for (unsigned e = 0; e < c->episode_count; ++e) pulls += c->episodes[e].trigger == kActionPull;
    const unsigned pulls_held = pulls;
    const char *unusable = capture_unusable(c);
    put(out, size, used,
        "PUZZLE CAPTURE | build %s | grid: board owner RVA 0x%x +0x%x, cell lookup RVA 0x%x, support check RVA 0x%x "
        "verified | episodes %u (pull %u, push %u) | pulls not stored %u | earlier episodes dropped %u of %u\n"
        "Capture usable: %s%s%s\n",
        g.ctx.sites->build, g.ctx.sites->board_owner, (unsigned)kBoardGrid, g.ctx.sites->cell_lookup,
        g.ctx.sites->support_check, c->episode_count, pulls_held, c->episode_count - pulls_held, c->evicted_pulls,
        c->evicted, c->started, unusable ? "no (" : "yes", unusable ? unusable : "", unusable ? ")" : "");
}

static void put_episode(char *out, size_t size, size_t *used, const CfbPuzzleEpisode *episode) {
    const CfbPuzzleFrame *start = &episode->frames[episode->before ? episode->before - 1 : 0];
    put(out, size, used,
        "EPISODE %u | %s (action %u) | actor %llx | stage %u floor %u difficulty %u | steps %u before, %u after%s"
        " | events %u (dropped %u)\n  ",
        episode->number, episode->trigger == kActionPull ? "pull" : "push", episode->trigger, (unsigned long long)episode->actor,
        start->point.stage, start->point.floor, start->point.difficulty, episode->before, episode->after,
        episode->after < kCaptureAfter ? " (window open at exit)" : "", episode->event_count, episode->events_dropped);
    put_snapshot(out, size, used, "start snapshot:", &episode->start);
    if (episode->transition_taken) put_snapshot(out, size, used, " | next action snapshot:", &episode->transition);
    else put(out, size, used, " | next action snapshot: none (no action start within the window)");
    put(out, size, used, "\n");
    for (unsigned i = 0; i < episode->event_count; ++i) {
        const CfbPuzzleEvent *v = &episode->events[i];
        put(out, size, used, "  action start frame=%u action=%x caller=0x%x rax=%llx\n", v->frame, v->action, v->caller,
            (unsigned long long)v->rax);
    }
    for (unsigned i = 0; i < episode->before + episode->after; ++i)
        put_frame(out, size, used, &episode->frames[i], i < episode->before ? "before" : "after");
}

size_t cfb_probe_capture_report(char *out, size_t size) {
    if (!out || !size) return 0;
    out[0] = 0;
    if (!lock_for(kExportSpins)) return 0;
    const CfbPuzzleCapture *c = &g.capture;
    size_t used = 0;
    if (c->started) put_capture_header(out, size, &used, c);
    for (unsigned e = 0; e < c->episode_count; ++e) put_episode(out, size, &used, &c->episodes[e]);
    unlock();
    return used;
}

size_t cfb_probe_capture_header(char *out, size_t size) {
    if (!out || !size) return 0;
    out[0] = 0;
    if (!lock_for(kExportSpins)) return 0;
    size_t used = 0;
    if (g.capture.started) put_capture_header(out, size, &used, &g.capture);
    unlock();
    return used;
}

unsigned cfb_probe_capture_completed(void) {
    if (!lock_for(kExportSpins)) return 0;
    const unsigned completed = completed_episodes(&g.capture);
    unlock();
    return completed;
}

size_t cfb_probe_capture_episode_report(unsigned episode, char *out, size_t size) {
    if (!out || !size) return 0;
    out[0] = 0;
    if (!lock_for(kExportSpins)) return 0;
    size_t used = 0;
    const CfbPuzzleEpisode *held = episode_at(&g.capture, episode);
    if (held) put_episode(out, size, &used, held);
    unlock();
    return used;
}

static size_t put_bytes(uint8_t *out, size_t size, size_t at, const void *data, size_t bytes) {
    if (at <= size && bytes <= size - at) memcpy(out + at, data, bytes);
    return at + bytes;
}

static size_t put_episode_fixture(uint8_t *out, size_t size, size_t at, const CfbPuzzleEpisode *episode) {
    const uint32_t flags[] = {episode->trigger, (uint32_t)episode->transition_taken};
    at = put_bytes(out, size, at, flags, sizeof(flags));
    const CfbPuzzleSnapshot *snapshots[] = {&episode->start, &episode->transition};
    for (int k = 0; k < 2; ++k) {
        const CfbPuzzleSnapshot *s = snapshots[k];
        const uint64_t words[] = {s->actor, s->board, s->frame, s->cells_valid};
        at = put_bytes(out, size, at, words, sizeof(words));
        at = put_bytes(out, size, at, s->center, sizeof(s->center));
        at = put_bytes(out, size, at, &s->actor_valid, sizeof(s->actor_valid));
        at = put_bytes(out, size, at, s->actor_bytes, sizeof(s->actor_bytes));
        at = put_bytes(out, size, at, s->cells, sizeof(s->cells));
    }
    return at;
}

/* "CFBPZL1\0", u64 image base, u32 version, episodes, board owner RVA, grid offset, cell bytes, actor bytes,
 * snapshot cells; per episode u32 trigger action, next-action flag, then the start and next-action snapshots:
 * u64 actor, grid, engine frame, valid cell mask, i32 center[3], u32 actor valid, actor bytes, cells (x fastest,
 * then z, then y from center-3). */
size_t cfb_probe_capture_fixture(uint8_t *out, size_t size) {
    if (!lock_for(kExportSpins)) return 0;
    const CfbPuzzleCapture *c = &g.capture;
    size_t at = 0;
    if (c->episode_count) {
        static const char magic[8] = "CFBPZL1";
        const uint32_t header[] = {1, c->episode_count, g.ctx.sites->board_owner, kBoardGrid, CFB_PUZZLE_CELL_BYTES,
                                   kActorBytes, kSnapshotCells};
        at = put_bytes(out, size, at, magic, sizeof(magic));
        at = put_bytes(out, size, at, &g.ctx.base, sizeof(g.ctx.base));
        at = put_bytes(out, size, at, header, sizeof(header));
        for (unsigned e = 0; e < c->episode_count; ++e) at = put_episode_fixture(out, size, at, &c->episodes[e]);
    }
    unlock();
    return at <= size ? at : 0;
}

size_t cfb_probe_capture_episode_fixture(unsigned episode, uint8_t *out, size_t size) {
    if (!lock_for(kExportSpins)) return 0;
    size_t at = 0;
    const CfbPuzzleEpisode *held = episode_at(&g.capture, episode);
    if (held) at = put_episode_fixture(out, size, 0, held);
    unlock();
    return at <= size ? at : 0;
}

size_t cfb_probe_capture_layout(char *out, size_t size) {
    if (!out || !size || !g.ctx.sites) return 0;
    size_t used = 0;
    out[0] = 0;
    put(out, size, &used,
        "build %s | image base 0x%llx | board owner RVA 0x%x +0x%x | cell lookup RVA 0x%x | support check RVA 0x%x | "
        "cell %u bytes | actor %u bytes | snapshot %u cells | window %u before, %u after | newest episodes kept %u",
        g.ctx.sites->build, (unsigned long long)g.ctx.base, g.ctx.sites->board_owner, (unsigned)kBoardGrid,
        g.ctx.sites->cell_lookup, g.ctx.sites->support_check, (unsigned)CFB_PUZZLE_CELL_BYTES, (unsigned)kActorBytes,
        (unsigned)kSnapshotCells, (unsigned)kCaptureBefore, (unsigned)kCaptureAfter, (unsigned)kCaptureEpisodes);
    return used + 1 < size ? used : 0;
}

/* The crash handler's view: no lock, no allocation. The game thread may be writing, so a frame can be torn; every
 * value is copied, never followed. */
size_t cfb_probe_crash_note(unsigned persisted, char *out, size_t size) {
    if (!out || !size) return 0;
    out[0] = 0;
    if (!g.ctx.sites) return 0;
    static CfbPuzzleFrame recent[kCaptureBefore];
    const CfbPuzzleCapture *c = &g.capture;
    const unsigned count = c->episode_count, recording = c->recording, history = c->history_count;
    size_t used = 0;
    put(out, size, &used,
        "Crash during capture | episodes stored %u, persisted above %u, recording %s | pulls not stored %u | "
        "recent action steps %u (rolling, last %u kept)\n",
        count, persisted, recording ? "yes" : "no", c->evicted_pulls, history, (unsigned)kCaptureBefore);
    if (recording && recording <= kCaptureEpisodes) {
        const CfbPuzzleEpisode *e = &c->episodes[recording - 1];
        put(out, size, &used, "Episode %u in progress | %s | %u of %u steps after its start | events %u (dropped %u)\n",
            recording, e->trigger == kActionPull ? "pull" : "push", e->after, (unsigned)kCaptureAfter, e->event_count,
            e->events_dropped);
    }
    const unsigned kept = history < kCaptureBefore ? history : kCaptureBefore;
    for (unsigned i = 0; i < kept; ++i) recent[i] = c->history[(history - kept + i) % kCaptureBefore];
    for (unsigned i = 0; i < kept; ++i) put_frame(out, size, &used, &recent[i], "recent");
    return used;
}

typedef CFB_GUEST_ABI int (*ScriptCommand)(void);
typedef CFB_GUEST_ABI int (*ScriptArgument)(int);

static const struct {
    uint32_t row, function;
    const char *name;
} kWaitCommands[] = {
    {0x989c80, 0x334950, "SYNC"}, {0x989d58, 0xab5b0, "SCR_TIME"},
    {0x989f68, 0xaba40, "GET_TIME"}, {0x989ec0, 0x129fc0, "IFTIME_START"},
};
static ScriptCommand original_wait[COUNT(kWaitCommands)];
static ScriptArgument script_argument;
static const CfbTimingSites *script_sites;

static int script_wait(unsigned index) {
    if (!cfb_probe_active()) return original_wait[index]();
    CfbActionPoint point;
    uint64_t context = 0, bytecode = 0;
    uint32_t pc = 0, waited = 0, opcode = 0;
    uint32_t prefix[4];
    lock();
    const int readable = read_at(g.ctx.base + script_sites->script_context, &context, 8) && context &&
        read_at(context + 0x18, &pc, 4) && pc < 0x100000 &&
        read_at(context + 0x1f0, &bytecode, 8) && bytecode &&
        read_at(bytecode, prefix, sizeof(prefix)) &&
        read_at(bytecode + (uint64_t)pc * 4, &opcode, 4) &&
        read_at(context + 0x214, &waited, 4) && action_point(&point, context, 0);
    const int normal = readable && regular_step();
    const uint32_t argument = index == 0 && normal && !waited ? (uint32_t)script_argument(0) : 0;
    unlock();

    const int result = original_wait[index]();
    lock();
    if (cfb_probe_active()) {
        CfbProbeInterval *wait = &g.waits[index];
        if (!normal) {
            reject_interval(wait, readable ? CFB_SAMPLE_PAUSE : CFB_SAMPLE_UNREADABLE);
        } else {
            if (wait->open && (!cfb_validation_wait_contiguous(&wait->previous, &point, g.wait_pc[index], pc,
                                                               g.wait_frame[index], waited) ||
                               wait->sample.action != opcode))
                reject_interval(wait, CFB_SAMPLE_INTERRUPTED);
            if (!wait->open && !waited && !result) {
                uint32_t condition = (pc << 1) | gameplay_condition();
                for (size_t i = 0; i < COUNT(prefix); ++i) condition = (condition ^ prefix[i]) * 16777619u;
                *wait = (CfbProbeInterval){.sample = {.behavior = CFB_TIMING_SYNC + index, .first = point,
                    .action = opcode, .variant = argument,
                    .condition = condition}, .open = 1};
            }
            if (wait->open && result == 1) {
                CfbActionPoint end;
                if (action_point(&end, context, 0) && cfb_validation_contiguous(&point, &end, 0)) {
                    wait->sample.last = end;
                    cfb_validation_record(&wait->sample);
                    wait->open = 0;
                } else {
                    reject_interval(wait, CFB_SAMPLE_DISCONTINUITY);
                }
            } else if (wait->open && !result) {
                wait->previous = point;
                g.wait_pc[index] = pc;
                g.wait_frame[index] = waited;
            } else {
                reject_interval(wait, CFB_SAMPLE_INTERRUPTED);
            }
        }
    }
    unlock();
    return result;
}

static CFB_GUEST_ABI int sync_wait(void) { return script_wait(0); }
static CFB_GUEST_ABI int scr_time_wait(void) { return script_wait(1); }
static CFB_GUEST_ABI int get_time_wait(void) { return script_wait(2); }
static CFB_GUEST_ABI int iftime_start_wait(void) { return script_wait(3); }

int cfb_probe_install_script(uint8_t *image, uint64_t size, const CfbProbeSites *sites, char *error, size_t error_size) {
    static const ScriptCommand replacements[] = {sync_wait, scr_time_wait, get_time_wait, iftime_start_wait};
    static const short argument[] = {0x48, 0x8b, 0x05, ANY, ANY, ANY, ANY, 0xf7, 0xd7, 0x03, 0x78, 0x1c};
    const CfbTimingSites *timing = sites ? cfb_timing_sites(sites->build) : NULL;
    const uint64_t base = (uint64_t)(uintptr_t)image;
    if (!timing || !cfb_pattern_at(image, size, 0x337390, argument, COUNT(argument)) ||
        cfb_rel32_target(image, size, 0x337390, 7) != timing->script_context)
        return fail(error, error_size, "script argument getter fingerprint");
    CfbPatchSet patches = {0};
    for (size_t i = 0; i < COUNT(kWaitCommands); ++i) {
        const uint32_t row = kWaitCommands[i].row;
        uint64_t name, handler;
        if (row + 16 > size || kWaitCommands[i].function >= size)
            return fail(error, error_size, "script command table outside the image");
        memcpy(&name, image + row, 8);
        memcpy(&handler, image + row + 8, 8);
        const size_t name_size = strlen(kWaitCommands[i].name) + 1;
        if (handler != base + kWaitCommands[i].function || name < base || name - base > size - name_size ||
            memcmp(image + (name - base), kWaitCommands[i].name, name_size))
            return fail(error, error_size, "script command table fingerprint");
        const uint64_t replacement = (uint64_t)(uintptr_t)replacements[i];
        if (!cfb_patch_add(&patches, kWaitCommands[i].name, row + 8, (const uint8_t *)&handler,
                           (const uint8_t *)&replacement, sizeof(replacement), error, error_size))
            return 0;
    }
    if (!cfb_patch_apply(image, size, &patches, error, error_size)) return 0;
    script_sites = timing;
    script_argument = (ScriptArgument)(uintptr_t)(base + 0x337390);
    for (size_t i = 0; i < COUNT(kWaitCommands); ++i)
        original_wait[i] = (ScriptCommand)(uintptr_t)(base + kWaitCommands[i].function);
    return 1;
}

CFB_GUEST_ABI void cfb_probe_action_reset(const uint8_t *character, uint64_t caller, uint64_t rax) {
    if (cfb_probe_active()) {
        const uint64_t object = (uint64_t)(uintptr_t)character;
        lock();
        uint64_t vtable;
        int32_t id;
        classify(object, &vtable, &id);
        CfbProbeCharacter *c = note_character(object, vtable, id);
        if (c) c->resets++;
        note_caller(caller);
        g.resets++;
        if (is_primary(vtable, id)) {
            g.primary_resets++;
            capture_reset(object, caller, rax);
            if (g.movement.open && g.movement.sample.first.actor == object)
                reject_interval(&g.movement, CFB_SAMPLE_INTERRUPTED);
        }
        unlock();
    }
}

CFB_GUEST_ABI void cfb_probe_action_tick(const uint8_t *character, uint64_t caller) {
    if (!cfb_probe_active()) return;
    const uint64_t object = (uint64_t)(uintptr_t)character;
    lock();
    uint64_t vtable;
    int32_t id;
    classify(object, &vtable, &id);
    CfbProbeCharacter *c = note_character(object, vtable, id);
    if (c) c->ticks++;
    note_caller(caller);
    g.ticks++;
    if (is_primary(vtable, id)) {
        g.primary_ticks++;
        if (g.ctx.native_hz && cfb_probe_active()) {
            uint32_t counter;
            memcpy(&counter, character + 0x17c, sizeof(counter));
            movement_tick(object, caller, counter);
        }
    }
    unlock();
}

static uint64_t entry_calls(int entry) {
    uint64_t calls = 0;
    if (g.ctx.block) memcpy(&calls, g.ctx.block + entry * CFB_PROBE_THUNK_BYTES, 8);
    return calls;
}

static uint64_t entry_last_rdi(int entry) {
    uint64_t rdi = 0;
    if (g.ctx.block) memcpy(&rdi, g.ctx.block + entry * CFB_PROBE_THUNK_BYTES + 8, 8);
    return rdi;
}

#define APPEND(...)                                                                         \
    do {                                                                                    \
        if (at < size) {                                                                    \
            const int n_ = snprintf(out + at, size - at, __VA_ARGS__);                      \
            if (n_ > 0) at = at + (size_t)n_ < size ? at + (size_t)n_ : size - 1;           \
        }                                                                                   \
    } while (0)

/* What the manager's slot +0x88 holds, beside the object the action path really steps. */
static void append_manager(char *out, size_t size, size_t *at_io, uint64_t stepped) {
    size_t at = *at_io;
    uint64_t manager = 0, stage = 0, slot = 0, vtable = 0;
    uint32_t stage_floor[2] = {0, 0};
    int32_t id = -1;
    if (!read_at(g.ctx.base + g.ctx.sites->puzzle_manager, &manager, 8)) APPEND("puzzle manager unreadable");
    else if (!manager) APPEND("no puzzle manager");
    else if (!read_at(manager + 0x668, &stage, 8) || !stage || !read_at(stage + 0x18, stage_floor, 8)) APPEND("no stage");
    else {
        APPEND("stage %u floor %u; manager slot +0x88 ", stage_floor[0], stage_floor[1]);
        if (!read_at(manager + 0x88, &slot, 8) || !slot) APPEND("empty");
        else {
            classify(slot, &vtable, &id);
            APPEND("0x%llx (class image+0x%llx, id %d, %s the stepped object)", (unsigned long long)slot,
                   (unsigned long long)(vtable - g.ctx.base), id, slot == stepped ? "is" : "is not");
        }
    }
    *at_io = at;
}

size_t cfb_probe_report(double seconds, char *out, size_t size) {
    if (!out || !size || seconds <= 0.0 || !cfb_probe_active()) return 0;
    size_t at = 0;
    out[0] = 0;
    lock();
    double calls[CFB_PROBE_ENTRIES];
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        const uint64_t now = entry_calls(e);
        calls[e] = (double)(now - g.entry_last[e]);
        g.entry_last[e] = now;
    }
    APPEND("Phases (%.1f s): task updates %.1f/s, game process dispatches %.1f/s, render preparations %.1f/s, "
           "scene draws %.1f/s, animation evaluations %.1f/s, final render jobs %.1f/s",
           seconds, calls[CFB_PROBE_TASK_UPDATE] / seconds, calls[CFB_PROBE_PROCESS] / seconds,
           calls[CFB_PROBE_RENDER] / seconds, calls[CFB_PROBE_SCENE_DRAW] / seconds, calls[CFB_PROBE_ANIMATION] / seconds,
           calls[CFB_PROBE_RENDER_WORKER] / seconds);
    uint32_t frame;
    float clock;
    const int clock_valid = engine_now(&frame, &clock);
    if (clock_valid && g.clock_valid) APPEND("; engine elapsed %+.2f s", (double)clock - g.clock_last);
    APPEND("\n");
    g.clock_last = clock;
    g.clock_valid = clock_valid;
    const double frames = (double)(uint32_t)(frame - g.frame_last);
    g.frame_last = frame;
    uint64_t loops[3];
    cfb_timing_ticks_counts(&loops[0], &loops[1], &loops[2]);
    const double run = (double)(loops[0] - g.loops_last[0]), held = (double)(loops[1] - g.loops_last[1]);
    memcpy(g.loops_last, loops, sizeof(loops));
    int busiest = -1;
    for (int i = 0; i < g.character_count; ++i)
        if (busiest < 0 || g.characters[i].ticks + g.characters[i].resets >
                               g.characters[busiest].ticks + g.characters[busiest].resets)
            busiest = i;
    const uint64_t stepped = entry_last_rdi(CFB_PROBE_STEP);
    APPEND("Gameplay (%.1f s): %s; ", seconds, g.ctx.mode ? g.ctx.mode : "");
    append_manager(out, size, &at, stepped);
    APPEND("; engine %.1f frames/s; action step %.2f a frame (%.1f/s), character update %.1f/s, completion check "
           "%.1f/s, motion length %.1f/s",
           frames / seconds, frames > 0.0 ? calls[CFB_PROBE_STEP] / frames : 0.0, calls[CFB_PROBE_STEP] / seconds,
           calls[CFB_PROBE_UPDATE] / seconds, calls[CFB_PROBE_DONE] / seconds, calls[CFB_PROBE_LENGTH] / seconds);
    if (run + held > 0.0) APPEND("; 30 Hz action loops run %.1f/s, held %.1f/s", run / seconds, held / seconds);
    const uint64_t idle = cfb_timing_idle_passes();
    if (idle != g.idle_last) APPEND("; extra native idle passes %.1f/s", (double)(idle - g.idle_last) / seconds);
    g.idle_last = idle;
    if (g.ctx.action_details) {
        uint64_t dispatched, deferred, fallback;
        cfb_timing_puzzle_commands(&dispatched, &deferred, &fallback);
        APPEND("; puzzle command attempts %.1f/s dispatched, %.1f/s deferred",
               (double)(dispatched - g.command_run_last) / seconds, (double)(deferred - g.command_hold_last) / seconds);
        g.command_run_last = dispatched;
        g.command_hold_last = deferred;
        if (fallback != g.command_fallback_last)
            APPEND(", %.1f/s ran without a character clock on this thread", (double)(fallback - g.command_fallback_last) / seconds);
        g.command_fallback_last = fallback;
    }
    if (!g.ctx.action_details) {
        unlock();
        return at;
    }
    APPEND("; counter ticks %.1f/s (player 1 %.1f/s), action starts %.1f/s (player 1 %u)", g.ticks / seconds,
           g.primary_ticks / seconds, g.resets / seconds, g.primary_resets);
    /* The step entry keeps its last object after a stage is left and the object freed: read it only while it steps,
     * and only through a vtable inside the game image. */
    if (stepped && calls[CFB_PROBE_STEP] > 0.0) {
        uint64_t vtable;
        int32_t id;
        if (classify(stepped, &vtable, &id) && in_image(vtable))
            APPEND("; last stepped 0x%llx class image+0x%llx id %d (%s)", (unsigned long long)stepped,
                   (unsigned long long)(vtable - g.ctx.base), id, is_primary(vtable, id) ? "player 1" : "not player 1");
        else APPEND("; last stepped 0x%llx (released)", (unsigned long long)stepped);
    }
    if (busiest >= 0) {
        const CfbProbeCharacter *c = &g.characters[busiest];
        APPEND("; busiest 0x%llx class image+0x%llx id %d: %u ticks, %u starts; %d characters%s",
               (unsigned long long)c->object, (unsigned long long)(c->vtable - g.ctx.base), c->id, c->ticks, c->resets,
               g.character_count, g.overflow ? " and more" : "");
    }
    if (g.caller_count) {
        APPEND("; callers");
        for (int i = 0; i < g.caller_count; ++i) APPEND(" 0x%x", g.callers[i]);
    }
    const double entries = calls[0] + calls[1] + calls[2] + calls[3];
    if (entries == 0.0) APPEND("; no measurement: the instrumented functions did not run");
    else if (!g.primary_ticks && !g.primary_resets && g.character_count) APPEND("; player 1 not among the stepped objects");
    else if (!g.primary_ticks && !g.primary_resets) APPEND("; player 1 idle: no action ran");
    clear_window();
    unlock();
    return at;
}
