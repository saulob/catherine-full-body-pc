/* DEBUG_SAULO: the puzzle character's action path measured where it runs. Two leaf helpers (the action reset and the
 * counter increment) become host routines doing the same writes; four entries count their calls through thunks.
 * Nothing the game computes changes. Temporary, removed at the final review. */
#ifndef CFB_GAMEPLAY_PROBE_H
#define CFB_GAMEPLAY_PROBE_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { CFB_PROBE_UPDATE, CFB_PROBE_STEP, CFB_PROBE_DONE, CFB_PROBE_LENGTH, CFB_PROBE_ENTRIES };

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
} CfbProbeSites;

const CfbProbeSites *cfb_probe_sites(const char *build);
const CfbLocator *cfb_probe_locators(size_t *count);
int cfb_probe_check(const uint8_t *image, uint64_t size, const CfbProbeSites *sites, char *error, size_t error_size);

#define CFB_PROBE_THUNK_BYTES 80
#define CFB_PROBE_BLOCK_BYTES (CFB_PROBE_THUNK_BYTES * 4)

/* Builds the four counting thunks into `block`, which will execute at `block_address`: each counts its calls with a
 * locked add, keeps the last rdi, runs the moved prologue and jumps back. */
int cfb_probe_build_thunks(uint8_t *block, uint64_t block_address, const uint8_t *image, const CfbProbeSites *sites);
uint64_t cfb_probe_thunk_code(uint64_t block_address, int entry);

typedef struct {
    uint64_t action_reset, action_tick; /* host routines, CFB_GUEST_ABI */
    uint64_t block_address;
} CfbProbeHooks;

int cfb_probe_plan(const uint8_t *image, uint64_t size, const CfbProbeSites *sites, const CfbProbeHooks *hooks,
                   CfbPatchSet *out, char *error, size_t error_size);

typedef int (*CfbProbeRead)(uint64_t address, void *out, size_t size, void *context);

typedef struct {
    uint64_t base; /* guest address of image offset 0 */
    const CfbProbeSites *sites;
    const uint8_t *block; /* the thunks, for their counters */
    CfbProbeRead read;
    void *read_context;
    const char *mode; /* "60 FPS (Experimental) step+...", or "30 FPS" */
} CfbProbeContext;

void cfb_probe_start(const CfbProbeContext *context);
int cfb_probe_active(void);
void cfb_probe_stop(void);

CFB_GUEST_ABI void cfb_probe_action_reset(uint8_t *character, uint32_t action);
CFB_GUEST_ABI void cfb_probe_action_tick(uint8_t *character);

/* One "DEBUG_SAULO Gameplay" block for the window since the previous call. Any one thread. */
size_t cfb_probe_report(double seconds, char *out, size_t size);

#ifdef __cplusplus
}
#endif

#endif
