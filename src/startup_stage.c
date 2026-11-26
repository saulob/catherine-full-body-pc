#include "startup_stage.h"
#include <stdio.h>

static const char *const names[CFB_STARTUP_STAGE_COUNT] = {
    "log ready",
    "game files ready",
    "processor supported",
    "game build identified",
    "crash handler installed",
    "runtime started",
    "boot image loaded",
    "guest memory ready",
    "Vulkan instance created",
    "GPU selected",
    "Vulkan device created",
    "swapchain created",
    "renderer and pipeline cache created",
    "GPU ready",
    "imports resolved",
    "linked modules initialized",
    "guest entry",
    "first frame presented",
};

_Static_assert(CFB_STARTUP_STAGE_COUNT <= 32, "one bit per stage");
static unsigned reached;
static const char *last = "process start";

const char *cfb_startup_stage_name(int stage) {
    return stage >= 0 && stage < CFB_STARTUP_STAGE_COUNT ? names[stage] : NULL;
}

void cfb_startup_stage(CfbStartupStage stage, const char *detail) {
    const char *name = cfb_startup_stage_name((int)stage);
    if (!name) return;
    const unsigned bit = 1u << (unsigned)stage;
    if (__atomic_fetch_or(&reached, bit, __ATOMIC_ACQ_REL) & bit) return;
    __atomic_store_n(&last, name, __ATOMIC_RELEASE);
    if (detail && *detail) printf(CFB_STARTUP_PREFIX "%s (%s)\n", name, detail);
    else printf(CFB_STARTUP_PREFIX "%s\n", name);
}

const char *cfb_startup_stage_last(void) { return __atomic_load_n(&last, __ATOMIC_ACQUIRE); }
