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

/* What the interface probe observes: the pad module, the tween's commits, the dialog, the Autoplay panel, the
 * options fade and the system sounds (the cursor's among them) at sites of their own; the rest at the windows of
 * their ui-frames gates (CFB_UI_FIRST_GATED on). */
enum {
    CFB_UI_PAD, CFB_UI_TWEEN, CFB_UI_DIALOG, CFB_UI_AUTOPLAY, CFB_UI_FADE, CFB_UI_SOUND, CFB_UI_SAVE_LIST,
    CFB_UI_OPTIONS_PULSE, CFB_UI_OPTIONS_GLOW, CFB_UI_TITLE_INTRO, CFB_UI_TITLE_EXIT, CFB_UI_TUTORIAL,
    CFB_UI_SAVING, CFB_UI_POPUP, CFB_UI_MAP, CFB_UI_OBSERVED,
    CFB_UI_FIRST_GATED = CFB_UI_OPTIONS_PULSE
};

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
    CFB_TIMING_MENU_INPUT = 1u << 11,    /* game pad repeat delay and interval of menus, the title and dialogs */
    CFB_TIMING_TWEENS = 1u << 12,        /* the shared tween on 30 Hz ticks, its value interpolated between them */
    CFB_TIMING_UI_FRAMES = 1u << 13,     /* frame-counted interface animations, blinks, pulses, fades and waits */
    CFB_TIMING_ALL = 0x3fffu,
    /* Two ways to time the same actions; never both. */
    CFB_TIMING_DEFAULT = CFB_TIMING_ALL & ~CFB_TIMING_PLAYER_ACTIONS,
};

const CfbTimingSites *cfb_timing_sites(const char *build);
const CfbLocator *cfb_timing_locators(size_t *count);

/* "step+easing+...+event-frames", or "none". */
const char *cfb_timing_groups_text(unsigned groups, char *out, size_t size);
/* Developer control: "default", "none" or names joined by '+' or ','; 0 for an unknown name. */
int cfb_timing_groups_parse(const char *text, unsigned *groups);

/* The corrections in `groups`, on top of a verified original frame timing; 0 with a message and `out` empty
 * otherwise. Every site is verified whatever the groups; menu-input, tweens and ui-frames verify theirs when asked.
 * Reads only. player-ticks, puzzle-frames, menu-input, tweens and ui-frames need `tick_thunk`, built by
 * cfb_timing_build_tick_thunk; player-ticks and player-actions exclude each other. */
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

#define CFB_TIMING_CONSTANT_BYTES 256
#define CFB_TIMING_RATE_BYTES 64 /* the rate factors; the per-frame step cells follow */
#define CFB_TIMING_STEP_CELLS 35
/* The rate's per-frame factors the event fade, spin step and event sway read instead of the game's 30 Hz and native-60
 * values. The loader puts them within rel32 reach of the image, read-only to the game. */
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
/* The interface's 30 Hz ticks: two entries answering in CF for this engine frame (an interval's first frame, then
 * its last), and the routine that advances CfbUiClock once a frame through cfb_timing_ui_frame. */
#define CFB_TIMING_UI_TICK_OFFSET (CFB_TIMING_FALL_THUNK_OFFSET + 5 * CFB_TIMING_FALL_THUNK_BYTES)
#define CFB_TIMING_UI_TICK_BYTES 64
#define CFB_TIMING_UI_CALL_OFFSET (CFB_TIMING_UI_TICK_OFFSET + 2 * CFB_TIMING_UI_TICK_BYTES)
#define CFB_TIMING_UI_CALL_BYTES 144
#define CFB_TIMING_TWEEN_THUNK_OFFSET (CFB_TIMING_UI_CALL_OFFSET + 2 * CFB_TIMING_UI_CALL_BYTES)
#define CFB_TIMING_TWEEN_THUNK_BYTES 256
#define CFB_TIMING_PAD_THUNK_OFFSET (CFB_TIMING_TWEEN_THUNK_OFFSET + CFB_TIMING_TWEEN_THUNK_BYTES)
#define CFB_TIMING_PAD_THUNK_BYTES 112
#define CFB_TIMING_READER_THUNK_OFFSET (CFB_TIMING_PAD_THUNK_OFFSET + 4 * CFB_TIMING_PAD_THUNK_BYTES)
#define CFB_TIMING_READER_THUNK_BYTES 64
/* The Autoplay panel's slides: their host call (cfb_timing_ui_slide), then the slide in's and the slide out's thunk. */
#define CFB_TIMING_SLIDE_THUNK_OFFSET (CFB_TIMING_READER_THUNK_OFFSET + CFB_TIMING_READER_THUNK_BYTES)
#define CFB_TIMING_SLIDE_THUNK_BYTES 96
#define CFB_TIMING_GATE_THUNK_OFFSET \
    (CFB_TIMING_SLIDE_THUNK_OFFSET + CFB_TIMING_UI_CALL_BYTES + 2 * CFB_TIMING_SLIDE_THUNK_BYTES)
#define CFB_TIMING_GATE_THUNK_BYTES 160
#define CFB_TIMING_FRAME_GATES 105
/* The observation thunks: their own state-keeping call, then one per CFB_UI_* site. */
#define CFB_TIMING_OBSERVER_OFFSET (CFB_TIMING_GATE_THUNK_OFFSET + CFB_TIMING_FRAME_GATES * CFB_TIMING_GATE_THUNK_BYTES)
#define CFB_TIMING_OBSERVER_BYTES 96
/* The widget animation thunks: the shared widget tween, the clock at the pad module, the scaled step windows, the
 * frame counter tests and the widget base counters. */
#define CFB_TIMING_STEP_THUNK_OFFSET \
    (CFB_TIMING_OBSERVER_OFFSET + CFB_TIMING_UI_CALL_BYTES + CFB_UI_OBSERVED * CFB_TIMING_OBSERVER_BYTES)
#define CFB_TIMING_STEP_WINDOWS 18
#define CFB_TIMING_STEP_WINDOW_BYTES 160
#define CFB_TIMING_COUNTER_TESTS 6
#define CFB_TIMING_COUNTER_TEST_BYTES 96
#define CFB_TIMING_STEP_THUNK_BYTES \
    (256 + CFB_TIMING_STEP_WINDOWS * CFB_TIMING_STEP_WINDOW_BYTES + \
     CFB_TIMING_COUNTER_TESTS * CFB_TIMING_COUNTER_TEST_BYTES + 2 * 96)
#define CFB_TIMING_UI_CLOCK_OFFSET ((CFB_TIMING_STEP_THUNK_OFFSET + CFB_TIMING_STEP_THUNK_BYTES + 63) & ~63)
#define CFB_TIMING_TICK_THUNK_BYTES (CFB_TIMING_UI_CLOCK_OFFSET + (int)sizeof(CfbUiClock))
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

/* The interface's clock, in the thunk page: the thunks read key, first, last, alpha and the pad fields. It follows the
 * engine's measured frame time without ever locking to the frames, so an engine at or above 30 FPS keeps the
 * interface at 30 ticks a second; below it, one tick a frame, as the original under 30 FPS. */
#define CFB_TIMING_WIDGET_RUNS 8
typedef struct {
    uint32_t key;     /* the engine frame the values describe */
    uint32_t first;   /* bit 0: this frame is a 30 Hz tick */
    uint32_t last;    /* bit 0: the frame before the next tick, predicted from this frame's time; never more than the
                         ticks, a missed prediction is taken with the next tick */
    float alpha;      /* time since the last tick, as a fraction of the 30 Hz interval: [0, 1] */
    int32_t pad_step; /* this frame's time in 1/(30 hz) s, at most one 30 Hz frame */
    int32_t pad_fire; /* a pad repeat fires once at most this much time is left */
    int32_t hz;
    uint32_t started;
    double phase;
    double seconds;   /* the measured time the ticks followed */
    double residue;   /* the part of a pad unit the steps have not counted yet */
    uint64_t frames, firsts, lasts, stalls;
    uint64_t tween_ticks, tween_frames;
    double slide_ticks;   /* this frame's time in 30 Hz updates, at most one */
    double slide_last;    /* what the slide's last original update moves: the rest of its distance */
    uint64_t slide_panel; /* the panel the slide thunk answered last, its direction and engine frame */
    uint32_t slide_out, slide_key;
    float slide_value;    /* the offset answered: the game stores it, clamps it and ends the slide itself */
    uint64_t gate_ticks[CFB_TIMING_FRAME_GATES], gate_held[CFB_TIMING_FRAME_GATES];
    float ticks;  /* slide_ticks, for the step thunks */
    float *cells; /* CFB_TIMING_STEP_CELLS per-frame steps beside the image, or NULL */
    uint64_t widget_ticks, widget_frames;
    double step_updates; /* slide_ticks summed: the 30 Hz updates the step cells moved */
    /* Widget tweens that ran from their first frame to their length on ticks, their measured time and length / 30 s;
     * the runs follow up to CFB_TIMING_WIDGET_RUNS tweens at once. */
    uint64_t widget_done;
    double widget_measured, widget_expected;
    struct {
        uint64_t tween;
        double start;
    } widget_runs[CFB_TIMING_WIDGET_RUNS];
    uint32_t widget_next;
} CfbUiClock;

/* The widget tween at 0x10300 in place of the original: a 30 Hz tick runs it, any other frame evaluates its curve
 * between the last two ticks on a copy, so only the ticks advance it. Returns what the original returns. */
typedef uint32_t(CFB_GUEST_ABI *CfbWidgetTween)(uint8_t *tween);
CFB_GUEST_ABI uint32_t cfb_timing_ui_tween(uint8_t *tween, CfbUiClock *clock, CfbWidgetTween original);
/* Points the clock of a built thunk page at the step cells and fills them for `engine_hz`. */
void cfb_timing_ui_cells(uint8_t *thunk, float *cells);
/* The unscaled value of a cell. */
float cfb_timing_step_value(size_t cell);

/* Advances `clock` to the engine frame `key` that took `frame_seconds`; the same key changes nothing. */
void cfb_timing_ui_advance(CfbUiClock *clock, uint32_t key, float frame_seconds);
/* The thunks' entry: the framework's frame count (the frame before it while its fibers run) and delta. */
CFB_GUEST_ABI void cfb_timing_ui_frame(CfbUiClock *clock, const uint8_t *framework);
/* The Autoplay panel's offset for this frame (`out`: sliding out), into clock->slide_value: the original adds 32 an
 * update and clamps at the end, its last update moving only the rest; each frame moves along those positions by the
 * frame's share of an update, so the panel arrives on the original's update at any rate. Once a frame. */
CFB_GUEST_ABI void cfb_timing_ui_slide(const uint8_t *panel, uint32_t out, CfbUiClock *clock);
/* What the interface observer is called with, on the game thread, before the site's own instructions run: the pad
 * module's player, the tween before each update it commits and each system sound played (its id; detail: the caller's
 * return address), and the object each other site updates this frame (detail 0). */
typedef void(CFB_GUEST_ABI *CfbUiObserver)(uint64_t object, uint32_t kind, uint64_t detail);
void cfb_timing_set_ui_observer(CfbUiObserver observer);
/* Builds the observation thunks into `thunk` (a page cfb_timing_build_thunks may have filled); any engine rate. */
int cfb_timing_build_observers(uint8_t *thunk, const uint8_t *image);
/* Jumps to them; `tween` adds the tween's own when the tweens group, which observes its commits, is off, and `gates`
 * leaves the gated kinds to the ui-frames gates, whose thunks observe them. They change nothing the game sees. */
int cfb_timing_plan_observers(const uint8_t *image, uint64_t size, uint64_t thunk, int tween, int gates,
                              CfbPatchSet *out, char *error, size_t error_size);
/* The image offset and length of the window each kind is observed at. */
int cfb_timing_observer_site(uint32_t kind, uint32_t *at, uint32_t *length);
/* The clock inside a thunk page built by cfb_timing_build_thunks. */
const CfbUiClock *cfb_timing_ui_clock(const uint8_t *thunk);
/* One "Interface" line for the window since the previous call: the logical 30 Hz rate the interface ran at against the
 * engine frames drawn and the frame time they took. One caller thread. */
size_t cfb_timing_ui_report(const uint8_t *thunk, double seconds, char *line, size_t size);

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
/* Phases realigned on a new native action since the start. */
uint64_t cfb_timing_lockstep_realigned(void);
/* Action loops run and held since the start. */
void cfb_timing_ticks_counts(uint64_t *run, uint64_t *held, uint64_t *other_steps);

uint64_t cfb_timing_idle_passes(void);
void cfb_timing_puzzle_commands(uint64_t *run, uint64_t *held, uint64_t *without_clock);

typedef struct {
    uint32_t pad_stamp[2], delay_us, position_checks;
    uint8_t delay_records, fault;
} CfbOnlineTimingSample;

/* The native versus input cursors and consecutive out-of-tolerance position checks. */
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
