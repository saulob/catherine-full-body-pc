// cfb: always-on bounded timeline of the guarded Vulkan calls (submissions, sparse binds, acquires, presents,
// semaphore and fence waits) and of each timeline's submitted and completed ticks. Recording is lock-free and
// allocation-free; the device-lost owner prints it once, from memory, without calling the device.
#pragma once
#include <cstddef>
#include "common/types.h"

namespace Common::DeviceLost {
enum class Operation : u32;
}

namespace Common::GpuTrace {

inline constexpr u32 Capacity = 256;

// Each timeline semaphore counts its own ticks: a tick only means something with its timeline.
enum class Timeline : u32 { None, Draw, Present, Flip, SparseBind, Count };

const char* TimelineName(Timeline timeline) noexcept;
const char* ResultName(s32 result) noexcept;

struct Event {
    u64 seq;
    u32 thread;
    DeviceLost::Operation operation;
    Timeline timeline;
    const char* site; // a string literal of the call site
    s32 result;
    u64 tick;
    u64 timeouts;
};

struct Ticks {
    u64 submitted;
    u64 completed;
};

void RecordCall(DeviceLost::Operation operation, const char* site, s32 result, u64 tick, Timeline timeline,
                u64 timeouts = 0) noexcept;
void SetCompletedTick(Timeline timeline, u64 tick) noexcept;
[[nodiscard]] Ticks TimelineTicks(Timeline timeline) noexcept;

// The newest events, oldest first; entries being rewritten while they are read are left out.
size_t Snapshot(Event* out, size_t capacity) noexcept;

void Print(void (*print)(const char* line)) noexcept;

} // namespace Common::GpuTrace
