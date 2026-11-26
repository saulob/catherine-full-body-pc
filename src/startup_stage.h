#ifndef STARTUP_STAGE_H
#define STARTUP_STAGE_H
#ifdef __cplusplus
extern "C" {
#endif

/* Completed startup stages, in the order a normal start reaches them. Each one is logged once as
 * "Startup: <name>" when it has succeeded; some are skipped (no launcher, --cpu-only). */
typedef enum {
    CFB_STARTUP_LOG_READY,
    CFB_STARTUP_GAME_FILES,
    CFB_STARTUP_PROCESSOR,
    CFB_STARTUP_GAME_BUILD,
    CFB_STARTUP_CRASH_HANDLER,
    CFB_STARTUP_RUNTIME,
    CFB_STARTUP_BOOT_IMAGE,
    CFB_STARTUP_GUEST_MEMORY,
    CFB_STARTUP_VULKAN_INSTANCE,
    CFB_STARTUP_GPU_SELECTED,
    CFB_STARTUP_VULKAN_DEVICE,
    CFB_STARTUP_SWAPCHAIN,
    CFB_STARTUP_RENDERER,
    CFB_STARTUP_GPU_READY,
    CFB_STARTUP_IMPORTS,
    CFB_STARTUP_MODULES,
    CFB_STARTUP_GUEST_ENTRY,
    CFB_STARTUP_FIRST_FRAME,
    CFB_STARTUP_STAGE_COUNT
} CfbStartupStage;

#define CFB_STARTUP_PREFIX "Startup: "

/* NULL outside the enum. */
const char *cfb_startup_stage_name(int stage);

/* Logs the stage once, with `detail` in parentheses when it is not NULL or empty. Any thread. */
void cfb_startup_stage(CfbStartupStage stage, const char *detail);

/* The last stage logged, "process start" before any. Safe in a fatal handler: no locks, no allocation. */
const char *cfb_startup_stage_last(void);

#ifdef __cplusplus
}
#endif
#endif
