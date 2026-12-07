/* Native frame-phase and puzzle action measurements. */
#ifndef CFB_GAMEPLAY_PROBE_H
#define CFB_GAMEPLAY_PROBE_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CFB_PROBE_UPDATE, CFB_PROBE_STEP, CFB_PROBE_DONE, CFB_PROBE_LENGTH,
    CFB_PROBE_TASK_UPDATE, CFB_PROBE_PROCESS, CFB_PROBE_RENDER, CFB_PROBE_SCENE_DRAW, CFB_PROBE_ANIMATION,
    CFB_PROBE_RENDER_WORKER,
    CFB_PROBE_ENTRIES,
};

typedef struct {
    const char *build;
    uint32_t framework;                    /* +4 total time, +0xc frame count */
    uint32_t action_reset;                 /* +0x17c = 0, +0x178 = esi */
    uint32_t action_tick;                  /* +0x17c += 1 */
    uint32_t entries[CFB_PROBE_ENTRIES];   /* character update, action step, completion check, motion length */
    uint8_t prologue[CFB_PROBE_ENTRIES];   /* whole instructions moved into each thunk, without rip-relative ones */
    uint32_t puzzle_manager;               /* +0x88 player 0, +0x668 stage (+0x18 stage, +0x1c floor) */
    uint32_t player_table;                 /* PZL_GET_WIN/PZL_PLAYER_MY_NO's player object table */
    uint32_t player_vtable;
    uint32_t board_owner;                  /* +0x78260: the block grid the support checks read */
    uint32_t support_check;                /* lea of board_owner, cell lookup, test [cell+0x10], 1 */
    uint32_t cell_lookup;
} CfbProbeSites;

/* The native cell lookup's grid; it wraps every axis, and the capture reads the cell it wraps to. */
enum { CFB_PUZZLE_WIDTH = 16, CFB_PUZZLE_HEIGHT = 48, CFB_PUZZLE_DEPTH = 16, CFB_PUZZLE_CELL_BYTES = 0x28 };
int64_t cfb_puzzle_cell_offset(int32_t x, int32_t y, int32_t z);

const CfbProbeSites *cfb_probe_sites(const char *build);
const CfbLocator *cfb_probe_locators(size_t *count);
int cfb_probe_check(const uint8_t *image, uint64_t size, const CfbProbeSites *sites, char *error, size_t error_size);

#define CFB_PROBE_THUNK_BYTES 96
#define CFB_PROBE_BLOCK_BYTES (CFB_PROBE_THUNK_BYTES * CFB_PROBE_ENTRIES)
#define CFB_PROBE_ACTION_THUNK_BYTES 160
#define CFB_PROBE_ACTION_BLOCK_BYTES (2 * CFB_PROBE_ACTION_THUNK_BYTES)

/* Builds the counting thunks into `block`, which will execute at `block_address`: each counts its calls with a
 * locked add, keeps the last rdi, runs the moved prologue and jumps back. */
int cfb_probe_build_thunks(uint8_t *block, uint64_t block_address, const uint8_t *image, const CfbProbeSites *sites);
void cfb_probe_build_action_thunks(uint8_t *block, const uint8_t *image, const CfbProbeSites *sites);
uint64_t cfb_probe_thunk_code(uint64_t block_address, int entry);

typedef struct {
    uint64_t action_reset, action_tick; /* optional action thunk addresses */
    uint64_t block_address;
    uint64_t action_step;
} CfbProbeHooks;

int cfb_probe_plan(const uint8_t *image, uint64_t size, const CfbProbeSites *sites, const CfbProbeHooks *hooks,
                   CfbPatchSet *out, char *error, size_t error_size);

typedef int (*CfbProbeRead)(uint64_t address, void *out, size_t size, void *context);

struct CfbGpuMorphSample;
typedef int (*CfbMorphSink)(const struct CfbGpuMorphSample *sample);
#define CFB_MORPH_THUNK_BYTES 32
int cfb_morph_plan(const uint8_t *image, uint64_t size, const CfbProbeSites *sites, uint8_t *thunk,
                   CfbPatchSet *out, char *error, size_t error_size);
void cfb_morph_start(const uint8_t *thunk, CfbProbeRead read, CfbMorphSink sink);

typedef struct {
    uint64_t base; /* guest address of image offset 0 */
    const CfbProbeSites *sites;
    const uint8_t *block; /* the thunks, for their counters */
    CfbProbeRead read;
    void *read_context;
    const char *mode; /* "120 FPS step+...", or "30 FPS" */
    int action_details;
    unsigned native_hz;
    uint64_t (*rendered_frames)(void);
    unsigned timing_groups;
} CfbProbeContext;

void cfb_probe_start(const CfbProbeContext *context);
int cfb_probe_active(void);
void cfb_probe_stop(void);
size_t cfb_probe_session(char *out, size_t size);
size_t cfb_probe_capture_report(char *out, size_t size);
/* The bounded replay fixture of the captured pull episodes ("CFBPZL" format, see gameplay_probe.c). */
size_t cfb_probe_capture_fixture(uint8_t *out, size_t size);
/* The pieces the session log persists as episodes complete: the report is the header, then each episode's text; the
 * fixture is its header, then each episode's bytes. Episodes complete in order and never change afterwards. Every
 * export gives up (returns 0) when the capture stays locked, as when a hang stopped the game thread inside it. */
unsigned cfb_probe_capture_completed(void);
size_t cfb_probe_capture_header(char *out, size_t size);
size_t cfb_probe_capture_episode_report(unsigned episode, char *out, size_t size);
size_t cfb_probe_capture_episode_fixture(unsigned episode, uint8_t *out, size_t size);
/* One line: the build, image base and the grid and fixture layout the episodes are read with. */
size_t cfb_probe_capture_layout(char *out, size_t size);
/* The crash handler's summary and the rolling recent action steps: no lock, no allocation. */
size_t cfb_probe_crash_note(unsigned persisted, char *out, size_t size);
/* The action step observer: a character's state after the native step returned. */
void cfb_probe_observe_step(uint64_t character);
/* The validation behavior of an authored puzzle state of player 1, or -1. */
int cfb_probe_phase_behavior(uint32_t state, uint32_t state2);
int cfb_probe_install_script(uint8_t *image, uint64_t size, const CfbProbeSites *sites, char *error, size_t error_size);

CFB_GUEST_ABI void cfb_probe_action_reset(const uint8_t *character, uint64_t caller, uint64_t rax);
CFB_GUEST_ABI void cfb_probe_action_tick(const uint8_t *character, uint64_t caller);
CFB_GUEST_ABI void cfb_probe_action_step(uint8_t *character, uint8_t *busy);

/* One "Gameplay" block for the window since the previous call. Any one thread. */
size_t cfb_probe_report(double seconds, char *out, size_t size);

#ifdef __cplusplus
}
#endif

#endif
