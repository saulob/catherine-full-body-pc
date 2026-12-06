#include "game_timing.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "frame_timing.h"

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
               {CFB_TIMING_PUZZLE_FRAMES, "puzzle-frames"}};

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

static const uint8_t kThirtieth[4] = {0x89, 0x88, 0x08, 0x3d}, kSixtieth[4] = {0x89, 0x88, 0x88, 0x3c};
/* An exponential gain of 0.1 per 30 Hz frame is 1 - sqrt(0.9) per 60 Hz frame. */
static const uint8_t kGain30[4] = {0xcd, 0xcc, 0xcc, 0x3d}, kGain60[4] = {0x76, 0x31, 0x52, 0x3d};

static int add_step(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, char *error, size_t error_size) {
    const uint64_t init = s->app_step_init;
    uint8_t steps[8];
    memcpy(steps, kSixtieth, 4);
    memcpy(steps + 4, kSixtieth, 4);
    return cfb_patch_add(set, "60 Hz app step", init + kInitStepsAt, image + init + kInitStepsAt, steps, 8, error,
                         error_size) &&
           cfb_patch_add(set, "60 Hz app eased step", init + kInitEasedAt, kThirtieth, kSixtieth, 4, error, error_size) &&
           cfb_patch_add(set, "60 Hz app target step", init + kInitTargetAt, kThirtieth, kSixtieth, 4, error, error_size);
}

static int add_easing(CfbPatchSet *set, const CfbTimingSites *s, char *error, size_t error_size) {
    if (!cfb_patch_add(set, "60 Hz slow-motion gain", (uint64_t)s->app_step_init + kInitGainAt, kGain30, kGain60, 4,
                       error, error_size))
        return 0;
    for (size_t i = 0; i < COUNT(s->app_gains); ++i)
        if (!cfb_patch_add(set, "60 Hz slow-motion gain reset", (uint64_t)s->app_gains[i] + kGainImmediateAt, kGain30,
                           kGain60, 4, error, error_size))
            return 0;
    return 1;
}

static int add_counter(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, char *error, size_t error_size) {
    /* mov al, 1; nop: the counter takes the game's own 60 FPS increment. */
    static const uint8_t native_60[5] = {0xb0, 0x01, 0x0f, 0x1f, 0x00};
    return cfb_patch_add(set, "60 Hz play counter", s->app_counter, image + s->app_counter, native_60, 5, error,
                         error_size);
}

static int add_script_waits(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, char *error,
                            size_t error_size) {
    /* add eax, eax; cmp ebx, eax; sbb eax, eax; inc eax; nop: done = frames >= 2 * argument. The argument is known to be
     * positive here and the frame count never negative, so the unsigned compare matches the original signed one. */
    static const uint8_t doubled[9] = {0x01, 0xc0, 0x39, 0xc3, 0x19, 0xc0, 0xff, 0xc0, 0x90};
    const uint64_t at = (uint64_t)s->script_sync + kSyncCompareAt;
    return cfb_patch_add(set, "60 Hz script SYNC", at, image + at, doubled, 9, error, error_size);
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

static int add_frame_check(CfbPatchSet *set, const char *what, const uint8_t *image, uint64_t cmp, char *error,
                           size_t error_size) {
    const uint8_t threshold = (uint8_t)(2 * image[cmp + 2]);
    return cfb_patch_add(set, what, cmp + 2, image + cmp + 2, &threshold, 1, error, error_size);
}

static int add_script_timers(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, char *error,
                             size_t error_size) {
    return add_frame_check(set, "60 Hz SCR_TIME", image, (uint64_t)s->scr_time + kScriptFrameCheck, error, error_size) &&
           add_frame_check(set, "60 Hz SCR_TIME wait", image, (uint64_t)s->scr_time + kScriptWaitCheck, error, error_size) &&
           add_frame_check(set, "60 Hz GET_TIME", image, (uint64_t)s->get_time + kScriptFrameCheck, error, error_size) &&
           add_frame_check(set, "60 Hz GET_TIME wait", image, (uint64_t)s->get_time + kScriptWaitCheck, error, error_size) &&
           add_frame_check(set, "60 Hz IFTIME_START", image, (uint64_t)s->iftime_start + kIfTimeFrameCheck, error,
                           error_size) &&
           add_frame_check(set, "60 Hz IFTIME_START wait", image, (uint64_t)s->iftime_start + kIfTimeWaitCheck, error,
                           error_size);
}

/* setne picks the table's native-60 entry while the flag stays clear; the fade's other divisor takes the same 40. */
static int add_native_60(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, char *error,
                         size_t error_size) {
    static const uint8_t setne_cl[3] = {0x0f, 0x95, 0xc1}, setne_al[3] = {0x0f, 0x95, 0xc0};
    const uint64_t fade = s->event_fade, spin = s->frame_spin;
    return cfb_patch_add(set, "60 Hz event fade (native)", fade + kFadeSelect, image + fade + kFadeSelect, setne_cl, 3,
                         error, error_size) &&
           add_scale(set, "60 Hz event fade", image, fade + kFadeDivisor, s->forty, error, error_size) &&
           cfb_patch_add(set, "60 Hz spin step (native)", spin + kSpinSelect, image + spin + kSpinSelect, setne_al, 3,
                         error, error_size);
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

static int add_input_repeat(CfbPatchSet *set, const uint8_t *image, uint64_t size, const CfbTimingSites *s,
                            uint64_t thunk, char *error, size_t error_size) {
    static const short release[] = {0xeb,0x2b,0x45,0x85,0xff,0x75,0x0a,0xff,0xc9,0x83,0xf9,1,
                                    0x77,3,0x89,0x45,0xbc,0x48,0x8b,0x85,0x58,0xff,0xff,0xff};
    if (!cfb_pattern_at(image, size, s->input_repeat, kInputRepeat, COUNT(kInputRepeat)) ||
        (thunk && !cfb_pattern_at(image, size, 0x18ea25, release, COUNT(release))))
        return fail(error, error_size, "timing: puzzle input repeat differs");
    const uint64_t immediate = (uint64_t)s->input_repeat + kInputRepeatImmediate;
    const uint8_t frames = 6;
    if (!cfb_patch_add(set, "timing: puzzle input repeat", immediate, image + immediate, &frames, 1, error, error_size)) return 0;
    if (!thunk) return 1;
    uint8_t jump[15];
    put_jump(jump,thunk + CFB_TIMING_RELEASE_THUNK_OFFSET);
    jump[14] = 0x90;
    return cfb_patch_add(set, "timing: puzzle direction release", 0x18ea27, image + 0x18ea27,
                         jump, sizeof(jump), error, error_size);
}

/* The doubling always runs (je becomes a 2-byte nop) and the sway takes the table's native-60 factor. */
static int add_event_frames(CfbPatchSet *set, const uint8_t *image, const CfbTimingSites *s, char *error,
                            size_t error_size) {
    static const uint8_t nop2[2] = {0x66, 0x90}, setne_cl[3] = {0x0f, 0x95, 0xc1};
    for (size_t i = 0; i < COUNT(s->event_doublings); ++i) {
        const uint64_t at = (uint64_t)s->event_doublings[i] + kDoublingSkip;
        if (!cfb_patch_add(set, "60 Hz event duration (native)", at, image + at, nop2, 2, error, error_size)) return 0;
    }
    const uint64_t select = (uint64_t)s->event_sway + kSwaySelect;
    return cfb_patch_add(set, "60 Hz event sway (native)", select, image + select, setne_cl, 3, error, error_size);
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

static int add_puzzle_frames(CfbPatchSet *set, const uint8_t *image, uint64_t thunk, char *error, size_t error_size) {
    uint8_t jump[15];
    put_jump(jump, thunk + CFB_TIMING_BLOCK_THUNK_OFFSET);
    if (!cfb_patch_add(set, "60 Hz block move frames", kMoveTotal, image + kMoveTotal, jump, 14, error, error_size))
        return 0;
    /* The fall starts at the update that reads N, 30 Hz update N + 1; at 60 Hz that time is frame 2N + 2, reading 2N + 1. */
    for (size_t i = 0; i < COUNT(kFallDelays); ++i) {
        const uint64_t at = (uint64_t)kFallDelays[i] + kFallDelayImmediate;
        const uint8_t frames = (uint8_t)(2 * image[at] + 1);
        if (!cfb_patch_add(set, "60 Hz unsupported block fall delay", at, image + at, &frames, 1, error, error_size))
            return 0;
    }
    put_jump(jump, thunk + CFB_TIMING_STAGE_THUNK_OFFSET);
    jump[14] = 0x90;
    return cfb_patch_add(set, "60 Hz stage timer", kStageCompare, image + kStageCompare, jump, 15, error, error_size);
}

static uint8_t *put_puzzle_thunks(uint8_t *out, uint64_t base) {
    /* vcvttss2si r14d, xmm0; lea r14d, [r14+r14]; the original conversion and move; jne to the eased easing */
    static const uint8_t move[] = {0xc5,0x7a,0x2c,0xf0, 0x47,0x8d,0x34,0x36, 0xc4,0xe1,0xda,0x2a,0xc0,
                                   0x44,0x89,0xf6, 0x75,0x0e};
    uint8_t *p = out + CFB_TIMING_BLOCK_THUNK_OFFSET;
    memcpy(p, move, sizeof(move));
    p += sizeof(move);
    put_jump(p, base + kMoveLinear);
    put_jump(p + 14, base + kMoveEased);
    if (p + 28 > out + CFB_TIMING_STAGE_THUNK_OFFSET) return NULL;
    /* vcvttss2si ecx, xmm0; lea ecx, [rcx+rcx+1]; then the original reset branch, load and compare; jg is kept */
    static const uint8_t stage[] = {0xc5,0xfa,0x2c,0xc8, 0x8d,0x4c,0x09,0x01, 0x75,0x17,
                                    0x41,0x8b,0x96,0xd4,0x81,0x07,0x00, 0x39,0xca};
    p = out + CFB_TIMING_STAGE_THUNK_OFFSET;
    memcpy(p, stage, sizeof(stage));
    p += sizeof(stage);
    put_jump(p, base + kStageFire);
    put_jump(p + 14, base + kStageReset);
    return p + 28;
}

/* At the loop the frame is 16-byte aligned (as for the step's own call), r14 is the character, and no caller-saved
 * register is live, so the sysv call to `hold` needs no saving; r15 and ebx are set again before any later use. */
int cfb_timing_build_tick_thunk(uint8_t *out, uint64_t out_address, const uint8_t *image, const CfbTimingSites *s,
                                uint64_t hold) {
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
    p = put_puzzle_thunks(out, base);
    return p && p <= out + CFB_TIMING_TICK_THUNK_BYTES;
}

int cfb_timing_plan(const uint8_t *image, uint64_t size, const CfbTimingSites *sites, unsigned groups,
                    CfbPatchSet *out, char *error, size_t error_size) {
    return cfb_timing_plan_with(image, size, sites, groups, 0, out, error, error_size);
}

int cfb_timing_plan_with(const uint8_t *image, uint64_t size, const CfbTimingSites *sites, unsigned groups,
                         uint64_t tick_thunk, CfbPatchSet *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (!sites) return fail(error, error_size, "not a supported game build");
    if (groups & ~CFB_TIMING_ALL) return fail(error, error_size, "timing: unknown correction group");
    if ((groups & CFB_TIMING_PLAYER_TICKS) && (groups & CFB_TIMING_PLAYER_ACTIONS))
        return fail(error, error_size, "timing: player-ticks and player-actions both time the actions");
    if ((groups & CFB_TIMING_PLAYER_TICKS) && !tick_thunk)
        return fail(error, error_size, "timing: player-ticks has no thunk");
    if ((groups & CFB_TIMING_PUZZLE_FRAMES) && !tick_thunk)
        return fail(error, error_size, "timing: puzzle-frames has no thunk");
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
    CfbPatchSet set = {0};
    if (((groups & CFB_TIMING_STEP) && !add_step(&set, image, sites, error, error_size)) ||
        ((groups & CFB_TIMING_EASING) && !add_easing(&set, sites, error, error_size)) ||
        ((groups & CFB_TIMING_COUNTER) && !add_counter(&set, image, sites, error, error_size)) ||
        ((groups & CFB_TIMING_SCRIPT_WAITS) && !add_script_waits(&set, image, sites, error, error_size)) ||
        ((groups & CFB_TIMING_PLAYER_ACTIONS) && !add_player_actions(&set, image, sites, error, error_size)) ||
        ((groups & CFB_TIMING_SCRIPT_TIMERS) && !add_script_timers(&set, image, sites, error, error_size)) ||
        ((groups & CFB_TIMING_NATIVE_60) && !add_native_60(&set, image, sites, error, error_size)) ||
        ((groups & CFB_TIMING_EVENT_FRAMES) && !add_event_frames(&set, image, sites, error, error_size)) ||
        ((groups & CFB_TIMING_PLAYER_TICKS) && !add_player_ticks(&set, image, sites, tick_thunk, error, error_size)) ||
        ((groups & CFB_TIMING_INPUT_REPEAT) && !add_input_repeat(&set, image, size, sites,
            (groups & CFB_TIMING_PLAYER_TICKS) ? tick_thunk : 0, error, error_size)) ||
        ((groups & CFB_TIMING_PUZZLE_FRAMES) && !add_puzzle_frames(&set, image, tick_thunk, error, error_size)) ||
        !cfb_patch_check(image, size, &set, error, error_size))
        return 0;
    *out = set;
    return 1;
}

static const double kPeriod = 1.0 / CFB_TIMING_HZ;
/* A tick up to 4 ms early keeps jittery 60 Hz frames on an even two-frame cadence; the phase carries the difference. */
static const double kTolerance = 0.004;

int cfb_timing_clock_tick(CfbTimingClock *clock, float frame_seconds) {
    if (!isfinite(frame_seconds) || frame_seconds <= 0.0f || !clock->started || frame_seconds > CFB_TIMING_STALL_SECONDS) {
        clock->phase = 0.0;
        clock->started = 1;
        return 1;
    }
    clock->phase += frame_seconds;
    if (clock->phase < kPeriod - kTolerance) return 0;
    clock->phase -= kPeriod;
    if (clock->phase > kPeriod) clock->phase = kPeriod;
    return 1;
}

/* ---- The 30 Hz action tick: written and read on the game thread only, counted for the reports ---- */

static const uint8_t *g_tick_framework;
static CfbPuzzleTiming g_puzzle;
static atomic_uint_fast64_t g_idle_passes;
static atomic_uint_fast64_t g_commands_run, g_commands_held, g_commands_without_clock;
static CfbTimingClock g_tick_clock;
static uint32_t g_tick_key;
static int g_tick_seen, g_tick_now;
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
    g_character_thread = 0;
    g_tick_framework = framework;
}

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
    slot->hold = (int)(slot->steps++ & 1);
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
        count /= 2;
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

/* ---- DEBUG_SAULO telemetry ---- */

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
    const double counter_expected = (groups & CFB_TIMING_COUNTER) ? 1.0 : 2.0;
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
        snprintf(counter_text, sizeof(counter_text), "%.1f/s (%.2f a frame, %.0f expected)", counter / seconds,
                 frames > 0.0 ? counter / frames : 0.0, counter_expected);
    const int n = snprintf(
        line, size,
        "DEBUG_SAULO Timing (%.1f s): groups %s; engine %.1f frames/s; game clock %+.2f s over %.2f s of engine time "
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
