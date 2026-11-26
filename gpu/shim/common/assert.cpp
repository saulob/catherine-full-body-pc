// cfb: GPU-side assertion failures stop the port with exit code 23.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include "common/assert.h"
#include "common/device_lost.h"
#include "common/logging/log.h"

void Common::StopProcess(const char* what, int status) {
    std::fflush(stdout);
    std::fprintf(stderr, "STOP: %s (exit code %d)\n", what, status);
    std::fflush(stderr);
    std::_Exit(status);
}

namespace {
constexpr const char* AssertionSite = "a GPU assertion (see the log line above)";

// Another fatal report printed the timeline and owns the stop; this thread leaves it to that one, for a bounded time.
void WaitForTheFatalReport(Common::DeviceLost::Monitor& monitor) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        if (monitor.IsLost()) {
            monitor.Observe(AssertionSite);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
} // namespace

void assert_fail_impl() {
    auto& monitor = Common::DeviceLost::Global();
    // Once the device is lost, the first device-lost report is the reason, not this assertion.
    if (Common::DeviceLost::IsLost()) {
        monitor.Observe(AssertionSite);
    }
    if (monitor.ClaimFatalReport()) {
        monitor.PrintTimeline();
    } else {
        WaitForTheFatalReport(monitor);
    }
    std::fflush(stdout);
    std::fputs("STOP: GPU library assertion failed (see GPU log above)\n", stderr);
    std::_Exit(23);
}

[[noreturn]] void unreachable_impl() {
    assert_fail_impl();
    throw std::runtime_error("Unreachable code");
}

void assert_fail_debug_msg(const char* msg) {
    LOG_CRITICAL(Debug, "Assertion Failed!\n{}", msg);
    assert_fail_impl();
}
