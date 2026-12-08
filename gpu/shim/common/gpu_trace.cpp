// cfb: see gpu_trace.h.
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#endif
#include "common/device_lost.h"
#include "common/gpu_trace.h"

namespace Common::GpuTrace {
namespace {

using DeviceLost::Operation;

constexpr u32 NumTimelines = u32(Timeline::Count);
constexpr u32 MaxNamedThreads = 8;

// A slot is valid for the reader only while its sequence number stays the one it expects (a per-slot seqlock).
// `claimed` keeps two writers that wrapped onto the same slot from interleaving; the one that loses, or that is
// older than the slot's event, drops its own.
struct Slot {
    std::atomic<bool> claimed{};
    std::atomic<u64> seq{};
    std::atomic<u32> thread{};
    std::atomic<u32> operation{};
    std::atomic<u32> timeline{};
    std::atomic<s32> result{};
    std::atomic<const char*> site{};
    std::atomic<u64> tick{};
    std::atomic<u64> timeouts{};
};

std::array<Slot, Capacity> ring;
std::atomic<u64> next_seq{1};
std::array<std::atomic<u64>, NumTimelines> submitted{};
std::array<std::atomic<u64>, NumTimelines> completed{};

void RaiseTo(std::atomic<u64>& value, u64 tick) noexcept {
    u64 current = value.load(std::memory_order_relaxed);
    while (current < tick && !value.compare_exchange_weak(current, tick, std::memory_order_relaxed)) {
    }
}

u32 ThreadId() noexcept {
    static thread_local const u32 id = DeviceLost::CurrentThreadId();
    return id;
}

bool ReadSlot(u64 seq, Event& out) noexcept {
    const Slot& slot = ring[seq % Capacity];
    if (slot.seq.load(std::memory_order_acquire) != seq) {
        return false;
    }
    out.seq = seq;
    out.thread = slot.thread.load(std::memory_order_relaxed);
    out.operation = Operation(slot.operation.load(std::memory_order_relaxed));
    out.timeline = Timeline(slot.timeline.load(std::memory_order_relaxed));
    out.result = slot.result.load(std::memory_order_relaxed);
    out.site = slot.site.load(std::memory_order_relaxed);
    out.tick = slot.tick.load(std::memory_order_relaxed);
    out.timeouts = slot.timeouts.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    return slot.seq.load(std::memory_order_relaxed) == seq;
}

void ThreadName(u32 thread, char* out, size_t size) noexcept {
    std::snprintf(out, size, "unnamed");
#ifdef _WIN32
    HANDLE handle = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, thread);
    if (!handle) {
        return;
    }
    PWSTR description = nullptr;
    if (SUCCEEDED(GetThreadDescription(handle, &description)) && description) {
        char name[64];
        if (description[0] &&
            WideCharToMultiByte(CP_UTF8, 0, description, -1, name, int(sizeof(name)), nullptr, nullptr) != 0) {
            DeviceLost::CopyDriverText(out, size, name, sizeof(name));
        }
        LocalFree(description);
    }
    CloseHandle(handle);
#else
    char path[48];
    std::snprintf(path, sizeof(path), "/proc/self/task/%u/comm", thread);
    std::FILE* file = std::fopen(path, "re");
    if (!file) {
        return;
    }
    char name[64];
    if (std::fgets(name, sizeof(name), file)) {
        name[std::strcspn(name, "\n")] = '\0';
        if (name[0]) {
            DeviceLost::CopyDriverText(out, size, name, sizeof(name));
        }
    }
    std::fclose(file);
#endif
}

void PrintThreadNames(void (*print)(const char*), const Event* events, size_t count) noexcept {
    u32 seen[MaxNamedThreads];
    u32 named = 0;
    for (size_t i = 0; i < count && named < MaxNamedThreads; ++i) {
        if (std::find(seen, seen + named, events[i].thread) == seen + named) {
            seen[named++] = events[i].thread;
        }
    }
    for (u32 i = 0; i < named; ++i) {
        char name[64];
        ThreadName(seen[i], name, sizeof(name));
        char line[128];
        std::snprintf(line, sizeof(line), "GPU timeline: thread %u is %s", seen[i], name);
        print(line);
    }
}

void PrintEvent(void (*print)(const char*), const Event& event) noexcept {
    char timeline[48] = "";
    if (event.timeline != Timeline::None) {
        std::snprintf(timeline, sizeof(timeline), " %s tick %llu", TimelineName(event.timeline),
                      (unsigned long long)event.tick);
    } else if (event.tick) {
        std::snprintf(timeline, sizeof(timeline), " tick %llu", (unsigned long long)event.tick);
    }
    char timeouts[48] = "";
    if (event.timeouts) {
        std::snprintf(timeouts, sizeof(timeouts), " after %llu timeouts", (unsigned long long)event.timeouts);
    }
    char line[256];
    std::snprintf(line, sizeof(line), "GPU timeline: #%llu thread %u %s (%s)%s: %s (%d)%s",
                  (unsigned long long)event.seq, event.thread, DeviceLost::OperationName(event.operation),
                  event.site ? event.site : "", timeline, ResultName(event.result), event.result, timeouts);
    print(line);
}

} // namespace

const char* TimelineName(Timeline timeline) noexcept {
    switch (timeline) {
    case Timeline::None:
        return "none";
    case Timeline::Draw:
        return "draw";
    case Timeline::Present:
        return "present";
    case Timeline::Flip:
        return "flip";
    case Timeline::SparseBind:
        return "sparse bind";
    case Timeline::Count:
        break;
    }
    return "unknown";
}

const char* ResultName(s32 result) noexcept {
    switch (result) {
    case 0:
        return "VK_SUCCESS";
    case 1:
        return "VK_NOT_READY";
    case 2:
        return "VK_TIMEOUT";
    case 1000001003:
        return "VK_SUBOPTIMAL_KHR";
    case -1:
        return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case -2:
        return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case -3:
        return "VK_ERROR_INITIALIZATION_FAILED";
    case -4:
        return "VK_ERROR_DEVICE_LOST";
    case -13:
        return "VK_ERROR_UNKNOWN";
    case -1000000000:
        return "VK_ERROR_SURFACE_LOST_KHR";
    case -1000001004:
        return "VK_ERROR_OUT_OF_DATE_KHR";
    case -1000255000:
        return "VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT";
    default:
        return "unnamed result";
    }
}

void RecordCall(Operation operation, const char* site, s32 result, u64 tick, Timeline timeline,
                u64 timeouts) noexcept {
    const u64 seq = next_seq.fetch_add(1, std::memory_order_relaxed);
    Slot& slot = ring[seq % Capacity];
    if (!slot.claimed.exchange(true, std::memory_order_acquire)) {
        if (slot.seq.load(std::memory_order_relaxed) < seq) {
            slot.seq.store(0, std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);
            slot.thread.store(ThreadId(), std::memory_order_relaxed);
            slot.operation.store(u32(operation), std::memory_order_relaxed);
            slot.timeline.store(u32(timeline), std::memory_order_relaxed);
            slot.result.store(result, std::memory_order_relaxed);
            slot.site.store(site, std::memory_order_relaxed);
            slot.tick.store(tick, std::memory_order_relaxed);
            slot.timeouts.store(timeouts, std::memory_order_relaxed);
            slot.seq.store(seq, std::memory_order_release);
        }
        slot.claimed.store(false, std::memory_order_release);
    }
    const bool submission = operation == Operation::QueueSubmit || operation == Operation::QueueBindSparse;
    if (submission && result == DeviceLost::Success && timeline < Timeline::Count) {
        RaiseTo(submitted[u32(timeline)], tick);
    }
}

void SetCompletedTick(Timeline timeline, u64 tick) noexcept {
    if (timeline < Timeline::Count) {
        RaiseTo(completed[u32(timeline)], tick);
    }
}

Ticks TimelineTicks(Timeline timeline) noexcept {
    if (timeline >= Timeline::Count) {
        return {};
    }
    return {submitted[u32(timeline)].load(std::memory_order_relaxed),
            completed[u32(timeline)].load(std::memory_order_relaxed)};
}

size_t Snapshot(Event* out, size_t capacity) noexcept {
    const u64 last = next_seq.load(std::memory_order_acquire) - 1;
    const u64 kept = std::min<u64>({last, Capacity, capacity});
    size_t count = 0;
    for (u64 seq = last - kept + 1; seq <= last && kept; ++seq) {
        if (ReadSlot(seq, out[count])) {
            ++count;
        }
    }
    return count;
}

void Print(void (*print)(const char* line)) noexcept {
    if (!print) {
        return;
    }
    char line[160];
    for (u32 i = u32(Timeline::Draw); i < NumTimelines; ++i) {
        const Ticks ticks = TimelineTicks(Timeline(i));
        if (ticks.submitted || ticks.completed || Timeline(i) == Timeline::Draw) {
            std::snprintf(line, sizeof(line), "GPU timeline: %s submitted tick %llu, completed tick %llu",
                          TimelineName(Timeline(i)), (unsigned long long)ticks.submitted,
                          (unsigned long long)ticks.completed);
            print(line);
        }
    }
    Event events[Capacity];
    const size_t count = Snapshot(events, Capacity);
    std::snprintf(line, sizeof(line), "GPU timeline: last %zu Vulkan calls, oldest first", count);
    print(line);
    for (size_t i = 0; i < count; ++i) {
        PrintEvent(print, events[i]);
    }
    PrintThreadNames(print, events, count);
}

} // namespace Common::GpuTrace
