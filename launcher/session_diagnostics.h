// How a session ended, read from its log text alone: the lines the crash handler, the GPU device-lost monitor, the
// runtime's STOP and ERROR paths, the startup stages and the clean exit write. Nothing is queried again.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cfb {

enum class Termination {
    kCleanExit,
    kDeviceLost,
    kGpuAssertion,
    kOutOfMemory,
    kNativeException,
    kRuntimeFatal,
    kStartupFailure,
    kUnknown,
};

inline constexpr size_t kMostHeapLines = 16;

struct SessionDiagnostics {
    Termination termination = Termination::kUnknown;
    std::optional<int> exit_code;
    // The line that ended the session: the STOP, ERROR or crash event, without its prefix.
    std::string reason;
    std::string vulkan_operation; // "vkQueueSubmit (submit)"
    std::optional<int> vulkan_result;
    std::optional<uint64_t> scheduler_tick;
    std::string gpu_device; // model, vendor, driver and Vulkan version as the renderer logged them
    std::string gpu_driver; // the device-lost capture's "driver 0x..."
    std::string device_fault;
    std::vector<std::string> heap_budget;
    size_t gpu_timelines = 0;
    size_t stop_lines = 0;
    std::string exception; // "0xC0000005 (ACCESS_VIOLATION)"
    std::string faulting_module;
    std::optional<uint64_t> process_id;
    std::string last_stage; // empty when the log records none (older logs)
    bool reached_guest = false;
    std::string minidump_note; // what the crash handler said of the minidump
    std::string hang_report;
    std::string launcher_stage;        // the last launcher window startup stage logged, empty when none
    std::string launcher_failed_stage; // the first one logged as failed
};

SessionDiagnostics ClassifySessionLog(std::string_view text);

// "launcher stopped after window" when the launcher window's startup ended without failing, showing it or the session
// ending cleanly (a hang that was closed or killed), "launcher failed at renderer" when a stage failed; else empty.
std::string LauncherStartupNote(const SessionDiagnostics& diagnostics);

// Whether `termination` is a crash the launcher reports: not a clean exit, not an unknown ending.
bool IsCrash(Termination termination);

// "Vulkan device lost", "GPU assertion", ...
const char* TerminationText(Termination termination);
// "device_lost", "gpu_assertion", ...: stable keys for report metadata.
const char* TerminationKey(Termination termination);

// The facts a bug report carries about the session, in a fixed order; absent facts are left out.
std::vector<std::pair<std::string, std::string>> SessionFacts(const SessionDiagnostics& diagnostics);

} // namespace cfb
