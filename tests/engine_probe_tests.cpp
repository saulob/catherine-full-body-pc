// Focused tests of the engine probe (src/engine_probe.c) on a synthetic image and a simulated guest memory, its
// vblank timeline (gpu/shim/cfb_engine_timeline.h) on simulated clocks, the flip rate plan of the frame rates above 30 FPS
// (src/frame_timing.c), and the wiring of the hang watchdog's engine rule. No game, no window, no device. When the
// prepared boot image is present, the probe and the plan are also checked against the real executable, read only.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "cfb_engine_timeline.h"
#include "engine_probe.h"
#include "frame_timing.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++g_checks;                                             \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

constexpr char kBuild[] = "CUSA14836-1.00";
constexpr uint64_t kImageSize = 0xd50000;

std::vector<uint8_t> Hex(const char* text) {
    std::vector<uint8_t> bytes;
    std::istringstream in(text);
    for (std::string byte; in >> byte;) bytes.push_back(uint8_t(std::stoul(byte, nullptr, 16)));
    return bytes;
}

void Put(std::vector<uint8_t>& image, uint64_t at, const std::vector<uint8_t>& bytes) {
    std::copy(bytes.begin(), bytes.end(), image.begin() + std::ptrdiff_t(at));
}

std::string ReadSource(const char* relative) {
    std::ifstream in(std::filesystem::path(CFB_SOURCE_DIR) / relative, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

bool InOrder(const std::string& text, std::initializer_list<const char*> parts) {
    size_t at = 0;
    for (const char* part : parts) {
        at = text.find(part, at);
        if (at == std::string::npos) return false;
        at += std::strlen(part);
    }
    return true;
}

// The supported build's instructions at the sites the probe and the frame timing verify; everything else is zero.
std::vector<uint8_t> SupportedImage() {
    std::vector<uint8_t> image(kImageSize, 0);
    Put(image, 0x43167d, Hex("48 8d 0d 0c 28 77 00 48 85 ff 48 0f 44 b9 e8 06 00 00"));
    Put(image, 0x432a7c, Hex("48 8d 0d 0d 14 77 00 48 39 81 f0 06 00 00 75 05 e8 5f eb ff ff"));
    // The twins the longer patterns tell apart: another fiber-thread check and the context wait before a reset.
    Put(image, 0x432ac9, Hex("48 8d 0d c0 13 77 00 48 39 81 f0 06 00 00 0f 94 c0 5d c3"));
    Put(image, 0x4159aa, Hex("48 8b 83 c8 cb 00 00 8b 00 3d ef be ad de 75 e6 48 89 df e8 be 35 06 00"));
    Put(image, 0x40cdb2, Hex("48 8d 1d d7 70 79 00 48 63 cf 48 8d 35 24 f5 2b 00 48 69 f9 d8 cb 00 00 49 8b 06 48 89 45 e8 "
                             "48 03 bb e8 00 00 00"));
    Put(image, 0x41596a, Hex("48 8b 83 c8 cb 00 00 8b 00 3d ef be ad de 75 e6 48 83 c4 08 5b 5d c3"));
    Put(image, 0x401ea8, Hex("48 8d 0d c1 1d 7a 00 31 f6 45 31 e4 49 8b 07 48 89 45 d0 89 f8 48 8b 1c c1"));
    Put(image, 0x402312, Hex("4c 63 7b 54 ba 40 00 00 00 4c 89 ef 4c 89 fe 48 c1 e6 06 48 03 73 48 e8 12 05 00 00 41 8d 47 "
                             "01 3b 43 50"));
    Put(image, 0x3bed10, Hex("83 c6 0f 48 83 c7 10 83 e6 f0 48 63 f6 e9"));
    Put(image, 0x3bed70, Hex("48 63 c6 48 8b 04 c7 48 89 47 10 48 89 47 18 48 63 4f 28 48 01 c1 48 89 4f 20 c3"));
    Put(image, 0x40fe77, Hex("4c 8d 35 c2 58 93 00 be 40 00 00 00 49 8b 7e 48 e8 84 ee fa ff"));
    Put(image, 0x3a9cc8, Hex("41 8b 84 24 54 01 00 00 bb 01 00 00 00 c4 e2 78 f2 fb e8 d1 1b 06 00 48 8d 75 90 bf 02 00 00 "
                             "00 e8 73 84 05 00 41 8b 84 24 54 01 00 00 c4 e2 78 f2 fb 41 89 bc 24 54 01 00 00 e8"));
    // The original frame timing (src/frame_timing.c).
    Put(image, 0xe17b6, Hex("48 b8 00 00 00 04 1e 00 00 00 c4 e1 f9 6e c9"));
    Put(image, 0x40a058, Hex("41 8b 46 0c 48 8d 1d dd b6 93 00 b9 1e 00 00 00 ba 18 00 00 00 4c 89 e6 85 c0 48 8d 7b 14 0f "
                             "45 c8 89 4b 2c"));
    Put(image, 0x40ce0c, Hex("48 8d 0d 2d 89 93 00 8b 71 2c e8 85 89 00 00"));
    Put(image, 0x4157a0, Hex("8b 7f 20 31 c0 83 fe 1e 0f 94 c0 83 fe 0f be 02 00 00 00 0f 45 f0 e9 65 fc 16 00"));
    Put(image, 0x585420, Hex("ff 25 7a b4 2b 00"));
    Put(image, 0xdff6e, Hex("48 8b 4f 48 48 8b 81 50 01 00 00 48 85 c0 0f 84 b5 00 00 00 f6 81 20 01 00 00 01 0f 85 a8 00 "
                            "00 00"));
    return image;
}

std::string Check(const std::vector<uint8_t>& image) {
    char error[256] = "";
    return cfb_engine_check(image.data(), image.size(), cfb_engine_sites(kBuild), error, sizeof(error)) ? "" : error;
}

void TestSitesAndLocators() {
    const CfbEngineSites* sites = cfb_engine_sites(kBuild);
    CHECK(sites && !cfb_engine_sites("CUSA14836-1.01") && !cfb_engine_sites(nullptr));
    CHECK(sites->framework == 0xd45740 && sites->graphics == 0xba3e90 && sites->job_queues == 0xba3c70);
    // The probe shares its frame state with the frame timing check.
    CHECK(cfb_frame_timing_sites(kBuild)->framework == sites->framework);
    size_t count = 0;
    const CfbLocator* locators = cfb_engine_locators(&count);
    CHECK(count == 10 && locators);
    const std::vector<uint8_t> image = SupportedImage();
    for (size_t i = 0; i < count; ++i) {
        uint64_t first = 0;
        CHECK(cfb_pattern_count(image.data(), image.size(), locators[i].pattern, locators[i].count, 2, &first) == 1);
        CHECK(std::string(locators[i].name).rfind("engine probe: ", 0) == 0);
    }
}

void TestCheck() {
    const std::vector<uint8_t> original = SupportedImage();
    CHECK(Check(original).empty());
    char error[128];
    CHECK(!cfb_engine_check(original.data(), original.size(), nullptr, error, sizeof(error)) &&
          std::string(error) == "not a supported game build");
    // Every verified layout constant, one at a time: the fiber list offset, the context stride and label, the job ring
    // read index and capacity, the frame heap cursor and reset, the render toggle.
    const struct { uint64_t at; const char* name; } changes[] = {
        {0x43167d + 14, "engine probe: fiber list"},      {0x432a7c + 10, "engine probe: fiber thread"},
        {0x40cdb2 + 20, "engine probe: GPU contexts"},    {0x41596a + 3, "engine probe: GPU completion label"},
        {0x41596a + 10, "engine probe: GPU completion label"}, {0x401ea8 + 24, "engine probe: job queues"},
        {0x402312 + 3, "engine probe: job queue read"},   {0x402312 + 34, "engine probe: job queue read"},
        {0x3bed10 + 6, "engine probe: frame heap allocation"}, {0x3bed70 + 10, "engine probe: frame heap reset"},
        {0x40fe77 + 15, "engine probe: frame heap owner"}, {0x3a9cc8 + 4, "engine probe: render buffer toggle"},
    };
    for (const auto& change : changes) {
        std::vector<uint8_t> image = original;
        image[change.at] ^= 0x01;
        CHECK(Check(image) == change.name);
    }
    // A second copy of a pattern is ambiguous.
    std::vector<uint8_t> twice = original;
    std::copy_n(original.begin() + 0x41596a, 23, twice.begin() + 0x500000);
    CHECK(Check(twice) == "engine probe: GPU completion label");
    // The rel32 targets must agree with the site table.
    std::vector<uint8_t> moved = original;
    moved[0x432a7c + 3] ^= 0x10;
    CHECK(Check(moved) == "engine probe: the graphics state differs");
    moved = original;
    moved[0x401ea8 + 3] ^= 0x10;
    CHECK(Check(moved) == "engine probe: the job queue table differs");
    moved = original;
    moved[0x40fe77 + 3] ^= 0x10;
    CHECK(Check(moved) == "engine probe: the frame heap differs");
    // Truncated images fail without reading past the end.
    CHECK(!Check(std::vector<uint8_t>(original.begin(), original.begin() + 0x420000)).empty());
    CHECK(!Check({}).empty());
}

// The plan above 30 FPS changes one byte of the flip rate setter and nothing in the engine loop, its fibers or
// its tasks: every engine frame keeps its original work.
void TestEveryVblankPlan() {
    const std::vector<uint8_t> image = SupportedImage();
    CfbPatchSet set{};
    char error[256] = "";
    CHECK(cfb_frame_timing_plan_every_vblank(image.data(), image.size(), cfb_frame_timing_sites(kBuild), &set, error,
                                             sizeof(error)));
    CHECK(set.count == 1 && set.items[0].offset == 0x4157a7 && set.items[0].length == 1 &&
          set.items[0].original[0] == 30 && set.items[0].replacement[0] == 31 &&
          std::string(set.items[0].what) == "flip rate 0 (every vblank)");
    std::vector<uint8_t> patched = image;
    CHECK(cfb_patch_apply(patched.data(), patched.size(), &set, error, sizeof(error)));
    size_t differences = 0;
    for (size_t i = 0; i < image.size(); ++i) differences += image[i] != patched[i];
    CHECK(differences == 1 && patched[0x4157a7] == 31);
    // Applied once, the timing no longer verifies, so a second plan is refused instead of stacking.
    CHECK(!cfb_frame_timing_plan_every_vblank(patched.data(), patched.size(), cfb_frame_timing_sites(kBuild), &set,
                                              error, sizeof(error)) &&
          set.count == 0);
    std::vector<uint8_t> other = image;
    other[0x4157a7] = 0x0f;
    CHECK(!cfb_frame_timing_plan_every_vblank(other.data(), other.size(), cfb_frame_timing_sites(kBuild), &set, error,
                                              sizeof(error)) &&
          set.count == 0 && std::string(error) == "the flip rate setter differs");
    CHECK(!cfb_frame_timing_plan_every_vblank(image.data(), image.size(), nullptr, &set, error, sizeof(error)));
}

// A guest address space made of separate regions; reads outside them fail like an unmapped page.
struct FakeMemory {
    std::map<uint64_t, std::vector<uint8_t>> regions;
    int reads = 0;

    uint8_t* At(uint64_t address, size_t size) {
        for (auto& [base, bytes] : regions)
            if (address >= base && address - base <= bytes.size() && bytes.size() - (address - base) >= size)
                return bytes.data() + (address - base);
        return nullptr;
    }

    template <typename T>
    void Set(uint64_t address, T value) {
        uint8_t* at = At(address, sizeof(value));
        if (at) std::memcpy(at, &value, sizeof(value));
    }

    static int Read(uint64_t address, void* out, size_t size, void* context) {
        auto* memory = static_cast<FakeMemory*>(context);
        ++memory->reads;
        const uint8_t* at = memory->At(address, size);
        if (!at) return 0;
        std::memcpy(out, at, size);
        return 1;
    }
};

constexpr uint64_t kBase = 0x100000000ull;
constexpr uint64_t kHeap = 0x200000000ull, kContexts = 0x210000000ull, kLabels = 0x220000000ull;
constexpr uint64_t kQueues = 0x230000000ull, kFibers = 0x240000000ull;

FakeMemory EngineMemory() {
    const CfbEngineSites* sites = cfb_engine_sites(kBuild);
    FakeMemory m;
    m.regions[kBase] = std::vector<uint8_t>(kImageSize, 0);
    m.regions[kHeap] = std::vector<uint8_t>(0x40, 0);
    m.regions[kContexts] = std::vector<uint8_t>(2 * 0xcbd8, 0);
    m.regions[kLabels] = std::vector<uint8_t>(0x10, 0);
    m.regions[kQueues] = std::vector<uint8_t>(0x10000, 0);
    m.regions[kFibers] = std::vector<uint8_t>(0x10000, 0);
    const uint64_t fw = kBase + sites->framework, gfx = kBase + sites->graphics;
    m.Set<uint32_t>(fw + 0x0, 0x12);
    m.Set<float>(fw + 0x4, 61.5f);
    m.Set<float>(fw + 0x8, 1.0f / 60.0f);
    m.Set<uint32_t>(fw + 0xc, 3690);
    m.Set<uint32_t>(fw + 0x2c, 30);
    m.Set<uint64_t>(fw + 0x48, kHeap);
    m.Set<uint32_t>(fw + 0x154, 1);
    m.Set<uint64_t>(kHeap + 0x10, 0x5000 + 0x1230);
    m.Set<uint64_t>(kHeap + 0x18, 0x5000);
    m.Set<uint64_t>(kHeap + 0x20, 0x5000 + 0x800000);
    m.Set<int16_t>(gfx + 0xd0, 1);
    m.Set<uint64_t>(gfx + 0xe8, kContexts);
    m.Set<uint64_t>(kContexts + 0xcbc8, kLabels);
    m.Set<uint64_t>(kContexts + 0xcbd8 + 0xcbc8, kLabels + 8);
    m.Set<uint8_t>(kContexts + 0xcbd0, 1);
    m.Set<uint32_t>(kLabels, 0xdeadbeefu);
    m.Set<uint32_t>(kLabels + 8, 0xffffffffu);
    // Three job queues: the render queue has wrapped and holds 3 jobs.
    const int32_t reads[3] = {5, 7, 62}, writes[3] = {5, 7, 1};
    for (int q = 0; q < 3; ++q) {
        const uint64_t queue = kQueues + uint64_t(q) * 0x1000;
        m.Set<uint64_t>(kBase + sites->job_queues + uint64_t(q) * 8, queue);
        m.Set<int32_t>(queue + 0x40, 1);
        m.Set<uint64_t>(queue + 0x48, queue + 0x100);
        m.Set<int32_t>(queue + 0x50, 64);
        m.Set<int32_t>(queue + 0x54, reads[q]);
        m.Set<int32_t>(queue + 0x58, writes[q]);
        m.Set<uint64_t>(queue + 0x100 + uint64_t((reads[q] + 63) % 64) * 0x40, kBase + 0x402390);
    }
    // The fiber list: the app fiber, the engine loop and a finished script fiber.
    const uint64_t entries[3] = {kBase + 0x414760, kBase + 0x414790, kBase + 0xdeba0};
    const uint32_t flags[3] = {0, 0, 2};
    m.Set<uint64_t>(gfx + 0x6e8, kFibers);
    for (int f = 0; f < 3; ++f) {
        const uint64_t fiber = kFibers + uint64_t(f) * 0x200;
        m.Set<uint32_t>(fiber + 0x100, flags[f]);
        m.Set<uint64_t>(fiber + 0x108, entries[f]);
        m.Set<uint64_t>(fiber + 0x128, f < 2 ? fiber + 0x200 : 0);
    }
    return m;
}

void TestSnapshotAndFormat() {
    const CfbEngineSites* sites = cfb_engine_sites(kBuild);
    FakeMemory memory = EngineMemory();
    CfbEngineSnapshot s;
    cfb_engine_snapshot(kBase, sites, FakeMemory::Read, &memory, &s);
    CHECK(s.valid && s.frame_count == 3690 && s.flags == 0x12 && s.buffer == 1 && s.frame_rate == 30 &&
          s.display_buffer == 1);
    CHECK(s.heap_valid && s.heap_used == 0x1230 && s.heap_size == 0x800000);
    CHECK(s.contexts[0].valid && s.contexts[0].label == 0xdeadbeefu && s.contexts[0].submitted == 1);
    CHECK(s.contexts[1].valid && s.contexts[1].label == 0xffffffffu);
    CHECK(s.queues[2].valid && s.queues[2].read == 62 && s.queues[2].write == 1 && s.queues[2].last_job == kBase + 0x402390);
    CHECK(s.fibers == 3 && !s.fibers_truncated && s.fiber[2].flags == 2 && s.fiber[1].entry == kBase + 0x414790);
    char text[4096];
    const size_t length = cfb_engine_format(&s, kBase, kImageSize, text, sizeof(text));
    const std::string out(text, length);
    CHECK(length == std::strlen(text));
    CHECK(Has(out, "Engine: frame count 3690, flags 0x12 (running, in the fiber yield), total time 61.500 s, frame time "
                   "16.67 ms, frame rate 30, render buffer 1, display buffer 1\n"));
    CHECK(Has(out, "Engine: frame heap 4656 of 8388608 bytes used\n"));
    CHECK(Has(out, "Engine: GPU context 0 label 0xdeadbeef (done), submitted 1\n") &&
          Has(out, "Engine: GPU context 1 label 0xffffffff (pending), submitted 0\n"));
    CHECK(Has(out, "Engine: render jobs: read 62, write 1 of 64 (3 waiting), state 1, last taken guest offset 0x402390\n"));
    CHECK(Has(out, "Engine: update jobs: read 7, write 7 of 64 (0 waiting)"));
    CHECK(Has(out, "Engine: 3 fibers\n") && Has(out, "entry guest offset 0x414760, flags 0x0\n") &&
          Has(out, "entry guest offset 0xdeba0, flags 0x2 (finished)\n"));
    // Bounded output, terminated even when cut.
    char small[64];
    const size_t cut = cfb_engine_format(&s, kBase, kImageSize, small, sizeof(small));
    CHECK(cut < sizeof(small) && small[cut] == 0);
    CHECK(cfb_engine_format(&s, kBase, kImageSize, small, 0) == 0);

    // Unreadable parts stay out; nothing is dereferenced past a failed read.
    FakeMemory broken = EngineMemory();
    broken.regions.erase(kLabels);
    broken.regions.erase(kQueues);
    broken.Set<uint64_t>(kBase + sites->framework + 0x48, 0x999);
    cfb_engine_snapshot(kBase, sites, FakeMemory::Read, &broken, &s);
    CHECK(s.valid && !s.heap_valid && !s.contexts[0].valid && !s.contexts[1].valid && !s.queues[0].valid &&
          s.fibers == 3);
    const std::string partial(text, cfb_engine_format(&s, kBase, kImageSize, text, sizeof(text)));
    CHECK(!Has(partial, "frame heap") && !Has(partial, "GPU context") && !Has(partial, "jobs:") && Has(partial, "3 fibers"));
    FakeMemory none;
    cfb_engine_snapshot(kBase, sites, FakeMemory::Read, &none, &s);
    CHECK(!s.valid);
    CHECK(std::string(text, cfb_engine_format(&s, kBase, kImageSize, text, sizeof(text))) == "Engine: state not readable\n");
    cfb_engine_snapshot(kBase, nullptr, FakeMemory::Read, &memory, &s);
    CHECK(!s.valid);

    // A list that loops on itself stops at the bound and says so.
    FakeMemory loop = EngineMemory();
    loop.Set<uint64_t>(kFibers + 0x400 + 0x128, kFibers);
    cfb_engine_snapshot(kBase, sites, FakeMemory::Read, &loop, &s);
    CHECK(s.fibers == CFB_ENGINE_FIBERS && s.fibers_truncated);
    CHECK(Has(std::string(text, cfb_engine_format(&s, kBase, kImageSize, text, sizeof(text))), "(list cut)"));
}

void TestTickAndFrameCount() {
    const CfbEngineSites* sites = cfb_engine_sites(kBuild);
    FakeMemory memory = EngineMemory();
    CfbEngineTick tick;
    memory.reads = 0;
    CHECK(cfb_engine_tick(kBase, sites, FakeMemory::Read, &memory, &tick) == 1);
    CHECK(tick.frame_count == 3690 && tick.buffer == 1 && tick.flags == 0x12 && tick.labels_valid &&
          tick.labels[0] == 0xdeadbeefu && tick.labels[1] == 0xffffffffu);
    CHECK(tick.label_addresses[0] == kLabels && tick.label_addresses[1] == kLabels + 8);
    CHECK(memory.reads <= 12); // cheap enough for every vblank: no fiber or queue walk
    int ok = 0;
    CHECK(cfb_engine_frame_count(kBase, sites, FakeMemory::Read, &memory, &ok) == 3690 && ok);
    FakeMemory none;
    CHECK(cfb_engine_frame_count(kBase, sites, FakeMemory::Read, &none, &ok) == 0 && !ok);
    CHECK(cfb_engine_tick(kBase, sites, FakeMemory::Read, &none, &tick) == 0);
    memory.regions.erase(kLabels);
    CHECK(cfb_engine_tick(kBase, sites, FakeMemory::Read, &memory, &tick) == 1 && !tick.labels_valid &&
          tick.label_addresses[0] == 0 && tick.label_addresses[1] == 0);
}

namespace Timeline = CfbEngineTimeline;
using Clock = std::chrono::steady_clock;
constexpr auto kVblank = std::chrono::nanoseconds(1'000'000'000 / 60);

Timeline::Sample Frame(uint32_t count, bool done = true) {
    Timeline::Sample s;
    s.valid = true;
    s.frame_count = count;
    s.buffer = count & 1;
    s.flags = 0x2;
    s.labels_valid = true;
    s.labels[0] = s.labels[1] = done ? Timeline::kGpuDone : 0xffffffffu;
    if (!done) s.labels[count & 1] = Timeline::kGpuDone;
    return s;
}

// Runs `vblanks` vblanks from `start`; `advance(i)` is the number of new engine frames at vblank i.
template <typename Advance>
Clock::time_point Run(Timeline::Timeline& timeline, Clock::time_point start, int vblanks, uint32_t& count,
                      Advance advance) {
    Clock::time_point now = start;
    for (int i = 0; i < vblanks; ++i) {
        now += kVblank;
        count += advance(i);
        timeline.Vblank(now, Frame(count), count, count, uint64_t(count) * 500);
    }
    return now;
}

double Number(const std::string& line, const std::string& before) {
    const size_t at = line.find(before);
    return at == std::string::npos ? -1.0 : std::atof(line.c_str() + at + before.size());
}

void TestTimeline() {
    const Clock::time_point start = Clock::time_point{} + std::chrono::hours(1);
    // The original 30 FPS: a new frame every second vblank, alternating buffers, no anomaly.
    {
        Timeline::Timeline timeline;
        uint32_t count = 100;
        const auto now = Run(timeline, start, 600, count, [](int i) { return i % 2 ? 1u : 0u; });
        const std::string line = timeline.Report(now, 10.0);
        CHECK(Number(line, "): ") >= 29.9 && Number(line, "): ") <= 30.1);
        CHECK(Number(line, "longest time without a new frame ") <= 34.0);
        CHECK(Has(line, "gaps over 100 ms 0, a frame on the same render buffer 0") && !Has(line, "vblanks before"));
    }
    // Above 30 FPS: a frame every vblank.
    {
        Timeline::Timeline timeline;
        uint32_t count = 0;
        const auto now = Run(timeline, start, 600, count, [](int) { return 1u; });
        const std::string line = timeline.Report(now, 10.0);
        CHECK(Number(line, "): ") >= 59.9 && Number(line, "): ") <= 60.1 && Has(line, "gaps over 100 ms 0"));
    }
    // An engine that stops while the vblank goes on: no frame completes, and the open gap is still measured.
    {
        Timeline::Timeline timeline;
        uint32_t count = 0;
        auto now = Run(timeline, start, 120, count, [](int) { return 1u; });
        now = Run(timeline, now, 480, count, [](int) { return 0u; });
        const std::string line = timeline.Report(now, 10.0);
        CHECK(Number(line, "now ") >= 7990.0 && Number(line, "longest time without a new frame ") >= 7990.0);
        CHECK(Number(line, "): ") >= 11.9 && Number(line, "): ") <= 12.1);
        CHECK(Has(line, "vblanks before the first anomaly"));
        // The kept vblanks are the 16 that led to the gap: the last new frame among them.
        const size_t kept = std::count(line.begin() + std::ptrdiff_t(line.find("anomaly")), line.end(), ':') - 1;
        CHECK(kept == Timeline::Timeline::kRing);
        CHECK(Has(line, ":120/0/DD/120/120/60000"));
        // The next window starts fresh but keeps measuring the same stall.
        now = Run(timeline, now, 60, count, [](int) { return 0u; });
        const std::string next = timeline.Report(now, 1.0);
        CHECK(Number(next, "now ") >= 8990.0 && Has(next, "vblanks before the first anomaly"));
        // Recovery: frames again, and the gap closes.
        now = Run(timeline, now, 60, count, [](int) { return 1u; });
        const std::string after = timeline.Report(now, 1.0);
        CHECK(Number(after, "now ") <= 17.0 && Has(after, "gaps over 100 ms 1"));
    }
    // A single new frame on the buffer of the previous one is a broken double buffer.
    {
        Timeline::Timeline timeline;
        Clock::time_point now = start;
        for (uint32_t i = 1; i <= 10; ++i) {
            now += kVblank;
            Timeline::Sample s = Frame(i);
            if (i >= 6) s.buffer ^= 1; // frame 6 lands on frame 5's buffer, and the toggling goes on from there
            timeline.Vblank(now, s, i, i, i);
        }
        CHECK(Has(timeline.Report(now, 1.0), "a frame on the same render buffer 1"));
    }
    // The GPU two frames behind: both contexts unfinished; unreadable samples are counted, not taken as frames.
    {
        Timeline::Timeline timeline;
        Clock::time_point now = start;
        for (uint32_t i = 1; i <= 10; ++i) {
            now += kVblank;
            Timeline::Sample s = Frame(i);
            if (i > 6) s.labels[0] = s.labels[1] = 0xffffffffu;
            timeline.Vblank(now, i % 5 == 0 ? Timeline::Sample{} : s, i, i, i);
        }
        const std::string line = timeline.Report(now, 1.0);
        CHECK(Has(line, "vblanks with both GPU contexts unfinished 3 of 10, unreadable 2"));
    }
    // The line stays bounded with the ring attached.
    {
        Timeline::Timeline timeline;
        uint32_t count = 0xfffffff0u;
        auto now = Run(timeline, start, 30, count, [](int) { return 1u; });
        now = Run(timeline, now, 30, count, [](int) { return 0u; });
        CHECK(timeline.Report(now, 1.0).size() < 512 + Timeline::Timeline::kRing * 128);
    }
}

void TestWiring() {
    const std::string watchdog = ReadSource("src/hang_watchdog.c");
    CHECK(Has(watchdog, "ENGINE_STALL_MS = 5000") && Has(watchdog, "static int engine_stalled("));
    CHECK(InOrder(watchdog, {"static int engine_stalled(", "if (w->reported || vblanks == w->vblanks ||",
                             "now - w->changed < ENGINE_STALL_MS) return 0;", "w->reported = 1;"}));
    CHECK(InOrder(watchdog, {"static DWORD WINAPI watch(", "engine_stalled(&engine, now, IsIconic(window))",
                             "write_report(\"the engine finished no frame for 5 s while the vblank kept running\");"}));
    // The state blocks are written before any thread is suspended.
    CHECK(InOrder(watchdog, {"static void write_report(", "VideoOut vblanks: %llu", "config.engine_state, config.guest_state",
                             "const unsigned depth = capture("}));
    CHECK(InOrder(watchdog, {"config.engine_state, config.guest_state", "if (config.preserve) config.preserve();",
                             "const unsigned depth = capture("}));
    CHECK(Has(watchdog, "the engine finished a frame again after %.1f s"));
    const std::string loader = ReadSource("src/loader.c");
    CHECK(InOrder(loader, {"crash_game_build,host_os,start_ms,cfbgpu_presented_frames,guest_location,",
                           "engine_sites ? engine_progress : NULL,cfbgpu_vblank_count,",
                           "engine_sites ? engine_state : NULL,guest_state,preserve_puzzle_at_hang};",
                           "hang_watchdog_start(&watchdog);",
                           "if (engine_sites) cfbgpu_set_engine_probe(engine_sample);"}));
    CHECK(InOrder(loader, {"static int read_guest(", "ReadProcessMemory("}));
    CHECK(InOrder(loader, {"engine_sites=NULL;", "if (cfb_engine_check(image,size,cfb_engine_sites(build),error,"
                           "sizeof(error))) {", "engine_sites=cfb_engine_sites(build);"}));
    // The rates above 30 FPS change the flip rate alone: no hook of the engine loop, its tasks, the app callback or fibers.
    CHECK(Has(loader, "cfb_frame_timing_plan_every_vblank(image,size,cfb_frame_timing_sites(build),&set,"));
    CHECK(!Has(loader, "cfb_sim_") && !Has(loader, "sim_gate"));
    CHECK(!Has(ReadSource("CMakeLists.txt"), "sim_gate"));
    CHECK(!std::filesystem::exists(std::filesystem::path(CFB_SOURCE_DIR) / "src/sim_gate.c"));
    // Lock-free readers: the formatters take no lock.
    const std::string thread = ReadSource("src/runtime_thread.c");
    const size_t waits = thread.find("size_t runtime_thread_format_waits(");
    const std::string waits_body = thread.substr(waits, thread.find("\n}\n", waits) - waits);
    CHECK(waits != std::string::npos && !Has(waits_body, "pthread_mutex_lock") &&
          Has(waits_body, "__atomic_load_n(&threads,__ATOMIC_ACQUIRE)"));
    CHECK(Has(thread, "t->next=threads; __atomic_store_n(&threads,t,__ATOMIC_RELEASE);"));
    const std::string fiber = ReadSource("src/runtime_fiber.c");
    const size_t parks = fiber.find("size_t runtime_fiber_format_parks(");
    CHECK(parks != std::string::npos &&
          !Has(fiber.substr(parks, fiber.find("\n}\n", parks) - parks), "pthread_mutex_lock"));
    CHECK(InOrder(fiber, {"static ABI int32_t fiber_switch(", "park_record(from, __builtin_frame_address(0));",
                          "host_switch_fiber(from, to);"}));
    CHECK(InOrder(fiber, {"static ABI int32_t fiber_return_to_thread(", "park_record(from, __builtin_frame_address(0));",
                          "host_return_to_thread(from);"}));
    // Each runtime wait the game uses names itself, and clears the note on every way out.
    CHECK(InOrder(ReadSource("src/runtime_mutex.c"),
                  {"int host = pthread_mutex_trylock(&(*mutex)->native);", "if (host == EBUSY) {",
                   "runtime_thread_wait_note(\"mutex lock\", *mutex);", "runtime_thread_wait_done();"}));
    CHECK(InOrder(ReadSource("src/runtime_eventflag.c"),
                  {"runtime_thread_wait_note(timeout_us ? \"timed event flag wait\" : \"event flag wait\",ef);",
                   "--ef->waiters;", "runtime_thread_wait_done();", "if (thread_cancelled) {"}));
    CHECK(InOrder(ReadSource("gpu/shadps4/core/libraries/kernel/equeue.cpp"),
                  {"runtime_thread_wait_note(micros == 0 ? \"event queue wait\"", "m_cond.wait(lock, predicate);",
                   "runtime_thread_wait_done();"}));
    // The present thread samples the engine every vblank, in every Frame rate choice.
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(InOrder(driver, {"void DebugSimulation(", "if (!CfbFrameReport::Engine().sample.load(",
                           "timeline_.Vblank(now, sample,", "timeline_.Report(now, seconds)"}));
    CHECK(InOrder(driver, {"vblank_status.count++;", "g_cfb_vblanks.fetch_add(1, std::memory_order_relaxed);"}));
}

// The real executable, when the prepared boot image is present: the probe verifies and the 60 FPS plan is one byte.
void TestRealImage() {
    const auto path = std::filesystem::path(CFB_SOURCE_DIR) / "build" / "image" / kBuild / "boot.bin";
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::printf("real image: not present, skipped\n");
        return;
    }
    char magic[8];
    uint64_t size = 0;
    in.read(magic, 8);
    in.read(reinterpret_cast<char*>(&size), 8);
    CHECK(std::memcmp(magic, "CFBBOOT1", 8) == 0 && size > kImageSize && size < (1u << 30));
    in.seekg(0, std::ios::end);
    const auto total = uint64_t(in.tellg());
    std::vector<uint8_t> image(size);
    in.seekg(std::streamoff(total - size));
    in.read(reinterpret_cast<char*>(image.data()), std::streamsize(size));
    CHECK(Check(image).empty());
    CfbPatchSet set{};
    char error[256] = "";
    CHECK(cfb_frame_timing_plan_every_vblank(image.data(), image.size(), cfb_frame_timing_sites(kBuild), &set, error,
                                             sizeof(error)) &&
          set.count == 1 && set.items[0].offset == 0x4157a7);
    std::printf("real image: engine probe and every-vblank flip rate plan verified\n");
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestSitesAndLocators();
    TestCheck();
    TestEveryVblankPlan();
    TestSnapshotAndFormat();
    TestTickAndFrameCount();
    TestTimeline();
    TestWiring();
    TestRealImage();
    std::printf("engine probe tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
