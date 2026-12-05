#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

#include "cfbgpu.h"

namespace CfbNativeContext {

struct Range {
    uint64_t address{};
    uint64_t size{};
    bool streamed{};

    bool Overlaps(Range other) const {
        if (!address || !size || !other.address || !other.size) return false;
        return address <= other.address ? other.address - address < size
                                        : address - other.address < other.size;
    }
};

class MorphSamples {
public:
    bool Note(const CfbGpuMorphSample& sample) {
        if (!enabled.load(std::memory_order_relaxed)) return false;
        std::scoped_lock lock{mutex};
        if (!enabled.load(std::memory_order_relaxed)) return false;
        samples[next] = sample;
        next = (next + 1) % samples.size();
        available.store(true, std::memory_order_release);
        return true;
    }

    CfbGpuMorphSample Find(Range range) {
        if (!Available()) return {};
        std::scoped_lock lock{mutex};
        for (size_t i = 0; i < samples.size(); ++i) {
            const auto& sample = samples[(next + samples.size() - i - 1) % samples.size()];
            if (range.Overlaps({sample.vertices, sample.written_bytes})) return sample;
        }
        return {};
    }

    CfbGpuMorphSample Latest() {
        std::scoped_lock lock{mutex};
        return samples[(next + samples.size() - 1) % samples.size()];
    }

    bool Available() const { return available.load(std::memory_order_acquire); }

    void Stop() {
        std::scoped_lock lock{mutex};
        enabled.store(false, std::memory_order_relaxed);
        available.store(false, std::memory_order_release);
    }

private:
    std::mutex mutex;
    std::array<CfbGpuMorphSample, 16> samples{};
    size_t next{};
    std::atomic<bool> enabled{true};
    std::atomic<bool> available{false};
};

inline MorphSamples& Samples() {
    static MorphSamples samples;
    return samples;
}

struct TargetUse {
    uint64_t address{}, label{}, tick{}, serial{};
    bool retired{};
};

struct TargetSnapshot {
    std::array<TargetUse, 2> latest{};
    uint64_t submitted{}, retired{}, rejected{};
};

class TargetRetirement {
public:
    template <typename Scheduler>
    void Note(Scheduler& scheduler, const CfbGpuEngineSample& engine, int64_t context,
              uint64_t label, uint64_t address) {
        const bool matched = address && label && engine.labels_valid && context >= 0 &&
                             context < static_cast<int64_t>(std::size(engine.label_addresses)) &&
                             engine.label_addresses[0] != engine.label_addresses[1] &&
                             engine.label_addresses[context] == label;
        if (!matched) {
            std::scoped_lock lock{state->mutex};
            ++state->snapshot.rejected;
            return;
        }

        uint64_t serial;
        {
            std::scoped_lock lock{state->mutex};
            serial = ++state->snapshot.submitted;
            state->snapshot.latest[context] =
                TargetUse{address, label, scheduler.CurrentTick(), serial, false};
        }
        scheduler.DeferOperation([state = state, context, serial] {
            std::scoped_lock lock{state->mutex};
            ++state->snapshot.retired;
            auto& target = state->snapshot.latest[context];
            if (target.serial == serial) target.retired = true;
        });
    }

    TargetSnapshot Snapshot() const {
        std::scoped_lock lock{state->mutex};
        return state->snapshot;
    }

private:
    struct State {
        std::mutex mutex;
        TargetSnapshot snapshot{};
    };
    std::shared_ptr<State> state = std::make_shared<State>();
};

inline TargetRetirement& Targets() {
    static TargetRetirement retirement;
    return retirement;
}

struct Observation {
    uint64_t label{};
    unsigned context{};
    uint32_t engine_frame{};
    CfbGpuMorphSample morph{};
    Range vertex{}, index{};
    bool shader_binding{};
};

class Probe {
public:
    void BeginDraw() { candidate = {}; }

    void BindVertex(Range range, MorphSamples& samples, bool shader_binding = false) {
        if (matched.vertex.size || candidate.vertex.size) return;
        const auto morph = samples.Find(range);
        if (!morph.descriptor) return;
        candidate.morph = morph;
        candidate.vertex = range;
        candidate.shader_binding = shader_binding;
    }

    void BindIndex(Range range) {
        if (candidate.vertex.size) candidate.index = range;
    }

    void DrawRecorded() { if (candidate.vertex.size) matched = candidate; }

    void Label(uint64_t address, const CfbGpuEngineSample& engine, MorphSamples& samples) {
        if (!engine.labels_valid || !address || engine.label_addresses[0] == engine.label_addresses[1]) return;
        for (unsigned i = 0; i < pending.size(); ++i) {
            if (engine.label_addresses[i] != address) continue;
            const auto draw = std::exchange(matched, {});
            ++labels;
            if (matched_reports == 12) return;
            auto observation = draw;
            if (draw.vertex.size) {
                if (matched_reports && labels - last_match < 90) return;
                last_match = labels;
                if (++matched_reports == 12) samples.Stop();
            } else {
                if (labels % 180 != 0 || missed_reports == 4) return;
                observation.morph = samples.Latest();
                if (!observation.morph.descriptor) return;
                ++missed_reports;
            }
            observation.label = address;
            observation.context = i;
            observation.engine_frame = engine.frame_count;
            pending[i] = observation;
            return;
        }
    }

    template <typename Scheduler, typename OnComplete>
    void RetireOnFlush(Scheduler& scheduler, OnComplete on_complete) {
        for (auto& queued : pending) {
            if (!queued.label) continue;
            const auto observation = std::exchange(queued, {});
            const auto tick = scheduler.CurrentTick();
            scheduler.DeferOperation([observation, tick, on_complete] { on_complete(observation, tick); });
        }
    }

private:
    Observation candidate{}, matched{};
    std::array<Observation, 2> pending{};
    unsigned labels{}, last_match{}, matched_reports{}, missed_reports{};
};

} // namespace CfbNativeContext
