// SPDX-License-Identifier: GPL-2.0-or-later
#include "cfb_trophy_toast.h"

#include <algorithm>

namespace CfbTrophyToast {

Grade GradeFrom(int grade) {
    return grade >= int(Grade::Bronze) && grade <= int(Grade::Platinum) ? Grade(grade) : Grade::Unknown;
}

const char* GradeName(Grade grade) {
    switch (grade) {
    case Grade::Bronze:
        return "Bronze";
    case Grade::Silver:
        return "Silver";
    case Grade::Gold:
        return "Gold";
    case Grade::Platinum:
        return "Platinum";
    default:
        return nullptr;
    }
}

const char* Title(Grade grade) {
    return grade == Grade::Platinum ? "Platinum trophy unlocked" : "Trophy unlocked";
}

float Opacity(double elapsed) {
    if (elapsed < 0.0 || elapsed >= kDuration) {
        return 0.0f;
    }
    if (elapsed < kFadeIn) {
        return float(elapsed / kFadeIn);
    }
    if (elapsed < kFadeIn + kHold) {
        return 1.0f;
    }
    return float((kDuration - elapsed) / kFadeOut);
}

bool Queue::Push(Toast toast) {
    std::scoped_lock lock{mutex_};
    if (waiting_.size() >= kMaxWaiting) {
        return false;
    }
    waiting_.push_back(std::move(toast));
    return true;
}

Queue::Shown Queue::Update(double now) {
    std::scoped_lock lock{mutex_};
    if (current_ && now - started_ >= kDuration) {
        current_.reset();
    }
    if (!current_ && !waiting_.empty()) {
        current_ = std::move(waiting_.front());
        waiting_.pop_front();
        started_ = now;
        ++serial_;
    }
    if (!current_) {
        return {};
    }
    return {&*current_, Opacity(now - started_), serial_};
}

bool Queue::Busy() const {
    std::scoped_lock lock{mutex_};
    return current_ || !waiting_.empty();
}

std::size_t Queue::Waiting() const {
    std::scoped_lock lock{mutex_};
    return waiting_.size();
}

void Queue::Clear() {
    std::scoped_lock lock{mutex_};
    waiting_.clear();
    current_.reset();
}

Box Place(float view_x, float view_y, float view_width, float view_height, float scale, float text_height,
          bool has_icon) {
    Box box;
    scale = std::max(scale, 0.5f);
    const float margin = 24.0f * scale;
    box.pad = 12.0f * scale;
    box.icon = has_icon ? std::max(64.0f * scale, text_height * 2.0f) : 0.0f;
    const float content = std::max(box.icon, text_height * 3.0f);
    box.width = std::min(440.0f * scale, std::max(view_width - 2.0f * margin, 0.0f));
    box.height = std::min(content + 2.0f * box.pad, std::max(view_height - 2.0f * margin, 0.0f));
    box.x = view_x + std::max(view_width - margin - box.width, 0.0f);
    box.y = view_y + std::min(margin, std::max(view_height - box.height, 0.0f));
    return box;
}

Feeder::Feeder(Queue& queue, Decode decode)
    : queue_{queue}, decode_{std::move(decode)}, thread_{[this](std::stop_token stop) { Run(stop); }} {}

Feeder::~Feeder() {
    thread_.request_stop();
    changed_.notify_all();
}

void Feeder::Post(Notice notice) {
    {
        std::scoped_lock lock{mutex_};
        if (posted_.size() >= kMaxWaiting) {
            return;
        }
        posted_.push_back(std::move(notice));
    }
    changed_.notify_all();
}

void Feeder::Drain() {
    std::unique_lock lock{mutex_};
    changed_.wait(lock, [this] { return posted_.empty() && !busy_; });
}

void Feeder::Run(std::stop_token stop) {
    std::unique_lock lock{mutex_};
    // wait() returns at once while work is waiting, stop or not: a stop drops what is left.
    while (!stop.stop_requested() && changed_.wait(lock, stop, [this] { return !posted_.empty(); })) {
        Notice notice = std::move(posted_.front());
        posted_.pop_front();
        ++busy_;
        lock.unlock();
        Toast toast{notice.id, GradeFrom(notice.grade), std::move(notice.name), {}};
        if (!notice.icon_path.empty() && decode_ && decode_(notice.icon_path, toast.icon)) {
            if (toast.icon.width <= 0 || toast.icon.height <= 0 || toast.icon.width > kMaxIconSide ||
                toast.icon.height > kMaxIconSide ||
                toast.icon.rgba.size() != std::size_t(toast.icon.width) * std::size_t(toast.icon.height) * 4) {
                toast.icon = {};
            }
        } else {
            toast.icon = {};
        }
        queue_.Push(std::move(toast));
        lock.lock();
        --busy_;
        changed_.notify_all();
    }
}

} // namespace CfbTrophyToast
