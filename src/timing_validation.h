#ifndef CFB_TIMING_VALIDATION_H
#define CFB_TIMING_VALIDATION_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CFB_TIMING_WALK, CFB_TIMING_CLIMB, CFB_TIMING_DESCEND, CFB_TIMING_PUSH, CFB_TIMING_PULL,
    CFB_TIMING_HANG, CFB_TIMING_RELEASE, CFB_TIMING_FALL, CFB_TIMING_LAND, CFB_TIMING_BLOCK,
    CFB_TIMING_COLLAPSE, CFB_TIMING_ENEMY_MOVE, CFB_TIMING_ENEMY_ATTACK, CFB_TIMING_BOSS,
    CFB_TIMING_SYNC, CFB_TIMING_SCR_TIME, CFB_TIMING_GET_TIME, CFB_TIMING_IFTIME_START,
    CFB_TIMING_EVENT, CFB_TIMING_PUZZLE_TIMER, CFB_TIMING_INPUT_REPEAT_BEHAVIOR, CFB_TIMING_ANIMATION,
    CFB_TIMING_CAMERA, CFB_TIMING_HANG_MOVE, CFB_TIMING_PULL_UP, CFB_TIMING_BEHAVIORS
} CfbTimingBehavior;

typedef enum {
    CFB_SAMPLE_COMPLETE, CFB_SAMPLE_INTERRUPTED, CFB_SAMPLE_DISCONTINUITY, CFB_SAMPLE_PAUSE,
    CFB_SAMPLE_UNREADABLE, CFB_SAMPLE_OPEN_AT_EXIT, CFB_SAMPLE_REASONS
} CfbSampleReason;

typedef struct {
    uint64_t ns, rendered, actor, scene;
    uint32_t frame, actor_class, stage, floor, difficulty, state, state2;
    int32_t cell[3];
    float world[3];
    uint64_t animation_slot, animation_clip;
    float animation_time, animation_length;
} CfbActionPoint;

typedef struct {
    CfbTimingBehavior behavior;
    CfbActionPoint first, last;
    uint32_t action, variant, condition, authored_ticks;
    float animation_advance;
    int has_position;
    /* Interface telemetry: a cycle stores duty, lowest and highest drawn value; a span stores its progress curve
     * (mean of the normalized progress), first and last drawn value. */
    int has_shape;
    float shape[3];
} CfbActionSample;

typedef struct {
    double original_ms, current_ms, original_range_ms, current_range_ms;
    double original_ticks, current_ticks, original_world, current_world;
    unsigned original_count, current_count;
    int shaped;
    double original_shape[3], current_shape[3];
} CfbTimingComparison;

typedef enum {
    CFB_VALIDATION_UNVERIFIED, CFB_VALIDATION_INSUFFICIENT, CFB_VALIDATION_PASS,
    CFB_VALIDATION_FAST, CFB_VALIDATION_SLOW, CFB_VALIDATION_INCONSISTENT, CFB_VALIDATION_MISMATCH
} CfbTimingStatus;

/* SCREENS: the group's stage and floor are the screens the sample started and ended on. */
enum { CFB_NAMED_CYCLE = 1, CFB_NAMED_DURATION = 2, CFB_NAMED_SHAPE = 4, CFB_NAMED_SCREENS = 8 };
#define CFB_NAMED_ANY_VARIANT UINT32_MAX

/* A reported timing: the groups of behavior whose action lies in [action, action_last] and whose variant matches. */
typedef struct {
    const char *section, *name;
    uint32_t behavior, action, action_last, variant, flags;
    const char *visual, *needs; /* what a session must show for samples, or NULL */
    uint32_t condition;         /* the samples' condition it compares; 0: the catalog's schema */
} CfbNamedTiming;

/* What a session showed of a named timing besides its complete samples, for the report's coverage. */
typedef enum {
    CFB_ACTIVITY_UNKNOWN,      /* no telemetry about it */
    CFB_ACTIVITY_NONE,         /* not exercised */
    CFB_ACTIVITY_OBSERVED,     /* observed without a complete sample */
    CFB_ACTIVITY_REJECTED,     /* its samples were rejected (interrupted, stalled, paused) */
    CFB_ACTIVITY_INVALID,      /* instrumentation failure: unreadable or impossible values */
    CFB_ACTIVITY_INSUFFICIENT, /* exercised without an opportunity for a sample (short presses) */
    CFB_ACTIVITY_DEFECT,       /* the session itself shows the original semantics broken (a missed or early repeat) */
} CfbActivityState;
typedef struct {
    CfbActivityState state;
    char detail[768];
} CfbNamedActivity;
/* Called by cfb_validation_finish, outside its lock, once per catalog entry. */
typedef void (*CfbNamedActivityFn)(size_t entry, CfbNamedActivity *out);

uint64_t cfb_validation_now_ns(void);
/* ps4_estimates: the game's RSQRTPS/RCPPS give the PS4's results (natively or corrected). Without them puzzle
 * mechanics can differ, so the session neither matches nor replaces a stored baseline. */
void cfb_validation_start(const char *user_dir, const char *build, const char *fingerprint, int requested,
                          int ps4_estimates);
/* This session's samples stay out of the stored baseline: the report names why. */
void cfb_validation_withhold_baseline(const char *reason);
int cfb_validation_contiguous(const CfbActionPoint *previous, const CfbActionPoint *now, unsigned cadence);
int cfb_validation_wait_contiguous(const CfbActionPoint *previous, const CfbActionPoint *now,
                                   uint32_t previous_pc, uint32_t pc, uint32_t previous_wait, uint32_t wait);
CfbSampleReason cfb_validation_movement_boundary(CfbActionSample *sample, const CfbActionPoint *previous,
                                               const CfbActionPoint *end, uint32_t state_mask, uint32_t counter);
CfbSampleReason cfb_validation_record(const CfbActionSample *sample);
void cfb_validation_reject(CfbTimingBehavior behavior, CfbSampleReason reason);
CfbTimingStatus cfb_validation_classify(const CfbTimingComparison *comparison);
CfbTimingStatus cfb_validation_classify_named(const CfbTimingComparison *comparison, uint32_t flags);
/* entries must outlive the session. Stored groups of the catalog's behaviors whose condition is not their entry's
 * (or the schema's) are discarded. */
void cfb_validation_set_catalog(const CfbNamedTiming *entries, size_t count, uint32_t schema);
void cfb_validation_set_activity(CfbNamedActivityFn activity);
/* The names a SCREENS entry's stage and floor index; they must outlive the session. */
void cfb_validation_set_screens(const char *const *names, size_t count);
/* A further section of the final report, written like cfb_validation_finish; called outside its lock. */
typedef size_t (*CfbReportSectionFn)(char *out, size_t size);
void cfb_validation_set_section(CfbReportSectionFn section);
size_t cfb_validation_finish(char *out, size_t size);

#ifdef __cplusplus
}
#endif

#endif
