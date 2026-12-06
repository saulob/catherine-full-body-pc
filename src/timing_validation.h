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
} CfbActionSample;

typedef struct {
    double original_ms, current_ms, original_range_ms, current_range_ms;
    double original_ticks, current_ticks, original_world, current_world;
    unsigned original_count, current_count;
} CfbTimingComparison;

typedef enum {
    CFB_VALIDATION_UNVERIFIED, CFB_VALIDATION_INSUFFICIENT, CFB_VALIDATION_PASS,
    CFB_VALIDATION_FAST, CFB_VALIDATION_SLOW, CFB_VALIDATION_INCONSISTENT
} CfbTimingStatus;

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
size_t cfb_validation_finish(char *out, size_t size);

#ifdef __cplusplus
}
#endif

#endif
