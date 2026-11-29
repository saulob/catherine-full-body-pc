// DEBUG_SAULO gameplay probe tests (src/gameplay_probe.c): the sites on the real executable when present; the counting
// thunks and the two host helpers executed on this CPU in front of stand-in functions with the game's own prologues;
// the report on a model of the puzzle manager and its player. No game, no window, no device.
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "game_timing.h"
#include "gameplay_probe.h"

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

bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::vector<uint8_t> RealImage() {
    const auto path = std::filesystem::path(CFB_SOURCE_DIR) / "build" / "image" / kBuild / "boot.bin";
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    char magic[8];
    uint64_t size = 0;
    in.read(magic, 8);
    in.read(reinterpret_cast<char*>(&size), 8);
    in.seekg(0, std::ios::end);
    const auto total = uint64_t(in.tellg());
    std::vector<uint8_t> image(size);
    in.seekg(std::streamoff(total - size));
    in.read(reinterpret_cast<char*>(image.data()), std::streamsize(size));
    return image;
}

void TestRealImage() {
    std::vector<uint8_t> image = RealImage();
    if (image.empty()) {
        std::printf("real image: not present, skipped\n");
        return;
    }
    const CfbProbeSites* sites = cfb_probe_sites(kBuild);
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
    // Six changes, each a jump: two to the host helpers, four to the thunks.
    const CfbProbeHooks hooks{0x1111222233334444, 0x5555666677778888, 0x10000};
    CfbPatchSet set{};
    CHECK(cfb_probe_plan(image.data(), image.size(), sites, &hooks, &set, error, sizeof(error)) && set.count == 6);
    uint64_t targets[6] = {};
    for (size_t i = 0; i < set.count && i < 6; ++i) {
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
        CHECK(std::memcmp(code + 16, image.data() + sites->entries[e], sites->prologue[e]) == 0);
        uint64_t back = 0;
        std::memcpy(&back, code + 16 + sites->prologue[e] + 6, 8);
        CHECK(back == uint64_t(uintptr_t(image.data())) + sites->entries[e] + sites->prologue[e]);
    }
    // A probe set merges with every timing correction and the flip rate.
    CfbPatchSet timing{}, all{};
    CHECK(cfb_timing_plan_with(image.data(), image.size(), cfb_timing_sites(kBuild), CFB_TIMING_DEFAULT, 0x7ff000,
                               &timing, error, sizeof(error)) &&
          cfb_patch_merge(&all, &timing, error, sizeof(error)) && cfb_patch_merge(&all, &set, error, sizeof(error)));
    // Damage to a helper, an entry or the manager's lea refuses it.
    for (const uint64_t at : {uint64_t(0x195215), uint64_t(0x195232), uint64_t(0x199320), uint64_t(0x19e9d0),
                              uint64_t(0x234e7c), uint64_t(0x234f8e)}) {
        std::vector<uint8_t> bad = image;
        bad[at] ^= 0x01;
        CHECK(!cfb_probe_plan(bad.data(), bad.size(), sites, &hooks, &set, error, sizeof(error)) && set.count == 0);
    }
    std::printf("real image: gameplay probe sites verified\n");
}

// Stand-ins with the game's prologues and the matching epilogues, at the entries' offsets in executable memory.
const uint8_t kUpdateEpilogue[] = {0x48, 0x89, 0xf8, 0x48, 0x83, 0xc4, 0x18, 0x5b, 0x41, 0x5c, 0x41,
                                   0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3};
const uint8_t kStepEpilogue[] = {0x48, 0x89, 0xf8, 0x48, 0x81, 0xc4, 0x78, 0x0c, 0x00, 0x00, 0x5b, 0x41,
                                 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3};
const uint8_t kDoneEpilogue[] = {0x48, 0x89, 0xd8, 0x5b, 0x41, 0x5c, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3};
// lea rax, [rbx+r14]; pop rcx; pop rbx; pop r14; pop r15; pop rbp; ret
const uint8_t kLengthEpilogue[] = {0x4a, 0x8d, 0x04, 0x33, 0x59, 0x5b, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3};
const uint8_t kPrologues[CFB_PROBE_ENTRIES][20] = {
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x18},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xec, 0x78, 0x0c, 0x00,
     0x00},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x89, 0xfb},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x41, 0x89, 0xf6},
};

void Jump(uint8_t* at, uint64_t target) {
    const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
    std::memcpy(at, jump, 6);
    std::memcpy(at + 6, &target, 8);
}

// As the loader reads: a page that is not mapped fails instead of faulting.
int ReadDirect(uint64_t address, void* out, size_t size, void*) {
    SIZE_T got = 0;
    return address && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(uintptr_t(address)), out,
                                        size, &got) &&
           got == size;
}

using Entry = uint64_t(__attribute__((sysv_abi))*)(uint64_t, uint32_t);
using Reset = void(__attribute__((sysv_abi))*)(uint8_t*, uint32_t);
using Tick = void(__attribute__((sysv_abi))*)(uint8_t*);

void TestExecution() {
    const CfbProbeSites* sites = cfb_probe_sites(kBuild);
    const size_t span = 0x240000;
    auto* image = static_cast<uint8_t*>(VirtualAlloc(nullptr, span, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    auto* block = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, CFB_PROBE_BLOCK_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    CHECK(image && block);
    if (!image || !block) return;
    const uint8_t* epilogues[] = {kUpdateEpilogue, kStepEpilogue, kDoneEpilogue, kLengthEpilogue};
    const size_t epilogue_sizes[] = {sizeof(kUpdateEpilogue), sizeof(kStepEpilogue), sizeof(kDoneEpilogue),
                                     sizeof(kLengthEpilogue)};
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        std::memcpy(image + sites->entries[e], kPrologues[e], sites->prologue[e]);
        std::memcpy(image + sites->entries[e] + sites->prologue[e], epilogues[e], epilogue_sizes[e]);
    }
    // Unpatched, each stand-in returns its argument (the length one adds esi).
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        const auto call = reinterpret_cast<Entry>(image + sites->entries[e]);
        CHECK(call(0x1234 + e, 3) == uint64_t(0x1234 + e + (e == CFB_PROBE_LENGTH ? 3 : 0)));
    }
    CHECK(cfb_probe_build_thunks(block, uint64_t(uintptr_t(block)), image, sites));
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e)
        Jump(image + sites->entries[e], cfb_probe_thunk_code(uint64_t(uintptr_t(block)), e));
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    // Patched: the same results, every callee-saved register and the stack intact, one count and the last rdi each.
    for (int round = 0; round < 3; ++round)
        for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
            const auto call = reinterpret_cast<Entry>(image + sites->entries[e]);
            CHECK(call(0x5000 + e, 7) == uint64_t(0x5000 + e + (e == CFB_PROBE_LENGTH ? 7 : 0)));
        }
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        uint64_t calls = 0, last = 0;
        std::memcpy(&calls, block + e * CFB_PROBE_THUNK_BYTES, 8);
        std::memcpy(&last, block + e * CFB_PROBE_THUNK_BYTES + 8, 8);
        CHECK(calls == 3 && last == uint64_t(0x5000 + e));
    }
    // The helpers through their jumps write exactly what the game's did, with the probe off and on.
    Jump(image + sites->action_reset, uint64_t(uintptr_t(cfb_probe_action_reset)));
    Jump(image + sites->action_tick, uint64_t(uintptr_t(cfb_probe_action_tick)));
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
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
    const uint8_t caller[] = {0xe8, 0, 0, 0, 0, 0xc3};
    std::memcpy(image + 0x100, caller, sizeof(caller));
    const int32_t to_tick = int32_t(sites->action_tick - (0x100 + 5));
    std::memcpy(image + 0x101, &to_tick, 4);
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    const CfbProbeContext context{uint64_t(uintptr_t(image)), sites, block, ReadDirect, nullptr, "test"};
    cfb_probe_start(&context);
    reinterpret_cast<Tick>(image + 0x100)(character);
    char out[2048];
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "; callers 0x105"));
    std::memcpy(&counter, character + 0x17c, 4);
    CHECK(counter == 32);
    cfb_probe_stop();
    VirtualFree(block, 0, MEM_RELEASE);
    VirtualFree(image, 0, MEM_RELEASE);
}

// The report on a model: the guest base is fake, the two globals and the frame state come from host buffers.
struct Model {
    uint64_t base = 0x7000000000ull;
    uint64_t manager_pointer = 0;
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

int ReadModel(uint64_t address, void* out, size_t size, void*) {
    const CfbProbeSites* sites = cfb_probe_sites(kBuild);
    if (g_model.unreadable || !address) return 0;
    if (address == g_model.base + sites->puzzle_manager) {
        std::memcpy(out, &g_model.manager_pointer, size);
        return 1;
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
    const CfbProbeContext context{g_model.base, sites, g_model.block, ReadModel, nullptr, "60 FPS (Experimental) test"};
    char out[4096];
    CHECK(!cfb_probe_report(10.0, out, sizeof(out))); // not started
    cfb_probe_start(&context);
    CHECK(cfb_probe_report(10.0, out, sizeof(out)) &&
          Has(out, "DEBUG_SAULO Gameplay (10.0 s): 60 FPS (Experimental) test; no puzzle manager") &&
          Has(out, "no measurement: the instrumented functions did not run") &&
          Has(out, "\nDEBUG_SAULO Gameplay actions: none completed"));
    g_model.manager_pointer = uint64_t(uintptr_t(g_model.manager));
    // A climb of 30 updates at 60 a second moving one cell; a sheep ticks beside it; the step thunk saw the player.
    cfb_probe_action_reset(g_model.player, 0x5);
    for (int i = 0; i < 30; ++i) {
        Frame(1.0f / 60.0f);
        cfb_probe_action_tick(g_model.player);
        cfb_probe_action_tick(g_model.sheep);
        for (const int e : {CFB_PROBE_UPDATE, CFB_PROBE_STEP}) {
            uint64_t calls = 0;
            std::memcpy(&calls, g_model.block + e * CFB_PROBE_THUNK_BYTES, 8);
            Store(g_model.block, e * CFB_PROBE_THUNK_BYTES, calls + 1);
            Store(g_model.block, e * CFB_PROBE_THUNK_BYTES + 8, uint64_t(uintptr_t(g_model.player)));
        }
    }
    Store(g_model.player, 0xf4, int32_t(1));
    cfb_probe_action_reset(g_model.player, 0x7);
    CHECK(cfb_probe_report(0.5, out, sizeof(out)));
    if (!Has(out, "action 0x5 x1: 500 ms")) std::printf("  %s\n", out);
    CHECK(Has(out, "stage 1 floor 1; manager slot +0x88 0x") && Has(out, "id 0, is not the stepped object)") &&
          Has(out, "engine 60.0 frames/s; action step 1.00 a frame (60.0/s), character update 60.0/s"));
    CHECK(Has(out, "counter ticks 120.0/s (player 1 60.0/s), action starts 4.0/s (player 1 2)") &&
          Has(out, "id 0 (player 1)") && Has(out, "busiest 0x") && Has(out, "2 characters"));
    CHECK(!Has(out, "; callers 0x")); // called from this test, not from the image
    CHECK(Has(out, "\nDEBUG_SAULO Gameplay actions: action 0x5 x1: 500 ms, 30.0 frames, 30.0 ticks, counter 30.0, 1.00 "
                   "cells (2.00 cells/s), animation 0.500 s (1.00x)"));
    CHECK(Has(out, "\nDEBUG_SAULO Gameplay example: action 0x5 state 0x281/0x10000000, 30 frames, 500 ms, ticks 30, "
                   "counter 30, cell (0,0,0) -> (0,1,0), animation 0.000 -> 0.500 s"));
    // The same climb at 30 a second with its animation at twice the rate shows the 2.00x.
    for (int i = 0; i < 15; ++i) {
        Frame(1.0f / 30.0f, 2.0f);
        cfb_probe_action_tick(g_model.player);
    }
    cfb_probe_action_reset(g_model.player, 0x9);
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "action 0x7 x1: 500 ms, 15.0 frames, 15.0 ticks") &&
          Has(out, "animation 1.000 s (2.00x)"));
    // Nothing ran: inactive, never a silent zero; steps for other characters only: player 1 not among them.
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "no measurement: the instrumented functions did not run"));
    Store(g_model.block, CFB_PROBE_STEP * CFB_PROBE_THUNK_BYTES, uint64_t(1000));
    for (int i = 0; i < 5; ++i) cfb_probe_action_tick(g_model.sheep);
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
    cfb_probe_action_reset(g_model.player, 0x3);
    cfb_probe_action_reset(g_model.sheep, 0x3);
    cfb_probe_action_reset(g_model.sheep, 0x4);
    CHECK(cfb_probe_report(1.0, out, sizeof(out)) && Has(out, "action starts 3.0/s (player 1 0)") &&
          Has(out, "actions: none completed"));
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
}

// The 30 Hz action loop's thunk, run in front of a stand-in character update with the game's frame and loop: the
// stand-in's step adds one to +0x300 per call and the update returns its busy flag [rbp-0x31].
using Update = uint32_t(__attribute__((sysv_abi))*)(uint8_t*);
int g_hold_answer = 0;
__attribute__((sysv_abi)) int Hold(const uint8_t*) { return g_hold_answer; }

void TestTickThunk() {
    const CfbTimingSites* timing = cfb_timing_sites(kBuild);
    std::vector<uint8_t> real = RealImage();
    const size_t span = 0x1a0000;
    auto* image = static_cast<uint8_t*>(VirtualAlloc(nullptr, span, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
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
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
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
    VirtualFree(page, 0, MEM_RELEASE);
    VirtualFree(image, 0, MEM_RELEASE);
}

void TestWiring() {
    std::ifstream in(std::filesystem::path(CFB_SOURCE_DIR) / "src" / "loader.c", std::ios::binary);
    const std::string loader((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // Planned with 60 FPS (Experimental) or, for the 30 FPS comparison, CFB_DEV_GAMEPLAY_PROBE=1; started after the
    // patches were written; reported with the Timing line.
    CHECK(Has(loader, "if (!engine_60 && !(dev && dev[0]=='1')) return;") &&
          Has(loader, "getenv(\"CFB_DEV_GAMEPLAY_PROBE\")") && Has(loader, "cfb_probe_build_thunks(probe_block,"));
    CHECK(loader.find("plan_gameplay_probe(image,size,build,*engine_60,targets,nr,patches);") <
              loader.find("cfb_patch_apply(image,size,&game_patches,") &&
          loader.find("cfb_probe_start(&context);") > loader.find("cfb_patch_apply(image,size,&game_patches,"));
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestRealImage();
    TestExecution();
    TestTickThunk();
    TestReport();
    TestWiring();
    std::printf("gameplay probe tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
