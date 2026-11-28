// SPDX-License-Identifier: GPL-2.0-or-later
// DEBUG_SAULO: the engine's own frame state sampled on every vblank (src/engine_probe.h), beside the guest flips,
// presents and draws of the same vblank. Progress is measured by the vblank clock, so an engine that stops completing
// frames still shows as a gap.
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

namespace CfbEngineTimeline {

using Clock = std::chrono::steady_clock;

struct Sample {
    bool valid = false;
    std::uint32_t frame_count = 0, flags = 0, buffer = 0;
    bool labels_valid = false;
    std::uint32_t labels[2] = {0, 0};
};

inline constexpr std::uint32_t kGpuDone = 0xdeadbeefu;

struct Record {
    std::uint64_t vblank = 0, flips = 0, presents = 0, draws = 0;
    Sample sample;
};

class Timeline {
public:
    static constexpr std::size_t kRing = 16;
    static constexpr double kGapAnomalyMs = 100.0;

    // Present thread, once a vblank.
    void Vblank(Clock::time_point now, const Sample& s, std::uint64_t flips, std::uint64_t presents,
                std::uint64_t draws) {
        ++vblank_;
        ++window_.vblanks;
        ring_[ring_next_++ % kRing] = {vblank_, flips, presents, draws, s};
        if (!s.valid) {
            ++window_.unreadable;
            return;
        }
        if (s.labels_valid && s.labels[0] != kGpuDone && s.labels[1] != kGpuDone) {
            ++window_.both_contexts_pending;
        }
        if (!seen_) {
            seen_ = true;
            last_ = s;
            changed_at_ = now;
            return;
        }
        if (s.frame_count != last_.frame_count) {
            const std::uint32_t advanced = s.frame_count - last_.frame_count;
            window_.frames += advanced;
            // Render toggles the buffer once a frame, so a single new frame must land on the other buffer.
            if (advanced == 1 && s.buffer == last_.buffer) {
                ++window_.buffer_repeats;
                Anomaly();
            }
            const double gap = Ms(now - changed_at_);
            window_.longest_gap_ms = std::max(window_.longest_gap_ms, gap);
            if (gap >= kGapAnomalyMs) {
                ++window_.gaps;
                Anomaly();
            }
            changed_at_ = now;
            last_ = s;
        } else if (Ms(now - changed_at_) >= kGapAnomalyMs && !open_gap_noted_) {
            open_gap_noted_ = true;
            Anomaly();
        }
    }

    // DEBUG_SAULO line for the window since the previous call, then a new window.
    std::string Report(Clock::time_point now, double seconds) {
        const double idle = seen_ ? Ms(now - changed_at_) : 0.0;
        const double longest = std::max(window_.longest_gap_ms, idle);
        char text[512];
        int at = std::snprintf(
            text, sizeof(text),
            "DEBUG_SAULO Engine (%.1f s): %.1f frames/s by its own count, longest time without a new frame %.0f ms, "
            "now %.0f ms; gaps over %.0f ms %u, a frame on the same render buffer %u, vblanks with both GPU contexts "
            "unfinished %u of %u, unreadable %u; last frame count %u, flags 0x%x, buffer %u",
            seconds, seconds > 0.0 ? window_.frames / seconds : 0.0, longest, idle, kGapAnomalyMs, window_.gaps,
            window_.buffer_repeats, window_.both_contexts_pending, window_.vblanks, window_.unreadable,
            last_.frame_count, last_.flags, last_.buffer);
        std::string line(text, at > 0 ? std::min<std::size_t>(std::size_t(at), sizeof(text) - 1) : 0);
        if (kept_count_) {
            line += "; vblanks before the first anomaly (vblank frame buffer labels flips presents draws):";
            for (std::size_t i = 0; i < kept_count_; ++i) {
                const Record& r = kept_[i];
                char entry[128];
                std::snprintf(entry, sizeof(entry), " %llu:%u/%u/%s%s/%llu/%llu/%llu",
                              static_cast<unsigned long long>(r.vblank), r.sample.frame_count, r.sample.buffer,
                              Label(r.sample, 0), Label(r.sample, 1), static_cast<unsigned long long>(r.flips),
                              static_cast<unsigned long long>(r.presents), static_cast<unsigned long long>(r.draws));
                line += entry;
            }
        }
        window_ = {};
        kept_count_ = 0;
        open_gap_noted_ = false;
        return line;
    }

private:
    struct Window {
        std::uint64_t frames = 0;
        unsigned vblanks = 0, unreadable = 0, gaps = 0, buffer_repeats = 0, both_contexts_pending = 0;
        double longest_gap_ms = 0.0;
    };

    static double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

    // D: the GPU finished the context, P: it has not.
    static const char* Label(const Sample& s, int i) { return !s.labels_valid ? "?" : s.labels[i] == kGpuDone ? "D" : "P"; }

    // The ring as it is now, once a window: the vblanks that led to the first anomaly.
    void Anomaly() {
        if (kept_count_) {
            return;
        }
        const std::size_t count = std::min<std::size_t>(ring_next_, kRing);
        for (std::size_t i = 0; i < count; ++i) {
            kept_[i] = ring_[(ring_next_ - count + i) % kRing];
        }
        kept_count_ = count;
    }

    std::uint64_t vblank_ = 0;
    std::array<Record, kRing> ring_{};
    std::size_t ring_next_ = 0;
    std::array<Record, kRing> kept_{};
    std::size_t kept_count_ = 0;
    bool seen_ = false, open_gap_noted_ = false;
    Sample last_{};
    Clock::time_point changed_at_{};
    Window window_{};
};

} // namespace CfbEngineTimeline
