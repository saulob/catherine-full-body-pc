// Builds that share an executable family, checked on their real boot images, read only: build\image\<folder>\boot.bin
// of each installed build, and any boot.bin listed in CFB_COMPAT_IMAGES (';' separated, image.json beside each). Every
// image must map like its family's reference and get the same production changes, none on a byte the builds differ in.
// Prints one "PARITY|feature|build|state|detail" line per feature and supported build for tools/parity_report.py: a build
// without an image here is NOT VERIFIED, never passed.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "cfb_frame_rate.h"
#include "engine_probe.h"
#include "exit_game.h"
#include "frame_timing.h"
#include "game_files.h"
#include "game_patch.h"
#include "game_profile.h"
#include "game_timing.h"
#include "gameplay_probe.h"
#include "jaguar_recip.h"
#include "movie_subtitles_ptbr.h"
#include "native_text_ptbr.h"
#include "no_clothes.h"
#include "online_sites.h"
#include "rapunzel_font_ptbr.h"
#include "render_resolution.h"
#include "skip_intro.h"
#include "cutscene_borders.h"
#include "title_menu_ptbr.h"
#include "utf8.h"

#ifndef CFB_SOURCE_DIR
#define CFB_SOURCE_DIR "."
#endif

using namespace cfb;
namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ++g_failures;                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
        }                                                                                                      \
    } while (0)

// The most bytes two builds of one family may differ in: regional NP data and SDK version stamps.
constexpr size_t kMaxRegionalBytes = 512;
constexpr uint64_t kScreenSetter = 0x7ff000, kHold = 0x7fe000, kTickThunk = 0x7fd000;
constexpr uint64_t kProbeReset = 0x7fc000, kProbeTick = 0x7fb000, kProbeBlock = 0x7fa000;
constexpr uint64_t kRecipThunks = 0x7f0000, kRecipRsqrt = 0x5000000, kRecipRcp = 0x5200000;
constexpr uint64_t kRateThunks = 0x10000000;

struct BootImage {
    fs::path file;
    const GameBuild* build = nullptr;
    uint64_t entry = 0, init_env = 0, procparam = 0;
    std::vector<uint64_t> header, segments, bindings, relocations, reloc_targets;
    std::vector<std::string> names;
    std::vector<uint8_t> image;
};

uint64_t Read64(std::ifstream& in) {
    uint64_t value = 0;
    in.read(reinterpret_cast<char*>(&value), 8);
    return value;
}

std::vector<uint64_t> ReadWords(std::ifstream& in, uint64_t count) {
    std::vector<uint64_t> words(count);
    in.read(reinterpret_cast<char*>(words.data()), std::streamsize(count * 8));
    return words;
}

// The loader's CFBBOOT1 layout (src/loader.c).
std::optional<BootImage> Load(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    char magic[8] = {};
    if (!in.read(magic, 8) || std::memcmp(magic, "CFBBOOT1", 8) != 0) {
        return std::nullopt;
    }
    BootImage boot;
    boot.file = file;
    const uint64_t size = Read64(in);
    boot.entry = Read64(in);
    const uint64_t segments = Read64(in), relocations = Read64(in), names = Read64(in);
    boot.init_env = Read64(in);
    boot.procparam = Read64(in);
    boot.header = ReadWords(in, 4);
    const uint64_t modules = Read64(in);
    std::vector<uint64_t> table = ReadWords(in, modules * 7);
    boot.header.insert(boot.header.end(), table.begin(), table.end());
    boot.bindings = ReadWords(in, Read64(in) * 3);
    boot.segments = ReadWords(in, segments * 3);
    for (uint64_t i = 0; i < names; ++i) {
        char name[128] = {};
        in.read(name, 128);
        boot.names.emplace_back(name, strnlen(name, 128));
    }
    boot.relocations = ReadWords(in, relocations * 4);
    for (uint64_t i = 0; i < relocations; ++i) {
        boot.reloc_targets.push_back(boot.relocations[i * 4]);
    }
    boot.image.resize(size);
    in.read(reinterpret_cast<char*>(boot.image.data()), std::streamsize(size));
    if (!in || !size) {
        return std::nullopt;
    }
    boot.build = BuildOfImageDir(Utf8(file.parent_path()).c_str());
    return boot;
}

std::string Describe(const CfbPatchSet& set) {
    std::string text;
    char line[96];
    for (size_t i = 0; i < set.count; ++i) {
        const CfbPatch& patch = set.items[i];
        std::snprintf(line, sizeof(line), "%s@%llx:", patch.what, static_cast<unsigned long long>(patch.offset));
        text += line;
        for (uint8_t b = 0; b < patch.length; ++b) {
            std::snprintf(line, sizeof(line), "%02x>%02x", patch.original[b], patch.replacement[b]);
            text += line;
        }
        text += ';';
    }
    return text;
}

struct Plan {
    std::vector<std::string> sets;          // every feature's changes, in a fixed order
    std::vector<uint8_t> thunks;            // the host copies built from the image
    std::vector<std::pair<uint64_t, uint64_t>> spans; // every byte any change writes
    std::string failure;
    std::set<std::string> failed; // what of the changes and checks above
};

void Add(Plan& plan, const char* what, const CfbPatchSet& set, const BootImage& boot) {
    char error[256] = "";
    if (!cfb_patch_check(boot.image.data(), boot.image.size(), &set, error, sizeof(error)) ||
        !cfb_patch_check_relocations(&set, boot.reloc_targets.data(), boot.reloc_targets.size(), error, sizeof(error))) {
        plan.failure += std::string(what) + ": " + error + "; ";
        plan.failed.insert(what);
    }
    plan.sets.push_back(std::string(what) + "=" + Describe(set));
    for (size_t i = 0; i < set.count; ++i) {
        plan.spans.emplace_back(set.items[i].offset, set.items[i].offset + set.items[i].length);
    }
}

// The thunks jump back into the image by its host address: every image is planned from this one buffer.
std::vector<uint8_t> g_planned(64u << 20);

uint64_t PoolOffset(uint64_t size) {
    return (size + 4095) & ~uint64_t(4095);
}

// The image as loaded at its own buffer's address, with the string pool the loader appends.
std::vector<uint8_t> Relocated(const BootImage& boot) {
    std::vector<uint8_t> image(PoolOffset(boot.image.size()) + CFB_NATIVE_TEXT_POOL);
    std::copy(boot.image.begin(), boot.image.end(), image.begin());
    const uint64_t base = reinterpret_cast<uintptr_t>(image.data());
    for (size_t i = 0; i + 2 < boot.relocations.size(); i += 4) {
        const uint64_t target = boot.relocations[i], kind = boot.relocations[i + 1], value = boot.relocations[i + 2];
        if (kind == 0 && target + 8 <= boot.image.size()) {
            const uint64_t address = base + value;
            std::memcpy(image.data() + target, &address, 8);
        }
    }
    return image;
}

// Every rate above 60 FPS, with the thunks and constants the loader builds for it.
void PlanRates(const BootImage& boot, const char* family, const uint8_t* image, const CfbPatchSet& vblank, Plan& plan) {
    const CfbTimingSites* sites = cfb_timing_sites(family);
    const uint64_t constants = PoolOffset(boot.image.size()) + CFB_NATIVE_TEXT_POOL - CFB_TIMING_CONSTANT_BYTES;
    for (const frame_rate::Choice& choice : frame_rate::kChoices) {
        if (choice.fps <= 60) {
            continue;
        }
        const std::string what = std::string(choice.id) + " FPS timing";
        char error[256] = "no timing thunks";
        std::vector<uint8_t> thunks(CFB_TIMING_TICK_THUNK_BYTES);
        CfbPatchSet timing{}, all{};
        const CfbTimingTarget target{choice.fps, kRateThunks, constants};
        if (!sites || !cfb_timing_build_thunks(thunks.data(), kRateThunks, image, sites, kHold, choice.fps) ||
            !cfb_timing_plan_target(image, boot.image.size(), sites, CFB_TIMING_DEFAULT, &target, &timing, error,
                                    sizeof(error)) ||
            !cfb_patch_merge(&all, &vblank, error, sizeof(error)) || !cfb_patch_merge(&all, &timing, error, sizeof(error))) {
            plan.failure += what + ": " + error + "; ";
            plan.failed.insert(what);
            continue;
        }
        Add(plan, what.c_str(), all, boot);
        plan.thunks.insert(plan.thunks.end(), thunks.begin(), thunks.end());
    }
}

// The routines the online hooks need: the game's own bytes, that no relocation and no other change writes.
void CheckOnline(const BootImage& boot, const char* family, Plan& plan) {
    static constexpr std::pair<unsigned, const char*> kGroups[] = {{CFB_ONLINE_FRIEND_ROOM, "online friend room"},
                                                                   {CFB_ONLINE_SCREENS, "online screens"},
                                                                   {CFB_ONLINE_RANKED, "online ranked"}};
    const std::vector<std::pair<uint64_t, uint64_t>> changes = plan.spans;
    for (const auto& [group, what] : kGroups) {
        char error[256] = "";
        bool ok = cfb_online_check(boot.image.data(), boot.image.size(), cfb_online_sites(family), group, error,
                                   sizeof(error)) != 0;
        unsigned range_group = 0;
        uint64_t from = 0;
        const uint8_t* bytes = nullptr;
        size_t length = 0;
        for (size_t i = 0; ok && cfb_online_range(i, &range_group, &from, &bytes, &length); ++i) {
            if (!(range_group & group)) {
                continue;
            }
            const uint64_t to = from + length;
            const bool relocated = std::any_of(boot.reloc_targets.begin(), boot.reloc_targets.end(),
                                               [&](uint64_t at) { return at < to && at + 8 > from; });
            const bool changed = std::any_of(changes.begin(), changes.end(),
                                             [&](const auto& span) { return span.first < to && span.second > from; });
            if (relocated || changed) {
                std::snprintf(error, sizeof(error), "0x%llx is written by %s", static_cast<unsigned long long>(from),
                              relocated ? "a relocation" : "another change");
                ok = false;
            }
            plan.spans.emplace_back(from, to);
        }
        if (!ok) {
            plan.failure += std::string(what) + ": " + error + "; ";
            plan.failed.insert(what);
        }
    }
}

// The Brazilian Portuguese texts the executable carries, applied as the loader does after the relocations.
void Translate(const BootImage& boot, const char* family, Plan& plan) {
    std::vector<uint8_t> image = Relocated(boot);
    const uint64_t size = boot.image.size(), pool = PoolOffset(size);
    char error[256] = "";
    const auto expect = [&](const char* what, bool ok) {
        if (!ok) {
            plan.failure += std::string(what) + ": " + (error[0] ? error : "rows left in English") + "; ";
            plan.failed.insert(what);
        }
        error[0] = 0;
    };
    expect("pt-BR title menu", cfb_title_menu_ptbr_apply(image.data(), size, family, error, sizeof(error)) > 0);
    size_t table_size = 0;
    const char* table = cfb_native_text_ptbr_table(&table_size);
    CfbNativeTextStats text{};
    expect("pt-BR interface", cfb_native_text_ptbr_apply(image.data(), size, image.data() + pool,
                                                         CFB_NATIVE_TEXT_POOL - CFB_TIMING_CONSTANT_BYTES, family, table,
                                                         table_size, &text, error, sizeof(error)) > 0 &&
                                  text.stale == 0 && text.rejected == 0);
    expect("pt-BR Rapunzel font", cfb_rapunzel_font_ptbr_apply(image.data(), size, family, error, sizeof(error)) > 0);
    table = cfb_movie_subtitles_ptbr_table(&table_size);
    CfbMovieSubtitleStats movies{};
    expect("pt-BR subtitles", cfb_movie_subtitles_ptbr_apply(image.data(), size, cfb_movie_subtitles_ptbr_sites(family),
                                                             table, table_size, &movies, error, sizeof(error)) > 0 &&
                                  movies.stale == 0 && movies.rejected == 0);
}

// What the loader plans for every setting, with the family's verified sites.
Plan PlanAll(const BootImage& boot, const char* family) {
    Plan plan;
    if (boot.image.size() > g_planned.size()) {
        plan.failure = "image larger than the planning buffer";
        return plan;
    }
    std::memcpy(g_planned.data(), boot.image.data(), boot.image.size());
    const uint8_t* image = g_planned.data();
    const uint64_t size = boot.image.size();
    char error[256] = "";
    const auto fail = [&](const char* what) {
        plan.failure += std::string(what) + ": " + error + "; ";
        plan.failed.insert(what);
    };
    CfbPatchSet set{};
    for (const CfbResolution& resolution : cfb_resolutions) {
        if (!cfb_resolution_plan(image, size, cfb_resolution_sites(family), &resolution, kScreenSetter, &set, error,
                                 sizeof(error))) {
            fail(resolution.key);
            continue;
        }
        Add(plan, resolution.key, set, boot);
    }
    CfbPatchSet skip{};
    if (cfb_skip_intro_plan(image, size, cfb_skip_intro_sites(family), &skip, error, sizeof(error))) {
        Add(plan, "skip intro", skip, boot);
    } else {
        fail("skip intro");
    }
    CfbPatchSet borders{};
    if (cfb_cutscene_borders_plan(image, size, cfb_cutscene_borders_sites(family), &borders, error, sizeof(error))) {
        Add(plan, "cutscene borders", borders, boot);
    } else {
        fail("cutscene borders");
    }
    if (!cfb_frame_timing_check(image, size, cfb_frame_timing_sites(family), error, sizeof(error))) {
        fail("30 FPS frame timing");
    }
    CfbPatchSet vblank{}, timing{};
    uint8_t thunk[CFB_TIMING_TICK_THUNK_BYTES] = {};
    const CfbTimingSites* timing_sites = cfb_timing_sites(family);
    if (!cfb_frame_timing_plan_every_vblank(image, size, cfb_frame_timing_sites(family), &vblank, error, sizeof(error))) {
        fail("60 FPS flip rate");
    } else if (!timing_sites || !cfb_timing_build_tick_thunk(thunk, kTickThunk, image, timing_sites, kHold)) {
        std::snprintf(error, sizeof(error), "no 30 Hz action thunk");
        fail("60 FPS timing");
    } else if (!cfb_timing_plan_with(image, size, timing_sites, CFB_TIMING_DEFAULT, kTickThunk, &timing, error,
                                     sizeof(error))) {
        fail("60 FPS timing");
    } else {
        Add(plan, "60 FPS flip rate", vblank, boot);
        Add(plan, "60 FPS timing", timing, boot);
        plan.thunks.insert(plan.thunks.end(), std::begin(thunk), std::end(thunk));
        PlanRates(boot, family, image, vblank, plan);
    }
    CfbPatchSet probe{};
    uint8_t block[CFB_PROBE_BLOCK_BYTES] = {};
    const CfbProbeHooks hooks{kProbeReset, kProbeTick, kProbeBlock, 0};
    if (!cfb_probe_check(image, size, cfb_probe_sites(family), error, sizeof(error)) ||
        !cfb_probe_plan(image, size, cfb_probe_sites(family), &hooks, &probe, error, sizeof(error)) ||
        !cfb_probe_build_thunks(block, kProbeBlock, image, cfb_probe_sites(family))) {
        fail("gameplay probe");
    } else {
        Add(plan, "gameplay probe", probe, boot);
        plan.thunks.insert(plan.thunks.end(), std::begin(block), std::end(block));
    }
    CfbPatchSet observers{};
    if (cfb_timing_plan_observers(image, size, kTickThunk, 0, 1, &observers, error, sizeof(error))) {
        Add(plan, "interface probe", observers, boot);
    } else {
        fail("interface probe");
    }
    if (!cfb_engine_check(image, size, cfb_engine_sites(family), error, sizeof(error))) {
        fail("engine probe");
    }
    CfbExitGamePlan exit_game{};
    if (cfb_exit_game_plan(image, size, cfb_exit_game_sites(family), &exit_game, error, sizeof(error))) {
        Add(plan, "exit game", exit_game.patches, boot);
        plan.spans.emplace_back(exit_game.table, exit_game.table + exit_game.table_bytes);
        if (!cfb_exit_game_check_relocations(&exit_game, boot.reloc_targets.data(), boot.reloc_targets.size(), error,
                                             sizeof(error))) {
            fail("exit game table");
        }
    } else {
        fail("exit game");
    }
    CfbPatchSet recip{};
    std::vector<uint8_t> recip_thunks(CFB_RECIP_THUNK_BYTES);
    if (cfb_recip_plan(image, size, cfb_recip_sites(family), uint64_t(uintptr_t(image)), recip_thunks.data(),
                       kRecipThunks, kRecipRsqrt, kRecipRcp, &recip, error, sizeof(error))) {
        Add(plan, "Jaguar reciprocal estimates", recip, boot);
        plan.thunks.insert(plan.thunks.end(), recip_thunks.begin(), recip_thunks.end());
    } else {
        fail("Jaguar reciprocal estimates");
    }

    if (const CfbNoClothesSites* sites = cfb_no_clothes_sites(family)) {
        std::vector<uint8_t> relocated = Relocated(boot);
        cfb_no_clothes_reset();
        const bool ok = cfb_no_clothes_install(relocated.data(), boot.image.size(), sites, 0x1000, error, sizeof(error));
        if (!ok) {
            fail("No Clothes");
        } else {
            char text[96];
            const uint64_t slot = uint64_t(sites->table) + 0x38;
            std::snprintf(text, sizeof(text), "No Clothes@%llx", static_cast<unsigned long long>(slot));
            plan.sets.push_back(text);
            plan.spans.emplace_back(slot, slot + 8);
        }
        cfb_no_clothes_reset();
    } else {
        std::snprintf(error, sizeof(error), "no sites for %s", family);
        fail("No Clothes");
    }

    // The largest set the loader writes at once: 4K, Jaguar estimates, Skip Intro, Remove Cutscene Borders, 60 FPS
    // with both probes and Exit Game, without overlaps.
    CfbPatchSet all{}, four_k{};
    if (cfb_resolution_plan(image, size, cfb_resolution_sites(family), &cfb_resolutions[CFB_RESOLUTION_COUNT - 1],
                            kScreenSetter, &four_k, error, sizeof(error))) {
        if (!cfb_patch_merge(&all, &four_k, error, sizeof(error)) || !cfb_patch_merge(&all, &recip, error, sizeof(error)) ||
            !cfb_patch_merge(&all, &skip, error, sizeof(error)) ||
            !cfb_patch_merge(&all, &borders, error, sizeof(error)) ||
            !cfb_patch_merge(&all, &vblank, error, sizeof(error)) || !cfb_patch_merge(&all, &timing, error, sizeof(error)) ||
            !cfb_patch_merge(&all, &probe, error, sizeof(error)) ||
            !cfb_patch_merge(&all, &observers, error, sizeof(error)) ||
            !cfb_patch_merge(&all, &exit_game.patches, error, sizeof(error))) {
            fail("all features together");
        } else {
            std::vector<uint8_t> patched = boot.image;
            if (!cfb_patch_apply(patched.data(), patched.size(), &all, error, sizeof(error))) {
                fail("apply");
            }
            Add(plan, "all", all, boot);
        }
    }
    CheckOnline(boot, family, plan);
    Translate(boot, family, plan);
    return plan;
}

std::vector<std::pair<std::string, uint64_t>> Locate(const BootImage& boot) {
    std::vector<std::pair<std::string, uint64_t>> found;
    const auto scan = [&](const CfbLocator* locators, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            uint64_t first = 0;
            const uint32_t matches = cfb_pattern_count(boot.image.data(), boot.image.size(), locators[i].pattern,
                                                       locators[i].count, 2, &first);
            found.emplace_back(std::string(locators[i].name) + " x" + std::to_string(matches), first);
        }
    };
    size_t count = 0;
    const CfbLocator* locators = cfb_resolution_locators(&count);
    scan(locators, count);
    locators = cfb_skip_intro_locators(&count);
    scan(locators, count);
    locators = cfb_cutscene_borders_locators(&count);
    scan(locators, count);
    locators = cfb_frame_timing_locators(&count);
    scan(locators, count);
    locators = cfb_timing_locators(&count);
    scan(locators, count);
    locators = cfb_probe_locators(&count);
    scan(locators, count);
    locators = cfb_engine_locators(&count);
    scan(locators, count);
    locators = cfb_exit_game_locators(&count);
    scan(locators, count);
    locators = cfb_no_clothes_locators(&count);
    scan(locators, count);
    return found;
}

void Compare(const BootImage& reference, const Plan& reference_plan, const BootImage& other) {
    const char* family = ExecutableFamily(*other.build);
    std::printf("%s against %s (family %s)\n", other.build->label, reference.build->label, family);
    CHECK(other.image.size() == reference.image.size());
    CHECK(other.entry == reference.entry && other.init_env == reference.init_env && other.procparam == reference.procparam);
    CHECK(other.header == reference.header && other.segments == reference.segments);
    CHECK(other.bindings == reference.bindings && other.names == reference.names);
    CHECK(other.relocations == reference.relocations);
    if (other.image.size() != reference.image.size()) {
        return;
    }
    std::set<uint64_t> differing;
    for (uint64_t i = 0; i < other.image.size(); ++i) {
        if (other.image[i] != reference.image[i]) {
            differing.insert(i);
        }
    }
    std::printf("  %zu image bytes differ\n", differing.size());
    CHECK(differing.size() <= kMaxRegionalBytes);

    const Plan plan = PlanAll(other, family);
    if (!plan.failure.empty()) {
        std::printf("  %s\n", plan.failure.c_str());
    }
    CHECK(plan.failure.empty());
    CHECK(plan.sets == reference_plan.sets);
    CHECK(plan.thunks == reference_plan.thunks);
    size_t touched = 0;
    for (const auto& [from, to] : plan.spans) {
        const auto it = differing.lower_bound(from);
        touched += it != differing.end() && *it < to ? 1 : 0;
    }
    CHECK(touched == 0);
    CHECK(Locate(other) == Locate(reference));
    std::printf("  %zu planned sets, %zu thunk bytes, %zu locators: identical; no change touches a differing byte\n",
                plan.sets.size(), plan.thunks.size(), Locate(other).size());
}

struct Feature {
    const char* name; // the key of tests/parity_features.tsv
    std::vector<std::string> checks;
};

std::vector<Feature> Features() {
    std::vector<Feature> features = {
        {"render-resolution", {}},
        {"skip-intro", {"skip intro"}},
        {"cutscene-borders", {"cutscene borders"}},
        {"frame-rate-30", {"30 FPS frame timing"}},
        {"high-frame-rate", {"60 FPS flip rate", "60 FPS timing"}},
        {"online-play", {"online friend room", "online screens"}},
        {"ranked-results", {"online ranked"}},
        {"exit-game", {"exit game", "exit game table"}},
        {"pt-br", {"pt-BR title menu", "pt-BR interface", "pt-BR Rapunzel font", "pt-BR subtitles"}},
        {"vector-math", {"Jaguar reciprocal estimates"}},
        {"diagnostics", {"gameplay probe", "interface probe", "engine probe"}},
        {"combined", {"all features together", "apply", "all"}},
    };
    for (const CfbResolution& resolution : cfb_resolutions) {
        features[0].checks.push_back(resolution.key);
    }
    for (const frame_rate::Choice& choice : frame_rate::kChoices) {
        if (choice.fps > 60) {
            features[4].checks.push_back(std::string(choice.id) + " FPS timing");
        }
    }
    return features;
}

// One line per feature and supported build; an image that is not here proves nothing about its build.
void PrintParity(const std::map<std::string, BootImage>& by_folder) {
    std::map<std::string, Plan> plans;
    for (const auto& [folder, boot] : by_folder) {
        const Plan& plan = plans.emplace(folder, PlanAll(boot, ExecutableFamily(*boot.build))).first->second;
        CHECK(plan.failure.empty());
        if (!plan.failure.empty()) {
            std::printf("  %s: %s\n", folder.c_str(), plan.failure.c_str());
        }
    }
    for (const Feature& feature : Features()) {
        for (const GameBuild& build : SupportedBuilds()) {
            const auto plan = plans.find(build.folder);
            if (plan == plans.end()) {
                std::printf("PARITY|%s|%s|NOT VERIFIED|its executable is not here; planned from family %s\n", feature.name,
                            build.folder, ExecutableFamily(build));
                continue;
            }
            std::string failed;
            for (const std::string& check : feature.checks) {
                if (plan->second.failed.count(check)) {
                    failed += (failed.empty() ? "" : ", ") + check;
                }
            }
            std::printf("PARITY|%s|%s|%s|%s\n", feature.name, build.folder, failed.empty() ? "PASS" : "FAIL",
                        failed.empty() ? "real executable" : failed.c_str());
        }
    }
}

std::vector<fs::path> ImageFiles() {
    std::vector<fs::path> files;
    for (const GameBuild& build : SupportedBuilds()) {
        const fs::path file = fs::path(CFB_SOURCE_DIR) / "build" / "image" / build.folder / "boot.bin";
        std::error_code ec;
        if (fs::is_regular_file(file, ec)) {
            files.push_back(file);
        }
    }
    if (const char* listed = std::getenv("CFB_COMPAT_IMAGES")) {
        std::string text = listed;
        for (size_t at = 0; at <= text.size();) {
            const size_t end = std::min(text.find(';', at), text.size());
            if (end > at) {
                files.push_back(PathFromUtf8(text.substr(at, end - at)));
            }
            at = end + 1;
        }
    }
    return files;
}

} // namespace

int main() {
    std::map<std::string, BootImage> by_folder;
    for (const fs::path& file : ImageFiles()) {
        std::optional<BootImage> boot = Load(file);
        CHECK(boot && boot->build);
        if (!boot || !boot->build) {
            std::printf("not a boot image of a supported build: %s\n", Utf8(file.filename()).c_str());
            continue;
        }
        by_folder.emplace(boot->build->folder, std::move(*boot));
    }
    // The comparison is not vacuous: one byte changed under a planned change is refused.
    for (const auto& [folder, boot] : by_folder) {
        if (folder != ExecutableFamily(*boot.build)) {
            continue;
        }
        const Plan plan = PlanAll(boot, folder.c_str());
        CHECK(plan.failure.empty() && !plan.spans.empty());
        if (plan.spans.empty()) {
            continue;
        }
        BootImage changed = boot;
        changed.image[plan.spans.front().first] ^= 0xff;
        CHECK(!PlanAll(changed, folder.c_str()).failure.empty());
        // A relocation rewrites the No Clothes table slot, so the relocation is what has to change.
        if (const CfbNoClothesSites* sites = cfb_no_clothes_sites(folder.c_str())) {
            BootImage moved = boot;
            for (size_t i = 0; i + 2 < moved.relocations.size(); i += 4) {
                if (moved.relocations[i] == uint64_t(sites->table) + 0x38) {
                    moved.relocations[i + 2] += 16;
                }
            }
            CHECK(PlanAll(moved, folder.c_str()).failure.find("No Clothes") != std::string::npos);
        }
    }
    PrintParity(by_folder);
    size_t compared = 0;
    for (const auto& [folder, boot] : by_folder) {
        const char* family = ExecutableFamily(*boot.build);
        const auto reference = by_folder.find(family);
        if (reference == by_folder.end() || folder == family) {
            continue;
        }
        const Plan reference_plan = PlanAll(reference->second, family);
        CHECK(reference_plan.failure.empty());
        Compare(reference->second, reference_plan, boot);
        ++compared;
    }
    if (!compared) {
        std::printf("build compatibility: no second image of a shared family present, skipped (%zu image(s))\n",
                    by_folder.size());
    }
    std::printf("%s (%d checks, %d failures)\n", g_failures ? "FAILED" : "OK", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
