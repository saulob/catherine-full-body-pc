#include "session_diagnostics.h"

#include <algorithm>
#include <charconv>
#include <iterator>

#include "runtime_log.h"
#include "startup_stage.h"

namespace cfb {
namespace {

// src/loader.c, src/runtime*.c, src/runtime_session_log.c, src/crash_dump.c, src/hang_watchdog.c,
// launcher/launcher.cpp and gpu/shim/common write these.
constexpr std::string_view kDeviceLostRoot = "GPU device lost: first detected in ";
constexpr std::string_view kStop = "STOP: ";
constexpr std::string_view kAssertionStop = "STOP: GPU library assertion failed";
constexpr std::string_view kAssertionMessage = "Assertion Failed";
constexpr std::string_view kTimeline = "GPU timeline: last ";
constexpr std::string_view kDeviceFault = "Device fault";
constexpr std::string_view kVulkanDeviceLost = "Vulkan device lost: ";
constexpr std::string_view kDriverMark = ", driver ";
constexpr std::string_view kDeviceMark = "; device ";
constexpr std::string_view kExitCodeMark = "(exit code ";
constexpr std::string_view kCrashHeader = "CRASH REPORT";
constexpr std::string_view kCrashExit = "Crash: the process ends with exit code ";
constexpr std::string_view kError = "ERROR: ";
constexpr std::string_view kMinidump = "Minidump: ";
constexpr std::string_view kHang = "Hang diagnostic written: ";
constexpr std::string_view kGuestExit = "Runtime: guest requested exit(";
constexpr std::string_view kGuestHardExit = "Runtime: guest requested _exit(";
constexpr std::string_view kLegacyEntry = "Entering original x86-64 code";
constexpr std::string_view kLoadExec = "LoadExec: ";
constexpr std::string_view kLauncherQuit = "Launcher: closed";
constexpr std::string_view kStartupStageField = "Startup stage: ";
constexpr std::string_view kLauncherStage = "Launcher startup: stage=";
constexpr std::string_view kLauncherShown = "shown";
constexpr std::string_view kExceptionField = "Exception code: ";
constexpr std::string_view kSignalField = "Signal: ";
constexpr std::string_view kModuleField = "Faulting module: ";
constexpr std::string_view kProcessField = "Process ID: ";
constexpr std::string_view kReasonField = "Reason: ";
constexpr std::string_view kHeapMark = " MiB used of ";
constexpr std::string_view kOutOfMemoryMarks[] = {
    "STATUS_NO_MEMORY",  "ErrorOutOfDeviceMemory",   "ErrorOutOfHostMemory",      "VK_ERROR_OUT_OF_DEVICE_MEMORY",
    "VK_ERROR_OUT_OF_HOST_MEMORY", "std::bad_alloc", "guest memory unavailable", "allocation failed",
    "VirtualAlloc failed",
};
// ERROR_NOT_ENOUGH_MEMORY, ERROR_OUTOFMEMORY and ERROR_COMMITMENT_LIMIT after a failed memory call.
constexpr std::string_view kMemoryErrorCodes[] = {", error 8", ", error 14", ", error 1455"};
// How far before an assertion stop its message and the calls that led to it are looked for.
constexpr size_t kAssertionContextLines = 64;

bool Holds(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

bool MentionsOutOfMemory(std::string_view text) {
    return std::any_of(std::begin(kOutOfMemoryMarks), std::end(kOutOfMemoryMarks), [&](std::string_view mark) { return Holds(text, mark); }) ||
           (Holds(text, " failed at ") && std::any_of(std::begin(kMemoryErrorCodes), std::end(kMemoryErrorCodes), [&](std::string_view code) {
                return text.ends_with(code);
            }));
}

template <typename Number>
std::optional<Number> NumberAt(std::string_view text) {
    Number value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end == text.data()) return std::nullopt;
    return value;
}

std::string_view After(std::string_view line, std::string_view mark) {
    const size_t at = line.find(mark);
    return at == std::string_view::npos ? std::string_view{} : line.substr(at + mark.size());
}

std::vector<std::string_view> Lines(std::string_view text) {
    std::vector<std::string_view> lines;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        if (line.ends_with('\r')) line.remove_suffix(1);
        lines.push_back(line);
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
    }
    return lines;
}

// "vkQueueSubmit (submit), result -4, thread 12 (cfb:gpu), tick 77"
void ReadDeviceLostRoot(std::string_view rest, SessionDiagnostics& out) {
    constexpr std::string_view kResult = ", result ", kTick = ", tick ";
    const size_t result = rest.find(kResult);
    out.vulkan_operation = std::string(rest.substr(0, result));
    if (result != std::string_view::npos) out.vulkan_result = NumberAt<int>(rest.substr(result + kResult.size()));
    const size_t tick = rest.rfind(kTick);
    if (tick != std::string_view::npos) out.scheduler_tick = NumberAt<uint64_t>(rest.substr(tick + kTick.size()));
}

std::string StageName(std::string_view rest) {
    const size_t detail = rest.find(" (");
    return std::string(rest.substr(0, detail));
}

struct Marks {
    std::optional<size_t> device_lost, crash, error, stop, assertion_stop;
    bool clean = false;
    std::optional<int> guest_exit;
};

Termination Decide(const std::vector<std::string_view>& lines, const Marks& marks, SessionDiagnostics& out) {
    if (marks.device_lost) {
        out.exit_code = out.exit_code.value_or(25);
        return Termination::kDeviceLost;
    }
    if (marks.assertion_stop) {
        out.exit_code = 23;
        size_t from = *marks.assertion_stop > kAssertionContextLines ? *marks.assertion_stop - kAssertionContextLines : 0;
        for (size_t i = *marks.assertion_stop; i-- > from;) {
            if (Holds(lines[i], kAssertionMessage)) {
                from = i;
                break;
            }
        }
        for (size_t i = from; i < *marks.assertion_stop; ++i) {
            if (MentionsOutOfMemory(lines[i])) return Termination::kOutOfMemory;
        }
        return Termination::kGpuAssertion;
    }
    if (marks.crash) return Holds(out.exception, "STATUS_NO_MEMORY") ? Termination::kOutOfMemory : Termination::kNativeException;
    if (marks.error) {
        out.exit_code = 1;
        if (MentionsOutOfMemory(lines[*marks.error])) return Termination::kOutOfMemory;
        return out.reached_guest ? Termination::kRuntimeFatal : Termination::kStartupFailure;
    }
    if (marks.stop) {
        if (MentionsOutOfMemory(lines[*marks.stop])) return Termination::kOutOfMemory;
        return out.reached_guest ? Termination::kRuntimeFatal : Termination::kStartupFailure;
    }
    if (marks.guest_exit && *marks.guest_exit != 0) {
        out.exit_code = marks.guest_exit;
        return Termination::kRuntimeFatal;
    }
    if (marks.clean) return Termination::kCleanExit;
    return Termination::kUnknown;
}

} // namespace

SessionDiagnostics ClassifySessionLog(std::string_view text) {
    SessionDiagnostics out;
    const std::vector<std::string_view> lines = Lines(text);
    Marks marks;
    const std::string_view guest_entry = cfb_startup_stage_name(CFB_STARTUP_GUEST_ENTRY);
    const std::string_view device_stage = cfb_startup_stage_name(CFB_STARTUP_VULKAN_DEVICE);
    std::string crash_stage, stage_device;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string_view line = lines[i];
        if (line.starts_with(kLauncherStage)) {
            const std::string_view rest = line.substr(kLauncherStage.size());
            out.launcher_stage = std::string(rest.substr(0, rest.find(' ')));
            if (out.launcher_failed_stage.empty() && Holds(rest, " status=failed")) out.launcher_failed_stage = out.launcher_stage;
        } else if (line.starts_with(CFB_STARTUP_PREFIX)) {
            const std::string_view rest = line.substr(std::string_view(CFB_STARTUP_PREFIX).size());
            out.last_stage = StageName(rest);
            if (out.last_stage == guest_entry) out.reached_guest = true;
            if (out.last_stage == device_stage && rest.ends_with(')')) {
                const size_t open = rest.find(" (");
                stage_device = std::string(rest.substr(open + 2, rest.size() - open - 3));
            }
        } else if (line.starts_with(kLegacyEntry)) {
            out.reached_guest = true;
        } else if (line.starts_with(kDeviceLostRoot)) {
            if (!marks.device_lost) {
                marks.device_lost = i;
                ReadDeviceLostRoot(line.substr(kDeviceLostRoot.size()), out);
            }
        } else if (line.starts_with(kStop)) {
            ++out.stop_lines;
            if (!marks.stop) {
                marks.stop = i;
                out.reason = std::string(line.substr(kStop.size()));
                if (const std::string_view code = After(line, kExitCodeMark); !code.empty()) out.exit_code = NumberAt<int>(code);
                if (const std::string_view device = After(line, kDeviceMark); !device.empty())
                    out.gpu_device = std::string(device.substr(0, device.find("; ")));
            }
            if (line.starts_with(kAssertionStop) && !marks.assertion_stop) marks.assertion_stop = i;
        } else if (line.starts_with(kTimeline)) {
            ++out.gpu_timelines;
        } else if (line.starts_with(kDeviceFault)) {
            if (out.device_fault.empty()) out.device_fault = std::string(line);
        } else if (line == kCrashHeader) {
            if (!marks.crash) {
                marks.crash = i;
                if (i + 2 < lines.size()) out.reason = std::string(lines[i + 2]);
            }
        } else if (line.starts_with(kCrashExit)) {
            out.exit_code = NumberAt<int>(line.substr(kCrashExit.size()));
        } else if (line.starts_with(kError)) {
            if (!marks.error) {
                marks.error = i;
                out.reason = std::string(line.substr(kError.size()));
            }
        } else if (line.starts_with(kMinidump)) {
            out.minidump_note = std::string(line.substr(kMinidump.size()));
        } else if (line.starts_with(kHang)) {
            out.hang_report = std::string(line.substr(kHang.size()));
        } else if (line.starts_with(kGuestExit) || line.starts_with(kGuestHardExit)) {
            const std::string_view rest = line.substr(line.find('(') + 1);
            marks.guest_exit = NumberAt<int>(rest);
            if (marks.guest_exit == 0) marks.clean = true;
        } else if (line == RUNTIME_LOG_CLEAN_EXIT_LINE || line == kLauncherQuit || line.starts_with(kLoadExec)) {
            marks.clean = true;
        } else if (marks.crash && !marks.device_lost) {
            if (line.starts_with(kExceptionField)) out.exception = std::string(line.substr(kExceptionField.size()));
            else if (line.starts_with(kSignalField)) out.exception = std::string(line.substr(kSignalField.size()));
            else if (line.starts_with(kModuleField)) out.faulting_module = std::string(line.substr(kModuleField.size()));
            else if (line.starts_with(kProcessField)) out.process_id = NumberAt<uint64_t>(line.substr(kProcessField.size()));
            else if (line.starts_with(kStartupStageField)) crash_stage = std::string(line.substr(kStartupStageField.size()));
            else if (line.starts_with(kReasonField)) out.reason += std::string(" (") + std::string(line.substr(kReasonField.size())) + ")";
        }
        if (const std::string_view model = After(line, kVulkanDeviceLost); !model.empty()) {
            if (const std::string_view driver = After(model, kDriverMark); !driver.empty()) out.gpu_driver = std::string(driver);
        }
        if (const size_t heap = line.find("Heap "); heap != std::string_view::npos && Holds(line, kHeapMark) &&
                                                   out.heap_budget.size() < kMostHeapLines) {
            out.heap_budget.emplace_back(line.substr(heap));
        }
    }
    if (out.last_stage.empty()) out.last_stage = crash_stage;
    if (out.gpu_device.empty()) out.gpu_device = stage_device;
    out.termination = Decide(lines, marks, out);
    return out;
}

std::string LauncherStartupNote(const SessionDiagnostics& d) {
    if (d.launcher_stage.empty()) return {};
    if (!d.launcher_failed_stage.empty()) return "launcher failed at " + d.launcher_failed_stage;
    if (d.launcher_stage == kLauncherShown || d.termination != Termination::kUnknown) return {};
    return "launcher stopped after " + d.launcher_stage;
}

bool IsCrash(Termination termination) {
    return termination != Termination::kCleanExit && termination != Termination::kUnknown;
}

const char* TerminationText(Termination termination) {
    switch (termination) {
    case Termination::kCleanExit: return "Clean exit";
    case Termination::kDeviceLost: return "Vulkan device lost";
    case Termination::kGpuAssertion: return "GPU assertion";
    case Termination::kOutOfMemory: return "Out of memory";
    case Termination::kNativeException: return "Native exception";
    case Termination::kRuntimeFatal: return "Runtime fatal error";
    case Termination::kStartupFailure: return "Startup failure";
    case Termination::kUnknown: break;
    }
    return "Unknown or incomplete ending";
}

const char* TerminationKey(Termination termination) {
    switch (termination) {
    case Termination::kCleanExit: return "clean_exit";
    case Termination::kDeviceLost: return "device_lost";
    case Termination::kGpuAssertion: return "gpu_assertion";
    case Termination::kOutOfMemory: return "out_of_memory";
    case Termination::kNativeException: return "native_exception";
    case Termination::kRuntimeFatal: return "runtime_fatal";
    case Termination::kStartupFailure: return "startup_failure";
    case Termination::kUnknown: break;
    }
    return "unknown";
}

std::vector<std::pair<std::string, std::string>> SessionFacts(const SessionDiagnostics& d) {
    std::vector<std::pair<std::string, std::string>> facts;
    const auto add = [&](const char* key, std::string value) {
        if (!value.empty()) facts.emplace_back(key, std::move(value));
    };
    add("termination", TerminationKey(d.termination));
    add("exit_code", d.exit_code ? std::to_string(*d.exit_code) : std::string());
    add("reason", d.reason);
    add("last_startup_stage", d.last_stage);
    add("vulkan_operation", d.vulkan_operation);
    add("vulkan_result", d.vulkan_result ? std::to_string(*d.vulkan_result) : std::string());
    add("scheduler_tick", d.scheduler_tick ? std::to_string(*d.scheduler_tick) : std::string());
    add("gpu_device", d.gpu_device);
    add("gpu_driver", d.gpu_driver);
    add("device_fault", d.device_fault);
    for (const std::string& heap : d.heap_budget) add("heap_budget", heap);
    add("gpu_timeline", d.gpu_timelines ? "in the log" : std::string());
    add("exception", d.exception);
    add("faulting_module", d.faulting_module);
    add("minidump", d.minidump_note);
    add("hang_report", d.hang_report);
    add("launcher_startup", LauncherStartupNote(d));
    return facts;
}

} // namespace cfb
