// cfb: see device_lost.h.
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iterator>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif
#include "common/device_lost.h"

namespace Common::DeviceLost {
namespace {

constexpr auto OwnerPoll = std::chrono::milliseconds(10);

struct Appender {
    char* out;
    size_t size;
    size_t used = 0;

    void Add(const char* format, ...) __attribute__((format(printf, 2, 3))) {
        if (used + 1 >= size) {
            return;
        }
        va_list args;
        va_start(args, format);
        const int written = std::vsnprintf(out + used, size - used, format, args);
        va_end(args);
        if (written > 0) {
            used = std::min(size - 1, used + size_t(written));
        }
    }
};

// One write per line, so other threads' output cannot tear it.
void WriteLine(const char* text) {
    char line[1100];
    const size_t size = std::min(std::strlen(text), sizeof(line) - 2);
    std::memcpy(line, text, size);
    line[size] = '\n';
    std::fwrite(line, 1, size + 1, stderr);
    std::fflush(stderr);
}

void StopWithReport(const char* summary, int status) {
    StopProcess(summary, status);
}

constinit Monitor global_monitor{Hooks{
    .print = WriteLine,
    .capture = nullptr,
    .query_fault = nullptr,
    .shutdown = StopWithReport,
    .park = nullptr,
}};

} // namespace

const char* OperationName(Operation operation) noexcept {
    switch (operation) {
    case Operation::QueueSubmit:
        return "vkQueueSubmit";
    case Operation::QueueBindSparse:
        return "vkQueueBindSparse";
    case Operation::WaitSemaphores:
        return "vkWaitSemaphores";
    case Operation::GetSemaphoreCounterValue:
        return "vkGetSemaphoreCounterValue";
    case Operation::WaitForFences:
        return "vkWaitForFences";
    case Operation::AcquireNextImage:
        return "vkAcquireNextImageKHR";
    case Operation::QueuePresent:
        return "vkQueuePresentKHR";
    case Operation::DeviceWaitIdle:
        return "vkDeviceWaitIdle";
    case Operation::CreateSwapchain:
        return "vkCreateSwapchainKHR";
    case Operation::Count:
        break;
    }
    return "unknown Vulkan operation";
}

const char* FaultAddressTypeName(u32 type) noexcept {
    constexpr const char* names[] = {
        "none",
        "invalid read",
        "invalid write",
        "invalid execute",
        "instruction pointer unknown",
        "instruction pointer invalid",
        "instruction pointer fault",
    };
    return type < std::size(names) ? names[type] : "unknown address type";
}

void CopyDriverText(char* out, size_t size, const char* text, size_t text_size) noexcept {
    if (size == 0) {
        return;
    }
    size_t used = 0;
    for (size_t i = 0; text && i < text_size && text[i] && used + 1 < size; ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        out[used++] = c < 0x20 || c == 0x7f ? ' ' : char(c);
    }
    out[used] = '\0';
}

u32 CurrentThreadId() noexcept {
#ifdef _WIN32
    return u32(GetCurrentThreadId());
#else
    return u32(gettid());
#endif
}

void CurrentThreadName(char* out, size_t size) noexcept {
    if (size == 0) {
        return;
    }
    out[0] = '\0';
#ifdef _WIN32
    PWSTR name = nullptr;
    if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &name)) && name) {
        if (WideCharToMultiByte(CP_UTF8, 0, name, -1, out, int(size), nullptr, nullptr) == 0) {
            out[0] = '\0';
        }
        LocalFree(name);
    }
#else
    pthread_getname_np(pthread_self(), out, size);
#endif
    CopyDriverText(out, size, out, size);
    if (!out[0]) {
        CopyDriverText(out, size, "unnamed", 8);
    }
}

Monitor& Global() noexcept {
    return global_monitor;
}

void Monitor::SetDeviceIdentity(const char* identity) noexcept {
    CopyDriverText(device_identity, sizeof(device_identity), identity,
                   identity ? std::strlen(identity) : 0);
}

void Monitor::AdvanceTo(Phase next) noexcept {
    Phase current = phase.load(std::memory_order_acquire);
    while (u32(current) < u32(next) &&
           !phase.compare_exchange_weak(current, next, std::memory_order_acq_rel)) {
    }
}

void Monitor::Print(const char* line) {
    if (hooks.print) {
        hooks.print(line);
    }
}

void Monitor::BuildRootLine() {
    Appender text{root_line, sizeof(root_line)};
    text.Add("GPU device lost: first detected in %s (%s), result %d, thread %u (%s), tick %llu",
             OperationName(root.operation), root.site, root.result, root.thread_id, root.thread_name,
             (unsigned long long)root.tick);
}

void Monitor::PrintFault() {
    char line[512];
    switch (fault.status) {
    case FaultStatus::NotQueried:
        Print("Device fault: not queried (no Vulkan device)");
        return;
    case FaultStatus::Unsupported:
        Print("Device fault report unavailable (no VK_EXT_device_fault)");
        return;
    case FaultStatus::Failed:
        std::snprintf(line, sizeof(line), "Device fault: query failed, result %d", fault.result);
        Print(line);
        return;
    case FaultStatus::Captured:
        break;
    }
    std::snprintf(line, sizeof(line), "Device fault: %s",
                  fault.description[0] ? fault.description : "(no description)");
    Print(line);
    for (u32 i = 0; i < std::min(fault.address_count, MaxFaultAddresses); ++i) {
        const auto& address = fault.addresses[i];
        std::snprintf(line, sizeof(line), "Device fault: %s at %#llx (precision %#llx)",
                      FaultAddressTypeName(address.type), (unsigned long long)address.address,
                      (unsigned long long)address.precision);
        Print(line);
    }
    if (fault.address_count > MaxFaultAddresses) {
        std::snprintf(line, sizeof(line), "Device fault: and %u more addresses",
                      fault.address_count - MaxFaultAddresses);
        Print(line);
    }
    for (u32 i = 0; i < std::min(fault.vendor_count, MaxVendorFaults); ++i) {
        const auto& vendor = fault.vendors[i];
        std::snprintf(line, sizeof(line), "Device fault: vendor fault %#llx data %#llx: %s",
                      (unsigned long long)vendor.code, (unsigned long long)vendor.data,
                      vendor.description);
        Print(line);
    }
    if (fault.vendor_binary_size) {
        std::snprintf(line, sizeof(line), "Device fault: vendor binary of %llu bytes (not kept)",
                      (unsigned long long)fault.vendor_binary_size);
        Print(line);
    }
}

void Monitor::PrintTimeline() noexcept {
    GpuTrace::Print(hooks.print);
}

void Monitor::QueryFaultOnce() {
    if (fault_claimed.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    auto* const query = query_fault.load(std::memory_order_acquire);
    if (query) {
        query(fault);
    }
    PrintFault();
    fault_ready.store(true, std::memory_order_release);
}

void Monitor::BuildSummary() {
    Appender text{summary, sizeof(summary)};
    text.Add("%s; device %s", root_line, device_identity[0] ? device_identity : "unknown");
    if (!fault_ready.load(std::memory_order_acquire)) {
        text.Add("; device fault not queried");
        return;
    }
    switch (fault.status) {
    case FaultStatus::NotQueried:
        text.Add("; device fault not queried");
        break;
    case FaultStatus::Unsupported:
        text.Add("; VK_EXT_device_fault unavailable");
        break;
    case FaultStatus::Failed:
        text.Add("; device fault query failed (result %d)", fault.result);
        break;
    case FaultStatus::Captured:
        text.Add("; device fault: %s", fault.description[0] ? fault.description : "(no description)");
        if (fault.address_count) {
            const auto& first = fault.addresses[0];
            text.Add(", %u addresses, first %s at %#llx", fault.address_count,
                     FaultAddressTypeName(first.type), (unsigned long long)first.address);
        }
        if (fault.vendor_count) {
            text.Add(", %u vendor faults, first %#llx", fault.vendor_count,
                     (unsigned long long)fault.vendors[0].code);
        }
        break;
    }
}

void Monitor::Report(Operation operation, const char* site, s32 result, u64 tick) {
    const bool owner = ClaimFatalReport();
    AdvanceTo(Phase::Detected);
    if (!owner) {
        NoteSecondary(OperationName(operation));
        Park();
    }
    root.operation = operation;
    root.site = site ? site : "";
    root.result = result;
    root.tick = tick;
    root.thread_id = CurrentThreadId();
    CurrentThreadName(root.thread_name, sizeof(root.thread_name));
    root.unix_seconds = s64(std::time(nullptr));
    BuildRootLine();
    root_ready.store(true, std::memory_order_release);
    Print(root_line);
    // Before the device state capture, which may hang in the driver.
    PrintTimeline();

    if (auto* const capture_state = capture.load(std::memory_order_acquire)) {
        capture_state(root);
    }
    QueryFaultOnce();
    BuildSummary();
    summary_ready.store(true, std::memory_order_release);
    AdvanceTo(Phase::DiagnosticsCaptured);
    RequestShutdown();
    Park();
}

void Monitor::Observe(const char* where) {
    NoteSecondary(where);
    Park();
}

void Monitor::NoteSecondary(const char* where) {
    const u32 seen = secondary_reports.fetch_add(1, std::memory_order_relaxed);
    if (seen > MaxSecondaryLines) {
        return;
    }
    if (seen == MaxSecondaryLines) {
        Print("GPU device lost: further consequences on other threads are not shown");
        return;
    }
    char name[64];
    CurrentThreadName(name, sizeof(name));
    char line[256];
    std::snprintf(line, sizeof(line),
                  "GPU device lost: %s on thread %u (%s) stopped, a consequence of the first report",
                  where, CurrentThreadId(), name);
    Print(line);
}

// The detecting thread ends the process; another thread only takes over when the diagnostics hang.
void Monitor::WaitForOwner() {
    const auto deadline = std::chrono::steady_clock::now() + owner_wait;
    while (phase.load(std::memory_order_acquire) != Phase::ShutdownRequested &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(OwnerPoll);
    }
}

void Monitor::RequestShutdown() {
    if (shutdown_issued.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    AdvanceTo(Phase::ShutdownRequested);
    const char* reason = summary_ready.load(std::memory_order_acquire) ? summary
                         : root_ready.load(std::memory_order_acquire)  ? root_line
                                                                       : "GPU device lost";
    if (hooks.shutdown) {
        hooks.shutdown(reason, ExitStatus);
    }
}

void Monitor::Park() {
    WaitForOwner();
    RequestShutdown();
    if (hooks.park) {
        hooks.park();
    }
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

} // namespace Common::DeviceLost
