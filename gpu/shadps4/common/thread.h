// SPDX-FileCopyrightText: 2013 Dolphin Emulator Project
// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <chrono>
#include "common/types.h"

namespace Common {

enum class ThreadPriority : u32 {
    Low = 0,
    Normal = 1,
    High = 2,
    VeryHigh = 3,
    Critical = 4,
};

void SetCurrentThreadRealtime(std::chrono::nanoseconds period_ns);

void SetCurrentThreadPriority(ThreadPriority new_priority);

void SetCurrentThreadName(const char* name);

void SetThreadName(void* thread, const char* name);

bool AccurateSleep(std::chrono::nanoseconds duration, std::chrono::nanoseconds* remaining,
                   bool interruptible);

// The sleep a periodic timer owes before its next tick. Periods average exactly 1 s / frequency (the remainder is
// carried), and lateness beyond max_lag_ticks periods is forgiven: a stall is not repaid with ticks back to back.
class TickSchedule {
public:
    TickSchedule(u32 frequency_hz, u32 max_lag_ticks)
        : frequency{frequency_hz}, period{1'000'000'000 / frequency_hz},
          remainder{1'000'000'000 % frequency_hz}, max_lag{period * max_lag_ticks} {}

    std::chrono::nanoseconds Owed() const {
        return owed;
    }

    std::chrono::nanoseconds SleepBeforeTick() const {
        return std::max(owed, std::chrono::nanoseconds{0});
    }

    void TickStarted(std::chrono::nanoseconds slept) {
        owed -= slept;
    }

    void TickEnded(std::chrono::nanoseconds tick_time) {
        owed = std::max(owed + NextPeriod() - tick_time, -max_lag);
    }

private:
    std::chrono::nanoseconds NextPeriod() {
        carry += remainder;
        if (carry < frequency) {
            return period;
        }
        carry -= frequency;
        return period + std::chrono::nanoseconds{1};
    }

    u32 frequency;
    std::chrono::nanoseconds period;
    u32 remainder;
    u32 carry = 0;
    std::chrono::nanoseconds max_lag;
    std::chrono::nanoseconds owed{};
};

class AccurateTimer {
    TickSchedule schedule;
    std::chrono::steady_clock::time_point start_time;

public:
    AccurateTimer(u32 frequency_hz, u32 max_lag_ticks);

    void Start();

    void End();

    std::chrono::nanoseconds GetTotalWait() const {
        return schedule.Owed();
    }
};

std::string GetCurrentThreadName();

} // namespace Common
