// The close request of Exit Game and of the window itself as the window thread takes it: the window closes once the game
// is not saving or, at the latest, kSaveWaitMs after the request.
#pragma once

#include <atomic>
#include <cstdint>

namespace CfbExitRequest {

inline constexpr uint64_t kSaveWaitMs = 5000;

enum class Step { kNone, kWaitingForSave, kClose, kCloseSaveStillMounted };

class State {
public:
    // Any thread: true for the first request only.
    bool Request() { return !requested_.exchange(true, std::memory_order_acq_rel); }
    bool Requested() const { return requested_.load(std::memory_order_acquire); }

    // Window thread, once per event pass: what to do now. After a close step it keeps answering the same.
    Step Poll(uint64_t now_ms, int saving) {
        if (!Requested()) return Step::kNone;
        if (!started_) {
            started_ = true;
            started_ms_ = now_ms;
        }
        if (saving <= 0) return Step::kClose;
        return now_ms - started_ms_ < kSaveWaitMs ? Step::kWaitingForSave : Step::kCloseSaveStillMounted;
    }

private:
    std::atomic<bool> requested_{false};
    bool started_ = false;
    uint64_t started_ms_ = 0;
};

} // namespace CfbExitRequest
