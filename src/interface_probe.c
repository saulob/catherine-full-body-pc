#include "interface_probe.h"

#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

enum {
    kFrameworkFrame = 0xc,
    kPadStates = 0xb54b40, kPadButtons = 0x0, kPadHeld = 0x10, kPadEdge = 0x14, kPadRepeat = 0x18,
    kDirections = 0xf0,
    kDialogType = 0xc, kDialogFrames = 0xe8, kDialogState = 0xf0, kDialogCount = 0xf4, kDialogAuto = 0x174,
    kAutoCloseFrames = 300,
    kAutoplayState = 0x1c, kAutoplayPlaying = 0x22, kBannerState = 0x2c, kPulse = 0x30, kPulseScale = 0x34,
    kSlide = 0x38, kBlink = 0x50, kBanner = 0x54, kBannerAlpha = 0x58,
    kFadeState = 0x130, kFadeCount = 0x134, kFadeAlpha = 0x138,
    kOptionsPulse = 0x200, kOptionsScale = 0x204, kOptionsGlow = 0x148, kOptionsAlpha = 0x14c,
    kTitleCount = 0x3f8, kTitleOffset = 0x3fc, kTitleAlpha = 0x400,
    kTutorial = 0x54, kSaving = 0x28, kPopupCount = 0x1c, kPopupScale = 0x20,
    kMapWalk = 0x1a6450, kMapWalkEnd = 70,
    kRows = 0x608, kRowBytes = 0xa0, kRowCount = 6, kRowsHidden = 0xb40, kExtraRow = 0xb41,
    kRowState = 0x10, kRowY = 0x30, kRowOffset = 0x3c,
    kSlots = 6, kTracks = 4, kSourceHistory = 4,
    /* Cross, circle and options: the buttons that leave a screen. */
    kLeaveButtons = 0x4000 | 0x2000 | 0x8,
    /* The only dialog type that closes itself; the others leave its count unwritten. */
    kAutoCloseType = 0x30,
};
static const uint64_t kTickNs = 33333333u;
/* Longer between two observations of the same object is a pause, a load or a stall: its interval is no sample. */
static const uint64_t kGapNs = 250000000u;
/* The game pad's repeat: 7 updates after a change of the held buttons, then every 3. A repeat more than one original
 * update early, or one still missing two updates after it was due, breaks those semantics. */
static const double kDelayMs = 7000.0 / 30.0, kIntervalMs = 100.0;
static const double kEarlyMs = 1000.0 / 30.0, kLateMs = 2000.0 / 30.0;

/* The call sites of the shared tween, in the order of the metric's caller index. */
static const uint32_t kTweenCallers[] = {0x7ac29, 0x7ad2f, 0x7ae59, 0x7aeee, 0x7af8b, 0x7b018,
                                         0x7b0a1, 0x88d53, 0x8bb60, 0x38f511, 0x38f6b3};

#define INPUT(name, metric, device)                                                                            \
    {"MENU INPUT VALIDATION", name, CFB_TIMING_INPUT_REPEAT_BEHAVIOR, metric, metric, device, 0, NULL, NULL, \
     CFB_UI_SCHEMA_REVISED}
#define NAMED(section, name, metric, last, flags, visual, needs, condition)                                   \
    {section, name, CFB_TIMING_ANIMATION, metric, last, CFB_NAMED_ANY_VARIANT, (flags) | CFB_NAMED_SHAPE, visual, \
     needs, condition}
#define MENU "MENU ANIMATION VALIDATION"
#define DIALOG "DIALOG TIMING VALIDATION"
#define PUZZLE "PUZZLE ICON TIMING VALIDATION"
#define RAPUNZEL "RAPUNZEL MAP TIMING VALIDATION"
#define KEPT CFB_UI_SCHEMA
#define REVISED CFB_UI_SCHEMA_REVISED
/* Keyed by the screen it started on and the one it ended on: different changes never share a baseline. */
#define BETWEEN(section, name, metric, last, flags, visual, needs)                                               \
    NAMED(section, name, metric, last, (flags) | CFB_NAMED_SCREENS, visual, needs, CFB_UI_SCHEMA_SCREENS)
enum {
    E_STICK_DELAY, E_STICK_INTERVAL, E_DPAD_DELAY, E_DPAD_INTERVAL, E_KEY_DELAY, E_KEY_INTERVAL,
    E_TWEEN, E_SCREEN, E_TITLE_INTRO, E_TITLE_EXIT, E_FADE_IN, E_FADE_OUT, E_OPTIONS_PULSE, E_OPTIONS_GLOW, E_SAVING,
    E_SAVE_ROW,
    E_DIALOG_OPEN, E_DIALOG_CLOSE, E_DIALOG_INPUT, E_DIALOG_AUTO, E_POPUP,
    E_AUTOPLAY_PULSE, E_AUTOPLAY_BLINK, E_SLIDE_IN, E_SLIDE_OUT, E_BANNER, E_TUTORIAL, E_MAP_WALK, E_COUNT
};
static const CfbNamedTiming kCatalog[E_COUNT] = {
    [E_STICK_DELAY] = INPUT("Analog stick initial repeat", CFB_UI_METRIC_PAD_DELAY, CFB_UI_INPUT_STICK),
    [E_STICK_INTERVAL] = INPUT("Analog stick repeat interval", CFB_UI_METRIC_PAD_INTERVAL, CFB_UI_INPUT_STICK),
    [E_DPAD_DELAY] = INPUT("D-pad initial repeat", CFB_UI_METRIC_PAD_DELAY, CFB_UI_INPUT_DPAD),
    [E_DPAD_INTERVAL] = INPUT("D-pad repeat interval", CFB_UI_METRIC_PAD_INTERVAL, CFB_UI_INPUT_DPAD),
    [E_KEY_DELAY] = INPUT("Keyboard initial repeat", CFB_UI_METRIC_PAD_DELAY, CFB_UI_INPUT_KEYBOARD),
    [E_KEY_INTERVAL] = INPUT("Keyboard repeat interval", CFB_UI_METRIC_PAD_INTERVAL, CFB_UI_INPUT_KEYBOARD),
    [E_TWEEN] = BETWEEN(MENU, "Menu and screen transitions", CFB_UI_METRIC_TWEEN, CFB_UI_METRIC_TWEEN_OTHER,
                        CFB_NAMED_DURATION, "progress", NULL),
    [E_SCREEN] = BETWEEN(MENU, "Screen changes (press to next screen)", CFB_UI_METRIC_TRANSITION,
                         CFB_UI_METRIC_TRANSITION, CFB_NAMED_DURATION, "screen", "leaving a menu with a button"),
    [E_TITLE_INTRO] = NAMED(MENU, "Title intro", CFB_UI_METRIC_TITLE_INTRO, CFB_UI_METRIC_TITLE_INTRO,
                            CFB_NAMED_DURATION, "alpha", "the title screen", KEPT),
    [E_TITLE_EXIT] = NAMED(MENU, "Title exit", CFB_UI_METRIC_TITLE_EXIT, CFB_UI_METRIC_TITLE_EXIT, CFB_NAMED_DURATION,
                           "offset", "leaving the title screen", KEPT),
    [E_FADE_IN] = BETWEEN(MENU, "Options fade in", CFB_UI_METRIC_FADE_IN, CFB_UI_METRIC_FADE_IN, CFB_NAMED_DURATION,
                          "alpha", "opening the options"),
    [E_FADE_OUT] = BETWEEN(MENU, "Options fade out", CFB_UI_METRIC_FADE_OUT, CFB_UI_METRIC_FADE_OUT,
                           CFB_NAMED_DURATION, "alpha", "closing the options"),
    [E_OPTIONS_PULSE] = NAMED(MENU, "Options cursor pulse", CFB_UI_METRIC_OPTIONS_PULSE, CFB_UI_METRIC_OPTIONS_PULSE,
                              CFB_NAMED_CYCLE, "scale", "the options menu", KEPT),
    [E_OPTIONS_GLOW] = NAMED(MENU, "Options glow", CFB_UI_METRIC_OPTIONS_GLOW, CFB_UI_METRIC_OPTIONS_GLOW,
                             CFB_NAMED_CYCLE, "alpha", "the options menu", KEPT),
    [E_SAVING] = NAMED(MENU, "Saving icon pulse", CFB_UI_METRIC_SAVING, CFB_UI_METRIC_SAVING, CFB_NAMED_CYCLE,
                       "intensity", "a save", KEPT),
    [E_SAVE_ROW] = NAMED(MENU, "Save and load row animation", CFB_UI_METRIC_SAVE_ROW, CFB_UI_METRIC_SAVE_ROW,
                         CFB_NAMED_DURATION, "position", "the save or load list", KEPT),
    [E_DIALOG_OPEN] = BETWEEN(DIALOG, "Dialog opening", CFB_UI_METRIC_DIALOG_OPEN, CFB_UI_METRIC_DIALOG_OPEN,
                              CFB_NAMED_DURATION, "step", NULL),
    [E_DIALOG_CLOSE] = BETWEEN(DIALOG, "Dialog closing", CFB_UI_METRIC_DIALOG_CLOSE, CFB_UI_METRIC_DIALOG_CLOSE,
                               CFB_NAMED_DURATION, "step", NULL),
    [E_DIALOG_INPUT] = NAMED(DIALOG, "Dialog input acceptance", CFB_UI_METRIC_DIALOG_INPUT, CFB_UI_METRIC_DIALOG_INPUT,
                             CFB_NAMED_DURATION, "step", NULL, KEPT),
    [E_DIALOG_AUTO] = NAMED(DIALOG, "Dialog automatic close", CFB_UI_METRIC_DIALOG_AUTO_CLOSE,
                            CFB_UI_METRIC_DIALOG_AUTO_CLOSE, CFB_NAMED_DURATION, "step", "a dialog that closes itself",
                            REVISED),
    [E_POPUP] = BETWEEN(DIALOG, "Popup opening", CFB_UI_METRIC_POPUP_OPEN, CFB_UI_METRIC_POPUP_OPEN,
                        CFB_NAMED_DURATION, "scale", NULL),
    [E_AUTOPLAY_PULSE] = NAMED(PUZZLE, "Autoplay warning icon pulse", CFB_UI_METRIC_AUTOPLAY_PULSE,
                               CFB_UI_METRIC_AUTOPLAY_PULSE, CFB_NAMED_CYCLE, "scale", "the Autoplay panel", KEPT),
    [E_AUTOPLAY_BLINK] = NAMED(PUZZLE, "Autoplay blink", CFB_UI_METRIC_AUTOPLAY_BLINK, CFB_UI_METRIC_AUTOPLAY_BLINK,
                               CFB_NAMED_CYCLE, "lit", "Autoplay playing", KEPT),
    [E_SLIDE_IN] = NAMED(PUZZLE, "Autoplay panel slide in", CFB_UI_METRIC_AUTOPLAY_SLIDE_IN,
                         CFB_UI_METRIC_AUTOPLAY_SLIDE_IN, CFB_NAMED_DURATION, "offset", "the Autoplay panel", REVISED),
    [E_SLIDE_OUT] = NAMED(PUZZLE, "Autoplay panel slide out", CFB_UI_METRIC_AUTOPLAY_SLIDE_OUT,
                          CFB_UI_METRIC_AUTOPLAY_SLIDE_OUT, CFB_NAMED_DURATION, "offset", "the Autoplay panel", REVISED),
    [E_BANNER] = NAMED(PUZZLE, "Autoplay banner", CFB_UI_METRIC_AUTOPLAY_BANNER, CFB_UI_METRIC_AUTOPLAY_BANNER,
                       CFB_NAMED_DURATION, "alpha", "the Autoplay banner", KEPT),
    [E_TUTORIAL] = NAMED(PUZZLE, "Puzzle tutorial prompt", CFB_UI_METRIC_TUTORIAL, CFB_UI_METRIC_TUTORIAL,
                         CFB_NAMED_CYCLE, "step", "a puzzle tutorial prompt", KEPT),
    [E_MAP_WALK] = NAMED(RAPUNZEL, "Rapunzel map walk", CFB_UI_METRIC_MAP_WALK, CFB_UI_METRIC_MAP_WALK,
                         CFB_NAMED_DURATION, "progress", "walking on the Rapunzel stage map", KEPT),
};

typedef struct {
    int open, has_last, rising, element, moved;
    int32_t last;
    uint32_t variant, idle;
    float visual, first_visual, lo, hi;
    uint64_t last_ns, high_ns, first_tick, seen_tick, steps;
    uint32_t suspended; /* ticks it was not updated at all, left out of its duration */
    double area;
    CfbActionPoint first;
} Track;

typedef struct {
    uint64_t object, seen_ns;
    int used;
    Track tracks[kTracks];
} Slot;

/* What an element did since the previous periodic report: observer calls, drawn values that changed, logical
 * updates (its count or state changed) and logical updates that came twice in one 30 Hz tick. */
typedef struct {
    uint32_t observations, visual_changes, logical, duplicates, samples;
    uint64_t change_tick;
    int ticked, has_visual;
    float lo, hi;
    double last_ms;
} Window;

/* The whole session, for the final report: complete samples, why the rest were not, and the latest one. */
typedef struct {
    uint64_t observed, started, completed, interrupted, stalled, paused, unreadable, inapplicable;
    uint64_t suspended_ticks, frozen_ticks;
    int32_t inapplicable_value;
    int has_latest;
    double latest_ms, latest_shape[3];
    uint64_t latest_frames, latest_ticks;
} Activity;

/* A device's presses of a direction: short ones end before the first repeat is due; held ones reach it. */
typedef struct {
    uint32_t presses, short_presses, held, long_held, repeats, expected, missed, premature, changes;
    uint32_t delays, intervals, interrupted;
    double longest_ms;
} PadStats;

typedef struct {
    int active, device, has_frame, premature;
    uint32_t bits, mask, frame, repeats_since, sources[kSourceHistory], source_at;
    uint64_t obs_ns, start_ns, since_ns, start_tick, previous_tick, extra_passes, orphan_repeats;
    int delay_open;
    CfbActionPoint first, previous;
} Pad;

static struct {
    CfbInterfaceProbe probe;
    atomic_int active;
    atomic_flag lock;
    Slot slots[CFB_UI_OBSERVED][kSlots];
    Pad pad;
    PadStats stats[CFB_UI_INPUTS + 1]; /* the last: directions no source explains */
    uint64_t menu_sounds[4], window_presses, window_repeats, reported_moves;
    Window window[E_COUNT];
    Activity activity[E_COUNT];
    uint64_t engine_frames, window_ticks;
    uint32_t frame;
    int has_frame;
    atomic_uint_fast64_t recorded, rejected;
} g = {.lock = ATOMIC_FLAG_INIT};

static void lock(void) {
    while (atomic_flag_test_and_set_explicit(&g.lock, memory_order_acquire)) {
    }
}

static void unlock(void) { atomic_flag_clear_explicit(&g.lock, memory_order_release); }

const CfbNamedTiming *cfb_interface_catalog(size_t *count) {
    if (count) *count = COUNT(kCatalog);
    return kCatalog;
}

static uint64_t logic_tick(void) { return g.probe.logic_ticks ? g.probe.logic_ticks() : g.engine_frames; }

static void transition(uint32_t from, uint32_t to, const CfbActionPoint *first, const CfbActionPoint *last,
                       uint32_t ticks);

void cfb_interface_probe_start(const CfbInterfaceProbe *probe) {
    atomic_store_explicit(&g.active, 0, memory_order_release);
    lock();
    memset(g.slots, 0, sizeof(g.slots));
    memset(&g.pad, 0, sizeof(g.pad));
    memset(g.stats, 0, sizeof(g.stats));
    g.window_presses = g.window_repeats = g.reported_moves = 0;
    memset(g.menu_sounds, 0, sizeof(g.menu_sounds));
    memset(g.window, 0, sizeof(g.window));
    memset(g.activity, 0, sizeof(g.activity));
    g.engine_frames = 0;
    g.has_frame = 0;
    atomic_store_explicit(&g.recorded, 0, memory_order_relaxed);
    atomic_store_explicit(&g.rejected, 0, memory_order_relaxed);
    const int usable = probe && probe->read && probe->now_ns;
    if (usable) g.probe = *probe;
    g.window_ticks = usable ? logic_tick() : 0;
    const CfbMenuProbe menu = {usable ? probe->base : 0, usable ? probe->read : NULL, usable ? probe->context : NULL,
                               usable ? probe->activity : NULL, transition};
    cfb_menu_probe_start(&menu);
    unlock();
    if (!usable) {
        cfb_validation_set_catalog(NULL, 0, 0);
        cfb_validation_set_activity(NULL);
        cfb_validation_set_screens(NULL, 0);
        cfb_validation_set_section(NULL);
        return;
    }
    cfb_validation_set_catalog(kCatalog, COUNT(kCatalog), CFB_UI_SCHEMA);
    cfb_validation_set_activity(cfb_interface_probe_activity);
    cfb_validation_set_screens(cfb_menu_screen_names(), CFB_SCREENS);
    cfb_validation_set_section(cfb_interface_probe_navigation);
    atomic_store_explicit(&g.active, 1, memory_order_release);
}

void cfb_interface_probe_counts(uint64_t *recorded, uint64_t *rejected) {
    *recorded = atomic_load_explicit(&g.recorded, memory_order_relaxed);
    *rejected = atomic_load_explicit(&g.rejected, memory_order_relaxed);
}

static int read_at(uint64_t address, void *out, size_t size) {
    return address && g.probe.read(address, out, size, g.probe.context);
}

static int read_float(uint64_t address, float *out) { return read_at(address, out, 4) && isfinite(*out); }

static int read_byte(uint64_t address, float *out) {
    uint8_t value;
    if (!read_at(address, &value, 1)) return 0;
    *out = value;
    return 1;
}

static CfbActionPoint point(uint64_t object, uint32_t kind, uint64_t now) {
    return (CfbActionPoint){.ns = now, .rendered = g.probe.rendered_frames ? g.probe.rendered_frames() : 0,
                            .actor = object, .actor_class = kind, .frame = (uint32_t)g.engine_frames,
                            .stage = cfb_menu_probe_screen()};
}

static uint32_t condition_of(int element) {
    return kCatalog[element].condition ? kCatalog[element].condition : CFB_UI_SCHEMA;
}

/* `ticks`: the 30 Hz updates the sample spans; the engine frames are its points' difference. */
static void record(int element, uint32_t metric, uint32_t variant, uint64_t ticks, const CfbActionPoint *first,
                   const CfbActionPoint *last, const float *shape) {
    const CfbNamedTiming *e = &kCatalog[element];
    CfbActionSample sample = {.behavior = (CfbTimingBehavior)e->behavior, .first = *first, .last = *last,
                              .action = metric, .variant = variant, .condition = condition_of(element),
                              .authored_ticks = (uint32_t)ticks};
    if (!(e->flags & CFB_NAMED_SCREENS)) sample.first.stage = 0;
    else if (element != E_SCREEN) sample.first.floor = cfb_menu_probe_screen();
    sample.last.stage = sample.first.stage;
    sample.last.floor = sample.first.floor;
    if (shape) {
        sample.has_shape = 1;
        memcpy(sample.shape, shape, sizeof(sample.shape));
    }
    const CfbSampleReason reason = g.probe.record ? g.probe.record(&sample) : cfb_validation_record(&sample);
    atomic_fetch_add_explicit(reason == CFB_SAMPLE_COMPLETE ? &g.recorded : &g.rejected, 1, memory_order_relaxed);
    if (reason != CFB_SAMPLE_COMPLETE) return;
    Activity *a = &g.activity[element];
    ++a->completed;
    a->has_latest = 1;
    a->latest_ms = (double)(last->ns - first->ns) * 1e-6;
    a->latest_frames = (uint32_t)(last->frame - first->frame);
    a->latest_ticks = ticks;
    for (int k = 0; k < 3; ++k) a->latest_shape[k] = shape ? shape[k] : 0.0;
    ++g.window[element].samples;
    g.window[element].last_ms = a->latest_ms;
}

static void reject(CfbTimingBehavior behavior, CfbSampleReason reason) {
    if (g.probe.reject) g.probe.reject(behavior, reason);
    else cfb_validation_reject(behavior, reason);
    atomic_fetch_add_explicit(&g.rejected, 1, memory_order_relaxed);
}

/* A logical update in the same interface tick as the element's previous one ran the tick twice; drawn values may
 * change every engine frame (an interpolated slide or tween), which is no duplicate. */
static void note(int element, int logical, int drawn, float visual) {
    Window *w = &g.window[element];
    ++w->observations;
    ++g.activity[element].observed;
    if (!w->has_visual || visual < w->lo) w->lo = visual;
    if (!w->has_visual || visual > w->hi) w->hi = visual;
    w->has_visual = 1;
    w->visual_changes += (uint32_t)drawn;
    if (!logical) return;
    const uint64_t tick = logic_tick();
    if (w->ticked && tick == w->change_tick) ++w->duplicates;
    w->change_tick = tick;
    w->ticked = 1;
    ++w->logical;
}

/* The object's slot, cleared when the object is new or was not seen for a gap. */
static Slot *slot_of(uint32_t kind, uint64_t object, uint64_t now) {
    Slot *slots = g.slots[kind], *oldest = &slots[0];
    for (int i = 0; i < kSlots; ++i) {
        if (slots[i].used && slots[i].object == object) {
            Slot *s = &slots[i];
            if (now - s->seen_ns > kGapNs) {
                for (int k = 0; k < kTracks; ++k) {
                    if (!s->tracks[k].open) continue;
                    reject(CFB_TIMING_ANIMATION, CFB_SAMPLE_PAUSE);
                    ++g.activity[s->tracks[k].element].paused;
                }
                memset(s->tracks, 0, sizeof(s->tracks));
            }
            s->seen_ns = now;
            return s;
        }
        if (!slots[i].used || slots[i].seen_ns < oldest->seen_ns) oldest = &slots[i];
    }
    memset(oldest, 0, sizeof(*oldest));
    oldest->used = 1;
    oldest->object = object;
    oldest->seen_ns = now;
    return oldest;
}

/* The time since the previous observation goes to the drawn value held over it. */
static void advance(Track *t, float visual, uint64_t now) {
    const uint64_t dt = now - t->last_ns;
    if (t->rising) t->high_ns += dt;
    t->area += (double)t->visual * (double)dt;
    if (visual != t->visual) t->rising = visual > t->visual;
    t->last_ns = now;
}

static void restart(Track *t, int element, float visual, const CfbActionPoint *now) {
    t->open = 1;
    t->element = element;
    t->first = *now;
    t->first_visual = t->lo = t->hi = visual;
    t->steps = 0;
    t->high_ns = 0;
    t->area = 0;
    t->last_ns = now->ns;
    t->first_tick = t->seen_tick = logic_tick();
    t->moved = 1;
    t->idle = 0;
    t->suspended = 0;
}

/* Ticks the element was not updated at all are the game leaving it (a suspended panel, a pause): they leave the
 * duration. A tick it was updated without counting or moving is a stall of the animation itself and stays in it. */
static void progress(Track *t, int moved, uint64_t now) {
    const uint64_t tick = logic_tick();
    if (tick != t->seen_tick) {
        t->idle += !t->moved;
        if (tick > t->seen_tick + 1) {
            const uint64_t away = now - t->last_ns, excluded = away > kTickNs ? away - kTickNs : 0;
            t->suspended += (uint32_t)(tick - t->seen_tick - 1);
            t->first.ns += excluded;
            t->last_ns += excluded;
        }
        t->seen_tick = tick;
        t->moved = 0;
    }
    t->moved |= moved;
}

/* A wrapping count's period, from one wrap to the next, with the share of it the drawn value spent rising or held
 * after rising and the drawn range. */
static void cycle(Track *t, int element, int32_t value, float visual, uint32_t metric, const CfbActionPoint *now) {
    const int changed = t->has_last && value != t->last;
    note(element, changed, t->has_last && visual != t->visual, visual);
    if (t->open) {
        advance(t, visual, now->ns);
        t->steps += (uint64_t)changed;
    }
    if (t->has_last && value < t->last) {
        if (t->open && now->ns > t->first.ns) {
            const float shape[3] = {(float)((double)t->high_ns / (double)(now->ns - t->first.ns)), t->lo, t->hi};
            record(element, metric, 0, t->steps, &t->first, now, shape);
        }
        restart(t, element, visual, now);
        ++g.activity[element].started;
    } else if (t->open) {
        if (visual < t->lo) t->lo = visual;
        if (visual > t->hi) t->hi = visual;
    }
    if (!t->open && t->has_last) t->rising = visual > t->visual;
    t->has_last = 1;
    t->last = value;
    t->visual = visual;
}

/* A count's time from reaching `from` to reaching `to` in 30 Hz updates, with its curve (where the mean drawn value
 * lies between the first and the last) and the drawn ends; one that falls or changes variant starts over, one the
 * game left for a tick is rejected. */
static void span(Track *t, int element, int32_t value, int32_t from, int32_t to, float visual, uint32_t metric,
                 uint32_t variant, const CfbActionPoint *now) {
    const int logical = t->has_last && value != t->last, drawn = t->has_last && visual != t->visual;
    if (value >= from) note(element, logical, drawn, visual);
    if (t->has_last && (value < t->last || variant != t->variant)) {
        if (t->open) {
            reject(CFB_TIMING_ANIMATION, CFB_SAMPLE_INTERRUPTED);
            ++g.activity[element].interrupted;
        }
        t->open = 0;
    }
    if (t->open) {
        progress(t, logical || drawn, now->ns);
        advance(t, visual, now->ns);
    } else if (value == from && (!t->has_last || t->last != from || variant != t->variant)) {
        restart(t, element, visual, now);
        ++g.activity[element].started;
    }
    if (t->open && value >= to && now->ns > t->first.ns) {
        const uint64_t active = logic_tick() - t->first_tick - t->suspended;
        g.activity[element].suspended_ticks += t->suspended;
        g.activity[element].frozen_ticks += t->idle;
        if (t->suspended && t->suspended >= active) {
            reject(CFB_TIMING_ANIMATION, CFB_SAMPLE_PAUSE);
            ++g.activity[element].stalled;
        } else {
            const double mean = t->area / (double)(now->ns - t->first.ns);
            const double range = (double)visual - t->first_visual;
            const float shape[3] = {fabs(range) > 1e-6 ? (float)((mean - t->first_visual) / range) : 0.5f,
                                    t->first_visual, visual};
            record(element, metric, variant, active, &t->first, now, shape);
        }
        t->open = 0;
    }
    t->has_last = 1;
    t->last = value;
    t->visual = visual;
    t->variant = variant;
}

/* ---- Menu input: the game pad module's combined state for player 0 as its previous update left it ---- */

static int pad_element(int metric, int device) {
    const int delay = metric == CFB_UI_METRIC_PAD_DELAY;
    return device == CFB_UI_INPUT_KEYBOARD ? (delay ? E_KEY_DELAY : E_KEY_INTERVAL)
         : device == CFB_UI_INPUT_DPAD     ? (delay ? E_DPAD_DELAY : E_DPAD_INTERVAL)
                                           : (delay ? E_STICK_DELAY : E_STICK_INTERVAL);
}

/* The module's button word holds the pad's and keyboard's buttons, not the stick folded onto the directions; the
 * physical source that held the direction must agree with it, or the step is nobody's. */
static int pad_device(uint32_t buttons, uint32_t bits) {
    if (!g.probe.direction_sources) return buttons & bits ? CFB_UI_INPUT_DPAD : CFB_UI_INPUT_STICK;
    uint32_t sources = 0;
    for (int i = 0; i < kSourceHistory; ++i) sources |= g.pad.sources[i];
    if (sources >> CFB_PAD_SOURCE_KEYBOARD & bits) return CFB_UI_INPUT_KEYBOARD;
    if (buttons & bits) return sources >> CFB_PAD_SOURCE_DPAD & bits ? CFB_UI_INPUT_DPAD : CFB_UI_INPUTS;
    return sources >> CFB_PAD_SOURCE_STICK & bits ? CFB_UI_INPUT_STICK : CFB_UI_INPUTS;
}

static void transition(uint32_t from, uint32_t to, const CfbActionPoint *first, const CfbActionPoint *last,
                       uint32_t ticks) {
    CfbActionPoint a = *first, b = *last;
    a.stage = from;
    a.floor = to;
    b.actor = a.actor;
    b.actor_class = a.actor_class;
    note(E_SCREEN, 1, 1, (float)to);
    ++g.activity[E_SCREEN].started;
    record(E_SCREEN, CFB_UI_METRIC_TRANSITION, 0, ticks, &a, &b, NULL);
}

static void observe_sound(uint32_t sound, uint32_t frame, uint64_t now) {
    const uint32_t kinds[4] = {CFB_UI_SOUND_CURSOR, CFB_UI_SOUND_DECIDE, CFB_UI_SOUND_CANCEL, CFB_UI_SOUND_PAGE};
    for (int i = 0; i < 4; ++i) g.menu_sounds[i] += sound == kinds[i];
    if (sound == CFB_UI_SOUND_CURSOR) cfb_menu_probe_cursor_sound(frame, now);
}

/* The press ends (released, replaced by another direction or cut by a pause): short or held, with the repeats due
 * since the held buttons last changed against those the game produced. */
static void end_press(Pad *p, uint64_t now, int counted) {
    PadStats *s = &g.stats[p->device];
    p->active = 0;
    if (!counted) return;
    const double total = (double)(now - p->start_ns) * 1e-6, held = (double)(now - p->since_ns) * 1e-6;
    if (total > s->longest_ms) s->longest_ms = total;
    if (total < kDelayMs) ++s->short_presses;
    else ++s->held;
    if (held >= kDelayMs + kIntervalMs) ++s->long_held;
    const uint32_t due = held >= kDelayMs + kLateMs ? 1u + (uint32_t)floor((held - kLateMs - kDelayMs) / kIntervalMs) : 0u;
    s->expected += due;
    if (p->repeats_since < due) ++s->missed;
    if (p->premature) ++s->premature;
}

static void pad_press(Pad *p, uint64_t player, uint64_t now, uint32_t buttons, uint32_t press) {
    if (p->active) {
        ++g.stats[p->device].changes;
        end_press(p, now, 1);
    }
    p->active = 1;
    p->bits = press;
    p->device = pad_device(buttons, press);
    p->start_ns = p->since_ns = now;
    p->start_tick = p->previous_tick = logic_tick();
    p->first = p->previous = point(player, CFB_UI_PAD, now);
    p->repeats_since = 0;
    p->premature = 0;
    p->delay_open = 1;
    ++g.stats[p->device].presses;
    ++g.window_presses;
    if (p->device < CFB_UI_INPUTS) note(pad_element(CFB_UI_METRIC_PAD_DELAY, p->device), 1, 0, 1.0f);
}

static void pad_sample(const Pad *p, uint32_t metric, uint64_t ticks, const CfbActionPoint *first,
                       const CfbActionPoint *last) {
    if (p->device >= CFB_UI_INPUTS) return;
    const int element = pad_element((int)metric, p->device);
    note(element, 1, 0, 1.0f);
    record(element, metric, (uint32_t)p->device, ticks, first, last, NULL);
}

static void pad_repeat(Pad *p, uint64_t player, uint64_t now) {
    const CfbActionPoint at = point(player, CFB_UI_PAD, now);
    PadStats *s = &g.stats[p->device];
    const double since = (double)(now - p->since_ns) * 1e-6;
    if (since < kDelayMs + kIntervalMs * p->repeats_since - kEarlyMs) p->premature = 1;
    ++s->repeats;
    ++g.window_repeats;
    const uint64_t tick = logic_tick();
    if (p->repeats_since == 0 && p->delay_open) {
        pad_sample(p, CFB_UI_METRIC_PAD_DELAY, tick - p->start_tick, &p->first, &at);
        ++s->delays;
    } else if (p->repeats_since > 0) {
        pad_sample(p, CFB_UI_METRIC_PAD_INTERVAL, tick - p->previous_tick, &p->previous, &at);
        ++s->intervals;
    } else {
        reject(CFB_TIMING_INPUT_REPEAT_BEHAVIOR, CFB_SAMPLE_INTERRUPTED);
    }
    p->delay_open = 0;
    ++p->repeats_since;
    p->previous = at;
    p->previous_tick = tick;
}

/* This observation as the menu probe takes it: the direction the menus read and the buttons that leave a screen. */
static void menu_step(uint64_t player, uint32_t frame, uint64_t now, uint32_t produced, uint64_t produced_ns,
                      uint32_t buttons, uint32_t edge, uint32_t repeat) {
    const uint32_t directions = (repeat | edge) & kDirections, step = directions & (0u - directions);
    CfbMenuInput in = {.at = point(player, CFB_UI_PAD, now), .tick = logic_tick(), .produced_ns = produced_ns,
                       .produced = produced, .confirm = edge & kLeaveButtons, .step = step,
                       .repeat = step && !(edge & step)};
    in.at.frame = frame;
    if (step) in.device = g.pad.active && (g.pad.bits & step) ? g.pad.device : pad_device(buttons, step);
    cfb_menu_probe_observe(&in);
}

static void observe_pad(uint64_t player, uint32_t frame, uint64_t now) {
    uint32_t buttons, held, edge, repeat;
    const uint64_t state = g.probe.base + kPadStates;
    if (player != 0) return;
    Pad *p = &g.pad;
    if (p->has_frame && frame == p->frame) {
        ++p->extra_passes;
        return;
    }
    if (!read_at(state + kPadButtons, &buttons, 4) || !read_at(state + kPadHeld, &held, 4) ||
        !read_at(state + kPadEdge, &edge, 4) || !read_at(state + kPadRepeat, &repeat, 4)) {
        for (int e = E_STICK_DELAY; e <= E_KEY_INTERVAL; ++e) ++g.activity[e].unreadable;
        return;
    }
    const uint32_t produced = p->has_frame ? p->frame : frame - 1u;
    const uint64_t produced_ns = p->has_frame ? p->obs_ns : now;
    if (g.probe.direction_sources) p->sources[p->source_at++ % kSourceHistory] = g.probe.direction_sources();
    if (p->has_frame && now - p->obs_ns > kGapNs && p->active) {
        reject(CFB_TIMING_INPUT_REPEAT_BEHAVIOR, CFB_SAMPLE_PAUSE);
        if (p->device < CFB_UI_INPUTS) ++g.activity[pad_element(CFB_UI_METRIC_PAD_DELAY, p->device)].paused;
        end_press(p, now, 0);
    }
    p->has_frame = 1;
    p->frame = frame;
    p->obs_ns = now;
    const uint32_t press = edge & kDirections;
    /* Another change of the held buttons while the direction stays down restarts the game's count: the next repeat is
     * due a delay after it. */
    if (p->active && held != p->mask && !press && (held & p->bits)) {
        p->since_ns = now;
        p->repeats_since = 0;
        if (p->delay_open) {
            p->delay_open = 0;
            ++g.stats[p->device].interrupted;
        }
    }
    p->mask = held;
    if (press) pad_press(p, player, now, buttons, press);
    else if (!p->active) p->orphan_repeats += (repeat & kDirections) != 0;
    else if (!(held & p->bits)) end_press(p, now, 1);
    else if (repeat & p->bits) pad_repeat(p, player, now);
    menu_step(player, frame, now, produced, produced_ns, buttons, edge, repeat);
}

static uint32_t tween_metric(uint64_t caller) {
    if (caller < g.probe.base + 5) return CFB_UI_METRIC_TWEEN_OTHER;
    const uint64_t site = caller - g.probe.base - 5;
    for (size_t i = 0; i < COUNT(kTweenCallers); ++i)
        if (site == kTweenCallers[i]) return CFB_UI_METRIC_TWEEN + (uint32_t)i;
    return CFB_UI_METRIC_TWEEN_OTHER;
}

/* Each committed update: from the first one (value 0) to the one after the value reached 1.0. */
static void observe_tween(uint64_t tween, uint64_t caller, uint64_t now) {
    uint32_t mode;
    float value, duration;
    if (!read_at(tween, &mode, 4) || !read_float(tween + 4, &value) || !read_float(tween + 8, &duration)) {
        ++g.activity[E_TWEEN].unreadable;
        return;
    }
    if (mode > 3 || duration <= 0.0f || duration > 4096.0f) return;
    Slot *s = slot_of(CFB_UI_TWEEN, tween, now);
    Track *t = &s->tracks[0];
    const CfbActionPoint at = point(tween, CFB_UI_TWEEN, now);
    const uint32_t metric = tween_metric(caller), variant = (uint32_t)lroundf(duration);
    const int changed = !t->has_last || value != t->visual;
    note(E_TWEEN, changed, changed, value);
    if (value == 0.0f) {
        if (t->open) {
            reject(CFB_TIMING_ANIMATION, CFB_SAMPLE_INTERRUPTED);
            ++g.activity[E_TWEEN].interrupted;
        }
        restart(t, E_TWEEN, value, &at);
        ++g.activity[E_TWEEN].started;
        t->variant = variant;
        t->last = (int32_t)metric;
    } else if (t->open && (variant != t->variant || (uint32_t)t->last != metric)) {
        reject(CFB_TIMING_ANIMATION, CFB_SAMPLE_INTERRUPTED);
        ++g.activity[E_TWEEN].interrupted;
        t->open = 0;
    } else if (t->open) {
        advance(t, value, now);
        if (value >= 1.0f && now > t->first.ns) {
            const double mean = t->area / (double)(now - t->first.ns);
            const float shape[3] = {(float)mean, t->first_visual, value};
            record(E_TWEEN, metric, variant, variant, &t->first, &at, shape);
            t->open = 0;
        }
    }
    t->has_last = 1;
    t->visual = value;
}

/* Only dialog type 0x30 counts its frames toward closing itself; the others never write that field (it holds
 * whatever was there, such as the sentinel 0x55555580). */
static void observe_dialog(uint64_t dialog, uint64_t now) {
    int32_t type, frames, state, count, automatic;
    if (!read_at(dialog + kDialogType, &type, 4) || !read_at(dialog + kDialogFrames, &frames, 4) ||
        !read_at(dialog + kDialogState, &state, 4) || !read_at(dialog + kDialogCount, &count, 4) ||
        !read_at(dialog + kDialogAuto, &automatic, 4)) {
        for (int e = E_DIALOG_OPEN; e <= E_DIALOG_AUTO; ++e) ++g.activity[e].unreadable;
        return;
    }
    if (type != kAutoCloseType || automatic < 0 || automatic > kAutoCloseFrames + 1) {
        ++g.activity[E_DIALOG_AUTO].inapplicable;
        g.activity[E_DIALOG_AUTO].inapplicable_value = type;
        automatic = -1;
    }
    Slot *s = slot_of(CFB_UI_DIALOG, dialog, now);
    const CfbActionPoint at = point(dialog, CFB_UI_DIALOG, now);
    const int32_t open = state == 0 ? count : -1, close = state == 2 ? count : -1;
    span(&s->tracks[0], E_DIALOG_INPUT, frames, 1, 15, (float)frames, CFB_UI_METRIC_DIALOG_INPUT, 0, &at);
    span(&s->tracks[1], E_DIALOG_OPEN, open, 1, 9, (float)open, CFB_UI_METRIC_DIALOG_OPEN, 0, &at);
    span(&s->tracks[2], E_DIALOG_CLOSE, close, 1, 7, (float)close, CFB_UI_METRIC_DIALOG_CLOSE, 0, &at);
    span(&s->tracks[3], E_DIALOG_AUTO, automatic, 1, kAutoCloseFrames, (float)automatic,
         CFB_UI_METRIC_DIALOG_AUTO_CLOSE, (uint32_t)type, &at);
}

/* The panel's warning icon scale pulse, the lit half of its blink while Autoplay plays, its slide in and out, and the
 * banner's fade. */
static void observe_autoplay(uint64_t panel, uint64_t now) {
    int32_t state, banner_state, pulse, blink, banner;
    uint8_t playing;
    float scale, slide, alpha;
    if (!read_at(panel + kAutoplayState, &state, 4) || !read_at(panel + kBannerState, &banner_state, 4) ||
        !read_at(panel + kPulse, &pulse, 4) || !read_at(panel + kBlink, &blink, 4) ||
        !read_at(panel + kBanner, &banner, 4) || !read_at(panel + kAutoplayPlaying, &playing, 1) ||
        !read_float(panel + kPulseScale, &scale) || !read_float(panel + kSlide, &slide) ||
        !read_byte(panel + kBannerAlpha, &alpha)) {
        for (int e = E_AUTOPLAY_PULSE; e <= E_BANNER; ++e) ++g.activity[e].unreadable;
        return;
    }
    Slot *s = slot_of(CFB_UI_AUTOPLAY, panel, now);
    const CfbActionPoint at = point(panel, CFB_UI_AUTOPLAY, now);
    cycle(&s->tracks[0], E_AUTOPLAY_PULSE, pulse, scale, CFB_UI_METRIC_AUTOPLAY_PULSE, &at);
    if (playing) {
        cycle(&s->tracks[1], E_AUTOPLAY_BLINK, blink, blink < 10 ? 1.0f : 0.0f, CFB_UI_METRIC_AUTOPLAY_BLINK, &at);
    } else {
        memset(&s->tracks[1], 0, sizeof(s->tracks[1]));
    }
    /* States 1 and 3 slide; state 2 shows the panel, 4 removes it. */
    const int in = state == 1 || state == 2, sliding = state == 1 || state == 3, settled = state == 2 || state == 4;
    span(&s->tracks[2], in ? E_SLIDE_IN : E_SLIDE_OUT, sliding ? 1 : settled ? 2 : 0, 1, 2, slide,
         in ? CFB_UI_METRIC_AUTOPLAY_SLIDE_IN : CFB_UI_METRIC_AUTOPLAY_SLIDE_OUT, in ? 1u : 3u, &at);
    span(&s->tracks[3], E_BANNER, banner_state == 3 ? banner : -1, 1, 0x26, alpha, CFB_UI_METRIC_AUTOPLAY_BANNER, 0,
         &at);
}

static void observe_fade(uint64_t fade, uint64_t now) {
    int32_t state, count;
    float alpha;
    if (!read_at(fade + kFadeState, &state, 4) || !read_at(fade + kFadeCount, &count, 4) ||
        !read_byte(fade + kFadeAlpha, &alpha)) {
        ++g.activity[E_FADE_IN].unreadable;
        ++g.activity[E_FADE_OUT].unreadable;
        return;
    }
    Slot *s = slot_of(CFB_UI_FADE, fade, now);
    const CfbActionPoint at = point(fade, CFB_UI_FADE, now);
    span(&s->tracks[0], E_FADE_IN, state == 0 ? count : -1, 1, 15, alpha, CFB_UI_METRIC_FADE_IN, 0, &at);
    span(&s->tracks[1], E_FADE_OUT, state == 1 ? count : -1, 1, 15, alpha, CFB_UI_METRIC_FADE_OUT, 0, &at);
}

/* The gated observers run before their window decides to update, so each sees the previous update's values. */
/* Each row the screen updates, from leaving one of its resting states to reaching the next. */
static int observe_rows(uint64_t screen, uint64_t now) {
    uint8_t hidden, extra;
    if (!read_at(screen + kRowsHidden, &hidden, 1) || !read_at(screen + kExtraRow, &extra, 1)) return 0;
    for (int i = 0; i < kRowCount; ++i) {
        if (i < kRowCount - 1 ? hidden == 3 : !extra) continue;
        const uint64_t row = screen + kRows + (uint64_t)i * kRowBytes;
        uint8_t state;
        float y, offset;
        if (!read_at(row + kRowState, &state, 1) || !read_float(row + kRowY, &y) ||
            !read_float(row + kRowOffset, &offset))
            return 0;
        Track *t = &slot_of(CFB_UI_SAVE_LIST, row, now)->tracks[0];
        const int moving = state != 0 && state != 2 && state != 6;
        const CfbActionPoint at = point(row, CFB_UI_SAVE_LIST, now);
        span(t, E_SAVE_ROW, moving ? 1 : 2, 1, 2, y + offset, CFB_UI_METRIC_SAVE_ROW, moving ? (uint32_t)state : t->variant, &at);
    }
    return 1;
}

static void observe_gated(uint64_t object, uint32_t kind, uint64_t now) {
    int32_t count;
    float visual = 0;
    Slot *s;
    CfbActionPoint at = point(object, kind, now);
    switch (kind) {
    case CFB_UI_OPTIONS_PULSE:
        if (!read_at(object + kOptionsPulse, &count, 4) || !read_float(object + kOptionsScale, &visual)) break;
        s = slot_of(kind, object, now);
        cycle(&s->tracks[0], E_OPTIONS_PULSE, count, visual, CFB_UI_METRIC_OPTIONS_PULSE, &at);
        return;
    case CFB_UI_OPTIONS_GLOW:
        if (!read_at(object + kOptionsGlow, &count, 4) || !read_byte(object + kOptionsAlpha, &visual)) break;
        s = slot_of(kind, object, now);
        cycle(&s->tracks[0], E_OPTIONS_GLOW, count, visual, CFB_UI_METRIC_OPTIONS_GLOW, &at);
        return;
    case CFB_UI_TITLE_INTRO:
        cfb_menu_probe_title_screen(logic_tick());
        if (!read_at(object + kTitleCount, &count, 4) || !read_byte(object + kTitleAlpha, &visual)) break;
        s = slot_of(kind, object, now);
        span(&s->tracks[0], E_TITLE_INTRO, count, 0, 10, visual, CFB_UI_METRIC_TITLE_INTRO, 0, &at);
        return;
    case CFB_UI_TITLE_EXIT:
        cfb_menu_probe_title_screen(logic_tick());
        if (!read_at(object + kTitleCount, &count, 4) || !read_float(object + kTitleOffset, &visual)) break;
        s = slot_of(kind, object, now);
        span(&s->tracks[0], E_TITLE_EXIT, count, 0, 4, visual, CFB_UI_METRIC_TITLE_EXIT, 0, &at);
        return;
    case CFB_UI_TUTORIAL:
        if (!read_at(object + kTutorial, &count, 4)) break;
        s = slot_of(kind, object, now);
        cycle(&s->tracks[0], E_TUTORIAL, count, (float)count, CFB_UI_METRIC_TUTORIAL, &at);
        return;
    case CFB_UI_SAVING:
        /* |sin(count * 2pi / 110)|: a period of 55 updates. */
        if (!read_at(object + kSaving, &count, 4) || count < 0) break;
        s = slot_of(kind, object, now);
        cycle(&s->tracks[0], E_SAVING, count % 55, (float)fabs(sin(count * 6.283185307179586 / 110.0)),
              CFB_UI_METRIC_SAVING, &at);
        return;
    case CFB_UI_POPUP:
        if (!read_at(object + kPopupCount, &count, 4) || !read_float(object + kPopupScale, &visual)) break;
        s = slot_of(kind, object, now);
        span(&s->tracks[0], E_POPUP, count, 0, 6, visual, CFB_UI_METRIC_POPUP_OPEN, 0, &at);
        return;
    case CFB_UI_MAP:
        /* The walk draws count / 70 of the way between two stages. */
        if (!read_at(object + kMapWalk, &count, 4)) break;
        s = slot_of(kind, object, now);
        span(&s->tracks[0], E_MAP_WALK, count, 1, kMapWalkEnd, (float)count / kMapWalkEnd, CFB_UI_METRIC_MAP_WALK, 0,
             &at);
        return;
    case CFB_UI_SAVE_LIST:
        if (!observe_rows(object, now)) break;
        return;
    default: return;
    }
    static const int kElements[CFB_UI_OBSERVED] = {
        [CFB_UI_OPTIONS_PULSE] = E_OPTIONS_PULSE, [CFB_UI_OPTIONS_GLOW] = E_OPTIONS_GLOW,
        [CFB_UI_TITLE_INTRO] = E_TITLE_INTRO, [CFB_UI_TITLE_EXIT] = E_TITLE_EXIT, [CFB_UI_TUTORIAL] = E_TUTORIAL,
        [CFB_UI_SAVING] = E_SAVING, [CFB_UI_POPUP] = E_POPUP, [CFB_UI_SAVE_LIST] = E_SAVE_ROW,
        [CFB_UI_MAP] = E_MAP_WALK};
    ++g.activity[kElements[kind]].unreadable;
}

CFB_GUEST_ABI void cfb_interface_observed(uint64_t object, uint32_t kind, uint64_t detail) {
    if (!atomic_load_explicit(&g.active, memory_order_acquire) || kind >= CFB_UI_OBSERVED) return;
    uint32_t frame = 0;
    const int has_frame = g.probe.framework && read_at(g.probe.framework + kFrameworkFrame, &frame, 4);
    lock();
    const uint64_t now = g.probe.now_ns();
    /* Without the interface clock (30 FPS) an engine frame is an interface tick. */
    if (has_frame ? !g.has_frame || frame != g.frame : kind == CFB_UI_PAD) ++g.engine_frames;
    g.frame = frame;
    g.has_frame = has_frame;
    const uint32_t frame_id = has_frame ? frame : (uint32_t)g.engine_frames;
    switch (kind) {
    case CFB_UI_PAD: observe_pad(object, frame_id, now); break;
    case CFB_UI_TWEEN: observe_tween(object, detail, now); break;
    case CFB_UI_DIALOG: observe_dialog(object, now); break;
    case CFB_UI_AUTOPLAY: observe_autoplay(object, now); break;
    case CFB_UI_FADE: observe_fade(object, now); break;
    case CFB_UI_SOUND: observe_sound((uint32_t)object, frame_id, now); break;
    default: observe_gated(object, kind, now); break;
    }
    unlock();
}

/* ---- Reports ---- */

static const char *const kDevices[CFB_UI_INPUTS] = {"D-pad", "analog stick", "keyboard"};

static int input_device(size_t entry) {
    return entry <= E_STICK_INTERVAL ? CFB_UI_INPUT_STICK
         : entry <= E_DPAD_INTERVAL  ? CFB_UI_INPUT_DPAD
                                     : CFB_UI_INPUT_KEYBOARD;
}

static int put(char *out, size_t size, int at, const char *format, ...) {
    if (at < 0 || (size_t)at >= size) return at;
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(out + at, size - (size_t)at, format, args);
    va_end(args);
    return n < 0 ? at : (size_t)(at + n) >= size ? (int)size - 1 : at + n;
}

static void input_activity(size_t entry, CfbNamedActivity *out) {
    const int device = input_device(entry), interval = entry == E_STICK_INTERVAL || entry == E_DPAD_INTERVAL ||
                                                       entry == E_KEY_INTERVAL;
    const PadStats *s = &g.stats[device];
    const size_t size = sizeof(out->detail);
    char *d = out->detail;
    int at = 0;
    if (!s->presses) {
        out->state = g.activity[entry].unreadable ? CFB_ACTIVITY_INVALID : CFB_ACTIVITY_NONE;
        at = put(d, size, at, "no %s navigation this session", kDevices[device]);
        if (g.activity[entry].unreadable)
            put(d, size, at, "; %llu unreadable pad states", (unsigned long long)g.activity[entry].unreadable);
        return;
    }
    CfbMenuCounters menu;
    cfb_menu_probe_totals(device, &menu);
    const uint32_t eligible = interval ? s->long_held : s->held;
    const uint32_t cursor_defects = menu.doubled + menu.opposite + menu.jumped;
    const uint32_t still = menu.limit + menu.transition + menu.menu_state + menu.unexplained + menu.unverified;
    /* A broken repeat or cursor step is the device's defect: its state is the initial repeat's, mentioned on both. */
    out->state = (s->missed || s->premature || cursor_defects) && !interval ? CFB_ACTIVITY_DEFECT
               : !eligible                                                  ? CFB_ACTIVITY_INSUFFICIENT
               : s->interrupted                                             ? CFB_ACTIVITY_REJECTED
                                                                            : CFB_ACTIVITY_OBSERVED;
    at = put(d, size, at, "%u short presses, %u held presses eligible for %s", s->short_presses, eligible,
             interval ? "a repeat interval" : "repeat");
    at = put(d, size, at, " | presses %u, longest %.0f ms, repeats %u (%u due), %s %u", s->presses, s->longest_ms,
             s->repeats, s->expected, interval ? "intervals" : "initial repeats", interval ? s->intervals : s->delays);
    if (s->missed) at = put(d, size, at, ", MISSED %u", s->missed);
    if (s->premature) at = put(d, size, at, ", PREMATURE %u", s->premature);
    if (s->interrupted) at = put(d, size, at, ", %u restarted by another button", s->interrupted);
    if (s->changes) at = put(d, size, at, ", direction changes %u", s->changes);
    at = put(d, size, at, " | cursor moves %u", menu.moves);
    if (menu.latencies)
        at = put(d, size, at, " (input to move %.1f ms average, %.1f ms longest)",
                 menu.latency_sum_ms / menu.latencies, menu.latency_max_ms);
    if (still)
        at = put(d, size, at, ", %u steps without a cursor move (%u legitimately blocked, %u unexplained)", still,
                 still - menu.unexplained - menu.unverified, menu.unexplained);
    if (menu.unverified) at = put(d, size, at, ", %u blocks UNVERIFIED", menu.unverified);
    if (menu.unobserved) at = put(d, size, at, ", %u on selections that cannot be read", menu.unobserved);
    if (cursor_defects) at = put(d, size, at, ", CURSOR DEFECTS %u", cursor_defects);
    at = put(d, size, at, " | repeats that moved %u, blocked %u, defective %u", menu.repeat_moves, menu.repeat_blocked,
             menu.repeat_defects);
    put(d, size, at, " | delay 7 updates (233.33 ms), interval 3 (100.00 ms)");
}

static void element_activity(size_t entry, CfbNamedActivity *out) {
    const Activity *a = &g.activity[entry];
    const CfbNamedTiming *e = &kCatalog[entry];
    const size_t size = sizeof(out->detail);
    char *d = out->detail;
    int at = 0;
    const uint64_t rejected = a->interrupted + a->stalled + a->paused;
    if (!a->observed) {
        out->state = a->unreadable ? CFB_ACTIVITY_INVALID : CFB_ACTIVITY_NONE;
        at = put(d, size, at, "%s%s", e->needs ? "requires " : "not observed this session", e->needs ? e->needs : "");
        if (a->inapplicable)
            at = put(d, size, at, " (%llu dialog updates without one, the latest of type 0x%x)",
                     (unsigned long long)a->inapplicable, (unsigned)a->inapplicable_value);
        if (a->unreadable) put(d, size, at, "; %llu unreadable reads", (unsigned long long)a->unreadable);
        return;
    }
    out->state = a->completed ? CFB_ACTIVITY_OBSERVED : rejected ? CFB_ACTIVITY_REJECTED : CFB_ACTIVITY_OBSERVED;
    at = put(d, size, at, "started %llu, completed %llu", (unsigned long long)a->started,
             (unsigned long long)a->completed);
    if (a->interrupted) at = put(d, size, at, ", interrupted %llu", (unsigned long long)a->interrupted);
    if (a->stalled) at = put(d, size, at, ", left by the game for most of it %llu", (unsigned long long)a->stalled);
    if (a->suspended_ticks)
        at = put(d, size, at, ", suspended ticks excluded %llu", (unsigned long long)a->suspended_ticks);
    if (a->frozen_ticks) at = put(d, size, at, ", frozen ticks kept %llu", (unsigned long long)a->frozen_ticks);
    if (a->paused) at = put(d, size, at, ", paused %llu", (unsigned long long)a->paused);
    if (a->unreadable) at = put(d, size, at, ", unreadable %llu", (unsigned long long)a->unreadable);
    if (!a->has_latest) return;
    at = put(d, size, at, " | latest %.2f ms, %llu updates (30 Hz), %llu engine frames", a->latest_ms,
             (unsigned long long)a->latest_ticks, (unsigned long long)a->latest_frames);
    if (e->flags & CFB_NAMED_DURATION) {
        const double distance = fabs(a->latest_shape[2] - a->latest_shape[1]);
        at = put(d, size, at, ", %s %.2f -> %.2f (%.2f", e->visual ? e->visual : "value", a->latest_shape[1],
                 a->latest_shape[2], distance);
        put(d, size, at, ", %.1f a second, curve %.2f)", a->latest_ms > 0 ? distance * 1000.0 / a->latest_ms : 0.0,
            a->latest_shape[0]);
    }
}

void cfb_interface_probe_activity(size_t entry, CfbNamedActivity *out) {
    memset(out, 0, sizeof(*out));
    if (entry >= COUNT(kCatalog)) return;
    lock();
    if (entry <= E_KEY_INTERVAL) input_activity(entry, out);
    else element_activity(entry, out);
    unlock();
}

size_t cfb_interface_probe_navigation(char *out, size_t size) {
    lock();
    const size_t written = cfb_menu_probe_report(out, size);
    unlock();
    return written;
}

void cfb_interface_title_menu(const char *token, uint32_t table, int count, int cursor) {
    if (!atomic_load_explicit(&g.active, memory_order_acquire)) return;
    lock();
    cfb_menu_probe_title_menu(token, table, count, cursor, logic_tick());
    unlock();
}

size_t cfb_interface_probe_report(double seconds, char *out, size_t size) {
    if (!out || !size) return 0;
    out[0] = 0;
    if (!atomic_load_explicit(&g.active, memory_order_acquire)) return 0;
    int used = 0;
    lock();
    const uint64_t tick = logic_tick();
    const double ticks = (double)(tick - g.window_ticks);
    g.window_ticks = tick;
    for (int i = 0; i < E_COUNT; ++i) {
        Window *w = &g.window[i];
        if (!w->observations) continue;
        const CfbNamedTiming *e = &kCatalog[i];
        char line[320];
        int n = put(line, sizeof(line), 0, "Interface telemetry | %s: %u samples", e->name, w->samples);
        if (w->samples && w->last_ms > 0) {
            n = put(line, sizeof(line), n, ", last %.1f ms", w->last_ms);
            if (e->flags & CFB_NAMED_CYCLE) n = put(line, sizeof(line), n, " (%.2f Hz)", 1000.0 / w->last_ms);
        }
        n = put(line, sizeof(line), n,
                " | observer calls %u, visual changes %u, logical updates %.1f/s (%.2f/tick), duplicate logical "
                "updates %u",
                w->observations, w->visual_changes, seconds > 0 ? w->logical / seconds : 0.0,
                ticks > 0 ? w->logical / ticks : 0.0, w->duplicates);
        if (e->visual) n = put(line, sizeof(line), n, " | %s %.3f..%.3f", e->visual, w->lo, w->hi);
        n = put(line, sizeof(line), n, "\n");
        if ((size_t)(used + n) >= size) break;
        memcpy(out + used, line, (size_t)n + 1);
        used += n;
        memset(w, 0, sizeof(*w));
    }
    uint64_t moves = 0;
    CfbMenuCounters menu[CFB_UI_INPUTS];
    for (int device = 0; device < CFB_UI_INPUTS; ++device) {
        cfb_menu_probe_totals(device, &menu[device]);
        moves += menu[device].moves;
    }
    if (g.window_presses || moves != g.reported_moves || g.window_repeats) {
        char line[512];
        const int n = put(line, sizeof(line), 0,
                          "Interface telemetry | Menu navigation: screen %s, presses %llu, repeats %llu, cursor moves "
                          "%llu | session presses/moves: stick %u/%u, D-pad %u/%u, keyboard %u/%u; unattributed presses "
                          "%u; menu sounds: cursor %llu, decide %llu, cancel %llu, page %llu; extra pad passes %llu\n",
                          cfb_menu_screen_name(cfb_menu_probe_screen()), (unsigned long long)g.window_presses,
                          (unsigned long long)g.window_repeats, (unsigned long long)(moves - g.reported_moves),
                          g.stats[CFB_UI_INPUT_STICK].presses, menu[CFB_UI_INPUT_STICK].moves,
                          g.stats[CFB_UI_INPUT_DPAD].presses, menu[CFB_UI_INPUT_DPAD].moves,
                          g.stats[CFB_UI_INPUT_KEYBOARD].presses, menu[CFB_UI_INPUT_KEYBOARD].moves,
                          g.stats[CFB_UI_INPUTS].presses, (unsigned long long)g.menu_sounds[0],
                          (unsigned long long)g.menu_sounds[1], (unsigned long long)g.menu_sounds[2],
                          (unsigned long long)g.menu_sounds[3], (unsigned long long)g.pad.extra_passes);
        if ((size_t)(used + n) < size) {
            memcpy(out + used, line, (size_t)n + 1);
            used += n;
            g.window_presses = g.window_repeats = 0;
            g.reported_moves = moves;
        }
    }
    unlock();
    return (size_t)used;
}
