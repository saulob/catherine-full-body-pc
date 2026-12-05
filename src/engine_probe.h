/* The engine's own state, read without hooks for the hang report and the engine-progress watch: the frame count, flags
 * and render buffer of its frame state, the frame heap, both GPU contexts' completion labels, the job queues and the
 * fiber list. Every layout it reads is verified in the executable first. */
#ifndef CFB_ENGINE_PROBE_H
#define CFB_ENGINE_PROBE_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *build;     /* CfbGameBuild key */
    uint32_t framework;    /* +0 flags, +4 total time, +8 frame time, +0xc frame count, +0x48 frame heap, +0x154 buffer */
    uint32_t graphics;     /* +0xc8 VideoOut handle, +0xd0 display buffer, +0xe8 GPU contexts, +0x6e8 fiber list */
    uint32_t job_queues;   /* three queue pointers: resource, update, render */
    uint32_t fiber_yield_head;
    uint32_t fiber_thread_check;
    uint32_t context_select;
    uint32_t label_wait;
    uint32_t job_post;
    uint32_t job_take;
    uint32_t heap_alloc;
    uint32_t heap_reset;
    uint32_t heap_user;
    uint32_t render_toggle;
} CfbEngineSites;

const CfbEngineSites *cfb_engine_sites(const char *build);
const CfbLocator *cfb_engine_locators(size_t *count);
/* 1 when every layout the probe reads is the verified one; 0 with the first difference. Reads only. */
int cfb_engine_check(const uint8_t *image, uint64_t size, const CfbEngineSites *sites, char *error, size_t error_size);

#define CFB_ENGINE_JOB_QUEUES 3
#define CFB_ENGINE_FIBERS 16
#define CFB_ENGINE_GPU_DONE 0xdeadbeefu

/* Reads `size` bytes at a host address; 0 when they are not readable. Must not fault. */
typedef int (*CfbEngineRead)(uint64_t address, void *out, size_t size, void *context);

typedef struct {
    int valid;
    int32_t read, write, capacity, state;
    uint64_t last_job; /* the routine of the job taken last */
} CfbEngineQueue;

typedef struct {
    uint64_t address, entry;
    uint32_t flags;
} CfbEngineFiber;

typedef struct {
    int valid;
    uint32_t flags, frame_count, frame_rate;
    float total_time, frame_time;
    uint32_t buffer;
    int heap_valid;
    uint64_t heap_used, heap_size;
    int display_buffer;
    struct {
        int valid;
        uint32_t label;
        uint8_t submitted;
        uint64_t label_address;
    } contexts[2];
    CfbEngineQueue queues[CFB_ENGINE_JOB_QUEUES];
    unsigned fibers;
    int fibers_truncated;
    CfbEngineFiber fiber[CFB_ENGINE_FIBERS];
} CfbEngineSnapshot;

/* `base` is where the image is mapped. Fields that cannot be read stay invalid; never faults with a safe `read`. */
void cfb_engine_snapshot(uint64_t base, const CfbEngineSites *sites, CfbEngineRead read, void *context,
                         CfbEngineSnapshot *out);
/* Several lines, each ending in '\n'; addresses inside the image are shown as image offsets. */
size_t cfb_engine_format(const CfbEngineSnapshot *snapshot, uint64_t base, uint64_t image_size, char *out, size_t size);

/* The frame state and both GPU labels only: cheap enough for every vblank. 0 when the frame state is unreadable. */
typedef struct {
    uint32_t frame_count, flags, buffer;
    int labels_valid;
    uint32_t labels[2];
    uint64_t label_addresses[2];
} CfbEngineTick;
int cfb_engine_tick(uint64_t base, const CfbEngineSites *sites, CfbEngineRead read, void *context, CfbEngineTick *out);

/* The frame count alone, for a progress watch; 0 with *ok 0 when unreadable. */
uint32_t cfb_engine_frame_count(uint64_t base, const CfbEngineSites *sites, CfbEngineRead read, void *context, int *ok);

#ifdef __cplusplus
}
#endif

#endif
