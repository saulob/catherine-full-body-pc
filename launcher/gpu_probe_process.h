// The headless process that asks Vulkan for the launcher: this program started again with CFB_GPU_PROBE_OPTION.
#pragma once

#include <cstdint>

#include "graphics_cards.h"

namespace cfb {

// One probe in a child process, ended by RunProbeProcess's bounds; `run` keeps its result file apart from other runs.
GpuProbeOutcome ProbeInChildProcess(uint64_t run, const CancelFlag& cancel);

} // namespace cfb
