// Gameplay probe tests (src/gameplay_probe.c): the sites on the real executable when present; the counting
// thunks and the two host helpers executed on this CPU in front of stand-in functions with the game's own prologues;
// the report on a model of the puzzle manager and its player. No game, no window, no device.
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "cfb_boot_format.h"
#include "cfbgpu.h"
#include "crypto.h"
#include "frame_timing.h"
#include "game_timing.h"
#include "gameplay_probe.h"
#include "interface_probe.h"
#include "jaguar_recip.h"
#include "native_morph.h"
#include "native_scene.h"
#include "native_text_ptbr.h"
#include "puzzle_log.h"
#include "timing_validation.h"

#include <zlib.h>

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

uint8_t* MapPages(size_t size, bool executable) {
#ifdef _WIN32
    return static_cast<uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT,
                                              executable ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE));
#else
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE | (executable ? PROT_EXEC : 0), MAP_PRIVATE | MAP_ANONYMOUS,
                   -1, 0);
    return p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
#endif
}

void UnmapPages(void* p, size_t size) {
    if (!p) return;
#ifdef _WIN32
    (void)size;
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, size);
#endif
}

bool SealCode(uint8_t* p, size_t size) {
#ifdef _WIN32
    DWORD previous = 0;
    return VirtualProtect(p, size, PAGE_EXECUTE_READ, &previous);
#else
    return mprotect(p, size, PROT_READ | PROT_EXEC) == 0;
#endif
}

bool FlushCode(void* p, size_t size) {
#ifdef _WIN32
    return FlushInstructionCache(GetCurrentProcess(), p, size);
#else
    if (p) __builtin___clear_cache(static_cast<char*>(p), static_cast<char*>(p) + size);
    return true;
#endif
}

template <typename Body>
#ifdef _WIN32
DWORD WINAPI RunBody(void* body) {
#else
void* RunBody(void* body) {
#endif
    (*static_cast<Body*>(body))();
    return 0;
}

// The report calls must fit a small stack, well inside the test executables' 1 MiB.
template <typename Body>
bool OnSmallStack(Body body) {
    constexpr size_t kStack = 256 * 1024;
#ifdef _WIN32
    const HANDLE thread =
        CreateThread(nullptr, kStack, RunBody<Body>, &body, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!thread) return false;
    const bool done = WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0;
    CloseHandle(thread);
    return done;
#else
    pthread_attr_t attributes;
    pthread_t thread;
    if (pthread_attr_init(&attributes)) return false;
    const bool started = !pthread_attr_setstacksize(&attributes, kStack) &&
                         !pthread_create(&thread, &attributes, RunBody<Body>, &body);
    pthread_attr_destroy(&attributes);
    return started && !pthread_join(thread, nullptr);
#endif
}

bool HostHasAvx() {
#ifdef _WIN32
    return IsProcessorFeaturePresent(PF_AVX_INSTRUCTIONS_AVAILABLE);
#else
    return __builtin_cpu_supports("avx");
#endif
}

unsigned long ProcessId() {
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(getpid());
#endif
}

constexpr char kBuild[] = "CUSA14836-1.00";

void TestNativeRender(std::span<uint8_t> image);

bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::vector<uint8_t> RealImage() {
    const auto path = std::filesystem::path(CFB_SOURCE_DIR) / "build" / "image" / kBuild / "boot.bin";
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    char magic[8]{};
    uint64_t size = 0;
    const bool header_ok = in.read(magic, 8) && std::memcmp(magic, "CFBBOOT1", 8) == 0 &&
                           in.read(reinterpret_cast<char*>(&size), sizeof(size)) &&
                           size > 0 && size <= CFB_BOOT_MAX_IMAGE;
    CHECK(header_ok);
    if (!header_ok) return {};
    in.seekg(0, std::ios::end);
    const auto total = std::streamoff(in.tellg());
    const bool size_ok = total >= std::streamoff(sizeof(magic) + sizeof(size) + size);
    CHECK(size_ok);
    if (!size_ok) return {};
    std::vector<uint8_t> image(size);
    in.seekg(total - std::streamoff(size));
    if (!in.read(reinterpret_cast<char*>(image.data()), std::streamsize(size))) {
        CHECK(false);
        return {};
    }
    return image;
}

void TestRealImage() {
    std::vector<uint8_t> image = RealImage();
    if (image.empty()) {
        std::printf("real image: not present, skipped\n");
        return;
    }
    const CfbProbeSites* sites = cfb_probe_sites(kBuild);
    TestNativeRender(image);
    CHECK(sites && !cfb_probe_sites("CUSA14836-1.01"));
    char error[256] = "";
    CHECK(cfb_probe_check(image.data(), image.size(), sites, error, sizeof(error)));
    if (*error) std::printf("  real image: %s\n", error);
    size_t count = 0;
    const CfbLocator* locators = cfb_probe_locators(&count);
    for (size_t i = 0; i < count; ++i) {
        uint64_t first = 0;
        CHECK(cfb_pattern_count(image.data(), image.size(), locators[i].pattern, locators[i].count, 2, &first) == 1);
    }
    const CfbProbeHooks hooks{0x1111222233334444, 0x5555666677778888, 0x10000, 0};
    CfbPatchSet set{};
    CHECK(cfb_probe_plan(image.data(), image.size(), sites, &hooks, &set, error, sizeof(error)) &&
          set.count == CFB_PROBE_ENTRIES + 2);
    const size_t worker = sites->entries[CFB_PROBE_RENDER_WORKER];
    image[worker] ^= 1;
    CfbPatchSet refused{};
    const CfbPatch& first_patch = set.items[0];
    CHECK(!cfb_patch_apply(image.data(), image.size(), &set, error, sizeof(error)) &&
          std::memcmp(image.data() + first_patch.offset, first_patch.original, first_patch.length) == 0);
    CHECK(!cfb_probe_plan(image.data(), image.size(), sites, &hooks, &refused, error, sizeof(error)) &&
          refused.count == 0 && std::strstr(error, "final render worker"));
    image[worker] ^= 1;
    uint64_t targets[CFB_PROBE_ENTRIES + 2] = {};
    for (size_t i = 0; i < set.count && i < std::size(targets); ++i) {
        CHECK(set.items[i].length == 14 && set.items[i].replacement[0] == 0xff && set.items[i].replacement[1] == 0x25);
        std::memcpy(&targets[i], set.items[i].replacement + 6, 8);
    }
    CHECK(targets[0] == hooks.action_reset && targets[1] == hooks.action_tick);
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) CHECK(targets[2 + e] == cfb_probe_thunk_code(hooks.block_address, e));
    // The thunks carry the real prologues, whole, and return just after them.
    std::vector<uint8_t> block(CFB_PROBE_BLOCK_BYTES);
    CHECK(cfb_probe_build_thunks(block.data(), 0x10000, image.data(), sites));
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        const uint8_t* code = block.data() + e * CFB_PROBE_THUNK_BYTES + 16;
        const uint8_t* replay = code + 31;
        CHECK(std::memcmp(replay, image.data() + sites->entries[e], sites->prologue[e]) == 0);
        uint64_t back = 0;
        std::memcpy(&back, replay + sites->prologue[e] + 6, 8);
        CHECK(back == uint64_t(uintptr_t(image.data())) + sites->entries[e] + sites->prologue[e]);
    }
    // A probe set merges with every timing correction and the flip rate.
    CfbPatchSet timing{}, all{};
    CHECK(cfb_timing_plan_with(image.data(), image.size(), cfb_timing_sites(kBuild), CFB_TIMING_DEFAULT, 0x7ff000,
                               &timing, error, sizeof(error)) &&
          cfb_patch_merge(&all, &timing, error, sizeof(error)) && cfb_patch_merge(&all, &set, error, sizeof(error)));
    const CfbProbeHooks baseline{0, 0, hooks.block_address, 0};
    CfbPatchSet baseline_set{};
    CHECK(cfb_probe_plan(image.data(), image.size(), sites, &baseline, &baseline_set, error, sizeof(error)) &&
          baseline_set.count == CFB_PROBE_ENTRIES);
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) CHECK(baseline_set.items[e].offset == sites->entries[e]);
    const CfbProbeHooks incomplete{hooks.action_reset, 0, hooks.block_address, 0};
    CHECK(!cfb_probe_plan(image.data(), image.size(), sites, &incomplete, &baseline_set, error, sizeof(error)) &&
          baseline_set.count == 0);
    for (const uint64_t at : {uint64_t(0x195215), uint64_t(0x195232), uint64_t(0x199320), uint64_t(0x19e9d0),
                              uint64_t(0x234e7c), uint64_t(0x234f8e), uint64_t(0x3f2308), uint64_t(0xdff72),
                              uint64_t(0x3a9af2), uint64_t(0x3e3487), uint64_t(0x39cebb)}) {
        std::vector<uint8_t> bad = image;
        bad[at] ^= 0x01;
        CHECK(!cfb_probe_plan(bad.data(), bad.size(), sites, &hooks, &set, error, sizeof(error)) && set.count == 0);
    }

    auto measured = hooks;
    measured.action_step = uint64_t(uintptr_t(cfb_probe_action_step));
    CHECK(cfb_probe_plan(image.data(), image.size(), sites, &measured, &set, error, sizeof(error)));
    uint64_t step_destination = 0;
    std::memcpy(&step_destination, set.items[2 + CFB_PROBE_STEP].replacement + 6, 8);
    CHECK(step_destination == measured.action_step);
    image[0x1a02cd] ^= 1;
    CHECK(!cfb_probe_plan(image.data(), image.size(), sites, &measured, &set, error, sizeof(error)) && !set.count);
    image[0x1a02cd] ^= 1;

    const uint64_t base = uint64_t(uintptr_t(image.data()));
    constexpr uint32_t rows[] = {0x989c80, 0x989d58, 0x989f68, 0x989ec0};
    for (const auto row : rows) {
        for (const auto field : {row, row + 8}) {
            uint64_t pointer;
            std::memcpy(&pointer, image.data() + field, 8);
            pointer += base;
            std::memcpy(image.data() + field, &pointer, 8);
        }
    }
    std::array<uint8_t, 8> original_sync{};
    std::memcpy(original_sync.data(), image.data() + rows[0] + 8, original_sync.size());
    image[rows[3] + 8] ^= 1;
    CHECK(!cfb_probe_install_script(image.data(), image.size(), sites, error, sizeof(error)));
    CHECK(std::memcmp(original_sync.data(), image.data() + rows[0] + 8, original_sync.size()) == 0);
    image[rows[3] + 8] ^= 1;
    CHECK(cfb_probe_install_script(image.data(), image.size(), sites, error, sizeof(error)));
    CHECK(std::memcmp(original_sync.data(), image.data() + rows[0] + 8, original_sync.size()) != 0);
    CHECK(!cfb_probe_install_script(image.data(), image.size(), sites, error, sizeof(error)));
    std::printf("real image: gameplay probe sites verified\n");
}

int ExportUnicornProbe() {
    const auto image = RealImage();
    if (image.empty()) {
        std::fprintf(stderr, "Unicorn gameplay probe needs the prepared USA 1.00 boot image\n");
        return 77;
    }
    const auto* sites = cfb_probe_sites(kBuild);
    constexpr uint64_t block = 0x200000000;
    constexpr uint64_t actions = block + CFB_PROBE_BLOCK_BYTES;
    constexpr uint64_t timing_thunk = actions + CFB_PROBE_ACTION_BLOCK_BYTES;
    const CfbProbeHooks hooks{actions, actions + CFB_PROBE_ACTION_THUNK_BYTES, block,
                              uint64_t(uintptr_t(cfb_probe_action_step))};
    CfbPatchSet patches{};
    CfbPatchSet timing{}, experimental{}, combined{}, observers{};
    uint8_t entry_code[CFB_PROBE_BLOCK_BYTES], action_code[CFB_PROBE_ACTION_BLOCK_BYTES];
    uint8_t timing_code[CFB_TIMING_TICK_THUNK_BYTES];
    char error[256] = "";
    if (!cfb_probe_plan(image.data(), image.size(), sites, &hooks, &patches, error, sizeof(error)) ||
        !cfb_probe_build_thunks(entry_code, block, image.data(), sites) ||
        !cfb_timing_build_tick_thunk(timing_code, timing_thunk, image.data(), cfb_timing_sites(kBuild),
                                     uint64_t(uintptr_t(cfb_timing_hold_action_step))) ||
        !cfb_timing_plan_with(image.data(), image.size(), cfb_timing_sites(kBuild), CFB_TIMING_DEFAULT, timing_thunk,
                              &timing, error, sizeof(error)) ||
        !cfb_frame_timing_plan_every_vblank(image.data(), image.size(), cfb_frame_timing_sites(kBuild), &experimental,
                                           error, sizeof(error)) ||
        !cfb_patch_merge(&experimental, &timing, error, sizeof(error)) ||
        !cfb_timing_build_observers(timing_code, image.data()) ||
        !cfb_timing_plan_observers(image.data(), image.size(), timing_thunk, 0, 1, &observers, error, sizeof(error)) ||
        !cfb_patch_merge(&experimental, &observers, error, sizeof(error)) ||
        !cfb_patch_merge(&combined, &experimental, error, sizeof(error)) ||
        !cfb_patch_merge(&combined, &patches, error, sizeof(error))) {
        std::fprintf(stderr, "Unicorn gameplay probe: %s\n", error);
        return 1;
    }
    cfb_probe_build_action_thunks(action_code, image.data(), sites);
    auto emit = [](const char* kind, uint64_t address, const uint8_t* bytes, size_t length) {
        std::printf("%s %llx ", kind, static_cast<unsigned long long>(address));
        for (size_t i = 0; i < length; ++i) std::printf("%02x", unsigned(bytes[i]));
        std::putchar('\n');
    };
    std::printf("image %llx\n", static_cast<unsigned long long>(uintptr_t(image.data())));
    std::printf("observe %llx %llx\n", static_cast<unsigned long long>(uintptr_t(cfb_probe_action_reset)),
                static_cast<unsigned long long>(uintptr_t(cfb_probe_action_tick)));
    emit("thunk", block, entry_code, sizeof(entry_code));
    emit("thunk", actions, action_code, sizeof(action_code));
    emit("thunk60", timing_thunk, timing_code, sizeof(timing_code));
    // The interface thunks' layout and CfbUiClock's fields, for the harness's clock; the observer thunks of the probe
    // (with their jumps in each rate's patches, as the loader merges them) follow the gates.
    const uint32_t layout[] = {
        CFB_TIMING_UI_TICK_OFFSET, CFB_TIMING_UI_TICK_BYTES, CFB_TIMING_UI_CALL_OFFSET, CFB_TIMING_UI_CALL_BYTES,
        uint32_t(CFB_TIMING_UI_CLOCK_OFFSET), uint32_t(offsetof(CfbUiClock, key)), uint32_t(offsetof(CfbUiClock, first)),
        uint32_t(offsetof(CfbUiClock, last)), uint32_t(offsetof(CfbUiClock, alpha)),
        uint32_t(offsetof(CfbUiClock, pad_step)), uint32_t(offsetof(CfbUiClock, pad_fire)),
        uint32_t(offsetof(CfbUiClock, hz)), uint32_t(offsetof(CfbUiClock, started)), uint32_t(offsetof(CfbUiClock, phase)),
        uint32_t(offsetof(CfbUiClock, seconds)), uint32_t(offsetof(CfbUiClock, residue)),
        uint32_t(offsetof(CfbUiClock, frames)),
        uint32_t(offsetof(CfbUiClock, firsts)), uint32_t(offsetof(CfbUiClock, lasts)),
        uint32_t(offsetof(CfbUiClock, stalls)), uint32_t(offsetof(CfbUiClock, tween_ticks)),
        uint32_t(offsetof(CfbUiClock, tween_frames)), uint32_t(offsetof(CfbUiClock, slide_ticks)),
        uint32_t(offsetof(CfbUiClock, slide_last)), uint32_t(offsetof(CfbUiClock, slide_panel)),
        uint32_t(offsetof(CfbUiClock, slide_out)), uint32_t(offsetof(CfbUiClock, slide_key)),
        uint32_t(offsetof(CfbUiClock, slide_value)), uint32_t(offsetof(CfbUiClock, gate_ticks)),
        uint32_t(offsetof(CfbUiClock, gate_held)), CFB_TIMING_TWEEN_THUNK_OFFSET, CFB_TIMING_SLIDE_THUNK_OFFSET,
        CFB_TIMING_FRAME_GATES, uint32_t(sizeof(CfbUiClock)), uint32_t(CFB_TIMING_STEP_THUNK_OFFSET)};
    emit("uilayout", 0, reinterpret_cast<const uint8_t*>(layout), sizeof(layout));
    for (size_t i = 0; i < patches.count; ++i) {
        const auto& patch = patches.items[i];
        emit("original", patch.offset, patch.original, patch.length);
        emit("patch", patch.offset, patch.replacement, patch.length);
    }
    for (size_t i = 0; i < experimental.count; ++i) {
        const auto& patch = experimental.items[i];
        emit("original", patch.offset, patch.original, patch.length);
        emit("patch60", patch.offset, patch.replacement, patch.length);
    }
    // Every other rate: its thunks at an address of their own, its patches (the flip rate with the timing plan) and its
    // constants where the loader puts them, at the end of the pool after the image.
    const uint64_t constants_rva =
        ((image.size() + 4095) & ~uint64_t(4095)) + CFB_NATIVE_TEXT_POOL - CFB_TIMING_CONSTANT_BYTES;
    for (const int hz : {90, 120, 144, 165, 240}) {
        const uint64_t thunk_at = timing_thunk + uint64_t(hz) * 0x10000;
        uint8_t code[CFB_TIMING_TICK_THUNK_BYTES], constants[CFB_TIMING_CONSTANT_BYTES];
        CfbPatchSet rate{}, flip{}, observed{};
        const CfbTimingTarget target{hz, thunk_at, constants_rva};
        if (!cfb_timing_build_thunks(code, thunk_at, image.data(), cfb_timing_sites(kBuild),
                                     uint64_t(uintptr_t(cfb_timing_hold_action_step)), hz) ||
            !cfb_timing_plan_target(image.data(), image.size(), cfb_timing_sites(kBuild), CFB_TIMING_DEFAULT, &target,
                                    &rate, error, sizeof(error)) ||
            !cfb_frame_timing_plan_every_vblank(image.data(), image.size(), cfb_frame_timing_sites(kBuild), &flip, error,
                                               sizeof(error)) ||
            !cfb_patch_merge(&flip, &rate, error, sizeof(error)) ||
            !cfb_timing_build_observers(code, image.data()) ||
            !cfb_timing_plan_observers(image.data(), image.size(), thunk_at, 0, 1, &observed, error, sizeof(error)) ||
            !cfb_patch_merge(&flip, &observed, error, sizeof(error))) {
            std::fprintf(stderr, "Unicorn gameplay probe at %d Hz: %s\n", hz, error);
            return 1;
        }
        cfb_timing_build_constants(constants, hz);
        char kind[16];
        std::snprintf(kind, sizeof(kind), "thunk%d", hz);
        emit(kind, thunk_at, code, sizeof(code));
        std::snprintf(kind, sizeof(kind), "const%d", hz);
        emit(kind, constants_rva, constants, sizeof(constants));
        std::snprintf(kind, sizeof(kind), "patch%d", hz);
        for (size_t i = 0; i < flip.count; ++i) {
            const auto& patch = flip.items[i];
            emit("original", patch.offset, patch.original, patch.length);
            emit(kind, patch.offset, patch.replacement, patch.length);
        }
    }
    std::printf("grid %x %x %x %x\n", sites->board_owner, sites->support_check, sites->cell_lookup,
                sites->puzzle_manager);
    for (int y = -1; y <= CFB_PUZZLE_HEIGHT; ++y)
        for (int z = -2; z <= CFB_PUZZLE_DEPTH + 1; ++z)
            for (int x = -1; x <= CFB_PUZZLE_WIDTH; ++x)
                std::printf("cell %d %d %d %lld\n", x, y, z, static_cast<long long>(cfb_puzzle_cell_offset(x, y, z)));

    // The Jaguar RSQRTPS/RCPPS thunks and changes, and the table rows (exponents 128 and 127) they expand from.
    constexpr uint64_t recip_block = 0x210000000, recip_rsqrt = 0x220000000, recip_rcp = 0x220200000;
    std::vector<uint8_t> recip_code(CFB_RECIP_THUNK_BYTES), tables(2 * size_t(CFB_RECIP_TABLE_ENTRIES));
    CfbPatchSet recip{};
    if (!cfb_recip_plan(image.data(), image.size(), cfb_recip_sites(kBuild), uint64_t(uintptr_t(image.data())),
                        recip_code.data(), recip_block, recip_rsqrt, recip_rcp, &recip, error, sizeof(error))) {
        std::fprintf(stderr, "Unicorn gameplay probe: %s\n", error);
        return 1;
    }
    cfb_recip_expand(tables.data(), tables.data() + CFB_RECIP_TABLE_ENTRIES);
    std::printf("recip %llx %llx\n", static_cast<unsigned long long>(recip_rsqrt),
                static_cast<unsigned long long>(recip_rcp));
    emit("recipthunk", recip_block, recip_code.data(), recip_code.size());
    for (size_t i = 0; i < recip.count; ++i) {
        emit("reciporiginal", recip.items[i].offset, recip.items[i].original, recip.items[i].length);
        emit("recippatch", recip.items[i].offset, recip.items[i].replacement, recip.items[i].length);
    }
    emit("reciptable", 0, tables.data() + (128u << 12), 4096);
    emit("reciptable", 1, tables.data() + (127u << 12), 4096);
    emit("reciptable", 2, tables.data() + CFB_RECIP_TABLE_ENTRIES + (127u << 12), 4096);
    return 0;
}

// Stand-ins with the game's prologues and the matching epilogues, at the entries' offsets in executable memory.
const uint8_t kUpdateEpilogue[] = {0x48, 0x89, 0xf8, 0x48, 0x83, 0xc4, 0x18, 0x5b, 0x41, 0x5c, 0x41,
                                   0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3};
const uint8_t kStepEpilogue[] = {0x48, 0x89, 0xf8, 0x48, 0x81, 0xc4, 0x78, 0x0c, 0x00, 0x00, 0x5b, 0x41,
                                 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3};
const uint8_t kDoneEpilogue[] = {0x48, 0x89, 0xd8, 0x5b, 0x41, 0x5c, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3};
// lea rax, [rbx+r14]; pop rcx; pop rbx; pop r14; pop r15; pop rbp; ret
const uint8_t kLengthEpilogue[] = {0x4a, 0x8d, 0x04, 0x33, 0x59, 0x5b, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3};
const uint8_t kProcessEpilogue[] = {0x48, 0x89, 0xf8, 0x48, 0x83, 0xc4, 0x20, 0x5b, 0x41, 0x5c, 0x41,
                                    0x5e, 0x41, 0x5f, 0x5d, 0xc3};
const uint8_t kRenderEpilogue[] = {0x48, 0x89, 0xf8, 0x48, 0x83, 0xc4, 0x50, 0x5b, 0x41, 0x5c, 0x41,
                                   0x5e, 0x41, 0x5f, 0x5d, 0xc3};
const uint8_t kWorkerEpilogue[] = {0x4c, 0x89, 0xf0, 0x5b, 0x41, 0x5c, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3};
const uint8_t kPrologues[CFB_PROBE_ENTRIES][20] = {
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x18},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xec, 0x78, 0x0c, 0x00,
     0x00},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x89, 0xfb},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x41, 0x89, 0xf6},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x18},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x20},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x50},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xec, 0xf8, 0, 0, 0},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xec, 0x28, 1, 0, 0},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x4c, 0x8b, 0x37},
};

void Jump(uint8_t* at, uint64_t target) {
    const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
    std::memcpy(at, jump, 6);
    std::memcpy(at + 6, &target, 8);
}

// As the loader reads: a page that is not mapped fails instead of faulting.
int ReadDirect(uint64_t address, void* out, size_t size, void*) {
#ifdef _WIN32
    SIZE_T got = 0;
    return address && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(uintptr_t(address)), out,
                                        size, &got) &&
           got == size;
#else
    iovec local{out, size}, remote{reinterpret_cast<void*>(uintptr_t(address)), size};
    return address && process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == ssize_t(size);
#endif
}

using Entry = uint64_t(__attribute__((sysv_abi))*)(uint64_t, uint32_t);
using Reset = void(__attribute__((sysv_abi))*)(uint8_t*, uint32_t);
using Tick = void(__attribute__((sysv_abi))*)(uint8_t*);

void TestExecution() {
    const CfbProbeSites* sites = cfb_probe_sites(kBuild);
    const size_t span = 0x440000;
    const size_t block_bytes = CFB_PROBE_BLOCK_BYTES + CFB_PROBE_ACTION_BLOCK_BYTES;
    auto* image = MapPages(span, true);
    auto* block = MapPages(block_bytes, true);
    CHECK(image && block);
    if (!image || !block) return;
    uint8_t scene_epilogue[sizeof(kStepEpilogue)], animation_epilogue[sizeof(kStepEpilogue)];
    std::memcpy(scene_epilogue, kStepEpilogue, sizeof(scene_epilogue));
    std::memcpy(animation_epilogue, kStepEpilogue, sizeof(animation_epilogue));
    scene_epilogue[6] = 0xf8;
    scene_epilogue[7] = 0;
    animation_epilogue[6] = 0x28;
    animation_epilogue[7] = 1;
    const uint8_t* epilogues[] = {kUpdateEpilogue, kStepEpilogue, kDoneEpilogue, kLengthEpilogue, kUpdateEpilogue,
                                  kProcessEpilogue, kRenderEpilogue, scene_epilogue, animation_epilogue, kWorkerEpilogue};
    const size_t epilogue_sizes[] = {sizeof(kUpdateEpilogue), sizeof(kStepEpilogue), sizeof(kDoneEpilogue),
                                     sizeof(kLengthEpilogue), sizeof(kUpdateEpilogue), sizeof(kProcessEpilogue),
                                     sizeof(kRenderEpilogue), sizeof(scene_epilogue), sizeof(animation_epilogue),
                                     sizeof(kWorkerEpilogue)};
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        std::memcpy(image + sites->entries[e], kPrologues[e], sites->prologue[e]);
        std::memcpy(image + sites->entries[e] + sites->prologue[e], epilogues[e], epilogue_sizes[e]);
    }
    const uint64_t worker_index = 1;
    const uint64_t worker_arg = reinterpret_cast<uintptr_t>(&worker_index);
    // The worker reads the context index through its native job pointer.
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        const auto call = reinterpret_cast<Entry>(image + sites->entries[e]);
        const uint64_t arg = e == CFB_PROBE_RENDER_WORKER ? worker_arg : uint64_t(0x1234 + e);
        const uint64_t result = e == CFB_PROBE_RENDER_WORKER ? worker_index : arg + (e == CFB_PROBE_LENGTH ? 3 : 0);
        CHECK(call(arg, 3) == result);
    }
    CHECK(cfb_probe_build_thunks(block, uint64_t(uintptr_t(block)), image, sites));
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e)
        Jump(image + sites->entries[e], cfb_probe_thunk_code(uint64_t(uintptr_t(block)), e));
    FlushCode(nullptr, 0);
    // Patched: the same results, every callee-saved register and the stack intact, one count and the last rdi each.
    for (int round = 0; round < 3; ++round)
        for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
            const auto call = reinterpret_cast<Entry>(image + sites->entries[e]);
            const uint64_t arg = e == CFB_PROBE_RENDER_WORKER ? worker_arg : uint64_t(0x5000 + e);
            const uint64_t result = e == CFB_PROBE_RENDER_WORKER ? worker_index : arg + (e == CFB_PROBE_LENGTH ? 7 : 0);
            CHECK(call(arg, 7) == result);
        }
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        uint64_t calls = 0, last = 0;
        std::memcpy(&calls, block + e * CFB_PROBE_THUNK_BYTES, 8);
        std::memcpy(&last, block + e * CFB_PROBE_THUNK_BYTES + 8, 8);
        CHECK(calls == 3 && last == (e == CFB_PROBE_RENDER_WORKER ? worker_arg : uint64_t(0x5000 + e)));
    }
    using FloatEntry = float(__attribute__((sysv_abi))*)(float);
    CHECK(reinterpret_cast<FloatEntry>(image + sites->entries[CFB_PROBE_ANIMATION])(0.125f) == 0.125f);
    // The helpers through their jumps write exactly what the game's did, with the probe off and on.
    const uint8_t reset_original[] = {0xc7, 0x87, 0x7c, 1, 0, 0, 0, 0, 0, 0, 0x89, 0xb7, 0x78, 1, 0, 0, 0xc3};
    const uint8_t tick_original[] = {0xff, 0x87, 0x7c, 1, 0, 0, 0xc3};
    std::memcpy(image + sites->action_reset, reset_original, sizeof(reset_original));
    std::memcpy(image + sites->action_tick, tick_original, sizeof(tick_original));
    auto* actions = block + CFB_PROBE_BLOCK_BYTES;
    cfb_probe_build_action_thunks(actions, image, sites);
    Jump(image + sites->action_reset, uint64_t(uintptr_t(actions)));
    Jump(image + sites->action_tick, uint64_t(uintptr_t(actions + CFB_PROBE_ACTION_THUNK_BYTES)));
    FlushCode(nullptr, 0);
    alignas(16) uint8_t character[0x200] = {};
    const auto reset = reinterpret_cast<Reset>(image + sites->action_reset);
    const auto tick = reinterpret_cast<Tick>(image + sites->action_tick);
    uint32_t value = 77;
    std::memcpy(character + 0x17c, &value, 4);
    reset(character, 0x2005);
    uint32_t action = 0, counter = 9;
    std::memcpy(&action, character + 0x178, 4);
    std::memcpy(&counter, character + 0x17c, 4);
    CHECK(action == 0x2005 && counter == 0);
    for (int i = 0; i < 31; ++i) tick(character);
    std::memcpy(&counter, character + 0x17c, 4);
    CHECK(counter == 31);
    // With the probe on, a guest caller's return address is reported as its image offset.
    const uint8_t caller[] = {
        0x48, 0x83, 0xec, 8, 0xb8, 0x78, 0x56, 0x34, 0x12, 0xf9, 0xe8, 0, 0, 0, 0,
        0x0f, 0x92, 0xc1, 0x48, 0x83, 0xc4, 8, 0x3d, 0x78, 0x56, 0x34, 0x12,
        0x0f, 0x94, 0xc0, 0x20, 0xc8, 0x0f, 0xb6, 0xc0, 0xc3,
    };
    std::memcpy(image + 0x100, caller, sizeof(caller));
    const int32_t to_tick = int32_t(sites->action_tick - 0x10f);
    std::memcpy(image + 0x10b, &to_tick, 4);
    FlushCode(nullptr, 0);
    const CfbProbeContext context{uint64_t(uintptr_t(image)), sites, block, ReadDirect, nullptr, "test", 1, 0, nullptr, 0};
    cfb_probe_start(&context);
    using CheckTick = uint32_t(__attribute__((sysv_abi))*)(uint8_t*);
    CHECK(reinterpret_cast<CheckTick>(image + 0x100)(character) == 1);
    char out[2048];
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "; callers 0x10f"));
    std::memcpy(&counter, character + 0x17c, 4);
    CHECK(counter == 32);
    const uint8_t set_busy[] = {0xc6, 0x06, 1};
    const auto step_rva = sites->entries[CFB_PROBE_STEP];
    std::memcpy(image + step_rva + sites->prologue[CFB_PROBE_STEP], set_busy, sizeof(set_busy));
    std::memcpy(image + step_rva + sites->prologue[CFB_PROBE_STEP] + sizeof(set_busy), kStepEpilogue,
                sizeof(kStepEpilogue));
    Jump(image + step_rva, uint64_t(uintptr_t(cfb_probe_action_step)));
    FlushCode(nullptr, 0);
    uint8_t busy = 0;
    reinterpret_cast<decltype(&cfb_probe_action_step)>(image + step_rva)(character, &busy);
    uint64_t step_calls = 0;
    std::memcpy(&step_calls, block + CFB_PROBE_STEP * CFB_PROBE_THUNK_BYTES, sizeof(step_calls));
    CHECK(busy == 1 && step_calls == 4);
    cfb_probe_stop();
    UnmapPages(block, block_bytes);
    UnmapPages(image, span);
}

// The report on a model: the guest base is fake, the two globals and the frame state come from host buffers.
struct Model {
    uint64_t base = 0x7000000000ull;
    uint64_t manager_pointer = 0;
    uint64_t board_owner_pointer = 0;
    uint64_t save_data_pointer = 0;
    alignas(16) uint8_t framework[0x20]{};
    alignas(16) uint8_t manager[0x680]{};
    alignas(16) uint8_t stage[0x40]{};
    alignas(16) uint8_t player[0x200]{};
    alignas(16) uint8_t sheep[0x200]{};
    alignas(16) uint8_t model[0x470]{};
    alignas(16) uint8_t gfd[0x80]{};
    alignas(16) uint8_t controller[0x80]{};
    alignas(16) uint8_t tracks[0x40]{};
    alignas(16) uint8_t block[CFB_PROBE_BLOCK_BYTES]{};
    bool unreadable = false;
};
Model g_model;

template <typename T> void Store(uint8_t* at, size_t offset, T value) { std::memcpy(at + offset, &value, sizeof(T)); }
template <typename T> T Load(const uint8_t* at, size_t offset) {
    T value;
    std::memcpy(&value, at + offset, sizeof(T));
    return value;
}

struct NativeMeshInput {
    uint32_t unused;
    uint32_t count;
    const float* vertices;
};

struct NativeMorph {
    const NativeMeshInput* base;
    const NativeMeshInput* delta;
    float weights[32];
    uint16_t blend_count;
    uint16_t stride;
    uint8_t reserved[12];
    float* output;
    uint16_t uses;
    uint8_t padding[6];
    const void* vertex_binding;
    uint16_t binding_count;
};

struct DrawNode;
using DrawCallback = void(CFB_GUEST_ABI*)(DrawNode*, void*);
using DrawOpcode = void(CFB_GUEST_ABI*)(void*);
struct DrawCommand {
    DrawOpcode opcode;
    NativeMorph* morph;
};

struct DrawNode {
    const DrawCommand* commands;
    void* before_arg;
    void* after_arg;
    DrawCallback before;
    DrawCallback after;
    DrawNode* next;
    DrawNode* other_next;
    uint64_t other_lane;
};

struct DrawList {
    int32_t ready;
    uint8_t reserved[20];
    DrawNode* head;
    DrawNode* tail;
    DrawNode* other_head;
    DrawNode* other_tail;
    uint64_t padding;
};

static_assert(sizeof(DrawNode) == 64 && offsetof(DrawNode, after) == 0x20);
static_assert(sizeof(DrawList) == 64 && offsetof(DrawList, head) == 0x18);
static_assert(offsetof(NativeMorph, blend_count) == 0x90 && offsetof(NativeMorph, output) == 0xa0 &&
              offsetof(NativeMorph, uses) == 0xa8 && offsetof(NativeMorph, vertex_binding) == 0xb0);

constexpr struct {
    size_t begin;
    size_t end;
} kNativeRenderCode[] = {
    {0x3e09f0, 0x3e0a78}, {0x3e1470, 0x3e14ff}, {0x3ff120, 0x3ff178}, {0x3ff180, 0x3ff20b},
    {0x415d40, 0x415e83}, {0x415950, 0x415981}, {0x40cda0, 0x40ce32}, {0x4157a0, 0x4157bb},
    {0x42f880, 0x42fb91}, {0x42fba0, 0x42fc8b},
    {0x3ffe60, 0x3fff4e},
    {0x3ff2e0, 0x3ff35c}, {0x435720, 0x435767}, {0x436000, 0x436034},
    {0x6cf0f0, 0x6cf0f4}, {0x6cdb30, 0x6cdb60},
    {0x3e10e0, 0x3e1283}, {0x3ff360, 0x3ff3a0}, {0x400390, 0x4003b2},
    {0x413510, 0x41352c}, {0x415850, 0x41585e}, {0x415ed0, 0x415f7c}, {0x416540, 0x41668c}, {0x419da0, 0x419dca},
    {0x4575b0, 0x45767e}, {0x4596e0, 0x4597ab},
    {0x466810, 0x466817}, {0x466f00, 0x466f07}, {0x4670e0, 0x4670e7}, {0x46f810, 0x46f9a3},
    {0x4735f0, 0x47371d}, {0x475330, 0x475670}, {0x478b80, 0x478ccc}, {0x478e50, 0x478efe},
    {0x4781d0, 0x47830e},
    {0x582630, 0x582683}, {0x6cc3ec, 0x6cc440},
};

bool NativeRenderFingerprint(std::span<const uint8_t> image) {
    constexpr uint8_t expected[] = {
        0x50, 0x04, 0xca, 0x57, 0xa6, 0x3a, 0x39, 0x00, 0xe7, 0x02, 0xa6, 0x0d, 0x34, 0x78, 0xc0, 0x38,
        0xb8, 0x67, 0x45, 0x1b, 0xe9, 0x80, 0x16, 0x7b, 0x98, 0x8f, 0x89, 0xe8, 0xba, 0xa1, 0x4c, 0x60,
    };
    cfb::crypto::Sha256Stream hash;
    for (const auto& range : kNativeRenderCode) {
        if (range.end > image.size() || !hash.Update(image.data() + range.begin, range.end - range.begin))
            return false;
    }
    uint8_t digest[32];
    return hash.Finish(digest) && std::memcmp(digest, expected, sizeof(digest)) == 0;
}

struct NativeRenderState {
    int stage;
    int submitted;
    int completed;
    int worker_yields;
    int fence_waits;
    int flip_rate_calls;
    DrawList* waiting_list;
    std::array<uint32_t, 2> fences;
    const uint8_t* gpu_context;
    const void* binding;
};

NativeRenderState g_render_cpu{};
CfbGpuMorphSample g_morph_sample{};
int g_morph_samples = 0;
constexpr uint32_t kFenceSignaled = 0xdeadbeef;

int CaptureMorph(const CfbGpuMorphSample* sample) {
    CHECK(g_render_cpu.stage == 2);
    g_morph_sample = *sample;
    ++g_morph_samples;
    return 1;
}

void CFB_GUEST_ABI DrawBefore(DrawNode*, void* arg) {
    CHECK(arg == &g_render_cpu && g_render_cpu.stage == 0);
    g_render_cpu.stage = 1;
}

constexpr uint64_t kDrawSubmitResult = 0x5eed0000c0ffee11;

uint64_t CFB_GUEST_ABI DrawSubmit(const uint8_t* context, int mode, int reserved, int count, const void* binding) {
    CHECK(context == g_render_cpu.gpu_context + 0x2e8 && binding == g_render_cpu.binding);
    CHECK(mode == 2 && reserved == 0 && count == 1 && g_render_cpu.stage == 1);
    ++g_render_cpu.submitted;
    g_render_cpu.stage = 2;
    return kDrawSubmitResult;
}

void CFB_GUEST_ABI DrawAfter(DrawNode*, void* arg) {
    CHECK(arg == &g_render_cpu && g_render_cpu.stage == 2);
    ++g_render_cpu.completed;
    g_render_cpu.stage = 0;
}

void CFB_GUEST_ABI DrawWorkerYield() {
    ++g_render_cpu.worker_yields;
    g_render_cpu.waiting_list->ready = 0;
}

void CFB_GUEST_ABI DrawFenceYield(int delay) {
    CHECK(delay == 1);
    if (++g_render_cpu.fence_waits == 2) g_render_cpu.fences.fill(kFenceSignaled);
}

int CFB_GUEST_ABI DrawVideoStatus(int handle, uint8_t* data) {
    CHECK(handle == 42);
    Store(data, 8, uint32_t{0});
    return 0;
}

int CFB_GUEST_ABI DrawVideoRate(int handle, int rate) {
    CHECK(handle == 42 && rate == 1);
    ++g_render_cpu.flip_rate_calls;
    return 0;
}

using ConsumeDrawList = void(CFB_GUEST_ABI*)(int);

struct NativeAllocation {
    void* pointer;
    size_t size;
};
std::vector<NativeAllocation> g_morph_allocations;

void* CFB_GUEST_ABI MorphAlloc(size_t bytes) {
    void* pointer = std::malloc(bytes);
    if (!pointer) std::abort();
    g_morph_allocations.push_back({pointer, bytes});
    return pointer;
}

void* CFB_GUEST_ABI MorphAlignedAlloc(size_t alignment, size_t bytes) {
    CHECK(alignment == 16);
    return MorphAlloc(bytes);
}

void CFB_GUEST_ABI MorphFree(void* pointer) {
    for (auto& allocation : g_morph_allocations) {
        if (allocation.pointer != pointer) continue;
        std::free(pointer);
        allocation.pointer = nullptr;
        return;
    }
    CHECK(false);
}

void CFB_GUEST_ABI MorphZero(void* memory, size_t bytes) { std::memset(memory, 0, bytes); }
void* CFB_GUEST_ABI GuestMemset(void* memory, int value, size_t bytes) { return std::memset(memory, value, bytes); }
void CFB_GUEST_ABI MorphCopy(void* to, const void* from, size_t bytes) { std::memcpy(to, from, bytes); }
unsigned CFB_GUEST_ABI MorphBindingCount(unsigned) { return 1; }

void TestMorphOwner(uint8_t* code) {
    const auto allocate = reinterpret_cast<void*(CFB_GUEST_ABI*)(const uint8_t*)>(code + 0x42f880);
    const auto release = reinterpret_cast<void(CFB_GUEST_ABI*)(void*)>(code + 0x42fba0);
    std::array<uint8_t, 5600> template_vertices{};
    template_vertices.back() = 0x5a;
    uint8_t model[0x188]{}, direct[0x38]{}, piece[0x18]{};
    uint8_t* first_piece = piece;
    Store(model, 0x40, direct);
    Store(model, 0x58, &first_piece);
    Store(direct, 0, template_vertices.data());
    Store(direct, 0x10, uint32_t(template_vertices.size()));
    Store(piece, 0, template_vertices.data());
    Store(piece, 0x14, uint32_t(template_vertices.size()));
    for (const uint32_t flags : {0x40u, 0x41u}) {
        Store(model, 0x20, flags);
        const auto* owner = static_cast<const uint8_t*>(allocate(model));
        auto read_pointer = [](const uint8_t* ptr, size_t offset) {
            const uint8_t* address;
            std::memcpy(&address, ptr + offset, sizeof(address));
            return address;
        };
        const auto* first = read_pointer(owner, 0x90);
        const auto* second = read_pointer(owner, 0x98);
        CHECK(first != second && read_pointer(first, 0xb0) == first + 0xc0 &&
              read_pointer(second, 0xb0) == second + 0xc0);
        const auto* first_vertices = read_pointer(first, 0xa0);
        const auto* second_vertices = read_pointer(second, 0xa0);
        CHECK(first_vertices != second_vertices && first_vertices[5599] == 0x5a && second_vertices[5599] == 0x5a);
        const size_t start = flags == 0x40 ? 1 : 3;
        CHECK(g_morph_allocations.size() == start + 4);
        if (g_morph_allocations.size() == start + 4) {
            CHECK(g_morph_allocations[start].size == 0xd0 && g_morph_allocations[start + 2].size == 0xd0);
            CHECK(g_morph_allocations[start + 1].size == 5600 && g_morph_allocations[start + 3].size == 5600);
        }
        release(const_cast<uint8_t*>(owner));
        for (const auto& entry : g_morph_allocations) CHECK(!entry.pointer);
        g_morph_allocations.clear();
    }
}

uint64_t g_morph_index_address{};
uint32_t g_morph_index_count{};
unsigned g_morph_index_calls{};

void CFB_GUEST_ABI DrawStateStub() {}

void CFB_GUEST_ABI DrawIndexedStub(const void* context, uint32_t count, uint64_t address, uint32_t flags) {
    CHECK(context == g_render_cpu.gpu_context && count == g_morph_index_count &&
          address == g_morph_index_address && flags == 0 && g_render_cpu.stage == 2);
    ++g_morph_index_calls;
}

void TestSceneTraversal(const uint8_t* code) {
    const auto image = reinterpret_cast<uintptr_t>(code);
    uint8_t framework[0x138]{};
    DrawList auxiliary{}, prepasses[2]{}, main_lists[102]{};
    Store(framework, 0x128, &auxiliary);
    Store(framework, 0x108, prepasses);
    Store(framework, 0x118, main_lists);
    float matrix[16]{};
    matrix[3] = 4.0f;
    uint64_t stream[3] = {image + 0x3ff2e0, reinterpret_cast<uintptr_t>(matrix), 0};
    DrawNode nodes[5]{};
    for (auto& node : nodes) node.commands = reinterpret_cast<const DrawCommand*>(stream);
    auxiliary.head = auxiliary.tail = &nodes[0];
    prepasses[0].head = prepasses[0].tail = &nodes[1];
    prepasses[1].other_head = prepasses[1].other_tail = &nodes[2];
    main_lists[9].head = main_lists[9].tail = &nodes[3];
    main_lists[101].other_head = main_lists[101].other_tail = &nodes[4];
    nodes[2].after = DrawAfter; // The native prepass does not invoke node callbacks.
    CfbNativeSceneFrame frame{image, reinterpret_cast<uintptr_t>(framework), 0, CFB_SCENE_ALL_PATHS, 0b101, 32};
    CfbNativeSceneCommand commands[12]{};
    CfbNativeScenePlan plan{commands, std::size(commands), 0, 0};
    const auto capture = [&] { return cfb_native_scene_capture(ReadDirect, nullptr, &frame, &plan); };
    CHECK(capture() == CFB_SCENE_OK && plan.count == 7);
    CHECK(commands[0].pass == 0 && commands[1].pass == 1 && commands[2].bucket == 1 && commands[2].lane == 1 &&
          commands[3].pass == 3 && commands[5].pass == 4 && commands[5].bucket == 9 &&
          commands[6].pass == 5 && commands[6].bucket == 101 && commands[6].lane == 1);
    matrix[3] = 8.0f;
    CHECK(commands[0].matrix[3] == 4.0f);
    main_lists[101].ready = -1;
    CHECK(capture() == CFB_SCENE_BUSY_LIST && plan.count == 0);
    main_lists[101].ready = 0;
    nodes[4].after = DrawAfter;
    CHECK(capture() == CFB_SCENE_CALLBACK && plan.count == 0 &&
          plan.rejected_address == reinterpret_cast<uintptr_t>(DrawAfter));
    nodes[4].after = nullptr;
    stream[0] = image + 0x3ff210;
    CHECK(capture() == CFB_SCENE_COMMAND && plan.count == 0 && plan.rejected_address == stream[0]);
    stream[0] = image + 0x3ff2e0;
    nodes[4].other_next = &nodes[4];
    CHECK(capture() == CFB_SCENE_CAPACITY && plan.count == 0);
    nodes[4].other_next = nullptr;
    main_lists[101].other_tail = &nodes[3];
    CHECK(capture() == CFB_SCENE_LAYOUT && plan.count == 0 && main_lists[101].other_head == &nodes[4]);
    main_lists[101].other_tail = &nodes[4];
    CHECK(capture() == CFB_SCENE_OK && plan.count == 7);
}

void TestIndependentMorph(uint8_t* code, DrawOpcode opcode, DrawOpcode indexed, ConsumeDrawList consume, DrawList& list) {
    constexpr uint64_t kVertices0 = 0x1000000;
    constexpr uint64_t kVertices1 = 0x1001600;
    constexpr uint64_t kIndices = 0x1100000;
    constexpr uint64_t kScratchVertices = 0x1200000;
    constexpr uint64_t kScratchIndices = 0x1300000;
    constexpr uint32_t kVertexCount = 280, kStride = 20, kCapacity = kVertexCount * kStride;
    constexpr uint32_t kIndexCount = 1071;
    struct MeshMemory {
        std::array<uint8_t, kCapacity> vertices[2]{};
        std::array<uint16_t, kIndexCount> indices{};
    } memory;
    const CfbProbeRead read = [](uint64_t address, void* out, size_t bytes, void* ctx) -> int {
        const auto& mem = *static_cast<const MeshMemory*>(ctx);
        for (const auto guest : {kVertices0, kVertices1, kIndices}) {
            const bool index = guest == kIndices;
            const auto* from = index ? reinterpret_cast<const uint8_t*>(mem.indices.data())
                                     : mem.vertices[guest == kVertices1].data();
            const size_t capacity = index ? sizeof(mem.indices) : kCapacity;
            if (address >= guest && address - guest < capacity) {
                if (bytes > capacity - (address - guest)) return 0;
                std::memcpy(out, from + (address - guest), bytes);
                return 1;
            }
        }
        return ReadDirect(address, out, bytes, nullptr);
    };

    std::array<float, kVertexCount * 3> base{}, delta{};
    base[0] = 1; base[1] = 2; base[2] = 3;
    delta[0] = 4; delta[1] = 6; delta[2] = 8;
    const NativeMeshInput base_input{0, kVertexCount, base.data()}, delta_input{0, kVertexCount, delta.data()};
    alignas(16) uint8_t banks[2][0xd0]{};
    uint8_t model[0x188]{}, owner[0xa0]{}, vertex_source[0x18]{};
    Store(model, 0x20, uint32_t{0x40});
    Store(model, 0x40, vertex_source);
    Store(model, 0x180, owner);
    Store(vertex_source, 0x10, kCapacity);
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t* descriptor = banks[i];
        const uint64_t output = i == 0 ? kVertices0 : kVertices1;
        Store(owner, 0x90 + i * 8, descriptor);
        Store(descriptor, 0, &base_input);
        Store(descriptor, 8, &delta_input);
        Store(descriptor, 0x10, i == 0 ? 1.0f : 3.0f);
        Store(descriptor, 0x90, uint16_t{1});
        Store(descriptor, 0x92, uint16_t{kStride});
        Store(descriptor, 0xa0, output);
        Store(descriptor, 0xa8, uint16_t{7});
        Store(descriptor, 0xb0, descriptor + 0xc0);
        Store(descriptor, 0xb8, uint16_t{1});
        Store(descriptor, 0xc0, (uint64_t{kStride} << 48) | output);
        Store(descriptor, 0xc8, kVertexCount);
    }
    memory.vertices[1].fill(0x76);
    memory.indices.back() = 279;
    alignas(16) uint8_t scratch_descriptor[0xd0]{}, scratch_vertices[kCapacity]{};
    uint16_t scratch_indices[kIndexCount]{};
    CfbNativeMorphStorage storage{
        scratch_descriptor, scratch_vertices, scratch_indices, sizeof(scratch_descriptor),
        sizeof(scratch_vertices), sizeof(scratch_indices), kScratchVertices, kScratchIndices
    };
    CfbNativeMorphPass pass{};
    const CfbNativeMorphDraw draw_parameters{
        reinterpret_cast<uintptr_t>(opcode), reinterpret_cast<uintptr_t>(indexed), kIndices, kIndexCount, 4, 0
    };
    const auto prepare = [&] {
        return cfb_native_morph_prepare(read, &memory, reinterpret_cast<uintptr_t>(model), 1,
                                        &draw_parameters, 0.5f, &storage, &pass);
    };
    storage.vertex_capacity = 5592;
    CHECK(!prepare() && pass.vertex_bytes == 0);
    storage.vertex_capacity = kCapacity;
    storage.guest_vertices = kVertices0;
    CHECK(!prepare() && pass.vertex_bytes == 0);
    storage.guest_vertices = kScratchVertices;
    storage.index_capacity = sizeof(scratch_indices) - 1;
    CHECK(!prepare() && pass.index_bytes == 0);
    storage.index_capacity = sizeof(scratch_indices);
    Store(banks[1], 0xc8, kVertexCount + 1);
    CHECK(!prepare() && pass.vertex_bytes == 0);
    Store(banks[1], 0xc8, kVertexCount);
    Store(owner, 0x98, banks[0]);
    CHECK(!prepare() && pass.vertex_bytes == 0);
    Store(owner, 0x98, banks[1]);
    memory.indices.back() = kVertexCount;
    CHECK(!prepare() && pass.index_bytes == 0);
    memory.indices.back() = 279;
    CHECK(prepare() && pass.vertex_bytes == kCapacity && pass.descriptor_bytes == 0xd0 &&
          pass.index_bytes == sizeof(scratch_indices) && pass.commands[3] == kScratchIndices);
    if (!pass.vertex_bytes) return;
    uint64_t rebound;
    std::memcpy(&rebound, scratch_descriptor + 0xc0, sizeof(rebound));
    CHECK(rebound == ((uint64_t{kStride} << 48) | kScratchVertices));
    CHECK(scratch_indices[kIndexCount - 1] == 279 && scratch_vertices[kCapacity - 1] == 0x76);
    memory.indices.back() = 0;
    memory.vertices[1].back() = 0;

    DrawNode draw{reinterpret_cast<const DrawCommand*>(pass.commands), &g_render_cpu, &g_render_cpu,
                  DrawBefore, DrawAfter, nullptr, nullptr, 0};
    g_render_cpu.binding = scratch_descriptor + 0xc0;
    g_morph_index_address = kScratchIndices;
    g_morph_index_count = kIndexCount;
    g_morph_index_calls = 0;
    const int submitted = g_render_cpu.submitted;
    list.head = list.tail = &draw;
    consume(1);
    std::array<float, 3> blended{};
    std::memcpy(blended.data(), scratch_vertices, sizeof(blended));
    CHECK((blended == std::array<float, 3>{9, 14, 19}) && g_render_cpu.submitted == submitted + 1);
    CHECK(g_morph_index_calls == 1);
    CHECK(scratch_indices[kIndexCount - 1] == 279 && scratch_vertices[kCapacity - 1] == 0x76);
    CHECK(banks[0][0xa8] == 7 && banks[1][0xa8] == 7);

    const uint64_t image = reinterpret_cast<uintptr_t>(code);
    alignas(16) uint8_t other_descriptor[0xd0]{}, other_vertices[kCapacity]{};
    uint16_t other_indices[kIndexCount]{};
    const CfbNativeSceneMesh meshes[] = {
        {reinterpret_cast<uintptr_t>(model), 1, storage},
        {reinterpret_cast<uintptr_t>(model), 1, {other_descriptor, other_vertices, other_indices,
                                                sizeof(other_descriptor), sizeof(other_vertices), sizeof(other_indices),
                                                0x1400000, 0x1500000}},
    };
    uint8_t framework[0x138]{};
    DrawList auxiliary{};
    Store(framework, 0x128, &auxiliary);
    std::array<float, 16> matrix{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 3, 4, 5, 1};
    const uint64_t scene_program[] = {image + 0x3ff180, reinterpret_cast<uintptr_t>(banks[1]),
                                      image + 0x3ff2e0, reinterpret_cast<uintptr_t>(matrix.data()),
                                      image + 0x3ffe60, kIndices, 0,
                                      uint64_t{kIndexCount} << 32, UINT64_C(4) << 32, 0};
    auto identity_program = std::to_array(scene_program);
    identity_program[3] = 0;
    DrawNode nodes[] = {{}, {}};
    nodes[0].commands = reinterpret_cast<const DrawCommand*>(scene_program);
    nodes[1].commands = reinterpret_cast<const DrawCommand*>(identity_program.data());
    nodes[0].next = &nodes[1];
    auxiliary.head = &nodes[0];
    auxiliary.tail = &nodes[1];
    const CfbNativeSceneFrame frame{image, reinterpret_cast<uintptr_t>(framework), 0, CFB_SCENE_AUXILIARY, 0, 2};
    CfbNativeSceneCommand commands[6]{};
    CfbNativeScenePlan plan{commands, std::size(commands), 0, 0};
    CHECK(cfb_native_scene_capture(ReadDirect, nullptr, &frame, &plan) == CFB_SCENE_OK && plan.count == 6);
    CfbNativeMorphPass prepared_passes[2]{};
    size_t prepared = 0;
    matrix[12] = 20.0f;
    const CfbNativeSceneMesh alias[] = {meshes[0], meshes[0]};
    CHECK(!cfb_native_scene_prepare(read, &memory, &plan, image, 0.5f, alias, std::size(alias),
                                    prepared_passes, &prepared) && prepared == 0);
    commands[3].opcode = CFB_SCENE_VERTEX_BINDINGS;
    CHECK(!cfb_native_scene_prepare(read, &memory, &plan, image, 0.5f, meshes, std::size(meshes),
                                    prepared_passes, &prepared) && prepared == 0);
    commands[3].opcode = CFB_SCENE_MORPH;
    commands[3].operand = reinterpret_cast<uintptr_t>(banks[0]);
    CHECK(!cfb_native_scene_prepare(read, &memory, &plan, image, 0.5f, meshes, std::size(meshes),
                                    prepared_passes, &prepared) && prepared == 0);
    commands[3].operand = reinterpret_cast<uintptr_t>(banks[1]);
    CHECK(cfb_native_scene_prepare(read, &memory, &plan, image, 0.5f, meshes, std::size(meshes),
                                   prepared_passes, &prepared) && prepared == 2);
    if (prepared != 2) return;

    uint8_t encoder[0x318]{};
    std::memset(encoder, 0x57, sizeof(encoder));
    const auto original = std::to_array(encoder);
    Store(code, 0xba3e90 + 0x108, encoder);
    CfbNativeSceneTransform old{};
    CHECK(cfb_native_scene_transform_save(encoder, sizeof(encoder), &old));
    for (size_t i = 0; i < prepared; ++i) {
        DrawNode fresh{reinterpret_cast<const DrawCommand*>(prepared_passes[i].commands),
                       &g_render_cpu, &g_render_cpu, DrawBefore, DrawAfter, nullptr, nullptr, 0};
        g_render_cpu.binding = static_cast<uint8_t*>(meshes[i].storage.descriptor) + 0xc0;
        g_morph_index_address = meshes[i].storage.guest_indices;
        list.head = list.tail = &fresh;
        consume(1);
        float world_matrix[16]{};
        std::memcpy(world_matrix, encoder + 0x20, sizeof(world_matrix));
        if (i == 0) {
            CHECK(world_matrix[3] == 3.0f && world_matrix[7] == 4.0f && world_matrix[11] == 5.0f);
        } else {
            CHECK(world_matrix[0] == 1.0f && world_matrix[5] == 1.0f && world_matrix[10] == 1.0f &&
                  world_matrix[15] == 1.0f && world_matrix[3] == 0.0f);
        }
        CHECK(encoder[0x310] == i && (encoder[0x314] & 2));
    }
    CHECK(cfb_native_scene_transform_restore(encoder, sizeof(encoder), &old) &&
          std::memcmp(encoder, original.data(), sizeof(encoder)) == 0);
    CHECK(auxiliary.head == &nodes[0] && auxiliary.tail == &nodes[1] && nodes[0].next == &nodes[1]);
    Store(code, 0xba3e90 + 0x108, uint64_t{0});
}

struct EncoderTest {
    uint8_t* image;
    uint8_t* scratch;
    uint32_t* constants[2]{};
    unsigned callbacks = 0;
    bool publish = true;
};

constexpr uint64_t kInlineVertex = 0x4030201004030201ull;

void CFB_GUEST_ABI RecordConstants(DrawNode*, void* context) {
    auto& test = *static_cast<EncoderTest*>(context);
    auto* graphics = test.image + 0xba3e90;
    auto* raster = Load<uint8_t*>(graphics, 0x110);
    auto* textures = Load<uint8_t*>(graphics, 0x118);
    const auto allocate = reinterpret_cast<void*(CFB_GUEST_ABI*)(unsigned)>(test.image + 0x413510);
    const auto texture = reinterpret_cast<void(CFB_GUEST_ABI*)(void*, int, const void*)>(test.image + 0x419da0);
    CHECK(Load<uint8_t*>(graphics, 0x140) == test.scratch && test.callbacks < std::size(test.constants));
    if (test.callbacks >= std::size(test.constants)) return;

    auto* constants = static_cast<uint32_t*>(allocate(64));
    CHECK(constants && reinterpret_cast<uintptr_t>(constants) % 16 == 0);
    if (!constants) return;
    test.constants[test.callbacks] = constants;
    constants[0] = 0x3f000000u + test.callbacks++;
    const uint8_t descriptor[32] = {0x42};
    texture(textures, 0, descriptor);
    CHECK(textures[0] == 0x42 && Load<uint32_t>(textures, 0x300) == 1);
    raster[4] = 1;
    DrawBefore(nullptr, &g_render_cpu);
}

void CFB_GUEST_ABI CheckInlineVertex(DrawNode*, void* context) {
    const auto& test = *static_cast<EncoderTest*>(context);
    CHECK(g_render_cpu.stage == 1 && Load<uint64_t>(test.scratch, 0x3378) == kInlineVertex);
    CHECK(test.scratch[0xc53a] == 1);
    Store(test.scratch, 0x3378, uint64_t{0});
    test.scratch[0xc53a] = 0;
    g_render_cpu.stage = 2;
    DrawAfter(nullptr, &g_render_cpu);
}

int EncodeNativeLists(void* context) {
    auto& test = *static_cast<EncoderTest*>(context);
    const auto auxiliary = reinterpret_cast<ConsumeDrawList>(test.image + 0x3e1470);
    const auto main = reinterpret_cast<void(CFB_GUEST_ABI*)(int, int, int)>(test.image + 0x3e10e0);
    const auto allocate = reinterpret_cast<void*(CFB_GUEST_ABI*)(unsigned)>(test.image + 0x413510);
    const uint8_t shader_table[0xac]{};
    Store(test.scratch, 0xc478, shader_table + 0);
    CHECK(!allocate(CFB_SCENE_ENCODER_BYTES));
    auxiliary(0);
    main(0, 0, 0);
    const auto* graphics = test.image + 0xba3e90;
    const auto* transforms = Load<const uint8_t*>(graphics, 0x108);
    const auto* raster = Load<const uint8_t*>(graphics, 0x110);
    CHECK(transforms[0x310] == 1 && Load<float>(transforms, 0x20) == 1.0f);
    CHECK(raster[4] == 0 && (raster[0x28] & 1));
    Store(test.scratch, 0xc478, static_cast<const uint8_t*>(nullptr));
    return test.publish && test.callbacks == 2;
}

void TestIsolatedEncoder(uint8_t* code, size_t size) {
    const auto release = [](uint8_t* p) { UnmapPages(p, CFB_SCENE_ENCODER_BYTES); };
    const std::unique_ptr<uint8_t, decltype(release)> scratch(MapPages(CFB_SCENE_ENCODER_BYTES, false), release);
    CHECK(scratch != nullptr);
    if (!scratch) return;

    auto* graphics = code + 0xba3e90;
    auto* framework = code + 0xd45740;
    const auto original_context = Load<uint8_t*>(graphics, 0x140);
    const auto original_main = Load<DrawList*>(framework, 0x118);
    const auto original_aux = Load<DrawList*>(framework, 0x128);
    uint8_t transforms[0x9a0]{}, raster[0x38]{}, textures[0x310]{};
    transforms[0x310] = raster[4] = textures[0] = 0xa5;
    Store(graphics, 0x108, transforms + 0);
    Store(graphics, 0x110, raster + 0);
    Store(graphics, 0x118, textures + 0);

    EncoderTest test{code, scratch.get()};
    CfbNativeSceneRecording recording{};
    const auto record = [&](size_t bytes) {
        return cfb_native_scene_record(code, size, scratch.get(), bytes, EncodeNativeLists, &test, &recording);
    };
    CHECK(original_context && !record(CFB_SCENE_ENCODER_BYTES) && test.callbacks == 0);
    Store(graphics, 0x140, static_cast<uint8_t*>(nullptr));
    CHECK(!record(CFB_SCENE_ENCODER_BYTES - 1) && !recording.words);
    Store(graphics, 0x118, scratch.get());
    CHECK(!record(CFB_SCENE_ENCODER_BYTES) && !recording.words && test.callbacks == 0);
    Store(graphics, 0x118, textures + 0);
    CHECK(!cfb_native_scene_record(code, size, scratch.get(), CFB_SCENE_ENCODER_BYTES,
                                   [](void*) { return 1; }, nullptr, &recording) && !recording.words);

    std::array<uint64_t, 12> stream{};
    stream[0] = reinterpret_cast<uintptr_t>(code + 0x3ff2e0);
    stream[2] = reinterpret_cast<uintptr_t>(code + 0x400390);
    stream[3] = reinterpret_cast<uintptr_t>(code + 0x3ff360);
    stream[6] = kInlineVertex;
    stream[10] = 1;
    const auto* commands = reinterpret_cast<const DrawCommand*>(stream.data());
    DrawNode nodes[] = {{commands, &test, &test, RecordConstants, CheckInlineVertex, nullptr, nullptr, 0},
                        {commands, &test, &test, RecordConstants, CheckInlineVertex, nullptr, nullptr, 1}};
    DrawList auxiliary{}, main{};
    Store(framework, 0x118, &main);
    Store(framework, 0x128, &auxiliary);
    const auto submitted = g_render_cpu.submitted;
    const auto completed = g_render_cpu.completed;
    for (const bool publish : {true, false}) {
        auxiliary.head = auxiliary.tail = &nodes[0];
        main.other_head = main.other_tail = &nodes[1];
        test.callbacks = 0;
        test.publish = publish;
        const bool encoded = record(CFB_SCENE_ENCODER_BYTES);
        CHECK(encoded == publish);
        CHECK(test.callbacks == 2 && !auxiliary.head && !auxiliary.tail && !main.other_head && !main.other_tail);
        CHECK(!Load<uint8_t*>(graphics, 0x140) && Load<uint8_t*>(graphics, 0x108) == transforms &&
              Load<uint8_t*>(graphics, 0x110) == raster && Load<uint8_t*>(graphics, 0x118) == textures);
        CHECK(transforms[0x310] == 0xa5 && raster[4] == 0xa5 && textures[0] == 0xa5);
        if (encoded) {
            const auto start = reinterpret_cast<uintptr_t>(recording.words);
            for (unsigned i = 0; i < std::size(test.constants); ++i) {
                const auto address = reinterpret_cast<uintptr_t>(test.constants[i]);
                const bool owned = address >= start && address - start + 64 <= recording.bytes;
                CHECK(owned);
                if (owned) CHECK(*test.constants[i] == 0x3f000000u + i);
            }
            CHECK(test.constants[0] != test.constants[1]);
        } else {
            CHECK(!recording.words && !recording.bytes);
        }
    }
    CHECK(g_render_cpu.submitted == submitted && g_render_cpu.completed == completed + 4);
    Store(framework, 0x118, original_main);
    Store(framework, 0x128, original_aux);
    Store(graphics, 0x108, uint64_t{0});
    Store(graphics, 0x110, uint64_t{0});
    Store(graphics, 0x118, uint64_t{0});
    Store(graphics, 0x140, original_context);
}

void TestNativeRender(std::span<uint8_t> image) {
    const bool matches = NativeRenderFingerprint(image);
    CHECK(matches);
    if (!matches) return;
    CHECK(!NativeRenderFingerprint(image.first(0x415950)));
    image[0x3ff1e0] ^= 1;
    CHECK(!NativeRenderFingerprint(image));
    image[0x3ff1e0] ^= 1;
    if (!HostHasAvx()) {
        std::puts("real image: native drawing requires AVX, execution skipped");
        return;
    }

    constexpr size_t span = 0xd46000;
    const auto release = [](uint8_t* p) { UnmapPages(p, span); };
    const std::unique_ptr<uint8_t, decltype(release)> pages(MapPages(span, false), release);
    auto* const code = pages.get();
    CHECK(code != nullptr);
    if (!code) return;
    for (const auto& range : kNativeRenderCode)
        std::memcpy(code + range.begin, image.data() + range.begin, range.end - range.begin);

    constexpr size_t morph_thunk_rva = 0x3ff800;
    CfbPatchSet morph_patch{};
    char error[128]{};
    const auto* sites = cfb_probe_sites(kBuild);
    CHECK(!cfb_morph_plan(code, 0x3ff20a, nullptr, code + morph_thunk_rva, &morph_patch, error, sizeof(error)));
    code[0x3ff1e0] ^= 1;
    CHECK(!cfb_morph_plan(code, span, sites, code + morph_thunk_rva, &morph_patch, error, sizeof(error)) &&
          morph_patch.count == 0);
    code[0x3ff1e0] ^= 1;
    const bool morph_ready =
        cfb_morph_plan(code, span, sites, code + morph_thunk_rva, &morph_patch, error, sizeof(error));
    CHECK(morph_ready && morph_patch.count == 1);
    if (!morph_ready) return;
    const uint64_t overlap[] = {0x3ff181};
    CHECK(!cfb_patch_check_relocations(&morph_patch, overlap, 1, error, sizeof(error)));
    const bool morph_applied = cfb_patch_apply(code, span, &morph_patch, error, sizeof(error));
    CHECK(morph_applied);
    if (!morph_applied) return;

    const auto stub = [code](size_t rva, auto fn) {
        // An indirect jump keeps the native call's SysV arguments and stack.
        const uint8_t jump[14] = {0xff, 0x25, 0, 0, 0, 0};
        std::memcpy(code + rva, jump, sizeof(jump));
        Store(code, rva + 6, reinterpret_cast<uintptr_t>(fn));
    };
    constexpr uint32_t morph_binding_stub = 0x478350;
    stub(morph_binding_stub, DrawSubmit);
    Store(code, 0x3ff1fd, morph_binding_stub - 0x3ff201u);
    stub(0x432a50, DrawWorkerYield);
    stub(0x432a40, DrawFenceYield);
    stub(0x5852f0, DrawVideoStatus);
    stub(0x585420, DrawVideoRate);
    stub(0x3f13d0, MorphAlloc);
    stub(0x3f13e0, MorphAlignedAlloc);
    stub(0x3f1410, MorphFree);
    stub(0x402830, MorphZero);
    stub(0x402840, MorphCopy);
    stub(0x583ae0, GuestMemset);
    stub(0x40d1e0, MorphBindingCount);
    stub(0x416760, DrawStateStub);
    stub(0x416030, DrawStateStub);
    stub(0x419d20, DrawStateStub);
    stub(0x456200, DrawStateStub);
    stub(0x454c30, DrawStateStub);
    stub(0x4762c0, DrawStateStub);
    stub(0x455160, DrawIndexedStub);
    constexpr size_t executable_pages[] = {0x3e0000, 0x3e1000, 0x3ff000, 0x415000,
                                           0x40c000, 0x478000, 0x432000, 0x585000,
                                           0x3f1000, 0x402000, 0x40d000, 0x42f000,
                                           0x416000, 0x419000, 0x456000, 0x454000, 0x476000, 0x455000,
                                           0x435000, 0x436000, 0x400000, 0x413000, 0x457000, 0x459000,
                                           0x466000, 0x467000, 0x46f000, 0x473000, 0x475000,
                                           0x582000, 0x583000};
    for (const auto page : executable_pages) {
        const bool protected_page = SealCode(code + page, 4096);
        CHECK(protected_page);
        if (!protected_page) return;
    }
    const bool published = FlushCode(code, span);
    CHECK(published);
    if (!published) return;
    TestMorphOwner(code);

    using Append = void(CFB_GUEST_ABI*)(int, DrawNode*);
    using Select = void(CFB_GUEST_ABI*)(int);
    const auto append = reinterpret_cast<Append>(code + 0x3e09f0);
    const auto consume = reinterpret_cast<Select>(code + 0x3e1470);
    const auto wait = reinterpret_cast<Select>(code + 0x40cda0);
    const uint64_t guard = 0x7e0801df318652eb;
    Store(code, 0x83f688, &guard);
    auto* const framework = code + 0xd45740;
    auto* const graphics = code + 0xba3e90;
    auto* const contexts = code + 0x600000;
    constexpr size_t context_stride = 0xcbd8;
    constexpr size_t fence_pointer = 0xcbc8;
    g_render_cpu = {};
    g_morph_samples = 0;
    cfb_morph_start(code + morph_thunk_rva, ReadDirect, CaptureMorph);
    for (size_t i = 0; i < g_render_cpu.fences.size(); ++i)
        Store(contexts, i * context_stride + fence_pointer, &g_render_cpu.fences[i]);
    Store(graphics, 0xe8, contexts);
    Store(graphics, 0xc8, uint32_t{42});
    Store(framework, 0x2c, uint32_t{30});

    g_render_cpu.fences = {kFenceSignaled, 0};
    wait(0);
    CHECK(g_render_cpu.fence_waits == 0 && g_render_cpu.fences[1] == 0);
    wait(1);
    CHECK(g_render_cpu.fence_waits == 2 && g_render_cpu.fences[1] == kFenceSignaled);
    CHECK(g_render_cpu.flip_rate_calls == 2);

    DrawList lists[2]{};
    Store(framework, 0x118, &lists[0]);
    Store(framework, 0x120, &lists[1]);
    Store(framework, 0x128, &lists[0]);
    Store(framework, 0x130, &lists[1]);
    const uint32_t binding[20]{}, extra_binding[20]{};
    const std::array<float, 3> base{1, 2, 3}, delta{4, 6, 8};
    const NativeMeshInput base_input{0, 1, base.data()}, delta_input{0, 1, delta.data()};
    std::array<float, 3> vertices{}, extra_vertices{};
    NativeMorph morph{&base_input, &delta_input, {1}, 1, 12, {}, vertices.data(), 0, {}, binding, 1};
    NativeMorph extra_morph{&base_input, &delta_input, {2}, 1, 12, {}, extra_vertices.data(), 0, {}, extra_binding, 1};
    const auto draw_morph = reinterpret_cast<DrawOpcode>(code + 0x3ff180);
    const DrawCommand stream[] = {{draw_morph, &morph}, {}}, extra_stream[] = {{draw_morph, &extra_morph}, {}};
    DrawNode draw{stream, &g_render_cpu, &g_render_cpu, DrawBefore, DrawAfter, nullptr, nullptr, 0};
    DrawNode extra_draw{extra_stream, &g_render_cpu, &g_render_cpu, DrawBefore, DrawAfter, nullptr, nullptr, 0};
    DrawNode tail{};
    DrawNode other{};
    other.other_lane = 1;
    g_render_cpu.binding = binding;
    g_render_cpu.gpu_context = contexts;
    Store(graphics, 0x140, contexts);
    append(0, &draw);
    append(0, &tail);
    append(0, &other);
    CHECK(lists[0].head == &draw && lists[0].tail == &tail && draw.next == &tail && tail.next == nullptr);
    CHECK(lists[0].other_head == &other && lists[0].other_tail == &other);
    lists[0].ready = -1;
    g_render_cpu.waiting_list = &lists[0];
    consume(0);
    CHECK(g_render_cpu.worker_yields == 1 && lists[0].head == nullptr && lists[0].tail == nullptr);
    CHECK(lists[0].other_head == &other && morph.uses == 1 && (vertices == std::array<float, 3>{5, 8, 11}));
    CHECK(g_morph_samples == 1 && g_morph_sample.descriptor == reinterpret_cast<uintptr_t>(&morph) &&
          g_morph_sample.vertices == reinterpret_cast<uintptr_t>(vertices.data()) &&
          g_morph_sample.written_bytes == 12 && g_morph_sample.binding == reinterpret_cast<uintptr_t>(binding));
    consume(0);
    CHECK(g_render_cpu.submitted == 1 && g_render_cpu.completed == 1);

    // The hooked opcode hands the native RAX back to the command stream walker.
    NativeMorph bound_morph = morph;
    const DrawCommand bound_stream[] = {{draw_morph, &bound_morph}, {}};
    struct {
        void* owner;
        const DrawCommand* next;
    } cursor{nullptr, bound_stream};
    g_render_cpu.stage = 1;
    const auto draw_morph_result = reinterpret_cast<uint64_t(CFB_GUEST_ABI*)(void*)>(code + 0x3ff180);
    CHECK(draw_morph_result(&cursor) == kDrawSubmitResult && cursor.next == bound_stream + 1);
    CHECK(bound_morph.uses == 2 && morph.uses == 1 && g_morph_samples == 1 && g_render_cpu.stage == 2);
    g_render_cpu.stage = 0;
    --g_render_cpu.submitted;

    morph.weights[0] = 2;
    append(0, &draw);
    consume(0);
    CHECK(g_render_cpu.submitted == 2 && g_render_cpu.completed == 2);
    CHECK(g_morph_samples == 1 && morph.uses == 2 && (vertices == std::array<float, 3>{5, 8, 11}));

    g_render_cpu.gpu_context = contexts + context_stride;
    g_render_cpu.binding = extra_binding;
    Store(graphics, 0x140, g_render_cpu.gpu_context);
    Store(framework, 0x154, uint32_t{1});
    append(0, &extra_draw);
    CHECK(lists[0].head == nullptr && lists[1].head == &extra_draw);
    consume(1);
    CHECK(g_render_cpu.submitted == 3 && g_render_cpu.completed == 3);
    CHECK(extra_morph.uses == 1 && (extra_vertices == std::array<float, 3>{9, 14, 19}));
    CHECK(morph.uses == 2 && (vertices == std::array<float, 3>{5, 8, 11}));
    CHECK(g_morph_samples == 2 && g_morph_sample.descriptor == reinterpret_cast<uintptr_t>(&extra_morph) &&
          g_morph_sample.vertices == reinterpret_cast<uintptr_t>(extra_vertices.data()) &&
          g_morph_sample.binding == reinterpret_cast<uintptr_t>(extra_binding));
    TestSceneTraversal(code);
    TestIndependentMorph(code, draw_morph, reinterpret_cast<DrawOpcode>(code + 0x3ffe60), consume, lists[1]);
    TestIsolatedEncoder(code, span);
}

int ReadModel(uint64_t address, void* out, size_t size, void*) {
    const CfbProbeSites* sites = cfb_probe_sites(kBuild);
    if (g_model.unreadable || !address) return 0;
    if (address == g_model.base + sites->puzzle_manager) {
        std::memcpy(out, &g_model.manager_pointer, size);
        return 1;
    }
    if (address == g_model.base + sites->board_owner) {
        std::memcpy(out, &g_model.board_owner_pointer, size);
        return 1;
    }
    if (address == g_model.base + 0xb3cce8) {
        std::memcpy(out, &g_model.save_data_pointer, size);
        return g_model.save_data_pointer != 0;
    }
    if (address >= g_model.base + sites->framework && address < g_model.base + sites->framework + 0x20) {
        std::memcpy(out, g_model.framework + (address - g_model.base - sites->framework), size);
        return 1;
    }
    return ReadDirect(address, out, size, nullptr);
}

// One engine frame of the model: the frame count and the time, and the player's animation by its real time.
void Frame(float dt, float animation_rate = 1.0f) {
    uint32_t count = 0;
    float total = 0.0f, time = 0.0f;
    std::memcpy(&count, g_model.framework + 0xc, 4);
    std::memcpy(&total, g_model.framework + 4, 4);
    std::memcpy(&time, g_model.tracks + 4, 4);
    Store(g_model.framework, 0xc, count + 1);
    Store(g_model.framework, 4, total + dt);
    Store(g_model.tracks, 4, time + dt * animation_rate);
}

void TestReport() {
    const CfbProbeSites* sites = cfb_probe_sites(kBuild);
    g_model = Model{};
    // The manager's slot holds one player object; the action path steps another of the same class, as in sessions
    // 020 and 021: the stepped object with id 0 is player 1.
    alignas(16) static uint8_t slot[0x200];
    std::memset(slot, 0, sizeof(slot));
    Store(slot, 0, g_model.base + sites->player_vtable);
    Store(g_model.manager, 0x88, uint64_t(uintptr_t(slot)));
    Store(g_model.manager, 0x668, uint64_t(uintptr_t(g_model.stage)));
    Store(g_model.stage, 0x18, 1u);
    Store(g_model.stage, 0x1c, 1u);
    Store(g_model.player, 0, g_model.base + sites->player_vtable);
    Store(g_model.player, 0xe0, int32_t(0));
    Store(g_model.sheep, 0, g_model.base + 0x834000);
    Store(g_model.sheep, 0xe0, int32_t(3));
    Store(g_model.player, 0x20, uint64_t(uintptr_t(g_model.model)));
    Store(g_model.model, 0x468, uint64_t(uintptr_t(g_model.gfd)));
    Store(g_model.gfd, 0x70, uint64_t(uintptr_t(g_model.controller)));
    Store(g_model.controller, 8, uint64_t(uintptr_t(g_model.tracks)));
    Store(g_model.controller, 0x64, uint16_t(1));
    Store(g_model.controller, 0x66, uint16_t(0));
    Store(g_model.controller, 0x24, uint16_t(0));
    Store(g_model.player, 0x18c, 0x281u);
    Store(g_model.player, 0x190, 0x10000000u);
    const CfbProbeContext context{g_model.base, sites, g_model.block, ReadModel, nullptr,
                                  "60 FPS test", 1, 0, nullptr, 0};
    char out[4096];
    CHECK(!cfb_probe_report(10.0, out, sizeof(out))); // not started
    cfb_probe_start(&context);
    CHECK(cfb_probe_report(10.0, out, sizeof(out)) &&
          Has(out, "Gameplay (10.0 s): 60 FPS test; no puzzle manager") &&
          Has(out, "no measurement: the instrumented functions did not run"));
    g_model.manager_pointer = uint64_t(uintptr_t(g_model.manager));
    // A sheep ticks beside the character that the step thunk saw.
    cfb_probe_action_reset(g_model.player, 0, 0);
    for (int i = 0; i < 30; ++i) {
        Frame(1.0f / 60.0f);
        cfb_probe_action_tick(g_model.player, 0);
        cfb_probe_action_tick(g_model.sheep, 0);
        for (const int e : {CFB_PROBE_UPDATE, CFB_PROBE_STEP}) {
            uint64_t calls = 0;
            std::memcpy(&calls, g_model.block + e * CFB_PROBE_THUNK_BYTES, 8);
            Store(g_model.block, e * CFB_PROBE_THUNK_BYTES, calls + 1);
            Store(g_model.block, e * CFB_PROBE_THUNK_BYTES + 8, uint64_t(uintptr_t(g_model.player)));
        }
    }
    Store(g_model.player, 0xf4, int32_t(1));
    cfb_probe_action_reset(g_model.player, 0, 0);
    Store(g_model.block, CFB_PROBE_TASK_UPDATE * CFB_PROBE_THUNK_BYTES, uint64_t(30));
    Store(g_model.block, CFB_PROBE_PROCESS * CFB_PROBE_THUNK_BYTES, uint64_t(90));
    Store(g_model.block, CFB_PROBE_RENDER * CFB_PROBE_THUNK_BYTES, uint64_t(30));
    Store(g_model.block, CFB_PROBE_SCENE_DRAW * CFB_PROBE_THUNK_BYTES, uint64_t(60));
    Store(g_model.block, CFB_PROBE_ANIMATION * CFB_PROBE_THUNK_BYTES, uint64_t(300));
    Store(g_model.block, CFB_PROBE_RENDER_WORKER * CFB_PROBE_THUNK_BYTES, uint64_t(31));
    CHECK(cfb_probe_report(0.5, out, sizeof(out)));
    CHECK(Has(out, "task updates 60.0/s, game process dispatches 180.0/s, render preparations 60.0/s, scene draws 120.0/s, "
                   "animation evaluations 600.0/s, final render jobs 62.0/s; engine elapsed +0.50 s"));
    CHECK(Has(out, "stage 1 floor 1; manager slot +0x88 0x") && Has(out, "id 0, is not the stepped object)") &&
          Has(out, "engine 60.0 frames/s; action step 1.00 a frame (60.0/s), character update 60.0/s"));
    CHECK(Has(out, "counter ticks 120.0/s (player 1 60.0/s), action starts 4.0/s (player 1 2)") &&
          Has(out, "id 0 (player 1)") && Has(out, "busiest 0x") && Has(out, "2 characters"));
    CHECK(!Has(out, "; callers 0x")); // called from this test, not from the image
    CHECK(!Has(out, "Gameplay actions") && !Has(out, "Gameplay example"));
    for (int i = 0; i < 15; ++i) {
        Frame(1.0f / 30.0f, 2.0f);
        cfb_probe_action_tick(g_model.player, 0);
    }
    cfb_probe_action_reset(g_model.player, 0, 0);
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "counter ticks 15.0/s (player 1 15.0/s)") &&
          !Has(out, "Gameplay actions"));
    // Nothing ran: inactive, never a silent zero; steps for other characters only: player 1 not among them.
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "no measurement: the instrumented functions did not run"));
    Store(g_model.block, CFB_PROBE_STEP * CFB_PROBE_THUNK_BYTES, uint64_t(1000));
    for (int i = 0; i < 5; ++i) cfb_probe_action_tick(g_model.sheep, 0);
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "player 1 not among the stepped objects"));
    Store(g_model.block, CFB_PROBE_STEP * CFB_PROBE_THUNK_BYTES, uint64_t(2000));
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "player 1 idle: no action ran"));
    // Session 029: after multiplayer the step entry still names a freed object; it is never described from stale memory.
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && !Has(out, "last stepped"));
    const uint64_t player_vtable = g_model.base + sites->player_vtable;
    Store(g_model.player, 0, uint64_t(0xfffffff80000aaaaull) + g_model.base);
    Store(g_model.block, CFB_PROBE_STEP * CFB_PROBE_THUNK_BYTES, uint64_t(2010));
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, " (released)") && !Has(out, "class image+0xfffffff8"));
    Store(g_model.player, 0, player_vtable);
    // A player 2 object of the same class is not player 1; a sheep's actions never count as the player's.
    Store(g_model.player, 0xe0, int32_t(1));
    cfb_probe_action_reset(g_model.player, 0, 0);
    cfb_probe_action_reset(g_model.sheep, 0, 0);
    cfb_probe_action_reset(g_model.sheep, 0, 0);
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "action starts 3.0/s (player 1 0)"));
    // The manager states, each named.
    Store(g_model.manager, 0x88, uint64_t(0));
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "manager slot +0x88 empty"));
    Store(g_model.manager, 0x668, uint64_t(0));
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "; no stage;"));
    g_model.unreadable = true;
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "puzzle manager unreadable"));
    g_model.unreadable = false;
    char small[32];
    CHECK(cfb_probe_report(1.0, small, sizeof(small)) && std::strlen(small) < sizeof(small));

    std::memset(g_model.block, 0, sizeof(g_model.block));
    const CfbProbeContext baseline{g_model.base, sites, g_model.block, ReadModel, nullptr, "30 FPS", 0, 0, nullptr, 0};
    cfb_probe_start(&baseline);
    for (int frame = 0; frame < 30; ++frame) Frame(1.0f / 30.0f);
    Store(g_model.block, CFB_PROBE_TASK_UPDATE * CFB_PROBE_THUNK_BYTES, uint64_t(30));
    Store(g_model.block, CFB_PROBE_RENDER * CFB_PROBE_THUNK_BYTES, uint64_t(30));
    Store(g_model.block, CFB_PROBE_RENDER_WORKER * CFB_PROBE_THUNK_BYTES, uint64_t(30));
    Store(g_model.block, CFB_PROBE_STEP * CFB_PROBE_THUNK_BYTES, uint64_t(30));
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "task updates 30.0/s") &&
          Has(out, "render preparations 30.0/s") && Has(out, "final render jobs 30.0/s; engine elapsed +1.00 s") &&
          Has(out, "action step 1.00 a frame (30.0/s)") && !Has(out, "counter ticks"));
    g_model.unreadable = true;
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && !Has(out, "engine elapsed"));
    g_model.unreadable = false;
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && !Has(out, "engine elapsed"));
    Frame(0.5f);
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "engine elapsed +0.50 s"));
    cfb_probe_stop();
}

// The 30 Hz action loop's thunk, run in front of a stand-in character update with the game's frame and loop: the
// stand-in's step adds one to +0x300 per call and the update returns its busy flag [rbp-0x31].
using Update = uint32_t(__attribute__((sysv_abi))*)(uint8_t*);
int g_hold_answer = 0;
__attribute__((sysv_abi)) int Hold(const uint8_t*) { return g_hold_answer; }

void TestTickThunk() {
    const CfbTimingSites* timing = cfb_timing_sites(kBuild);
    std::vector<uint8_t> real = RealImage();
    // The thunks read the SYNC call's displacement at script_sync + 0x1b and the interface windows (up to 0x389fc0).
    const size_t span = (std::max<size_t>(0x3a0000, size_t(timing->script_sync) + 0x20) + 0xfff) & ~size_t(0xfff);
    const size_t thunk_span = (size_t(CFB_TIMING_TICK_THUNK_BYTES) + 0xfff) & ~size_t(0xfff);
    auto* image = MapPages(span, true);
    auto* page = MapPages(thunk_span, true);
    CHECK(image && page);
    if (!image || !page) return;
    std::memset(image, 0xcc, span);
    // 0x19e7c0: the game's prologue and frame, r14 = character, busy = 0, then jump to the loop site.
    const uint8_t enter[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83,
                             0xec, 0x58, 0x49, 0x89, 0xfe, 0xc6, 0x45, 0xcf, 0x00, 0xe9};
    std::memcpy(image + 0x19e7c0, enter, sizeof(enter));
    const int32_t to_loop = int32_t(0x19e7f7 - (0x19e7c0 + sizeof(enter) + 4));
    std::memcpy(image + 0x19e7c0 + sizeof(enter), &to_loop, 4);
    // The loop site and body as the game has them, the body's call aimed at a stand-in step.
    const uint8_t loop[] = {0x41, 0x8b, 0x9e, 0x40, 0x02, 0x00, 0x00, 0x85, 0xdb, 0x7e, 0x1d, 0x4c, 0x8d, 0x7d, 0xcf};
    std::memcpy(image + 0x19e7f7, loop, sizeof(loop));
    const uint8_t body[] = {0x4c, 0x89, 0xf7, 0x4c, 0x89, 0xfe, 0xe8, 0, 0, 0, 0, 0xff, 0xcb, 0x75, 0xf1};
    std::memcpy(image + 0x19e810, body, sizeof(body));
    const int32_t to_step = int32_t(0x19e9c0 - (0x19e816 + 5));
    std::memcpy(image + 0x19e817, &to_step, 4);
    // 0x19e81f: return the busy flag through the game's epilogue.
    const uint8_t leave[] = {0x0f, 0xb6, 0x45, 0xcf, 0x48, 0x83, 0xc4, 0x58, 0x5b, 0x41, 0x5c,
                             0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3};
    std::memcpy(image + 0x19e81f, leave, sizeof(leave));
    // 0x19e9c0: the stand-in step, inc dword [rdi+0x300]; mov byte [rsi], 0; ret
    const uint8_t step[] = {0xff, 0x87, 0x00, 0x03, 0x00, 0x00, 0xc6, 0x06, 0x00, 0xc3};
    std::memcpy(image + 0x19e9c0, step, sizeof(step));
    if (!real.empty()) CHECK(std::memcmp(image + 0x19e7f7, real.data() + 0x19e7f7, sizeof(loop)) == 0);
    CHECK(cfb_timing_build_tick_thunk(page, uint64_t(uintptr_t(page)), image, timing, uint64_t(uintptr_t(Hold))));
    const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
    const uint64_t thunk = uint64_t(uintptr_t(page));
    std::memcpy(image + 0x19e7f7, jump, 6);
    std::memcpy(image + 0x19e7f7 + 6, &thunk, 8);
    FlushCode(nullptr, 0);
    const auto update = reinterpret_cast<Update>(image + 0x19e7c0);
    alignas(16) uint8_t character[0x400] = {};
    auto steps_run = [&] {
        uint32_t n = 0;
        std::memcpy(&n, character + 0x300, 4);
        return n;
    };
    // Run: the original loop, once per step, busy cleared by the step; held: no step, busy set.
    for (const int32_t steps : {1, 2, 0}) {
        std::memcpy(character + 0x240, &steps, 4);
        std::memset(character + 0x300, 0, 4);
        g_hold_answer = 0;
        const uint32_t busy_run = update(character);
        CHECK(steps_run() == uint32_t(steps) && busy_run == 0);
        g_hold_answer = 1;
        const uint32_t busy_held = update(character);
        CHECK(steps_run() == uint32_t(steps) && busy_held == 1);
    }
    UnmapPages(page, thunk_span);
    UnmapPages(image, span);
}

std::vector<uint8_t> DecodeBase64(const std::string& text) {
    static const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<uint8_t> bytes;
    uint32_t bits = 0;
    int count = 0;
    for (const char c : text) {
        if (c == '=') break;
        const size_t value = alphabet.find(c);
        if (value == std::string::npos) return {};
        bits = bits << 6 | uint32_t(value);
        if ((count += 6) >= 8) bytes.push_back(uint8_t(bits >> (count -= 8)));
    }
    return bytes;
}

unsigned ReadEpisodeTimes(const std::string& piece) {
    static char copy[262144];
    for (int i = 0; i < 200; ++i) {
        const size_t size = cfb_probe_capture_episode_report(0, copy, sizeof(copy));
        if (std::string(copy, size) != piece) return 1;
    }
    return 0;
}

#ifdef _WIN32
DWORD WINAPI ReadEpisodeRepeatedly(void* expected) {
    return ReadEpisodeTimes(*static_cast<const std::string*>(expected));
}
#else
void* ReadEpisodeRepeatedly(void* expected) {
    return reinterpret_cast<void*>(uintptr_t(ReadEpisodeTimes(*static_cast<const std::string*>(expected))));
}
#endif

// 0 when the reader finished within 30 s and every copy matched.
unsigned ReadEpisodeConcurrently(const std::string& expected, size_t report_size, bool& stable) {
    static char whole[262144];
#ifdef _WIN32
    HANDLE reader = CreateThread(nullptr, 0, ReadEpisodeRepeatedly, const_cast<std::string*>(&expected), 0, nullptr);
    CHECK(reader != nullptr);
    for (int i = 0; i < 200; ++i) stable = stable && cfb_probe_capture_report(whole, sizeof(whole)) == report_size;
    DWORD reader_result = 1;
    if (reader) {
        CHECK(WaitForSingleObject(reader, 30000) == WAIT_OBJECT_0);
        GetExitCodeThread(reader, &reader_result);
        CloseHandle(reader);
    }
    return reader_result;
#else
    pthread_t reader;
    const bool started = pthread_create(&reader, nullptr, ReadEpisodeRepeatedly, const_cast<std::string*>(&expected)) == 0;
    CHECK(started);
    for (int i = 0; i < 200; ++i) stable = stable && cfb_probe_capture_report(whole, sizeof(whole)) == report_size;
    if (!started) return 1;
    timespec deadline{};
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 30;
    void* result = reinterpret_cast<void*>(uintptr_t(1));
    const bool joined = pthread_timedjoin_np(reader, &result, &deadline) == 0;
    CHECK(joined);
    if (!joined) pthread_detach(reader);
    return joined ? unsigned(uintptr_t(result)) : 1;
#endif
}

// The pieces the session log persists must add up to the whole capture, and a section must give them back exactly.
void TestCapturePieces(const char* report, size_t report_size, const uint8_t* fixture, size_t fixture_size,
                       size_t episode_fixture_size) {
    CHECK(cfb_probe_capture_completed() == 1);
    static char header[8192], piece[262144];
    const size_t header_size = cfb_probe_capture_header(header, sizeof(header));
    const size_t piece_size = cfb_probe_capture_episode_report(0, piece, sizeof(piece));
    CHECK(header_size && piece_size && header_size + piece_size == report_size &&
          std::memcmp(report, header, header_size) == 0 && std::memcmp(report + header_size, piece, piece_size) == 0);
    // The loader's episode buffer is larger than `piece`, so a full episode never reaches its clip at size - 1.
    CHECK(piece_size + 1 < sizeof(piece) && !cfb_probe_capture_episode_report(1, piece, sizeof(piece)) &&
          cfb_probe_capture_episode_report(0, piece, 16) == 15);
    static uint8_t episode_fixture[65536];
    const size_t episode_bytes = cfb_probe_capture_episode_fixture(0, episode_fixture, sizeof(episode_fixture));
    CHECK(episode_bytes == episode_fixture_size && 44 + episode_bytes == fixture_size &&
          std::memcmp(fixture + 44, episode_fixture, episode_bytes) == 0);
    CHECK(!cfb_probe_capture_episode_fixture(1, episode_fixture, sizeof(episode_fixture)));

    char layout[512];
    CHECK(cfb_probe_capture_layout(layout, sizeof(layout)) && Has(layout, "build CUSA14836-1.00") &&
          Has(layout, "board owner RVA 0xb5ca48 +0x78260") && Has(layout, "window 12 before, 90 after | newest episodes kept 6"));
    static char note[65536];
    const size_t note_size = cfb_probe_crash_note(1, note, sizeof(note));
    CHECK(note_size && std::string(note, note_size).rfind("Crash during capture | episodes stored 1, persisted above 1, "
                                                            "recording no", 0) == 0);

    const std::string expected(piece, cfb_probe_capture_episode_report(0, piece, sizeof(piece)));
    bool stable = true;
    const unsigned reader_result = ReadEpisodeConcurrently(expected, report_size, stable);
    CHECK(stable && reader_result == 0);

    const std::string visible = std::string(header, header_size) + "EPISODE 1 summary";
    static char section[1 << 20];
    static uint8_t scratch[1 << 19];
    CHECK(!cfb_puzzle_log_section(section, 256, "episode", 1, visible.data(), visible.size(), piece, piece_size,
                                  episode_fixture, episode_bytes, scratch, sizeof(scratch)) &&
          !section[0]);
    const size_t section_size = cfb_puzzle_log_section(section, sizeof(section), "episode", 1, visible.data(),
                                                       visible.size(), piece, piece_size, episode_fixture,
                                                       episode_bytes, scratch, sizeof(scratch));
    CHECK(section_size > 0);
    std::istringstream lines(std::string(section, section_size));
    std::string line, data, payload, end, body;
    while (std::getline(lines, line)) {
        if (line.rfind("PUZZLE DATA ", 0) == 0) {
            CHECK(line.size() <= 12 + CFB_PUZZLE_LOG_DATA_CHARS);
            data += line.substr(12);
        } else if (line.rfind("PUZZLE PAYLOAD | ", 0) == 0) {
            payload = line;
        } else if (line.rfind(CFB_PUZZLE_LOG_END, 0) == 0) {
            end = line;
        } else if (line.rfind(CFB_PUZZLE_LOG_BEGIN, 0) != 0) {
            body += line + "\n";
        }
        CHECK(line.find('\0') == std::string::npos && line.find('\r') == std::string::npos);
    }
    char crc_text[16];
    std::snprintf(crc_text, sizeof(crc_text), "%08x", cfb_puzzle_log_crc32(0, (visible + "\n").data(), visible.size() + 1));
    CHECK(std::string(section, section_size).rfind("=== CFB PUZZLE CAPTURE BEGIN | episode 1 | format 1 ===\n", 0) == 0 &&
          end == std::string("=== CFB PUZZLE CAPTURE END | episode 1 | text crc32 ") + crc_text + " ===" &&
          body == visible + "\n");
    CHECK(Has(payload, "| zlib+base64 | text " + std::to_string(piece_size) + " | fixture " +
                           std::to_string(episode_bytes) + " | ") &&
          Has(payload, "| encoded " + std::to_string(data.size()) + " in "));

    const std::vector<uint8_t> packed = DecodeBase64(data);
    std::vector<uint8_t> unpacked(piece_size + episode_bytes + 1);
    uLongf unpacked_size = uLongf(unpacked.size());
    CHECK(!packed.empty() &&
          uncompress(unpacked.data(), &unpacked_size, packed.data(), uLong(packed.size())) == Z_OK &&
          unpacked_size == piece_size + episode_bytes && std::memcmp(unpacked.data(), piece, piece_size) == 0 &&
          std::memcmp(unpacked.data() + piece_size, episode_fixture, episode_bytes) == 0);

    char plain[4096];
    const size_t note_line = std::string_view(note, note_size).find('\n') + 1;
    const size_t plain_size = cfb_puzzle_log_plain_section(plain, sizeof(plain), "crash", 2, note, note_line, "crash handler");
    CHECK(plain_size && Has(plain, "PUZZLE PAYLOAD | format 1 | none (crash handler)\n") &&
          Has(plain, "=== CFB PUZZLE CAPTURE END | crash 2 | text crc32 ") &&
          !cfb_puzzle_log_plain_section(plain, 64, "crash", 2, note, std::strlen(note), "crash handler") && !plain[0]);
}

// The pull capture on a model grid: the episode survives later steps, an empty cell is told from an unreadable one,
// and the grid comes from the global the game's own support check reads.
void TestPuzzleCapture() {
    const CfbProbeSites* sites = cfb_probe_sites(kBuild);
    CHECK(sites && sites->board_owner == 0xb5ca48 && sites->board_owner != sites->puzzle_manager);
    CHECK(cfb_puzzle_cell_offset(0, 0, 0) == 0x38 && cfb_puzzle_cell_offset(8, 12, 11) == 0x38 + 12 * 0x2800 +
          11 * 0x280 + 8 * 0x28 && cfb_puzzle_cell_offset(15, 47, 15) == 0x38 + 47 * 0x2800 + 15 * 0x280 + 15 * 0x28);
    // Past an edge, the cell the game's lookup wraps to: a board scrolled to z 16 and 17 is read, never refused.
    CHECK(cfb_puzzle_cell_offset(16, 0, 0) == cfb_puzzle_cell_offset(0, 0, 0) &&
          cfb_puzzle_cell_offset(0, 48, 0) == cfb_puzzle_cell_offset(0, 0, 0) &&
          cfb_puzzle_cell_offset(8, 12, 16) == cfb_puzzle_cell_offset(8, 12, 0) &&
          cfb_puzzle_cell_offset(8, 12, 17) == cfb_puzzle_cell_offset(8, 12, 1) &&
          cfb_puzzle_cell_offset(-1, 0, 0) == cfb_puzzle_cell_offset(15, 0, 0) &&
          cfb_puzzle_cell_offset(0, -1, 0) == cfb_puzzle_cell_offset(0, 47, 0) &&
          cfb_puzzle_cell_offset(-17, -49, -33) == cfb_puzzle_cell_offset(15, 47, 15) &&
          cfb_puzzle_cell_offset(INT32_MIN, INT32_MAX, INT32_MIN) ==
              cfb_puzzle_cell_offset(0, INT32_MAX % 48, 0));
    for (int32_t v = -100; v <= 100; ++v) {
        const int64_t offset = cfb_puzzle_cell_offset(v, v * 3, -v);
        CHECK(offset >= 0x38 && offset < 0x38 + CFB_PUZZLE_HEIGHT * 0x2800 && (offset - 0x38) % 0x28 == 0);
    }

    g_model = Model{};
    std::vector<uint8_t> owner(0x78268), grid(0x38 + CFB_PUZZLE_HEIGHT * 0x2800);
    alignas(16) static uint8_t actor[0x900], body[0x600], block[0x100], pulled[0x100];
    std::memset(actor, 0, sizeof(actor));
    std::memset(body, 0, sizeof(body));
    Store(block, 0xe0, int32_t(5));
    Store(pulled, 0xe0, int32_t(1));
    Store(owner.data(), 0x78260, uint64_t(uintptr_t(grid.data())));
    const auto cell = [&](int x, int y, int z) { return grid.data() + cfb_puzzle_cell_offset(x, y, z); };
    Store(cell(8, 12, 11), 0x10, 1u);
    Store(cell(8, 12, 11), 0x18, uint64_t(uintptr_t(block)));
    Store(cell(8, 13, 12), 0x10, 1u);
    Store(cell(8, 13, 12), 0x20, uint64_t(uintptr_t(pulled)));
    g_model.manager_pointer = uint64_t(uintptr_t(g_model.manager));
    g_model.board_owner_pointer = uint64_t(uintptr_t(owner.data()));
    Store(g_model.manager, 0x668, uint64_t(uintptr_t(g_model.stage)));
    Store(g_model.stage, 0x18, 1u);
    Store(g_model.stage, 0x1c, 1u);
    // Session 064, frame 2264: player 1 holds the block at (8,13,12) from (8,13,11).
    Store(actor, 0, g_model.base + sites->player_vtable);
    Store(actor, 0xe0, int32_t(0));
    Store(actor, 0x20, uint64_t(uintptr_t(body)));
    const int32_t grid_cell[3] = {8, 13, 11}, behind[3] = {8, 13, 10}, held[3] = {8, 13, 12};
    std::memcpy(actor + 0xf0, grid_cell, sizeof(grid_cell));
    std::memcpy(actor + 0x138, grid_cell, sizeof(grid_cell));
    std::memcpy(actor + 0x718, grid_cell, sizeof(grid_cell));
    std::memcpy(actor + 0x868, held, sizeof(held));
    Store(actor, 0x878, 5u);
    Store(actor, 0x18c, 2u);
    const float world[3] = {1200, 1875, 1650};
    std::memcpy(body + 0x5d0, world, sizeof(world));
    const auto object = uint64_t(uintptr_t(actor));
    const CfbProbeContext context{g_model.base, sites, g_model.block, ReadModel, nullptr, "30 FPS", 0, 30, nullptr, 0};
    cfb_probe_start(&context);
    static char out[262144];
    CHECK(!cfb_probe_capture_report(out, sizeof(out)));
    for (int i = 0; i < 20; ++i) {
        Frame(1.0f / 30.0f);
        cfb_probe_observe_step(object);
    }
    Store(actor, 0x178, 3u);
    std::memcpy(actor + 0x138, behind, sizeof(behind));
    cfb_probe_action_reset(actor, g_model.base + 0x1a553e, 0x1234);
    for (int i = 0; i < 8; ++i) {
        Frame(1.0f / 30.0f);
        cfb_probe_observe_step(object);
    }
    Store(actor, 0x178, 6u);
    cfb_probe_action_reset(actor, g_model.base + 0x1a6d25, 0);
    Store(actor, 0x178, 3u);
    cfb_probe_action_reset(actor, g_model.base + 0x1a553e, 0); // a pull inside the window is an event, not an episode
    for (int i = 0; i < 200; ++i) {
        Frame(1.0f / 30.0f);
        cfb_probe_observe_step(object);
    }
    const size_t written = cfb_probe_capture_report(out, sizeof(out));
    CHECK(written && Has(out, "board owner RVA 0xb5ca48 +0x78260, cell lookup RVA 0x228310, support check RVA "
                              "0x1a023c verified | episodes 1 (pull 1, push 0)") &&
          Has(out, "Capture usable: yes") && Has(out, "EPISODE 1 | pull (action 3)") &&
          Has(out, "steps 12 before, 90 after | events 3 (dropped 0)"));
    CHECK(Has(out, "action start frame=20 action=3 caller=0x1a553e rax=1234") &&
          Has(out, "action start frame=28 action=6 caller=0x1a6d25 rax=0") && Has(out, "next action snapshot: frame 28"));
    CHECK(Has(out, " below_actor=1/") && Has(out, "/kind5") && Has(out, " below_target=0/none") &&
          Has(out, " block=1/0/") && Has(out, "/kind1") && Has(out, "target=(8,13,10) origin=(8,13,11)") &&
          Has(out, "model=(1200.000,1875.000,1650.000)") && Has(out, "cells 45/45 around (8,13,11)"));
    CHECK(!Has(out, "unavailable") && !Has(out, "(window open at exit)"));

    uint8_t fixture[65536];
    const size_t fixture_size = cfb_probe_capture_fixture(fixture, sizeof(fixture));
    constexpr size_t kSnapshot = 32 + 12 + 4 + 0x900 + 45 * CFB_PUZZLE_CELL_BYTES;
    CHECK(fixture_size == 44 + 8 + 2 * kSnapshot && std::memcmp(fixture, "CFBPZL1", 8) == 0 &&
          Load<uint64_t>(fixture, 8) == g_model.base && Load<uint32_t>(fixture, 16) == 1 &&
          Load<uint32_t>(fixture, 20) == 1 && Load<uint32_t>(fixture, 24) == 0xb5ca48);
    const size_t start = 44 + 8;
    CHECK(Load<uint64_t>(fixture, start) == object && Load<uint64_t>(fixture, start + 8) == uintptr_t(grid.data()) &&
          Load<uint64_t>(fixture, start + 24) == (uint64_t(1) << 45) - 1 && Load<uint32_t>(fixture, start + 44) == 1);
    // Cell 22 of the snapshot is (8,12,11), the footing under the player.
    CHECK(Load<uint32_t>(fixture, start + 48 + 0x900 + 22 * CFB_PUZZLE_CELL_BYTES + 0x10) == 1 &&
          Load<uint32_t>(fixture, 44) == 3 && Load<uint32_t>(fixture, 48) == 1);
    CHECK(!cfb_probe_capture_fixture(fixture, 100));
    TestCapturePieces(out, written, fixture, fixture_size, 8 + 2 * kSnapshot);

    // No grid and an unreadable actor are reported as such, never as empty cells; a cell past the grid's edge is the
    // one the game's lookup wraps to, here (4,13,11) marked 0x40.
    g_model.board_owner_pointer = 0;
    Store(actor, 0x178, 2u);
    cfb_probe_action_reset(actor, g_model.base + 0x1a4b45, 0);
    Frame(1.0f / 30.0f);
    cfb_probe_observe_step(object);
    g_model.board_owner_pointer = uint64_t(uintptr_t(owner.data()));
    const int32_t outside[3] = {20, 13, 11};
    std::memcpy(actor + 0xf0, outside, sizeof(outside));
    Store(grid.data(), size_t(cfb_puzzle_cell_offset(4, 13, 11)) + 0x10, uint32_t(0x40));
    Frame(1.0f / 30.0f);
    cfb_probe_observe_step(object);
    Store(actor, 0x20, uint64_t(0));
    Frame(1.0f / 30.0f);
    cfb_probe_observe_step(object);
    Store(actor, 0x20, uint64_t(uintptr_t(body)));
    CHECK(cfb_probe_capture_report(out, sizeof(out)) && Has(out, "episodes 2 (pull 1, push 1)") &&
          Has(out, "EPISODE 2 | push (action 2)") && Has(out, " below_actor=unavailable:no-grid") &&
          Has(out, "grid=(20,13,11)") && Has(out, " actor=40/none") && !Has(out, "outside-grid") &&
          Has(out, "unreadable\n") &&
          Has(out, "(window open at exit)"));
    cfb_probe_stop();

    // A session whose only episode is a push is not usable for the pull defect.
    std::memcpy(actor + 0xf0, grid_cell, sizeof(grid_cell));
    cfb_probe_start(&context);
    cfb_probe_action_reset(actor, g_model.base + 0x1a4b45, 0);
    CHECK(cfb_probe_capture_report(out, sizeof(out)) && Has(out, "Capture usable: no (no pull observed)"));
    cfb_probe_stop();

    // Rolling history: the newest six of ten actions stay, numbered as in the session; an episode that overflowed its
    // event list is an anomaly and outlives older plain ones; a late pull is still captured.
    auto act = [&](uint32_t action, int steps, int extra_events) {
        Store(actor, 0x178, action);
        cfb_probe_action_reset(actor, g_model.base + 0x1a553e, 0);
        for (int i = 0; i < extra_events; ++i) cfb_probe_action_reset(actor, g_model.base + 0x1a553e, 1);
        for (int i = 0; i < steps; ++i) {
            Frame(1.0f / 30.0f);
            cfb_probe_observe_step(object);
        }
    };
    cfb_probe_start(&context);
    for (int i = 0; i < 10; ++i) act(i % 2 ? 2u : 3u, 100, i == 1 ? 40 : 0);
    CHECK(cfb_probe_capture_completed() == 10);
    CHECK(cfb_probe_capture_report(out, sizeof(out)) && Has(out, "earlier episodes dropped 4 of 10") &&
          Has(out, "EPISODE 10 | push") && Has(out, "EPISODE 9 | pull") && Has(out, "EPISODE 2 | push") &&
          !Has(out, "EPISODE 1 |") && !Has(out, "EPISODE 3 |") && !Has(out, "EPISODE 4 |") && !Has(out, "EPISODE 5 |"));
    static char one[262144];
    CHECK(cfb_probe_capture_episode_report(9, one, sizeof(one)) && !cfb_probe_capture_episode_report(0, one, sizeof(one)) &&
          !cfb_probe_capture_episode_report(2, one, sizeof(one)));
    const size_t rolled = cfb_probe_capture_fixture(fixture, sizeof(fixture));
    CHECK(rolled == 44 + 6 * (8 + 2 * kSnapshot) && Load<uint32_t>(fixture, 20) == 6);
    act(3u, 100, 0);
    CHECK(cfb_probe_capture_completed() == 11 && cfb_probe_capture_report(out, sizeof(out)) &&
          Has(out, "EPISODE 11 | pull") && Has(out, "EPISODE 2 | push") && !Has(out, "EPISODE 6 |"));
    // The crash note numbers the episode in progress as the report does, not by its place in the ring.
    act(3u, 1, 0);
    static char crash[65536];
    CHECK(cfb_probe_crash_note(0, crash, sizeof(crash)) && Has(crash, "Episode 12 in progress | pull"));
    cfb_probe_stop();
}

// The condition the catalog gives a metric's samples: the revision of the entries whose measurement changed.
uint32_t ConditionOf(CfbTimingBehavior behavior, uint32_t metric) {
    size_t entries = 0;
    const CfbNamedTiming* catalog = cfb_interface_catalog(&entries);
    for (size_t i = 0; i < entries; ++i)
        if (catalog[i].behavior == behavior && metric >= catalog[i].action && metric <= catalog[i].action_last)
            return catalog[i].condition ? catalog[i].condition : CFB_UI_SCHEMA;
    return CFB_UI_SCHEMA;
}

CfbActionSample InterfaceSample(CfbTimingBehavior behavior, uint32_t metric, uint32_t ticks, double ms, float duty,
                                uint32_t condition = 0) {
    CfbActionSample s{};
    s.behavior = behavior;
    s.action = metric;
    s.condition = condition ? condition : ConditionOf(behavior, metric);
    s.authored_ticks = ticks;
    s.first.ns = cfb_validation_now_ns();
    s.last.ns = s.first.ns + uint64_t(ms * 1e6);
    s.first.actor = s.last.actor = 0x2300;
    s.first.actor_class = s.last.actor_class = CFB_UI_AUTOPLAY;
    s.last.rendered = uint64_t(ms * 0.06);
    s.has_shape = behavior == CFB_TIMING_ANIMATION;
    s.shape[0] = duty;
    s.shape[1] = 0.8f;
    s.shape[2] = 1.0f;
    return s;
}

// The sample count of every stored group, in file order.
std::vector<unsigned> StoredCounts(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::string line;
    std::vector<unsigned> counts;
    std::getline(in, line);
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        unsigned value = 0;
        for (int i = 0; i < 9; ++i) fields >> value;
        counts.push_back(value);
    }
    return counts;
}

// The named interface sections: an older schema's stored groups discarded, the 30 FPS capture stored in format 5 with
// its shapes, and the higher rate's results (pass, fast, mismatch, insufficient, no original) in the overall result.
void TestNamedValidation(const std::string& path, const std::filesystem::path& file) {
    size_t entries = 0;
    const CfbNamedTiming* catalog = cfb_interface_catalog(&entries);
    cfb_validation_set_catalog(catalog, entries, CFB_UI_SCHEMA);
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch()).count();
    {
        std::ofstream out(file, std::ios::trunc | std::ios::binary);
        out << "CFB-TIMING-4 " << kBuild << " fingerprint-a ps4-estimates.r1 " << now << " 2\n"
            << "0 1 1 2 8598672 13 0 0 3 300 300 300 10 300 150 10 " << now << " 300 150 10 " << now << " 300 150 10 "
            << now << "\n"
            << "20 0 0 0 4 1 1 0 3 100 100 100 3 100 0 3 " << now << " 100 0 3 " << now << " 100 0 3 " << now << "\n";
    }
    char summary[65536];
    auto record = [](CfbTimingBehavior behavior, uint32_t metric, uint32_t ticks, double ms, float duty, int count) {
        for (int i = 0; i < count; ++i) {
            const auto sample = InterfaceSample(behavior, metric, ticks, ms, duty);
            CHECK(cfb_validation_record(&sample) == CFB_SAMPLE_COMPLETE);
        }
    };
    const auto pulse = CFB_UI_METRIC_AUTOPLAY_PULSE, delay = CFB_UI_METRIC_PAD_DELAY;
    const auto animation = CFB_TIMING_ANIMATION, input = CFB_TIMING_INPUT_REPEAT_BEHAVIOR;
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline compatibility: compatible") &&
          Has(summary, "Baseline migration: 1 interface groups of an older telemetry schema discarded; the stored file "
                       "keeps them until a 30 FPS capture") &&
          Has(summary, "MENU INPUT VALIDATION\n") && Has(summary, "PUZZLE ICON TIMING VALIDATION\n") &&
          Has(summary, "D-pad initial repeat: UNVERIFIED | no samples this session") &&
          Has(summary, "Autoplay blink: UNVERIFIED | requires Autoplay playing") &&
          !Has(summary, "Input repeat: UNVERIFIED") && !Has(summary, "Animation timing: UNVERIFIED"));
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 30, 1);
    record(animation, pulse, 14, 466.67, 0.29f, 3);
    record(input, delay, 7, 233.33, 0, 3);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) &&
          Has(summary, "Autoplay warning icon pulse: BASELINE SAMPLE") &&
          Has(summary, "D-pad initial repeat: BASELINE SAMPLE") && Has(summary, "Baseline persistence: saved") &&
          Has(summary, "Baseline migration: 1 interface groups"));
    {
        std::ifstream in(file, std::ios::binary);
        std::string format, line;
        in >> format;
        CHECK(format == "CFB-TIMING-5");
        while (std::getline(in, line)) CHECK(line.rfind("20 0 0 0 4 1 1 0 ", 0) != 0);
    }
    // A new group must not inherit the samples of the discarded one.
    CHECK((StoredCounts(file) == std::vector<unsigned>{3, 3, 3}));
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    record(animation, pulse, 14, 155.56, 0.29f, 3);
    record(input, delay, 7, 233.33, 0, 3);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) &&
          Has(summary, "Autoplay warning icon pulse: FAST | original 466.67 ms | current 155.56 ms | -66.67% | speed "
                       "3.00x") &&
          Has(summary, "| duty 29.00% | scale 0.80..1.00 |") && Has(summary, "D-pad initial repeat: PASS") &&
          Has(summary, "Overall result: TIMING REGRESSION OBSERVED | Confirmed regressions: 1"));
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    record(animation, pulse, 14, 466.67, 0.6f, 3);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Autoplay warning icon pulse: MISMATCH") &&
          Has(summary, "Confirmed regressions: 1"));
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    record(animation, pulse, 7, 466.67, 0.29f, 3);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Autoplay warning icon pulse: MISMATCH") &&
          Has(summary, "original 14.00 ticks, current 7.00 ticks"));
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    record(animation, pulse, 14, 233.33, 0.29f, 2);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) &&
          Has(summary, "Autoplay warning icon pulse: INSUFFICIENT DATA") &&
          Has(summary, "fewer than 3 samples (original 3, current 2)") && !Has(summary, "TIMING REGRESSION"));
    // Discarding a group ahead of a kept one leaves a copy behind in the freed slot.
    {
        std::ofstream out(file, std::ios::trunc | std::ios::binary);
        out << "CFB-TIMING-4 " << kBuild << " fingerprint-a ps4-estimates.r1 " << now << " 2\n"
            << "20 0 0 0 4 1 1 0 3 100 100 100 3 100 0 3 " << now << " 100 0 3 " << now << " 100 0 3 " << now << "\n"
            << "0 1 1 2 8598672 13 0 0 3 300 300 300 10 300 150 10 " << now << " 300 150 10 " << now << " 300 150 10 "
            << now << "\n";
    }
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 30, 1);
    record(animation, pulse, 14, 466.67, 0.29f, 3);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline persistence: saved"));
    CHECK((StoredCounts(file) == std::vector<unsigned>{3, 3}));
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-b", 60, 1);
    record(animation, pulse, 14, 155.56, 0.29f, 3);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline compatibility: incompatible") &&
          Has(summary, "Autoplay warning icon pulse: INSUFFICIENT DATA") && Has(summary, "| no 30 FPS original") &&
          !Has(summary, "TIMING REGRESSION"));
    // Each pair of screens keeps its own original: one direction's duration never judges the other.
    cfb_validation_set_screens(cfb_menu_screen_names(), CFB_SCREENS);
    auto change = [](uint32_t from, uint32_t to, double ms) {
        for (int i = 0; i < 3; ++i) {
            auto sample = InterfaceSample(CFB_TIMING_ANIMATION, CFB_UI_METRIC_TRANSITION, 8, ms, 0,
                                          CFB_UI_SCHEMA_SCREENS);
            sample.first.stage = sample.last.stage = from;
            sample.first.floor = sample.last.floor = to;
            sample.has_shape = 0;
            CHECK(cfb_validation_record(&sample) == CFB_SAMPLE_COMPLETE);
        }
    };
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 30, 1);
    change(CFB_SCREEN_MAIN_MENU, CFB_SCREEN_OPTIONS, 266.67);
    change(CFB_SCREEN_OPTIONS, CFB_SCREEN_MAIN_MENU, 133.33);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline persistence: saved"));
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    change(CFB_SCREEN_MAIN_MENU, CFB_SCREEN_OPTIONS, 266.67);
    change(CFB_SCREEN_OPTIONS, CFB_SCREEN_MAIN_MENU, 266.67);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) &&
          Has(summary, "Screen changes (press to next screen) [main_menu -> options]: PASS") &&
          Has(summary, "Screen changes (press to next screen) [options -> main_menu]: SLOW"));
    cfb_validation_set_screens(nullptr, 0);
    cfb_validation_set_catalog(nullptr, 0, 0);
}

// Removes `file` only as a direct child of the test's own temporary `directory`.
bool RemoveInside(const std::filesystem::path& directory, const std::filesystem::path& file) {
    std::error_code ec;
    const auto folder = std::filesystem::canonical(directory, ec);
    if (ec || folder.empty() || file.parent_path() != directory || file.filename().empty()) return false;
    if (!std::filesystem::exists(file, ec)) return !ec;
    const auto target = std::filesystem::canonical(file, ec);
    return !ec && target.parent_path() == folder && std::filesystem::remove(target, ec) && !ec;
}

CfbNamedActivity g_activity[32];
void FakeActivity(size_t entry, CfbNamedActivity* out) { *out = entry < 32 ? g_activity[entry] : CfbNamedActivity{}; }
void SetActivity(const char* name, CfbActivityState state, const char* detail) {
    size_t entries = 0;
    const CfbNamedTiming* catalog = cfb_interface_catalog(&entries);
    for (size_t i = 0; i < entries && i < 32; ++i) {
        if (std::string(catalog[i].name) != name) continue;
        g_activity[i].state = state;
        std::snprintf(g_activity[i].detail, sizeof(g_activity[i].detail), "%s", detail);
        return;
    }
    CHECK(false);
}

// A revised entry's stored groups discarded alone (the slide in), a kept entry compared (the pulse), a baseline of two
// samples and a current run of two kept apart from a pass, and each session status the probe gives an entry without
// a comparison: never a PASS for what did not run, a repeat defect a regression above 30 FPS only.
void TestInterfaceActivity(const std::filesystem::path& directory, const std::filesystem::path& file) {
    const auto path = directory.string();
    CHECK(RemoveInside(directory, file));
    size_t entries = 0;
    const CfbNamedTiming* catalog = cfb_interface_catalog(&entries);
    cfb_validation_set_catalog(catalog, entries, CFB_UI_SCHEMA);
    char summary[65536];
    auto record = [](uint32_t metric, uint32_t ticks, double ms, int count, uint32_t condition = 0) {
        for (int i = 0; i < count; ++i) {
            const auto sample = InterfaceSample(CFB_TIMING_ANIMATION, metric, ticks, ms, 0.5f, condition);
            CHECK(cfb_validation_record(&sample) == CFB_SAMPLE_COMPLETE);
        }
    };
    const auto pulse = CFB_UI_METRIC_AUTOPLAY_PULSE, in = CFB_UI_METRIC_AUTOPLAY_SLIDE_IN,
               out = CFB_UI_METRIC_AUTOPLAY_SLIDE_OUT;
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 30, 1);
    record(pulse, 14, 466.67, 3);
    record(in, 12, 416.67, 3, CFB_UI_SCHEMA); // measured before the revision
    record(out, 13, 433.33, 2);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline persistence: saved"));
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    record(pulse, 14, 466.67, 3);
    record(in, 13, 433.33, 3);
    record(out, 13, 433.33, 3);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) &&
          Has(summary, "Baseline migration: 1 interface groups of an older telemetry schema discarded") &&
          Has(summary, "Autoplay warning icon pulse: PASS") && Has(summary, "| ticks 14.00 (30 Hz updates)") &&
          Has(summary, "Autoplay panel slide in: INSUFFICIENT DATA") && Has(summary, "| no 30 FPS original") &&
          Has(summary, "Autoplay panel slide out: INSUFFICIENT DATA") &&
          Has(summary, "fewer than 3 samples (original 2, current 3); insufficient 30 FPS baseline") &&
          Has(summary, "Interface coverage: approved 1 | not exercised 0 | observed without complete samples 0 | "
                       "insufficient baseline 2 |") &&
          !Has(summary, "TIMING REGRESSION"));
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    record(pulse, 14, 466.67, 2);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) &&
          Has(summary, "fewer than 3 samples (original 3, current 2); preliminary observation") &&
          Has(summary, "| preliminary or too few opportunities 1 |") && !Has(summary, "Autoplay warning icon pulse: PASS"));
    for (auto& a : g_activity) a = CfbNamedActivity{};
    SetActivity("Analog stick initial repeat", CFB_ACTIVITY_INSUFFICIENT,
                "28 short presses, 0 held presses eligible for repeat | presses 28");
    SetActivity("D-pad initial repeat", CFB_ACTIVITY_DEFECT, "0 short presses, 2 held presses eligible for repeat | MISSED 1");
    SetActivity("Keyboard initial repeat", CFB_ACTIVITY_INVALID, "no keyboard navigation this session; 4 unreadable pad states");
    SetActivity("Autoplay panel slide in", CFB_ACTIVITY_OBSERVED, "started 1, completed 0");
    SetActivity("Autoplay panel slide out", CFB_ACTIVITY_REJECTED, "started 2, completed 0, interrupted 2");
    SetActivity("Autoplay blink", CFB_ACTIVITY_NONE, "requires Autoplay playing");
    cfb_validation_set_activity(FakeActivity);
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    record(pulse, 14, 466.67, 3);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) &&
          Has(summary, "Analog stick initial repeat: INSUFFICIENT DATA | 28 short presses, 0 held presses eligible for "
                       "repeat") &&
          Has(summary, "D-pad initial repeat: REPEAT DEFECT | 0 short presses") &&
          Has(summary, "Keyboard initial repeat: INSTRUMENTATION FAILURE | no keyboard navigation") &&
          Has(summary, "Autoplay panel slide in: OBSERVED WITHOUT COMPLETE SAMPLES | started 1") &&
          Has(summary, "Autoplay panel slide out: REJECTED SAMPLES | started 2") &&
          Has(summary, "Autoplay blink: NOT EXERCISED | requires Autoplay playing") &&
          Has(summary, "Autoplay warning icon pulse: PASS") && !Has(summary, "Analog stick initial repeat: PASS") &&
          Has(summary, "Interface coverage: approved 1 | not exercised 1 | observed without complete samples 1 | "
                       "insufficient baseline 0 | preliminary or too few opportunities 1 | rejected samples 1 | "
                       "instrumentation failures 1 | repeat defects 1") &&
          Has(summary, "Overall result: TIMING REGRESSION OBSERVED | Confirmed regressions: 1"));
    // At 30 FPS the original cannot break its own repeat: the defect is the telemetry's.
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 30, 1);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) &&
          Has(summary, "D-pad initial repeat: INSTRUMENTATION FAILURE | 0 short presses") &&
          !Has(summary, "REPEAT DEFECT") && !Has(summary, "TIMING REGRESSION"));
    cfb_validation_set_activity(nullptr);
    cfb_validation_set_catalog(nullptr, 0, 0);
}

size_t Count(std::string_view text, std::string_view part) {
    size_t found = 0;
    for (size_t at = text.find(part); at != std::string_view::npos; at = text.find(part, at + 1)) ++found;
    return found;
}

// Every group and sample the storage holds, each group with its own duration: captured, saved, read back, compared,
// migrated from the unshaped format and left behind by a restarted session.
void TestFullBaseline(const std::string& path, const std::filesystem::path& file, const CfbActionSample& action) {
    constexpr unsigned kGroups = 256, kSamples = 24;
    const auto milliseconds = [](unsigned group) { return 300 + 100 * group; };
    unsigned recorded = 0;
    std::string report;
    const auto session = [&](int fps, unsigned groups, unsigned samples, bool finish) {
        return OnSmallStack([&] {
            cfb_validation_start(path.c_str(), kBuild, "fingerprint-full", fps, 1);
            auto sample = action;
            sample.has_shape = 1;
            sample.shape[0] = 0.5f;
            sample.shape[1] = 0.25f;
            sample.shape[2] = 150.25f;
            sample.first.ns = cfb_validation_now_ns();
            for (unsigned g = 0; g < groups; ++g) {
                sample.variant = g;
                sample.last.ns = sample.first.ns + milliseconds(g) * uint64_t(1000000);
                for (unsigned i = 0; i < samples; ++i)
                    recorded += cfb_validation_record(&sample) == CFB_SAMPLE_COMPLETE;
            }
            if (!finish) return;
            std::vector<char> text(1 << 20);
            report.assign(text.data(), cfb_validation_finish(text.data(), text.size()));
        });
    };
    std::error_code ec;
    std::filesystem::remove(file, ec);

    CHECK(session(30, kGroups + 1, kSamples, true) && recorded == (kGroups + 1) * kSamples);
    CHECK(Has(report, "Baseline persistence: saved") && Has(report, "Unrecorded groups (storage limit): 24"));
    const auto size = std::filesystem::file_size(file, ec);
    CHECK(!ec && size > 128 * 1024 && size <= 1024 * 1024);

    CHECK(session(60, kGroups, 3, true) && Has(report, "Baseline compatibility: compatible"));
    CHECK(Count(report, "Walking: PASS") == kGroups && !Has(report, "Unrecorded groups"));

    CHECK(session(60, 1, 3, false));
    CHECK(session(60, 0, 0, true) && Has(report, "Baseline compatibility: compatible"));
    CHECK(Has(report, "Walking: UNVERIFIED") && !Has(report, "Walking: PASS"));

    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch()).count();
    {
        std::ofstream out(file, std::ios::trunc | std::ios::binary);
        out << "CFB-TIMING-4 " << kBuild << " fingerprint-full ps4-estimates.r1 " << now << ' ' << kGroups << '\n';
        for (unsigned g = 0; g < kGroups; ++g) {
            const unsigned ms = milliseconds(g);
            out << "0 " << action.first.stage << ' ' << action.first.floor << ' ' << action.first.difficulty << ' '
                << action.first.actor_class << ' ' << action.action << ' ' << g << " 0 " << kSamples << ' ' << ms << ' '
                << ms << ' ' << ms << " 10";
            for (unsigned i = 0; i < kSamples; ++i) out << ' ' << ms << " 150 10 " << now;
            out << '\n';
        }
    }
    CHECK(session(60, kGroups, 3, true) && Has(report, "Baseline compatibility: compatible"));
    CHECK(Count(report, "Walking: PASS") == kGroups);
}

void TestValidation() {
    CfbActionSample action{};
    action.behavior = CFB_TIMING_WALK;
    action.action = 0xd;
    action.authored_ticks = 10;
    action.has_position = 1;
    action.first.ns = cfb_validation_now_ns();
    action.first.scene = 10;
    action.first.actor = 20;
    action.first.actor_class = 0x833490;
    action.first.stage = action.first.floor = 1;
    action.first.difficulty = 2;
    action.first.state = 0x2001;
    action.first.animation_slot = 100;
    action.first.animation_clip = 120;
    action.first.animation_length = 0.5f;
    auto previous = action.first;
    previous.frame = 9;
    previous.ns += 300000000;
    previous.animation_time = 0.25f;
    auto end = previous;
    end.state = 0;
    end.cell[0] = 1;
    end.world[0] = 150;
    end.animation_slot = 102;
    CHECK(cfb_validation_movement_boundary(&action, &previous, &end, 0x2001, 0) == CFB_SAMPLE_COMPLETE);
    CHECK(action.animation_advance == 0.25f && action.last.cell[0] == 1 && action.last.frame == 9);
    CHECK(cfb_validation_movement_boundary(&action, &previous, &end, 0x2001, 9) == CFB_SAMPLE_INTERRUPTED);
    const auto complete = end;
    end.actor++;
    CHECK(cfb_validation_movement_boundary(&action, &previous, &end, 0x2001, 0) == CFB_SAMPLE_INTERRUPTED);
    end = complete;
    end.cell[0] = 10;
    CHECK(cfb_validation_movement_boundary(&action, &previous, &end, 0x2001, 0) == CFB_SAMPLE_DISCONTINUITY);
    end = complete;
    end.frame++;
    end.ns += 33333333;
    CHECK(cfb_validation_wait_contiguous(&previous, &end, 12, 12, 3, 4));
    CHECK(!cfb_validation_wait_contiguous(&previous, &end, 12, 13, 3, 4));
    CHECK(!cfb_validation_wait_contiguous(&previous, &end, 12, 12, 3, 5));
    end.ns += 1000000000;
    CHECK(!cfb_validation_wait_contiguous(&previous, &end, 12, 12, 3, 4));
    CfbTimingComparison comparison{300, 333.3333, 2, 2, 10, 10, 150, 150, 3, 3, 0, {}, {}};
    CHECK(cfb_validation_classify(&comparison) == CFB_VALIDATION_PASS);
    comparison.current_ms = 250;
    CHECK(cfb_validation_classify(&comparison) == CFB_VALIDATION_FAST);
    comparison.current_ms = 360;
    CHECK(cfb_validation_classify(&comparison) == CFB_VALIDATION_SLOW);
    comparison.current_range_ms = 100;
    CHECK(cfb_validation_classify(&comparison) == CFB_VALIDATION_INCONSISTENT);
    comparison.current_count = 2;
    CHECK(cfb_validation_classify(&comparison) == CFB_VALIDATION_INSUFFICIENT);

    namespace fs = std::filesystem;
    std::error_code ec;
    const auto root = fs::canonical(fs::temp_directory_path(), ec);
    const auto directory = root / ("cfb-timing-test-" + std::to_string(ProcessId()) + "-" +
                                   std::to_string(cfb_validation_now_ns()));
    const auto repo = fs::canonical(CFB_SOURCE_DIR, ec);
    const bool usable = !ec && !root.empty() && root != repo;
    CHECK(usable);
    if (!usable) return;
    const auto relative = root.lexically_relative(repo);
    const bool separate = root.root_name() != repo.root_name() || (!relative.empty() && *relative.begin() == L"..");
    CHECK(separate);
    if (!separate) return;
    const bool created = fs::create_directory(directory, ec);
    CHECK(created);
    if (!created) return;
    const auto path = directory.string();
    const auto file = directory / ("timing-baseline-" + std::string(kBuild) + ".txt");
    static char summary[131072];
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 30, 1);
    action.first.ns = cfb_validation_now_ns();
    action.last.ns = action.first.ns + 300000000;
    for (unsigned i = 0; i < 80; ++i) CHECK(cfb_validation_record(&action) == CFB_SAMPLE_COMPLETE);
    for (unsigned i = 0; i < 257; ++i) { // past the 256-group limit
        auto other = action;
        other.variant += 1 + i;
        CHECK(cfb_validation_record(&other) == CFB_SAMPLE_COMPLETE);
    }
    cfb_validation_reject(CFB_TIMING_WALK, CFB_SAMPLE_PAUSE);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Original 30 FPS capture") &&
          Has(summary, "Baseline persistence: saved") && Has(summary, "n=24") &&
          Has(summary, "Unrecorded groups (storage limit)") && Has(summary, "Invalidated (pause or slow motion): 1"));
    CHECK(!cfb_validation_finish(summary, sizeof(summary)));
    CHECK(fs::exists(file) && fs::file_size(file) < 128 * 1024);

    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    action.first.ns = cfb_validation_now_ns();
    action.last.ns = action.first.ns + 300000000;
    for (int i = 0; i < 3; ++i) CHECK(cfb_validation_record(&action) == CFB_SAMPLE_COMPLETE);
    ++action.first.difficulty;
    ++action.last.difficulty;
    CHECK(cfb_validation_record(&action) == CFB_SAMPLE_COMPLETE);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Walking: PASS") &&
          Has(summary, "Walking: INSUFFICIENT DATA") && Has(summary, "Falling: UNVERIFIED") &&
          Has(summary, "Overall result: PARTIAL VALIDATION"));

    cfb_validation_start(path.c_str(), kBuild, "fingerprint-b", 60, 1);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline compatibility: incompatible"));
    std::ofstream(file, std::ios::trunc) << "CFB-TIMING-1 " << kBuild << " fingerprint-a 1 0\n";
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline compatibility: incompatible"));
    // Format 2 holds samples stored while the pull-to-hang defect was open: never an original.
    std::ofstream(file, std::ios::trunc) << "CFB-TIMING-2 " << kBuild << " fingerprint-a 1 0\n";
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline compatibility: incompatible"));
    std::ofstream(file, std::ios::trunc) << "CFB-TIMING-3 " << kBuild << " fingerprint-a 1 0\n";
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline compatibility: incompatible"));
    std::ofstream(file, std::ios::trunc) << "CFB-TIMING-4 " << kBuild << " fingerprint-a ps4-estimates.r1 1 0\n";
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline compatibility: stale") &&
          Has(summary, "Gameplay: ps4-estimates.r1"));
    std::ofstream(file, std::ios::trunc) << "CFB-TIMING-4 " << kBuild << " fingerprint-a ps4-estimates.r0 1 0\n";
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline compatibility: incompatible"));
    std::ofstream(file, std::ios::trunc) << "CFB-TIMING-4 " << kBuild << " fingerprint-a ps4-estimates.r1 1 0\n";
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 0);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Gameplay: host-estimates") &&
          Has(summary, "Baseline compatibility: incompatible"));
    // A withheld 30 FPS capture records its samples in the report and leaves the stored baseline as it was.
    const auto before = fs::file_size(file, ec);
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 30, 1);
    cfb_validation_withhold_baseline("gameplay correctness unverified");
    action.first.ns = cfb_validation_now_ns();
    action.last.ns = action.first.ns + 300000000;
    for (int i = 0; i < 3; ++i) CHECK(cfb_validation_record(&action) == CFB_SAMPLE_COMPLETE);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Walking: BASELINE SAMPLE") &&
          Has(summary, "Baseline persistence: withheld (gameplay correctness unverified); the stored baseline is "
                       "unchanged") &&
          !Has(summary, "Baseline persistence: saved"));
    CHECK(fs::file_size(file, ec) == before && !ec);
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 30, 0);
    action.first.ns = cfb_validation_now_ns();
    action.last.ns = action.first.ns + 300000000;
    for (int i = 0; i < 3; ++i) CHECK(cfb_validation_record(&action) == CFB_SAMPLE_COMPLETE);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Gameplay: host-estimates") &&
          Has(summary, "Baseline persistence: withheld (the processor's RSQRTPS/RCPPS results are not the PS4's)") &&
          !Has(summary, "Baseline persistence: saved"));
    CHECK(fs::file_size(file, ec) == before && !ec);
    TestNamedValidation(path, file);
    TestInterfaceActivity(directory, file);
    TestFullBaseline(path, file, action);
    std::ofstream(file, std::ios::trunc) << "truncated";
    cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
    CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline compatibility: corrupt"));
    for (const char* damaged : {"CFB-TIM", "CFB-TIMING-", "CFB-TIMING-4 CUSA14836-1.00"}) {
        std::ofstream(file, std::ios::trunc) << damaged;
        cfb_validation_start(path.c_str(), kBuild, "fingerprint-a", 60, 1);
        CHECK(cfb_validation_finish(summary, sizeof(summary)) && Has(summary, "Baseline compatibility: corrupt"));
    }
    const auto canonical = fs::canonical(directory, ec);
    if (!ec && canonical == directory && canonical.parent_path() == root && fs::canonical(file, ec) == file && !ec) {
        CHECK(fs::remove(file, ec));
        CHECK(fs::remove(directory, ec));
    } else {
        CHECK(false);
    }
}

// Session 066's first pull at 60 FPS: each authored tick spans two engine frames. The held frame skips the action step,
// so the probe observes once a tick.
void TestPhases() {
    CHECK(cfb_probe_phase_behavior(5, 0) == CFB_TIMING_PUSH && cfb_probe_phase_behavior(0xb, 0) == CFB_TIMING_PULL &&
          cfb_probe_phase_behavior(0xc1, 0x40000000) == CFB_TIMING_HANG &&
          cfb_probe_phase_behavior(0x4081, 0x40000000) == CFB_TIMING_HANG_MOVE &&
          cfb_probe_phase_behavior(0x8081, 0x10000000) == CFB_TIMING_HANG_MOVE &&
          cfb_probe_phase_behavior(0x281, 0x80000000) == CFB_TIMING_PULL_UP);
    CHECK(cfb_probe_phase_behavior(0xc1, 0x80000000) < 0 && cfb_probe_phase_behavior(0x80, 0x40000000) < 0 &&
          cfb_probe_phase_behavior(0x4081, 0) < 0 && cfb_probe_phase_behavior(5, 0x800) < 0 &&
          cfb_probe_phase_behavior(0x2001, 0) < 0);

    const CfbProbeSites* sites = cfb_probe_sites(kBuild);
    g_model = Model{};
    alignas(16) static uint8_t body[0x600], app[0x80], save_data[0xce60];
    static uint64_t app_pointer, no_script;
    std::memset(body, 0, sizeof(body));
    std::memset(app, 0, sizeof(app));
    std::memset(save_data, 0, sizeof(save_data));
    Store(save_data, 0x9b58, uint16_t(2));
    g_model.save_data_pointer = uint64_t(uintptr_t(save_data));
    app_pointer = uint64_t(uintptr_t(app));
    for (const size_t at : {size_t(0x64), size_t(0x68), size_t(0x70), size_t(0x74)}) Store(app, at, 1.0f / 60.0f);
    g_model.manager_pointer = uint64_t(uintptr_t(g_model.manager));
    Store(g_model.manager, 0x668, uint64_t(uintptr_t(g_model.stage)));
    Store(g_model.stage, 0x18, 1u);
    Store(g_model.stage, 0x1c, 1u);
    uint8_t* player = g_model.player;
    Store(player, 0, g_model.base + sites->player_vtable);
    Store(player, 0xe0, int32_t(0));
    Store(player, 0x20, uint64_t(uintptr_t(body)));
    float world[3] = {600, 3675, 2250};
    std::memcpy(body + 0x5d0, world, sizeof(world));
    const CfbTimingProbe timing{g_model.base + sites->framework, uint64_t(uintptr_t(&app_pointer)),
                                uint64_t(uintptr_t(&no_script)), 0, ReadModel, nullptr, nullptr};
    cfb_timing_start(&timing);
    cfb_validation_start(nullptr, kBuild, "fingerprint-a", 60, 1);
    const CfbProbeContext context{g_model.base, sites, g_model.block, ReadModel, nullptr, "60 FPS test",
                                  0, 60, nullptr, 0};
    cfb_probe_start(&context);
    const auto object = uint64_t(uintptr_t(player));
    const auto step = [&](uint32_t action, uint32_t state, uint32_t state2, uint32_t counter) {
        Store(player, 0x178, action);
        Store(player, 0x17c, counter);
        Store(player, 0x18c, state);
        Store(player, 0x190, state2);
        for (int frame = 0; frame < 2; ++frame) Frame(1.0f / 60.0f);
        cfb_probe_observe_step(object);
    };
    step(1, 2, 0, 0);
    for (uint32_t tick = 1; tick <= 14; ++tick) step(3, 0xb, 0, tick);
    step(3, 0xc1, 0x40000000, 0);
    for (uint32_t tick = 1; tick <= 9; ++tick) step(3, 0xc1, 0x40000000, tick);
    step(3, 0x80, 0x40000000, 0);
    for (uint32_t tick = 1; tick <= 7; ++tick) step(3, 0x4081, 0x40000000, tick);
    world[0] = 750;
    std::memcpy(body + 0x5d0, world, sizeof(world));
    step(3, 0x4081, 0x40000000, 8);
    step(3, 0x80, 0x40000000, 0);
    // A push whose authored counter skips a tick is a discontinuity, never a shorter push.
    step(2, 5, 0, 1);
    step(2, 5, 0, 3);
    step(2, 0, 0, 0);
    cfb_probe_stop();
    char summary[8192];
    CHECK(cfb_validation_finish(summary, sizeof(summary)));
    CHECK(Has(summary, "Pulling: INSUFFICIENT DATA | Stage 1/1") && Has(summary, "action 0x3 variant 0xb") &&
          Has(summary, "14.00 authored ticks, 0.00 world units, n=1"));
    CHECK(Has(summary, "Hanging: INSUFFICIENT DATA") && Has(summary, "variant 0x400000c1") &&
          Has(summary, "9.00 authored ticks, 0.00 world units, n=1"));
    CHECK(Has(summary, "Hanging movement: INSUFFICIENT DATA") && Has(summary, "variant 0x40004081") &&
          Has(summary, "8.00 authored ticks, 150.00 world units, n=1"));
    CHECK(Has(summary, "state 0xb/0x0 -> 0xc1/0x40000000") && Has(summary, "native ticks 28") &&
          Has(summary, "state 0x4081/0x40000000 -> 0x80/0x40000000") && Has(summary, "native ticks 16"));
    CHECK(Has(summary, "Pushing: UNVERIFIED") && Has(summary, "Invalidated (discontinuity): 1") &&
          Has(summary, "Climbing up from a ledge: UNVERIFIED"));
    if (!Has(summary, "native ticks 28")) std::printf("%s\n", summary);
}

// Block occupancy on a model board at 60 FPS: a pull committed at the player's completion, a pull committed at its
// eighth tick (session 068), and a push committed at completion. The player's own phase timing is the same in all.
void TestBlockOccupancy() {
    const CfbProbeSites* sites = cfb_probe_sites(kBuild);
    g_model = Model{};
    alignas(16) static uint8_t body[0x600], app[0x80], save_data[0xce60], moved[0x100];
    static uint64_t app_pointer, no_script;
    std::memset(body, 0, sizeof(body));
    std::memset(app, 0, sizeof(app));
    std::memset(save_data, 0, sizeof(save_data));
    Store(save_data, 0x9b58, uint16_t(2));
    g_model.save_data_pointer = uint64_t(uintptr_t(save_data));
    app_pointer = uint64_t(uintptr_t(app));
    for (const size_t at : {size_t(0x64), size_t(0x68), size_t(0x70), size_t(0x74)}) Store(app, at, 1.0f / 60.0f);
    g_model.manager_pointer = uint64_t(uintptr_t(g_model.manager));
    Store(g_model.manager, 0x668, uint64_t(uintptr_t(g_model.stage)));
    Store(g_model.stage, 0x18, 1u);
    Store(g_model.stage, 0x1c, 1u);
    std::vector<uint8_t> owner(0x78268), grid(0x38 + CFB_PUZZLE_HEIGHT * 0x2800);
    Store(owner.data(), 0x78260, uint64_t(uintptr_t(grid.data())));
    g_model.board_owner_pointer = uint64_t(uintptr_t(owner.data()));
    const auto cell = [&](int x, int y, int z) { return grid.data() + cfb_puzzle_cell_offset(x, y, z); };
    const auto put = [&](const int32_t* at, uint32_t flags, const void* primary, const void* secondary) {
        Store(cell(at[0], at[1], at[2]), 0x10, flags);
        Store(cell(at[0], at[1], at[2]), 0x18, uint64_t(uintptr_t(primary)));
        Store(cell(at[0], at[1], at[2]), 0x20, uint64_t(uintptr_t(secondary)));
    };
    uint8_t* player = g_model.player;
    Store(player, 0, g_model.base + sites->player_vtable);
    Store(player, 0xe0, int32_t(0));
    Store(player, 0x20, uint64_t(uintptr_t(body)));
    const int32_t stand[3] = {7, 18, 13}, source[3] = {8, 18, 13}, beyond[3] = {9, 18, 13};
    std::memcpy(player + 0xf0, stand, sizeof(stand));
    std::memcpy(player + 0x868, source, sizeof(source));
    const CfbTimingProbe timing{g_model.base + sites->framework, uint64_t(uintptr_t(&app_pointer)),
                                uint64_t(uintptr_t(&no_script)), 0, ReadModel, nullptr, nullptr};
    cfb_timing_start(&timing);
    cfb_validation_start(nullptr, kBuild, "fingerprint-a", 60, 1);
    const CfbProbeContext context{g_model.base, sites, g_model.block, ReadModel, nullptr, "60 FPS test",
                                  0, 60, nullptr, 0};
    cfb_probe_start(&context);
    const auto object = uint64_t(uintptr_t(player));
    const auto step = [&](uint32_t action, uint32_t state, uint32_t counter) {
        Store(player, 0x178, action);
        Store(player, 0x17c, counter);
        Store(player, 0x18c, state);
        Store(player, 0x190, 0u);
        for (int frame = 0; frame < 2; ++frame) Frame(1.0f / 60.0f);
        cfb_probe_observe_step(object);
    };
    const auto move =[&](uint32_t action, uint32_t state, const int32_t* dest, uint32_t ticks, uint32_t commit) {
        const auto board_commit = [&] {
            put(dest, 1, moved, nullptr);
            put(source, 0, nullptr, nullptr);
        };
        put(source, 1, moved, nullptr);
        put(dest, 2, nullptr, moved);
        step(1, 2, 0);
        for (uint32_t tick = 1; tick <= ticks; ++tick) {
            if (tick == commit) board_commit();
            step(action, state, tick);
        }
        if (commit > ticks) board_commit();
        step(action, 2, 0);
    };
    move(3, 0xb, stand, 14, 15);
    move(3, 0xb, stand, 14, 8);
    move(2, 5, beyond, 10, 11);
    cfb_probe_stop();
    char session[2048], summary[8192];
    CHECK(cfb_probe_session(session, sizeof(session)) &&
          Has(session, "Block occupancy: 3 push/pull moves | destination committed at the player's completion 2, before "
                       "it 1 (premature), after it 0 | source cleared by then 3 | rejected after reservation 0 | "
                       "reservation or commit unobserved 0 | open 0"));
    CHECK(cfb_validation_finish(summary, sizeof(summary)));
    const auto line = [&](const char* label, const char* part) {
        std::istringstream lines(summary);
        for (std::string text; std::getline(lines, text);)
            if (text.rfind(label, 0) == 0 && Has(text, part)) return true;
        return false;
    };
    const char* block = "Block movement (reservation to commit): INSUFFICIENT DATA | Stage 1/1";
    CHECK(line(block, "action 0x3 variant 0xb class 0x833490 | current") && line(block, "10.50 authored ticks") &&
          line(block, "n=2") && line(block, "action 0x2 variant 0x5 class 0x833490 | current") &&
          line(block, "10.00 authored ticks, 0.00 world units, n=1"));
    CHECK(Has(summary, "Pulling: INSUFFICIENT DATA") && Has(summary, "14.00 authored ticks, 0.00 world units, n=2") &&
          Has(summary, "Pushing: INSUFFICIENT DATA"));
    if (!Has(session, "Block occupancy: 3")) std::printf("%s\n%s\n", session, summary);
    // Every move is accounted for: one whose steps stop being contiguous after its reservation is rejected (session
    // 069's fourteenth), one still moving when the probe stops is rejected at exit.
    cfb_validation_start(nullptr, kBuild, "fingerprint-a", 60, 1);
    cfb_probe_start(&context);
    put(source, 1, moved, nullptr);
    put(stand, 2, nullptr, moved);
    step(1, 2, 0);
    for (uint32_t tick = 1; tick <= 3; ++tick) step(3, 0xb, tick);
    for (int frame = 0; frame < 6; ++frame) Frame(1.0f / 60.0f);
    step(3, 0xb, 4);
    step(1, 2, 0);
    step(3, 0xb, 1);
    step(3, 0xb, 2);
    CHECK(cfb_probe_session(session, sizeof(session)) &&
          Has(session, "Block occupancy: 2 push/pull moves | destination committed at the player's completion 0, before "
                       "it 0 (premature), after it 0 | source cleared by then 0 | rejected after reservation 1 | "
                       "reservation or commit unobserved 0 | open 1"));
    cfb_probe_stop();
    CHECK(cfb_probe_session(session, sizeof(session)) && Has(session, "rejected after reservation 2 | ") &&
          Has(session, "| open 0"));
    cfb_validation_finish(summary, sizeof(summary));
    g_model.board_owner_pointer = 0;
}

void TestWiring() {
    std::ifstream in(std::filesystem::path(CFB_SOURCE_DIR) / "src" / "loader.c", std::ios::binary);
    const std::string loader((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(Has(loader, "cfb_probe_build_action_thunks") && Has(loader, "cfb_probe_action_step") &&
          Has(loader, "cfb_probe_install_script(image,size,context.sites,") &&
          Has(loader, "runtime_log_set_final_report(report_timing_validation);") &&
          Has(loader, "cfb_probe_build_thunks(probe_block,") && Has(loader, "engine_hz!=30 ? timing_groups : 0"));
    CHECK(loader.find("plan_gameplay_probe(image,size,build,*engine_hz,targets,nr,patches);") <
              loader.find("cfb_patch_apply(image,size,&game_patches,") &&
          loader.find("cfb_probe_start(&context);") > loader.find("cfb_patch_apply(image,size,&game_patches,"));
    // Linux runs the same probe, timing and hang watchdog as Windows.
    CHECK(!Has(loader, "#ifdef _WIN32\n            if (probe_planned)") &&
          !Has(loader, "#ifdef _WIN32\n        const HangWatchdogConfig"));
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--export-unicorn-probe") == 0) return ExportUnicornProbe();
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestRealImage();
    TestExecution();
    TestTickThunk();
    TestReport();
    TestPuzzleCapture();
    TestValidation();
    TestPhases();
    TestBlockOccupancy();
    TestWiring();
    std::printf("gameplay probe tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
