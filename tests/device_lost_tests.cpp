// Graceful device loss: the first VK_ERROR_DEVICE_LOST owns the root cause and the process stop, every later report
// is a bounded consequence, nothing is submitted to or waited on the lost device and no tick counts as completed.
// No Vulkan device, window or game files.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stop_token>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#else
#include <process.h>
#endif

#include "common/assert.h"
#include "common/device_lost.h"
#include "session_diagnostics.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

namespace {

using namespace Common::DeviceLost;

std::atomic<int> g_checks{0};
std::atomic<int> g_failures{0};

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                       \
        }                                                                                          \
    } while (0)

constexpr s32 OutOfHostMemory = -1;
constexpr s32 OutOfDeviceMemory = -2;
constexpr s32 InitializationFailed = -3;
constexpr s32 Suboptimal = 1000001003;

struct Stopped {};
struct Parked {};
struct Failed {
    std::string site;
    s32 result;
};

struct Recorder {
    std::string output;
    std::atomic<int> captures{};
    std::atomic<int> fault_queries{};
    std::atomic<int> shutdowns{};
    std::atomic<int> parks{};
    std::string summary;
    int status = 0;
    FaultInfo fault{};
    std::atomic<bool> hold_capture{};
    std::atomic<bool> capturing{};
} rec;

void ResetRecorder() {
    rec.output.clear();
    rec.captures = rec.fault_queries = rec.shutdowns = rec.parks = 0;
    rec.summary.clear();
    rec.status = 0;
    rec.fault = FaultInfo{};
    rec.hold_capture = false;
    rec.capturing = false;
}

std::mutex output_mutex;

void TestPrint(const char* line) {
    std::scoped_lock lock{output_mutex};
    rec.output += line;
    rec.output += '\n';
}

void TestCapture(const RootCause&) {
    ++rec.captures;
    rec.capturing = true;
    while (rec.hold_capture.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void TestQuery(FaultInfo& info) {
    ++rec.fault_queries;
    info = rec.fault;
}

void TestShutdown(const char* summary, int status) {
    ++rec.shutdowns;
    rec.summary = summary;
    rec.status = status;
    throw Stopped{};
}

void TestPark() {
    ++rec.parks;
    throw Parked{};
}

constexpr Hooks TestHooks{TestPrint, TestCapture, TestQuery, TestShutdown, TestPark};

size_t Count(const std::string& text, const std::string& needle) {
    size_t count = 0;
    for (size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + 1)) {
        ++count;
    }
    return count;
}

bool Has(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

enum class Outcome { Returned, Stopped, Parked };

template <typename F>
Outcome Run(F&& f) {
    try {
        f();
        return Outcome::Returned;
    } catch (const Stopped&) {
        return Outcome::Stopped;
    } catch (const Parked&) {
        return Outcome::Parked;
    }
}

// The call or wait a production site makes, with `result` as the driver's answer.
Outcome CallSite(Monitor& monitor, Operation operation, s32 result, int* calls = nullptr) {
    return Run([&] {
        const char* site = OperationName(operation);
        if (operation == Operation::WaitSemaphores || operation == Operation::WaitForFences) {
            WaitWhileHealthy(monitor, operation, site, 7, [&] {
                if (calls) {
                    ++*calls;
                }
                return result;
            });
            return;
        }
        CallWhileHealthy(monitor, operation, site, 7, [&] {
            if (calls) {
                ++*calls;
            }
            return result;
        });
    });
}

void LoseDevice(Monitor& monitor, Operation operation = Operation::WaitSemaphores) {
    CHECK(CallSite(monitor, operation, DeviceLostResult) == Outcome::Stopped);
}

void HealthyAcceptsNormalResults() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    int calls = 0;
    for (const s32 result : {Success, Suboptimal, 1 /* VK_NOT_READY */}) {
        CHECK(CallSite(monitor, Operation::QueueSubmit, result, &calls) == Outcome::Returned);
        monitor.OnResult(Operation::QueuePresent, "present", result, 0);
    }
    CHECK(calls == 3);
    CHECK(!monitor.IsLost());
    CHECK(monitor.CurrentPhase() == Phase::Healthy);
    CHECK(rec.output.empty() && rec.captures == 0 && rec.shutdowns == 0);
}

void FirstDeviceLostTransitionsOnce() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    LoseDevice(monitor);
    CHECK(monitor.IsLost());
    CHECK(monitor.CurrentPhase() == Phase::ShutdownRequested);
    CHECK(rec.captures == 1);
    CHECK(rec.shutdowns == 1);
    CHECK(rec.status == ExitStatus);
    const RootCause& root = monitor.Root();
    CHECK(root.operation == Operation::WaitSemaphores);
    CHECK(root.result == DeviceLostResult);
    CHECK(root.thread_id == CurrentThreadId());
    CHECK(root.tick == 7);
    CHECK(Has(monitor.RootLine(), "GPU device lost: first detected in vkWaitSemaphores"));
    CHECK(Has(monitor.RootLine(), "thread " + std::to_string(CurrentThreadId())));
}

// A later report must not take over the root cause, from any thread.
void LaterReportsKeepTheRootCause() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    LoseDevice(monitor, Operation::QueueSubmit);
    const u32 owner = monitor.Root().thread_id;
    Outcome other = Outcome::Returned;
    std::thread present([&] {
        other = Run([&] { monitor.Report(Operation::QueuePresent, "present", DeviceLostResult, 9); });
    });
    present.join();
    CHECK(other == Outcome::Parked);
    CHECK(CallSite(monitor, Operation::AcquireNextImage, DeviceLostResult) == Outcome::Parked);
    CHECK(monitor.Root().operation == Operation::QueueSubmit);
    CHECK(monitor.Root().thread_id == owner);
    CHECK(monitor.Root().tick == 7);
    CHECK(rec.captures == 1);
    CHECK(rec.shutdowns == 1);
    CHECK(Has(rec.summary, "vkQueueSubmit"));
    CHECK(!Has(rec.summary, "vkQueuePresentKHR"));

    const u32 secondary = monitor.SecondaryReports();
    monitor.OnResult(Operation::QueueSubmit, "submit", OutOfDeviceMemory, 99);
    monitor.OnResult(Operation::QueuePresent, "present", Suboptimal, 99);
    CHECK(monitor.Root().operation == Operation::QueueSubmit);
    CHECK(monitor.Root().result == DeviceLostResult);
    CHECK(monitor.SecondaryReports() == secondary);
}

// No submission of any kind reaches a lost device.
void SubmissionsRejectedAfterLoss() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    LoseDevice(monitor);
    for (const Operation operation :
         {Operation::QueueSubmit, Operation::QueueBindSparse, Operation::AcquireNextImage,
          Operation::QueuePresent, Operation::GetSemaphoreCounterValue, Operation::DeviceWaitIdle,
          Operation::CreateSwapchain}) {
        int calls = 0;
        CHECK(CallSite(monitor, operation, Success, &calls) == Outcome::Parked);
        CHECK(calls == 0);
    }
    CHECK(rec.shutdowns == 1);
}

// A wait leaves at once when the loss is already known.
void WaitLeavesWhenLossIsKnown() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    LoseDevice(monitor, Operation::QueueSubmit);
    for (const Operation operation : {Operation::WaitSemaphores, Operation::WaitForFences}) {
        int calls = 0;
        const auto start = std::chrono::steady_clock::now();
        const Outcome outcome = Run([&] {
            WaitWhileHealthy(monitor, operation, "wait", 7,
                             [&] { return ++calls < 1000 ? Timeout : Success; });
        });
        CHECK(outcome == Outcome::Parked);
        CHECK(calls == 0);
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
    }
}

void WaitReportsItsOwnDeviceLoss() {
    for (const Operation operation : {Operation::WaitSemaphores, Operation::WaitForFences}) {
        ResetRecorder();
        Monitor monitor{TestHooks};
        int calls = 0;
        const Outcome outcome = Run([&] {
            WaitWhileHealthy(monitor, operation, "wait", 12,
                             [&] { return ++calls < 3 ? Timeout : DeviceLostResult; });
        });
        CHECK(outcome == Outcome::Stopped);
        CHECK(calls == 3);
        CHECK(monitor.Root().operation == operation);
        CHECK(monitor.Root().tick == 12);
    }
}

// Threads that meet the loss at the same moment elect one owner: one capture, one shutdown, one root line.
void SimultaneousFirstReportsElectOneOwner() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    constexpr Operation operations[] = {Operation::QueueSubmit,    Operation::QueueBindSparse,
                                        Operation::WaitSemaphores, Operation::WaitForFences,
                                        Operation::AcquireNextImage, Operation::QueuePresent};
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::vector<Outcome> outcomes(std::size(operations), Outcome::Returned);
    std::vector<u32> thread_ids(std::size(operations));
    std::vector<std::thread> threads;
    for (size_t i = 0; i < std::size(operations); ++i) {
        threads.emplace_back([&, i] {
            thread_ids[i] = CurrentThreadId();
            ++ready;
            while (!go.load()) {
            }
            outcomes[i] = CallSite(monitor, operations[i], DeviceLostResult);
        });
    }
    while (ready.load() != int(std::size(operations))) {
        std::this_thread::yield();
    }
    go = true;
    for (auto& thread : threads) {
        thread.join();
    }
    size_t owner = std::size(operations);
    for (size_t i = 0; i < outcomes.size(); ++i) {
        if (outcomes[i] == Outcome::Stopped) {
            CHECK(owner == std::size(operations));
            owner = i;
        } else {
            CHECK(outcomes[i] == Outcome::Parked);
        }
    }
    CHECK(owner < std::size(operations));
    if (owner < std::size(operations)) {
        CHECK(monitor.Root().operation == operations[owner]);
        CHECK(monitor.Root().thread_id == thread_ids[owner]);
    }
    CHECK(rec.captures == 1 && rec.shutdowns == 1);
    CHECK(Count(rec.output, "GPU device lost: first detected") == 1);
    CHECK(Count(rec.output, "GPU timeline: last ") == 1);
    CHECK(monitor.SecondaryReports() == std::size(operations) - 1);
}

// A thread already inside a bounded wait leaves it once another thread reports the loss.
void WaitInProgressLeavesOnAnotherThreadsLoss() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    std::atomic<int> polls{0};
    Outcome waiter_outcome = Outcome::Returned;
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    std::thread waiter([&] {
        waiter_outcome = Run([&] {
            WaitWhileHealthy(monitor, Operation::WaitForFences, "frmfence", 0, [&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                ++polls;
                return std::chrono::steady_clock::now() < give_up ? Timeout : Success;
            });
        });
    });
    while (polls.load() < 3) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    LoseDevice(monitor, Operation::QueueSubmit);
    const int polls_at_loss = polls.load();
    waiter.join();
    CHECK(waiter_outcome == Outcome::Parked);
    CHECK(polls.load() <= polls_at_loss + 1);
    CHECK(monitor.Root().operation == Operation::QueueSubmit);
    CHECK(rec.shutdowns == 1);
}

// Every independent first-failure site reaches the same state and shutdown, naming itself.
void EveryFirstFailureSite() {
    for (const Operation operation :
         {Operation::QueueSubmit, Operation::QueueBindSparse, Operation::WaitSemaphores,
          Operation::WaitForFences, Operation::AcquireNextImage, Operation::QueuePresent,
          Operation::DeviceWaitIdle, Operation::CreateSwapchain}) {
        ResetRecorder();
        Monitor monitor{TestHooks};
        CHECK(CallSite(monitor, operation, DeviceLostResult) == Outcome::Stopped);
        CHECK(monitor.CurrentPhase() == Phase::ShutdownRequested);
        CHECK(monitor.Root().operation == operation);
        CHECK(rec.shutdowns == 1);
        CHECK(rec.status == ExitStatus);
        CHECK(Has(rec.summary, std::string{"first detected in "} + OperationName(operation)));
        CHECK(Count(rec.output, "GPU device lost: first detected") == 1);
    }
}

// VK_EXT_device_fault is asked once, whatever reports follow.
void FaultQueriedOnce() {
    ResetRecorder();
    rec.fault.status = FaultStatus::Captured;
    Monitor monitor{TestHooks};
    LoseDevice(monitor);
    monitor.QueryFaultOnce();
    CHECK(CallSite(monitor, Operation::QueuePresent, DeviceLostResult) == Outcome::Parked);
    monitor.QueryFaultOnce();
    CHECK(rec.fault_queries == 1);
}

void FaultQueryFailureIsReported() {
    struct Case {
        FaultStatus status;
        s32 result;
        const char* summary;
        const char* line;
    };
    for (const Case& c :
         {Case{FaultStatus::Failed, InitializationFailed, "device fault query failed (result -3)",
               "Device fault: query failed, result -3"},
          Case{FaultStatus::Unsupported, 0, "VK_EXT_device_fault unavailable",
               "Device fault report unavailable (no VK_EXT_device_fault)"},
          Case{FaultStatus::NotQueried, 0, "device fault not queried", "Device fault: not queried"}}) {
        ResetRecorder();
        rec.fault.status = c.status;
        rec.fault.result = c.result;
        Monitor monitor{TestHooks};
        LoseDevice(monitor);
        CHECK(rec.shutdowns == 1);
        CHECK(rec.fault_queries == 1);
        CHECK(Has(rec.summary, c.summary));
        CHECK(Has(rec.output, c.line));
    }
    ResetRecorder();
    Monitor no_query{Hooks{TestPrint, TestCapture, nullptr, TestShutdown, TestPark}};
    LoseDevice(no_query);
    CHECK(rec.shutdowns == 1);
    CHECK(Has(rec.summary, "device fault not queried"));
}

// The stop reason is the root cause with the device and its fault, on one line.
void StopReasonCarriesTheRootCause() {
    ResetRecorder();
    rec.fault.status = FaultStatus::Captured;
    CopyDriverText(rec.fault.description, sizeof(rec.fault.description), "page\nfault in\tshader", 64);
    rec.fault.address_count = 11;
    rec.fault.addresses[0] = {4, 0x7f0012340000ull, 0x1000};
    rec.fault.addresses[1] = {1, 0x1000, 0x100};
    rec.fault.vendor_count = 1;
    rec.fault.vendors[0].code = 0xdead;
    rec.fault.vendor_binary_size = 4096;
    Monitor monitor{TestHooks};
    monitor.SetDeviceIdentity("Test GPU (Test driver 9.9, Vulkan 1.3)");
    LoseDevice(monitor, Operation::QueueSubmit);
    const std::string tid = std::to_string(CurrentThreadId());
    CHECK(Has(rec.summary,
              "GPU device lost: first detected in vkQueueSubmit (vkQueueSubmit), result -4, thread " + tid));
    CHECK(Has(rec.summary, "tick 7"));
    CHECK(Has(rec.summary, "device Test GPU (Test driver 9.9, Vulkan 1.3)"));
    CHECK(Has(rec.summary, "device fault: page fault in shader, 11 addresses, first instruction "
                           "pointer unknown at 0x7f0012340000"));
    CHECK(Has(rec.summary, "1 vendor faults, first 0xdead"));
    CHECK(Has(rec.output, "Device fault: invalid read at 0x1000 (precision 0x100)"));
    CHECK(Has(rec.output, "Device fault: and 3 more addresses"));
    CHECK(Has(rec.output, "Device fault: vendor binary of 4096 bytes"));
    CHECK(rec.summary.find('\n') == std::string::npos);
    CHECK(std::string{monitor.Summary()} == rec.summary);
    CHECK(monitor.Fault().status == FaultStatus::Captured && monitor.Fault().address_count == 11);

    ResetRecorder();
    Monitor unknown{TestHooks};
    LoseDevice(unknown);
    CHECK(Has(rec.summary, "; device unknown"));
}

void SecondaryReportsAreBounded() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    LoseDevice(monitor);
    for (int i = 0; i < 10; ++i) {
        CHECK(CallSite(monitor, Operation::QueuePresent, Success) == Outcome::Parked);
    }
    CHECK(monitor.SecondaryReports() == 10);
    CHECK(Count(rec.output, "a consequence of the first report") == MaxSecondaryLines);
    CHECK(Count(rec.output, "further consequences on other threads are not shown") == 1);
    CHECK(Count(rec.output, "GPU device lost: first detected") == 1);
    CHECK(rec.shutdowns == 1);
    CHECK(rec.parks == 10);
}

// A thread that meets the loss while the first is still capturing waits for its diagnostics; one shutdown.
void ConcurrentReportsWaitForTheOwner() {
    ResetRecorder();
    rec.fault.status = FaultStatus::Captured;
    CopyDriverText(rec.fault.description, sizeof(rec.fault.description), "owner fault", 32);
    rec.hold_capture = true;
    Monitor monitor{TestHooks};
    Outcome owner = Outcome::Returned;
    std::thread first([&] { owner = CallSite(monitor, Operation::QueueBindSparse, DeviceLostResult); });
    while (!rec.capturing.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::vector<Outcome> others(4, Outcome::Returned);
    std::vector<std::thread> threads;
    for (Outcome& outcome : others) {
        Outcome* slot = &outcome;
        threads.emplace_back(
            [&monitor, slot] { *slot = CallSite(monitor, Operation::QueuePresent, DeviceLostResult); });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(rec.shutdowns == 0);
    rec.hold_capture = false;
    first.join();
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK(owner == Outcome::Stopped);
    for (const Outcome outcome : others) {
        CHECK(outcome == Outcome::Parked);
    }
    CHECK(rec.shutdowns == 1);
    CHECK(monitor.Root().operation == Operation::QueueBindSparse);
    CHECK(Has(rec.summary, "device fault: owner fault"));
}

// An owner stuck in its diagnostics cannot hold the run: a parked worker takes the shutdown over in bounded time.
void ParkedWorkerTakesOverAStuckOwner() {
    ResetRecorder();
    rec.hold_capture = true;
    Monitor monitor{TestHooks, std::chrono::milliseconds(100)};
    std::thread owner([&] { CallSite(monitor, Operation::QueueSubmit, DeviceLostResult); });
    while (!rec.capturing.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::stop_source running;
    Outcome worker = Outcome::Returned;
    const auto start = std::chrono::steady_clock::now();
    std::thread gpu_thread([&] {
        worker = Run([&] {
            while (!ShouldStop(monitor, running.get_token())) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            monitor.Observe("the GPU command processor");
        });
    });
    gpu_thread.join();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(worker == Outcome::Stopped);
    CHECK(elapsed >= std::chrono::milliseconds(90) && elapsed < std::chrono::seconds(5));
    CHECK(rec.shutdowns == 1);
    CHECK(Has(rec.summary, "GPU device lost: first detected in vkQueueSubmit"));
    rec.hold_capture = false;
    owner.join();
    CHECK(rec.shutdowns == 1);
}

void WorkersObserveTheLoss() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    std::stop_source running;
    CHECK(!ShouldStop(monitor, running.get_token()));
    std::stop_source stopped;
    stopped.request_stop();
    CHECK(ShouldStop(monitor, stopped.get_token()));
    LoseDevice(monitor);
    CHECK(ShouldStop(monitor, running.get_token()));
}

struct FakeTimeline {
    Vulkan::TimelineTicks ticks;
    u64 device_counter = 0;
    s32 read_result = Success;
    s32 wait_result = Success;
    int reads = 0;
    int waits = 0;

    FakeTimeline(u64 known, u64 next) {
        ticks.gpu_tick = known;
        ticks.current_tick = next;
        device_counter = known;
    }
    auto Read() {
        return [this](u64& counter) {
            ++reads;
            counter = device_counter;
            return read_result;
        };
    }
    static auto Fail() {
        return [](const char* site, s32 result, u64) { throw Failed{site, result}; };
    }
    void Wait(Monitor& monitor, u64 tick) {
        Vulkan::WaitForTick(
            ticks, monitor, tick,
            [&] {
                ++waits;
                if (wait_result == Success) {
                    device_counter = tick;
                }
                return wait_result;
            },
            Read(), Fail());
    }
    void Refresh(Monitor& monitor) {
        Vulkan::RefreshKnownTick(ticks, monitor, Read(), Fail());
    }
};

void HealthyTimelineUnchanged() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    FakeTimeline timeline{10, 20};
    timeline.Wait(monitor, 8);
    CHECK(timeline.reads == 0 && timeline.waits == 0);
    timeline.device_counter = 12;
    timeline.Wait(monitor, 12);
    CHECK(timeline.reads == 1 && timeline.waits == 0);
    CHECK(timeline.ticks.gpu_tick == 12);
    timeline.Wait(monitor, 15);
    CHECK(timeline.waits == 1);
    CHECK(timeline.ticks.gpu_tick == 15);
    int calls = 0;
    CHECK(Run([&] {
              CHECK(WaitWhileHealthy(monitor, Operation::WaitForFences, "fence", 0,
                                     [&] { return ++calls < 4 ? Timeout : Success; }) == Success);
          }) == Outcome::Returned);
    CHECK(calls == 4);
    CHECK(!monitor.IsLost() && rec.output.empty());
}

// Only VK_ERROR_DEVICE_LOST is a device loss; out of memory and other failures keep their own fatal paths.
void OtherFailuresKeepTheirBehaviour() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    for (const s32 result : {OutOfDeviceMemory, OutOfHostMemory, InitializationFailed,
                             -1000001004 /* out of date */, -1000000000 /* surface lost */}) {
        int calls = 0;
        s32 returned = Success;
        CHECK(Run([&] {
                  returned = CallWhileHealthy(monitor, Operation::QueueSubmit, "submit", 1, [&] {
                      ++calls;
                      return result;
                  });
              }) == Outcome::Returned);
        CHECK(returned == result && calls == 1);
        CHECK(Run([&] {
                  returned = WaitWhileHealthy(monitor, Operation::WaitForFences, "fence", 1,
                                              [&] { return result; });
              }) == Outcome::Returned);
        CHECK(returned == result);
    }
    for (const s32 result : {OutOfDeviceMemory, OutOfHostMemory}) {
        FakeTimeline wait{1, 5};
        wait.wait_result = result;
        try {
            wait.Wait(monitor, 3);
            CHECK(false);
        } catch (const Failed& failed) {
            CHECK(failed.site == "semwait" && failed.result == result);
        }
    }
    FakeTimeline read{1, 5};
    read.read_result = InitializationFailed;
    try {
        read.Refresh(monitor);
        CHECK(false);
    } catch (const Failed& failed) {
        CHECK(failed.site == "semread" && failed.result == InitializationFailed);
    }
    CHECK(!monitor.IsLost());
    CHECK(rec.captures == 0 && rec.shutdowns == 0 && rec.output.empty());
}

// A lost device completes nothing; its counter past every submission is a loss, not progress.
void NoFakeCompletion() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    FakeTimeline timeline{3, 6};
    timeline.wait_result = DeviceLostResult;
    CHECK(Run([&] { timeline.Wait(monitor, 5); }) == Outcome::Stopped);
    CHECK(timeline.ticks.gpu_tick == 3);
    CHECK(monitor.Root().operation == Operation::WaitSemaphores);
    CHECK(monitor.Root().tick == 5);

    timeline.device_counter = 5;
    CHECK(Run([&] { timeline.Refresh(monitor); }) == Outcome::Parked);
    CHECK(Run([&] { timeline.Wait(monitor, 5); }) == Outcome::Parked);
    CHECK(timeline.ticks.gpu_tick == 3);

    ResetRecorder();
    Monitor garbage{TestHooks};
    FakeTimeline past{3, 6};
    past.device_counter = ~0ull;
    CHECK(Run([&] { past.Refresh(garbage); }) == Outcome::Stopped);
    CHECK(past.ticks.gpu_tick == 3);
    CHECK(garbage.Root().operation == Operation::GetSemaphoreCounterValue);
}

// The newest submitted tick is progress; only a payload no submission could signal is a loss.
void CounterBoundaryIsExact() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    FakeTimeline timeline{3, 6};
    timeline.device_counter = 5;
    CHECK(Run([&] { timeline.Refresh(monitor); }) == Outcome::Returned);
    CHECK(timeline.ticks.gpu_tick == 5 && !monitor.IsLost());
    timeline.device_counter = 4;
    CHECK(Run([&] { timeline.Refresh(monitor); }) == Outcome::Returned);
    CHECK(timeline.ticks.gpu_tick == 5 && !monitor.IsLost());
    FakeTimeline fresh{0, 1};
    CHECK(Run([&] { fresh.Refresh(monitor); }) == Outcome::Returned);
    CHECK(fresh.ticks.gpu_tick == 0 && !monitor.IsLost());
    timeline.device_counter = 6;
    CHECK(Run([&] { timeline.Refresh(monitor); }) == Outcome::Stopped);
    CHECK(timeline.ticks.gpu_tick == 5);
}

// Retirement runs on known GPU ticks only: work submitted before the loss is never taken as done.
void RetirementWaitsForRealCompletion() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    FakeTimeline timeline{3, 7};
    std::vector<u64> pending{2, 3, 4, 5, 6};
    std::vector<u64> retired;
    const auto retire = [&] {
        while (!pending.empty() && timeline.ticks.gpu_tick >= pending.front()) {
            retired.push_back(pending.front());
            pending.erase(pending.begin());
        }
    };
    retire();
    timeline.wait_result = DeviceLostResult;
    CHECK(Run([&] { timeline.Wait(monitor, 6); }) == Outcome::Stopped);
    timeline.device_counter = 6;
    CHECK(Run([&] { timeline.Refresh(monitor); }) == Outcome::Parked);
    retire();
    CHECK((retired == std::vector<u64>{2, 3}));
    CHECK((pending == std::vector<u64>{4, 5, 6}));
}

namespace Trace = Common::GpuTrace;

std::vector<Trace::Event> Newest(size_t count) {
    std::vector<Trace::Event> events(count);
    events.resize(Trace::Snapshot(events.data(), count));
    return events;
}

bool SameCall(const Trace::Event& event, Operation operation, const char* site, s32 result, u64 tick,
              Trace::Timeline timeline, u64 timeouts = 0) {
    return event.operation == operation && event.site == site && event.result == result && event.tick == tick &&
           event.timeline == timeline && event.timeouts == timeouts && event.thread == CurrentThreadId();
}

// Guarded calls and waits land in the timeline with their timeline, tick, result and timeouts; successful counter
// reads only advance the completed tick.
void TimelineRecordsGuardedCalls() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    const char* submit = "submit";
    const char* present = "present";
    const char* fence = "frmfence";
    CHECK(CallWhileHealthy(monitor, Operation::QueueSubmit, submit, 41, [] { return Success; },
                           Trace::Timeline::Flip) == Success);
    CHECK(CallWhileHealthy(monitor, Operation::QueuePresent, present, 0, [] { return Suboptimal; }) == Suboptimal);
    int polls = 0;
    CHECK(WaitWhileHealthy(monitor, Operation::WaitForFences, fence, 0,
                           [&] { return ++polls < 3 ? Timeout : Success; }) == Success);
    auto events = Newest(3);
    CHECK(events.size() == 3);
    if (events.size() == 3) {
        CHECK(SameCall(events[0], Operation::QueueSubmit, submit, Success, 41, Trace::Timeline::Flip));
        CHECK(SameCall(events[1], Operation::QueuePresent, present, Suboptimal, 0, Trace::Timeline::None));
        CHECK(SameCall(events[2], Operation::WaitForFences, fence, Success, 0, Trace::Timeline::None, 2));
        CHECK(events[0].seq + 1 == events[1].seq && events[1].seq + 1 == events[2].seq);
    }
    CHECK(Trace::TimelineTicks(Trace::Timeline::Flip).submitted == 41);
    CHECK(CallWhileHealthy(monitor, Operation::QueueSubmit, submit, 42, [] { return OutOfDeviceMemory; },
                           Trace::Timeline::Flip) == OutOfDeviceMemory);
    CHECK(Trace::TimelineTicks(Trace::Timeline::Flip).submitted == 41);

    const u64 before = Newest(1).at(0).seq;
    FakeTimeline timeline{10, 20};
    timeline.ticks.timeline = Trace::Timeline::Present;
    timeline.device_counter = 14;
    timeline.Refresh(monitor);
    CHECK(Newest(1).at(0).seq == before);
    CHECK(Trace::TimelineTicks(Trace::Timeline::Present).completed == 14);
    timeline.Wait(monitor, 16);
    events = Newest(1);
    CHECK(SameCall(events.at(0), Operation::WaitSemaphores, events.at(0).site, Success, 16,
                   Trace::Timeline::Present));
    CHECK(std::string{events.at(0).site} == "semwait");
    CHECK(Trace::TimelineTicks(Trace::Timeline::Present).completed == 16);
    CHECK(!monitor.IsLost() && rec.output.empty());
}

// The ring keeps the newest Capacity calls, in order, whatever was recorded before them.
void TimelineRingWrapsAround() {
    const char* site = "ring";
    const u32 total = Trace::Capacity + 77;
    for (u32 i = 0; i < total; ++i) {
        Trace::RecordCall(Operation::QueueBindSparse, site, Success, 5'000'000 + i, Trace::Timeline::None);
    }
    const auto events = Newest(Trace::Capacity * 2);
    CHECK(events.size() == Trace::Capacity);
    bool ordered = true;
    for (size_t i = 0; i < events.size(); ++i) {
        ordered = ordered && events[i].site == site && events[i].tick == 5'000'000 + 77 + i &&
                  (i == 0 || events[i].seq == events[i - 1].seq + 1);
    }
    CHECK(ordered);
    const auto newest = Newest(5);
    CHECK(newest.size() == 5 && newest.back().tick == 5'000'000 + total - 1 &&
          newest.front().tick == 5'000'000 + total - 5);
}

// Writers on many threads never leave a torn entry in a snapshot taken while they write.
void TimelineConcurrentRecording() {
    constexpr u32 Writers = 8;
    constexpr u32 PerWriter = 20'000;
    static const char* const sites[Writers] = {"w0", "w1", "w2", "w3", "w4", "w5", "w6", "w7"};
    const auto consistent = [](const Trace::Event& event) {
        const u64 writer = event.tick >> 32;
        return writer < Writers && event.site == sites[writer] && event.timeouts == (event.tick ^ 0x5a5a5a5aull) &&
               event.result == s32(event.tick & 0xffff) && event.operation == Operation::QueueSubmit;
    };
    const u64 first_seq = Newest(1).at(0).seq + 1;
    std::atomic<bool> writing{true};
    std::atomic<int> torn{0};
    std::atomic<int> unordered{0};
    std::atomic<int> snapshots{0};
    std::thread reader([&] {
        std::vector<Trace::Event> events(Trace::Capacity);
        while (writing.load()) {
            const size_t count = Trace::Snapshot(events.data(), events.size());
            for (size_t i = 0; i < count; ++i) {
                if (events[i].seq >= first_seq && !consistent(events[i])) {
                    ++torn;
                }
                if (i > 0 && events[i].seq <= events[i - 1].seq) {
                    ++unordered;
                }
            }
            ++snapshots;
        }
    });
    std::vector<std::thread> writers;
    for (u32 w = 0; w < Writers; ++w) {
        writers.emplace_back([w] {
            for (u32 i = 0; i < PerWriter; ++i) {
                const u64 tick = u64(w) << 32 | i;
                Trace::RecordCall(Operation::QueueSubmit, sites[w], s32(tick & 0xffff), tick, Trace::Timeline::None,
                                  tick ^ 0x5a5a5a5aull);
            }
        });
    }
    for (auto& writer : writers) {
        writer.join();
    }
    writing = false;
    reader.join();
    CHECK(snapshots.load() > 0);
    CHECK(torn.load() == 0);
    CHECK(unordered.load() == 0);
    // A writer that finds its slot still claimed by a stalled one drops its event instead of waiting.
    const auto events = Newest(Trace::Capacity);
    CHECK(events.size() >= Trace::Capacity / 2);
    bool all_consistent = true;
    for (const auto& event : events) {
        all_consistent = all_consistent && consistent(event);
    }
    CHECK(all_consistent);
    const char* marker = "marker";
    Trace::RecordCall(Operation::QueuePresent, marker, Success, 0, Trace::Timeline::None);
    const auto last = Newest(1);
    CHECK(last.size() == 1 && last[0].site == marker && last[0].seq == first_seq + Writers * PerWriter);
}

// The owner prints the timeline once, from memory: after its root line, before the state capture, the fault query
// and the stop, with the failing call last; the failing thread may hold a renderer lock.
void TimelinePrintedOnceByTheOwner() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    const char* submit = "submit";
    CHECK(CallWhileHealthy(monitor, Operation::QueueSubmit, submit, 90, [] { return Success; },
                           Trace::Timeline::Draw) == Success);
    std::mutex renderer;
    int calls = 0;
    {
        std::scoped_lock held{renderer};
        CHECK(Run([&] {
                  CallWhileHealthy(
                      monitor, Operation::QueueSubmit, submit, 91,
                      [&] {
                          ++calls;
                          return DeviceLostResult;
                      },
                      Trace::Timeline::Draw);
              }) == Outcome::Stopped);
    }
    CHECK(calls == 1);
    CHECK(Count(rec.output, "GPU timeline: last ") == 1);
    CHECK(Has(rec.output, "GPU timeline: draw submitted tick "));
    const size_t root = rec.output.find("GPU device lost: first detected in vkQueueSubmit");
    const size_t header = rec.output.find("GPU timeline: last ");
    const size_t failing = rec.output.find("vkQueueSubmit (submit) draw tick 91: VK_ERROR_DEVICE_LOST (-4)");
    const size_t healthy = rec.output.find("vkQueueSubmit (submit) draw tick 90: VK_SUCCESS (0)");
    CHECK(root < header && header < healthy && healthy < failing && failing != std::string::npos);
    CHECK(Has(rec.output, "GPU timeline: thread " + std::to_string(CurrentThreadId()) + " is "));
    CHECK(rec.captures == 1 && rec.fault_queries == 1 && rec.shutdowns == 1);

    CHECK(CallSite(monitor, Operation::QueuePresent, DeviceLostResult) == Outcome::Parked);
    CHECK(Run([&] { monitor.Report(Operation::WaitSemaphores, "semwait", DeviceLostResult, 3); }) == Outcome::Parked);
    CHECK(Count(rec.output, "GPU timeline: last ") == 1);
}

// A fatal GPU assertion that claimed the report first owns it: a later loss is a consequence that captures, queries and
// prints nothing, and only takes the stop over once the owner wait runs out.
void AssertionOwnerKeepsTheReport() {
    ResetRecorder();
    Monitor monitor{TestHooks, std::chrono::milliseconds(100)};
    CHECK(monitor.ClaimFatalReport());
    const auto start = std::chrono::steady_clock::now();
    CHECK(CallSite(monitor, Operation::QueueSubmit, DeviceLostResult) == Outcome::Stopped);
    CHECK(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(90));
    CHECK(monitor.IsLost());
    CHECK(!Has(rec.output, "first detected") && !Has(rec.output, "GPU timeline: last "));
    CHECK(Has(rec.output, "GPU device lost: vkQueueSubmit on thread"));
    CHECK(rec.captures == 0 && rec.fault_queries == 0 && rec.shutdowns == 1);
    CHECK(rec.summary == "GPU device lost" && rec.status == ExitStatus);
}

// The loss that claimed the report first owns it: a fatal assertion's claim fails.
void LossOwnerRefusesTheAssertion() {
    ResetRecorder();
    Monitor monitor{TestHooks};
    LoseDevice(monitor);
    CHECK(!monitor.ClaimFatalReport());
    CHECK(Count(rec.output, "GPU timeline: last ") == 1 && rec.shutdowns == 1);
}

void DriverTextIsBounded() {
    char out[8];
    CopyDriverText(out, sizeof(out), "abc\r\ndefghij", 12);
    CHECK(std::string{out} == "abc  de");
    const char unterminated[4] = {'a', 'b', 'c', 'd'};
    CopyDriverText(out, sizeof(out), unterminated, sizeof(unterminated));
    CHECK(std::string{out} == "abcd");
    CopyDriverText(out, sizeof(out), nullptr, 5);
    CHECK(out[0] == '\0');
    CHECK(std::string{FaultAddressTypeName(6)} == "instruction pointer fault");
    CHECK(std::string{FaultAddressTypeName(99)} == "unknown address type");
    char name[64];
    CurrentThreadName(name, sizeof(name));
    CHECK(name[0] != '\0');
}

std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream file{path, std::ios::binary};
    std::stringstream text;
    text << file.rdbuf();
    std::string result = text.str();
    std::erase(result, '\r');
    return result;
}

std::string ReadSource(const std::string& relative) {
    return ReadFile(std::filesystem::path{CFB_SOURCE_DIR} / relative);
}

bool Wrapped(const std::string& text, const std::string& call, const std::string& helper) {
    size_t found = 0;
    for (size_t pos = text.find(call); pos != std::string::npos; pos = text.find(call, pos + 1)) {
        const size_t helper_pos = text.rfind(helper + "(", pos);
        if (helper_pos == std::string::npos || pos - helper_pos > 400 ||
            text.find("\n}\n", helper_pos) < pos) {
            return false;
        }
        ++found;
    }
    return found > 0;
}

// Every Vulkan entry point that can report a device loss goes through the monitor.
void CallSitesGoThroughTheMonitor() {
    const std::string root = "gpu/shadps4/video_core/";
    const std::string swapchain = ReadSource(root + "renderer_vulkan/vk_swapchain.cpp");
    CHECK(Wrapped(swapchain, ".acquireNextImageKHR(", "CallWhileHealthy"));
    CHECK(Wrapped(swapchain, ".presentKHR(", "CallWhileHealthy"));
    CHECK(Wrapped(swapchain, ".waitIdle(", "CallWhileHealthy"));
    CHECK(Wrapped(swapchain, ".createSwapchainKHR(", "CallWhileHealthy"));
    const std::string presenter = ReadSource(root + "renderer_vulkan/vk_presenter.cpp");
    CHECK(Wrapped(presenter, ".waitForFences(", "WaitWhileHealthy"));
    const std::string scheduler = ReadSource(root + "renderer_vulkan/vk_scheduler.cpp");
    CHECK(Wrapped(scheduler, ".submit(submit_info", "CallWhileHealthy"));
    const size_t submit = scheduler.find("void Scheduler::SubmitExecution(SubmitInfo& info) {");
    CHECK(submit != std::string::npos &&
          scheduler.find("Common::DeviceLost::IsLost()", submit) < scheduler.find("submit_mutex", submit));
    const size_t wait = scheduler.find("void Scheduler::Wait(u64 tick, std::source_location caller, u64 submit_ns) {");
    CHECK(wait != std::string::npos &&
          scheduler.find("work_semaphore.Wait(tick);", wait) < scheduler.find("\n}\n", wait));
    const std::string buffer_cache = ReadSource(root + "buffer_cache/buffer_cache.cpp");
    CHECK(Wrapped(buffer_cache, ".bindSparse(", "CallWhileHealthy"));
    const std::string semaphore = ReadSource(root + "renderer_vulkan/vk_semaphore.cpp");
    CHECK(Count(semaphore, ".waitSemaphores(") == 1 && Wrapped(semaphore, ".waitSemaphores(", "WaitForTick"));
    CHECK(Count(semaphore, ".getSemaphoreCounterValue(") == 1);
    CHECK(Has(semaphore, "RefreshKnownTick(") && Has(semaphore, "WaitForTick("));
    const std::string liverpool = ReadSource(root + "amdgpu/liverpool.cpp");
    CHECK(Has(liverpool, "while (!Common::DeviceLost::ShouldStop(device_lost, stoken))"));
    CHECK(Has(liverpool, "while ((num_submits || num_commands) && !device_lost.IsLost())"));
    CHECK(Has(liverpool, "device_lost.Observe(\"the GPU command processor\");"));
    const std::string instance = ReadSource(root + "renderer_vulkan/vk_instance.cpp");
    CHECK(Count(instance, "getFaultInfoEXT(") == 2);
    CHECK(Has(instance, "monitor.SetFaultQuery(&QueryFaultOfRegisteredInstance);"));
    for (const char* file : {"renderer_vulkan/vk_scheduler.cpp", "renderer_vulkan/vk_presenter.cpp",
                             "renderer_vulkan/vk_semaphore.cpp", "renderer_vulkan/vk_swapchain.cpp",
                             "buffer_cache/buffer_cache.cpp"}) {
        CHECK(!Has(ReadSource(root + file), "eErrorDeviceLost"));
    }
    CHECK(Has(scheduler, "work_semaphore.GetTimeline());"));
    CHECK(Has(buffer_cache, "memory_semaphore.GetTimeline());"));
    // The timeline is printed from memory: nothing in it talks to the device or takes a lock.
    const std::string trace = ReadSource("gpu/shim/common/gpu_trace.cpp");
    CHECK(!trace.empty() && !Has(trace, "vulkan") && !Has(trace, "vk::") && !Has(trace, "Vk") &&
          !Has(trace, "mutex") && !Has(trace, "lock("));
    const std::string assert_shim = ReadSource("gpu/shim/common/assert.cpp");
    const size_t fail = assert_shim.find("void assert_fail_impl() {");
    CHECK(fail != std::string::npos &&
          assert_shim.find("Common::DeviceLost::IsLost()", fail) < assert_shim.find("std::_Exit(23);", fail));
}

// Closing the window while the device-lost report is being written must not end the run as a clean exit.
void WindowCloseLeavesTheReportToTheOwner() {
    const std::string gpu = ReadSource("gpu/shim/cfbgpu.cpp");
    const size_t closed = gpu.find("while (window->PollEvents()) {");
    const size_t lost = gpu.find("if (Common::DeviceLost::IsLost()) {", closed);
    const size_t observe = gpu.find("Common::DeviceLost::Global().Observe(", lost);
    const size_t clean = gpu.find("runtime_log_mark_clean_exit();", closed);
    const size_t exit = gpu.find("std::_Exit(0);", closed);
    CHECK(closed != std::string::npos && lost != std::string::npos && observe != std::string::npos);
    CHECK(lost < clean && lost < exit);
    CHECK(observe < clean);
}

void NoTemporaryDiagnostics() {
    for (const char* file :
         {"gpu/shim/common/device_lost.h", "gpu/shim/common/device_lost.cpp", "gpu/shim/common/assert.cpp",
          "gpu/shim/common/gpu_trace.h", "gpu/shim/common/gpu_trace.cpp",
          "gpu/shadps4/video_core/renderer_vulkan/vk_semaphore.h",
          "gpu/shadps4/video_core/renderer_vulkan/vk_semaphore.cpp",
          "gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp",
          "gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp",
          "gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp",
          "gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp",
          "gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp",
          "gpu/shadps4/video_core/amdgpu/liverpool.cpp", "gpu/shim/cfbgpu.cpp"}) {
        const std::string text = ReadSource(file);
        CHECK(!text.empty());
        CHECK(!Has(text, std::string{"DEBUG_"} + "SAULO"));
        CHECK(!Has(text, "SIMULATE") && !Has(text, "Simulat"));
    }
}

// Child processes: the production monitor (Global()), its stderr lines and the process stop, with the Vulkan result
// of each call site's operation as the injected answer.
constexpr const char* ChildDirVariable = "CFB_DEVICE_LOST_TEST_DIR";

void WaitForConsequences(u32 count) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (Global().SecondaryReports() < count && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void ChildQuery(FaultInfo& info) {
    info.status = FaultStatus::Captured;
    CopyDriverText(info.description, sizeof(info.description), "child fault", 32);
    info.address_count = 1;
    info.addresses[0] = {3, 0xabc000, 0x1000};
}

s32 Lost() {
    return DeviceLostResult;
}

void ChildSubmit() {
    Global().SetDeviceIdentity("Child GPU (driver 2.0, Vulkan 1.3)");
    Global().SetFaultQuery(ChildQuery);
    CallWhileHealthy(Global(), Operation::QueueSubmit, "submit", 76, [] { return Success; },
                     Common::GpuTrace::Timeline::Draw);
    CallWhileHealthy(Global(), Operation::QueueSubmit, "submit", 77, Lost, Common::GpuTrace::Timeline::Draw);
}

void ChildPresent() {
    CallWhileHealthy(Global(), Operation::QueuePresent, "present", 0, Lost);
}

void ChildFenceWait() {
    int polls = 0;
    WaitWhileHealthy(Global(), Operation::WaitForFences, "frmfence", 0,
                     [&] { return ++polls < 3 ? Timeout : DeviceLostResult; });
}

void ChildSemaphoreWait() {
    Vulkan::TimelineTicks ticks;
    ticks.gpu_tick = 3;
    ticks.current_tick = 6;
    Vulkan::WaitForTick(
        ticks, Global(), 5, Lost,
        [](u64& counter) {
            counter = 3;
            return Success;
        },
        [](const char*, s32, u64) { std::_Exit(4); });
}

// Swapchain recreation: the device goes idle, then the new swapchain cannot be created.
void ChildSwapchainRecreation() {
    CallWhileHealthy(Global(), Operation::DeviceWaitIdle, "idle", 0, [] { return Success; });
    CallWhileHealthy(Global(), Operation::CreateSwapchain, "swapchain", 0, Lost);
}

void ChildConcurrent() {
    constexpr Operation operations[] = {Operation::QueueSubmit,    Operation::QueueBindSparse,
                                        Operation::WaitSemaphores, Operation::WaitForFences,
                                        Operation::AcquireNextImage, Operation::QueuePresent};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (const Operation operation : operations) {
        threads.emplace_back([&go, operation] {
            while (!go.load()) {
            }
            CallWhileHealthy(Global(), operation, OperationName(operation), 1, Lost);
        });
    }
    go = true;
    for (auto& thread : threads) {
        thread.join();
    }
}

void RejectedCapture(const RootCause&) {
    std::thread([] {
        CallWhileHealthy(Global(), Operation::QueueSubmit, "submit", 2, [] {
            std::fputs("a submission reached the driver\n", stderr);
            return Success;
        });
    }).detach();
    std::thread([] {
        WaitWhileHealthy(Global(), Operation::WaitForFences, "prsfence", 0, [] {
            std::fputs("a wait reached the driver\n", stderr);
            return Success;
        });
    }).detach();
    WaitForConsequences(2);
}

void ChildRejected() {
    Global().SetCapture(RejectedCapture);
    CallWhileHealthy(Global(), Operation::QueueSubmit, "submit", 1, Lost);
}

void CascadeCapture(const RootCause&) {
    std::thread([] { ASSERT_MSG(false, "resource destruction after the loss"); }).detach();
    std::thread([] { UNREACHABLE_MSG("a fence of the lost device"); }).detach();
    std::thread([] { ASSERT(false); }).detach();
    WaitForConsequences(3);
}

void ChildCascade() {
    Global().SetCapture(CascadeCapture);
    CallWhileHealthy(Global(), Operation::QueuePresent, "present", 0, Lost);
}

void StuckCapture(const RootCause&) {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

// The owner hangs in its diagnostics; the GPU worker, stopped by the loss, ends the run after the owner wait.
void ChildStuckOwner() {
    Global().SetCapture(StuckCapture);
    std::stop_source running;
    std::thread([token = running.get_token()] {
        while (!ShouldStop(Global(), token)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Global().Observe("the GPU command processor");
    }).detach();
    CallWhileHealthy(Global(), Operation::QueueSubmit, "submit", 1, Lost);
}

// A fatal GPU assertion with a healthy device: one timeline, one stop with exit code 23.
void ChildAssertion() {
    CallWhileHealthy(Global(), Operation::QueueSubmit, "submit", 5, [] { return Success; },
                     Common::GpuTrace::Timeline::Draw);
    ASSERT_MSG(false, "a fatal GPU assertion");
}

void ChildConcurrentAssertions() {
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&go] {
            while (!go.load()) {
            }
            ASSERT(false);
        });
    }
    go = true;
    for (auto& thread : threads) {
        thread.join();
    }
}

// A fatal assertion and a device loss at the same moment: whichever claims the report first owns the stop.
void ChildAssertionAndLoss() {
    std::atomic<bool> go{false};
    std::thread assertion([&go] {
        while (!go.load()) {
        }
        ASSERT(false);
    });
    std::thread loss([&go] {
        while (!go.load()) {
        }
        CallWhileHealthy(Global(), Operation::QueueSubmit, "submit", 1, Lost);
    });
    go = true;
    assertion.join();
    loss.join();
}

struct ChildScenario {
    const char* name;
    void (*run)();
    const char* stop;
    int status = ExitStatus;
};
constexpr int AssertionStatus = 23;
constexpr int EitherStatus = -1;

constexpr ChildScenario ChildScenarios[] = {
    {"submit", ChildSubmit, "vkQueueSubmit (submit)"},
    {"present", ChildPresent, "vkQueuePresentKHR (present)"},
    {"fence", ChildFenceWait, "vkWaitForFences (frmfence)"},
    {"semaphore", ChildSemaphoreWait, "vkWaitSemaphores (semwait)"},
    {"swapchain", ChildSwapchainRecreation, "vkCreateSwapchainKHR (swapchain)"},
    {"concurrent", ChildConcurrent, ""},
    {"rejected", ChildRejected, "vkQueueSubmit (submit)"},
    {"cascade", ChildCascade, "vkQueuePresentKHR (present)"},
    {"stuck-owner", ChildStuckOwner, "vkQueueSubmit (submit)"},
    {"assertion", ChildAssertion, "", AssertionStatus},
    {"concurrent-assertions", ChildConcurrentAssertions, "", AssertionStatus},
    {"assertion-and-loss", ChildAssertionAndLoss, "", EitherStatus},
};

const ChildScenario* FindScenario(const std::string& name) {
    for (const auto& scenario : ChildScenarios) {
        if (name == scenario.name) {
            return &scenario;
        }
    }
    return nullptr;
}

int RunChild(const std::string& name) {
    const char* dir = std::getenv(ChildDirVariable);
    const ChildScenario* scenario = FindScenario(name);
    if (!dir || !scenario) {
        return 2;
    }
    const auto path = std::filesystem::path{dir} / (name + ".txt");
    if (!std::freopen(path.string().c_str(), "w", stderr)) {
        return 2;
    }
#ifndef _WIN32
    // As the Linux session log (runtime_log_posix.c): glibc's freopen buffers stderr, which _Exit would drop.
    std::setvbuf(stderr, nullptr, _IONBF, 0);
#endif
    scenario->run();
    return 3;
}

std::filesystem::path CanonicalTemp() {
    std::error_code error;
    const auto temp = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(error), error);
    return error ? std::filesystem::path{} : temp;
}

// An isolated folder under the system temporary folder, never inside the source tree.
std::filesystem::path MakeIsolatedDirectory() {
    const auto temp = CanonicalTemp();
    if (temp.empty()) {
        return {};
    }
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = getpid();
#endif
    const auto dir = temp / ("cfb-device-lost-tests-" + std::to_string(pid));
    std::error_code error;
    const auto source = std::filesystem::weakly_canonical(CFB_SOURCE_DIR, error);
    const auto relative = std::filesystem::relative(dir, source, error);
    const bool inside_source = !error && !relative.empty() && *relative.begin() != "..";
    if (inside_source || dir.parent_path() != temp) {
        return {};
    }
    std::filesystem::create_directory(dir, error);
    return error ? std::filesystem::path{} : dir;
}

// Only the scenario outputs this test wrote, then the folder itself once empty.
void RemoveIsolated(const std::filesystem::path& dir) {
    const auto temp = CanonicalTemp();
    if (dir.empty() || temp.empty() || dir.parent_path() != temp ||
        dir.filename().string().rfind("cfb-device-lost-tests-", 0) != 0) {
        return;
    }
    std::error_code error;
    for (const auto& scenario : ChildScenarios) {
        std::filesystem::remove(dir / (std::string{scenario.name} + ".txt"), error);
    }
    std::filesystem::remove(dir, error);
}

struct ChildRun {
    int status = -1;
    std::chrono::steady_clock::duration elapsed{};
    std::string text;
};

ChildRun RunScenario(const std::string& self, const std::filesystem::path& dir, const ChildScenario& scenario) {
    ChildRun run;
    const auto start = std::chrono::steady_clock::now();
    const std::string command = "\"" + self + "\" --device-lost-child " + scenario.name;
    run.status = std::system(command.c_str());
#ifndef _WIN32
    run.status = WIFEXITED(run.status) ? WEXITSTATUS(run.status) : -1;
#endif
    run.elapsed = std::chrono::steady_clock::now() - start;
    run.text = ReadFile(dir / (std::string{scenario.name} + ".txt"));
    return run;
}

// One owner, one stop with exit code 25, and no GPU assertion stop of its own whatever follows.
void CheckStop(const ChildScenario& scenario, const ChildRun& run) {
    const int failures = g_failures.load();
    CHECK(run.status == ExitStatus);
    // The root line, then the stop that repeats it as its reason.
    CHECK(Count(run.text, "GPU device lost: first detected in ") == 2);
    CHECK(Count(run.text, "STOP: ") == 1);
    CHECK(Count(run.text, "GPU timeline: last ") == 1);
    CHECK(run.text.find("GPU device lost: first detected in ") < run.text.find("GPU timeline: last "));
    CHECK(run.text.find("GPU timeline: last ") < run.text.find("STOP: "));
    CHECK(Has(run.text, std::string{"STOP: GPU device lost: first detected in "} + scenario.stop));
    CHECK(Has(run.text, "(exit code 25)"));
    CHECK(!Has(run.text, "GPU library assertion failed"));
    // The launcher reads the same log after the run: a device loss, its original operation and result, once.
    const cfb::SessionDiagnostics read = cfb::ClassifySessionLog(run.text);
    CHECK(read.termination == cfb::Termination::kDeviceLost);
    CHECK(read.exit_code == ExitStatus);
    CHECK(read.vulkan_result == DeviceLostResult);
    CHECK(std::string{scenario.stop}.empty() || read.vulkan_operation == scenario.stop);
    CHECK(read.gpu_timelines == 1 && read.stop_lines == 1);
    if (g_failures.load() != failures) {
        std::printf("---- %s child output ----\n%s\n", scenario.name, run.text.c_str());
    }
}

// A fatal GPU assertion without a device loss: the timeline once, then a single assertion stop with exit code 23.
void CheckAssertionStop(const ChildScenario& scenario, const ChildRun& run) {
    const int failures = g_failures.load();
    CHECK(run.status == AssertionStatus);
    CHECK(Count(run.text, "GPU timeline: last ") == 1);
    CHECK(Count(run.text, "STOP: ") == 1);
    CHECK(Has(run.text, "STOP: GPU library assertion failed"));
    CHECK(run.text.find("GPU timeline: last ") < run.text.find("STOP: "));
    CHECK(!Has(run.text, "GPU device lost"));
    const cfb::SessionDiagnostics read = cfb::ClassifySessionLog(run.text);
    CHECK(read.termination == cfb::Termination::kGpuAssertion);
    CHECK(read.exit_code == AssertionStatus && read.gpu_timelines == 1 && read.stop_lines == 1);
    CHECK(read.vulkan_operation.empty() && !read.vulkan_result);
    if (std::string{scenario.name} == "assertion") {
        CHECK(Has(run.text, "vkQueueSubmit (submit) draw tick 5: VK_SUCCESS (0)"));
    }
    if (g_failures.load() != failures) {
        std::printf("---- %s child output ----\n%s\n", scenario.name, run.text.c_str());
    }
}

// One owner: one timeline and one stop, and the exit code is the owner's (23 assertion, 25 device loss).
void CheckSingleFatalOwner(const ChildRun& run) {
    const int failures = g_failures.load();
    CHECK(run.status == AssertionStatus || run.status == ExitStatus);
    CHECK(Count(run.text, "STOP: ") == 1);
    CHECK(Count(run.text, "GPU timeline: last ") == 1);
    CHECK(run.text.find("GPU timeline: last ") < run.text.find("STOP: "));
    const cfb::SessionDiagnostics read = cfb::ClassifySessionLog(run.text);
    CHECK(read.exit_code == run.status && read.stop_lines == 1 && read.gpu_timelines == 1);
    if (run.status == AssertionStatus) {
        CHECK(Has(run.text, "STOP: GPU library assertion failed"));
        CHECK(!Has(run.text, "first detected"));
        CHECK(read.termination == cfb::Termination::kGpuAssertion);
    } else {
        CHECK(read.termination == cfb::Termination::kDeviceLost && read.vulkan_operation == "vkQueueSubmit (submit)");
        CHECK(Has(run.text, "STOP: GPU device lost: first detected in vkQueueSubmit (submit)"));
        CHECK(!Has(run.text, "GPU library assertion failed"));
    }
    CHECK(run.elapsed < std::chrono::seconds(10));
    if (g_failures.load() != failures) {
        std::printf("---- assertion-and-loss child output (exit %d) ----\n%s\n", run.status, run.text.c_str());
    }
}

void ProductionMonitorStopsTheProcess(const std::string& self) {
    const auto dir = MakeIsolatedDirectory();
    CHECK(!dir.empty());
    if (dir.empty()) {
        return;
    }
#ifdef _WIN32
    _putenv_s(ChildDirVariable, dir.string().c_str());
#else
    setenv(ChildDirVariable, dir.string().c_str(), 1);
#endif
    const ChildScenario& stuck = *FindScenario("stuck-owner");
    ChildRun stuck_run;
    std::thread slow([&] { stuck_run = RunScenario(self, dir, stuck); });

    for (const auto& scenario : ChildScenarios) {
        if (&scenario == &stuck) {
            continue;
        }
        if (scenario.status == EitherStatus) {
            for (int i = 0; i < 8; ++i) {
                CheckSingleFatalOwner(RunScenario(self, dir, scenario));
            }
            continue;
        }
        const ChildRun run = RunScenario(self, dir, scenario);
        if (scenario.status == AssertionStatus) {
            CheckAssertionStop(scenario, run);
            continue;
        }
        CheckStop(scenario, run);
        const std::string name = scenario.name;
        if (name == "submit") {
            CHECK(Has(run.text, "tick 77; device Child GPU (driver 2.0, Vulkan 1.3); device fault: child fault, 1 "
                                "addresses, first invalid execute at 0xabc000 (exit code 25)"));
            CHECK(run.text.find("Device fault: child fault") < run.text.find("STOP: "));
            CHECK(Has(run.text, "GPU timeline: draw submitted tick 76, completed tick 0"));
            CHECK(Has(run.text, "vkQueueSubmit (submit) draw tick 76: VK_SUCCESS (0)"));
            CHECK(Has(run.text, "vkQueueSubmit (submit) draw tick 77: VK_ERROR_DEVICE_LOST (-4)"));
            CHECK(run.text.find("GPU timeline: last ") < run.text.find("Device fault: child fault"));
            CHECK(Count(run.text, "Device fault: child fault") == 1);
            const cfb::SessionDiagnostics read = cfb::ClassifySessionLog(run.text);
            CHECK(read.scheduler_tick == 77u && read.gpu_device == "Child GPU (driver 2.0, Vulkan 1.3)");
            CHECK(read.device_fault == "Device fault: child fault");
            bool fault_fact = false;
            for (const auto& [key, value] : cfb::SessionFacts(read)) {
                fault_fact |= key == "device_fault" && value == "Device fault: child fault";
                CHECK(value.find("GPU timeline: #") == std::string::npos);
            }
            CHECK(fault_fact);
        } else if (name == "concurrent") {
            CHECK(Count(run.text, "a consequence of the first report") >= 1);
        } else if (name == "rejected") {
            CHECK(!Has(run.text, "reached the driver"));
            CHECK(Has(run.text, "GPU device lost: vkQueueSubmit on thread"));
            CHECK(Has(run.text, "GPU device lost: vkWaitForFences on thread"));
        } else if (name == "cascade") {
            CHECK(Count(run.text, "a GPU assertion (see the log line above) on thread") == 3);
        } else {
            CHECK(Has(run.text, "Device fault: not queried (no Vulkan device)"));
        }
    }

    slow.join();
    CheckStop(stuck, stuck_run);
    CHECK(Has(stuck_run.text, "the GPU command processor on thread"));
    CHECK(!Has(stuck_run.text, "Device fault"));
    CHECK(stuck_run.elapsed >= std::chrono::seconds(14) && stuck_run.elapsed < std::chrono::seconds(60));

    RemoveIsolated(dir);
    CHECK(!std::filesystem::exists(dir));
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string{argv[1]} == "--device-lost-child") {
        // A child whose product code hangs ends here, so no run leaves it behind.
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::seconds(90));
            std::_Exit(124);
        }).detach();
        return RunChild(argv[2]);
    }
    const std::string self = std::filesystem::absolute(argc > 0 ? argv[0] : "cfb-device-lost-tests").string();
    HealthyAcceptsNormalResults();
    FirstDeviceLostTransitionsOnce();
    LaterReportsKeepTheRootCause();
    SubmissionsRejectedAfterLoss();
    WaitLeavesWhenLossIsKnown();
    WaitReportsItsOwnDeviceLoss();
    SimultaneousFirstReportsElectOneOwner();
    WaitInProgressLeavesOnAnotherThreadsLoss();
    EveryFirstFailureSite();
    FaultQueriedOnce();
    FaultQueryFailureIsReported();
    StopReasonCarriesTheRootCause();
    SecondaryReportsAreBounded();
    ConcurrentReportsWaitForTheOwner();
    ParkedWorkerTakesOverAStuckOwner();
    WorkersObserveTheLoss();
    HealthyTimelineUnchanged();
    OtherFailuresKeepTheirBehaviour();
    NoFakeCompletion();
    CounterBoundaryIsExact();
    RetirementWaitsForRealCompletion();
    TimelineRecordsGuardedCalls();
    TimelineRingWrapsAround();
    TimelineConcurrentRecording();
    TimelinePrintedOnceByTheOwner();
    AssertionOwnerKeepsTheReport();
    LossOwnerRefusesTheAssertion();
    DriverTextIsBounded();
    CallSitesGoThroughTheMonitor();
    WindowCloseLeavesTheReportToTheOwner();
    NoTemporaryDiagnostics();
    ProductionMonitorStopsTheProcess(self);
    std::printf("device lost tests: %d checks, %d failures\n", g_checks.load(), g_failures.load());
    return g_failures == 0 ? 0 : 1;
}
