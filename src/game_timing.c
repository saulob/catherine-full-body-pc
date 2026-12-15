#include "game_timing.h"

#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "frame_timing.h"
#include "ui_step_tables.h"

#define ANY CFB_ANY
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static const CfbTimingSites kSites[] = {
    {"CUSA14836-1.00", 0xd45740, 0xddd32, 0xde9b3, {0x2044fc, 0x2cafe4, 0x2cb3d2, 0x2d9848, 0x2dfd32, 0x2fb29d},
     0xde6bd, 0x149540, 0xdde50, 0xb3cd28, 0x334950, 0x337530, 0xb776f8, 0x234e70, 0x234f80, 0x195210, 0x194b10,
     0x194b70, 0x629094, 0xab5b0, 0xaba40, 0x129fd7, 0x805f0, 0x5966e4, 0xd29a6, 0xa1a61,
     {0xa1fe5, 0xa22a9, 0xa27d6}, 0xa2cce, 0x19e7e3, 0x18ea03},
};
enum { kNative60Flag = 0xb3f880, kAppCounterCallAt = 3 };
enum { kEngineFlags = 0, kEngineDelta = 8, kEngineFrame = 0xc, kEngineYield = 0x10 };

/* A comparison of the puzzle character's action counter with a constant, and the branch that reads its flags. */
typedef struct {
    uint32_t at;
    uint8_t length;       /* of the cmp; its immediate is the last byte */
    uint8_t branch_at;    /* from `at` */
    uint8_t threshold;
    uint8_t condition;    /* the jcc's condition nibble: 0x4 e, 0x5 ne, 0xc l, 0xd ge, 0xe le, 0xf g */
} CfbActionCompare;

static const CfbActionCompare kActionCompares[] = {
    {0x18ee6d, 7, 7, 2, 0xf}, {0x18eedd, 7, 7, 2, 0xf}, {0x18ef19, 7, 7, 4, 0xf}, {0x18efde, 7, 7, 6, 0xc},
    {0x18f0f3, 7, 7, 8, 0xc}, {0x18f173, 7, 7, 4, 0xc}, {0x18f22e, 7, 7, 8, 0xc}, {0x18f2c2, 7, 7, 5, 0xc},
    {0x194b1b, 7, 9, 3, 0xc}, {0x194b2b, 7, 9, 7, 0xc}, {0x194b3b, 7, 9, 7, 0xc}, {0x194b4b, 7, 9, 3, 0xc},
    {0x194b5b, 7, 9, 5, 0xc}, {0x194b9f, 7, 7, 2, 0xf}, {0x194bad, 7, 7, 6, 0xf}, {0x194bbb, 7, 7, 6, 0xf},
    {0x194bc9, 7, 7, 2, 0xf}, {0x194bd7, 7, 7, 5, 0xc}, {0x19f276, 8, 8, 8, 0xc}, {0x1a0b5d, 8, 8, 5, 0x5},
    {0x1a7308, 8, 8, 3, 0xf},
};
/* Where the completion and motion-length routines multiply a length in seconds by 30.0. */
enum { kActionDoneScale = 0xc5, kActionLengthScale = 0xc6, kScaleLength = 8, kScriptFrameCheck = 9, kScriptWaitCheck = 0x25 };
enum { kIfTimeFrameCheck = 5, kIfTimeWaitCheck = 0x32 };
/* The native-60 flag's call and the setcc that indexes its table; the fade's plain divisor load. */
enum { kFadeFlagCall = 0x19, kFadeSelect = 0x29, kFadeDivisor = 0x33, kSpinFlagCall = 0xf, kSpinSelect = 0x18 };
enum { kDoublingSkip = 7, kSwayFlagCall = 0xe, kSwayTable = 0x1f, kSwaySelect = 0x26 };

const CfbTimingSites *cfb_timing_sites(const char *build) {
    for (size_t i = 0; build && i < COUNT(kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

/* movabs rax, 1/30:1/30; movabs rdx, 1/30:0; movabs rcx, 0.1:1/30; mov [rbx+0x64], rax; mov [rbx+0x6c], rdx;
 * mov [rbx+0x74], rcx: the app's step fields, its clock at 0 and the slow-motion gain */
static const short kAppStepInit[] = {0x48, 0xb8, 0x89, 0x88, 0x08, 0x3d, 0x89, 0x88, 0x08, 0x3d, 0x48, 0xba, 0x00, 0x00,
                                     0x00, 0x00, 0x89, 0x88, 0x08, 0x3d, 0x48, 0xb9, 0x89, 0x88, 0x08, 0x3d, 0xcd, 0xcc,
                                     0xcc, 0x3d, 0x48, 0x89, 0x43, 0x64, 0x48, 0x89, 0x53, 0x6c, 0x48, 0x89, 0x4b, 0x74};
enum { kInitStepsAt = 2, kInitEasedAt = 16, kInitTargetAt = 22, kInitGainAt = 26 };
/* step = flags & 1 ? (+0x70 += (+0x74 - +0x70) * +0x78) : +0x68; +0x6c += step */
static const short kAppClock[] = {0x48, 0x8b, 0x03, 0xf6, 0x40, 0x10, 0x01, 0x75, 0x07, 0xc5, 0xfa, 0x10, 0x40, 0x68, 0xeb,
                                  0x24, 0xc5, 0xfa, 0x10, 0x40, 0x70, 0xc5, 0xfa, 0x10, 0x48, 0x74, 0xc5, 0xf8, 0x2e, 0xc1,
                                  0x75, 0x02, 0x7b, 0x12, 0xc5, 0xf2, 0x5c, 0xc8, 0xc5, 0xf2, 0x59, 0x48, 0x78, 0xc5, 0xfa,
                                  0x58, 0xc1, 0xc5, 0xfa, 0x11, 0x40, 0x70, 0xc5, 0xfa, 0x58, 0x40, 0x6c, 0xc5, 0xfa, 0x11,
                                  0x40, 0x6c};
/* mov dword [rax+0x78], 0.1 */
static const short kAppGain[] = {0xc7, 0x40, 0x78, 0xcd, 0xcc, 0xcc, 0x3d};
enum { kGainImmediateAt = 3 };
/* mov rbx, rdi; call native_60; cmp al, 1; mov ecx, [rbx+0x7c]; mov eax, [rbx+0x10]; adc ecx, 0 (then inc ecx) */
static const short kAppCounter[] = {0x48, 0x89, 0xfb, 0xe8, ANY,  ANY,  ANY,  ANY,  0x3c, 0x01,
                                    0x8b, 0x4b, 0x7c, 0x8b, 0x43, 0x10, 0x83, 0xd1, 0x00};
/* mov al, [flag]; ret */
static const short kNative60[] = {0x8a, 0x05, ANY, ANY, ANY, ANY, 0xc3};
/* lea rax, app; mov rax, [rax]; ret */
static const short kAppGetter[] = {0x48, 0x8d, 0x05, ANY, ANY, ANY, ANY, 0x48, 0x8b, 0x00, 0xc3};
/* SYNC: argument 0 <= 0 is done, else frames = script_frames(); done = frames >= argument 0 (signed) */
static const short kScriptSync[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x31, 0xff, 0xe8, ANY,  ANY,  ANY,  ANY,  0x85,
                                    0xc0, 0x7e, 0x19, 0xe8, ANY,  ANY,  ANY,  ANY,  0x31, 0xff, 0x89, 0xc3, 0xe8, ANY,
                                    ANY,  ANY,  ANY,  0x89, 0xc1, 0x31, 0xc0, 0x39, 0xcb, 0x0f, 0x9d, 0xc0, 0xeb, 0x05,
                                    0xb8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x08, 0x5b, 0x5d, 0xc3};
enum { kSyncArgumentCall = 0x08, kSyncFramesCall = 0x11, kSyncSecondArgumentCall = 0x1a, kSyncCompareAt = 0x1f };
static const short kActionDone[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x89, 0xfb,
    0x41, 0x89, 0xd6, 0x41, 0x89, 0xf7, 0x48, 0x8b, 0x7b, 0x20, 0x48, 0x85, 0xff, 0x0f,
    0x84, 0xbc, 0x00, 0x00, 0x00, 0xe8, ANY, ANY, ANY, ANY, ANY, ANY, ANY, 0x11,
    0x48, 0x8b, 0x7b, 0x20, 0x44, 0x89, 0xfe, 0xe8, ANY, ANY, ANY, ANY, ANY, ANY,
    ANY, 0xeb, 0x03, 0x45, 0x31, 0xe4, 0x48, 0x8b, 0x7b, 0x20, 0x44, 0x89, 0xfe, 0xe8,
    ANY, ANY, ANY, ANY, ANY, ANY, ANY, 0xc9, 0xc5, 0xf8, 0x2e, 0xc1, 0x76, 0x38,
    0xc5, 0xfa, 0x10, 0x0d, ANY, ANY, ANY, ANY, 0xc5, 0xf2, 0x5e, 0xc0, 0xc5, 0xfa,
    0x5a, 0xc0, 0xc5, 0xfb, 0x59, 0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb, 0x58, 0x05,
    ANY, ANY, ANY, ANY, 0xc5, 0xfb, 0x2c, 0xc0, 0xc5, 0xea, 0x2a, 0xc0, 0xc5, 0xfa,
    0x5a, 0xc0, 0xc5, 0xfb, 0x59, 0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb, 0x5a, 0xc8,
    0x48, 0x8b, 0x83, 0xd8, 0x00, 0x00, 0x00, 0xc4, 0xa1, 0x72, 0x59, 0x04, 0xa0, 0xc5,
    0xfa, 0x5a, 0xc0, 0xc5, 0xfb, 0x59, 0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb, 0x58,
    0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb, 0x2c, 0xc0, 0xc5, 0xea, 0x2a, 0xc0, 0xc5,
    0xfa, 0x5a, 0xc0, 0xc5, 0xfb, 0x59, 0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb, 0x5a,
    0xc0, 0xc5, 0xfa, 0x59, 0x05, ANY, ANY, ANY, ANY, 0xe8, ANY, ANY, ANY, ANY,
    0xc5, 0xfa, 0x2c, 0xc8, 0xb0, 0x01, 0x44, 0x39, 0xf1, 0x7e, 0x02, 0x31, 0xc0, 0x5b,
    0x41, 0x5c, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3,
};
static const short kActionLength[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x41,
    0x89, 0xf6, 0x48, 0x8b, 0x7b, 0x20, 0x48, 0x85, 0xff, 0x74, 0x1a, 0xe8, ANY, ANY,
    ANY, ANY, ANY, ANY, ANY, 0x1a, 0x48, 0x8b, 0x7b, 0x20, 0x44, 0x89, 0xf6, 0xe8,
    ANY, ANY, ANY, ANY, ANY, ANY, ANY, 0xeb, 0x0c, 0xc5, 0xf8, 0x57, 0xc0, 0xe9,
    0x9f, 0x00, 0x00, 0x00, 0x45, 0x31, 0xff, 0x48, 0x8b, 0x7b, 0x20, 0x44, 0x89, 0xf6,
    0xe8, ANY, ANY, ANY, ANY, ANY, ANY, ANY, 0xc9, 0xc5, 0xf8, 0x2e, 0xc1, 0x76,
    0x38, 0xc5, 0xfa, 0x10, 0x0d, ANY, ANY, ANY, ANY, 0xc5, 0xf2, 0x5e, 0xc0, 0xc5,
    0xfa, 0x5a, 0xc0, 0xc5, 0xfb, 0x59, 0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb, 0x58,
    0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb, 0x2c, 0xc0, 0xc5, 0xea, 0x2a, 0xc0, 0xc5,
    0xfa, 0x5a, 0xc0, 0xc5, 0xfb, 0x59, 0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb, 0x5a,
    0xc8, 0x48, 0x8b, 0x83, 0xd8, 0x00, 0x00, 0x00, 0xc4, 0xa1, 0x72, 0x59, 0x04, 0xb8,
    0xc5, 0xfa, 0x5a, 0xc0, 0xc5, 0xfb, 0x59, 0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb,
    0x58, 0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb, 0x2c, 0xc0, 0xc5, 0xea, 0x2a, 0xc0,
    0xc5, 0xfa, 0x5a, 0xc0, 0xc5, 0xfb, 0x59, 0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfb,
    0x5a, 0xc0, 0xc5, 0xfa, 0x59, 0x05, ANY, ANY, ANY, ANY, 0xe8, ANY, ANY, ANY,
    ANY, 0xc5, 0xfa, 0x2c, 0xc0, 0xc5, 0xea, 0x2a, 0xc0, 0x48, 0x83, 0xc4, 0x08, 0x5b,
    0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3,
};
static const short kActionCounter[] = {
    0xc7, 0x87, 0x7c, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x89, 0xb7, 0x78, 0x01,
    0x00, 0x00, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0xff, 0x87, 0x7c, 0x01, 0x00, 0x00, 0xc3,
};
static const short kActionWindows[] = {
    0x8b, 0x8f, 0x8c, 0x01, 0x00, 0x00, 0xf6, 0xc5, 0x20, 0x74, 0x0b, 0x83, 0xbf, 0x7c,
    0x01, 0x00, 0x00, 0x03, 0xb0, 0x01, 0x7c, 0x42, 0xf6, 0xc5, 0x40, 0x74, 0x0b, 0x83,
    0xbf, 0x7c, 0x01, 0x00, 0x00, 0x07, 0xb0, 0x01, 0x7c, 0x32, 0x66, 0x85, 0xc9, 0x79,
    0x0b, 0x83, 0xbf, 0x7c, 0x01, 0x00, 0x00, 0x07, 0xb0, 0x01, 0x7c, 0x22, 0xf6, 0xc1,
    0x20, 0x74, 0x0b, 0x83, 0xbf, 0x7c, 0x01, 0x00, 0x00, 0x03, 0xb0, 0x01, 0x7c, 0x12,
    0xf6, 0xc1, 0x10, 0x74, 0x0b, 0x83, 0xbf, 0x7c, 0x01, 0x00, 0x00, 0x05, 0xb0, 0x01,
    0x7c, 0x02, 0x31, 0xc0, 0xc3,
};
static const short kCancelWindows[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x45, 0x31, 0xc0,
    0x49, 0x89, 0xcc, 0x49, 0x89, 0xd6, 0x49, 0x89, 0xf7, 0x48, 0x89, 0xfb, 0xe8, ANY,
    ANY, ANY, ANY, 0x8b, 0x8b, 0x8c, 0x01, 0x00, 0x00, 0xf6, 0xc1, 0x08, 0x75, 0x46,
    0xf6, 0xc5, 0x20, 0x74, 0x09, 0x83, 0xbb, 0x7c, 0x01, 0x00, 0x00, 0x02, 0x7f, 0x38,
    0xf6, 0xc5, 0x40, 0x74, 0x09, 0x83, 0xbb, 0x7c, 0x01, 0x00, 0x00, 0x06, 0x7f, 0x2a,
    0x66, 0x85, 0xc9, 0x79, 0x09, 0x83, 0xbb, 0x7c, 0x01, 0x00, 0x00, 0x06, 0x7f, 0x1c,
    0xf6, 0xc1, 0x20, 0x74, 0x09, 0x83, 0xbb, 0x7c, 0x01, 0x00, 0x00, 0x02, 0x7f, 0x0e,
    0xf6, 0xc1, 0x10, 0x74, 0x66, 0x83, 0xbb, 0x7c, 0x01, 0x00, 0x00, 0x05, 0x7c, 0x5d,
};
static const short kScrTime[] = {
    0x55, 0x48, 0x89, 0xe5, 0xe8, ANY, ANY, ANY, ANY, 0x83, 0xf8, 0x02, 0x75, 0x17,
    0xbf, 0x0b, 0x00, 0x00, 0x00, 0x31, 0xf6, 0x31, 0xd2, 0xb9, 0x02, 0x00, 0x00, 0x00,
    0xe8, ANY, ANY, ANY, ANY, 0x31, 0xc0, 0x5d, 0xc3, 0x83, 0xf8, 0x0b, 0x7c, 0x0a,
    0xe8, ANY, ANY, ANY, ANY, 0x83, 0xf8, 0xff, 0x74, 0x04, 0x31, 0xc0, 0x5d, 0xc3,
    0xb8, 0x01, 0x00, 0x00, 0x00, 0x5d, 0xc3,
};
static const short kGetTime[] = {
    0x55, 0x48, 0x89, 0xe5, 0xe8, ANY, ANY, ANY, ANY, 0x83, 0xf8, 0x02, 0x75, 0x17,
    0xbf, 0x0c, 0x00, 0x00, 0x00, 0x31, 0xf6, 0x31, 0xd2, 0xb9, 0x02, 0x00, 0x00, 0x00,
    0xe8, ANY, ANY, ANY, ANY, 0x31, 0xc0, 0x5d, 0xc3, 0x83, 0xf8, 0x0b, 0x7c, 0x0a,
    0xe8, ANY, ANY, ANY, ANY, 0x83, 0xf8, 0xff, 0x74, 0x04, 0x31, 0xc0, 0x5d, 0xc3,
    0xb8, 0x01, 0x00, 0x00, 0x00, 0x5d, 0xc3,
};
static const short kIfTimeStart[] = {
    0xe8, ANY, ANY, ANY, ANY, 0x83, 0xf8, 0x02, 0x75, 0x28, 0x48, 0xb8, 0x0a, 0x00,
    0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x75, 0xe0, 0xbf, 0x0e, 0x00, 0x00,
    0x00, 0xba, 0x0c, 0x00, 0x00, 0x00, 0xb9, 0x02, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45,
    0xe0, 0xe8, ANY, ANY, ANY, ANY, 0xeb, 0x0f, 0x83, 0xf8, 0x0b, 0x7c, 0x0a, 0xe8,
    ANY, ANY, ANY, ANY, 0x83, 0xf8, 0xff, 0x74, 0x12,
};
static const short kEventFade[] = {
    0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x8d, 0x1d, ANY, ANY, ANY, ANY, 0xff,
    0x03, 0xe8, ANY, ANY, ANY, ANY, 0x83, 0xf8, 0x0d, 0x75, 0x1a, 0xe8, ANY, ANY,
    ANY, ANY, 0x31, 0xc9, 0x84, 0xc0, 0x48, 0x8d, 0x05, ANY, ANY, ANY, ANY, 0x0f,
    0x94, 0xc1, 0xc5, 0xfa, 0x10, 0x04, 0x88, 0xeb, 0x08, 0xc5, 0xfa, 0x10, 0x05, ANY,
    ANY, ANY, ANY, 0xc5, 0xf2, 0x2a, 0x0b, 0xc5, 0xf2, 0x5e, 0xc0, 0xc5, 0xfa, 0x10,
    0x0d, ANY, ANY, ANY, ANY,
};
static const short kFrameSpin[] = {
    0xe8, ANY, ANY, ANY, ANY, 0xf6, 0x40, 0x11, 0x04, 0xc5, 0xd8, 0x57, 0xe4, 0x75,
    0x33, 0xe8, ANY, ANY, ANY, ANY, 0x31, 0xc9, 0x84, 0xc0, 0x0f, 0x94, 0xc0, 0x41,
    0x80, 0xbf, 0xeb, 0x2c, 0x00, 0x00, 0x00, 0x74, 0x06, 0xc5, 0xd8, 0x57, 0xe4, 0xeb,
    0x17, 0xc4, 0xc1, 0x7a, 0x10, 0x87, 0xf0, 0x2c, 0x00, 0x00, 0x88, 0xc1, 0x48, 0x8d,
    0x05, ANY, ANY, ANY, ANY, 0xc5, 0xfa, 0x59, 0x24, 0x88, 0xc4, 0xc1, 0x5a, 0x58,
    0x97, 0xb8, 0x2c, 0x00,
};
/* ecx = +0x3c + 1; ... +0x3c = ecx; cmp ecx, +0x40; jl (still running) */
static const short kEventCounter[] = {
    0x41, 0x8b, 0x4c, 0x24, 0x3c, 0x41, 0x8b, 0x44, 0x24, 0x38, 0xff, 0xc1, 0x41, 0x89, 0x84, 0x24, 0x88, 0x00, 0x00,
    0x00, 0xc4, 0xc1, 0x7a, 0x11, 0x8c, 0x24, 0xc0, 0x00, 0x00, 0x00, 0xc4, 0xc1, 0x7a, 0x11, 0x84, 0x24, 0xc4, 0x00,
    0x00, 0x00, 0x41, 0x89, 0x84, 0x24, 0xc8, 0x00, 0x00, 0x00, 0x41, 0x89, 0x4c, 0x24, 0x3c, 0x41, 0x3b, 0x4c, 0x24,
    0x40, 0x0f, 0x8c, ANY, ANY, ANY, ANY,
};
/* call native_60; test al, al; je +5; shl dword [r12+0x40], 1 */
static const short kEventDoubling[] = {0xe8, ANY, ANY, ANY, ANY, 0x84, 0xc0, 0x74, 0x05, 0x41, 0xd1, 0x64, 0x24, 0x40};
/* xmm0 = (float)[r14+0x3c]; call native_60; ...; lea rax, table; sete cl */
static const short kEventSway[] = {
    0xc4, 0xc1, 0x62, 0x2a, 0x46, 0x3c, 0xc5, 0xfa, 0x11, 0x85, 0x6c, 0xfd, 0xff, 0xff, 0xe8, ANY, ANY, ANY, ANY, 0x31,
    0xc9, 0x84, 0xc0, 0xc5, 0xfa, 0x10, 0x85, 0x6c, 0xfd, 0xff, 0xff, 0x48, 0x8d, 0x05, ANY, ANY, ANY, ANY, 0x0f, 0x94,
    0xc1,
};
/* The character update's action loop: busy flag, ebx = +0x240, run the step ebx times, then the exit routine. */
static const short kActionLoop[] = {
    0xe8, ANY, ANY, ANY, ANY, 0x48, 0x8d, 0x75, 0xcf, 0x4c, 0x89, 0xf7, 0x88, 0x45, 0xcf, 0xe8,
    ANY, ANY, ANY, ANY, 0x41, 0x8b, 0x9e, 0x40, 0x02, 0x00, 0x00, 0x85, 0xdb, 0x7e, 0x1d, 0x4c,
    0x8d, 0x7d, 0xcf, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4c, 0x89, 0xf7,
    0x4c, 0x89, 0xfe, 0xe8, ANY, ANY, ANY, ANY, 0xff, 0xcb, 0x75, 0xf1, 0x4c, 0x89, 0xf7, 0xe8,
    ANY, ANY, ANY, ANY, 0x41, 0x83, 0xbe, 0xf0, 0x06, 0x00, 0x00, 0x00, 0x78, 0x04, 0xc6, 0x45,
    0xcf, 0x01,
};
enum { kLoopAt = 0x14, kLoopLength = 14, kLoopBody = 0x2d, kLoopExit = 0x3c };
/* mov rax, [current script]; mov eax, [rax+0x214]; ret */
static const short kScriptFrames[] = {0x48, 0x8b, 0x05, ANY, ANY, ANY, ANY, 0x8b, 0x80, 0x14, 0x02, 0x00, 0x00, 0xc3};

static const short kInputRepeat[] = {0x8b, 0x83, 0x28, 0x89, 0x00, 0x00, 0x8b, 0x8b, 0x2c, 0x89, 0x00, 0x00,
                                     0x41, 0x39, 0xc7, 0x75, 0x13, 0xff, 0xc1, 0x83, 0xf9, 0x03, 0x89, 0x8b,
                                     0x2c, 0x89, 0x00, 0x00, 0x72, 0x31, 0x44, 0x89, 0x7d, 0xb4};
enum { kInputRepeatImmediate = 0x15 };

static const CfbLocator kLocators[] = {
    {"timing: app step", kAppStepInit, COUNT(kAppStepInit)},
    {"timing: app clock", kAppClock, COUNT(kAppClock)},
    {"timing: app 60 Hz counter", kAppCounter, COUNT(kAppCounter)},
    {"timing: script SYNC", kScriptSync, COUNT(kScriptSync)},
    {"timing: script frame count", kScriptFrames, COUNT(kScriptFrames)},
    {"timing: action completion", kActionDone, COUNT(kActionDone)},
    {"timing: action motion length", kActionLength, COUNT(kActionLength)},
    {"timing: action counter", kActionCounter, COUNT(kActionCounter)},
    {"timing: action windows", kActionWindows, COUNT(kActionWindows)},
    {"timing: action cancel windows", kCancelWindows, COUNT(kCancelWindows)},
    {"timing: script SCR_TIME", kScrTime, COUNT(kScrTime)},
    {"timing: script GET_TIME", kGetTime, COUNT(kGetTime)},
    {"timing: script IFTIME_START", kIfTimeStart, COUNT(kIfTimeStart)},
    {"timing: event overlay fade", kEventFade, COUNT(kEventFade)},
    {"timing: per-frame spin step", kFrameSpin, COUNT(kFrameSpin)},
    {"timing: event frame counter", kEventCounter, COUNT(kEventCounter)},
    {"timing: event sway phase", kEventSway, COUNT(kEventSway)},
    {"timing: character action loop", kActionLoop, COUNT(kActionLoop)},
};
enum {
    kLocStep, kLocClock, kLocCounter, kLocSync, kLocFrames, kLocActionDone, kLocActionLength, kLocActionCounter,
    kLocActionWindows, kLocCancelWindows, kLocScrTime, kLocGetTime, kLocIfTime, kLocEventFade, kLocFrameSpin,
    kLocEventCounter, kLocEventSway, kLocActionLoop,
};

const CfbLocator *cfb_timing_locators(size_t *count) {
    *count = COUNT(kLocators);
    return kLocators;
}

static const struct {
    unsigned bit;
    const char *name;
} kGroups[] = {{CFB_TIMING_STEP, "step"},
               {CFB_TIMING_EASING, "easing"},
               {CFB_TIMING_COUNTER, "counter"},
               {CFB_TIMING_SCRIPT_WAITS, "script-waits"},
               {CFB_TIMING_PLAYER_ACTIONS, "player-actions"},
               {CFB_TIMING_SCRIPT_TIMERS, "script-timers"},
               {CFB_TIMING_NATIVE_60, "native-60"},
               {CFB_TIMING_EVENT_FRAMES, "event-frames"},
               {CFB_TIMING_PLAYER_TICKS, "player-ticks"},
               {CFB_TIMING_INPUT_REPEAT, "input-repeat"},
               {CFB_TIMING_PUZZLE_FRAMES, "puzzle-frames"},
               {CFB_TIMING_MENU_INPUT, "menu-input"},
               {CFB_TIMING_TWEENS, "tweens"},
               {CFB_TIMING_UI_FRAMES, "ui-frames"}};

const char *cfb_timing_groups_text(unsigned groups, char *out, size_t size) {
    if (!out || !size) return "";
    out[0] = 0;
    size_t at = 0;
    for (size_t i = 0; i < COUNT(kGroups); ++i) {
        if (!(groups & kGroups[i].bit)) continue;
        const int n = snprintf(out + at, size - at, "%s%s", at ? "+" : "", kGroups[i].name);
        if (n < 0 || (size_t)n >= size - at) break;
        at += (size_t)n;
    }
    if (!at) snprintf(out, size, "none");
    return out;
}

int cfb_timing_groups_parse(const char *text, unsigned *groups) {
    if (!text || !groups) return 0;
    unsigned parsed = 0;
    if (!strcmp(text, "default") || !strcmp(text, "all") || !strcmp(text, "none")) {
        *groups = text[0] == 'n' ? 0 : CFB_TIMING_DEFAULT;
        return 1;
    }
    for (const char *at = text; *at;) {
        const size_t length = strcspn(at, "+,");
        size_t i = 0;
        while (i < COUNT(kGroups) && (strlen(kGroups[i].name) != length || strncmp(at, kGroups[i].name, length))) ++i;
        if (i == COUNT(kGroups)) return 0;
        parsed |= kGroups[i].bit;
        at += length;
        if (*at) ++at;
    }
    if (!parsed) return 0;
    *groups = parsed;
    return 1;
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

static int is_float(const uint8_t *image, uint64_t size, uint64_t at, float value) {
    float found;
    if (at > size || size - at < 4) return 0;
    memcpy(&found, image + at, 4);
    return found == value;
}

int cfb_timing_rate_supported(int engine_hz) {
    return engine_hz >= CFB_TIMING_MIN_HZ && engine_hz <= CFB_TIMING_MAX_HZ;
}

uint32_t cfb_timing_frames_ge(int engine_hz, uint32_t n) {
    if (!cfb_timing_rate_supported(engine_hz)) return 0;
    return (uint32_t)(((uint64_t)n * (uint64_t)engine_hz + CFB_TIMING_HZ - 1) / CFB_TIMING_HZ);
}

uint32_t cfb_timing_frames_gt(int engine_hz, uint32_t n) {
    if (!cfb_timing_rate_supported(engine_hz)) return 0;
    return cfb_timing_frames_ge(engine_hz, n + 1) - 1;
}

/* engine_hz / 30 when whole, else 0. */
static int whole_ratio(int engine_hz) {
    return engine_hz % CFB_TIMING_HZ ? 0 : engine_hz / CFB_TIMING_HZ;
}

static void put_float(uint8_t *at, float value) { memcpy(at, &value, 4); }

enum { kConstFade = 0, kConstSpin = 8, kConstSway = 16 };
/* The Autoplay panel slides 32 units a frame between 0 and -400; the saving icon pulses by 2 pi / 110 a frame. */
static const double kSlideStep = 32.0, kSlideFar = -400.0, kSavingTurn = 6.283185307179586;

/* Two equal entries each, so the game's own flag select reads the same factor. */
void cfb_timing_build_constants(uint8_t out[CFB_TIMING_CONSTANT_BYTES], int engine_hz) {
    memset(out, 0, CFB_TIMING_CONSTANT_BYTES);
    if (!cfb_timing_rate_supported(engine_hz)) return;
    const double hz = engine_hz;
    for (int i = 0; i < 2; ++i) {
        put_float(out + kConstFade + 4 * i, (float)(20.0 * hz / CFB_TIMING_HZ));
        put_float(out + kConstSpin + 4 * i, (float)(1.0 / hz));
        put_float(out + kConstSway + 4 * i, (float)(0.9 * CFB_TIMING_HZ / hz));
    }
}

/* cmp dword [reg+0x17c], imm8 (+ a REX.B for r13), then its jcc, short or near. */
static int is_action_compare(const uint8_t *image, uint64_t size, const CfbActionCompare *c) {
    static const uint8_t field[4] = {0x7c, 0x01, 0x00, 0x00};
    const uint64_t at = c->at;
    if (at > size || size - at < 16u) return 0;
    const uint8_t *p = image + at;
    const int rex = c->length == 8;
    if ((rex && p[0] != 0x41) || p[rex] != 0x83 || memcmp(p + rex + 2, field, 4) || p[c->length - 1] != c->threshold)
        return 0;
    const uint8_t modrm = p[rex + 1];
    if (modrm != 0xbb && modrm != 0xbf && !(rex && modrm == 0xbd)) return 0;
    const uint8_t *branch = p + c->branch_at;
    if (c->branch_at == 9 && (p[7] != 0xb0 || p[8] != 0x01)) return 0; /* mov al, 1 leaves the flags */
    return branch[0] == 0x70 + c->condition || (branch[0] == 0x0f && branch[1] == 0x80 + c->condition);
}

static int verify_actions(const uint8_t *image, uint64_t size, const CfbTimingSites *s, char *error,
                          size_t error_size) {
    if (!unique_at(image, size, s->action_done, &kLocators[kLocActionDone]) ||
        !is_float(image, size, cfb_rel32_target(image, size, (uint64_t)s->action_done + kActionDoneScale, kScaleLength), 30.0f))
        return fail(error, error_size, kLocators[kLocActionDone].name);
    if (!unique_at(image, size, s->action_length, &kLocators[kLocActionLength]) ||
        !is_float(image, size, cfb_rel32_target(image, size, (uint64_t)s->action_length + kActionLengthScale, kScaleLength), 30.0f))
        return fail(error, error_size, kLocators[kLocActionLength].name);
    if (!unique_at(image, size, s->action_counter, &kLocators[kLocActionCounter]))
        return fail(error, error_size, kLocators[kLocActionCounter].name);
    if (!unique_at(image, size, s->action_windows, &kLocators[kLocActionWindows]))
        return fail(error, error_size, kLocators[kLocActionWindows].name);
    if (!unique_at(image, size, s->cancel_windows, &kLocators[kLocCancelWindows]))
        return fail(error, error_size, kLocators[kLocCancelWindows].name);
    if (!is_float(image, size, s->sixty, 60.0f) || s->sixty >= s->framework)
        return fail(error, error_size, "timing: 60.0 constant");
    for (size_t i = 0; i < COUNT(kActionCompares); ++i)
        if (!is_action_compare(image, size, &kActionCompares[i]))
            return fail(error, error_size, "timing: action counter comparisons");
    return 1;
}

static int verify_script_timers(const uint8_t *image, uint64_t size, const CfbTimingSites *s, char *error,
                                size_t error_size) {
    const uint32_t *commands[3] = {&s->scr_time, &s->get_time, &s->iftime_start};
    for (int i = 0; i < 3; ++i) {
        const CfbLocator *locator = &kLocators[kLocScrTime + i];
        const uint64_t frames = cfb_rel32_target(image, size, (uint64_t)*commands[i] + (i == 2 ? 0 : 4), 5);
        if (!unique_at(image, size, *commands[i], locator) || frames != s->script_frames)
            return fail(error, error_size, locator->name);
    }
    return 1;
}

/* Both sites read the native-60 flag, which nothing in the game sets, through its getter and select with sete. */
static int verify_native_60(const uint8_t *image, uint64_t size, const CfbTimingSites *s, char *error,
                            size_t error_size) {
    static const uint8_t sete_cl[3] = {0x0f, 0x94, 0xc1}, sete_al[3] = {0x0f, 0x94, 0xc0};
    const uint64_t fade = s->event_fade, spin = s->frame_spin;
    if (!unique_at(image, size, fade, &kLocators[kLocEventFade]) ||
        cfb_rel32_target(image, size, fade + kFadeFlagCall, 5) != s->native_60 ||
        memcmp(image + fade + kFadeSelect, sete_cl, 3) || !is_float(image, size, s->forty, 40.0f) ||
        !is_float(image, size, s->forty + 4, 20.0f) ||
        cfb_rel32_target(image, size, fade + kFadeSelect - 7, 7) != s->forty ||
        !is_float(image, size, cfb_rel32_target(image, size, fade + kFadeDivisor, 8), 20.0f))
        return fail(error, error_size, kLocators[kLocEventFade].name);
    if (!unique_at(image, size, spin, &kLocators[kLocFrameSpin]) ||
        cfb_rel32_target(image, size, spin + kSpinFlagCall, 5) != s->native_60 ||
        memcmp(image + spin + kSpinSelect, sete_al, 3) ||
        !is_float(image, size, cfb_rel32_target(image, size, spin + 0x36, 7), 1.0f / 60.0f) ||
        !is_float(image, size, cfb_rel32_target(image, size, spin + 0x36, 7) + 4, 1.0f / 30.0f))
        return fail(error, error_size, kLocators[kLocFrameSpin].name);
    return 1;
}

/* Every write of the event duration is followed by its native-60 doubling; the sway reads the same frame counter. */
static int verify_event_frames(const uint8_t *image, uint64_t size, const CfbTimingSites *s, char *error,
                               size_t error_size) {
    if (!unique_at(image, size, s->event_counter, &kLocators[kLocEventCounter]))
        return fail(error, error_size, kLocators[kLocEventCounter].name);
    uint64_t first = 0;
    if (cfb_pattern_count(image, size, kEventDoubling, COUNT(kEventDoubling), COUNT(s->event_doublings) + 1, &first) !=
        COUNT(s->event_doublings))
        return fail(error, error_size, "timing: event duration doublings");
    for (size_t i = 0; i < COUNT(s->event_doublings); ++i)
        if (!cfb_pattern_at(image, size, s->event_doublings[i], kEventDoubling, COUNT(kEventDoubling)) ||
            cfb_rel32_target(image, size, s->event_doublings[i], 5) != s->native_60)
            return fail(error, error_size, "timing: event duration doublings");
    const uint64_t sway = s->event_sway, table = cfb_rel32_target(image, size, sway + kSwayTable, 7);
    if (!unique_at(image, size, sway, &kLocators[kLocEventSway]) ||
        cfb_rel32_target(image, size, sway + kSwayFlagCall, 5) != s->native_60 || !is_float(image, size, table, 0.45f) ||
        !is_float(image, size, table + 4, 0.9f))
        return fail(error, error_size, kLocators[kLocEventSway].name);
    return 1;
}

static int verify_action_loop(const uint8_t *image, uint64_t size, const CfbTimingSites *s, char *error,
                              size_t error_size) {
    const uint64_t loop = s->action_loop;
    if (!unique_at(image, size, loop, &kLocators[kLocActionLoop]) ||
        cfb_rel32_target(image, size, loop + kLoopBody + 6, 5) != 0x19e9c0)
        return fail(error, error_size, kLocators[kLocActionLoop].name);
    return 1;
}

static int verify_frame_key(const uint8_t *image, uint64_t size, const CfbTimingSites *s) {
    static const short framework[] = {0x4c, 0x8d, 0x35, ANY, ANY, ANY, ANY};
    static const short yield[] = {0x41, 0xff, 0x46, 0x0c, 0x41, 0x80, 0x0e, 0x10, 0xe8, ANY, ANY, ANY, ANY,
                                  0x41, 0x8b, 0x06, 0x4d, 0x89, 0xfd, 0x89, 0xc1, 0x83, 0xe1, 0xef,
                                  0xa8, 0x02, 0x41, 0x89, 0x0e};
    return cfb_pattern_at(image, size, 0x41482a, framework, COUNT(framework)) &&
           cfb_rel32_target(image, size, 0x41482a, 7) == s->framework &&
           cfb_pattern_at(image, size, 0x414b6f, yield, COUNT(yield)) &&
           cfb_rel32_target(image, size, 0x414b77, 5) == 0x4315f0;
}

static int verify_idle_state(const uint8_t *image, uint64_t size) {
    static const short queue[] = {0x49,0x8b,0x86,0xd8,0x88,0,0,0x48,0x8b,0x58,8,0x48,0x85,0xdb,0x74,0x3c};
    static const short state[] = {0x41,0x8b,0x85,0x8c,1,0,0,0xa9,0,0,0,8};
    static const short flags[] = {0x41,0x8b,0x8d,0x90,1,0,0,0xf6,0xc5,0x40};
    static const short manager[] = {0x4c,0x8d,0x25,ANY,ANY,ANY,ANY};
    static const short stage[] = {0x48,0x8b,0x80,0x68,6,0,0,0x83,0x78,0x18,4};
    return cfb_pattern_at(image,size,0x19e9db,manager,COUNT(manager)) &&
           cfb_rel32_target(image,size,0x19e9db,7) == 0xb5dcf0 &&
           cfb_pattern_at(image,size,0x19e97b,stage,COUNT(stage)) &&
           cfb_pattern_at(image,size,0x1993cb,queue,COUNT(queue)) &&
           cfb_pattern_at(image,size,0x19ea19,state,COUNT(state)) &&
           cfb_pattern_at(image,size,0x19ea36,flags,COUNT(flags));
}

static int verify(const uint8_t *image, uint64_t size, const CfbTimingSites *s, char *error, size_t error_size) {
    if (!unique_at(image, size, s->app_step_init, &kLocators[kLocStep])) return fail(error, error_size, kLocators[kLocStep].name);
    if (!unique_at(image, size, s->app_clock, &kLocators[kLocClock])) return fail(error, error_size, kLocators[kLocClock].name);
    /* Every write of the 0.1 gain in the game is one of the resets, so none is left at the 30 Hz value. */
    uint64_t first = 0;
    if (cfb_pattern_count(image, size, kAppGain, COUNT(kAppGain), COUNT(s->app_gains) + 1, &first) != COUNT(s->app_gains))
        return fail(error, error_size, "timing: slow-motion gain writes");
    for (size_t i = 0; i < COUNT(s->app_gains); ++i)
        if (!cfb_pattern_at(image, size, s->app_gains[i], kAppGain, COUNT(kAppGain)))
            return fail(error, error_size, "timing: slow-motion gain writes");
    const uint64_t counter = (uint64_t)s->app_counter - kAppCounterCallAt;
    if (!unique_at(image, size, counter, &kLocators[kLocCounter]) ||
        cfb_rel32_target(image, size, s->app_counter, 5) != s->native_60 ||
        !cfb_pattern_at(image, size, s->native_60, kNative60, COUNT(kNative60)) ||
        cfb_rel32_target(image, size, s->native_60, 6) != kNative60Flag)
        return fail(error, error_size, kLocators[kLocCounter].name);
    if (!cfb_pattern_at(image, size, s->app_getter, kAppGetter, COUNT(kAppGetter)) ||
        cfb_rel32_target(image, size, s->app_getter, 7) != s->app_singleton)
        return fail(error, error_size, "timing: app getter");
    const uint64_t sync = s->script_sync;
    const uint64_t argument = cfb_rel32_target(image, size, sync + kSyncArgumentCall, 5);
    if (!unique_at(image, size, sync, &kLocators[kLocSync]) || !argument ||
        cfb_rel32_target(image, size, sync + kSyncSecondArgumentCall, 5) != argument ||
        cfb_rel32_target(image, size, sync + kSyncFramesCall, 5) != s->script_frames)
        return fail(error, error_size, kLocators[kLocSync].name);
    if (!unique_at(image, size, s->script_frames, &kLocators[kLocFrames]) ||
        cfb_rel32_target(image, size, s->script_frames, 7) != s->script_context)
        return fail(error, error_size, kLocators[kLocFrames].name);
    return verify_actions(image, size, s, error, error_size) && verify_script_timers(image, size, s, error, error_size) &&
           verify_native_60(image, size, s, error, error_size) && verify_event_frames(image, size, s, error, error_size) &&
           verify_action_loop(image, size, s, error, error_size);
}

static const uint8_t kThirtieth[4] = {0x89, 0x88, 0x08, 0x3d};
static const uint8_t kGain30[4] = {0xcd, 0xcc, 0xcc, 0x3d};

static int add_step(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, int hz, char *error,
                    size_t error_size) {
    const uint64_t init = s->app_step_init;
    uint8_t step[4], steps[8];
    put_float(step, (float)(1.0 / hz));
    memcpy(steps, step, 4);
    memcpy(steps + 4, step, 4);
    return cfb_patch_add(set, "timing: app step", init + kInitStepsAt, image + init + kInitStepsAt, steps, 8, error,
                         error_size) &&
           cfb_patch_add(set, "timing: app eased step", init + kInitEasedAt, kThirtieth, step, 4, error, error_size) &&
           cfb_patch_add(set, "timing: app target step", init + kInitTargetAt, kThirtieth, step, 4, error, error_size);
}

/* An exponential gain of 0.1 per 30 Hz frame is 1 - 0.9^(30 / hz) per engine frame. */
static int add_easing(CfbPatchSet *set, const CfbTimingSites *s, int hz, char *error, size_t error_size) {
    uint8_t gain[4];
    put_float(gain, (float)(1.0 - (hz == 60 ? sqrt(0.9) : pow(0.9, (double)CFB_TIMING_HZ / hz))));
    if (!cfb_patch_add(set, "timing: slow-motion gain", (uint64_t)s->app_step_init + kInitGainAt, kGain30, gain, 4,
                       error, error_size))
        return 0;
    for (size_t i = 0; i < COUNT(s->app_gains); ++i)
        if (!cfb_patch_add(set, "timing: slow-motion gain reset", (uint64_t)s->app_gains[i] + kGainImmediateAt, kGain30,
                           gain, 4, error, error_size))
            return 0;
    return 1;
}

static void put_jump(uint8_t *at, uint64_t target);
enum { kCounterSpan = 16 };

static int add_counter(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, int hz, uint64_t thunk,
                       char *error, size_t error_size) {
    if (hz == 60) {
        /* mov al, 1; nop: the counter takes the game's own 60 FPS increment. */
        static const uint8_t native_60[5] = {0xb0, 0x01, 0x0f, 0x1f, 0x00};
        return cfb_patch_add(set, "timing: play counter", s->app_counter, image + s->app_counter, native_60, 5, error,
                             error_size);
    }
    if (!thunk) return fail(error, error_size, "timing: the play counter has no thunk");
    uint8_t jump[kCounterSpan];
    put_jump(jump, thunk + CFB_TIMING_COUNTER_THUNK_OFFSET);
    jump[14] = 0x66;
    jump[15] = 0x90;
    return cfb_patch_add(set, "timing: play counter", s->app_counter, image + s->app_counter, jump, kCounterSpan, error,
                         error_size);
}

enum { kSyncCallsAt = 0x11, kSyncEpilogue = 0x2f };

/* cmp ebx, eax; sbb eax, eax; inc eax after a flag-free scale of the argument: done = frames >= R * argument. The
 * argument is known to be positive here and the frame count never negative, so the unsigned compare matches the
 * original signed one. Other ratios go through the thunk. */
static int add_script_waits(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, int hz, uint64_t thunk,
                            char *error, size_t error_size) {
    static const uint8_t scales[9][3] = {[2] = {0x01, 0xc0, 0x90}, [3] = {0x8d, 0x04, 0x40}, [4] = {0xc1, 0xe0, 0x02},
                                         [5] = {0x8d, 0x04, 0x80}, [8] = {0xc1, 0xe0, 0x03}};
    const int ratio = whole_ratio(hz);
    const uint64_t at = (uint64_t)s->script_sync + kSyncCompareAt;
    if (ratio && ratio < 9 && scales[ratio][0]) {
        uint8_t code[9] = {0, 0, 0, 0x39, 0xc3, 0x19, 0xc0, 0xff, 0xc0};
        if (ratio == 2) {
            static const uint8_t doubled[9] = {0x01, 0xc0, 0x39, 0xc3, 0x19, 0xc0, 0xff, 0xc0, 0x90};
            memcpy(code, doubled, 9);
        } else {
            memcpy(code, scales[ratio], 3);
        }
        return cfb_patch_add(set, "timing: script SYNC", at, image + at, code, 9, error, error_size);
    }
    if (!thunk) return fail(error, error_size, "timing: SYNC has no thunk");
    const uint64_t calls = (uint64_t)s->script_sync + kSyncCallsAt;
    uint8_t jump[14];
    put_jump(jump, thunk + CFB_TIMING_SYNC_THUNK_OFFSET);
    return cfb_patch_add(set, "timing: script SYNC", calls, image + calls, jump, 14, error, error_size);
}

static void put_rel32(uint8_t *bytes, uint64_t end, uint64_t target) {
    const int32_t displacement = (int32_t)((int64_t)target - (int64_t)end);
    memcpy(bytes, &displacement, 4);
}

/* A counter that now advances 60 times a second keeps each authored threshold in time: c30 < N is c60 < 2N, and
 * c30 > N is c60 > 2N + 1. An equality fires at the one 60 Hz frame 2N, so its event still happens once. */
static uint8_t sixty_hz_threshold(uint8_t threshold, uint8_t condition) {
    return (uint8_t)(condition == 0xf || condition == 0xe ? 2 * threshold + 1 : 2 * threshold);
}

static int add_scale(CfbPatchSet *set, const char *what, const uint8_t *image, uint64_t instruction, uint64_t target,
                     char *error, size_t error_size) {
    uint8_t displacement[4];
    put_rel32(displacement, instruction + kScaleLength, target);
    return cfb_patch_add(set, what, instruction + 4, image + instruction + 4, displacement, 4, error, error_size);
}

/* lea rax, [rip + table]: a 7-byte instruction whose displacement now reaches `target`. */
static int add_table(CfbPatchSet *set, const char *what, const uint8_t *image, uint64_t lea, uint64_t target,
                     char *error, size_t error_size) {
    uint8_t displacement[4];
    put_rel32(displacement, lea + 7, target);
    return cfb_patch_add(set, what, lea + 3, image + lea + 3, displacement, 4, error, error_size);
}

static int add_player_actions(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, char *error,
                              size_t error_size) {
    if (!add_scale(set, "60 Hz action completion", image, (uint64_t)s->action_done + kActionDoneScale, s->sixty, error,
                   error_size) ||
        !add_scale(set, "60 Hz action motion length", image, (uint64_t)s->action_length + kActionLengthScale, s->sixty,
                   error, error_size))
        return 0;
    for (size_t i = 0; i < COUNT(kActionCompares); ++i) {
        const CfbActionCompare *c = &kActionCompares[i];
        const uint8_t threshold = sixty_hz_threshold(c->threshold, c->condition);
        const uint64_t at = (uint64_t)c->at + c->length - 1;
        if (!cfb_patch_add(set, "60 Hz action window", at, image + at, &threshold, 1, error, error_size)) return 0;
    }
    return 1;
}

/* An equality or a `<` against a signed byte: the frame that reaches the same elapsed time. */
static int add_frame_check(CfbPatchSet *set, const char *what, const uint8_t *image, uint64_t cmp, int hz, char *error,
                           size_t error_size) {
    const uint32_t frames = cfb_timing_frames_ge(hz, image[cmp + 2]);
    if (frames > 127) return fail(error, error_size, "timing: a script frame check exceeds a signed byte");
    const uint8_t threshold = (uint8_t)frames;
    return cfb_patch_add(set, what, cmp + 2, image + cmp + 2, &threshold, 1, error, error_size);
}

static int add_script_timers(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, int hz, char *error,
                             size_t error_size) {
    return add_frame_check(set, "timing: SCR_TIME", image, (uint64_t)s->scr_time + kScriptFrameCheck, hz, error,
                           error_size) &&
           add_frame_check(set, "timing: SCR_TIME wait", image, (uint64_t)s->scr_time + kScriptWaitCheck, hz, error,
                           error_size) &&
           add_frame_check(set, "timing: GET_TIME", image, (uint64_t)s->get_time + kScriptFrameCheck, hz, error,
                           error_size) &&
           add_frame_check(set, "timing: GET_TIME wait", image, (uint64_t)s->get_time + kScriptWaitCheck, hz, error,
                           error_size) &&
           add_frame_check(set, "timing: IFTIME_START", image, (uint64_t)s->iftime_start + kIfTimeFrameCheck, hz, error,
                           error_size) &&
           add_frame_check(set, "timing: IFTIME_START wait", image, (uint64_t)s->iftime_start + kIfTimeWaitCheck, hz,
                           error, error_size);
}

/* At 60 Hz setne picks the table's native-60 entry while the flag stays clear and the fade's other divisor takes the
 * same 40. At other rates both table reads and the divisor read the rate's own factors. */
static int add_native_60(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, int hz, uint64_t constants,
                         char *error, size_t error_size) {
    static const uint8_t setne_cl[3] = {0x0f, 0x95, 0xc1}, setne_al[3] = {0x0f, 0x95, 0xc0};
    const uint64_t fade = s->event_fade, spin = s->frame_spin;
    if (hz == 60)
        return cfb_patch_add(set, "timing: event fade (native)", fade + kFadeSelect, image + fade + kFadeSelect,
                             setne_cl, 3, error, error_size) &&
               add_scale(set, "timing: event fade", image, fade + kFadeDivisor, s->forty, error, error_size) &&
               cfb_patch_add(set, "timing: spin step (native)", spin + kSpinSelect, image + spin + kSpinSelect,
                             setne_al, 3, error, error_size);
    if (!constants) return fail(error, error_size, "timing: no rate constants for the per-frame steps");
    return add_table(set, "timing: event fade table", image, fade + kFadeSelect - 7, constants + kConstFade, error,
                     error_size) &&
           add_scale(set, "timing: event fade", image, fade + kFadeDivisor, constants + kConstFade, error, error_size) &&
           add_table(set, "timing: spin step table", image, spin + 0x36, constants + kConstSpin, error, error_size);
}

static void put_jump(uint8_t *at, uint64_t target) {
    static const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0}; /* jmp [rip]; the address follows */
    memcpy(at, jump, 6);
    memcpy(at + 6, &target, 8);
}

enum { kPbdSite = 0x2bf889, kPbdCall = 0x2bf898, kPbdWait = 0x2bf4c1 };
static const uint8_t kPbdArgs[] = {0x0f,0xbf,0xb5,0x7c,0xff,0xff,0xff,0x31,0xc9,0x45,0x31,0xc0,0x4c,0x89,0xff};
static CFB_GUEST_ABI int hold_puzzle_command(void);
static CFB_GUEST_ABI int short_puzzle_release(const uint8_t *actor, uint32_t count);

static int verify_pbd(const uint8_t *image, uint64_t size) {
    static const short queue[] = {0xf6,0x40,0x39,0x20,0x75,0x1c,0x80,0x78,0x48,0,0x78,0x16,
        0x49,0x8b,0x47,0x68,0x48,0x8b,0x88,0xd8,0x88,0,0,0x48,0x83,0x79,8,0};
    static const short wait[] = {0xe8,ANY,ANY,ANY,ANY,0xb3,1,0x49,0x8b,0x45,0};
    static const short call[] = {0xe8,ANY,ANY,ANY,ANY,0x84,0xc0,0x74,0x2f};
    static const short dispatch_flags[] = {0x84,0xdb,0x74,0x1a,0x41,0x8b,4,0x24,0x89,0xc1,
                                          0x81,0xe1,0,8,0,0,0x75,0x0c};
    return cfb_pattern_at(image,size,0x2bf49f,queue,COUNT(queue)) &&
           cfb_pattern_at(image,size,0x2bf86b,dispatch_flags,COUNT(dispatch_flags)) &&
           cfb_pattern_at(image,size,kPbdWait,wait,COUNT(wait)) &&
           cfb_rel32_target(image,size,kPbdWait,5) == 0x221bb0 &&
           cfb_pattern_at(image,size,kPbdCall,call,COUNT(call)) &&
           cfb_rel32_target(image,size,kPbdCall,5) == 0x2bfbf0 &&
           !memcmp(image+kPbdSite,kPbdArgs,sizeof(kPbdArgs));
}

static int add_player_ticks(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, uint64_t thunk,
                            char *error, size_t error_size) {
    const uint64_t at = (uint64_t)s->action_loop + kLoopAt;
    uint8_t jump[kLoopLength];
    put_jump(jump, thunk);
    if (!cfb_patch_add(set, "30 Hz puzzle action steps", at, image + at, jump, kLoopLength, error, error_size)) return 0;
    uint8_t dispatch[sizeof(kPbdArgs)];
    put_jump(dispatch, thunk + CFB_TIMING_PBD_THUNK_OFFSET);
    dispatch[14] = 0x90;
    return cfb_patch_add(set, "30 Hz puzzle command dispatch", kPbdSite, image + kPbdSite, dispatch,
                         sizeof(dispatch), error, error_size);
}

static int add_input_repeat(CfbPatchSet *set, const uint8_t *image, uint64_t size, const CfbTimingSites *s, int hz,
                            uint64_t thunk, char *error, size_t error_size) {
    static const short release[] = {0xeb,0x2b,0x45,0x85,0xff,0x75,0x0a,0xff,0xc9,0x83,0xf9,1,
                                    0x77,3,0x89,0x45,0xbc,0x48,0x8b,0x85,0x58,0xff,0xff,0xff};
    if (!cfb_pattern_at(image, size, s->input_repeat, kInputRepeat, COUNT(kInputRepeat)) ||
        (thunk && !cfb_pattern_at(image, size, 0x18ea25, release, COUNT(release))))
        return fail(error, error_size, "timing: puzzle input repeat differs");
    const uint64_t immediate = (uint64_t)s->input_repeat + kInputRepeatImmediate;
    const uint32_t repeat = cfb_timing_frames_ge(hz, image[immediate]);
    if (repeat > 127) return fail(error, error_size, "timing: the input repeat exceeds a signed byte");
    const uint8_t frames = (uint8_t)repeat;
    if (!cfb_patch_add(set, "timing: puzzle input repeat", immediate, image + immediate, &frames, 1, error, error_size)) return 0;
    if (!thunk) return 1;
    uint8_t jump[15];
    put_jump(jump,thunk + CFB_TIMING_RELEASE_THUNK_OFFSET);
    jump[14] = 0x90;
    return cfb_patch_add(set, "timing: puzzle direction release", 0x18ea27, image + 0x18ea27,
                         jump, sizeof(jump), error, error_size);
}

/* After each duration write: at 60 Hz the native doubling always runs (je becomes a 2-byte nop) and the sway takes the
 * table's native-60 factor. A power-of-two ratio shifts by more; any other ratio converts the duration in a thunk. */
static int add_event_frames(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, int hz, uint64_t thunk,
                            uint64_t constants, char *error, size_t error_size) {
    static const uint8_t nop2[2] = {0x66, 0x90}, setne_cl[3] = {0x0f, 0x95, 0xc1};
    const int ratio = whole_ratio(hz);
    for (size_t i = 0; i < COUNT(s->event_doublings); ++i) {
        const uint64_t site = s->event_doublings[i], at = site + kDoublingSkip;
        if (ratio == 2) {
            if (!cfb_patch_add(set, "timing: event duration (native)", at, image + at, nop2, 2, error, error_size))
                return 0;
        } else if (ratio == 4 || ratio == 8) {
            /* shl dword [r12+0x40], log2 ratio; nop */
            const uint8_t shift[7] = {0x41, 0xc1, 0x64, 0x24, 0x40, (uint8_t)(ratio == 4 ? 2 : 3), 0x90};
            if (!cfb_patch_add(set, "timing: event duration", at, image + at, shift, 7, error, error_size)) return 0;
        } else {
            uint8_t jump[14];
            if (!thunk) return fail(error, error_size, "timing: the event durations have no thunk");
            put_jump(jump, thunk + CFB_TIMING_EVENT_THUNK_OFFSET + i * CFB_TIMING_EVENT_THUNK_BYTES);
            if (!cfb_patch_add(set, "timing: event duration", site, image + site, jump, 14, error, error_size))
                return 0;
        }
    }
    const uint64_t select = (uint64_t)s->event_sway + kSwaySelect;
    if (hz == 60)
        return cfb_patch_add(set, "timing: event sway (native)", select, image + select, setne_cl, 3, error, error_size);
    if (!constants) return fail(error, error_size, "timing: no rate constants for the event sway");
    return add_table(set, "timing: event sway table", image, (uint64_t)s->event_sway + kSwayTable,
                     constants + kConstSway, error, error_size);
}

/* Block move step: counter +0x1d0 += 1 a board update, eased by counter / total, committed at counter >= total with
 * total = (int)(10.0 / speed x 15.0). The thunk doubles total in r14d, which the commit compare also reads. */
enum { kMoveStep = 0x1c1ae6, kMoveTotal = 0x1c1b16, kMoveLinear = 0x1c1b24, kMoveEased = 0x1c1b2b, kMoveCommit = 0x1c1b67 };
static const short kMoveStepCode[] = {
    0x8b,0x83,0xd0,0x01,0x00,0x00, 0xc5,0xfa,0x10,0x05,ANY,ANY,ANY,ANY, 0x48,0x89,0xdf, 0xff,0xc0,
    0x89,0x83,0xd0,0x01,0x00,0x00, 0xc5,0xfa,0x5e,0x85,0x20,0xff,0xff,0xff, 0xf6,0x83,0xef,0x00,0x00,0x00,0x10,
    0xc5,0xfa,0x59,0x05,ANY,ANY,ANY,ANY, 0xc5,0x7a,0x2c,0xf0, 0xc4,0xe1,0xda,0x2a,0xc0, 0x44,0x89,0xf6, 0x75,0x07,
    0xe8,ANY,ANY,ANY,ANY, 0xeb,0x05, 0xe8,ANY,ANY,ANY,ANY};
static const short kMoveCommitCode[] = {0x44,0x39,0xb3,0xd0,0x01,0x00,0x00,0x73,0x17};
/* Stage timer: +0x781d4 += 1 a board update, fires at count > (int)(seconds x 30 + bonus). */
enum { kStageCount = 0x22a0f6, kStageCompare = 0x22a11c, kStageFire = 0x22a12b, kStageReset = 0x22a194 };
static const short kStageCode[] = {
    0x41,0xff,0x86,0xd4,0x81,0x07,0x00, 0x4c,0x89,0xf7, 0xe8,ANY,ANY,ANY,ANY, 0xc5,0xfa,0x2a,0xc0,
    0xc4,0xc1,0x72,0x2a,0x8e,0xdc,0x81,0x07,0x00, 0x41,0x8b,0x46,0x30, 0xa8,0x04, 0xc5,0xfa,0x58,0xc1,
    0xc5,0xfa,0x2c,0xc8, 0x75,0x72, 0x41,0x8b,0x96,0xd4,0x81,0x07,0x00, 0x39,0xca, 0x7f,0x78};
static const short kStageResetCode[] = {0x31,0xd2,0x41,0xc7,0x86,0xd4,0x81,0x07,0x00,0,0,0,0,0x39,0xca,0x7e,0x88};
/* Unsupported blocks: a per-slot counter += 1 a board update starts the fall once it was >= 24 (slot 4: 60). */
static const uint32_t kFallDelays[5] = {0x22a2ea, 0x22a344, 0x22a3a4, 0x22a404, 0x22a464};
enum { kFallDelayImmediate = 12 };

static int verify_puzzle_frames(const uint8_t *image, uint64_t size) {
    if (!cfb_pattern_at(image, size, kMoveStep, kMoveStepCode, COUNT(kMoveStepCode)) ||
        !cfb_pattern_at(image, size, kMoveCommit, kMoveCommitCode, COUNT(kMoveCommitCode)) ||
        !is_float(image, size, cfb_rel32_target(image, size, kMoveStep + 6, 8), 10.0f) ||
        !is_float(image, size, cfb_rel32_target(image, size, kMoveStep + 40, 8), 15.0f) ||
        cfb_rel32_target(image, size, kMoveLinear, 5) != 0x1b7c00 ||
        cfb_rel32_target(image, size, kMoveEased, 5) != 0x1b7ba0 ||
        !cfb_pattern_at(image, size, kStageCount, kStageCode, COUNT(kStageCode)) ||
        !cfb_pattern_at(image, size, kStageReset, kStageResetCode, COUNT(kStageResetCode)) ||
        cfb_rel32_target(image, size, kStageCount + 10, 5) != 0x222e90)
        return 0;
    for (size_t i = 0; i < COUNT(kFallDelays); ++i) {
        const short code[] = {0x41,0x8b,0x86,ANY,ANY,0x07,0x00, 0x8d,0x48,0x01, 0x83,0xf8,i == 4 ? 0x3c : 0x18,
                              0x41,0x89,0x8e,ANY,ANY,0x07,0x00, 0x7c};
        const uint64_t at = kFallDelays[i];
        if (!cfb_pattern_at(image, size, at, code, COUNT(code)) || memcmp(image + at + 3, image + at + 16, 2) ||
            image[at + 3] + 256u * image[at + 4] != 0x8068 + 4 * i)
            return 0;
    }
    return 1;
}

/* The fall starts at the update that reads N, 30 Hz update N + 1, so the engine reads frames_gt(N) at that time. A
 * count above a signed byte compares in a thunk: mov eax, [r14+d]; lea ecx, [rax+1]; mov [r14+d], ecx; cmp eax, imm32,
 * then the original jl. */
enum { kFallSpan = 20, kFallStoreAt = 13 };

static int add_puzzle_frames(CfbPatchSet *set, const uint8_t *image, int hz, uint64_t thunk, char *error,
                             size_t error_size) {
    uint8_t jump[15];
    put_jump(jump, thunk + CFB_TIMING_BLOCK_THUNK_OFFSET);
    if (!cfb_patch_add(set, "timing: block move frames", kMoveTotal, image + kMoveTotal, jump, 14, error, error_size))
        return 0;
    for (size_t i = 0; i < COUNT(kFallDelays); ++i) {
        const uint64_t at = (uint64_t)kFallDelays[i] + kFallDelayImmediate;
        const uint32_t frames = cfb_timing_frames_gt(hz, image[at]);
        if (frames <= 127) {
            const uint8_t imm = (uint8_t)frames;
            if (!cfb_patch_add(set, "timing: unsupported block fall delay", at, image + at, &imm, 1, error, error_size))
                return 0;
            continue;
        }
        put_jump(jump, thunk + CFB_TIMING_FALL_THUNK_OFFSET + i * CFB_TIMING_FALL_THUNK_BYTES);
        if (!cfb_patch_add(set, "timing: unsupported block fall delay", kFallDelays[i], image + kFallDelays[i], jump,
                           14, error, error_size))
            return 0;
    }
    put_jump(jump, thunk + CFB_TIMING_STAGE_THUNK_OFFSET);
    jump[14] = 0x90;
    return cfb_patch_add(set, "timing: stage timer", kStageCompare, image + kStageCompare, jump, 15, error, error_size);
}

/* The game pad module (per player at 0xb54b40 + 0x44 n): +0xc counts the buttons' repeat and +0x1c the buttons' and
 * stick's, from the initial delay at 0x97014c after a change, then from the interval at 0x970150 after each repeat, one
 * 30 Hz frame a call. Every menu, the title and the dialogs read its repeat bits. */
enum {
    kPadState = 0x169c3b, kPadDigital = 0x169ca8, kPadDigitalFire = 0x169ccf, kPadDigitalPress = 0x169cd9,
    kPadDigitalPressEnd = 0x169cec, kPadDigitalIdle = 0x169d09, kPadStick = 0x169d4c, kPadStickFire = 0x169d73,
    kPadStickPress = 0x169d7f, kPadStickPressEnd = 0x169d92, kPadStickIdle = 0x169d9e, kPadDelay = 0x97014c,
    kPadInterval = 0x970150, kPadStates = 0xb54b40,
};
enum { kPadCountSpan = 16, kPadPressSpan = 19 };
static const short kPadStateCode[] = {0x4c,0x8d,0x3d,ANY,ANY,ANY,ANY,0x44,0x89,0xf0,0x48,0x6b,0xd8,0x44};
static const short kPadDigitalCode[] = {
    0x41,0x8b,0x74,0x1f,0x0c,0x8d,0x7e,0xff,0x83,0xfe,0x01,0x41,0x89,0x7c,0x1f,0x0c,0x7f,0x4f,0x48,0x8d,
    0x3d,ANY,ANY,ANY,ANY,0x49,0x8d,0x74,0x1f,0x0c,0x41,0x89,0x44,0x1f,0x08,0x8b,0x3f,0x89,0x3e,0x80,
    0xfa,0xa1,0x41,0x89,0x00,0x73,0x1d,0xeb,0x41,0x48,0x8d,0x35,ANY,ANY,ANY,ANY,0x41,0x89,0x7c,0x1f,
    0x08,0x8b,0x36,0x41,0x89,0x74,0x1f,0x0c};
static const short kPadStickCode[] = {
    0x41,0x8b,0x54,0x1f,0x1c,0x8d,0x72,0xff,0x83,0xfa,0x01,0x41,0x89,0x74,0x1f,0x1c,0x7f,0x40,0x48,0x8d,
    0x35,ANY,ANY,ANY,ANY,0x49,0x8d,0x54,0x1f,0x1c,0x41,0x89,0x44,0x1f,0x18,0x8b,0x36,0x89,0x32,0x89,
    0x01,0x41,0x80,0x7c,0x1f,0x30,0x00,0x75,0x34,0xeb,0x7c,0x41,0x89,0x54,0x1f,0x18,0x48,0x8d,0x15,ANY,
    ANY,ANY,ANY,0x8b,0x12,0x41,0x89,0x54,0x1f,0x1c};
static const short kPadDigitalIdleCode[] = {0x41,0xc7,0x44,0x1f,0x08,0,0,0,0};
static const short kPadStickIdleCode[] = {0x41,0xc7,0x44,0x1f,0x18,0,0,0,0};

static uint32_t read32(const uint8_t *image, uint64_t at) {
    uint32_t value;
    memcpy(&value, image + at, 4);
    return value;
}

static int verify_menu_input(const uint8_t *image, uint64_t size) {
    return size > kPadInterval + 4 && cfb_pattern_at(image, size, kPadState, kPadStateCode, COUNT(kPadStateCode)) &&
           cfb_rel32_target(image, size, kPadState, 7) == kPadStates &&
           cfb_pattern_at(image, size, kPadDigital, kPadDigitalCode, COUNT(kPadDigitalCode)) &&
           cfb_pattern_at(image, size, kPadStick, kPadStickCode, COUNT(kPadStickCode)) &&
           cfb_pattern_at(image, size, kPadDigitalIdle, kPadDigitalIdleCode, COUNT(kPadDigitalIdleCode)) &&
           cfb_pattern_at(image, size, kPadStickIdle, kPadStickIdleCode, COUNT(kPadStickIdleCode)) &&
           cfb_rel32_target(image, size, 0x169cba, 7) == kPadInterval &&
           cfb_rel32_target(image, size, kPadDigitalPress, 7) == kPadDelay &&
           cfb_rel32_target(image, size, 0x169d5e, 7) == kPadInterval &&
           cfb_rel32_target(image, size, 0x169d84, 7) == kPadDelay &&
           read32(image, kPadDelay) == 7 && read32(image, kPadInterval) == 3;
}

/* A jump to `target` over the first bytes of a window of `length` bytes of whole instructions: nothing jumps into the
 * window, and the thunk comes back after it, so the rest stays as it was and is never run. */
static int add_jump(CfbPatchSet *set, const char *what, const uint8_t *image, uint64_t at, size_t length,
                    uint64_t target, char *error, size_t error_size) {
    uint8_t bytes[14];
    if (length < sizeof(bytes)) return fail(error, error_size, "timing: a jump does not fit its site");
    put_jump(bytes, target);
    return cfb_patch_add(set, what, at, image + at, bytes, sizeof(bytes), error, error_size);
}

static int add_menu_input(CfbPatchSet *set, const uint8_t *image, uint64_t thunk, char *error, size_t error_size) {
    const uint64_t pad = thunk + CFB_TIMING_PAD_THUNK_OFFSET;
    return add_jump(set, "timing: pad repeat count", image, kPadDigital, kPadCountSpan, pad, error, error_size) &&
           add_jump(set, "timing: pad repeat delay", image, kPadDigitalPress, kPadPressSpan,
                    pad + CFB_TIMING_PAD_THUNK_BYTES, error, error_size) &&
           add_jump(set, "timing: pad stick repeat count", image, kPadStick, kPadCountSpan,
                    pad + 2 * CFB_TIMING_PAD_THUNK_BYTES, error, error_size) &&
           add_jump(set, "timing: pad stick repeat delay", image, kPadStickPress, kPadPressSpan,
                    pad + 3 * CFB_TIMING_PAD_THUNK_BYTES, error, error_size);
}

/* The shared tween (title and menu transitions, camera moves) advances one 30 Hz frame an update; its eased modes
 * integrate per update, so only the update count keeps their curves. Its callers test the value against 1.0 only. */
enum { kTweenUpdate = 0x80a40, kTweenReturn = 0x80bd6, kTweenSpan = 17, kTweenUpdates = 11, kTextEnd = 0x7da6bc };
static const short kTweenUpdateCode[] = {0xc5,0xfa,0x10,0x57,0x08,0xc5,0xfa,0x10,0x05,ANY,ANY,ANY,ANY,0xc5,0xf0,0x57,0xc9,
                                         0xc5,0xf8,0x2e,0xd1,0xc5,0xf8,0x28,0xd8,0x0f,0x86,0x77,0x01,0,0};
/* value = step + value; return min(1.0, value), or 0 below 0 */
static const short kTweenReturnCode[] = {0xc5,0xe2,0x58,0x57,0x04,0xc5,0xfa,0x5d,0xc2,0xc5,0xea,0xc2,0xc9,0x01,0xc5,0xfa,
                                         0x11,0x57,0x04,0xc5,0xf0,0x55,0xc0,0xc3};

static size_t count_calls(const uint8_t *image, uint64_t size, uint64_t target) {
    const uint64_t end = size < kTextEnd ? size : kTextEnd;
    size_t calls = 0;
    for (uint64_t at = 0; at + 5 <= end; ++at)
        calls += image[at] == 0xe8 && cfb_rel32_target(image, size, at, 5) == target;
    return calls;
}

/* Every update of the tween is one of the counted calls, each once a frame. */
static int verify_tweens(const uint8_t *image, uint64_t size) {
    return cfb_pattern_at(image, size, kTweenUpdate, kTweenUpdateCode, COUNT(kTweenUpdateCode)) &&
           cfb_pattern_at(image, size, kTweenReturn, kTweenReturnCode, COUNT(kTweenReturnCode)) &&
           is_float(image, size, cfb_rel32_target(image, size, kTweenUpdate + 5, 8), 1.0f) &&
           count_calls(image, size, kTweenUpdate) == kTweenUpdates;
}

static int add_tweens(CfbPatchSet *set, const uint8_t *image, uint64_t thunk, char *error, size_t error_size) {
    return add_jump(set, "timing: tween update", image, kTweenUpdate, kTweenSpan, thunk + CFB_TIMING_TWEEN_THUNK_OFFSET,
                    error, error_size);
}

/* A frame counter of the interface: its window runs on 30 Hz ticks; any other frame runs `held` (by default the
 * window's first `keep` bytes, before the counter's store) and continues at `hold`. A counter read after its store, or
 * an update skipped to a draw of what it stored, ticks on an interval's first frame; one only read before its store
 * ticks on the interval's last frame. Either way every frame of the interval shows what the original showed. Held
 * frames that must still test a count stored one ahead run their own bytes (`held`), or the whole window with its
 * imm8 threshold one higher (`bump`). */
enum { CFB_GATE_INTERFACE, CFB_GATE_MAP, CFB_GATE_RANKING, CFB_GATE_FAMILIES };
typedef struct {
    const char *name;
    uint32_t at, hold;
    uint8_t length, last;
    uint8_t rip[2];     /* offsets of 8-byte constant loads with a rip-relative displacement at +4 */
    uint8_t branch[2];  /* offsets of jcc (short or near) leaving the window */
    uint8_t lea;        /* offset of a 7-byte lea reg, [rip+disp] */
    uint8_t call;       /* 1 + the offset of a 5-byte call rel32 (CALL), 0 without one */
    uint8_t family;     /* the report's group: CFB_GATE_* */
    uint8_t keep[2][2]; /* held frames run these [from, to) ranges of the window, then `held` */
    const uint8_t *held;
    uint8_t held_length;
    const short *code;
    uint8_t count, lead; /* `code` starts `lead` bytes before `at` */
    uint8_t bump;
    uint32_t selected; /* `test cl, imm8; jne selected; call`: only the taken branch waits for a tick */
} CfbFrameGate;

static const short kDialogOpen[] = {0x41,0x8b,0x87,0xf4,0,0,0,0x8d,0x48,0x01,0x83,0xf9,0x09,0x41,0x89,0x8f,0xf4,0,0,0,
                                    0x0f,0x84,0x5c,0x06,0,0,0x83,0xf8,0x0f,0x0f,0x8f,0xbc,0x03,0,0};
static const short kDialogClose[] = {0x41,0x8b,0x87,0xf4,0,0,0,0x8d,0x48,0x01,0x85,0xc0,0x41,0x89,0x8f,0xf4,0,0,0,
                                     0x0f,0x84,0xa0,0x02,0,0,0x83,0xf8,0x07,0x0f,0x8e,0xee,0x04,0,0};
static const short kDialogFrames[] = {0x41,0x8b,0x87,0xe8,0,0,0,0x3d,0xe7,0x03,0,0,0x7f,0x09,0xff,0xc0,0x41,0x89,0x87,
                                      0xe8,0,0,0,0x41,0x8b,0x8f,0xf0,0,0,0};
static const short kDialogAutoClose[] = {0x41,0x8b,0x87,0x74,0x01,0,0,0x8d,0x48,0x01,0x3d,0x2c,0x01,0,0,0x41,0x89,0x8f,
                                         0x74,0x01,0,0,0x7c,0x48};
static const short kAutoplayPulseA[] = {0x31,0xd2,0x8d,0x48,0x01,0x83,0xf8,0x0c,0xc5,0xf0,0x57,0xc9,0x0f,0x4e,0xd1,0x41,
                                        0x89,0x57,0x30};
static const short kAutoplayPulseB[] = {0x31,0xd2,0x8d,0x48,0x01,0x83,0xf8,0x0c,0x0f,0x4e,0xd1,0x41,0x89,0x57,0x30};
static const short kAutoplayPulseC[] = {0x31,0xd2,0x8d,0x48,0x01,0x83,0xf8,0x0c,0xc5,0xfa,0x10,0x0d,ANY,ANY,ANY,ANY,0x0f,
                                        0x4e,0xd1,0x41,0x89,0x57,0x30};
static const short kAutoplayBlink[] = {0x41,0x8b,0x47,0x50,0x31,0xdb,0xc4,0xc1,0x7a,0x10,0x4f,0x24,0xc4,0xc1,0x7a,0x10,
                                       0x47,0x28,0x8d,0x48,0x01,0x83,0xf8,0x12,0x0f,0x4f,0xcb,0x41,0x89,0x4f,0x50};
static const short kAutoplayBanner[] = {0x41,0x8b,0x47,0x54,0x8d,0x48,0x01,0x83,0xf8,0x04,0x41,0x89,0x4f,0x54,0x7d,0x5f};
static const short kOptionsPulse[] = {0x8b,0x83,0x00,0x02,0,0,0x8d,0x48,0x01,0x83,0xf8,0x0e,0x89,0x8b,0x00,0x02,0,0,
                                      0x7f,0x1e};
static const short kOptionsPulseReset[] = {0x48,0xb8,0,0,0,0,0,0,0x80,0x3f,0x48,0x89,0x83,0x00,0x02,0,0};
static const short kOptionsGlow[] = {0x8b,0x83,0x48,0x01,0,0,0x8d,0x48,0x01,0x83,0xf8,0x1d,0x89,0x8b,0x48,0x01,0,0,
                                     0x7f,0x18};
static const short kOptionsGlowReset[] = {0xc6,0x83,0x4c,0x01,0,0,0x00,0xc7,0x83,0x48,0x01,0,0,0,0,0,0};
static const short kOptionsFadeIn[] = {0x8b,0x87,0x34,0x01,0,0,0xb9,0x02,0,0,0,0x83,0xf8,0x0f,0x7f,0x73};
static const short kOptionsFadeOut[] = {0x8b,0x87,0x34,0x01,0,0,0xb9,0x03,0,0,0,0x83,0xf8,0x0f,0x7f,0x4f};
static const short kOptionsFadeShow[] = {0x8b,0x87,0x34,0x01,0,0,0x83,0xf8,0x04,0x7f,0x20,0xc5,0xfa,0x2a,0xc0};
/* mov dword [rbx+0x204], 1.0: the end's scale without its counter. */
static const uint8_t kOptionsPulseScale[] = {0xc7, 0x83, 0x04, 0x02, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3f};

/* The dialog takes input once 15 of its frames have passed; between ticks the stored count is one ahead. */
static const short kDialogInput[] = {0x41,0x83,0xbf,0xe8,0,0,0,0x0f,0x0f,0x8c,0xfe,0,0,0};
static const short kSavingPulse[] = {0xc4,0xe1,0xfa,0x2a,0xc0,0xc5,0xfa,0x59,0x05,0x20,0x29,0x4f,0,0x8d,0x48,0x01,0x41,0x89,
    0x4f,0x28};
static const short kPhoneEffect[] = {0x8b,0x87,0xd0,0x0b,0,0,0x48,0x83,0xf8,0x03,0x0f,0x87,0xb0,0x04,0,0};
/* The tutorial's prompt cycles three frames; between ticks it shows the stored one. */
static const short kTutorialPrompt[] = {0x41,0x8b,0x4e,0x54,0x31,0xc0,0x8d,0x51,0x01,0x83,0xf9,0x01,0x0f,0x4e,0xc2,0x83,0xf8,0x02,
    0x41,0x89,0x46,0x54};
static const uint8_t kTutorialPromptHeld[] = {0x41, 0x8b, 0x46, 0x54, 0x83, 0xf8, 0x02};
static const short kTitleIntro[] = {0x41,0x8b,0x84,0x24,0xf8,0x03,0,0,0x8d,0x48,0x01,0x83,0xf8,0x03};
static const short kTitleExit[] = {0x41,0x8b,0x8c,0x24,0xf8,0x03,0,0,0x8d,0x41,0x01,0x83,0xf9,0x03};
/* Each trail keeps its last three positions; the first is entered from two states. */
static const short kTrail1[] = {0xc4,0xc1,0x7a,0x11,0x84,0x24,0x30,0x06,0,0,0x41,0x8b,0x84,0x24,0x90,0x06,0,0,
    0x83,0xf8,0x02,0x7f,0x11};
static const short kTrail1Entry[] = {0x41,0x8b,0x84,0x24,0x90,0x06,0,0,0x83,0xf8,0x02,0x0f,0x8e,0x03,0x01,0,0};
static const short kTrail2[] = {0x41,0x8b,0x84,0x24,0x78,0x0a,0,0,0x83,0xf8,0x02,0x7f,0x11,0x8d,0x48,0x01};
static const short kTrail3[] = {0x41,0x8b,0x84,0x24,0xc0,0x2a,0,0,0x83,0xf8,0x02,0x7f,0x11,0x8d,0x48,0x01};
static const short kTrail4[] = {0x41,0x8b,0x84,0x24,0xf0,0x2b,0,0,0x83,0xf8,0x02,0x7f,0x11,0x8d,0x48,0x01};
static const short kReplayTicker[] = {0x41,0x8b,0x4c,0x24,0x4c,0x8d,0x51,0x01,0x83,0xf9,0x76,0x41,0x89,0x54,0x24,0x4c};
static const short kReplayResult[] = {0x41,0x8b,0x54,0x24,0x58,0x41,0x8b,0x44,0x24,0x68,0x8d,0x4a,0x01,0x44,0x8d,0x40,0x01};
static const short kMessagePop[] = {0x8b,0x83,0x9c,0x0b,0,0,0x83,0xf8,0x04,0x7f,0x37,0xc5,0xfa,0x2a,0xc0};
static const short kSaveIntro[] = {0x41,0x8b,0x47,0x18,0x83,0xf8,0x03,0x0f,0x87,0x50,0x05,0,0,0x89,0xc1};
static const short kSaveWait[] = {0x41,0x8b,0x47,0x18,0x83,0xf8,0x10,0x0f,0x82,0x07,0x05,0,0,0x41,0xc7,0x47,0x18,0,
    0,0,0};
static const short kSaveFadeIn[] = {0x41,0x8b,0x47,0x18,0x83,0xf8,0x05,0x0f,0x87,0xfb,0x04,0,0,0x6b,0xc8,0x33};
static const short kSaveShake[] = {0x41,0x8b,0x47,0x1c,0x83,0xf8,0x08,0x0f,0x87,0x48,0x03,0,0,0xb9,0x08,0,0,0};
static const short kSaveFadeOut[] = {0xc4,0xc1,0x7a,0x10,0x47,0x38,0xc5,0xf0,0x57,0xc9,0xc5,0xfa,0x58,0x05,0x21,0x31,0x55,0};
static const short kSaveFall[] = {0x31,0xdb,0x4c,0x8d,0x35,0xaa,0x33,0x55,0,0x66,0x2e,0x0f,0x1f,0x84,0,0,0,0,
    0};
static const short kPopupClose[] = {0x41,0xff,0x47,0x34,0xc5,0xf0,0x57,0xc9,0x41,0x8b,0x47,0x28,0x8d,0x48,0x01};
/* The popup takes input once its count passed 5: between ticks its test sees the stored count less one. */
static const short kPopupOpen[] = {0x41,0x8b,0x47,0x1c,0x4d,0x8d,0x77,0x1c,0x4d,0x8d,0x67,0x2c,0x8d,0x48,0x01};
static const uint8_t kPopupOpenHeld[] = {0x41, 0x8b, 0x47, 0x1c, 0x4d, 0x8d, 0x77, 0x1c, 0x4d, 0x8d, 0x67, 0x2c, 0xff, 0xc8,
                                         0x85, 0xc0};
static const short kPopupScale[] = {0xc4,0xc1,0x7a,0x10,0x4f,0x20,0x83,0xf8,0x06,0xc5,0xf2,0x58,0x0d,0xfe,0xb9,0x4b,0};
static const uint8_t kPopupScaleHeld[] = {0x83, 0xf8, 0x06};
static const short kGaugeFill[] = {0x49,0x63,0x74,0x24,0x7c,0xbf,0x07,0,0,0,0x4c,0x8d,0x05,0xd9,0x28,0x4c,0};
static const short kGaugeCounter[] = {0x41,0x8b,0x44,0x24,0x7c,0xba,0x0b,0,0,0,0x4c,0x8d,0x45,0xc0,0x4c,0x8d,0x4d,0x90,
    0x8d,0x48,0x01,0x83,0xf8,0x0a,0x48,0xb8,0,0,0x30,0x41,0,0,0x30,0x41,0x0f,0x4e,
    0xd1,0x48,0x8d,0x4d,0xa0,0x41,0x89,0x54,0x24,0x7c};
static const short kBanner1[] = {0x8b,0x43,0x24,0xff,0xc0,0x83,0xf8,0x04,0x89,0x43,0x24,0x75,0x2a,0xbf,0xf6,0x01,0,0};
static const short kBanner1Spin[] = {0xc5,0xfa,0x10,0x43,0x28,0x31,0xff,0x31,0xf6,0xc5,0xfa,0x58,0x05,0x5b,0xc3,0x4b,0,0xc5,
    0xfa,0x11,0x43,0x28};
static const short kBanner2[] = {0xff,0x43,0x24,0x31,0xff,0x31,0xf6,0xc5,0xfa,0x10,0x43,0x28,0xc5,0xfa,0x58,0x05,0x8f,0xc2,
    0x4b,0,0xc5,0xfa,0x11,0x43,0x28};
static const short kBanner3[] = {0xff,0x43,0x24,0xc5,0xfa,0x10,0x0d,0x43,0xc1,0x4b,0,0xc5,0xe8,0x57,0xd2,0xc5,0xfa,0x10,
    0x43,0x28,0xc5,0xfa,0x58,0x05,0x2e,0xc1,0x4b,0,0xc5,0xfa,0x11,0x43,0x28};
static const short kBanner4[] = {0xff,0x43,0x24,0xc5,0xfa,0x10,0x0d,0xff,0xc0,0x4b,0,0xc5,0xfa,0x10,0x43,0x28,0xc5,0xfa,
    0x58,0x05,0xee,0xc0,0x4b,0,0xc5,0xf8,0x2e,0xc8,0xc5,0xfa,0x11,0x43,0x28};
static const short kBanner5[] = {0xff,0x43,0x24,0x48,0x8d,0x05,0xef,0xac,0x6e,0,0x48,0xb9,0,0xc0,0x1b,0x44,0,0,
    0x60,0x41};
static const short kBanner6[] = {0xff,0x43,0x24,0xc5,0xfa,0x10,0x0d,0x06,0xc0,0x4b,0,0xc5,0xe8,0x57,0xd2,0xc5,0xfa,0x10,
    0x43,0x28,0xc5,0xfa,0x58,0x05,0xf1,0xbf,0x4b,0,0xc5,0xfa,0x11,0x43,0x28};
static const short kBanner7[] = {0xff,0x43,0x24,0xc5,0xfa,0x10,0x0d,0x60,0xbf,0x4b,0,0xc5,0xfa,0x10,0x43,0x28,0xc5,0xfa,
    0x58,0x05,0x4f,0xbf,0x4b,0,0xc5,0xf8,0x2e,0xc8,0xc5,0xfa,0x11,0x43,0x28};
static const short kBanner8[] = {0xff,0x43,0x24,0x48,0x8d,0x05,0x32,0xab,0x6e,0,0x48,0xb9,0,0x80,0x19,0x44,0,0,
    0x10,0x41};
/* A held direction changes the ranking's initial on every update after half a second. */
static const short kRankingUp[] = {0x41,0x8a,0x5c,0x04,0x44,0xbf,0x02,0,0,0,0xfe,0xc3,0x44,0x0f,0xbe,0xf3};
static const short kRankingDown[] = {0xf6,0xc1,0x02,0x0f,0x85,0xd3,0x08,0,0,0xe8,0xd9,0x95,0xe5,0xff};
/* The save and load list's widget updates, all of whose steps count frames; every screen state ends here. */
static const short kSaveList[] = {0x80,0xbb,0x41,0x0b,0,0,0,0x74,0x0c,0x48,0x8d,0xbb,0x28,0x09,0,0,0xe8,0x56,0xc4,0xcf,0xff};

/* The highlight frame 0..4, one step a 30 Hz frame. */
static const short kSaveHighlight[] = {0x8a,0x47,0x21,0x84,0xc0,0x74,0x0f,0x3c,0x01,0x75,0x17,0x8a,0x47,0x22,0x3c,0x03,
                                       0x77,0x10,0xfe,0xc0,0xeb,0x09,0x8a,0x47,0x22,0x84,0xc0,0x74,0x05,0xfe,0xc8,0x88,
                                       0x47,0x22};
/* ++[rbx+0x50] below 10 keeps the pulse waiting. */
static const short kSaveSlotDelay[] = {0x8b,0x43,0x50,0xff,0xc0,0x83,0xf8,0x0a,0x89,0x43,0x50,0x72,0xea,0xc5,0xfa,0x10,
                                       0x43,0x4c};
#define GATE(what, at_, hold_, length_, code_) \
    .name = "timing: " what, .at = at_, .hold = hold_, .length = length_, .code = code_, .count = (uint8_t)COUNT(code_)
#define HELD(bytes) .held = bytes, .held_length = (uint8_t)sizeof(bytes)
#define CALL(offset) .call = (offset) + 1
static const short kSelectorBlink[] = {0x8a,0x47,0x17,0xfe,0xc0,0x3c,0x13,0x76,0x02,0x31,0xc0,0x88,0x47,0x17};
static const short kPanelBlink[] = {0x8a,0x83,0x9a,0x02,0,0,0xfe,0xc0,0x3c,0x09,0x88,0x83,0x9a,0x02,0,0,0x7f,0x6f};
static const short kGameOverIn[] = {0x8b,0x83,0x88,0,0,0,0xff,0xc0,0x89,0xc1,0x89,0x83,0x88,0,0,0};
static const short kGameOverOut[] = {0x8b,0x83,0x88,0,0,0,0xba,0xff,0,0,0,0xff,0xc0,0x89,0xc1,0x89,0x83,0x88,0,0,0};
static const short kArcadeFade[] = {0xf6,0x40,0x11,0x04,0x75,0x08,0xff,0xc1,0x89,0x8b,0xec,0,0,0};
static const short kTrailHistory[] = {0x8b,0x47,0x10,0x3b,0x47,0x14,0x7d,0x05,0xff,0xc0,0x89,0x47,0x10,0x83,0xf8,0x02};
static const short kFilterDelay[] = {0x8b,0x83,0xd4,0x02,0,0,0xff,0xc0,0x83,0xf8,0x0a,0x89,0x83,0xd4,0x02,0,0,0x75,0x1f};
static const short kPulseDelay[] = {0x8b,0x43,0x5c,0xff,0xc0,0x83,0xf8,0x0e,0x89,0x43,0x5c,0x72,0xeb,0xc5,0xfa,0x10,0x43,0x58};
static const short kColourFade[] = {0x41,0x80,0x7f,0x0c,0,0x0f,0x84,0xf9,0,0,0,0xc4,0xc1,0x7a,0x10,0x47,0x10};
static const short kGate12b164[] = {0xc5,0xfa,0x6f,0x8b,0x8c,0,0,0,0xc5,0xf9,0x76,0xc0,0xc5,0xf1,0xfa,0xc0,0xc5,0xfa,
                                    0x7f,0x83,0x8c,0,0,0,0xff,0x83,0x9c,0,0,0,0xff,0x83,0xa0,0,0,0,0xff,0x83,0xa4,0,0,
                                    0};
static const short kGate12f474[] = {0xf6,0x40,0x11,0x04,0x75,0x21,0x8b,0x4b,0x70,0x48,0xc1,0xe1,0x04,0x48,0x8b,0x7c,
                                    0x0b,0x08};
static const short kGate137421[] = {0xf6,0x40,0x11,0x04,0x75,0x2a,0x8b,0x8b,0xa4,0xfb,0x25,0,0x48,0x83,0xf9,0x0b};
static const short kGate137456[] = {0xf6,0x40,0x11,0x04,0x75,0x3e,0x8b,0x83,0x30,0x64,0x1a,0,0x85,0xc0};
static const short kGate13b053[] = {0xf6,0x40,0x11,0x04,0x75,0x58,0xc5,0xfa,0x10,0x83,0xb8,0xfb,0x25,0};
static const short kGate13b213[] = {0xf6,0x40,0x11,0x04,0x75,0x70,0x8b,0x83,0xa8,0x81,0x1a,0,0x83,0xf8,0x01};
static const short kGate13b421[] = {0xf6,0x40,0x11,0x04,0x0f,0x85,0xd2,0x01,0,0,0x8b,0x83,0xa8,0x81,0x1a,0};
static const short kGate13b4f4[] = {0xf6,0x40,0x11,0x04,0x75,0x08,0xff,0xc1,0x89,0x8b,0x50,0x64,0x1a,0};
static const short kGate13b537[] = {0xff,0x8b,0x9c,0x81,0x1a,0,0xc4,0xe1,0xc2,0x2a,0xe0,0xc5,0xda,0x5e,0x25,0xae,0xa0,
                                    0x48,0,0x0f,0x94,0xc0};
static const short kGate13b651[] = {0xf6,0x40,0x11,0x04,0x75,0x25,0x8b,0x83,0xac,0x81,0x1a,0,0xb9,0x0a,0,0,0};
static const short kGate13b6fc[] = {0xf6,0x40,0x11,0x04,0x75,0x08,0xff,0xc1,0x89,0x8b,0xb4,0x81,0x1a,0};
static const short kGate13b77b[] = {0xf6,0x40,0x11,0x04,0x75,0x08,0xff,0xc1,0x89,0x8b,0xb4,0x81,0x1a,0};
static const short kGate13b806[] = {0xf6,0x40,0x11,0x04,0x75,0x70,0x8b,0x83,0xa8,0x81,0x1a,0,0x83,0xf8,0x01};
static const short kGate13ec53[] = {0xf6,0x40,0x11,0x04,0x0f,0x85,0x88,0x02,0,0,0xff,0x83,0x4c,0x1d,0,0};
static const short kGate13ed0e[] = {0xe8,0x3d,0xf1,0xf9,0xff,0xf6,0x40,0x11,0x04,0x75,0x06,0xff,0x83,0x4c,0x1d,0,0};
static const short kGate13ed34[] = {0xf6,0x40,0x11,0x04,0x75,0x08,0xff,0xc2,0x89,0x93,0x9c,0,0,0};
static const short kGate13edba[] = {0xf6,0x40,0x11,0x04,0x75,0x08,0xff,0xc2,0x89,0x93,0x9c,0,0,0};
static const short kGate13ee97[] = {0xf6,0x40,0x11,0x04,0x75,0x08,0xff,0xc2,0x89,0x93,0x9c,0,0,0};
static const short kGate13f6b2[] = {0xf6,0x40,0x11,0x04,0x0f,0x85,0xc5,0,0,0,0xe8,0xef,0x37,0x2b,0};
static const short kGate13f705[] = {0xf6,0x40,0x11,0x04,0x75,0x41,0xe8,0xa0,0x37,0x2b,0,0x89,0xc1,0xba,0xcd,0xcc,0xcc,
                                    0xcc};
static const short kGate13ff73[] = {0xf6,0x40,0x11,0x04,0x0f,0x85,0x21,0x02,0,0,0x41,0x8b,0x86,0xb8,0,0,0};
static const short kGate1402a1[] = {0xf6,0x40,0x11,0x04,0x75,0x19,0xc5,0xfa,0x10,0x45,0xf0,0xc5,0xfa,0x5c,0x45,0xf4};
static const short kGate140321[] = {0xf6,0x40,0x11,0x04,0x75,0x0f,0xc5,0xfa,0x10,0x45,0xf4,0xc5,0xfa,0x59,0x43,0x68};
static const short kGate14036c[] = {0xf6,0x40,0x11,0x04,0x75,0x35,0xc5,0xfa,0x10,0x4d,0xf4,0xc5,0xfa,0x10,0x55,0xe4};
static const short kGate1403dd[] = {0xf6,0x40,0x11,0x04,0x75,0x35,0xc5,0xfa,0x10,0x4d,0xf4,0xc5,0xfa,0x10,0x55,0xe4};
static const short kGate140426[] = {0xf6,0x40,0x11,0x04,0x75,0x21,0x8b,0x43,0x18,0xff,0xc0,0x89,0x43,0x18};
static const short kGate140510[] = {0xf6,0x40,0x11,0x04,0x75,0x3f,0xc5,0xfa,0x10,0x15,0x9a,0x53,0x48,0};
static const short kGate140577[] = {0xf6,0x40,0x11,0x04,0x75,0x26,0xc5,0xfa,0x10,0x0d,0x33,0x53,0x48,0};
static const short kGate1405b1[] = {0xf6,0x40,0x11,0x04,0x75,0x14,0x8b,0x43,0x18,0xff,0xc0,0x89,0x43,0x18};
static const short kGate140667[] = {0xf6,0x40,0x11,0x04,0x75,0x73,0xc5,0xfa,0x10,0x0d,0x47,0x52,0x48,0};
static const short kGate140702[] = {0xf6,0x40,0x11,0x04,0x75,0x2d,0xc5,0xfa,0x10,0x0d,0xb4,0x51,0x48,0};
static const short kGate140743[] = {0xf6,0x40,0x11,0x04,0x75,0x14,0x8b,0x43,0x18,0xff,0xc0,0x89,0x43,0x18};
static const short kGate140842[] = {0xf6,0x40,0x11,0x04,0x75,0x51,0x48,0x8b,0x45,0xa0,0xc5,0xfa,0x10,0x40,0x44};
static const short kGate14093f[] = {0xe8,0x0c,0xd5,0xf9,0xff,0xc5,0xfa,0x10,0x15,0x7c,0x4f,0x48,0,0xf6,0x40,0x11,0x04,
                                    0x75,0x07,0x48,0x8b,0x45,0xa0,0xff,0x40,0x4c};
static const short kGate141444[] = {0xf6,0x40,0x11,0x04,0x75,0x39,0x41,0x8b,0x44,0x24,0x58,0x31,0xff,0x31,0xf6};
static const short kGate30e719[] = {0x8b,0x83,0x48,0x0b,0,0,0x85,0xc0,0x7e,0x0f,0xff,0xc8,0x89,0x83,0x48,0x0b,0,0};
static const short kGate31380a[] = {0x41,0x8b,0x86,0xb8,0x04,0,0,0xff,0xc0,0x83,0xf8,0x08,0x41,0x89,0x86,0xb8,0x04,0,0};
static const short kGate313f28[] = {0x8b,0x83,0xb8,0x04,0,0,0xff,0xc0,0x83,0xf8,0x0c,0x89,0x83,0xb8,0x04,0,0};
static const short kGate314224[] = {0x8b,0x83,0xb8,0x04,0,0,0xff,0xc0,0x83,0xf8,0x0a,0x89,0x83,0xb8,0x04,0,0};
static const short kGate314604[] = {0x8b,0x83,0xb8,0x04,0,0,0xff,0xc0,0x83,0xf8,0x0a,0x89,0x83,0xb8,0x04,0,0};
static const short kGate3147d5[] = {0x8b,0x43,0x18,0xb9,0,0,0,0,0xff,0xc0,0x3d,0x9c,0x01,0,0,0x0f,0x47,0xc1,0x89,0x43,
                                    0x18};
static const short kGate31488d[] = {0x8b,0x83,0x58,0x01,0,0,0xb9,0,0,0,0,0xff,0xc0,0x3d,0xce,0,0,0,0x0f,0x47,0xc1,0x89,
                                    0x83,0x58,0x01,0,0};
/* Between ticks the letters draw their stored counts: xmm0 the counts, xmm1 one less, as after the increment. */
static const uint8_t kGameOverLettersHeld[] = {0xc5, 0xfa, 0x6f, 0x83, 0x8c, 0x00, 0x00, 0x00, 0xc5, 0xf1, 0x76, 0xc9,
                                               0xc5, 0xf9, 0xfe, 0xc9};
/* mov al, 0: between ticks the walk leaves no trail point. */
static const uint8_t kMapTrailHeld[] = {0xb0, 0x00};
static const CfbFrameGate kFrameGates[CFB_TIMING_FRAME_GATES] = {
    {GATE("dialog opening", 0xa3bd8, 0xa44a5, 20, kDialogOpen)},
    {GATE("dialog closing", 0xa3f95, 0xa44a5, 19, kDialogClose)},
    {GATE("dialog frames", 0xa44b3, 0xa44ca, 23, kDialogFrames), .keep = {{0, 7}}},
    {GATE("dialog auto close", 0xa4445, 0xa44a5, 22, kDialogAutoClose)},
    {GATE("Autoplay pulse", 0x2f6dfa, 0x2f6e0d, 19, kAutoplayPulseA), .last = 1, .keep = {{0, 15}}},
    {GATE("Autoplay pulse", 0x2f6e6b, 0x2f6e7a, 15, kAutoplayPulseB), .last = 1, .keep = {{0, 11}}},
    {GATE("Autoplay pulse", 0x2f70c7, 0x2f70de, 23, kAutoplayPulseC), .last = 1, .rip = {8}, .keep = {{0, 19}}},
    {GATE("Autoplay blink", 0x2f7126, 0x2f7139, 19, kAutoplayBlink), .lead = 12, .keep = {{0, 15}}},
    {GATE("Autoplay banner", 0x2f6a66, 0x2f6b38, 14, kAutoplayBanner)},
    {GATE("options cursor pulse", 0x46392, 0x463a4, 18, kOptionsPulse), .last = 1, .keep = {{0, 12}}},
    {GATE("options cursor pulse end", 0x463ea, 0x463fb, 17, kOptionsPulseReset), .last = 1, HELD(kOptionsPulseScale)},
    {GATE("options glow", 0x46fca, 0x46fdc, 18, kOptionsGlow), .last = 1, .keep = {{0, 12}}},
    {GATE("options glow end", 0x47018, 0x47029, 17, kOptionsGlowReset), .last = 1, .keep = {{0, 7}}},
    {GATE("options fade in", 0x45ed0, 0x45f63, 14, kOptionsFadeIn)},
    {GATE("options fade out", 0x45ef4, 0x45f63, 14, kOptionsFadeOut)},
    {GATE("options fade", 0x45f1b, 0x45f63, 15, kOptionsFadeShow), .branch = {9}},
    {GATE("dialog input", 0xa4399, 0xa43a7, 14, kDialogInput), .branch = {8}, .bump = 7},
    {GATE("saving pulse", 0xa6583, 0xa6597, 20, kSavingPulse), .last = 1, .rip = {5}, .keep = {{0, 13}}},
    {GATE("cellphone effect", 0x3d1d0, 0x3d690, 16, kPhoneEffect), .branch = {10}},
    {GATE("tutorial prompt", 0x14cc4c, 0x14cc62, 22, kTutorialPrompt), HELD(kTutorialPromptHeld)},
    {GATE("title intro", 0x17a869, 0x17a973, 14, kTitleIntro)},
    {GATE("title exit", 0x17a8c2, 0x17a973, 14, kTitleExit)},
    {GATE("puzzle trail", 0x2755ba, 0x27562d, 23, kTrail1), .branch = {21}, .keep = {{0, 10}}},
    {GATE("puzzle trail", 0x2754bd, 0x27562d, 17, kTrail1Entry), .branch = {11}},
    {GATE("puzzle trail", 0x276234, 0x27629d, 16, kTrail2), .branch = {11}},
    {GATE("puzzle trail", 0x27713a, 0x2771ad, 16, kTrail3), .branch = {11}},
    {GATE("puzzle trail", 0x277c6f, 0x277cdd, 16, kTrail4), .branch = {11}},
    {GATE("replay ticker", 0x2f7cf9, 0x2f7d2d, 16, kReplayTicker)},
    {GATE("replay result", 0x2f8014, 0x2f832a, 17, kReplayResult)},
    {GATE("message pop", 0x334187, 0x3341c9, 15, kMessagePop), .branch = {9}},
    {GATE("save screen intro", 0x40d5f, 0x41d94, 15, kSaveIntro), .branch = {7}},
    {GATE("save screen wait", 0x40dbd, 0x41d94, 21, kSaveWait), .branch = {7}},
    {GATE("save screen fade in", 0x40ddf, 0x41d94, 16, kSaveFadeIn), .branch = {7}},
    {GATE("save screen shake", 0x40dfe, 0x4180c, 18, kSaveShake), .branch = {7}},
    {GATE("save screen fade out", 0x40b85, 0x41d94, 18, kSaveFadeOut), .rip = {10}},
    {GATE("save screen fall", 0x40bbd, 0x41d94, 19, kSaveFall), .lea = 2},
    {GATE("popup closing", 0xf19b4, 0xf1aad, 15, kPopupClose)},
    {GATE("popup opening", 0xf1a22, 0xf1a57, 15, kPopupOpen), HELD(kPopupOpenHeld)},
    {GATE("popup scale", 0xf1a59, 0xf1a74, 17, kPopupScale), .rip = {9}, HELD(kPopupScaleHeld)},
    {GATE("gauge fill", 0xea776, 0xea79f, 17, kGaugeFill), .last = 1, .lea = 10},
    {GATE("gauge count", 0xeaa1d, 0xeaa4b, 46, kGaugeCounter), .last = 1, .keep = {{0, 41}}},
    {GATE("banner", 0xf107d, 0xf10b4, 18, kBanner1), .branch = {11}},
    {GATE("banner spin", 0xf10b4, 0xf10ca, 22, kBanner1Spin), .rip = {9}, .keep = {{0, 9}}},
    {GATE("banner", 0xf117d, 0xf1196, 25, kBanner2), .rip = {12}, .keep = {{3, 12}}},
    {GATE("banner", 0xf12ba, 0xf12db, 33, kBanner3), .rip = {3, 20}, .keep = {{3, 20}}},
    {GATE("banner", 0xf12fe, 0xf131f, 33, kBanner4), .rip = {3, 16}, .keep = {{3, 16}, {24, 28}}},
    {GATE("banner", 0xf1387, 0xf139b, 20, kBanner5), .lea = 3, .keep = {{3, 20}}},
    {GATE("banner", 0xf13f7, 0xf1418, 33, kBanner6), .rip = {3, 20}, .keep = {{3, 20}}},
    {GATE("banner", 0xf149d, 0xf14be, 33, kBanner7), .rip = {3, 16}, .keep = {{3, 16}, {24, 28}}},
    {GATE("banner", 0xf1544, 0xf1558, 20, kBanner8), .lea = 3, .keep = {{3, 20}}},
    {GATE("ranking initial up", 0x285103, 0x2851b7, 16, kRankingUp)},
    {GATE("ranking initial down", 0x284869, 0x284a74, 14, kRankingDown), .selected = 0x285145},
    {GATE("save list highlight", 0x2aa10, 0x2aa32, 34, kSaveHighlight)},
    {GATE("save slot pulse delay", 0x2c2d9, 0x2c2d0, 18, kSaveSlotDelay), .branch = {11}},
    {GATE("selector highlight blink", 0x17f1f, 0x17f2d, 14, kSelectorBlink)},
    {GATE("panel blink", 0x25104, 0x25116, 18, kPanelBlink), .branch = {16}, .keep = {{0, 6}, {8, 18}}},
    {GATE("game over panel fade in", 0x12b0a5, 0x12b6ab, 16, kGameOverIn)},
    {GATE("game over panel fade out", 0x12b103, 0x12b6ab, 21, kGameOverOut)},
    {GATE("arcade fade", 0x138ca9, 0x138cb7, 14, kArcadeFade)},
    {GATE("trail history", 0x27ce10, 0x27ce66, 16, kTrailHistory)},
    {GATE("title filter delay", 0x389fa5, 0x389fd7, 19, kFilterDelay), .branch = {17}},
    {GATE("cellphone pulse delay", 0x11da2, 0x11db4, 18, kPulseDelay), .branch = {11}, .keep = {{0, 3}, {5, 18}}},
    {GATE("material colour fade", 0x791e1, 0x792e5, 17, kColourFade), .branch = {5}},
    {GATE("game over letters", 0x12b164, 0x12b18e, 42, kGate12b164), HELD(kGameOverLettersHeld)},
    {GATE("Rapunzel map sub-state", 0x12f474, 0x12f49b, 18, kGate12f474), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map state", 0x137421, 0x137451, 16, kGate137421), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map counters", 0x137456, 0x13749a, 14, kGate137456), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map scroll", 0x13b053, 0x13b0b1, 14, kGate13b053), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map walk frame", 0x13b213, 0x13b289, 15, kGate13b213), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map walk frame", 0x13b421, 0x13b5fd, 16, kGate13b421), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map walk", 0x13b4f4, 0x13b502, 14, kGate13b4f4), .family = CFB_GATE_MAP},
    {GATE("Rapunzel map walk trail", 0x13b537, 0x13b54d, 22, kGate13b537), .rip = {11}, .keep = {{6, 19}},
     HELD(kMapTrailHeld), .family = CFB_GATE_MAP},
    {GATE("Rapunzel map arrival", 0x13b651, 0x13b67c, 17, kGate13b651), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map marker", 0x13b6fc, 0x13b70a, 14, kGate13b6fc), .family = CFB_GATE_MAP},
    {GATE("Rapunzel map marker", 0x13b77b, 0x13b789, 14, kGate13b77b), .family = CFB_GATE_MAP},
    {GATE("Rapunzel map walk frame", 0x13b806, 0x13b87c, 15, kGate13b806), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map fade", 0x13ec53, 0x13eee5, 16, kGate13ec53), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map fade", 0x13ed0e, 0x13ed1f, 17, kGate13ed0e), CALL(0), .family = CFB_GATE_MAP},
    {GATE("Rapunzel map effect", 0x13ed34, 0x13ed42, 14, kGate13ed34), .family = CFB_GATE_MAP},
    {GATE("Rapunzel map effect", 0x13edba, 0x13edc8, 14, kGate13edba), .family = CFB_GATE_MAP},
    {GATE("Rapunzel map effect", 0x13ee97, 0x13eea5, 14, kGate13ee97), .family = CFB_GATE_MAP},
    {GATE("Rapunzel map sparkle", 0x13f6b2, 0x13f781, 15, kGate13f6b2), .branch = {4}, CALL(10),
     .family = CFB_GATE_MAP},
    {GATE("Rapunzel map sparkle", 0x13f705, 0x13f74c, 18, kGate13f705), .branch = {4}, CALL(6),
     .family = CFB_GATE_MAP},
    {GATE("Rapunzel map actor", 0x13ff73, 0x14019e, 17, kGate13ff73), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x1402a1, 0x1402c0, 16, kGate1402a1), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x140321, 0x140336, 16, kGate140321), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x14036c, 0x1403a7, 16, kGate14036c), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x1403dd, 0x140418, 16, kGate1403dd), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x140426, 0x14044d, 14, kGate140426), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x140510, 0x140555, 14, kGate140510), .branch = {4}, .rip = {6},
     .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x140577, 0x1405a3, 14, kGate140577), .branch = {4}, .rip = {6},
     .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x1405b1, 0x1405cb, 14, kGate1405b1), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x140667, 0x1406e0, 14, kGate140667), .branch = {4}, .rip = {6},
     .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x140702, 0x140735, 14, kGate140702), .branch = {4}, .rip = {6},
     .family = CFB_GATE_MAP},
    {GATE("Rapunzel map motion", 0x140743, 0x14075d, 14, kGate140743), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map particles", 0x140842, 0x140899, 15, kGate140842), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map particles", 0x14093f, 0x140959, 26, kGate14093f), CALL(0), .rip = {5},
     .keep = {{5, 13}}, .family = CFB_GATE_MAP},
    {GATE("Rapunzel map particles", 0x141444, 0x141483, 15, kGate141444), .branch = {4}, .family = CFB_GATE_MAP},
    {GATE("Coliseum ranking delay", 0x30e719, 0x30e72b, 18, kGate30e719), .last = 1, .branch = {8},
     .keep = {{0, 10}}, .family = CFB_GATE_RANKING},
    {GATE("ranking window", 0x31380a, 0x31382a, 19, kGate31380a), .family = CFB_GATE_RANKING},
    {GATE("ranking window", 0x313f28, 0x313f61, 17, kGate313f28), .family = CFB_GATE_RANKING},
    {GATE("ranking window", 0x314224, 0x31425c, 17, kGate314224), .family = CFB_GATE_RANKING},
    {GATE("ranking window", 0x314604, 0x31461e, 17, kGate314604), .family = CFB_GATE_RANKING},
    {GATE("ranking background", 0x3147d5, 0x3147ea, 21, kGate3147d5), .family = CFB_GATE_RANKING},
    {GATE("ranking background", 0x31488d, 0x3148a8, 27, kGate31488d), .family = CFB_GATE_RANKING},
};
#undef HELD
#undef CALL
#undef GATE
/* The banner fades in by 16 of its frames: the frames it counts at the engine rate are read as 30 Hz frames. */
enum { kBannerFadeRead = 0xf123a, kBannerFadeSpan = 14, kBannerFadeTable = 0x7dc080 };
static const short kBannerFadeReadCode[] = {0x8b,0x43,0x14,0x48,0x8b,0x7b,0x08,0x4c,0x8d,0x05,0x38,0xae,0x6e,0};
/* shl eax, 4; mov rsi, [rdi]; cmp eax, 0x100 */
static const short kBannerFadeUseCode[] = {0xc1,0xe0,0x04,0x48,0x8b,0x37,0x3d,0,0x01,0,0};
/* The tween's commit: its first bytes, back at kTweenUpdate + kTweenSpan; peek: its current value through its end. */
static const uint8_t kTweenHeld[] = {0xc5, 0xf0, 0x57, 0xc9, 0xc5, 0xe0, 0x57, 0xdb, 0xb8, 0x00, 0x00, 0x80, 0x3f, 0xc5,
                                     0xf9, 0x6e, 0xc0};
static const CfbFrameGate kTweenGate = {.name = "timing: tween update", .at = kTweenUpdate, .hold = kTweenReturn,
                                        .length = kTweenSpan, .rip = {5}, .held = kTweenHeld,
                                        .held_length = (uint8_t)sizeof(kTweenHeld), .code = kTweenUpdateCode,
                                        .count = (uint8_t)COUNT(kTweenUpdateCode)};
/* The fade's states by its jump table: in, out, two shown, a cut and a short fade; the gates skip to its draw. */
enum { kFadeStep = 0x45eb0, kFadeTable = 0x45ec0, kFadeDraw = 0x45f63, kBannerDraw = 0x2f6b38 };
static const uint32_t kFadeStates[6] = {0x45ed0, 0x45ef4, kFadeDraw, kFadeDraw, 0x45f12, 0x45f1b};
static const short kFadeStepCode[] = {0x8b,0x87,0x30,0x01,0,0,0x48,0x83,0xf8,0x05,0x0f,0x87,ANY,ANY,ANY,ANY,0x48,0x8d,
                                      0x0d,ANY,ANY,ANY,ANY,0x48,0x63,0x04,0x81,0x48,0x01,0xc8,0xff,0xe0};
static const short kFadeDrawCode[] = {0x48,0x8d,0x05,ANY,ANY,ANY,ANY,0x4c,0x8d,0x05,ANY,ANY,ANY,ANY,0x0f,0xb6,0xbf,0x38,
                                      0x01,0,0};
static const short kBannerDrawCode[] = {0xbf,0x04,0,0,0,0xbe,0x01,0,0,0,0xe8,ANY,ANY,ANY,ANY,0x48,0x8d,0x1d,ANY,ANY,ANY,
                                        ANY,0xc5,0xfa,0x10,0x0d,ANY,ANY,ANY,ANY,0x41,0x0f,0xb6,0x77,0x58};
/* Each Autoplay pulse window counts from the eax its state loaded: mov eax, [r15+0x30]; cmp eax, 10. */
static const uint32_t kAutoplayPulseLoads[3] = {0x2f6d05, 0x2f6d2b, 0x2f6d51};
static const short kAutoplayPulseLoad[] = {0x41,0x8b,0x47,0x30,0x83,0xf8,0x0a};

/* The Autoplay panel's slides run every frame: their load and step (14 bytes before the clamp that ends them) jump to
 * the slide thunks, which answer the offset of the original's updates at this frame's time. */
enum { kSlideIn = 0x2f6e13, kSlideOut = 0x2f70e4, kSavingPhase = 0xa6588, kAutoplayTexture = 0x2f6a34 };
static const uint32_t kSlideWindows[2] = {kSlideIn - 6, kSlideOut - 6};
enum { kPanelOffset = 0x38 };
static const short kSlideInCode[] = {0xc4,0xc1,0x7a,0x10,0x47,0x38,0xc5,0xfa,0x58,0x05,ANY,ANY,ANY,ANY,0xc5,0xf8,0x2e,
                                     0xc1,0xc5,0xf2,0xc2,0xc8,0x06,0xc5,0xf0,0x54,0xc0,0xc4,0xc1,0x7a,0x11,0x47,0x38};
static const short kSlideOutCode[] = {0xc4,0xc1,0x7a,0x10,0x47,0x38,0xc5,0xfa,0x58,0x05,ANY,ANY,ANY,ANY,0xc5,0xf8,0x2e,
                                      0xc8,0xc5,0xf2,0x5f,0xc0,0xc4,0xc1,0x7a,0x11,0x47,0x38};
static const short kSavingPhaseCode[] = {0x41,0x8b,0x47,0x28,0x31,0xff,0x31,0xf6,0xc4,0xe1,0xfa,0x2a,0xc0,0xc5,0xfa,0x59,
                                         0x05,ANY,ANY,ANY,ANY,0x8d,0x48,0x01,0x41,0x89,0x4f,0x28,0xc5,0xfa,0x5e,0x05,ANY,
                                         ANY,ANY,ANY};
static const short kAutoplayTextureCode[] = {0x48,0x8d,0x3d,ANY,ANY,ANY,ANY};
static const short kDialogDrawCode[] = {0x41,0x83,0xbf,0xe4,0,0,0,0,0x0f,0x84,0x3f,0x0f,0,0};

static int jcc_length(const uint8_t *code) {
    return (code[0] & 0xf0) == 0x70 ? 2 : code[0] == 0x0f && (code[1] & 0xf0) == 0x80 ? 6 : 0;
}

/* Each relocated instruction lies inside the window, and held ranges never split one. */
static int gate_valid(const uint8_t *image, uint64_t size, const CfbFrameGate *g) {
    if (!cfb_pattern_at(image, size, (uint64_t)g->at - g->lead, g->code, g->count) || g->length < 14 ||
        g->lead + g->length > g->count)
        return 0;
    const uint8_t *code = image + g->at;
    if (g->selected) return g->length == 14;
    uint8_t starts[6], ends[6], n = 0;
    if (g->call) {
        const uint8_t call = (uint8_t)(g->call - 1);
        if (code[call] != 0xe8) return 0;
        starts[n] = call, ends[n++] = (uint8_t)(call + 5);
    }
    for (int i = 0; i < 2; ++i) {
        if (g->rip[i]) starts[n] = g->rip[i], ends[n++] = (uint8_t)(g->rip[i] + 8);
        if (g->branch[i]) {
            const int length = jcc_length(code + g->branch[i]);
            if (!length) return 0;
            starts[n] = g->branch[i], ends[n++] = (uint8_t)(g->branch[i] + length);
        }
    }
    if (g->lea) {
        if ((code[g->lea] & 0xfb) != 0x48 || code[g->lea + 1] != 0x8d || (code[g->lea + 2] & 0xc7) != 0x05) return 0;
        starts[n] = g->lea, ends[n++] = (uint8_t)(g->lea + 7);
    }
    for (uint8_t i = 0; i < n; ++i) {
        if (ends[i] > g->length) return 0;
        for (uint8_t j = 0; j < n; ++j)
            if (i != j && starts[i] < ends[j] && starts[j] < ends[i]) return 0;
        for (int k = 0; k < 2; ++k) {
            const uint8_t from = g->keep[k][0], to = g->keep[k][1];
            if (from < to && ((from > starts[i] && from < ends[i]) || (to > starts[i] && to < ends[i]))) return 0;
        }
    }
    for (int k = 0; k < 2; ++k)
        if (g->keep[k][0] > g->keep[k][1] || g->keep[k][1] > g->length) return 0;
    for (uint8_t i = 0; i < n && g->bump; ++i)
        if (g->bump >= starts[i]) return 0;
    return !g->bump || (g->bump < g->length && !g->held && g->hold == g->at + g->length);
}

/* Only a window's first 14 bytes change: no two windows share a byte, and no held frame continues inside a jump. */
static int windows_apart(void) {
    for (size_t i = 0; i < COUNT(kFrameGates); ++i) {
        const CfbFrameGate *a = &kFrameGates[i];
        if (a->at < kBannerFadeRead + kBannerFadeSpan && kBannerFadeRead < a->at + a->length) return 0;
        if (a->hold > kBannerFadeRead && a->hold < kBannerFadeRead + 14) return 0;
        for (size_t k = 0; k < COUNT(kSlideWindows); ++k)
            if ((a->at < kSlideWindows[k] + 14 && kSlideWindows[k] < a->at + a->length) ||
                (a->hold > kSlideWindows[k] && a->hold < kSlideWindows[k] + 14))
                return 0;
        for (size_t j = 0; j < COUNT(kFrameGates); ++j) {
            const CfbFrameGate *b = &kFrameGates[j];
            if (j > i && a->at < b->at + b->length && b->at < a->at + a->length) return 0;
            if (a->hold > b->at && a->hold < b->at + 14) return 0;
            if (a->selected > b->at && a->selected < b->at + 14) return 0;
        }
    }
    return 1;
}

static int verify_ui_frames(const uint8_t *image, uint64_t size) {
    static const char texture[] = "puzzle/panel/autoplay.dds";
    if (!windows_apart()) return 0;
    for (size_t i = 0; i < COUNT(kFrameGates); ++i)
        if (!gate_valid(image, size, &kFrameGates[i])) return 0;
    const uint64_t table = cfb_rel32_target(image, size, kFadeTable, 7);
    if (!cfb_pattern_at(image, size, kFadeStep, kFadeStepCode, COUNT(kFadeStepCode)) || table == UINT64_MAX ||
        size < 4 * COUNT(kFadeStates) || table > size - 4 * COUNT(kFadeStates))
        return 0;
    for (size_t i = 0; i < COUNT(kFadeStates); ++i) {
        int32_t entry;
        memcpy(&entry, image + table + 4 * i, 4);
        if (table + (int64_t)entry != kFadeStates[i]) return 0;
    }
    if (!cfb_pattern_at(image, size, kFadeDraw, kFadeDrawCode, COUNT(kFadeDrawCode)) ||
        !cfb_pattern_at(image, size, kBannerDraw, kBannerDrawCode, COUNT(kBannerDrawCode)))
        return 0;
    for (size_t i = 0; i < COUNT(kAutoplayPulseLoads); ++i)
        if (!cfb_pattern_at(image, size, kAutoplayPulseLoads[i], kAutoplayPulseLoad, COUNT(kAutoplayPulseLoad))) return 0;
    const uint64_t name = cfb_rel32_target(image, size, kAutoplayTexture, 7);
    return is_float(image, size, cfb_rel32_target(image, size, 0x2f70cf, 8), -400.0f) &&
           cfb_pattern_at(image, size, 0xa44a5, kDialogDrawCode, COUNT(kDialogDrawCode)) &&
           cfb_pattern_at(image, size, kAutoplayTexture, kAutoplayTextureCode, COUNT(kAutoplayTextureCode)) &&
           size >= sizeof(texture) && name <= size - sizeof(texture) && !memcmp(image + name, texture, sizeof(texture)) &&
           cfb_pattern_at(image, size, kSlideIn - 6, kSlideInCode, COUNT(kSlideInCode)) &&
           cfb_pattern_at(image, size, kSlideOut - 6, kSlideOutCode, COUNT(kSlideOutCode)) &&
           cfb_pattern_at(image, size, kSavingPhase - 13, kSavingPhaseCode, COUNT(kSavingPhaseCode)) &&
           is_float(image, size, cfb_rel32_target(image, size, kSlideIn, 8), (float)kSlideStep) &&
           is_float(image, size, cfb_rel32_target(image, size, kSlideOut, 8), (float)-kSlideStep) &&
           is_float(image, size, cfb_rel32_target(image, size, kSavingPhase, 8), (float)kSavingTurn) &&
           is_float(image, size, cfb_rel32_target(image, size, kSavingPhase + 15, 8), 110.0f) &&
           cfb_pattern_at(image, size, kBannerFadeRead, kBannerFadeReadCode, COUNT(kBannerFadeReadCode)) &&
           cfb_pattern_at(image, size, 0xf1257, kBannerFadeUseCode, COUNT(kBannerFadeUseCode)) &&
           cfb_rel32_target(image, size, kBannerFadeRead + 7, 7) == kBannerFadeTable;
}

static int add_ui_frames(CfbPatchSet *set, const uint8_t *image, uint64_t thunk, char *error, size_t error_size) {
    for (size_t i = 0; i < COUNT(kFrameGates); ++i) {
        const CfbFrameGate *g = &kFrameGates[i];
        if (!add_jump(set, g->name, image, g->at, g->length,
                      thunk + CFB_TIMING_GATE_THUNK_OFFSET + i * CFB_TIMING_GATE_THUNK_BYTES, error, error_size))
            return 0;
    }
    return add_jump(set, "timing: banner fade", image, kBannerFadeRead, kBannerFadeSpan,
                    thunk + CFB_TIMING_READER_THUNK_OFFSET, error, error_size) &&
           add_jump(set, "timing: Autoplay slide in", image, kSlideWindows[0], 14,
                    thunk + CFB_TIMING_SLIDE_THUNK_OFFSET + CFB_TIMING_UI_CALL_BYTES, error, error_size) &&
           add_jump(set, "timing: Autoplay slide out", image, kSlideWindows[1], 14,
                    thunk + CFB_TIMING_SLIDE_THUNK_OFFSET + CFB_TIMING_UI_CALL_BYTES + CFB_TIMING_SLIDE_THUNK_BYTES,
                    error, error_size);
}

static uint8_t *put(uint8_t *p, const void *bytes, size_t length) {
    memcpy(p, bytes, length);
    return p + length;
}

static uint8_t *put32(uint8_t *p, uint32_t value) { return put(p, &value, 4); }

/* eax = ceil(eax x hz / 30) for a positive eax; clobbers ecx, edx and the flags. */
static uint8_t *put_frames_eax(uint8_t *p, int hz) {
    p = put(p, (const uint8_t[]){0x69, 0xc0}, 2); /* imul eax, eax, hz */
    p = put32(p, (uint32_t)hz);
    return put(p, (const uint8_t[]){0x83, 0xc0, 0x1d, 0x99, 0xb9, 0x1e, 0, 0, 0, 0xf7, 0xf9}, 11);
}

/* r14d = frames_ge(r14d) keeping every other register and the flags: the following jne reads the eased-move test. */
static uint8_t *put_frames_r14(uint8_t *p, int hz) {
    switch (whole_ratio(hz)) {
    case 2: return put(p, (const uint8_t[]){0x47, 0x8d, 0x34, 0x36}, 4);       /* lea r14d, [r14+r14] */
    case 3: return put(p, (const uint8_t[]){0x47, 0x8d, 0x34, 0x76}, 4);       /* lea r14d, [r14+r14*2] */
    case 4: return put(p, (const uint8_t[]){0x46, 0x8d, 0x34, 0xb5, 0, 0, 0, 0}, 8); /* lea r14d, [r14*4] */
    case 5: return put(p, (const uint8_t[]){0x47, 0x8d, 0x34, 0xb6}, 4);       /* lea r14d, [r14+r14*4] */
    case 8: return put(p, (const uint8_t[]){0x46, 0x8d, 0x34, 0xf5, 0, 0, 0, 0}, 8); /* lea r14d, [r14*8] */
    default: break;
    }
    /* pushfq; push rax; push rdx; mov eax, r14d; imul; add 29; cdq; mov r14d, 30; idiv r14d; mov r14d, eax */
    p = put(p, (const uint8_t[]){0x9c, 0x50, 0x52, 0x44, 0x89, 0xf0, 0x69, 0xc0}, 8);
    p = put32(p, (uint32_t)hz);
    p = put(p, (const uint8_t[]){0x83, 0xc0, 0x1d, 0x99, 0x41, 0xbe, 0x1e, 0, 0, 0, 0x41, 0xf7, 0xfe, 0x41, 0x89, 0xc6},
            16);
    return put(p, (const uint8_t[]){0x5a, 0x58, 0x9d}, 3);
}

/* ecx = frames_gt(ecx) keeping every other register and the flags: the following jne reads the board's reset flag. */
static uint8_t *put_frames_gt_ecx(uint8_t *p, int hz) {
    switch (whole_ratio(hz)) {
    case 2: return put(p, (const uint8_t[]){0x8d, 0x4c, 0x09, 0x01}, 4);       /* lea ecx, [rcx+rcx+1] */
    case 3: return put(p, (const uint8_t[]){0x8d, 0x4c, 0x49, 0x02}, 4);       /* lea ecx, [rcx+rcx*2+2] */
    case 4: return put(p, (const uint8_t[]){0x8d, 0x0c, 0x8d, 3, 0, 0, 0}, 7); /* lea ecx, [rcx*4+3] */
    case 5: return put(p, (const uint8_t[]){0x8d, 0x4c, 0x89, 0x04}, 4);       /* lea ecx, [rcx+rcx*4+4] */
    case 8: return put(p, (const uint8_t[]){0x8d, 0x0c, 0xcd, 7, 0, 0, 0}, 7); /* lea ecx, [rcx*8+7] */
    default: break;
    }
    /* pushfq; push rax; push rdx; lea eax, [rcx+1]; imul; add 29; cdq; mov ecx, 30; idiv ecx; lea ecx, [rax-1] */
    p = put(p, (const uint8_t[]){0x9c, 0x50, 0x52, 0x8d, 0x41, 0x01, 0x69, 0xc0}, 8);
    p = put32(p, (uint32_t)hz);
    p = put(p, (const uint8_t[]){0x83, 0xc0, 0x1d, 0x99, 0xb9, 0x1e, 0, 0, 0, 0xf7, 0xf9, 0x8d, 0x48, 0xff}, 14);
    return put(p, (const uint8_t[]){0x5a, 0x58, 0x9d}, 3);
}

static int put_puzzle_thunks(uint8_t *out, uint64_t base, const uint8_t *image, int hz) {
    /* vcvttss2si r14d, xmm0; the frames; the original conversion and move; jne to the eased easing */
    uint8_t *p = out + CFB_TIMING_BLOCK_THUNK_OFFSET;
    p = put(p, (const uint8_t[]){0xc5, 0x7a, 0x2c, 0xf0}, 4);
    p = put_frames_r14(p, hz);
    p = put(p, (const uint8_t[]){0xc4, 0xe1, 0xda, 0x2a, 0xc0, 0x44, 0x89, 0xf6, 0x75, 0x0e}, 10);
    put_jump(p, base + kMoveLinear);
    put_jump(p + 14, base + kMoveEased);
    if (p + 28 > out + CFB_TIMING_STAGE_THUNK_OFFSET) return 0;
    /* vcvttss2si ecx, xmm0; the frames; then the original reset branch, load and compare; jg is kept */
    p = out + CFB_TIMING_STAGE_THUNK_OFFSET;
    p = put(p, (const uint8_t[]){0xc5, 0xfa, 0x2c, 0xc8}, 4);
    p = put_frames_gt_ecx(p, hz);
    p = put(p, (const uint8_t[]){0x75, 0x17, 0x41, 0x8b, 0x96, 0xd4, 0x81, 0x07, 0x00, 0x39, 0xca}, 11);
    put_jump(p, base + kStageFire);
    put_jump(p + 14, base + kStageReset);
    if (p + 28 > out + CFB_TIMING_COUNTER_THUNK_OFFSET) return 0;
    for (size_t i = 0; i < COUNT(kFallDelays); ++i) {
        const uint8_t *site = image + kFallDelays[i];
        p = out + CFB_TIMING_FALL_THUNK_OFFSET + i * CFB_TIMING_FALL_THUNK_BYTES;
        p = put(p, site, 7);
        p = put(p, (const uint8_t[]){0x8d, 0x48, 0x01}, 3);
        p = put(p, site + kFallStoreAt, 7);
        p = put(p, (const uint8_t[]){0x3d}, 1);
        p = put32(p, cfb_timing_frames_gt(hz, site[kFallDelayImmediate]));
        put_jump(p, base + kFallDelays[i] + kFallSpan);
        if (p + 14 > out + CFB_TIMING_FALL_THUNK_OFFSET + (i + 1) * CFB_TIMING_FALL_THUNK_BYTES) return 0;
    }
    return 1;
}

/* The play counter: 60 units a second whatever the rate, from an accumulator in the thunk itself. The original
 * call, compare and adc leave ecx at the counter plus the increment minus one, and its inc follows. */
static int put_counter_thunk(uint8_t *out, uint64_t base, const CfbTimingSites *s, int hz) {
    uint8_t *start = out + CFB_TIMING_COUNTER_THUNK_OFFSET, *p = start;
    const int accumulator = 56;
    p = put(p, (const uint8_t[]){0x8b, 0x4b, 0x7c, 0x8b, 0x15}, 5); /* mov ecx, [rbx+0x7c]; mov edx, [rip+acc] */
    p = put32(p, (uint32_t)(accumulator - (p + 4 - start)));
    p = put(p, (const uint8_t[]){0x83, 0xc2, 0x3c, 0x81, 0xfa}, 5); /* add edx, 60; cmp edx, hz */
    p = put32(p, (uint32_t)hz);
    p = put(p, (const uint8_t[]){0x72, 0x08, 0x81, 0xea}, 4); /* jb; sub edx, hz */
    p = put32(p, (uint32_t)hz);
    p = put(p, (const uint8_t[]){0xff, 0xc1, 0x89, 0x15}, 4); /* inc ecx; mov [rip+acc], edx */
    p = put32(p, (uint32_t)(accumulator - (p + 4 - start)));
    p = put(p, (const uint8_t[]){0xff, 0xc9, 0x8b, 0x43, 0x10}, 5); /* dec ecx; mov eax, [rbx+0x10] */
    put_jump(p, base + s->app_counter + kCounterSpan);
    p += 14;
    if (p > start + accumulator) return 0;
    memset(start + accumulator, 0, 4);
    return 1;
}

/* SYNC from its frame count: done = frames >= frames_ge(argument), signed as the original. */
static int put_sync_thunk(uint8_t *out, uint64_t base, const uint8_t *image, const CfbTimingSites *s, int hz) {
    const uint64_t call = (uint64_t)s->script_sync + kSyncSecondArgumentCall;
    int32_t displacement;
    memcpy(&displacement, image + call + 1, 4);
    const uint64_t argument = base + call + 5 + (int64_t)displacement;
    uint8_t *start = out + CFB_TIMING_SYNC_THUNK_OFFSET, *p = start;
    uint64_t target = base + s->script_frames;
    p = put(p, (const uint8_t[]){0x48, 0xb8}, 2); /* movabs rax, script_frames; call rax */
    p = put(p, &target, 8);
    p = put(p, (const uint8_t[]){0xff, 0xd0, 0x31, 0xff, 0x89, 0xc3, 0x48, 0xb8}, 8); /* xor edi, edi; mov ebx, eax */
    p = put(p, &argument, 8);
    p = put(p, (const uint8_t[]){0xff, 0xd0}, 2);
    p = put_frames_eax(p, hz);
    p = put(p, (const uint8_t[]){0x31, 0xc9, 0x39, 0xc3, 0x0f, 0x9d, 0xc1, 0x89, 0xc8}, 9); /* setge cl; eax = ecx */
    put_jump(p, base + s->script_sync + kSyncEpilogue);
    return p + 14 <= start + (CFB_TIMING_EVENT_THUNK_OFFSET - CFB_TIMING_SYNC_THUNK_OFFSET);
}

/* An event duration written at +0x40 becomes the engine frames of the same time; zero and negative stay. */
static int put_event_thunks(uint8_t *out, uint64_t base, const CfbTimingSites *s, int hz) {
    for (size_t i = 0; i < COUNT(s->event_doublings); ++i) {
        uint8_t *start = out + CFB_TIMING_EVENT_THUNK_OFFSET + i * CFB_TIMING_EVENT_THUNK_BYTES, *p = start;
        p = put(p, (const uint8_t[]){0x41, 0x8b, 0x44, 0x24, 0x40, 0x85, 0xc0, 0x7e, 0x16}, 9);
        p = put_frames_eax(p, hz);
        p = put(p, (const uint8_t[]){0x41, 0x89, 0x44, 0x24, 0x40}, 5); /* mov [r12+0x40], eax */
        put_jump(p, base + s->event_doublings[i] + 14);
        if (p + 14 > start + CFB_TIMING_EVENT_THUNK_BYTES || start[8] != (p - start) - 9) return 0;
    }
    return 1;
}

static CFB_GUEST_ABI void ui_observed(uint64_t object, uint32_t kind, uint64_t detail);

static uint8_t *put_disp32(uint8_t *p, const uint8_t *target, size_t after) {
    return put32(p, (uint32_t)(int32_t)(target - (p + 4 + after)));
}

/* Keeps every register the guest may hold live, with its x87, SSE and AVX state, around a sysv call of `function`:
 * rdi = the clock and rsi = rcx (advance), or rdi and rsi as they came and rdx = r11 (observe; XSAVE needs edx). */
static uint8_t *put_host_call(uint8_t *p, const uint8_t *clock, uint64_t function, int advance) {
    static const uint8_t save[] = {0x50, 0x51, 0x52, 0x56, 0x57, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53,
                                   0x41, 0x54, 0x49, 0x89, 0xe4}; /* push rax ... r12; mov r12, rsp */
    static const uint8_t state[] = {
        0x48, 0x81, 0xec, 0x40, 0x03, 0, 0,                           /* sub rsp, 832 */
        0x48, 0x83, 0xe4, 0xc0,                                       /* and rsp, -64 */
        0x48, 0x8d, 0xbc, 0x24, 0, 2, 0, 0,                           /* lea rdi, [rsp+512] */
        0x31, 0xc0, 0xb9, 8, 0, 0, 0, 0xfc, 0xf3, 0x48, 0xab,         /* clear the XSAVE header */
        0xb8, 7, 0, 0, 0, 0x31, 0xd2, 0x48, 0x0f, 0xae, 0x24, 0x24,   /* xsave64 [rsp] */
    };
    static const uint8_t restore[] = {
        0xb8, 7, 0, 0, 0, 0x31, 0xd2, 0x48, 0x0f, 0xae, 0x2c, 0x24,   /* xrstor64 [rsp] */
        0x4c, 0x89, 0xe4, 0x41, 0x5c, 0x41, 0x5b, 0x41, 0x5a, 0x41, 0x59, 0x41, 0x58, 0x5f, 0x5e, 0x5a, 0x59, 0x58,
        0xc3,
    };
    p = put(p, save, sizeof(save));
    if (advance) p = put(p, (const uint8_t[]){0x48, 0x89, 0xce}, 3);             /* mov rsi, rcx */
    else p = put(p, (const uint8_t[]){0x49, 0x89, 0xf8, 0x49, 0x89, 0xf1}, 6);  /* mov r8, rdi; mov r9, rsi */
    p = put(p, state, sizeof(state));
    if (advance) {
        p = put(p, (const uint8_t[]){0x48, 0x8d, 0x3d}, 3); /* lea rdi, [rip+clock] */
        p = put_disp32(p, clock, 0);
    } else {
        /* mov rdi, r8; mov rsi, r9; mov rdx, r11 */
        p = put(p, (const uint8_t[]){0x4c, 0x89, 0xc7, 0x4c, 0x89, 0xce, 0x4c, 0x89, 0xda}, 9);
    }
    p = put(p, (const uint8_t[]){0xff, 0x15, 2, 0, 0, 0, 0xeb, 8}, 8); /* call [rip+2], over the pointer */
    p = put(p, &function, 8);
    return put(p, restore, sizeof(restore));
}

/* CF set on a 30 Hz tick of this engine frame (its first frame, or with `last` the one before the next tick); the
 * frame count less one while the fibers of its frame run, as engine_tick. Every register but the flags is kept. */
static uint8_t *put_tick(uint8_t *p, uint64_t framework, const uint8_t *advance, const uint8_t *clock, int last) {
    p = put(p, (const uint8_t[]){0x50, 0x51, 0x48, 0xb9}, 4); /* push rax, rcx; movabs rcx, framework */
    p = put(p, &framework, 8);
    /* mov eax, [rcx+0xc]; test byte [rcx], 0x10; jz; dec eax; cmp eax, [rip+key] */
    p = put(p, (const uint8_t[]){0x8b, 0x41, 0x0c, 0xf6, 0x01, 0x10, 0x74, 0x02, 0xff, 0xc8, 0x3b, 0x05}, 12);
    p = put_disp32(p, clock + offsetof(CfbUiClock, key), 0);
    p = put(p, (const uint8_t[]){0x74, 0x05, 0xe8}, 3); /* je over the call; call advance */
    p = put_disp32(p, advance, 0);
    p = put(p, (const uint8_t[]){0x0f, 0xba, 0x25}, 3); /* bt dword [rip+first or last], 0 */
    p = put_disp32(p, clock + (last ? offsetof(CfbUiClock, last) : offsetof(CfbUiClock, first)), 1);
    return put(p, (const uint8_t[]){0x00, 0x59, 0x58, 0xc3}, 4); /* pop rcx, rax; ret */
}

/* lea rsp, [rsp-0x80]; call tick; lea rsp, [rsp+0x80]: the call stays below the red zone and CF survives. */
static uint8_t *put_tick_call(uint8_t *p, const uint8_t *tick) {
    p = put(p, (const uint8_t[]){0x48, 0x8d, 0x64, 0x24, 0x80, 0xe8}, 6);
    p = put_disp32(p, tick, 0);
    return put(p, (const uint8_t[]){0x48, 0x8d, 0xa4, 0x24, 0x80, 0x00, 0x00, 0x00}, 8);
}

static uint8_t *put_count(uint8_t *p, const uint64_t *counter) {
    p = put(p, (const uint8_t[]){0x48, 0xff, 0x05}, 3); /* inc qword [rip+counter] */
    return put_disp32(p, (const uint8_t *)counter, 0);
}

/* The register holding the object a site updates; none: rdi already does (a function's entry). */
enum { kRegNone, kRegR15, kRegRbx, kRegR12, kRegR14 };

/* The observer called with rdi = the object, esi = kind and r11 = the detail: the return address at [rsp] as the
 * window starts (`caller`, at a function's entry) or 0. Below the red zone; flags are dead at every observed window. */
static uint8_t *put_observe(uint8_t *p, const uint8_t *observe, uint32_t kind, int reg, int caller) {
    static const uint8_t moves[][3] = {[kRegR15] = {0x4c, 0x89, 0xff}, [kRegRbx] = {0x48, 0x89, 0xdf},
                                       [kRegR12] = {0x4c, 0x89, 0xe7}, [kRegR14] = {0x4c, 0x89, 0xf7}};
    /* lea rsp, [rsp-0x80]; push rdi; push rsi; push r11 */
    p = put(p, (const uint8_t[]){0x48, 0x8d, 0x64, 0x24, 0x80, 0x57, 0x56, 0x41, 0x53}, 9);
    if (reg != kRegNone) p = put(p, moves[reg], 3);
    p = put(p, (const uint8_t[]){0xbe}, 1); /* mov esi, kind */
    p = put32(p, kind);
    if (caller) p = put(p, (const uint8_t[]){0x4c, 0x8b, 0x9c, 0x24, 0x98, 0, 0, 0}, 8); /* mov r11, [rsp+0x98] */
    else p = put(p, (const uint8_t[]){0x45, 0x31, 0xdb}, 3);                            /* xor r11d, r11d */
    p = put(p, (const uint8_t[]){0xe8}, 1);
    p = put_disp32(p, observe, 0);
    /* pop r11; pop rsi; pop rdi; lea rsp, [rsp+0x80] */
    return put(p, (const uint8_t[]){0x41, 0x5b, 0x5e, 0x5f, 0x48, 0x8d, 0xa4, 0x24, 0x80, 0, 0, 0}, 12);
}

/* The gated kinds, observed at their gate's window with its object register. */
static const struct {
    uint32_t gate;
    uint8_t reg;
} kGatedObservers[CFB_UI_OBSERVED - CFB_UI_FIRST_GATED] = {
    [CFB_UI_OPTIONS_PULSE - CFB_UI_FIRST_GATED] = {0x46392, kRegRbx},
    [CFB_UI_OPTIONS_GLOW - CFB_UI_FIRST_GATED] = {0x46fca, kRegRbx},
    [CFB_UI_TITLE_INTRO - CFB_UI_FIRST_GATED] = {0x17a869, kRegR12},
    [CFB_UI_TITLE_EXIT - CFB_UI_FIRST_GATED] = {0x17a8c2, kRegR12},
    [CFB_UI_TUTORIAL - CFB_UI_FIRST_GATED] = {0x14cc4c, kRegR14},
    [CFB_UI_SAVING - CFB_UI_FIRST_GATED] = {0xa6583, kRegR15},
    [CFB_UI_POPUP - CFB_UI_FIRST_GATED] = {0xf1a22, kRegR15},
    [CFB_UI_MAP - CFB_UI_FIRST_GATED] = {0x13b4f4, kRegRbx},
};

static int gated_kind(uint32_t at) {
    for (int kind = CFB_UI_FIRST_GATED; kind < CFB_UI_OBSERVED; ++kind)
        if (kGatedObservers[kind - CFB_UI_FIRST_GATED].gate == at) return kind;
    return -1;
}

/* A counter in 1/(30 hz) s: each frame takes the clock's measured step and fires once at most `pad_fire` is left; each
 * reload adds hz times the original's frames to what is left, so the remainder never drifts. The registers are the
 * original's: esi and edi for the buttons, edx and esi for the stick. */
static uint8_t *put_pad_count(uint8_t *p, uint64_t base, uint64_t idle, uint64_t fire, int stick, int hz,
                              const uint8_t *tick, const CfbUiClock *clock) {
    const uint8_t field = stick ? 0x1c : 0x0c, repeat = stick ? 0x18 : 0x08;
    const uint64_t interval = base + kPadInterval;
    const uint8_t *step = (const uint8_t *)&clock->pad_step, *limit = (const uint8_t *)&clock->pad_fire;
    p = put_tick_call(p, tick);
    if (stick) /* mov edx, [r15+rbx+0x1c]; mov esi, edx; sub esi, [rip+step] */
        p = put(p, (const uint8_t[]){0x41, 0x8b, 0x54, 0x1f, field, 0x89, 0xd6, 0x2b, 0x35}, 9);
    else /* mov esi, [r15+rbx+0xc]; mov edi, esi; sub edi, [rip+step] */
        p = put(p, (const uint8_t[]){0x41, 0x8b, 0x74, 0x1f, field, 0x89, 0xf7, 0x2b, 0x3d}, 9);
    p = put_disp32(p, step, 0);
    p = put(p, stick ? (const uint8_t[]){0x3b, 0x15} : (const uint8_t[]){0x3b, 0x35}, 2); /* cmp edx or esi, [rip] */
    p = put_disp32(p, limit, 0);
    /* mov [r15+rbx+field], esi or edi; jle fire */
    p = put(p, (const uint8_t[]){0x41, 0x89, stick ? 0x74 : 0x7c, 0x1f, field, 0x7e, 0x0e}, 7);
    put_jump(p, base + idle);
    p += 14;
    /* mov [r15+rbx+repeat], eax; movabs reg, interval; mov reg, [reg]; imul reg, reg, hz; add reg, other; store */
    p = put(p, (const uint8_t[]){0x41, 0x89, 0x44, 0x1f, repeat, 0x48, stick ? 0xba : 0xbe}, 7);
    p = put(p, &interval, 8);
    p = put(p, stick ? (const uint8_t[]){0x8b, 0x12, 0x69, 0xd2} : (const uint8_t[]){0x8b, 0x36, 0x69, 0xf6}, 4);
    p = put32(p, (uint32_t)hz);
    p = put(p, stick ? (const uint8_t[]){0x01, 0xf2, 0x41, 0x89, 0x54, 0x1f, field}
                     : (const uint8_t[]){0x01, 0xfe, 0x41, 0x89, 0x74, 0x1f, field}, 7);
    put_jump(p, base + fire);
    return p + 14;
}

/* After a change: the repeat bits as the original, then the initial delay in the same units. */
static uint8_t *put_pad_press(uint8_t *p, uint64_t base, uint64_t end, int stick, int hz) {
    const uint8_t field = stick ? 0x1c : 0x0c, repeat = stick ? 0x18 : 0x08;
    const uint64_t delay = base + kPadDelay;
    /* mov [r15+rbx+repeat], edx or edi; movabs reg, delay; mov reg, [reg]; imul reg, reg, hz; mov [r15+rbx+field], reg */
    p = put(p, (const uint8_t[]){0x41, 0x89, stick ? 0x54 : 0x7c, 0x1f, repeat, 0x48, stick ? 0xba : 0xbe}, 7);
    p = put(p, &delay, 8);
    p = put(p, stick ? (const uint8_t[]){0x8b, 0x12, 0x69, 0xd2} : (const uint8_t[]){0x8b, 0x36, 0x69, 0xf6}, 4);
    p = put32(p, (uint32_t)hz);
    p = put(p, (const uint8_t[]){0x41, 0x89, stick ? 0x54 : 0x74, 0x1f, field}, 5);
    put_jump(p, base + end);
    return p + 14;
}

static int put_pad_thunks(uint8_t *out, uint64_t base, int hz, const uint8_t *tick, const CfbUiClock *clock) {
    uint8_t *slot = out + CFB_TIMING_PAD_THUNK_OFFSET;
    const size_t bytes = CFB_TIMING_PAD_THUNK_BYTES;
    return put_pad_count(slot, base, kPadDigitalIdle, kPadDigitalFire, 0, hz, tick, clock) <= slot + bytes &&
           put_pad_press(slot + bytes, base, kPadDigitalPressEnd, 0, hz) <= slot + 2 * bytes &&
           put_pad_count(slot + 2 * bytes, base, kPadStickIdle, kPadStickFire, 1, hz, tick, clock) <= slot + 3 * bytes &&
           put_pad_press(slot + 3 * bytes, base, kPadStickPressEnd, 1, hz) <= slot + 4 * bytes;
}

/* The window's bytes [from, to): a rip-relative constant load reads the slot's copy of it, a rip-relative lea becomes
 * the absolute movabs, and a jcc leaving the window becomes the inverse jcc over a jump to its target. */
static uint8_t *put_window(uint8_t *p, uint64_t base, const uint8_t *image, const CfbFrameGate *g, size_t from,
                           size_t to, const uint8_t *values) {
    const uint8_t *code = image + g->at;
    const size_t call = g->call ? g->call - 1u : SIZE_MAX;
    size_t at = from;
    while (at < to) {
        size_t next = to;
        for (int i = 0; i < 2; ++i) {
            if (g->rip[i] && g->rip[i] >= at && g->rip[i] < next) next = g->rip[i];
            if (g->branch[i] && g->branch[i] >= at && g->branch[i] < next) next = g->branch[i];
        }
        if (g->lea && g->lea >= at && g->lea < next) next = g->lea;
        if (call >= at && call < next) next = call;
        p = put(p, code + at, next - at);
        at = next;
        if (at >= to) break;
        int32_t displacement;
        if (at == call) {
            /* call [rip+2]; jmp over the target: every register and flag stays as the original call leaves them. */
            memcpy(&displacement, code + at + 1, 4);
            const uint64_t target = base + g->at + at + 5 + (int64_t)displacement;
            p = put(p, (const uint8_t[]){0xff, 0x15, 0x02, 0x00, 0x00, 0x00, 0xeb, 0x08}, 8);
            p = put(p, &target, 8);
            at += 5;
        } else if (at == g->lea) {
            memcpy(&displacement, code + at + 3, 4);
            const uint64_t address = base + g->at + at + 7 + (int64_t)displacement;
            p = put(p, (const uint8_t[]){(uint8_t)(0x48 | ((code[at] >> 2) & 1)), (uint8_t)(0xb8 | ((code[at + 2] >> 3) & 7))},
                    2);
            p = put(p, &address, 8);
            at += 7;
        } else if ((g->rip[0] && at == g->rip[0]) || (g->rip[1] && at == g->rip[1])) {
            p = put(p, code + at, 8);
            put32(p - 4, (uint32_t)(int32_t)(values + (at == g->rip[1] ? 4 : 0) - p));
            at += 8;
        } else {
            const int length = jcc_length(code + at);
            if (length == 6) memcpy(&displacement, code + at + 2, 4);
            else displacement = (int8_t)code[at + 1];
            const uint8_t condition = (uint8_t)((length == 6 ? code[at + 1] : code[at]) & 0x0f);
            p = put(p, (const uint8_t[]){(uint8_t)(0x70 | (condition ^ 1)), 14}, 2);
            put_jump(p, base + g->at + at + length + (int64_t)displacement);
            p += 14;
            at += (size_t)length;
        }
    }
    return p;
}

static void put_values(uint8_t *values, const uint8_t *image, const CfbFrameGate *g) {
    for (int i = 0; i < 2; ++i) {
        if (!g->rip[i]) continue;
        const uint64_t load = (uint64_t)g->at + g->rip[i];
        int32_t displacement;
        memcpy(&displacement, image + load + 4, 4);
        memcpy(values + 4 * i, image + load + 8 + displacement, 4);
    }
}

/* The builders run before the plan verifies the image, so they emit only from a window that matches: a differing
 * one keeps its slot as breakpoints, which no plan can jump to. */
static int gate_matches(const uint8_t *image, const CfbFrameGate *g) { return gate_valid(image, UINT64_MAX, g); }

/* test; jz rest; tick; jae held; count; jmp selected. held: count; jmp hold. rest: the window's call; back. */
static int put_selected_gate(uint8_t *slot, uint64_t base, const uint8_t *image, const CfbFrameGate *g,
                             const uint8_t *tick, const uint64_t *tick_count, const uint64_t *held_count) {
    uint8_t *p = put(slot, image + g->at, 3);
    p = put(p, (const uint8_t[]){0x74, 0x00}, 2);
    uint8_t *rest = p - 1;
    p = put_tick_call(p, tick);
    p = put(p, (const uint8_t[]){0x73, 0x00}, 2);
    uint8_t *held = p - 1;
    p = put_count(p, tick_count);
    put_jump(p, base + g->selected);
    p += 14;
    *held = (uint8_t)(p - (held + 1));
    p = put_count(p, held_count);
    put_jump(p, base + g->hold);
    p += 14;
    if (p - (rest + 1) > 0x7f) return 0;
    *rest = (uint8_t)(p - (rest + 1));
    int32_t call;
    memcpy(&call, image + g->at + 10, 4);
    const uint64_t callee = base + g->at + 14 + (int64_t)call;
    p = put(p, (const uint8_t[]){0x48, 0xb8}, 2);
    p = put(p, &callee, 8);
    p = put(p, (const uint8_t[]){0xff, 0xd0}, 2);
    put_jump(p, base + g->at + g->length);
    return p + 14 <= slot + CFB_TIMING_GATE_THUNK_BYTES;
}

/* [observe;] tick (or last); jae held; count; the window; back after it. held: count; the kept ranges, then `held`;
 * on to `hold`. */
static int put_gate(uint8_t *slot, uint64_t base, const uint8_t *image, const CfbFrameGate *g, const uint8_t *ticks,
                    const uint8_t *observe, const uint64_t *tick_count, const uint64_t *held_count) {
    uint8_t *p = slot, *values = slot + CFB_TIMING_GATE_THUNK_BYTES - 8;
    if (!gate_matches(image, g)) return 1;
    if (g->selected) return put_selected_gate(slot, base, image, g, ticks, tick_count, held_count);
    const int kind = gated_kind(g->at);
    if (kind >= 0) p = put_observe(p, observe, (uint32_t)kind, kGatedObservers[kind - CFB_UI_FIRST_GATED].reg, 0);
    p = put_tick_call(p, ticks + (g->last ? CFB_TIMING_UI_TICK_BYTES : 0));
    p = put(p, (const uint8_t[]){0x73, 0x00}, 2);
    uint8_t *held = p - 1;
    p = put_count(p, tick_count);
    p = put_window(p, base, image, g, 0, g->length, values);
    put_jump(p, base + g->at + g->length);
    p += 14;
    if (p - (held + 1) > 0x7f) return 0;
    *held = (uint8_t)(p - (held + 1));
    p = put_count(p, held_count);
    if (g->bump) {
        uint8_t *window = p;
        p = put_window(p, base, image, g, 0, g->length, values);
        window[g->bump] = (uint8_t)(window[g->bump] + 1);
    }
    for (int k = 0; k < 2 && !g->bump; ++k)
        if (g->keep[k][0] < g->keep[k][1]) p = put_window(p, base, image, g, g->keep[k][0], g->keep[k][1], values);
    if (g->held) p = put(p, g->held, g->held_length);
    put_jump(p, base + g->hold);
    p += 14;
    put_values(values, image, g);
    return p <= values;
}

/* On a tick the update commits (and is observed); on any frame the tween then answers its committed value moved
 * toward the next update's by the time since the tick, the next computed on a copy of the tween. The answer reaches
 * 1.0 only once the committed value has, so the callers' tests of 1.0 fall where the original's do. */
static int put_tween(uint8_t *out, uint64_t base, const uint8_t *image, const uint8_t *tick, const uint8_t *observe,
                     const CfbUiClock *clock) {
    uint8_t *start = out + CFB_TIMING_TWEEN_THUNK_OFFSET, *end = start + CFB_TIMING_TWEEN_THUNK_BYTES;
    uint8_t *values = end - 8, *commit = end - 8 - 2 * 32, *peek = commit + 32, *p = start;
    if (!gate_matches(image, &kTweenGate)) return 1;
    p = put(p, (const uint8_t[]){0xe8}, 1);
    p = put_disp32(p, tick, 0);
    p = put(p, (const uint8_t[]){0x73, 0x00}, 2);
    uint8_t *held = p - 1;
    p = put_count(p, &clock->tween_ticks);
    p = put_observe(p, observe, CFB_UI_TWEEN, kRegNone, 1);
    p = put(p, (const uint8_t[]){0xe8}, 1); /* call commit */
    p = put_disp32(p, commit, 0);
    p = put(p, (const uint8_t[]){0xeb, 0x05}, 2); /* over the peek */
    *held = (uint8_t)(p - (held + 1));
    p = put(p, (const uint8_t[]){0xe8}, 1);
    p = put_disp32(p, peek, 0);
    p = put_count(p, &clock->tween_frames);
    static const uint8_t copy[] = {
        0x48, 0x83, 0xec, 0x38,                         /* sub rsp, 0x38 */
        0xc5, 0xfa, 0x11, 0x44, 0x24, 0x20,             /* vmovss [rsp+0x20], xmm0 */
        0x48, 0x89, 0x7c, 0x24, 0x28,                   /* mov [rsp+0x28], rdi */
        0x48, 0x8b, 0x07, 0x48, 0x89, 0x04, 0x24,       /* the tween's 0x1c bytes onto the stack */
        0x48, 0x8b, 0x47, 0x08, 0x48, 0x89, 0x44, 0x24, 0x08,
        0x48, 0x8b, 0x47, 0x10, 0x48, 0x89, 0x44, 0x24, 0x10,
        0x8b, 0x47, 0x18, 0x89, 0x44, 0x24, 0x18,
        0x48, 0x89, 0xe7, 0xe8,                         /* mov rdi, rsp; call commit */
    };
    p = put(p, copy, sizeof(copy));
    p = put_disp32(p, commit, 0);
    /* mov rdi, [rsp+0x28]; vmovss xmm1, [rsp+0x20]; vsubss xmm0, xmm0, xmm1; vmulss xmm0, xmm0, [rip+alpha] */
    p = put(p, (const uint8_t[]){0x48, 0x8b, 0x7c, 0x24, 0x28, 0xc5, 0xfa, 0x10, 0x4c, 0x24, 0x20, 0xc5, 0xfa, 0x5c, 0xc1,
                                 0xc5, 0xfa, 0x59, 0x05}, 19);
    p = put_disp32(p, (const uint8_t *)&clock->alpha, 0);
    /* vaddss xmm0, xmm0, xmm1; vminss xmm0, xmm0, [rip+below one] */
    p = put(p, (const uint8_t[]){0xc5, 0xfa, 0x58, 0xc1, 0xc5, 0xfa, 0x5d, 0x05}, 8);
    p = put_disp32(p, values + 4, 0);
    /* vmaxss xmm0, xmm0, xmm1; add rsp, 0x38; ret */
    p = put(p, (const uint8_t[]){0xc5, 0xfa, 0x5f, 0xc1, 0x48, 0x83, 0xc4, 0x38, 0xc3}, 9);
    if (p > commit) return 0;
    p = put_window(commit, base, image, &kTweenGate, 0, kTweenGate.length, values);
    put_jump(p, base + kTweenUpdate + kTweenSpan);
    p = put(peek, kTweenHeld, sizeof(kTweenHeld));
    put_jump(p, base + kTweenReturn);
    put_values(values, image, &kTweenGate);
    const float below_one = 0x1.fffffep-1f;
    memcpy(values + 4, &below_one, 4);
    return 1;
}

/* eax = the banner's frames x 30 / hz, then the replaced loads. */
static int put_banner_fade(uint8_t *out, uint64_t base, int hz) {
    uint8_t *start = out + CFB_TIMING_READER_THUNK_OFFSET, *p = start;
    const uint64_t table = base + kBannerFadeTable;
    /* mov eax, [rbx+0x14]; imul eax, eax, 30; xor edx, edx; mov ecx, hz; div ecx; mov rdi, [rbx+8]; movabs r8, table */
    p = put(p, (const uint8_t[]){0x8b, 0x43, 0x14, 0x6b, 0xc0, 0x1e, 0x31, 0xd2, 0xb9}, 9);
    p = put32(p, (uint32_t)hz);
    p = put(p, (const uint8_t[]){0xf7, 0xf1, 0x48, 0x8b, 0x7b, 0x08, 0x49, 0xb8}, 8);
    p = put(p, &table, 8);
    put_jump(p, base + kBannerFadeRead + kBannerFadeSpan);
    return p + 14 <= start + CFB_TIMING_READER_THUNK_BYTES;
}

/* tick; the offset of cfb_timing_ui_slide into xmm0, every other register, the vector state and the red zone kept;
 * back to the original's clamp, which stores it and ends the slide. Flags are dead there. */
static int put_slides(uint8_t *out, uint64_t base, const uint8_t *image, const uint8_t *tick, const CfbUiClock *clock) {
    static const short *const codes[2] = {kSlideInCode, kSlideOutCode};
    static const size_t counts[2] = {COUNT(kSlideInCode), COUNT(kSlideOutCode)};
    uint8_t *call = out + CFB_TIMING_SLIDE_THUNK_OFFSET;
    if (put_host_call(call, (const uint8_t *)clock, (uint64_t)(uintptr_t)cfb_timing_ui_slide, 0) >
        call + CFB_TIMING_UI_CALL_BYTES)
        return 0;
    for (uint32_t sliding_out = 0; sliding_out < 2; ++sliding_out) {
        uint8_t *slot = call + CFB_TIMING_UI_CALL_BYTES + sliding_out * CFB_TIMING_SLIDE_THUNK_BYTES, *p = slot;
        if (!cfb_pattern_at(image, UINT64_MAX, kSlideWindows[sliding_out], codes[sliding_out], counts[sliding_out]))
            continue;
        p = put_tick_call(p, tick);
        /* lea rsp, [rsp-0x80]; push rdi; push rsi; push r11; mov rdi, r15; mov esi, out; lea r11, [rip+clock] */
        p = put(p, (const uint8_t[]){0x48, 0x8d, 0x64, 0x24, 0x80, 0x57, 0x56, 0x41, 0x53, 0x4c, 0x89, 0xff, 0xbe}, 13);
        p = put32(p, sliding_out);
        p = put(p, (const uint8_t[]){0x4c, 0x8d, 0x1d}, 3);
        p = put_disp32(p, (const uint8_t *)clock, 0);
        p = put(p, (const uint8_t[]){0xe8}, 1);
        p = put_disp32(p, call, 0);
        /* pop r11; pop rsi; pop rdi; lea rsp, [rsp+0x80]; vmovss xmm0, [rip+value] */
        p = put(p, (const uint8_t[]){0x41, 0x5b, 0x5e, 0x5f, 0x48, 0x8d, 0xa4, 0x24, 0x80, 0, 0, 0, 0xc5, 0xfa, 0x10, 0x05},
                16);
        p = put_disp32(p, (const uint8_t *)&clock->slide_value, 0);
        put_jump(p, base + kSlideWindows[sliding_out] + 14);
        if (p + 14 > slot + CFB_TIMING_SLIDE_THUNK_BYTES) return 0;
    }
    return 1;
}


/* The sites of the kinds with their own: the pad module's, the tween's and the system sound's entries and the options
 * fade's step (rdi holds the object or the sound), the dialog's and the Autoplay panel's updates just before their
 * state dispatch, where r15 holds the object their entry fetched (rdi there is their task). */
static const short kPadEntryCode[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x50,0x48,0x8d,0x0d,0xff,0xba,0xbd,0};
/* mov rax, [r12+8]; mov [rbp-0x50], rax; mov eax, [r15+8]; cmp rax, 6 */
static const short kDialogStateCode[] = {0x49,0x8b,0x44,0x24,0x08,0x48,0x89,0x45,0xb0,0x41,0x8b,0x47,0x08,0x48,0x83,0xf8,
                                         0x06};
/* mov eax, [r15+0x1c]; cmp rax, 4; ja over the state table */
static const short kAutoplayStateCode[] = {0x41,0x8b,0x47,0x1c,0x48,0x83,0xf8,0x04,0x0f,0x87,0x49,0x04,0,0};
static const short kFadeEntryCode[] = {0x8b,0x87,0x30,0x01,0,0,0x48,0x83,0xf8,0x05,0x0f,0x87,0xa3,0,0,0,0x48,0x8d,0x0d,0x95,
                                       0xe4,0x54,0};
/* The system sound routine itself (menus also call it directly), edi the sound: its prologue to mov edi, 3 */
static const short kSoundEntryCode[] = {0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x41,0x89,0xfe,0x89,0xf3,0xbf,0x03,0,0,0};
static const CfbFrameGate kObserved[CFB_UI_FIRST_GATED] = {
    [CFB_UI_PAD] = {.name = "probe: pad repeat", .at = 0x169c20, .length = 17, .lea = 10, .code = kPadEntryCode,
                    .count = (uint8_t)COUNT(kPadEntryCode)},
    [CFB_UI_TWEEN] = {.name = "probe: tween", .at = kTweenUpdate, .length = kTweenSpan, .rip = {5},
                      .code = kTweenUpdateCode, .count = (uint8_t)COUNT(kTweenUpdateCode)},
    [CFB_UI_DIALOG] = {.name = "probe: dialog", .at = 0xa3ad5, .length = 17, .code = kDialogStateCode,
                       .count = (uint8_t)COUNT(kDialogStateCode)},
    [CFB_UI_AUTOPLAY] = {.name = "probe: Autoplay panel", .at = 0x2f6cad, .length = 14, .branch = {8},
                         .code = kAutoplayStateCode, .count = (uint8_t)COUNT(kAutoplayStateCode)},
    [CFB_UI_FADE] = {.name = "probe: options fade", .at = kFadeStep, .length = 23, .branch = {10}, .lea = 16,
                     .code = kFadeEntryCode, .count = (uint8_t)COUNT(kFadeEntryCode)},
    [CFB_UI_SOUND] = {.name = "probe: system sound", .at = 0x33b470, .length = 17,
                      .code = kSoundEntryCode, .count = (uint8_t)COUNT(kSoundEntryCode)},
    [CFB_UI_SAVE_LIST] = {.name = "probe: save list", .at = 0x32e5a5, .length = 16, .branch = {7},
                          .code = kSaveList, .count = (uint8_t)COUNT(kSaveList)},
};
static const uint8_t kObservedReg[CFB_UI_FIRST_GATED] = {[CFB_UI_DIALOG] = kRegR15, [CFB_UI_AUTOPLAY] = kRegR15,
                                                         [CFB_UI_SAVE_LIST] = kRegRbx};

static const CfbFrameGate *observed_window(uint32_t kind) {
    if (kind < CFB_UI_FIRST_GATED) return &kObserved[kind];
    if (kind >= CFB_UI_OBSERVED) return NULL;
    for (size_t i = 0; i < COUNT(kFrameGates); ++i)
        if (kFrameGates[i].at == kGatedObservers[kind - CFB_UI_FIRST_GATED].gate) return &kFrameGates[i];
    return NULL;
}

static int observed_reg(uint32_t kind) {
    return kind < CFB_UI_FIRST_GATED ? kObservedReg[kind] : kGatedObservers[kind - CFB_UI_FIRST_GATED].reg;
}

/* ---- Widget animations: the shared widget tween, per-frame float steps and frame counters ---- */

float cfb_timing_step_value(size_t cell) {
    float value = 0.0f;
    if (cell < COUNT(kStepValues)) memcpy(&value, &kStepValues[cell], 4);
    return value;
}

_Static_assert(COUNT(kStepValues) == CFB_TIMING_STEP_CELLS, "a cell for each step value");
_Static_assert(CFB_TIMING_RATE_BYTES + 4 * CFB_TIMING_STEP_CELLS <= CFB_TIMING_CONSTANT_BYTES, "the cells fit");

void cfb_timing_ui_cells(uint8_t *thunk, float *cells) {
    CfbUiClock *clock = (CfbUiClock *)(void *)(thunk + CFB_TIMING_UI_CLOCK_OFFSET);
    const float ticks = (float)CFB_TIMING_HZ / (float)clock->hz;
    for (size_t i = 0; i < CFB_TIMING_STEP_CELLS; ++i) cells[i] = cfb_timing_step_value(i) * ticks;
    clock->cells = cells;
}

static void widget_run(CfbUiClock *clock, const uint8_t *tween, uint16_t frame, uint16_t length) {
    const uint64_t at = (uint64_t)(uintptr_t)tween;
    uint32_t run = CFB_TIMING_WIDGET_RUNS;
    for (uint32_t i = 0; i < CFB_TIMING_WIDGET_RUNS; ++i)
        if (clock->widget_runs[i].tween == at) run = i;
    if (!frame) {
        if (run == CFB_TIMING_WIDGET_RUNS) run = clock->widget_next++ % CFB_TIMING_WIDGET_RUNS;
        clock->widget_runs[run].tween = at;
        clock->widget_runs[run].start = clock->seconds;
    } else if (frame == length && run < CFB_TIMING_WIDGET_RUNS) {
        ++clock->widget_done;
        clock->widget_measured += clock->seconds - clock->widget_runs[run].start;
        clock->widget_expected += (double)length / CFB_TIMING_HZ;
        clock->widget_runs[run].tween = 0;
    }
}

/* Tween: +0 mode (1 and 2 write +0x18 and +0x1c, 3 writes +0x18), +2 length, +4 frame, +6 delay. Byte +1 is padding
 * the game never writes: a tick leaves there the frame it advanced to. */
CFB_GUEST_ABI uint32_t cfb_timing_ui_tween(uint8_t *tween, CfbUiClock *clock, CfbWidgetTween original) {
    uint16_t length, frame, delay;
    memcpy(&length, tween + 2, 2);
    memcpy(&frame, tween + 4, 2);
    memcpy(&delay, tween + 6, 2);
    if (clock->first & 1u) {
        ++clock->widget_ticks;
        if (!delay && length) widget_run(clock, tween, frame, length);
        tween[1] = !delay && frame < length ? (uint8_t)(frame + 1) : (uint8_t)~frame;
        return original(tween);
    }
    ++clock->widget_frames;
    const int advanced = !delay && frame && tween[1] == (uint8_t)frame;
    const uint8_t mode = tween[0];
    if (mode >= 1 && mode <= 3 && length) {
        uint8_t copy[0x20] = {0};
        const size_t size = mode == 3 ? 0x1c : 0x20;
        memcpy(copy, tween, size);
        const uint32_t scale = UINT16_MAX / length;
        const float at = advanced ? (float)(frame - 1) + clock->alpha : (float)frame;
        const uint16_t fine_length = (uint16_t)(length * scale), none = 0;
        const uint16_t fine_frame = (uint16_t)(at * (float)scale + 0.5f);
        memcpy(copy + 2, &fine_length, 2);
        memcpy(copy + 4, &fine_frame, 2);
        memcpy(copy + 6, &none, 2);
        original(copy);
        memcpy(tween + 0x18, copy + 0x18, size - 0x18);
    }
    return delay || frame < length || advanced;
}

enum { kWidgetTween = 0x10300, kWidgetTweenSpan = 17, kWidgetTweenCalls = 26, kBaseCounter = 0xf5, kBaseState = 0x14b,
       kBaseSpan = 14 };
static const short kWidgetTweenCode[] = {0x55,0x48,0x89,0xe5,0x53,0x50,0x48,0x89,0xfb,0x31,0xff,0x31,0xf6,0x0f,0xb7,0x43,
                                         0x04};
/* call time; test [rax+0x11], 4; jne; inc [rbx+0xc or 8] */
static const short kBaseCounterCode[] = {0xe8,0x56,0xdd,0x0d,0,0xf6,0x40,0x11,0x04,0x75,0x03,0xff,0x43,0x0c};
static const short kBaseStateCode[] = {0xe8,0x00,0xdd,0x0d,0,0xf6,0x40,0x11,0x04,0x75,0x03,0xff,0x43,0x08};

/* A widget's frames-in-state test that acts at one value: a value now lasts several frames, so it acts on its 30 Hz
 * tick. `other` is where an unequal value goes, `equal` where a matching one goes. */
enum { kTestCall, kTestJump, kTestTail, kTestSwitch };
typedef struct {
    uint32_t at;
    uint8_t length, shape;
    uint32_t equal, other;
    const short *code;
} CfbCounterTest;
static const short kTest30fe3[] = {0x83,0x7b,0x08,0x08,0x75,0x74,0x4c,0x8d,0xb3,0x68,0x08,0,0,0xe8,0x5b,0xce,0x0a,0};
static const short kTest310ef[] = {0x83,0x7b,0x08,0x08,0x75,0x74,0x4c,0x8d,0xb3,0x68,0x08,0,0,0xe8,0x4f,0xcd,0x0a,0};
static const short kTest32ee1b[] = {0x83,0x7b,0x08,0x08,0x75,0x74,0x4c,0x8d,0xb3,0x68,0x0a,0,0,0xe8,0x23,0xf0,0xda,0xff};
static const short kTest36a05[] = {0x8b,0x43,0x08,0x83,0xf8,0x50,0x0f,0x84,0x74,0xff,0xff,0xff,0xeb,0x80};
static const short kTest14ad2[] = {0x41,0x8b,0x46,0x08,0x48,0x83,0xf8,0x04,0x0f,0x84,0x64,0x01,0,0};
static const short kTest32ebd9[] = {0x8b,0x43,0x08,0x83,0xf8,0x05,0x74,0x76,0x85,0xc0,0x0f,0x85,0xf0,0,0,0};
static const CfbCounterTest kCounterTests[CFB_TIMING_COUNTER_TESTS] = {
    {0x30fe3, 18, kTestCall, 0, 0x3105d, kTest30fe3},
    {0x310ef, 18, kTestCall, 0, 0x31169, kTest310ef},
    {0x32ee1b, 18, kTestCall, 0, 0x32ee95, kTest32ee1b},
    {0x36a05, 14, kTestJump, 0x36985, 0x36993, kTest36a05},
    {0x14ad2, 14, kTestTail, 0x14c44, 0x14ae0, kTest14ad2},
    {0x32ebd9, 16, kTestSwitch, 0x32ec57, 0x32ecd9, kTest32ebd9},
};

/* Steps that read a register or a field: the window runs with its own instructions, and the step between
 * vmulss/vdivss by the frame's time in 30 Hz updates. x + v t is (x / t + v) t; x - v t likewise. */
enum { kMul = 0x59, kDiv = 0x5e };
typedef struct {
    CfbFrameGate window;
    struct {
        uint8_t at, op, reg;
    } scales[6];
} CfbScaledWindow;
static const short kBoxGrow[] = {0xc5,0xfa,0x10,0x53,0x1c,0xc5,0xea,0x58,0x53,0x14,0xc5,0xf8,0x2e,0x15,ANY,ANY,ANY,ANY,
                                 0xc5,0xfa,0x11,0x53,0x14};
static const short kBoxShrink[] = {0xc5,0xfa,0x10,0x53,0x14,0xc5,0xea,0x5c,0x5b,0x1c,0xc5,0xfa,0x10,0x15,ANY,ANY,ANY,ANY};
static const short kScrollStep[] = {0xc4,0xc1,0x7a,0x10,0x46,0x1c,0xc4,0xc1,0x7a,0x58,0x46,0x20,0xc4,0xc1,0x7a,0x11,0x46,
                                    0x20};
static const short kSpringFirst[] = {0xc5,0xfa,0x10,0x57,0x18,0xc5,0xfa,0x10,0x47,0x24,0xc5,0xd0,0x57,0xed,0xc5,0xea,
                                     0x58,0x1f,0xc5,0xe2,0x58,0x25,ANY,ANY,ANY,ANY,0xc5,0xfa,0x11,0x1f,0xc5,0xfa,0x58,
                                     0x4f,0x0c,0xc5,0xf8,0x2e,0xec,0xc5,0xfa,0x11,0x4f,0x0c};
static const short kSpringSecond[] = {0xc5,0xfa,0x10,0x57,0x1c,0xc5,0xfa,0x10,0x47,0x28,0xc5,0xd0,0x57,0xed,0xc5,0xea,
                                      0x58,0x5f,0x04,0xc5,0xe2,0x58,0x25,ANY,ANY,ANY,ANY,0xc5,0xfa,0x11,0x5f,0x04,0xc5,
                                      0xfa,0x58,0x4f,0x10,0xc5,0xf8,0x2e,0xec,0xc5,0xfa,0x11,0x4f,0x10};
static const short kSpringThird[] = {0xc5,0xfa,0x10,0x57,0x20,0xc5,0xfa,0x10,0x47,0x2c,0xc5,0xd0,0x57,0xed,0xc5,0xea,
                                     0x58,0x5f,0x08,0xc5,0xe2,0x58,0x25,ANY,ANY,ANY,ANY,0xc5,0xfa,0x11,0x5f,0x08,0xc5,
                                     0xfa,0x58,0x4f,0x14,0xc5,0xf8,0x2e,0xec,0xc5,0xfa,0x11,0x4f,0x14};
static const short kSlideAway[] = {0xc5,0xfa,0x11,0x47,0x0c,0x8b,0x07,0x83,0xf8,0x02,0x74,0x23,0x83,0xf8,0x01,0x75,0x39,
                                   0xc5,0xfa,0x10,0x4f,0x04,0xc5,0xfa,0x10,0x15,ANY,ANY,ANY,ANY,0xc5,0xf2,0x5c,0xc0,0xc5,
                                   0xf8,0x2e,0xd0};
static const short kListRise[] = {0xc5,0xfa,0x5c,0xc1,0xc5,0xfa,0x11,0x8b,0x34,0x04,0,0,0xc5,0xf8,0x2e,0xd0,0xc5,0xfa,0x11,
                                  0x83,0x30,0x04,0,0};
static const short kListFall[] = {0xc5,0xfa,0x11,0x83,0x34,0x04,0,0,0xc5,0xfa,0x58,0x83,0x30,0x04,0,0};
static const short kParticleDrop[] = {0xc5,0xfa,0x11,0x4f,0x20,0xc5,0xfa,0x5c,0xc1,0xc5,0xea,0x58,0x5f,0x1c};
static const short kBounce[] = {0xc4,0xc1,0x7a,0x11,0x87,0xa0,0x4d,0x34,0,0xc4,0xc1,0x7a,0x58,0x87,0xa4,0x4d,0x34,0};
static const short kRankUp[] = {0xc5,0xf2,0x5e,0xc0,0xc5,0xfa,0x58,0x43,0x4c,0xc5,0xf8,0x2e,0xc1,0xc5,0xfa,0x11,0x43,0x4c};
static const short kRankDown[] = {0xc5,0xf2,0x5e,0xc0,0xc5,0xf0,0x57,0xc9,0xc5,0xfa,0x58,0x43,0x4c,0xc5,0xf8,0x2e,0xc8,
                                  0xc5,0xfa,0x11,0x43,0x4c};
static const short kSeaDrift[] = {0xb0,0x01,0xb9,0x20,0,0,0,0xc5,0xfa,0x58,0x15,ANY,ANY,ANY,ANY,0xc5,0xf2,0x5c,0xc2,0xc5,
                                  0xfa,0x11,0x53,0x04,0xc5,0xea,0x58,0xc9};
static const short kSeaRise[] = {0xc5,0xea,0x58,0x24,0x0b,0xc5,0xfa,0x10,0x5c,0x0b,0xfc,0xc5,0xfa,0x11,0x24,0x0b,0xc5,0xda,
                                 0x58,0x64,0x0b,0xf4};
static const short kSaveFadeOutStep[] = {0xc4,0xc1,0x7a,0x58,0x8e,0x84,0x0b,0,0,0xc4,0xc1,0x7a,0x11,0x8e,0x84,0x0b,0,0};
static const short kSaveFadeInStep[] = {0xc4,0xc1,0x72,0x58,0x86,0x84,0x0b,0,0,0xc4,0xc1,0x7a,0x11,0x86,0x84,0x0b,0,0};
#define WINDOW(what, at_, code_) \
    .window = {.name = "timing: " what, .at = at_, .length = (uint8_t)COUNT(code_), .code = code_, \
               .count = (uint8_t)COUNT(code_)
static const CfbScaledWindow kScaledWindows[CFB_TIMING_STEP_WINDOWS] = {
    {WINDOW("box opening", 0x60db, kBoxGrow), .rip = {10}}, .scales = {{5, kMul, 2}}},
    {WINDOW("box closing", 0x6104, kBoxShrink), .rip = {10}}, .scales = {{5, kDiv, 2}, {10, kMul, 3}}},
    {WINDOW("scroll step", 0x6d48, kScrollStep)}, .scales = {{6, kMul, 0}}},
    {WINDOW("scroll step", 0x6e09, kScrollStep)}, .scales = {{6, kMul, 0}}},
    {WINDOW("spring", 0xdfe0, kSpringFirst), .rip = {18}},
     .scales = {{14, kMul, 2}, {18, kDiv, 2}, {30, kMul, 0}, {35, kDiv, 0}}},
    {WINDOW("spring", 0xe08b, kSpringSecond), .rip = {19}},
     .scales = {{14, kMul, 2}, {19, kDiv, 2}, {32, kMul, 0}, {37, kDiv, 0}}},
    {WINDOW("spring", 0xe139, kSpringThird), .rip = {19}},
     .scales = {{14, kMul, 2}, {19, kDiv, 2}, {32, kMul, 0}, {37, kDiv, 0}}},
    {WINDOW("slide away", 0x2875d, kSlideAway), .rip = {22}, .branch = {10, 15}}, .scales = {{5, kMul, 0}}},
    {WINDOW("list rise", 0xc4dc, kListRise)}, .scales = {{0, kMul, 1}, {4, kDiv, 1}}},
    {WINDOW("list fall", 0xc53b, kListFall)}, .scales = {{8, kMul, 0}}},
    {WINDOW("particle drop", 0x3e7a7, kParticleDrop)}, .scales = {{5, kMul, 1}, {9, kDiv, 1}}},
    {WINDOW("bounce", 0x35f2c, kBounce)}, .scales = {{9, kMul, 0}}},
    {WINDOW("entry reveal", 0x2d691, kRankUp)}, .scales = {{4, kMul, 0}}},
    {WINDOW("entry hide", 0x2d811, kRankDown)}, .scales = {{4, kMul, 0}}},
    {WINDOW("sea drift", 0x29509, kSeaDrift), .rip = {7}},
     .scales = {{7, kDiv, 0}, {15, kMul, 2}, {15, kMul, 2}, {19, kDiv, 2}, {24, kMul, 2}}},
    {WINDOW("sea rise", 0x29542, kSeaRise)}, .scales = {{0, kMul, 2}, {5, kDiv, 2}, {16, kMul, 4}}},
    {WINDOW("save fade out", 0x334561, kSaveFadeOutStep)}, .scales = {{0, kMul, 0}, {9, kDiv, 0}}},
    {WINDOW("save fade in", 0x3345c2, kSaveFadeInStep)}, .scales = {{0, kMul, 1}, {9, kDiv, 1}}},
};

static uint8_t *step_slot(uint8_t *out, size_t index) {
    uint8_t *windows = out + CFB_TIMING_STEP_THUNK_OFFSET + 256;
    return index < CFB_TIMING_STEP_WINDOWS
               ? windows + index * CFB_TIMING_STEP_WINDOW_BYTES
               : windows + CFB_TIMING_STEP_WINDOWS * CFB_TIMING_STEP_WINDOW_BYTES +
                     (index - CFB_TIMING_STEP_WINDOWS) * CFB_TIMING_COUNTER_TEST_BYTES;
}
static uint8_t *tween_slot(uint8_t *out) { return out + CFB_TIMING_STEP_THUNK_OFFSET; }
static uint8_t *pad_clock_slot(uint8_t *out) { return out + CFB_TIMING_STEP_THUNK_OFFSET + 128; }
static uint8_t *base_counter_slot(uint8_t *out, int state) {
    return step_slot(out, CFB_TIMING_STEP_WINDOWS + CFB_TIMING_COUNTER_TESTS) + 96 * state;
}

static uint8_t *put_scale(uint8_t *p, uint8_t op, uint8_t reg, const float *ticks) {
    p = put(p, (const uint8_t[]){0xc5, (uint8_t)(0x80 | ((~reg & 0xf) << 3) | 2), op, (uint8_t)((reg << 3) | 5)}, 4);
    return put_disp32(p, (const uint8_t *)ticks, 0);
}

static int put_scaled_window(uint8_t *slot, uint64_t base, const uint8_t *image, const CfbScaledWindow *w,
                             const float *ticks) {
    uint8_t *values = slot + CFB_TIMING_STEP_WINDOW_BYTES - 8, *p = slot;
    size_t from = 0;
    if (!gate_matches(image, &w->window)) return 1;
    for (size_t i = 0; i < COUNT(w->scales) && w->scales[i].op; ++i) {
        p = put_window(p, base, image, &w->window, from, w->scales[i].at, values);
        p = put_scale(p, w->scales[i].op, w->scales[i].reg, ticks);
        from = w->scales[i].at;
    }
    p = put_window(p, base, image, &w->window, from, w->window.length, values);
    put_jump(p, base + w->window.at + w->window.length);
    put_values(values, image, &w->window);
    return p + 14 <= values;
}

/* Near jcc or jmp whose target is set by `land`. */
static uint8_t *put_near(uint8_t *p, uint8_t condition, uint8_t **at) {
    if (condition) p = put(p, (const uint8_t[]){0x0f, condition}, 2);
    else p = put(p, (const uint8_t[]){0xe9}, 1);
    *at = p;
    return put32(p, 0);
}
static void land(uint8_t *at, const uint8_t *target) { put_disp32(at, target, 0); }

static int put_counter_test(uint8_t *slot, uint64_t base, const uint8_t *image, const CfbCounterTest *t,
                            const uint8_t *tick) {
    uint8_t *p = slot, *unequal, *early;
    if (!cfb_pattern_at(image, UINT64_MAX, t->at, t->code, t->length)) return 1;
    const size_t compare = t->shape == kTestCall ? 4 : t->shape == kTestTail ? 8 : 6;
    p = put(p, image + t->at, compare);
    p = put_near(p, 0x85, &unequal);
    p = put_tick_call(p, tick);
    p = put_near(p, 0x83, &early);
    if (t->shape == kTestCall) {
        int32_t call;
        memcpy(&call, image + t->at + 14, 4);
        const uint64_t callee = base + t->at + 18 + (int64_t)call;
        p = put(p, image + t->at + 6, 7); /* lea r14, [rbx + ...] */
        p = put(p, (const uint8_t[]){0x48, 0xb8}, 2);
        p = put(p, &callee, 8);
        p = put(p, (const uint8_t[]){0xff, 0xd0}, 2);
        put_jump(p, base + t->at + t->length);
        p += 14;
        land(unequal, p);
        land(early, p);
        put_jump(p, base + t->other);
        p += 14;
    } else {
        put_jump(p, base + t->equal);
        p += 14;
        land(unequal, p);
        land(early, p);
        if (t->shape == kTestSwitch) {
            uint8_t *zero;
            p = put(p, (const uint8_t[]){0x85, 0xc0}, 2);
            p = put_near(p, 0x84, &zero);
            put_jump(p, base + t->other);
            p += 14;
            land(zero, p);
            put_jump(p, base + t->at + t->length);
        } else {
            put_jump(p, base + t->other);
        }
        p += 14;
    }
    return p <= slot + CFB_TIMING_COUNTER_TEST_BYTES;
}

/* The widget base counts frames in state: entering a state counts at once, as the original's first update, and then a
 * 30 Hz tick. */
static int put_base_counter(uint8_t *slot, uint64_t base, const uint8_t *image, uint32_t at, const short *code,
                            const uint8_t *tick) {
    uint8_t *p = slot, *enter, *wait, *paused;
    if (!cfb_pattern_at(image, UINT64_MAX, at, code, kBaseSpan)) return 1;
    int32_t call;
    memcpy(&call, image + at + 1, 4);
    const uint64_t time = base + at + 5 + (int64_t)call;
    p = put(p, (const uint8_t[]){0x83, 0x7b, image[at + 13], 0x00}, 4); /* cmp dword [rbx+n], 0 */
    p = put_near(p, 0x84, &enter);
    p = put_tick_call(p, tick);
    p = put_near(p, 0x83, &wait);
    land(enter, p);
    p = put(p, (const uint8_t[]){0x48, 0xb8}, 2);
    p = put(p, &time, 8);
    p = put(p, (const uint8_t[]){0xff, 0xd0, 0xf6, 0x40, 0x11, 0x04}, 6);
    p = put_near(p, 0x85, &paused);
    p = put(p, image + at + 11, 3);
    land(wait, p);
    land(paused, p);
    put_jump(p, base + at + kBaseSpan);
    return p + 14 <= slot + 96;
}

static int put_step_thunks(uint8_t *out, uint64_t base, const uint8_t *image, const uint8_t *tick,
                           const uint8_t *observe, const CfbUiClock *clock) {
    uint8_t *slot = tween_slot(out), *p = slot;
    if (cfb_pattern_at(image, UINT64_MAX, kWidgetTween, kWidgetTweenCode, COUNT(kWidgetTweenCode))) {
        const uint64_t host = (uint64_t)(uintptr_t)cfb_timing_ui_tween;
        p = put(p, (const uint8_t[]){0xe8}, 1);
        p = put_disp32(p, tick, 0);
        p = put(p, (const uint8_t[]){0x48, 0x8d, 0x35}, 3); /* lea rsi, [rip+clock] */
        p = put_disp32(p, (const uint8_t *)clock, 0);
        const uint8_t *original = p + 23; /* rip-relative: the page may be built away from where it runs */
        p = put(p, (const uint8_t[]){0x48, 0x8d, 0x15}, 3); /* lea rdx, [rip+original] */
        p = put_disp32(p, original, 0);
        p = put(p, (const uint8_t[]){0x48, 0xb8}, 2); /* movabs rax, host; jmp rax */
        p = put(p, &host, 8);
        p = put(p, (const uint8_t[]){0xff, 0xe0}, 2);
        p = put(p, (const uint8_t[]){0xcc, 0xcc, 0xcc, 0xcc}, 4);
        p = put(p, image + kWidgetTween, kWidgetTweenSpan);
        put_jump(p, base + kWidgetTween + kWidgetTweenSpan);
        if (p + 14 > slot + 128) return 0;
    }
    slot = pad_clock_slot(out);
    const CfbFrameGate *pad = &kObserved[CFB_UI_PAD];
    if (gate_matches(image, pad)) {
        uint8_t *values = slot + 128 - 8;
        p = put(slot, (const uint8_t[]){0xe8}, 1);
        p = put_disp32(p, tick, 0);
        p = put_observe(p, observe, CFB_UI_PAD, kRegNone, 0);
        p = put_window(p, base, image, pad, 0, pad->length, values);
        put_jump(p, base + pad->at + pad->length);
        if (p + 14 > values) return 0;
    }
    for (size_t i = 0; i < COUNT(kScaledWindows); ++i)
        if (!put_scaled_window(step_slot(out, i), base, image, &kScaledWindows[i], &clock->ticks)) return 0;
    for (size_t i = 0; i < COUNT(kCounterTests); ++i)
        if (!put_counter_test(step_slot(out, CFB_TIMING_STEP_WINDOWS + i), base, image, &kCounterTests[i], tick))
            return 0;
    return put_base_counter(base_counter_slot(out, 0), base, image, kBaseCounter, kBaseCounterCode, tick) &&
           put_base_counter(base_counter_slot(out, 1), base, image, kBaseState, kBaseStateCode, tick);
}

static int step_site_matches(const uint8_t *image, uint64_t size, const CfbStepSite *site) {
    if (site->at + 8u > size || memcmp(image + site->at, site->head, 4)) return 0;
    const uint64_t target = cfb_rel32_target(image, size, site->at, 8);
    return size >= 4 && target <= size - 4 && !memcmp(image + target, &kStepValues[site->cell], 4);
}

static int verify_widgets(const uint8_t *image, uint64_t size) {
    for (size_t i = 0; i < COUNT(kStepSites); ++i)
        if (!step_site_matches(image, size, &kStepSites[i])) return 0;
    for (size_t i = 0; i < COUNT(kScaledWindows); ++i)
        if (!gate_valid(image, size, &kScaledWindows[i].window)) return 0;
    for (size_t i = 0; i < COUNT(kCounterTests); ++i)
        if (!cfb_pattern_at(image, size, kCounterTests[i].at, kCounterTests[i].code, kCounterTests[i].length)) return 0;
    return cfb_pattern_at(image, size, kBaseCounter, kBaseCounterCode, kBaseSpan) &&
           cfb_pattern_at(image, size, kBaseState, kBaseStateCode, kBaseSpan) &&
           cfb_pattern_at(image, size, kWidgetTween, kWidgetTweenCode, COUNT(kWidgetTweenCode)) &&
           count_calls(image, size, kWidgetTween) == kWidgetTweenCalls && gate_valid(image, size, &kObserved[CFB_UI_PAD]);
}

static int add_widgets(CfbPatchSet *set, const uint8_t *image, uint64_t thunk, uint64_t constants, char *error,
                       size_t error_size) {
    uint8_t *page = (uint8_t *)(uintptr_t)thunk;
    if (!constants) return fail(error, error_size, "timing: no step cells for the widget animations");
    for (size_t i = 0; i < COUNT(kStepSites); ++i) {
        const CfbStepSite *site = &kStepSites[i];
        uint8_t displacement[4];
        put_rel32(displacement, site->at + 8u, constants + CFB_TIMING_RATE_BYTES + 4u * site->cell);
        if (!cfb_patch_add(set, "timing: widget step", site->at + 4u, image + site->at + 4, displacement, 4, error,
                           error_size))
            return 0;
    }
    for (size_t i = 0; i < COUNT(kScaledWindows); ++i)
        if (!add_jump(set, kScaledWindows[i].window.name, image, kScaledWindows[i].window.at,
                      kScaledWindows[i].window.length, (uint64_t)(uintptr_t)step_slot(page, i), error, error_size))
            return 0;
    for (size_t i = 0; i < COUNT(kCounterTests); ++i)
        if (!add_jump(set, "timing: widget state frame", image, kCounterTests[i].at, kCounterTests[i].length,
                      (uint64_t)(uintptr_t)step_slot(page, CFB_TIMING_STEP_WINDOWS + i), error, error_size))
            return 0;
    return add_jump(set, "timing: widget frame counter", image, kBaseCounter, kBaseSpan,
                    (uint64_t)(uintptr_t)base_counter_slot(page, 0), error, error_size) &&
           add_jump(set, "timing: widget state counter", image, kBaseState, kBaseSpan,
                    (uint64_t)(uintptr_t)base_counter_slot(page, 1), error, error_size) &&
           add_jump(set, "timing: widget tween", image, kWidgetTween, kWidgetTweenSpan,
                    (uint64_t)(uintptr_t)tween_slot(page), error, error_size) &&
           add_jump(set, "timing: interface clock", image, kObserved[CFB_UI_PAD].at, kObserved[CFB_UI_PAD].length,
                    (uint64_t)(uintptr_t)pad_clock_slot(page), error, error_size);
}

static int put_ui_thunks(uint8_t *out, uint64_t base, const uint8_t *image, const CfbTimingSites *s, int hz) {
    CfbUiClock *clock = (CfbUiClock *)(void *)(out + CFB_TIMING_UI_CLOCK_OFFSET);
    memset(clock, 0, sizeof(*clock));
    clock->key = UINT32_MAX;
    clock->hz = hz;
    clock->ticks = (float)CFB_TIMING_HZ / (float)hz;
    uint8_t *advance = out + CFB_TIMING_UI_CALL_OFFSET, *observe = advance + CFB_TIMING_UI_CALL_BYTES;
    uint8_t *ticks = out + CFB_TIMING_UI_TICK_OFFSET;
    const uint8_t *at = (const uint8_t *)clock;
    if (put_host_call(advance, at, (uint64_t)(uintptr_t)cfb_timing_ui_frame, 1) > observe ||
        put_host_call(observe, at, (uint64_t)(uintptr_t)ui_observed, 0) > observe + CFB_TIMING_UI_CALL_BYTES ||
        put_tick(ticks, base + s->framework, advance, at, 0) > ticks + CFB_TIMING_UI_TICK_BYTES ||
        put_tick(ticks + CFB_TIMING_UI_TICK_BYTES, base + s->framework, advance, at, 1) >
            ticks + 2 * CFB_TIMING_UI_TICK_BYTES ||
        !put_tween(out, base, image, ticks, observe, clock) || !put_pad_thunks(out, base, hz, ticks, clock) ||
        !put_banner_fade(out, base, hz) || !put_slides(out, base, image, ticks, clock))
        return 0;
    if (!put_step_thunks(out, base, image, ticks, observe, clock)) return 0;
    for (size_t i = 0; i < COUNT(kFrameGates); ++i)
        if (!put_gate(out + CFB_TIMING_GATE_THUNK_OFFSET + i * CFB_TIMING_GATE_THUNK_BYTES, base, image, &kFrameGates[i],
                      ticks, observe, &clock->gate_ticks[i], &clock->gate_held[i]))
            return 0;
    return 1;
}

int cfb_timing_observer_site(uint32_t kind, uint32_t *at, uint32_t *length) {
    const CfbFrameGate *g = observed_window(kind);
    if (!g) return 0;
    *at = g->at;
    *length = g->length;
    return 1;
}

/* The observation; the site's whole window; back after it. */
int cfb_timing_build_observers(uint8_t *thunk, const uint8_t *image) {
    uint8_t *observe = thunk + CFB_TIMING_OBSERVER_OFFSET;
    const uint64_t base = (uint64_t)(uintptr_t)image;
    memset(observe, 0xcc, CFB_TIMING_UI_CALL_BYTES + CFB_UI_OBSERVED * CFB_TIMING_OBSERVER_BYTES);
    if (put_host_call(observe, thunk + CFB_TIMING_UI_CLOCK_OFFSET, (uint64_t)(uintptr_t)ui_observed, 0) >
        observe + CFB_TIMING_UI_CALL_BYTES)
        return 0;
    for (uint32_t kind = 0; kind < CFB_UI_OBSERVED; ++kind) {
        const CfbFrameGate *g = observed_window(kind);
        uint8_t *slot = observe + CFB_TIMING_UI_CALL_BYTES + kind * CFB_TIMING_OBSERVER_BYTES, *p = slot;
        uint8_t *values = slot + CFB_TIMING_OBSERVER_BYTES - 8;
        if (!g || !gate_matches(image, g)) continue;
        p = put_observe(p, observe, kind, observed_reg(kind), kind == CFB_UI_TWEEN || kind == CFB_UI_SOUND);
        p = put_window(p, base, image, g, 0, g->length, values);
        put_jump(p, base + g->at + g->length);
        p += 14;
        put_values(values, image, g);
        if (p > values) return 0;
    }
    return 1;
}

int cfb_timing_plan_observers(const uint8_t *image, uint64_t size, uint64_t thunk, int tween, int gates,
                              CfbPatchSet *out, char *error, size_t error_size) {
    CfbPatchSet set = {0};
    for (uint32_t kind = 0; kind < CFB_UI_OBSERVED; ++kind) {
        const CfbFrameGate *g = observed_window(kind);
        /* With the tweens group their own thunks observe the tween and the pad module. */
        if (((kind == CFB_UI_TWEEN || kind == CFB_UI_PAD) && !tween) || (kind >= CFB_UI_FIRST_GATED && gates)) continue;
        if (!g || !gate_valid(image, size, g))
            return fail(error, error_size, "probe: an interface site differs");
        if (!add_jump(&set, g->name, image, g->at, g->length,
                      thunk + CFB_TIMING_OBSERVER_OFFSET + CFB_TIMING_UI_CALL_BYTES + kind * CFB_TIMING_OBSERVER_BYTES,
                      error, error_size))
            return 0;
    }
    if (!cfb_patch_check(image, size, &set, error, error_size)) return 0;
    *out = set;
    return 1;
}

/* At the loop the frame is 16-byte aligned (as for the step's own call), r14 is the character, and no caller-saved
 * register is live, so the sysv call to `hold` needs no saving; r15 and ebx are set again before any later use. */
int cfb_timing_build_tick_thunk(uint8_t *out, uint64_t out_address, const uint8_t *image, const CfbTimingSites *s,
                                uint64_t hold) {
    return cfb_timing_build_thunks(out, out_address, image, s, hold, 60);
}

int cfb_timing_build_thunks(uint8_t *out, uint64_t out_address, const uint8_t *image, const CfbTimingSites *s,
                            uint64_t hold, int engine_hz) {
    if (!cfb_timing_rate_supported(engine_hz)) return 0;
    const uint64_t base = (uint64_t)(uintptr_t)image, loop = s->action_loop;
    uint8_t *p = out;
    memset(out, 0xcc, CFB_TIMING_TICK_THUNK_BYTES);
    static const uint8_t call_hold[] = {0x4c, 0x89, 0xf7, 0xff, 0x15, 0, 0, 0, 0, 0x85, 0xc0, 0x75, 0x1d};
    memcpy(p, call_hold, sizeof(call_hold));
    p += sizeof(call_hold);
    memcpy(p, image + loop + kLoopAt, 11); /* mov ebx, [r14+0x240]; test ebx, ebx; jle (retargeted below) */
    p[10] = 0x16;                          /* over the lea and the body jump, to the exit jump */
    p += 11;
    memcpy(p, image + loop + kLoopAt + 11, 4); /* lea r15, [rbp-0x31] */
    p += 4;
    put_jump(p, base + loop + kLoopBody);
    p += 14;
    static const uint8_t busy[4] = {0xc6, 0x45, 0xcf, 0x01}; /* mov byte [rbp-0x31], 1 */
    memcpy(p, busy, 4);
    p += 4;
    put_jump(p, base + loop + kLoopExit);
    p += 14;
    const int32_t slot = (int32_t)((p - out) - 9);
    memcpy(out + 5, &slot, 4);
    memcpy(p, &hold, 8);
    p += 8;
    (void)out_address;
    /* jnz from the end of the test to the busy mark: the copied 11 bytes, the lea and the body jump */
    if (p - out > CFB_TIMING_PBD_THUNK_OFFSET || out[12] != 11 + 4 + 14) return 0;

    /* The original call takes integer arguments. Preserve rdx and r9 across the predicate. */
    p = out + CFB_TIMING_PBD_THUNK_OFFSET;
    const uint8_t save[] = {0x52,0x41,0x51,0x48,0xb8};
    memcpy(p,save,sizeof(save));
    p += sizeof(save);
    const uint64_t predicate = (uintptr_t)hold_puzzle_command;
    memcpy(p,&predicate,sizeof(predicate));
    p += sizeof(predicate);
    const uint8_t branch[] = {0xff,0xd0,0x41,0x59,0x5a,0x85,0xc0,0x75,sizeof(kPbdArgs)+14};
    memcpy(p,branch,sizeof(branch));
    p += sizeof(branch);
    memcpy(p,kPbdArgs,sizeof(kPbdArgs));
    p += sizeof(kPbdArgs);
    put_jump(p,base+kPbdCall);
    put_jump(p+14,base+kPbdWait);
    if (p + 28 > out + CFB_TIMING_RELEASE_THUNK_OFFSET) return 0;

    /* eax holds the previous direction. Preserve it and the original call-site stack alignment. */
    p = out + CFB_TIMING_RELEASE_THUNK_OFFSET;
    const uint8_t release_call[] = {0x45,0x85,0xff,0x75,0x1c,0x50,0x51,0x48,0x89,0xdf,0x89,0xce,0x48,0xb8};
    memcpy(p,release_call,sizeof(release_call));
    p += sizeof(release_call);
    const uint64_t release_predicate = (uintptr_t)short_puzzle_release;
    memcpy(p,&release_predicate,sizeof(release_predicate));
    p += sizeof(release_predicate);
    const uint8_t store_release[] = {0xff,0xd0,0x85,0xc0,0x59,0x58,0x74,0x03,0x89,0x45,0xbc};
    memcpy(p,store_release,sizeof(store_release));
    p += sizeof(store_release);
    put_jump(p,base+0x18ea36);
    if (p + 14 > out + CFB_TIMING_BLOCK_THUNK_OFFSET) return 0;
    return put_puzzle_thunks(out, base, image, engine_hz) && put_counter_thunk(out, base, s, engine_hz) &&
           put_sync_thunk(out, base, image, s, engine_hz) && put_event_thunks(out, base, s, engine_hz) &&
           put_ui_thunks(out, base, image, s, engine_hz);
}

int cfb_timing_plan(const uint8_t *image, uint64_t size, const CfbTimingSites *sites, unsigned groups,
                    CfbPatchSet *out, char *error, size_t error_size) {
    return cfb_timing_plan_with(image, size, sites, groups, 0, out, error, error_size);
}

int cfb_timing_plan_with(const uint8_t *image, uint64_t size, const CfbTimingSites *sites, unsigned groups,
                         uint64_t tick_thunk, CfbPatchSet *out, char *error, size_t error_size) {
    const uint64_t constants = size < CFB_TIMING_CONSTANT_BYTES ? 0 : size - CFB_TIMING_CONSTANT_BYTES;
    const CfbTimingTarget target = {60, tick_thunk, constants};
    return cfb_timing_plan_target(image, size, sites, groups, &target, out, error, error_size);
}

int cfb_timing_plan_target(const uint8_t *image, uint64_t size, const CfbTimingSites *sites, unsigned groups,
                           const CfbTimingTarget *target, CfbPatchSet *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    const int hz = target ? target->engine_hz : 0;
    const uint64_t tick_thunk = target ? target->thunk : 0, constants = target ? target->constants : 0;
    if (!sites) return fail(error, error_size, "not a supported game build");
    if (!cfb_timing_rate_supported(hz)) return fail(error, error_size, "timing: unsupported engine rate");
    if (groups & ~CFB_TIMING_ALL) return fail(error, error_size, "timing: unknown correction group");
    if ((groups & CFB_TIMING_PLAYER_TICKS) && (groups & CFB_TIMING_PLAYER_ACTIONS))
        return fail(error, error_size, "timing: player-ticks and player-actions both time the actions");
    if ((groups & CFB_TIMING_PLAYER_ACTIONS) && hz != 60)
        return fail(error, error_size, "timing: player-actions is planned at 60 Hz only");
    if ((groups & CFB_TIMING_PLAYER_TICKS) && !tick_thunk)
        return fail(error, error_size, "timing: player-ticks has no thunk");
    if ((groups & CFB_TIMING_PUZZLE_FRAMES) && !tick_thunk)
        return fail(error, error_size, "timing: puzzle-frames has no thunk");
    if ((groups & (CFB_TIMING_MENU_INPUT | CFB_TIMING_TWEENS | CFB_TIMING_UI_FRAMES)) && !tick_thunk)
        return fail(error, error_size, "timing: menu-input, tweens and ui-frames have no thunk");
    if (hz != 60 && (!tick_thunk || !constants))
        return fail(error, error_size, "timing: a rate other than 60 Hz needs its thunks and constants");
    const CfbFrameTimingSites *timing = cfb_frame_timing_sites(sites->build);
    char why[160];
    if (!cfb_frame_timing_check(image, size, timing, why, sizeof(why))) return fail(error, error_size, why);
    if (timing->framework != sites->framework) return fail(error, error_size, "timing: the engine's frame state differs");
    if (!verify(image, size, sites, error, error_size)) return 0;
    if ((groups & CFB_TIMING_PLAYER_TICKS) && !verify_frame_key(image, size, sites))
        return fail(error, error_size, "timing: the engine frame counter or yield differs");
    if ((groups & CFB_TIMING_PLAYER_TICKS) && !verify_idle_state(image, size))
        return fail(error, error_size, "timing: puzzle state or command queue differs");
    if ((groups & CFB_TIMING_PLAYER_TICKS) && !verify_pbd(image, size))
        return fail(error, error_size, "timing: puzzle command dispatch differs");
    if ((groups & CFB_TIMING_PUZZLE_FRAMES) && !verify_puzzle_frames(image, size))
        return fail(error, error_size, "timing: block move or board frame counters differ");
    if ((groups & CFB_TIMING_MENU_INPUT) && !verify_menu_input(image, size))
        return fail(error, error_size, "timing: game pad repeat differs");
    if ((groups & CFB_TIMING_TWEENS) && !verify_tweens(image, size))
        return fail(error, error_size, "timing: the shared tween or its callers differ");
    if ((groups & CFB_TIMING_TWEENS) && !verify_widgets(image, size))
        return fail(error, error_size, "timing: a widget animation differs");
    if ((groups & CFB_TIMING_UI_FRAMES) && !verify_ui_frames(image, size))
        return fail(error, error_size, "timing: dialog, Autoplay or options frame counters differ");
    CfbPatchSet set = {0};
    if (((groups & CFB_TIMING_STEP) && !add_step(&set, image, sites, hz, error, error_size)) ||
        ((groups & CFB_TIMING_EASING) && !add_easing(&set, sites, hz, error, error_size)) ||
        ((groups & CFB_TIMING_COUNTER) && !add_counter(&set, image, sites, hz, tick_thunk, error, error_size)) ||
        ((groups & CFB_TIMING_SCRIPT_WAITS) && !add_script_waits(&set, image, sites, hz, tick_thunk, error, error_size)) ||
        ((groups & CFB_TIMING_PLAYER_ACTIONS) && !add_player_actions(&set, image, sites, error, error_size)) ||
        ((groups & CFB_TIMING_SCRIPT_TIMERS) && !add_script_timers(&set, image, sites, hz, error, error_size)) ||
        ((groups & CFB_TIMING_NATIVE_60) && !add_native_60(&set, image, sites, hz, constants, error, error_size)) ||
        ((groups & CFB_TIMING_EVENT_FRAMES) &&
         !add_event_frames(&set, image, sites, hz, tick_thunk, constants, error, error_size)) ||
        ((groups & CFB_TIMING_PLAYER_TICKS) && !add_player_ticks(&set, image, sites, tick_thunk, error, error_size)) ||
        ((groups & CFB_TIMING_INPUT_REPEAT) && !add_input_repeat(&set, image, size, sites, hz,
            (groups & CFB_TIMING_PLAYER_TICKS) ? tick_thunk : 0, error, error_size)) ||
        ((groups & CFB_TIMING_PUZZLE_FRAMES) && !add_puzzle_frames(&set, image, hz, tick_thunk, error, error_size)) ||
        ((groups & CFB_TIMING_MENU_INPUT) && !add_menu_input(&set, image, tick_thunk, error, error_size)) ||
        ((groups & CFB_TIMING_TWEENS) && (!add_tweens(&set, image, tick_thunk, error, error_size) ||
                                          !add_widgets(&set, image, tick_thunk, constants, error, error_size))) ||
        ((groups & CFB_TIMING_UI_FRAMES) && !add_ui_frames(&set, image, tick_thunk, error, error_size)) ||
        !cfb_patch_check(image, size, &set, error, error_size))
        return 0;
    *out = set;
    return 1;
}

static const double kPeriod = 1.0 / CFB_TIMING_HZ;
static atomic_int g_engine_hz = 60;

void cfb_timing_set_engine_hz(int engine_hz) {
    atomic_store_explicit(&g_engine_hz, cfb_timing_rate_supported(engine_hz) ? engine_hz : 60, memory_order_release);
}

static int engine_hz(void) { return atomic_load_explicit(&g_engine_hz, memory_order_acquire); }

/* A tick a little early keeps jittery frames on an even cadence; the phase carries the difference. 4 ms at 60 Hz, a
 * quarter of a frame above. */
static double tick_tolerance(int hz) {
    const double quarter = 0.25 / hz;
    return quarter < 0.004 ? quarter : 0.004;
}

static int measured(float frame_seconds) {
    return isfinite(frame_seconds) && frame_seconds > 0.0f && frame_seconds <= CFB_TIMING_STALL_SECONDS;
}

static int clock_tick(CfbTimingClock *clock, float frame_seconds, double tolerance) {
    if (!measured(frame_seconds) || !clock->started) {
        clock->phase = 0.0;
        clock->started = 1;
        return 1;
    }
    clock->phase += frame_seconds;
    if (clock->phase < kPeriod - tolerance) return 0;
    clock->phase -= kPeriod;
    if (clock->phase > kPeriod) clock->phase = kPeriod;
    return 1;
}

int cfb_timing_clock_tick(CfbTimingClock *clock, float frame_seconds) {
    return clock_tick(clock, frame_seconds, tick_tolerance(engine_hz()));
}

/* ---- The interface clock: advanced on the game thread by the first interface thunk of each engine frame ---- */

void cfb_timing_ui_advance(CfbUiClock *c, uint32_t key, float frame_seconds) {
    if (c->started && c->key == key) return;
    const int hz = cfb_timing_rate_supported(c->hz) ? c->hz : 60;
    const double tolerance = tick_tolerance(hz), units = (double)CFB_TIMING_HZ * hz;
    const int timed = measured(frame_seconds);
    if (c->started && !timed) ++c->stalls;
    CfbTimingClock clock = {c->phase, (int)c->started};
    const int first = clock_tick(&clock, frame_seconds, tolerance);
    c->phase = clock.phase;
    c->started = 1;
    c->key = key;
    ++c->frames;
    c->firsts += (uint64_t)first;
    if (timed) c->seconds += frame_seconds;
    /* The last frame of an interval is the one before the next tick, judged by this frame's time: never more of them
     * than ticks, and one the prediction missed comes with the next tick. */
    const int predicted = c->phase + (timed ? frame_seconds : 1.0 / hz) >= kPeriod - tolerance;
    const int last = c->lasts + 1 < c->firsts + (uint64_t)predicted;
    c->lasts += (uint64_t)last;
    c->first = (uint32_t)first;
    c->last = (uint32_t)last;
    const double fraction = c->phase / kPeriod;
    c->alpha = (float)(fraction < 0.0 ? 0.0 : fraction > 1.0 ? 1.0 : fraction);
    /* The steps keep the part of a unit they leave, so the pad's time never drifts from the frames'; a frame longer
     * than a 30 Hz frame counts as one, as the original under 30 FPS. */
    int32_t step = (isfinite(frame_seconds) && frame_seconds > 0.0f) ? hz : CFB_TIMING_HZ;
    if (timed) {
        const double exact = c->residue + frame_seconds * units;
        step = (int32_t)floor(exact);
        c->residue = exact - step;
    }
    if (!timed || step >= hz) {
        if (step > hz) step = hz;
        c->residue = 0.0;
    }
    c->pad_step = step;
    c->pad_fire = step + (int32_t)floor(tolerance * units);
    c->slide_ticks = timed ? fmin(frame_seconds * CFB_TIMING_HZ, 1.0) : (double)step / hz;
    c->ticks = (float)c->slide_ticks;
    c->step_updates += c->slide_ticks;
    if (c->cells)
        for (size_t i = 0; i < CFB_TIMING_STEP_CELLS; ++i) c->cells[i] = cfb_timing_step_value(i) * c->ticks;
}

CFB_GUEST_ABI void cfb_timing_ui_frame(CfbUiClock *clock, const uint8_t *framework) {
    uint32_t key, flags;
    float frame_seconds;
    memcpy(&key, framework + kEngineFrame, sizeof(key));
    memcpy(&flags, framework + kEngineFlags, sizeof(flags));
    memcpy(&frame_seconds, framework + kEngineDelta, sizeof(frame_seconds));
    cfb_timing_ui_advance(clock, key - ((flags & kEngineYield) != 0), frame_seconds);
}

/* The rest of the distance the original's last update moves is fixed by where the slide starts, so it is kept from
 * the first frame of a slide; a later frame finds the offset this one answered (the game stored it unclamped). */
CFB_GUEST_ABI void cfb_timing_ui_slide(const uint8_t *panel, uint32_t out, CfbUiClock *c) {
    float offset;
    memcpy(&offset, panel + kPanelOffset, sizeof(offset));
    const uint64_t at = (uint64_t)(uintptr_t)panel;
    const int ours = c->slide_panel == at && c->slide_out == out && !memcmp(&offset, &c->slide_value, sizeof(offset));
    if (ours && c->slide_key == c->key) return;
    const double end = out ? kSlideFar : 0.0, toward = out ? -1.0 : 1.0;
    double left = (end - (double)offset) * toward;
    if (!ours) {
        const double rest = fmod(left > 0.0 ? left : 0.0, kSlideStep);
        c->slide_last = rest > 1e-3 ? rest : kSlideStep;
        c->slide_panel = at;
        c->slide_out = out;
    }
    double ticks = c->slide_ticks;
    const double before_last = left - c->slide_last;
    if (before_last > 0.0) {
        const double full = fmin(ticks, before_last / kSlideStep);
        left -= full * kSlideStep;
        ticks -= full;
    }
    left -= ticks * c->slide_last;
    /* Within the clock's early tolerance the slide arrives, as a tick would. */
    const int hz = cfb_timing_rate_supported(c->hz) ? c->hz : 60;
    if (left <= c->slide_last * tick_tolerance(hz) * CFB_TIMING_HZ) left = 0.0;
    c->slide_value = (float)(end - toward * left);
    c->slide_key = c->key;
}

const CfbUiClock *cfb_timing_ui_clock(const uint8_t *thunk) {
    return (const CfbUiClock *)(const void *)(thunk + CFB_TIMING_UI_CLOCK_OFFSET);
}

size_t cfb_timing_ui_report(const uint8_t *thunk, double seconds, char *line, size_t size) {
    static CfbUiClock before;
    if (!thunk || !line || !size || seconds <= 0.0) return 0;
    CfbUiClock now;
    memcpy(&now, cfb_timing_ui_clock(thunk), sizeof(now));
    uint64_t ticks = 0, held = 0, family_ticks[CFB_GATE_FAMILIES] = {0}, family_held[CFB_GATE_FAMILIES] = {0};
    for (int i = 0; i < CFB_TIMING_FRAME_GATES; ++i) {
        family_ticks[kFrameGates[i].family] += now.gate_ticks[i] - before.gate_ticks[i];
        family_held[kFrameGates[i].family] += now.gate_held[i] - before.gate_held[i];
        ticks += now.gate_ticks[i] - before.gate_ticks[i];
        held += now.gate_held[i] - before.gate_held[i];
    }
    const double frames = (double)(now.frames - before.frames), spent = now.seconds - before.seconds;
    const double fps = spent > 0.0 ? frames / spent : 0.0;
    double site_hz[CFB_GATE_FAMILIES];
    /* Each gated site a frame reaches runs on that frame's tick or holds, so its own rate is the frame rate times the
     * share of its passes that ran: 30 Hz at any rate. */
    for (int f = 0; f < CFB_GATE_FAMILIES; ++f) {
        const uint64_t passes = family_ticks[f] + family_held[f];
        site_hz[f] = passes ? fps * (double)family_ticks[f] / (double)passes : 0.0;
    }
    const uint64_t done = now.widget_done - before.widget_done;
    const double expected = now.widget_expected - before.widget_expected;
    const int n = snprintf(
        line, size,
        "Interface (%.1f s): 30 Hz ticks %.1f/s and last-frame ticks %.1f/s over %.1f engine frames/s (%.1f FPS by "
        "their measured %.2f s); stalls %" PRIu64 "; tween updates %.1f/s answered %.1f/s; frame counters run %.1f/s, "
        "held %.1f/s; widget tweens stepped %.1f/s and evaluated %.1f/s; step cells moved %.1f updates/s; widget "
        "tweens completed %" PRIu64 " at %.3f of their 30 Hz time; gated sites (interface, Rapunzel map, rankings) run "
        "%.1f/%.1f/%.1f/s, held %.1f/%.1f/%.1f/s, each at %.1f/%.1f/%.1f Hz",
        seconds, (double)(now.firsts - before.firsts) / seconds, (double)(now.lasts - before.lasts) / seconds,
        frames / seconds, fps, spent, now.stalls - before.stalls,
        (double)(now.tween_ticks - before.tween_ticks) / seconds, (double)(now.tween_frames - before.tween_frames) / seconds,
        (double)ticks / seconds, (double)held / seconds,
        (double)(now.widget_ticks - before.widget_ticks) / seconds,
        (double)(now.widget_frames - before.widget_frames) / seconds,
        (now.step_updates - before.step_updates) / seconds, done,
        expected > 0.0 ? (now.widget_measured - before.widget_measured) / expected : 0.0,
        (double)family_ticks[CFB_GATE_INTERFACE] / seconds, (double)family_ticks[CFB_GATE_MAP] / seconds,
        (double)family_ticks[CFB_GATE_RANKING] / seconds, (double)family_held[CFB_GATE_INTERFACE] / seconds,
        (double)family_held[CFB_GATE_MAP] / seconds, (double)family_held[CFB_GATE_RANKING] / seconds,
        site_hz[CFB_GATE_INTERFACE], site_hz[CFB_GATE_MAP], site_hz[CFB_GATE_RANKING]);
    before = now;
    return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

static _Atomic(CfbUiObserver) g_ui_observer;

void cfb_timing_set_ui_observer(CfbUiObserver observer) {
    atomic_store_explicit(&g_ui_observer, observer, memory_order_release);
}

static CFB_GUEST_ABI void ui_observed(uint64_t object, uint32_t kind, uint64_t detail) {
    const CfbUiObserver observer = atomic_load_explicit(&g_ui_observer, memory_order_acquire);
    if (observer) observer(object, kind, detail);
}

/* ---- The 30 Hz action tick: written and read on the game thread only, counted for the reports ---- */

static const uint8_t *g_tick_framework;
static CfbPuzzleTiming g_puzzle;
static atomic_uint_fast64_t g_idle_passes;
static atomic_uint_fast64_t g_commands_run, g_commands_held, g_commands_without_clock;
static CfbTimingClock g_tick_clock;
static uint32_t g_tick_key;
static int g_tick_seen, g_tick_now;
static double g_frame_average;
static uint64_t g_locked_steps;
static int g_frame_locked;
static _Thread_local int g_character_thread;
static uint64_t g_engine_frame;
static atomic_uint_fast64_t g_loops_run, g_loops_held, g_loops_other;

/* A phase restarts when the game starts the character's next action (its action reset writes the action at +0x178 and
   zeroes the action's counter at +0x17c): simulation state both consoles share, unlike their clocks or which objects
   they reuse. The step after a reset is held, so the new action's first run comes one 30 Hz tick later, as at 30 FPS. */
#define LOCKSTEP_CHARACTERS 8
typedef struct {
    const uint8_t *character;
    uint64_t steps, frame;
    uint32_t action, counter;
    int hold;
} LockstepCharacter;
static atomic_uint_fast64_t g_lockstep_realigned;
static atomic_int g_lockstep_on, g_lockstep_generation;
static int g_lockstep_seen_generation;
static LockstepCharacter g_lockstep[LOCKSTEP_CHARACTERS];

void cfb_timing_ticks_start(const uint8_t *framework, const CfbPuzzleTiming *puzzle) {
    g_puzzle = puzzle ? *puzzle : (CfbPuzzleTiming){0};
    memset(&g_tick_clock, 0, sizeof(g_tick_clock));
    g_tick_seen = 0;
    g_frame_average = 0.0;
    g_locked_steps = 0;
    g_frame_locked = 0;
    g_character_thread = 0;
    g_tick_framework = framework;
}

/* Frame-counted timers (block moves, waits, events) slow with a host that cannot sustain the rate, while clock ticks
 * would not: the block would commit after the player's action. Below 87% of the rate the ticks follow the frames, so
 * everything slows together as the original game does under 30 FPS; back above 95% they follow the clock. */
static void note_frame_time(float frame_seconds) {
    if (!isfinite(frame_seconds) || frame_seconds <= 0.0f || frame_seconds > CFB_TIMING_STALL_SECONDS) return;
    g_frame_average = g_frame_average > 0.0 ? g_frame_average + (frame_seconds - g_frame_average) * 0.02 : frame_seconds;
    const double slowness = g_frame_average * engine_hz();
    if (!g_frame_locked && slowness > 1.15) {
        g_frame_locked = 1;
        g_locked_steps = 0;
    } else if (g_frame_locked && slowness < 1.05) {
        g_frame_locked = 0;
    }
}

int cfb_timing_frame_locked(void) { return g_frame_locked; }

static int engine_tick(void) {
    uint32_t key, flags;
    float frame_seconds;
    memcpy(&key, g_tick_framework + kEngineFrame, sizeof(key));
    memcpy(&flags, g_tick_framework + kEngineFlags, sizeof(flags));
    /* The counter advances before the fibers resume, which are still part of the same loop iteration. */
    key -= (flags & kEngineYield) != 0;
    if (g_tick_seen && key == g_tick_key) return g_tick_now;
    g_tick_seen = 1;
    g_tick_key = key;
    ++g_engine_frame;
    memcpy(&frame_seconds, g_tick_framework + kEngineDelta, sizeof(frame_seconds));
    g_tick_now = cfb_timing_clock_tick(&g_tick_clock, frame_seconds);
    note_frame_time(frame_seconds);
    if (g_frame_locked) g_tick_now = (g_locked_steps++ * CFB_TIMING_HZ) % (uint64_t)engine_hz() < CFB_TIMING_HZ;
    return g_tick_now;
}

void cfb_timing_set_lockstep(int on) {
    if (atomic_exchange_explicit(&g_lockstep_on, on ? 1 : 0, memory_order_acq_rel) != (on ? 1 : 0))
        atomic_fetch_add_explicit(&g_lockstep_generation, 1, memory_order_acq_rel);
}

uint64_t cfb_timing_lockstep_realigned(void) { return atomic_load_explicit(&g_lockstep_realigned, memory_order_relaxed); }

static int lockstep_hold(const uint8_t *character) {
    const int generation = atomic_load_explicit(&g_lockstep_generation, memory_order_acquire);
    if (generation != g_lockstep_seen_generation) {
        memset(g_lockstep, 0, sizeof(g_lockstep));
        g_lockstep_seen_generation = generation;
    }
    LockstepCharacter *slot = NULL, *oldest = &g_lockstep[0];
    for (int i = 0; i < LOCKSTEP_CHARACTERS && !slot; ++i) {
        if (g_lockstep[i].character == character) slot = &g_lockstep[i];
        else if (g_lockstep[i].frame < oldest->frame) oldest = &g_lockstep[i];
    }
    if (slot && slot->frame == g_engine_frame) return slot->hold;
    uint32_t action, counter;
    memcpy(&action, character + 0x178, 4);
    memcpy(&counter, character + 0x17c, 4);
    if (!slot) {
        slot = oldest;
        slot->character = character;
        slot->steps = 0;
    } else if (action != slot->action || counter < slot->counter) {
        slot->steps = 1;
        atomic_fetch_add_explicit(&g_lockstep_realigned, 1, memory_order_relaxed);
    }
    slot->action = action;
    slot->counter = counter;
    slot->frame = g_engine_frame;
    /* Step s runs when it reaches a new 30 Hz tick: at 60 Hz every second step, the first of each pair. */
    slot->hold = (slot->steps++ * CFB_TIMING_HZ) % (uint64_t)engine_hz() >= CFB_TIMING_HZ;
    return slot->hold;
}

static int puzzle_read(uint64_t base, unsigned offset, void *out, size_t size) {
    return base && base <= UINT64_MAX - offset - size &&
           g_puzzle.read(base + offset, out, size, g_puzzle.context);
}

/* The input routine, the command dispatch and the idle action are shared by every puzzle stage. */
static int puzzle_stage(void) {
    uint64_t manager, stage;
    uint32_t floor[2];
    return g_puzzle.read && puzzle_read(g_puzzle.manager_slot, 0, &manager, sizeof(manager)) &&
           puzzle_read(manager, 0x668, &stage, sizeof(stage)) &&
           puzzle_read(stage, 0x18, floor, sizeof(floor));
}

static CFB_GUEST_ABI int short_puzzle_release(const uint8_t *actor, uint32_t count) {
    uint64_t vtable;
    uint32_t id;
    memcpy(&vtable,actor,sizeof(vtable));
    memcpy(&id,actor+0xe0,sizeof(id));
    if (!id && vtable == g_puzzle.player_vtable && !atomic_load_explicit(&g_lockstep_on,memory_order_acquire) && puzzle_stage())
        count = (uint32_t)((uint64_t)count * CFB_TIMING_HZ / (uint64_t)engine_hz());
    return count - 1u <= 1u;
}

static CFB_GUEST_ABI int hold_puzzle_command(void) {
    if (!g_tick_framework || atomic_load_explicit(&g_lockstep_on, memory_order_acquire) || !puzzle_stage()) return 0;
    if (!g_character_thread) {
        atomic_fetch_add_explicit(&g_commands_without_clock, 1, memory_order_relaxed);
        return 0;
    }
    const int hold = !engine_tick();
    atomic_fetch_add_explicit(hold ? &g_commands_held : &g_commands_run, 1, memory_order_relaxed);
    return hold;
}

void cfb_timing_puzzle_commands(uint64_t *run, uint64_t *held, uint64_t *without_clock) {
    *run = atomic_load_explicit(&g_commands_run, memory_order_relaxed);
    *held = atomic_load_explicit(&g_commands_held, memory_order_relaxed);
    *without_clock = atomic_load_explicit(&g_commands_without_clock, memory_order_relaxed);
}

static int puzzle_idle(const uint8_t *character) {
    uint32_t id, action, state[2];
    uint64_t vtable, queue, first;
    if (!g_puzzle.read) return 0;
    memcpy(&vtable, character, sizeof(vtable));
    memcpy(&id, character + 0xe0, sizeof(id));
    memcpy(&action, character + 0x178, sizeof(action));
    memcpy(state, character + 0x18c, sizeof(state));
    if (vtable != g_puzzle.player_vtable || id || action != 1 || state[0] != 2 || state[1]) return 0;
    return puzzle_stage() &&
           puzzle_read((uintptr_t)character, 0x88d8, &queue, sizeof(queue)) &&
           puzzle_read(queue, 8, &first, sizeof(first)) && !first;
}

uint64_t cfb_timing_idle_passes(void) {
    return atomic_load_explicit(&g_idle_passes, memory_order_relaxed);
}

CFB_GUEST_ABI int cfb_timing_hold_action_step(const uint8_t *character) {
    int32_t steps;
    memcpy(&steps, character + 0x240, 4);
    if (!g_tick_framework || steps != 1) {
        atomic_fetch_add_explicit(&g_loops_other, 1, memory_order_relaxed);
        return 0;
    }
    g_character_thread = 1;
    const int clock_tick = engine_tick();
    int hold;
    if (atomic_load_explicit(&g_lockstep_on, memory_order_acquire)) {
        hold = lockstep_hold(character);
    } else {
        hold = !clock_tick;
        if (hold && puzzle_idle(character)) {
            atomic_fetch_add_explicit(&g_idle_passes, 1, memory_order_relaxed);
            hold = 0;
        }
    }
    atomic_fetch_add_explicit(hold ? &g_loops_held : &g_loops_run, 1, memory_order_relaxed);
    return hold;
}

void cfb_timing_ticks_counts(uint64_t *run, uint64_t *held, uint64_t *other_steps) {
    *run = atomic_load_explicit(&g_loops_run, memory_order_relaxed);
    *held = atomic_load_explicit(&g_loops_held, memory_order_relaxed);
    *other_steps = atomic_load_explicit(&g_loops_other, memory_order_relaxed);
}

/* ---- Telemetry ---- */

enum {
    kOnlineFault = 0x107d, kOnlineDelayRecords = 0x1088, kOnlinePad0Stamp = 0x10c0, kOnlinePad1Stamp = 0x1110,
    kOnlineDelayUs = 0x1124, kOnlinePositionChecks = 0x112c,
};

uint32_t cfb_timing_online_state_rva(const uint8_t *image, uint64_t size, const char *build) {
    static const uint32_t state = 0xb5d0e0;
    static const short getter[] = {0x48, 0x8d, 0x0d, ANY, ANY, ANY, ANY, 0x48, 0x89, 0xf0, 0x89, 0xfe, 0x48, 0x8b, 0x39};
    static const short stamp0[] = {0x8b, 0x48, 0x08, 0x41, 0x89, 0x8c, 0x24, 0xc0, 0x10, 0x00, 0x00};
    static const short stamp1[] = {0x8b, 0x48, 0x08, 0x41, 0x89, 0x8c, 0x24, 0x10, 0x11, 0x00, 0x00};
    static const short check[] = {0x41, 0x8b, 0x86, 0x2c, 0x11, 0x00, 0x00, 0xff, 0xc0, 0x41, 0x89, 0x86, 0x2c,
                                  0x11, 0x00, 0x00, 0x41, 0x0f, 0xbe, 0x8e, 0xd8, 0x10, 0x00, 0x00, 0x39, 0xc8,
                                  0x7e, 0x08, 0x41, 0xc6, 0x86, 0x7d, 0x10, 0x00, 0x00, 0x01};
    static const short delay[] = {0x69, 0xd1, 0x35, 0x82, 0x00, 0x00, 0x3d, 0xdd, 0x93, 0x04, 0x00, 0x89, 0x93,
                                  0x24, 0x11, 0x00, 0x00, 0x72, 0x07, 0xc6, 0x83, 0x7d, 0x10, 0x00, 0x00, 0x01,
                                  0x88, 0x8b, 0x88, 0x10, 0x00, 0x00};
    if (!image || !build || strcmp(build, "CUSA14836-1.00") || size < state + sizeof(uint64_t) ||
        !cfb_pattern_at(image, size, 0x22e460, getter, COUNT(getter)) ||
        cfb_rel32_target(image, size, 0x22e460, 7) != state ||
        !cfb_pattern_at(image, size, 0x22e677, stamp0, COUNT(stamp0)) ||
        !cfb_pattern_at(image, size, 0x22e6d4, stamp1, COUNT(stamp1)) ||
        !cfb_pattern_at(image, size, 0x22eaea, check, COUNT(check)) ||
        !cfb_pattern_at(image, size, 0x22fbde, delay, COUNT(delay)))
        return 0;
    return state;
}

int cfb_timing_online_sample(uint64_t state_slot, CfbTimingRead read, void *context, CfbOnlineTimingSample *out) {
    uint64_t state;
    uint8_t bytes[kOnlinePositionChecks - kOnlineFault + sizeof(uint32_t)];
    if (!out || !state_slot || !read || !read(state_slot, &state, sizeof(state), context) || !state ||
        state > UINT64_MAX - kOnlineFault - sizeof(bytes) ||
        !read(state + kOnlineFault, bytes, sizeof(bytes), context))
        return 0;
    out->fault = bytes[0];
    out->delay_records = bytes[kOnlineDelayRecords - kOnlineFault];
    memcpy(&out->pad_stamp[0], bytes + kOnlinePad0Stamp - kOnlineFault, sizeof(out->pad_stamp[0]));
    memcpy(&out->pad_stamp[1], bytes + kOnlinePad1Stamp - kOnlineFault, sizeof(out->pad_stamp[1]));
    memcpy(&out->delay_us, bytes + kOnlineDelayUs - kOnlineFault, sizeof(out->delay_us));
    memcpy(&out->position_checks, bytes + kOnlinePositionChecks - kOnlineFault, sizeof(out->position_checks));
    return 1;
}

static CfbTimingProbe g_probe;
static atomic_int g_active;
static CfbTimingSample g_last;
static int g_has_last;

void cfb_timing_start(const CfbTimingProbe *probe) {
    atomic_store_explicit(&g_active, 0, memory_order_release);
    g_probe = *probe;
    g_has_last = 0;
    atomic_store_explicit(&g_active, probe && probe->read ? 1 : 0, memory_order_release);
}

int cfb_timing_active(void) { return atomic_load_explicit(&g_active, memory_order_acquire); }

static int read_at(uint64_t address, void *out, size_t size) {
    return address && g_probe.read(address, out, size, g_probe.read_context);
}

int cfb_timing_sample(CfbTimingSample *out) {
    if (!cfb_timing_active() || !out) return 0;
    memset(out, 0, sizeof(*out));
    if (!read_at(g_probe.framework + 4, &out->total_time, 4) || !read_at(g_probe.framework + 0xc, &out->frame_count, 4))
        return 0;
    uint64_t app = 0;
    float fields[5]; /* +0x64 base, +0x68 step, +0x6c clock, +0x70 eased, +0x74 target */
    if (read_at(g_probe.app_singleton, &app, 8) && read_at(app + 0x10, &out->app_flags, 4) &&
        read_at(app + 0x64, fields, sizeof(fields)) && read_at(app + 0x7c, &out->play_counter, 4)) {
        out->has_app = 1;
        out->app_object = app;
        out->base_step = fields[0];
        out->game_clock = fields[2];
        out->step = (out->app_flags & 1) ? fields[3] : fields[1];
    }
    if (read_at(g_probe.script_context, &out->script_context, 8) && out->script_context &&
        read_at(out->script_context + 0x210, &out->script_frames, 4)) {
        out->has_script = 1;
        out->has_script_command = read_at(out->script_context + 0x214, &out->script_command_steps, 4) &&
                                  read_at(out->script_context + 0x18, &out->script_pc, 4);
    }
    out->fiber_switches = g_probe.fiber_switches ? g_probe.fiber_switches() : 0;
    return 1;
}

size_t cfb_timing_format(const CfbTimingSample *before, const CfbTimingSample *after, double seconds, unsigned groups,
                         char *line, size_t size) {
    if (!line || !size || seconds <= 0.0) return 0;
    const double frames = (double)(uint32_t)(after->frame_count - before->frame_count);
    const double engine_time = (double)after->total_time - (double)before->total_time;
    const int app = before->has_app && after->has_app;
    /* A scene or save load restarts the clock and the script frame count: such a window has no rate. */
    const int app_changed = app && before->app_object != after->app_object;
    const int clock_reset = app && (app_changed || after->game_clock < before->game_clock);
    const double clock = app && !clock_reset ? (double)after->game_clock - (double)before->game_clock : 0.0;
    /* The clock adds one fixed step per stepped frame: compare it with the frames, not with time lost to hitches. */
    const double stepped = frames * (double)after->base_step;
    const double counter_expected = (groups & CFB_TIMING_COUNTER) ? 60.0 / engine_hz() : 2.0;
    /* Loading a save or a scene sets the play counter outright; that window has no rate. */
    const uint32_t counter_delta = app ? after->play_counter - before->play_counter : 0;
    const int counter_set = app && (app_changed || after->play_counter < before->play_counter ||
                                    (double)counter_delta > frames * counter_expected * 2.0 + 8.0);
    const double counter = app && !counter_set ? (double)counter_delta : 0.0;
    const int script = before->has_script && after->has_script && before->script_context == after->script_context;
    const uint32_t script_delta = script ? after->script_frames - before->script_frames : 0;
    const int script_reset = script && (after->script_frames < before->script_frames ||
                                        (double)script_delta > frames * 4.0 + 8.0);
    const double script_frames = script && !script_reset ? (double)script_delta : 0.0;
    const double switches = (double)(after->fiber_switches - before->fiber_switches);
    const int slow_motion = app && ((before->app_flags | after->app_flags) & 1);
    const char *anomaly =
        frames == 0.0 && switches > 0.0 ? "fibers switch without engine frames (a fiber is spinning)"
        : frames == 0.0                 ? "no engine frame"
        : app && !slow_motion && !clock_reset && clock > stepped * 1.05 + 0.05 ? "the game clock runs ahead of its frames"
        : app && !counter_set && fabs(counter / frames - counter_expected) > 0.05
            ? "the play counter steps differ from the expected"
        : script && script_frames > frames + 1.0 ? "more script frames than engine frames"
        : switches > frames * 6.0                ? "more than 6 fiber switches per engine frame"
                                                 : "none";
    char names[160], counter_text[64], command_text[80] = "";
    if (after->has_script_command)
        snprintf(command_text, sizeof(command_text), "; current command at 0x%x has waited %u VM steps",
                 after->script_pc, after->script_command_steps);
    if (counter_set)
        snprintf(counter_text, sizeof(counter_text), "set by the game (%u -> %u)", before->play_counter,
                 after->play_counter);
    else
        snprintf(counter_text, sizeof(counter_text), "%.1f/s (%.2f a frame, %.2f expected)", counter / seconds,
                 frames > 0.0 ? counter / frames : 0.0, counter_expected);
    const int n = snprintf(
        line, size,
        "Timing (%.1f s): groups %s; engine %.1f frames/s; game clock %+.2f s over %.2f s of engine time "
        "(%.2fx%s%s; %.2fx its %.0f stepped frames), step %.2f ms (base %.2f ms); play counter %s; script frames "
        "%.1f/s (%.2f a frame%s)%s; fiber switches %.1f/s (%.2f a frame); anomaly: %s",
        seconds, cfb_timing_groups_text(groups, names, sizeof(names)), frames / seconds, clock, engine_time,
        engine_time > 0.0 ? clock / engine_time : 0.0, slow_motion ? ", slow motion" : "",
        clock_reset ? ", reset by the game" : "",
        stepped > 0.0 ? clock / stepped : 0.0, frames, (double)after->step * 1000.0, (double)after->base_step * 1000.0,
        counter_text, script_frames / seconds, frames > 0.0 ? script_frames / frames : 0.0,
        !script ? ", script changed or none" : script_reset ? ", reset by the game" : "", command_text,
        switches / seconds, frames > 0.0 ? switches / frames : 0.0, anomaly);
    return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

int cfb_timing_report(double seconds, char *line, size_t size) {
    CfbTimingSample now;
    if (!cfb_timing_sample(&now)) return 0;
    const int ready = g_has_last && line && size;
    if (ready) cfb_timing_format(&g_last, &now, seconds, g_probe.groups, line, size);
    g_last = now;
    g_has_last = 1;
    return ready;
}
