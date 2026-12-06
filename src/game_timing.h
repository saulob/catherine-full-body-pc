/* The game's authored 30 Hz timing under an engine that runs and draws every vblank at a fixed rate from 60 to 240 Hz.
 * Every engine frame, script pass and fiber runs as the original does; only verified timing values change, in groups
 * that can be planned on their own. */
#ifndef CFB_GAME_TIMING_H
#define CFB_GAME_TIMING_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *build;          /* CfbGameBuild key */
    uint32_t framework;         /* +4 total time, +0xc frame count */
    uint32_t app_step_init;     /* the app's step fields: +0x64 base, +0x68, +0x70 eased, +0x74 target, +0x78 gain */
    uint32_t app_clock;         /* each frame: app+0x6c += +0x68, or the eased +0x70 during a slow-motion effect */
    uint32_t app_gains[6];      /* slow-motion resets: +0x70 = +0x74 = +0x64, +0x78 = 0.1 */
    uint32_t app_counter;       /* the app callback's +0x7c play time in 60 Hz units: +1 or +2 by the native-60 flag */
    uint32_t native_60;         /* the flag's getter; nothing in the game sets the flag */
    uint32_t app_getter;        /* returns the app singleton */
    uint32_t app_singleton;
    uint32_t script_sync;       /* flow-script SYNC: done once its command has waited argument 0 script frames */
    uint32_t script_frames;     /* returns the current script's +0x214, the frames its command has waited */
    uint32_t script_context;    /* the current script; +0x210 counts all its frames */
    uint32_t action_done;       /* puzzle character: action counter +0x17c >= its motion's length x 30 */
    uint32_t action_length;     /* the motion's length x 30, for fractions of it */
    uint32_t action_counter;    /* reset (with the action at +0x178), then +1 an action update */
    uint32_t action_windows;    /* counter < N per state flag */
    uint32_t cancel_windows;    /* counter > N per state flag */
    uint32_t sixty;             /* a 60.0f constant in read-only data */
    uint32_t scr_time, get_time, iftime_start; /* script commands acting at script frame 2, checked from frame 11 */
    uint32_t event_fade;        /* a per-call counter / 20 (or / 20 and / 40 by the native-60 flag) until 1.0 */
    uint32_t forty;             /* the native-60 table's 40.0 */
    uint32_t frame_spin;        /* a per-frame angle step: speed x 1/30, or x 1/60 by the native-60 flag */
    uint32_t event_counter;     /* event actor: +0x3c counts frames up to the duration at +0x40 */
    uint32_t event_doublings[3]; /* the native-60 flag doubles +0x40 after each duration it writes */
    uint32_t event_sway;        /* a phase of +0x3c frames x 0.9, or x 0.45 by the native-60 flag */
    uint32_t action_loop;       /* in the character update: run the action step +0x240 times, then the exit */
    uint32_t input_repeat;
} CfbTimingSites;

/* Independent corrections; each one keeps the original when it is left out. */
enum {
    CFB_TIMING_STEP = 1u << 0,        /* app step 1/30 -> 1/hz: the game clock and every step consumer */
    CFB_TIMING_EASING = 1u << 1,      /* slow-motion easing gain per frame, at its start-up value and all resets */
    CFB_TIMING_COUNTER = 1u << 2,     /* the play-time counter keeps 60 units a second */
    CFB_TIMING_SCRIPT_WAITS = 1u << 3, /* SYNC waits the script frames of the same time */
    CFB_TIMING_PLAYER_ACTIONS = 1u << 4, /* puzzle character action counter in 60 Hz frames; 60 Hz only */
    CFB_TIMING_SCRIPT_TIMERS = 1u << 5,  /* SCR_TIME, GET_TIME, IFTIME_START frame checks in engine frames */
    CFB_TIMING_NATIVE_60 = 1u << 6,      /* per-frame steps that read the game's native-60 flag */
    CFB_TIMING_EVENT_FRAMES = 1u << 7,   /* the event actor's frame-counted durations and sway, by the same flag */
    CFB_TIMING_PLAYER_TICKS = 1u << 8,   /* puzzle characters run their action step on 30 Hz ticks only */
    CFB_TIMING_INPUT_REPEAT = 1u << 9,
    CFB_TIMING_PUZZLE_FRAMES = 1u << 10, /* board frame counters: block moves and falls, fall delays, stage timer */
    CFB_TIMING_ALL = 0x7ffu,
    /* Two ways to time the same actions; never both. */
    CFB_TIMING_DEFAULT = CFB_TIMING_ALL & ~CFB_TIMING_PLAYER_ACTIONS,
};

const CfbTimingSites *cfb_timing_sites(const char *build);
const CfbLocator *cfb_timing_locators(size_t *count);

/* "step+easing+...+event-frames", or "none". */
const char *cfb_timing_groups_text(unsigned groups, char *out, size_t size);
/* DEBUG_SAULO developer control: "default", "none" or names joined by '+' or ','; 0 for an unknown name. */
int cfb_timing_groups_parse(const char *text, unsigned *groups);

/* The corrections in `groups`, on top of a verified original frame timing; 0 with a message and `out` empty
 * otherwise. Every site is verified whatever the groups. Reads only. player-ticks and puzzle-frames need `tick_thunk`,
 * built by cfb_timing_build_tick_thunk; player-ticks and player-actions exclude each other. */
int cfb_timing_plan_with(const uint8_t *image, uint64_t size, const CfbTimingSites *sites, unsigned groups,
                         uint64_t tick_thunk, CfbPatchSet *out, char *error, size_t error_size);
int cfb_timing_plan(const uint8_t *image, uint64_t size, const CfbTimingSites *sites, unsigned groups,
                    CfbPatchSet *out, char *error, size_t error_size);

#define CFB_TIMING_HZ 30
#define CFB_TIMING_MIN_HZ 60
#define CFB_TIMING_MAX_HZ 240
/* A fixed engine rate the corrections are planned for. */
int cfb_timing_rate_supported(int engine_hz);
/* The engine frame at which a counter of engine frames reaches the elapsed time a 30 Hz counter reaches at `n`:
 * `c30 >= n` (and `c30 < n`) is `c >= ceil(n x hz / 30)`; `c30 > n` (and `c30 <= n`) is
 * `c > ceil((n + 1) x hz / 30) - 1`. Exact for whole and fractional ratios; 0 for an unsupported rate. */
uint32_t cfb_timing_frames_ge(int engine_hz, uint32_t n);
uint32_t cfb_timing_frames_gt(int engine_hz, uint32_t n);

#define CFB_TIMING_CONSTANT_BYTES 32
/* The rate's per-frame factors the event fade, spin step and event sway read instead of the game's 30 Hz and native-60
 * tables. The loader puts them within rel32 reach of the image, read-only to the game. */
void cfb_timing_build_constants(uint8_t out[CFB_TIMING_CONSTANT_BYTES], int engine_hz);

typedef struct {
    int engine_hz;
    uint64_t thunk;     /* cfb_timing_build_thunks' code for the same rate, or 0 */
    uint64_t constants; /* image offset of cfb_timing_build_constants' bytes; needed above or below 60 Hz */
} CfbTimingTarget;

/* The corrections for `target->engine_hz`. At 60 Hz the plan is the one cfb_timing_plan_with makes. */
int cfb_timing_plan_target(const uint8_t *image, uint64_t size, const CfbTimingSites *sites, unsigned groups,
                           const CfbTimingTarget *target, CfbPatchSet *out, char *error, size_t error_size);

#define CFB_TIMING_PBD_THUNK_OFFSET 96
#define CFB_TIMING_RELEASE_THUNK_OFFSET (CFB_TIMING_PBD_THUNK_OFFSET + 80)
#define CFB_TIMING_BLOCK_THUNK_OFFSET (CFB_TIMING_RELEASE_THUNK_OFFSET + 80)
#define CFB_TIMING_STAGE_THUNK_OFFSET (CFB_TIMING_BLOCK_THUNK_OFFSET + 80)
#define CFB_TIMING_COUNTER_THUNK_OFFSET (CFB_TIMING_STAGE_THUNK_OFFSET + 80)
#define CFB_TIMING_SYNC_THUNK_OFFSET (CFB_TIMING_COUNTER_THUNK_OFFSET + 64)
#define CFB_TIMING_EVENT_THUNK_OFFSET (CFB_TIMING_SYNC_THUNK_OFFSET + 80)
#define CFB_TIMING_EVENT_THUNK_BYTES 48
#define CFB_TIMING_FALL_THUNK_OFFSET (CFB_TIMING_EVENT_THUNK_OFFSET + 3 * CFB_TIMING_EVENT_THUNK_BYTES)
#define CFB_TIMING_FALL_THUNK_BYTES 48
#define CFB_TIMING_TICK_THUNK_BYTES (CFB_TIMING_FALL_THUNK_OFFSET + 5 * CFB_TIMING_FALL_THUNK_BYTES)
/* The action loop's replacement: asks `hold` (CFB_GUEST_ABI int (const uint8_t *character)); on a hold it marks the
 * character busy, as the step does, and skips the loop; otherwise it runs the original loop. The other thunks convert
 * the board's frame counters, the play counter, SYNC and the event durations where no in-place change fits. */
int cfb_timing_build_thunks(uint8_t *out, uint64_t out_address, const uint8_t *image, const CfbTimingSites *sites,
                            uint64_t hold, int engine_hz);
int cfb_timing_build_tick_thunk(uint8_t *out, uint64_t out_address, const uint8_t *image, const CfbTimingSites *sites,
                                uint64_t hold);

#define CFB_TIMING_STALL_SECONDS 0.25f
/* The engine rate the 30 Hz action tick, the tap release and the online lockstep follow; 60 until set. */
void cfb_timing_set_engine_hz(int engine_hz);

typedef struct {
    double phase; /* time toward the next tick; at most one owed tick is kept */
    int started;
} CfbTimingClock;

/* 1 when this frame of `frame_seconds` is a 30 Hz tick: at most one a frame, a stall is one tick without catch-up. */
int cfb_timing_clock_tick(CfbTimingClock *clock, float frame_seconds);

/* The shared tick, decided once per engine frame from its counter, flags and delta. */
typedef int (*CfbTimingRead)(uint64_t address, void *out, size_t size, void *context);
typedef struct {
    uint64_t manager_slot, player_vtable;
    CfbTimingRead read;
    void *context;
} CfbPuzzleTiming;
void cfb_timing_ticks_start(const uint8_t *framework, const CfbPuzzleTiming *puzzle);
CFB_GUEST_ABI int cfb_timing_hold_action_step(const uint8_t *character);
/* On while in an online room: both consoles run the same versus simulation, so a hold follows each character's own
   step count, never this console's clock. Any thread may call it. */
void cfb_timing_set_lockstep(int on);
/* 1 while the host runs under the engine rate and the 30 Hz ticks follow the engine frames instead of the clock. */
int cfb_timing_frame_locked(void);
/* DEBUG_SAULO: phases realigned on a new native action since the start. */
uint64_t cfb_timing_lockstep_realigned(void);
/* DEBUG_SAULO: action loops run and held since the start. */
void cfb_timing_ticks_counts(uint64_t *run, uint64_t *held, uint64_t *other_steps);

uint64_t cfb_timing_idle_passes(void);
void cfb_timing_puzzle_commands(uint64_t *run, uint64_t *held, uint64_t *without_clock);

typedef struct {
    uint32_t pad_stamp[2], delay_us, position_checks;
    uint8_t delay_records, fault;
} CfbOnlineTimingSample;

/* DEBUG_SAULO: the native versus input cursors and consecutive out-of-tolerance position checks. */
uint32_t cfb_timing_online_state_rva(const uint8_t *image, uint64_t size, const char *build);
int cfb_timing_online_sample(uint64_t state_slot, CfbTimingRead read, void *context, CfbOnlineTimingSample *out);

typedef struct {
    uint64_t framework, app_singleton, script_context; /* guest addresses */
    unsigned groups;
    CfbTimingRead read;
    void *read_context;
    uint64_t (*fiber_switches)(void); /* may be NULL */
} CfbTimingProbe;

void cfb_timing_start(const CfbTimingProbe *probe);
int cfb_timing_active(void);

typedef struct {
    uint32_t frame_count, play_counter, script_frames, app_flags, script_command_steps, script_pc;
    float total_time, game_clock, step, base_step;
    uint64_t app_object, script_context, fiber_switches;
    int has_app, has_script, has_script_command;
} CfbTimingSample;

int cfb_timing_sample(CfbTimingSample *out);

/* One line comparing two samples; `seconds` is the real time between them. */
size_t cfb_timing_format(const CfbTimingSample *before, const CfbTimingSample *after, double seconds, unsigned groups,
                         char *line, size_t size);
/* One line for the window since the previous call; 0 before cfb_timing_start. One caller thread. */
int cfb_timing_report(double seconds, char *line, size_t size);

#ifdef __cplusplus
}
#endif

#endif
