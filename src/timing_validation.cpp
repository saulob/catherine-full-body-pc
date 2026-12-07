#include "timing_validation.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <mutex>
#include <sstream>
#include <string>

namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;
constexpr unsigned kLimit = 64, kSamples = 24, kMinimum = 3;
constexpr double kOriginalTickMs = 1000.0 / 30.0;
// Formats 2 and 3 predate the PS4 reciprocal estimates and the gameplay identifier: never an original.
constexpr char kFormat[] = "CFB-TIMING-4";
// The puzzle mechanics a baseline was measured with; raise the revision when a correction changes them at 30 FPS.
constexpr char kPs4Gameplay[] = "ps4-estimates.r1", kHostGameplay[] = "host-estimates";
constexpr auto kMaxAge = std::chrono::hours{24 * 90};
constexpr const char* kBehaviors[] = {
    "Walking", "Climbing", "Descending", "Pushing", "Pulling", "Hanging", "Releasing a ledge", "Falling",
    "Landing", "Block movement (reservation to commit)", "Block collapse", "Enemy movement",
    "Enemy attack preparation", "Boss action",
    "SYNC waits", "SCR_TIME", "GET_TIME", "IFTIME_START", "Event duration", "Puzzle timer", "Input repeat",
    "Animation timing", "Camera timing", "Hanging movement", "Climbing up from a ledge",
};
constexpr const char* kStatus[] = {"UNVERIFIED", "INSUFFICIENT DATA", "PASS", "TOO FAST", "TOO SLOW", "INCONSISTENT"};
static_assert(std::size(kBehaviors) == CFB_TIMING_BEHAVIORS);

// Behavior, stage, floor, difficulty, actor class, action, variant and conditions.
using Key = std::array<uint32_t, 8>;
struct Value {
    double ms, world;
    uint32_t ticks;
    std::chrono::seconds::rep collected;
};
struct Group {
    Key key{};
    std::array<Value, kSamples> values{};
    unsigned count = 0, next = 0;
    CfbActionSample latest{};

    void Add(Value value) {
        values[next] = value;
        next = (next + 1) % kSamples;
        count = std::min(count + 1, kSamples);
    }
};
struct Groups {
    std::array<Group, kLimit> groups{};
    unsigned count = 0;

    Group* Find(const Key& key) {
        const auto end = groups.begin() + count;
        const auto it = std::find_if(groups.begin(), end, [&](const Group& group) { return group.key == key; });
        return it != end ? &*it : nullptr;
    }

    Group* Insert(const Key& key) {
        if (auto* group = Find(key)) return group;
        if (count == kLimit) return nullptr;
        auto& group = groups[count++];
        group.key = key;
        return &group;
    }
};

struct Stats {
    double median, minimum, maximum;
    double Range() const { return maximum - minimum; }
};

template <typename Field>
Stats Measure(const Group& group, Field field) {
    if (!group.count) return {};
    std::array<double, kSamples> sorted;
    for (unsigned i = 0; i < group.count; ++i) sorted[i] = field(group.values[i]);
    std::sort(sorted.begin(), sorted.begin() + group.count);
    return {(sorted[(group.count - 1) / 2] + sorted[group.count / 2]) * 0.5, sorted[0], sorted[group.count - 1]};
}

double Duration(const Value& value) { return value.ms; }
double Ticks(const Value& value) { return value.ticks; }
double Displacement(const Value& value) { return value.world; }

enum class Load { Missing, Compatible, Incompatible, Stale, Corrupt, Unavailable };
struct Session {
    Groups original, current;
    std::array<std::array<unsigned, CFB_SAMPLE_REASONS>, CFB_TIMING_BEHAVIORS> rejected{};
    fs::path file;
    std::string build, fingerprint, gameplay, withheld;
    uint64_t start = 0;
    std::chrono::seconds::rep collected = 0;
    int requested = 30;
    Load load = Load::Unavailable;
    unsigned overflow = 0;
    bool finished = true;
};
Session session;
std::mutex session_mutex;

auto UnixSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch());
}

bool Valid(const Value& value) {
    return value.ms > 0 && value.ms <= 60000 && value.world >= 0 && value.world <= 100000 && value.ticks <= 7200;
}

// Any revision of the format: another one is incompatible, anything else is damaged.
bool BaselineHeader(const std::string& format) {
    constexpr char kPrefix[] = "CFB-TIMING-";
    constexpr size_t kLength = sizeof(kPrefix) - 1;
    return format.size() > kLength && format.compare(0, kLength, kPrefix) == 0 &&
           format.find_first_not_of("0123456789", kLength) == std::string::npos;
}

Load ReadBaseline(Session& s) {
    std::error_code ec;
    const auto type = fs::symlink_status(s.file, ec).type();
    if (type == fs::file_type::not_found) return Load::Missing;
    if (ec || type != fs::file_type::regular) return Load::Unavailable;
    const auto length = fs::file_size(s.file, ec);
    if (ec) return ec == std::errc::no_such_file_or_directory ? Load::Missing : Load::Unavailable;
    if (length == 0 || length > 128 * 1024) return Load::Corrupt;
    std::ifstream in(s.file, std::ios::binary);
    in.imbue(std::locale::classic());
    if (!in) return Load::Unavailable;
    std::string format, build, fingerprint, gameplay;
    if (!(in >> format) || !BaselineHeader(format)) return Load::Corrupt;
    if (format != kFormat) return Load::Incompatible;
    std::chrono::seconds::rep timestamp;
    unsigned groups;
    if (!(in >> build >> fingerprint >> gameplay >> timestamp >> groups) || groups > kLimit || timestamp <= 0)
        return Load::Corrupt;
    if (build != s.build || fingerprint != s.fingerprint || gameplay != s.gameplay) return Load::Incompatible;
    const auto now = UnixSeconds();
    const auto then = std::chrono::seconds{timestamp};
    if (then > now || now - then > kMaxAge) return Load::Stale;
    Groups parsed;
    for (unsigned i = 0; i < groups; ++i) {
        Key key;
        for (auto& field : key) {
            if (!(in >> field)) return Load::Corrupt;
        }
        unsigned count;
        Stats recorded;
        double recorded_ticks;
        if (key[0] >= CFB_TIMING_BEHAVIORS || key[3] == UINT32_MAX ||
            !(in >> count >> recorded.median >> recorded.minimum >> recorded.maximum >> recorded_ticks) ||
            !count || count > kSamples || parsed.Find(key))
            return Load::Corrupt;
        auto& group = *parsed.Insert(key);
        Group stored;
        for (unsigned j = 0; j < count; ++j) {
            Value value;
            if (!(in >> value.ms >> value.world >> value.ticks >> value.collected) || !Valid(value) ||
                value.collected <= 0 || value.collected > timestamp)
                return Load::Corrupt;
            stored.Add(value);
            if (now - std::chrono::seconds{value.collected} <= kMaxAge) group.Add(value);
        }
        const auto measured = Measure(stored, Duration);
        const auto same = [](double a, double b) { return std::abs(a - b) <= 1e-6; };
        if (!same(recorded.median, measured.median) || !same(recorded.minimum, measured.minimum) ||
            !same(recorded.maximum, measured.maximum) || recorded_ticks != Measure(stored, Ticks).median)
            return Load::Corrupt;
    }
    in >> std::ws;
    if (!in.eof()) return Load::Corrupt;
    for (unsigned i = 0; i < parsed.count; ++i) {
        const auto& group = parsed.groups[i];
        if (group.count) *s.original.Insert(group.key) = group;
    }
    return groups && !s.original.count ? Load::Stale : Load::Compatible;
}

bool SaveBaseline(const Session& s) {
    auto temp = s.file;
    temp += "." + std::to_string(s.start) + ".tmp";
    std::error_code ec;
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.imbue(std::locale::classic());
        out << kFormat << ' ' << s.build << ' ' << s.fingerprint << ' ' << s.gameplay << ' ' << UnixSeconds().count() << ' '
            << s.original.count << '\n' << std::setprecision(12);
        for (unsigned i = 0; i < s.original.count; ++i) {
            const auto& group = s.original.groups[i];
            for (const auto field : group.key) out << field << ' ';
            const auto duration = Measure(group, Duration);
            out << group.count << ' ' << duration.median << ' ' << duration.minimum << ' ' << duration.maximum
                << ' ' << Measure(group, Ticks).median;
            for (unsigned j = 0; j < group.count; ++j) {
                const auto& value = group.values[(group.next + kSamples - group.count + j) % kSamples];
                out << ' ' << value.ms << ' ' << value.world << ' ' << value.ticks << ' ' << value.collected;
            }
            out << '\n';
        }
        out.close();
        if (!out) {
            fs::remove(temp, ec);
            return false;
        }
    }
    fs::rename(temp, s.file, ec);
    if (!ec) return true;
    fs::remove(temp, ec);
    return false;
}

CfbTimingComparison Compare(const Group* original, const Group& current) {
    CfbTimingComparison comparison{};
    comparison.current_count = current.count;
    const auto active = Measure(current, Duration);
    comparison.current_ms = active.median;
    comparison.current_range_ms = active.Range();
    comparison.current_ticks = Measure(current, Ticks).median;
    comparison.current_world = Measure(current, Displacement).median;
    if (original) {
        comparison.original_count = original->count;
        const auto baseline = Measure(*original, Duration);
        comparison.original_ms = baseline.median;
        comparison.original_range_ms = baseline.Range();
        comparison.original_ticks = Measure(*original, Ticks).median;
        comparison.original_world = Measure(*original, Displacement).median;
    }
    return comparison;
}

} // namespace

uint64_t cfb_validation_now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

void cfb_validation_start(const char* user_dir, const char* build, const char* fingerprint, int requested,
                          int ps4_estimates) {
    const std::scoped_lock lock(session_mutex);
    session = {};
    session.start = cfb_validation_now_ns();
    session.collected = UnixSeconds().count();
    session.finished = false;
    session.build = build ? build : "unknown";
    session.fingerprint = fingerprint ? fingerprint : "";
    session.gameplay = ps4_estimates ? kPs4Gameplay : kHostGameplay;
    if (!ps4_estimates) session.withheld = "the processor's RSQRTPS/RCPPS results are not the PS4's";
    session.requested = requested;
    if (!user_dir || !*user_dir || session.fingerprint.empty() ||
        session.build.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos)
        return;
    std::error_code ec;
    const auto directory = fs::canonical(fs::u8path(user_dir), ec);
    if (ec || !fs::is_directory(directory, ec)) return;
    session.file = directory / ("timing-baseline-" + session.build + ".txt");
    session.load = ReadBaseline(session);
}

void cfb_validation_withhold_baseline(const char* reason) {
    const std::scoped_lock lock(session_mutex);
    if (!session.finished) session.withheld = reason && *reason ? reason : "withheld";
}

int cfb_validation_contiguous(const CfbActionPoint* previous, const CfbActionPoint* now, unsigned cadence) {
    return previous->actor == now->actor && previous->actor_class == now->actor_class && previous->scene == now->scene &&
           previous->stage == now->stage && previous->floor == now->floor && previous->difficulty == now->difficulty &&
           now->ns >= previous->ns && now->ns - previous->ns <= 120000000 &&
           uint32_t(now->frame - previous->frame) <= cadence && now->rendered >= previous->rendered;
}

int cfb_validation_wait_contiguous(const CfbActionPoint* previous, const CfbActionPoint* now,
                                   uint32_t previous_pc, uint32_t pc, uint32_t previous_wait, uint32_t wait) {
    return cfb_validation_contiguous(previous, now, 1) && now->frame != previous->frame && previous_pc == pc &&
           wait > 0 && wait - 1 == previous_wait;
}

CfbSampleReason cfb_validation_movement_boundary(CfbActionSample* a, const CfbActionPoint* previous,
                                                 const CfbActionPoint* end, uint32_t state_mask, uint32_t counter) {
    if (counter || (end->state & state_mask) || !cfb_validation_contiguous(previous, end, 0))
        return CFB_SAMPLE_INTERRUPTED;
    const int64_t x = int64_t(end->cell[0]) - a->first.cell[0], y = int64_t(end->cell[1]) - a->first.cell[1],
                  z = int64_t(end->cell[2]) - a->first.cell[2];
    const bool horizontal = (x == 0 && (z == -1 || z == 1)) || (z == 0 && (x == -1 || x == 1));
    if (!horizontal || (a->behavior == CFB_TIMING_WALK ? y != 0 : y != 1 && y != -1))
        return CFB_SAMPLE_DISCONTINUITY;
    if (y == -1) a->behavior = CFB_TIMING_DESCEND;
    a->variant = uint32_t((x + 1) | ((y + 1) << 2) | ((z + 1) << 4));
    a->last = *end;
    // The completion step can replace the track after committing movement.
    if (a->first.animation_slot && a->first.animation_slot == previous->animation_slot &&
        a->first.animation_clip == previous->animation_clip && previous->animation_time > a->first.animation_time)
        a->animation_advance = previous->animation_time - a->first.animation_time;
    return CFB_SAMPLE_COMPLETE;
}

void cfb_validation_reject(CfbTimingBehavior behavior, CfbSampleReason reason) {
    const std::scoped_lock lock(session_mutex);
    if (!session.finished && behavior < CFB_TIMING_BEHAVIORS && reason > CFB_SAMPLE_COMPLETE &&
        reason < CFB_SAMPLE_REASONS)
        ++session.rejected[behavior][reason];
}

CfbSampleReason cfb_validation_record(const CfbActionSample* sample) {
    const auto& a = *sample;
    if (a.behavior >= CFB_TIMING_BEHAVIORS) return CFB_SAMPLE_UNREADABLE;
    const auto& first = a.first;
    const auto& last = a.last;
    const double world = a.has_position
        ? std::hypot(double(last.world[0]) - first.world[0], double(last.world[1]) - first.world[1],
                     double(last.world[2]) - first.world[2])
        : 0;
    Value value{double(last.ns - first.ns) * 1e-6, world, a.authored_ticks, 0};
    if (!Valid(value) || last.ns <= first.ns || last.rendered < first.rendered || last.scene != first.scene ||
        last.actor != first.actor || last.actor_class != first.actor_class || last.stage != first.stage ||
        last.floor != first.floor || last.difficulty != first.difficulty ||
        (a.has_position && (world <= 0 || world > 300))) {
        cfb_validation_reject(a.behavior, CFB_SAMPLE_DISCONTINUITY);
        return CFB_SAMPLE_DISCONTINUITY;
    }
    const Key key{a.behavior, first.stage, first.floor, first.difficulty, first.actor_class, a.action, a.variant,
                  a.condition};
    const std::scoped_lock lock(session_mutex);
    if (session.finished) return CFB_SAMPLE_INTERRUPTED;
    value.collected = session.collected;
    if (auto* group = session.current.Insert(key)) {
        group->Add(value);
        group->latest = a;
    } else {
        ++session.overflow;
    }
    return CFB_SAMPLE_COMPLETE;
}

CfbTimingStatus cfb_validation_classify(const CfbTimingComparison* c) {
    if (c->original_count < kMinimum || c->current_count < kMinimum || c->original_ms <= 0 || c->current_ms <= 0)
        return CFB_VALIDATION_INSUFFICIENT;
    const double quantization = kOriginalTickMs + 0.5;
    const double variability = std::max(c->original_range_ms, c->current_range_ms);
    if (variability > std::max(2 * quantization, 0.25 * c->original_ms)) return CFB_VALIDATION_INCONSISTENT;
    const double delta = c->current_ms - c->original_ms;
    const double tolerance = std::max(quantization, 0.5 * (c->original_range_ms + c->current_range_ms));
    if (std::abs(c->current_world - c->original_world) > 5) return CFB_VALIDATION_INCONSISTENT;
    if (delta > tolerance) return CFB_VALIDATION_SLOW;
    if (delta < -tolerance) return CFB_VALIDATION_FAST;
    if (std::abs(c->original_ticks - c->current_ticks) > 1) return CFB_VALIDATION_INCONSISTENT;
    return CFB_VALIDATION_PASS;
}

size_t cfb_validation_finish(char* out, size_t size) {
    if (!out || !size) return 0;
    const std::scoped_lock lock(session_mutex);
    if (session.finished) return 0;
    session.finished = true;
    std::ostringstream report;
    report.imbue(std::locale::classic());
    report << std::fixed << std::setprecision(2);
    constexpr const char* baseline[] = {"missing", "compatible", "incompatible", "stale", "corrupt", "unavailable"};
    const bool capture = session.requested == 30;
    report << "Build: " << session.build << " | Gameplay: " << session.gameplay
           << " | Baseline compatibility: " << baseline[static_cast<int>(session.load)]
           << (capture ? " | Original 30 FPS capture" : "") << '\n';
    unsigned regressions = 0, unverified = 0, insufficient = 0, passed = 0, inconsistent = 0, saved = 0;
    for (unsigned behavior = 0; behavior < CFB_TIMING_BEHAVIORS; ++behavior) {
        unsigned variants = 0;
        for (unsigned i = 0; i < session.current.count; ++i) {
            const auto& group = session.current.groups[i];
            if (group.key[0] != behavior) continue;
            ++variants;
            const auto& a = group.latest;
            const bool comparable = group.key[3] != UINT32_MAX;
            const auto comparison = Compare(comparable ? session.original.Find(group.key) : nullptr, group);
            const auto status = !comparable ? CFB_VALIDATION_UNVERIFIED
                : capture ? CFB_VALIDATION_INSUFFICIENT : cfb_validation_classify(&comparison);
            if (capture && comparable && session.load != Load::Unavailable && session.withheld.empty()) {
                if (auto* original = session.original.Insert(group.key)) {
                    for (unsigned j = 0; j < group.count; ++j)
                        original->Add(group.values[(group.next + kSamples - group.count + j) % kSamples]);
                    ++saved;
                } else {
                    ++session.overflow;
                }
            }
            if (!capture || !comparable || group.count < kMinimum) {
                switch (status) {
                case CFB_VALIDATION_PASS: ++passed; break;
                case CFB_VALIDATION_INSUFFICIENT: ++insufficient; break;
                case CFB_VALIDATION_UNVERIFIED: ++unverified; break;
                case CFB_VALIDATION_INCONSISTENT: ++inconsistent; break;
                case CFB_VALIDATION_FAST:
                case CFB_VALIDATION_SLOW: ++regressions; break;
                }
            }
            report << kBehaviors[behavior] << ": " << (capture && comparable ? "BASELINE SAMPLE" : kStatus[status])
                   << " | Stage " << a.first.stage << '/' << a.first.floor << " | difficulty ";
            if (comparable) report << a.first.difficulty;
            else report << "unknown";
            report << " | action 0x" << std::hex << a.action << " variant 0x" << a.variant << " class 0x"
                   << a.first.actor_class << std::dec << " | current " << comparison.current_ms << " ms (range "
                   << comparison.current_range_ms << "), " << comparison.current_ticks << " authored ticks, "
                   << comparison.current_world << " world units, n=" << comparison.current_count;
            if (comparison.original_count)
                report << " | original " << comparison.original_ms << " ms (range " << comparison.original_range_ms
                       << "), " << comparison.original_ticks << " authored ticks, " << comparison.original_world
                       << " world units, n=" << comparison.original_count << " | speed "
                       << comparison.original_ms / comparison.current_ms << "x (duration "
                       << 100 * (comparison.current_ms / comparison.original_ms - 1) << "%)";
            report << " | confidence " << (status == CFB_VALIDATION_PASS || status == CFB_VALIDATION_FAST ||
                status == CFB_VALIDATION_SLOW ? "comparable" : "limited") << '\n';
            if (a.has_position || a.first.state || a.first.state2) {
                report << "  Latest completion: actor 0x" << std::hex << a.first.actor << " state 0x" << a.first.state
                       << "/0x" << a.first.state2 << " -> 0x" << a.last.state << "/0x" << a.last.state2 << std::dec
                       << " | session " << (a.first.ns - session.start) * 1e-6 << " -> "
                       << (a.last.ns - session.start) * 1e-6 << " ms | native ticks "
                       << uint32_t(a.last.frame - a.first.frame) << " | rendered frames "
                       << a.last.rendered - a.first.rendered << " | grid (" << a.first.cell[0] << ',' << a.first.cell[1]
                       << ',' << a.first.cell[2] << ") -> (" << a.last.cell[0] << ',' << a.last.cell[1] << ','
                       << a.last.cell[2] << ')';
                if (a.animation_advance > 0)
                    report << " | track advance " << a.animation_advance * 1000 << " ms of "
                           << a.first.animation_length * 1000 << " ms";
                else report << " | track advancement unverified";
                report << '\n';
            }
        }
        if (!variants) {
            report << kBehaviors[behavior] << ": UNVERIFIED\n";
            ++unverified;
        }
    }
    unsigned invalid = 0;
    for (unsigned reason = 1; reason < CFB_SAMPLE_REASONS; ++reason) {
        unsigned count = 0;
        for (const auto& rejected : session.rejected) count += rejected[reason];
        invalid += count;
        if (count) {
            constexpr const char* reasons[] = {"complete", "interrupted", "discontinuity", "pause or slow motion",
                                               "unreadable", "open at exit"};
            report << "Invalidated (" << reasons[reason] << "): " << count << '\n';
        }
    }
    if (saved) report << "Baseline persistence: " << (SaveBaseline(session) ? "saved" : "write failed") << '\n';
    else if (capture && !session.withheld.empty())
        report << "Baseline persistence: withheld (" << session.withheld << "); the stored baseline is unchanged\n";
    if (session.overflow) report << "Unrecorded groups (storage limit): " << session.overflow << '\n';
    report << "Overall result: " << (regressions ? "TIMING REGRESSION OBSERVED" : inconsistent ? "INCONSISTENT"
        : capture ? "BASELINE CAPTURE" : passed ? "PARTIAL VALIDATION" : "INSUFFICIENT DATA")
           << " | Confirmed regressions: " << regressions << " | Unverified behaviors/variants: " << unverified
           << " | Insufficient sample groups: " << insufficient << " | Invalidated samples: " << invalid << '\n';
    const int written = std::snprintf(out, size, "%s", report.str().c_str());
    return written > 0 ? std::min(size_t(written), size - 1) : 0;
}
