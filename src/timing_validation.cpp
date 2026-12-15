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
#include <memory>
#include <mutex>
#include <new>
#include <sstream>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;
constexpr unsigned kLimit = 256, kSamples = 24, kMinimum = 3;
// A full baseline: every group with every sample.
constexpr uint64_t kLargestBaseline = 1024 * 1024;
constexpr double kOriginalTickMs = 1000.0 / 30.0;
// Formats 2 and 3 predate the PS4 reciprocal estimates and the gameplay identifier: never an original. Format 4 is
// format 5 without the interface shape of each value.
constexpr char kFormat[] = "CFB-TIMING-5", kUnshapedFormat[] = "CFB-TIMING-4";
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
constexpr const char* kStatus[] = {"UNVERIFIED", "INSUFFICIENT DATA", "PASS", "TOO FAST", "TOO SLOW", "INCONSISTENT",
                                   "MISMATCH"};
constexpr const char* kNamedStatus[] = {"UNVERIFIED", "INSUFFICIENT DATA", "PASS", "FAST", "SLOW",
                                        "INSUFFICIENT DATA", "MISMATCH"};
static_assert(std::size(kBehaviors) == CFB_TIMING_BEHAVIORS);

// Behavior, stage, floor, difficulty, actor class, action, variant and conditions.
using Key = std::array<uint32_t, 8>;
struct Value {
    double ms, world;
    uint32_t ticks;
    std::chrono::seconds::rep collected;
    bool shaped = false;
    std::array<float, 3> shape{};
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
        group = {};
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

bool Shaped(const Group& group) {
    if (!group.count) return false;
    for (unsigned i = 0; i < group.count; ++i)
        if (!group.values[i].shaped) return false;
    return true;
}

void MeasureShape(const Group& group, double (&out)[3]) {
    for (unsigned k = 0; k < 3; ++k) out[k] = Measure(group, [k](const Value& v) { return double(v.shape[k]); }).median;
}

struct Catalog {
    const CfbNamedTiming* entries = nullptr;
    size_t count = 0;
    uint32_t schema = 0;

    const CfbNamedTiming* Match(const Key& key) const {
        for (size_t i = 0; i < count; ++i) {
            const auto& e = entries[i];
            if (key[0] == e.behavior && key[5] >= e.action && key[5] <= e.action_last &&
                (e.variant == CFB_NAMED_ANY_VARIANT || key[6] == e.variant))
                return &e;
        }
        return nullptr;
    }

    bool Covers(uint32_t behavior) const {
        for (size_t i = 0; i < count; ++i)
            if (entries[i].behavior == behavior) return true;
        return false;
    }

    // The condition a stored group must carry to be compared: its entry's revision, or the schema.
    uint32_t Condition(const Key& key) const {
        const auto* e = Match(key);
        return e && e->condition ? e->condition : schema;
    }
};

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
Catalog catalog;
CfbNamedActivityFn catalog_activity = nullptr;
CfbReportSectionFn report_section = nullptr;
const char* const* screen_names = nullptr;
size_t screen_count = 0;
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
    if (length == 0 || length > kLargestBaseline) return Load::Corrupt;
    std::ifstream in(s.file, std::ios::binary);
    in.imbue(std::locale::classic());
    if (!in) return Load::Unavailable;
    std::string format, build, fingerprint, gameplay;
    if (!(in >> format) || !BaselineHeader(format)) return Load::Corrupt;
    if (format != kFormat && format != kUnshapedFormat) return Load::Incompatible;
    const bool shaped = format == kFormat;
    std::chrono::seconds::rep timestamp;
    unsigned groups;
    if (!(in >> build >> fingerprint >> gameplay >> timestamp >> groups) || groups > kLimit || timestamp <= 0)
        return Load::Corrupt;
    if (build != s.build || fingerprint != s.fingerprint || gameplay != s.gameplay) return Load::Incompatible;
    const auto now = UnixSeconds();
    const auto then = std::chrono::seconds{timestamp};
    if (then > now || now - then > kMaxAge) return Load::Stale;
    const auto held = std::make_unique<Groups>();
    Groups& parsed = *held;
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
            if (shaped) {
                int flag;
                if (!(in >> flag >> value.shape[0] >> value.shape[1] >> value.shape[2]) || (flag != 0 && flag != 1) ||
                    !std::all_of(value.shape.begin(), value.shape.end(), [](float v) { return std::isfinite(v); }))
                    return Load::Corrupt;
                value.shaped = flag;
            }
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
                out << ' ' << value.ms << ' ' << value.world << ' ' << value.ticks << ' ' << value.collected << ' '
                    << int(value.shaped) << ' ' << value.shape[0] << ' ' << value.shape[1] << ' ' << value.shape[2];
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
        comparison.shaped = Shaped(*original) && Shaped(current);
        if (comparison.shaped) {
            MeasureShape(*original, comparison.original_shape);
            MeasureShape(current, comparison.current_shape);
        }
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
    // Rebuilt in place: a Session temporary would take 750 KB of stack.
    std::destroy_at(&session);
    ::new (static_cast<void*>(&session)) Session();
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
    if (a.has_shape) {
        if (!std::isfinite(a.shape[0]) || !std::isfinite(a.shape[1]) || !std::isfinite(a.shape[2])) {
            cfb_validation_reject(a.behavior, CFB_SAMPLE_UNREADABLE);
            return CFB_SAMPLE_UNREADABLE;
        }
        value.shaped = true;
        value.shape = {a.shape[0], a.shape[1], a.shape[2]};
    }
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


// As cfb_validation_classify, but a named timing whose duration agrees and whose drawn shape or update count does not
// is a mismatch: the game updated it differently.
CfbTimingStatus cfb_validation_classify_named(const CfbTimingComparison* c, uint32_t flags) {
    auto duration = *c;
    duration.current_ticks = duration.original_ticks;
    const auto status = cfb_validation_classify(&duration);
    if (status != CFB_VALIDATION_PASS) return status;
    const bool ticks = std::abs(c->original_ticks - c->current_ticks) > 1;
    if (!(flags & CFB_NAMED_SHAPE) || !c->shaped) return ticks ? CFB_VALIDATION_MISMATCH : CFB_VALIDATION_PASS;
    const double share = flags & (CFB_NAMED_CYCLE | CFB_NAMED_DURATION) ? 0.12 : 0.5;
    if (std::abs(c->current_shape[0] - c->original_shape[0]) > share) return CFB_VALIDATION_MISMATCH;
    const double span = std::abs(c->original_shape[2] - c->original_shape[1]);
    const double scale = std::max(std::abs(c->original_shape[1]), std::abs(c->original_shape[2]));
    const double visual = std::max({0.02, 0.1 * span, 0.01 * scale});
    for (unsigned k = 1; k < 3; ++k)
        if (std::abs(c->current_shape[k] - c->original_shape[k]) > visual) return CFB_VALIDATION_MISMATCH;
    return ticks ? CFB_VALIDATION_MISMATCH : CFB_VALIDATION_PASS;
}

void cfb_validation_set_catalog(const CfbNamedTiming* entries, size_t count, uint32_t schema) {
    const std::scoped_lock lock(session_mutex);
    catalog = {entries, entries ? count : 0, schema};
}

void cfb_validation_set_activity(CfbNamedActivityFn activity) {
    const std::scoped_lock lock(session_mutex);
    catalog_activity = activity;
}

void cfb_validation_set_screens(const char* const* names, size_t count) {
    const std::scoped_lock lock(session_mutex);
    screen_names = names;
    screen_count = names ? count : 0;
}

void cfb_validation_set_section(CfbReportSectionFn section) {
    const std::scoped_lock lock(session_mutex);
    report_section = section;
}

namespace {

struct Tally {
    unsigned regressions = 0, unverified = 0, insufficient = 0, passed = 0, inconsistent = 0;
    // The named timings by what the session could say about them.
    unsigned approved = 0, not_exercised = 0, observed = 0, short_baseline = 0, preliminary = 0, rejected = 0,
             failures = 0, defects = 0;

    void Add(CfbTimingStatus status, bool named) {
        switch (status) {
        case CFB_VALIDATION_PASS: ++passed; break;
        case CFB_VALIDATION_INSUFFICIENT: ++insufficient; break;
        case CFB_VALIDATION_UNVERIFIED: ++unverified; break;
        case CFB_VALIDATION_INCONSISTENT: ++(named ? insufficient : inconsistent); break;
        case CFB_VALIDATION_FAST:
        case CFB_VALIDATION_SLOW:
        case CFB_VALIDATION_MISMATCH: ++regressions; break;
        }
    }
};

void ReportReason(std::ostringstream& report, CfbTimingStatus status, const CfbTimingComparison& c, bool capture) {
    if (capture) {
        report << "30 FPS original sample";
        return;
    }
    switch (status) {
    case CFB_VALIDATION_PASS: report << "within tolerance of the 30 FPS original"; break;
    case CFB_VALIDATION_FAST: report << "shorter than the 30 FPS original beyond tolerance"; break;
    case CFB_VALIDATION_SLOW: report << "longer than the 30 FPS original beyond tolerance"; break;
    case CFB_VALIDATION_INCONSISTENT: report << "inconsistent samples"; break;
    case CFB_VALIDATION_MISMATCH:
        report << "updates or shape differ: original " << c.original_ticks << " ticks, current " << c.current_ticks
               << " ticks; shape original " << c.original_shape[0] << '/' << c.original_shape[1] << '/'
               << c.original_shape[2] << ", current " << c.current_shape[0] << '/' << c.current_shape[1] << '/'
               << c.current_shape[2];
        break;
    case CFB_VALIDATION_UNVERIFIED: report << "not comparable"; break;
    case CFB_VALIDATION_INSUFFICIENT:
        if (!c.original_count) report << "no 30 FPS original";
        else report << "fewer than " << kMinimum << " samples (original " << c.original_count << ", current "
                    << c.current_count << ')';
        if (c.original_count && c.current_count && c.current_count < kMinimum) report << "; preliminary observation";
        else if (c.original_count && c.original_count < kMinimum) report << "; insufficient 30 FPS baseline";
        break;
    }
}

constexpr const char* kActivityStatus[] = {"UNVERIFIED", "NOT EXERCISED", "OBSERVED WITHOUT COMPLETE SAMPLES",
                                           "REJECTED SAMPLES", "INSTRUMENTATION FAILURE", "INSUFFICIENT DATA",
                                           "REPEAT DEFECT"};

void ReportNamed(std::ostringstream& report, const CfbNamedTiming& e, const Group& group,
                 const CfbTimingComparison& c, CfbTimingStatus status, bool capture, const CfbNamedActivity& seen) {
    const auto& a = group.latest;
    report << e.name;
    if (e.action_last != e.action) report << " [caller 0x" << std::hex << group.key[5] - e.action << std::dec << ']';
    if (e.variant == CFB_NAMED_ANY_VARIANT && group.key[6])
        report << " [variant 0x" << std::hex << group.key[6] << std::dec << ']';
    if ((e.flags & CFB_NAMED_SCREENS) && group.key[1] < screen_count && group.key[2] < screen_count)
        report << " [" << screen_names[group.key[1]] << " -> " << screen_names[group.key[2]] << ']';
    report << ": " << (capture ? "BASELINE SAMPLE" : kNamedStatus[status]);
    if (c.original_count) report << " | original " << c.original_ms << " ms";
    else report << " | original none";
    report << " | current " << c.current_ms << " ms";
    if (c.original_count && c.original_ms > 0 && c.current_ms > 0)
        report << " | " << std::showpos << 100 * (c.current_ms / c.original_ms - 1) << std::noshowpos
               << "% | speed " << c.original_ms / c.current_ms << 'x';
    const auto range = Measure(group, Duration);
    report << " | samples " << c.current_count << " (median " << range.median << ", min " << range.minimum
           << ", max " << range.maximum << ')';
    const double elapsed = double(a.last.ns - a.first.ns) * 1e-9;
    if (elapsed > 0) report << " | FPS " << double(a.last.rendered - a.first.rendered) / elapsed;
    // Updates of the 30 Hz interface, never engine frames: those differ by rate and are the latest sample's.
    report << " | ticks " << c.current_ticks << " (30 Hz updates)";
    if (a.last.frame != a.first.frame) report << " | engine frames " << uint32_t(a.last.frame - a.first.frame);
    if ((e.flags & CFB_NAMED_CYCLE) && c.current_ms > 0) report << " | " << 1000.0 / c.current_ms << " Hz";
    if (Shaped(group)) {
        double shape[3];
        MeasureShape(group, shape);
        const char* visual = e.visual ? e.visual : "value";
        if (e.flags & CFB_NAMED_CYCLE)
            report << " | duty " << 100 * shape[0] << "% | " << visual << ' ' << shape[1] << ".." << shape[2];
        else if (e.flags & CFB_NAMED_DURATION)
            report << " | curve " << shape[0] << " | " << visual << ' ' << shape[1] << " -> " << shape[2];
        else
            report << " | " << visual << ' ' << shape[0];
    }
    report << " | ";
    ReportReason(report, status, c, capture);
    if (seen.detail[0]) report << " | session: " << seen.detail;
    report << '\n';
}

} // namespace

size_t cfb_validation_finish(char* out, size_t size) {
    if (!out || !size) return 0;
    // The probe's activity is read before the lock: the probe records samples, taking this lock, under its own.
    std::vector<CfbNamedActivity> seen;
    CfbNamedActivityFn activity;
    CfbReportSectionFn section_of;
    {
        const std::scoped_lock lock(session_mutex);
        if (session.finished) return 0;
        seen.resize(catalog.count);
        activity = catalog_activity;
        section_of = report_section;
    }
    if (activity)
        for (size_t e = 0; e < seen.size(); ++e) activity(e, &seen[e]);
    std::string further;
    if (section_of) {
        further.resize(16384);
        further.resize(section_of(further.data(), further.size()));
    }
    const std::scoped_lock lock(session_mutex);
    if (seen.size() != catalog.count) seen.assign(catalog.count, CfbNamedActivity{});
    if (session.finished) return 0;
    session.finished = true;
    std::ostringstream report;
    report.imbue(std::locale::classic());
    report << std::fixed << std::setprecision(2);
    constexpr const char* baseline[] = {"missing", "compatible", "incompatible", "stale", "corrupt", "unavailable"};
    const bool capture = session.requested == 30;
    const bool persist = capture && session.load != Load::Unavailable && session.withheld.empty();
    report << "Build: " << session.build << " | Gameplay: " << session.gameplay
           << " | Baseline compatibility: " << baseline[static_cast<int>(session.load)]
           << (capture ? " | Original 30 FPS capture" : "") << '\n';
    unsigned discarded = 0;
    if (catalog.schema) {
        auto& stored = session.original;
        unsigned kept = 0;
        for (unsigned i = 0; i < stored.count; ++i) {
            const auto& key = stored.groups[i].key;
            if (catalog.Covers(key[0]) && key[7] != catalog.Condition(key)) {
                ++discarded;
                continue;
            }
            if (kept != i) stored.groups[kept] = stored.groups[i];
            ++kept;
        }
        stored.count = kept;
    }
    std::array<CfbTimingComparison, kLimit> comparisons{};
    std::array<CfbTimingStatus, kLimit> statuses{};
    std::array<const CfbNamedTiming*, kLimit> named{};
    for (unsigned i = 0; i < session.current.count; ++i) {
        const auto& group = session.current.groups[i];
        const bool comparable = group.key[3] != UINT32_MAX;
        named[i] = catalog.Match(group.key);
        comparisons[i] = Compare(comparable ? session.original.Find(group.key) : nullptr, group);
        statuses[i] = !comparable ? CFB_VALIDATION_UNVERIFIED
            : capture ? CFB_VALIDATION_INSUFFICIENT
            : named[i] ? cfb_validation_classify_named(&comparisons[i], named[i]->flags)
            : cfb_validation_classify(&comparisons[i]);
    }
    unsigned saved = 0;
    if (persist) {
        for (unsigned i = 0; i < session.current.count; ++i) {
            const auto& group = session.current.groups[i];
            if (group.key[3] == UINT32_MAX) continue;
            if (auto* original = session.original.Insert(group.key)) {
                for (unsigned j = 0; j < group.count; ++j)
                    original->Add(group.values[(group.next + kSamples - group.count + j) % kSamples]);
                ++saved;
            } else {
                ++session.overflow;
            }
        }
    }
    Tally tally;
    for (unsigned behavior = 0; behavior < CFB_TIMING_BEHAVIORS; ++behavior) {
        unsigned variants = 0;
        for (unsigned i = 0; i < session.current.count; ++i) {
            const auto& group = session.current.groups[i];
            if (group.key[0] != behavior || named[i]) continue;
            ++variants;
            const auto& a = group.latest;
            const bool comparable = group.key[3] != UINT32_MAX;
            const auto& comparison = comparisons[i];
            const auto status = statuses[i];
            if (!capture || !comparable || group.count < kMinimum) tally.Add(status, false);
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
        if (!variants && !catalog.Covers(behavior)) {
            report << kBehaviors[behavior] << ": UNVERIFIED\n";
            ++tally.unverified;
        }
    }
    const char* section = nullptr;
    for (size_t e = 0; e < catalog.count; ++e) {
        const auto& entry = catalog.entries[e];
        if (!section || std::string(section) != entry.section) {
            section = entry.section;
            report << section << '\n';
        }
        // The original at 30 FPS cannot break its own repeat: a defect seen there is the telemetry's.
        auto& activity_seen = seen[e];
        if (capture && activity_seen.state == CFB_ACTIVITY_DEFECT) activity_seen.state = CFB_ACTIVITY_INVALID;
        unsigned matched = 0;
        for (unsigned i = 0; i < session.current.count; ++i) {
            if (named[i] != &entry) continue;
            ++matched;
            const auto& group = session.current.groups[i];
            const auto& c = comparisons[i];
            if (!capture || group.count < kMinimum) tally.Add(statuses[i], true);
            if (capture) ++(group.count < kMinimum ? tally.preliminary : tally.approved);
            else if (statuses[i] == CFB_VALIDATION_PASS) ++tally.approved;
            else if (statuses[i] == CFB_VALIDATION_INSUFFICIENT)
                ++(c.current_count < kMinimum ? tally.preliminary : tally.short_baseline);
            ReportNamed(report, entry, group, c, statuses[i], capture, activity_seen);
        }
        if (matched && activity_seen.state == CFB_ACTIVITY_DEFECT) {
            ++tally.regressions;
            ++tally.defects;
        } else if (matched && activity_seen.state == CFB_ACTIVITY_INVALID) {
            ++tally.failures;
        }
        if (!matched) {
            const auto state = activity_seen.state;
            report << entry.name << ": " << kActivityStatus[state] << " | ";
            if (state == CFB_ACTIVITY_UNKNOWN) {
                if (entry.needs) report << "requires " << entry.needs;
                else report << "no samples this session";
                ++tally.unverified;
            } else {
                report << activity_seen.detail;
                switch (state) {
                case CFB_ACTIVITY_NONE: ++tally.not_exercised; ++tally.unverified; break;
                case CFB_ACTIVITY_REJECTED: ++tally.rejected; ++tally.insufficient; break;
                case CFB_ACTIVITY_INVALID: ++tally.failures; ++tally.unverified; break;
                case CFB_ACTIVITY_INSUFFICIENT: ++tally.preliminary; ++tally.insufficient; break;
                case CFB_ACTIVITY_DEFECT: ++tally.defects; ++tally.regressions; break;
                default: ++tally.observed; ++tally.insufficient; break;
                }
            }
            report << '\n';
        }
    }
    if (catalog.count)
        report << "Interface coverage: approved " << tally.approved << " | not exercised " << tally.not_exercised
               << " | observed without complete samples " << tally.observed << " | insufficient baseline "
               << tally.short_baseline << " | preliminary or too few opportunities " << tally.preliminary
               << " | rejected samples " << tally.rejected << " | instrumentation failures " << tally.failures
               << " | repeat defects " << tally.defects << '\n';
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
    if (discarded)
        report << "Baseline migration: " << discarded << " interface groups of an older telemetry schema discarded"
               << (persist ? "" : "; the stored file keeps them until a 30 FPS capture") << '\n';
    if (saved || (persist && discarded))
        report << "Baseline persistence: " << (SaveBaseline(session) ? "saved" : "write failed") << '\n';
    else if (capture && !session.withheld.empty())
        report << "Baseline persistence: withheld (" << session.withheld << "); the stored baseline is unchanged\n";
    if (session.overflow) report << "Unrecorded groups (storage limit): " << session.overflow << '\n';
    report << further;
    report << "Overall result: " << (tally.regressions ? "TIMING REGRESSION OBSERVED" : tally.inconsistent ? "INCONSISTENT"
        : capture ? "BASELINE CAPTURE" : tally.passed ? "PARTIAL VALIDATION" : "INSUFFICIENT DATA")
           << " | Confirmed regressions: " << tally.regressions << " | Unverified behaviors/variants: "
           << tally.unverified << " | Insufficient sample groups: " << tally.insufficient
           << " | Invalidated samples: " << invalid << '\n';
    const int written = std::snprintf(out, size, "%s", report.str().c_str());
    return written > 0 ? std::min(size_t(written), size - 1) : 0;
}
