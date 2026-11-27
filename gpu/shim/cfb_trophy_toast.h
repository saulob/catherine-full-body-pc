// SPDX-License-Identifier: GPL-2.0-or-later
// The in-game notice of a trophy just earned: what it says, how long it stays, where it goes, and the thread that
// decodes its icon. The overlay (cfb_overlay.cpp) draws it; nothing here touches ImGui or Vulkan.

#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "cfb_png.h"

namespace CfbTrophyToast {

// The grades of src/trophies/trophy_runtime.h's notice sink.
enum class Grade : int { Unknown = 0, Bronze = 1, Silver = 2, Gold = 3, Platinum = 4 };

Grade GradeFrom(int grade);
/// "Bronze" to "Platinum"; nullptr when the grade is not known.
const char* GradeName(Grade grade);
/// "Trophy unlocked", or "Platinum trophy unlocked".
const char* Title(Grade grade);

struct Toast {
    int id = -1;
    Grade grade = Grade::Unknown;
    std::string name; ///< empty when the trophy list could not be read
    CfbPng::Image icon; ///< empty when there is none
};

inline constexpr double kFadeIn = 0.25;
inline constexpr double kHold = 5.0;
inline constexpr double kFadeOut = 0.5;
inline constexpr double kDuration = kFadeIn + kHold + kFadeOut;
inline constexpr std::size_t kMaxWaiting = 64;
inline constexpr int kMaxIconSide = 512;

/// Opacity `elapsed` seconds after the notice appeared: rises, holds, falls; 0 before and after.
float Opacity(double elapsed);

/// One notice at a time, each for kDuration, in the order they were earned.
class Queue {
public:
    /// Any thread. False, and the toast dropped, when kMaxWaiting are already waiting.
    bool Push(Toast toast);

    struct Shown {
        const Toast* toast = nullptr; ///< valid until the next Update or Clear
        float opacity = 0.0f;
        std::uint64_t serial = 0; ///< changes when another notice starts
    };
    /// Present thread: the notice shown at `now` (seconds of a steady clock); the next one starts when it ends.
    Shown Update(double now);

    /// Any thread: a notice is shown or waiting.
    bool Busy() const;
    std::size_t Waiting() const;
    /// Present thread: drops every notice.
    void Clear();

private:
    mutable std::mutex mutex_;
    std::deque<Toast> waiting_;
    std::optional<Toast> current_;
    double started_ = 0.0;
    std::uint64_t serial_ = 0;
};

/// Where the notice goes: the top right corner of the game's picture, sized by the UI scale and kept inside it.
struct Box {
    float x = 0, y = 0, width = 0, height = 0;
    float pad = 0, icon = 0;
};
Box Place(float view_x, float view_y, float view_width, float view_height, float scale, float text_height,
          bool has_icon);

struct Notice {
    int id = -1;
    int grade = 0;
    std::string name;
    std::string icon_path; ///< UTF-8; empty when there is none
};

/// Turns notices into toasts on a thread of its own, so the icon is never read or decoded on the thread that earned
/// the trophy or on the present thread. An icon that is missing, bad or larger than kMaxIconSide is left out.
class Feeder {
public:
    using Decode = std::function<bool(const std::string& path, CfbPng::Image& out)>;
    Feeder(Queue& queue, Decode decode);
    ~Feeder();
    Feeder(const Feeder&) = delete;
    Feeder& operator=(const Feeder&) = delete;

    /// Any thread; returns at once.
    void Post(Notice notice);
    /// Waits until every notice posted so far is in the queue (tests).
    void Drain();

private:
    void Run(std::stop_token stop);

    Queue& queue_;
    Decode decode_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::deque<Notice> posted_;
    std::size_t busy_ = 0;
    std::jthread thread_;
};

} // namespace CfbTrophyToast
