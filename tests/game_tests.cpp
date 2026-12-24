// Focused tests of the Catherine: Full Body profile, the param.sfo identity, the settings file and the keyboard bindings.
// Synthetic files in a temporary folder: no window, no Vulkan, no game files.
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <SDL3/SDL_scancode.h>

#include "crash_report.h"
#include "file_browser.h"
#include "game_files.h"
#include "game_install.h"
#include "game_profile.h"
#include "hang_report.h"
#include "launcher_quit.h"
#include "online_settings.h"
#include "options.h"
#include "cfb_accent.h"
#include "cfb_instance.h"
#include "cfb_graphics.h"
#include "cfb_keyboard_player.h"
#include "cfb_launcher.h"
#include "cfb_pad_assign.h"
#include "placement.h"
#include "runtime_log.h"
#include "settings.h"
#include "utf8.h"

using namespace cfb;

#ifndef CFB_SOURCE_DIR
#define CFB_SOURCE_DIR "."
#endif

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

std::filesystem::path TempDir(const char* name) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "cfb-tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

// nullptr removes the variable.
void SetEnvironment(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    value ? setenv(name, value, 1) : unsetenv(name);
#endif
}

std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

void WriteSfo(const std::filesystem::path& path, const std::vector<std::pair<std::string, std::string>>& values) {
    std::vector<char> keys, data;
    std::vector<std::array<uint32_t, 4>> entries; // key_offset|format packed, length, capacity, data_offset
    for (const auto& [key, value] : values) {
        entries.push_back({static_cast<uint32_t>(keys.size()) | (0x0204u << 16),
                           static_cast<uint32_t>(value.size() + 1), static_cast<uint32_t>(value.size() + 1),
                           static_cast<uint32_t>(data.size())});
        keys.insert(keys.end(), key.begin(), key.end());
        keys.push_back('\0');
        data.insert(data.end(), value.begin(), value.end());
        data.push_back('\0');
    }
    const uint32_t header = 20 + static_cast<uint32_t>(entries.size()) * 16;
    const uint32_t key_table = header;
    const uint32_t data_table = key_table + static_cast<uint32_t>(keys.size()) + 4;
    std::vector<char> out(data_table + data.size() + 4, '\0');
    auto put32 = [&](size_t at, uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
    std::memcpy(out.data(), "\0PSF", 4);
    put32(4, 0x00000101);
    put32(8, key_table);
    put32(12, data_table);
    put32(16, static_cast<uint32_t>(entries.size()));
    for (size_t i = 0; i < entries.size(); ++i) {
        put32(20 + i * 16, entries[i][0]);        // key_offset (u16) and format 0x0204 (u16)
        put32(20 + i * 16 + 4, entries[i][1]);
        put32(20 + i * 16 + 8, entries[i][2]);
        put32(20 + i * 16 + 12, entries[i][3]);
    }
    std::memcpy(out.data() + key_table, keys.data(), keys.size());
    std::memcpy(out.data() + data_table, data.data(), data.size());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(out.data(), static_cast<std::streamsize>(out.size()));
}


constexpr char kUsaContentId[] = "UP2611-CUSA14836_00-CATHERINEFBUS009";
constexpr char kUsaEbootSha256[] = "715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d";

const std::vector<std::pair<std::string, std::string>> kUsaSfo = {
    {"TITLE", "Catherine: Full Body"}, {"TITLE_ID", "CUSA14836"}, {"CONTENT_ID", kUsaContentId},
    {"CATEGORY", "gd"}, {"APP_VER", "01.00"}, {"VERSION", "01.00"},
};

std::string SfoText(const std::filesystem::path& dir, std::vector<std::pair<std::string, std::string>> values,
                    const char* key = nullptr, const char* value = nullptr) {
    for (auto& [k, v] : values) {
        if (key && k == key) {
            v = value;
        }
    }
    WriteSfo(dir / "param.sfo", values);
    return ReadFile(dir / "param.sfo");
}

void TestProfile() {
    const std::span<const GameBuild> builds = SupportedBuilds();
    CHECK(builds.size() == 3);
    const GameBuild& build = builds[0];
    CHECK(std::string(kGameTitle) == "Catherine: Full Body");
    CHECK(std::string(build.title_id) == "CUSA14836");
    CHECK(std::string(build.content_id) == kUsaContentId);
    CHECK(std::string(build.version) == "1.00");
    CHECK(std::string(build.folder) == "CUSA14836-1.00");
    CHECK(std::string(build.eboot_sha256) == kUsaEbootSha256);
    CHECK(build.extra_files.empty());
    CHECK(build.data_files.size() == 6);
    CHECK(std::string(build.label) == "CUSA14836 1.00 USA");
    CHECK(std::string(build.region) == "USA");
    CHECK(build.layers.size() == 1);
    CHECK(std::string(FinishedLayer(build).app_ver) == "01.00");
    CHECK(std::string(FinishedLayer(build).sfo_version) == "01.00");
    CHECK(!FinishedLayer(build).update);
    CHECK(BaseBuildOf(build) == nullptr);
    CHECK(UpdateBuildOf(build) == nullptr);
    CHECK(BuildMetadataText(build) == "APP_VER 1.00 \xC2\xB7 VERSION 1.00");
    CHECK(SupportedBuildsText() == "CUSA14836 1.00 USA, CUSA15036 1.00 EU and CUSA15036 1.01 EU (SDK 5.05 backport)");
    CHECK(std::string(ExecutableFamily(build)) == "CUSA14836-1.00");
    CHECK(std::string(build.np_comm_id) == "NPWR17582_00");
    CHECK(!build.backport);
    CHECK(std::string(kPreparedMarker) == ".cfb_view.json");
    const std::vector<std::string> shared(std::begin(kSharedGameFiles), std::end(kSharedGameFiles));
    CHECK(shared.size() == 5);
    CHECK(std::string(kBundledModules[0]) == "libc.prx");
    CHECK(std::string(kBundledModules[1]) == "libSceFios2.prx");

    // scripts/game_profiles.py mirrors the identity fields of every build.
    const std::string python = ReadFile(std::filesystem::path(CFB_SOURCE_DIR) / "scripts" / "game_profiles.py");
    for (const GameBuild& each : builds) {
        CHECK(python.find(std::string("'") + each.title_id + "'") != std::string::npos);
        CHECK(python.find(std::string("'") + each.content_id + "'") != std::string::npos);
        CHECK(python.find(std::string("'") + each.eboot_sha256 + "'") != std::string::npos);
        CHECK(python.find(std::string("'") + each.folder + "'") != std::string::npos);
        for (const char* file : each.data_files) {
            CHECK(python.find(std::string("'") + file + "'") != std::string::npos);
        }
        for (const char* file : each.extra_files) {
            CHECK(python.find(std::string("'") + file + "'") != std::string::npos);
        }
    }
}

// The European builds share the USA executable family, archives and trophies, never its identity or add-ons.
void TestEuropeanBuilds() {
    const std::span<const GameBuild> builds = SupportedBuilds();
    const GameBuild &usa = builds[0], &europe = builds[1], &backport = builds[2];
    CHECK(std::string(europe.title_id) == "CUSA15036" && std::string(backport.title_id) == "CUSA15036");
    CHECK(std::string(europe.content_id) == "EP0177-CUSA15036_00-CATHERINEFBEU009");
    CHECK(std::string(backport.content_id) == europe.content_id);
    CHECK(std::string(europe.eboot_sha256) == "c60bf0f29d5000f385c4cc53c43173c1d80d496e1794bd6b7e2b3f668a328942");
    CHECK(std::string(backport.eboot_sha256) == "77082df94e4ee69650a7d456c41fb26307f1d76927698158c8e8bc01de99bef0");
    CHECK(std::string(europe.folder) == "CUSA15036-1.00" && std::string(backport.folder) == "CUSA15036-1.01");
    CHECK(std::string(europe.label) == "CUSA15036 1.00 EU" && std::string(europe.region) == "Europe");
    CHECK(std::string(ExecutableFamily(europe)) == ExecutableFamily(usa));
    CHECK(std::string(ExecutableFamily(backport)) == ExecutableFamily(usa));
    CHECK(std::string(europe.asset_family) == usa.asset_family && std::string(backport.asset_family) == usa.asset_family);
    CHECK(std::string(europe.np_comm_id) == usa.np_comm_id && std::string(backport.np_comm_id) == usa.np_comm_id);
    CHECK(HasBuiltinAddons(usa) && HasBuiltinAddons(europe) && HasBuiltinAddons(backport));
    CHECK(!europe.backport && backport.backport);
    CHECK(europe.data_files.size() == usa.data_files.size());
    CHECK(backport.extra_files.size() == 1 && std::string(backport.extra_files[0]) == "sce_discmap_patch.plt");
    CHECK(backport.layers.size() == 2 && backport.layers[1].update && std::string(backport.layers[1].app_ver) == "01.01");
    CHECK(BaseBuildOf(backport) == &europe);
    // A backport is not an update the Play page offers.
    CHECK(UpdateBuildOf(europe) == nullptr);
    CHECK(BaseBuildOf(europe) == nullptr && BaseBuildOf(usa) == nullptr);
    for (const GameBuild& a : builds) {
        for (const GameBuild& b : builds) {
            CHECK(&a == &b || std::string(a.folder) != b.folder);
            CHECK(&a == &b || std::string(a.eboot_sha256) != b.eboot_sha256);
        }
    }

    const std::filesystem::path dir = TempDir("europe");
    const std::vector<std::pair<std::string, std::string>> europe_sfo = {
        {"TITLE", "Catherine: Full Body"}, {"TITLE_ID", "CUSA15036"}, {"CONTENT_ID", europe.content_id},
        {"CATEGORY", "gd"}, {"APP_VER", "01.00"}, {"VERSION", "01.00"},
    };
    CHECK(CheckSfoIdentity(SfoText(dir, europe_sfo)).build == &europe);
    CHECK(CheckSfoIdentity(SfoText(dir, europe_sfo, "APP_VER", "01.01")).build == &backport);
    CHECK(CheckPackageIdentity(SfoText(dir, europe_sfo, "CATEGORY", "gp")).state == GameFileState::kDifferentVersion);
    std::vector<std::pair<std::string, std::string>> update_sfo = europe_sfo;
    update_sfo[3].second = "gp";
    update_sfo[4].second = "01.01";
    const GameCheck layer = CheckPackageIdentity(SfoText(dir, update_sfo));
    CHECK(layer.build == &backport && layer.layer == 1);
    // A USA CONTENT_ID with the European TITLE_ID, or the other way, is no build.
    CHECK(CheckSfoIdentity(SfoText(dir, europe_sfo, "CONTENT_ID", usa.content_id)).state == GameFileState::kDifferentVersion);
    CHECK(CheckSfoIdentity(SfoText(dir, kUsaSfo, "CONTENT_ID", europe.content_id)).state == GameFileState::kDifferentVersion);
    CHECK(CheckSfoIdentity(SfoText(dir, europe_sfo, "CONTENT_ID", "EP0177-CUSA15036_00-CATHERINEFBEU000")).state ==
          GameFileState::kDifferentVersion);

    // The loader keys the patch sites by the family: every European build gets the USA sites, by its own fingerprint.
    for (const GameBuild* build : {&usa, &europe, &backport}) {
        const std::filesystem::path image = dir / build->folder;
        std::filesystem::create_directories(image);
        std::ofstream(image / "image.json") << "{\n  \"title_id\": \"" << build->title_id << "\",\n  \"app_ver\": \""
                                             << FinishedLayer(*build).app_ver << "\",\n  \"eboot_sha256\": \""
                                             << build->eboot_sha256 << "\"\n}\n";
        CfbGameBuild found{};
        CHECK(cfb_game_build(Utf8(image).c_str(), &found) == 1);
        CHECK(found.label && std::string(found.label) == build->label);
        CHECK(found.key && std::string(found.key) == "CUSA14836-1.00");
    }
    const std::filesystem::path wrong = dir / "wrong";
    std::filesystem::create_directories(wrong);
    std::ofstream(wrong / "image.json") << "{\"title_id\": \"CUSA15036\", \"app_ver\": \"01.00\", \"eboot_sha256\": \""
                                        << usa.eboot_sha256 << "\"}\n";
    CfbGameBuild none{};
    CHECK(cfb_game_build(Utf8(wrong).c_str(), &none) == 0);
}

void TestSfoIdentity() {
    const std::filesystem::path dir = TempDir("sfo");
    const std::string good = SfoText(dir, kUsaSfo);
    CHECK(SfoString(good, "TITLE_ID") == "CUSA14836");
    CHECK(SfoString(good, "CONTENT_ID") == kUsaContentId);
    CHECK(SfoString(good, "MISSING").empty());
    CHECK(CheckSfoIdentity(good).state == GameFileState::kValid);
    CHECK(CheckSfoIdentity(good).build == &SupportedBuilds()[0]);
    CHECK(CheckPackageIdentity(good).state == GameFileState::kValid);
    CHECK(CheckPackageIdentity(good).layer == 0);

    // The package file name of the supported dump says CUSA13836; only param.sfo decides.
    const std::string wrong_title = SfoText(dir, kUsaSfo, "TITLE_ID", "CUSA13836");
    CHECK(CheckSfoIdentity(wrong_title).state == GameFileState::kDifferentVersion);
    CHECK(CheckSfoIdentity(wrong_title).detail.starts_with("param.sfo TITLE_ID"));
    CHECK(CheckSfoIdentity(SfoText(dir, kUsaSfo, "CONTENT_ID", "UP2611-CUSA14836_00-CATHERINEFBUS000")).state ==
          GameFileState::kDifferentVersion);
    CHECK(CheckSfoIdentity(SfoText(dir, kUsaSfo, "APP_VER", "01.01")).state == GameFileState::kDifferentVersion);
    CHECK(CheckPackageIdentity(SfoText(dir, kUsaSfo, "CATEGORY", "gp")).state == GameFileState::kDifferentVersion);
}

void TestGameTree() {
    const std::filesystem::path dir = TempDir("tree");
    CHECK(CheckGameTree(dir).state == GameFileState::kMissing);
    std::filesystem::create_directories(dir / "sce_sys");
    WriteSfo(dir / "sce_sys" / "param.sfo", kUsaSfo);
    const GameCheck missing = CheckGameTree(dir);
    CHECK(missing.state == GameFileState::kMissing);
    CHECK(missing.detail == "missing eboot.bin");
    CHECK(missing.build == &SupportedBuilds()[0]);
    CHECK(InstalledGameName(GameFileState::kValid, missing.build) == "PS4 CUSA14836 1.00 USA");
    CHECK(InstalledGameName(GameFileState::kMissing, missing.build) == "Not installed");
    CHECK(std::string(StateName(GameFileState::kDifferentVersion)) == "different version");
}

void TestBuildSelection() {
    const std::filesystem::path root = TempDir("build-selection");
    const GameRoots roots{root / "prepared", root / "image"};
    const GameBuild& build = SupportedBuilds()[0];
    CHECK(LastPreparedBuild(roots) == nullptr);
    CHECK(ActiveBuildPaths(roots).app0 == BuildPaths(roots, build).app0);
    std::filesystem::create_directories(roots.prepared / build.folder);
    std::ofstream(roots.prepared / build.folder / kPreparedMarker) << "{\"version\": \"1.00\", \"scope\": \"full\"}\n";
    CHECK(LastPreparedBuild(roots) == &build);
    CHECK(BuildPaths(roots, build).app0 == roots.prepared / "CUSA14836-1.00");
}

// tools\online-instance.ps1 -Build: an instance uses its own complete build, identified by its eboot.bin, never the
// active one and never a folder that only carries the name.
void TestPinnedBuild() {
    const std::filesystem::path root = TempDir("pinned-build");
    const GameRoots roots{root / "prepared", root / "image"};
    for (const GameBuild& build : SupportedBuilds()) CHECK(BuildKey(build) == build.folder);
    const GameBuild& usa = SupportedBuilds()[0];
    const GameBuild& eu = SupportedBuilds()[1];
    CHECK(!PinnedBuildOf(roots, "").set);
    const PinnedBuild unknown = PinnedBuildOf(roots, "CUSA99999-1.00");
    CHECK(unknown.set && !unknown.build && unknown.error.find("CFB_GAME_BUILD names no supported build") == 0);
    CHECK(PinnedBuildOf(roots, BuildKey(usa)).error.find("is not prepared") != std::string::npos);
    const auto prepare = [&](const GameBuild& build, const char* scope, const char* eboot) {
        std::filesystem::create_directories(roots.prepared / build.folder);
        std::filesystem::create_directories(roots.image / build.folder);
        std::ofstream(roots.prepared / build.folder / kPreparedMarker) << "{\"version\": \"x\", \"scope\": \"" << scope << "\"}\n";
        std::ofstream(roots.image / build.folder / "image.json")
            << "{\"title_id\": \"" << build.title_id << "\", \"eboot_sha256\": \"" << eboot << "\"}\n";
    };
    prepare(usa, "core", usa.eboot_sha256);
    CHECK(PinnedBuildOf(roots, BuildKey(usa)).error.find("is not prepared") != std::string::npos);
    prepare(usa, "full", usa.eboot_sha256);
    const PinnedBuild pinned = PinnedBuildOf(roots, BuildKey(usa));
    CHECK(pinned.set && pinned.build == &usa && pinned.error.empty());
    prepare(eu, "full", usa.eboot_sha256);
    CHECK(PinnedBuildOf(roots, BuildKey(eu)).error.find("built from another eboot.bin") != std::string::npos);
    prepare(eu, "full", eu.eboot_sha256);
    CHECK(PinnedBuildOf(roots, BuildKey(eu)).build == &eu);
    // The active build is the one prepared last; a pinned instance ignores it.
    CHECK(LastPreparedBuild(roots) != nullptr);
    SetEnvironment(kPinnedBuildVariable, BuildKey(usa).c_str());
    CHECK(PinnedBuildFromEnvironment(roots).build == &usa);
    SetEnvironment(kPinnedBuildVariable, nullptr);
    CHECK(!PinnedBuildFromEnvironment(roots).set);
}

void TestInstanceLabel() {
    SetEnvironment("CFB_INSTANCE", nullptr);
    CHECK(std::string(cfb_instance_label()).empty());
    SetEnvironment("CFB_INSTANCE", "a");
    CHECK(std::string(cfb_instance_label()) == "a");
    SetEnvironment("CFB_INSTANCE", "Player-2");
    CHECK(std::string(cfb_instance_label()) == "Player-2");
    for (const char* bad : {"a b", "../x", "x\\y", "12345678901234567"}) {
        SetEnvironment("CFB_INSTANCE", bad);
        CHECK(std::string(cfb_instance_label()).empty());
    }
    SetEnvironment("CFB_INSTANCE", nullptr);
}

void TestSettings() {
    const std::filesystem::path dir = TempDir("settings");
    LauncherSettings settings(dir / "cfb.ini");
    settings.ResetToDefaults();
    CHECK(settings.Get(kShowLauncherKey, "") == "1");
    CHECK(settings.Get(kDisplayModeKey, "") == "windowed");
    CHECK(settings.Get(kWindowWidthKey, "") == "1920");
    CHECK(settings.Get(kWindowHeightKey, "") == "1080");
    CHECK(settings.Get(kMonitorKey, "") == "1");
    CHECK(settings.Get(kVSyncKey, "") == "1");
    CHECK(settings.Get(kGraphicsCardKey, "") == "");
    CHECK(settings.Get(kDetailedLoggingKey, "") == "1");
    CHECK(settings.GetBool(kShowLauncherKey, false));
    CHECK(settings.GetInt(kWindowHeightKey, 0) == 1080);

    CHECK(IsValidSetting(kDisplayModeKey, "windowed"));
    CHECK(IsValidSetting(kDisplayModeKey, "borderless"));
    CHECK(!IsValidSetting(kDisplayModeKey, "fullscreen"));
    CHECK(IsValidSetting(cfb_key_actions[CFB_KEY_CROSS].ini_key, "Q"));
    CHECK(!IsValidSetting(cfb_key_actions[CFB_KEY_CROSS].ini_key, "not a key"));
    CHECK(IsLauncherPlacementSetting(kLauncherXKey));

    settings.Set(kDisplayModeKey, "borderless");
    settings.Set(kMonitorKey, "2");
    settings.Set(kLauncherXKey, "120");
    CHECK(settings.Save());
    LauncherSettings reloaded(dir / "cfb.ini");
    CHECK(reloaded.Get(kDisplayModeKey, "") == "borderless");
    CHECK(reloaded.GetInt(kMonitorKey, 1) == 2);
    CHECK(reloaded.GetInt(kLauncherXKey, 0) == 120);
    CHECK(!std::filesystem::exists(dir / "cfb.ini.tmp"));

    std::ofstream(dir / "cfb.ini") << "display_mode = exclusive\n";
    CHECK(LauncherSettings(dir / "cfb.ini").Get(kDisplayModeKey, "windowed") == "windowed");

    reloaded.ResetToDefaults();
    CHECK(reloaded.Get(kDisplayModeKey, "") == "windowed");
    CHECK(reloaded.GetInt(kLauncherXKey, 0) == 120);
    CHECK(LauncherWanted(true, true, false, false));
    CHECK(LauncherWanted(true, false, true, false));
    CHECK(!LauncherWanted(true, false, false, false));
    CHECK(LauncherWanted(false, false, false, true));
}

// The three controller lines of cfb.ini as the game reads them: defaults, spelling, unusable values and older files.
void TestControllerSettings() {
    const std::filesystem::path dir = TempDir("controller-settings");
    const std::string missing = (dir / "missing.ini").string();
    CHECK(cfb_nintendo_controls_load(missing.c_str()) == 0 && cfb_nintendo_controls_load(nullptr) == 0);
    CHECK(cfb_keyboard_player_load(missing.c_str()) == CFB_KEYBOARD_PLAYER_1 && cfb_keyboard_player_load(nullptr) == CFB_KEYBOARD_PLAYER_1);
    CfbPadRequests none;
    cfb_pad_assign_load(missing.c_str(), &none);
    CHECK(none.count == 0);

    const std::filesystem::path file = dir / "cfb.ini";
    const std::string path = file.string();
    for (const char* on : {"1", "on", "yes", "true"}) {
        std::ofstream(file) << "nintendo_controls = " << on << "\n";
        CHECK(cfb_nintendo_controls_load(path.c_str()) == 1);
    }
    for (const char* off : {"0", "off", "no", "false", "maybe", ""}) {
        std::ofstream(file) << "nintendo_controls = " << off << "\n";
        CHECK(cfb_nintendo_controls_load(path.c_str()) == 0);
    }
    std::ofstream(file) << "nintendo_controls = 1\nnintendo_controls = maybe\n";
    CHECK(cfb_nintendo_controls_load(path.c_str()) == 1);

    std::ofstream(file) << "keyboard_player = 2\n";
    CHECK(cfb_keyboard_player_load(path.c_str()) == CFB_KEYBOARD_PLAYER_2);
    std::ofstream(file) << "keyboard_player = Disabled\n";
    CHECK(cfb_keyboard_player_load(path.c_str()) == CFB_KEYBOARD_PLAYER_DISABLED);
    std::ofstream(file) << "keyboard_player = 3\n";
    CHECK(cfb_keyboard_player_load(path.c_str()) == CFB_KEYBOARD_PLAYER_1);

    std::ofstream(file) << "controller_assignments = 00000000000000aa:player2,junk,00000000000000bb:disabled\n";
    CfbPadRequests saved;
    cfb_pad_assign_load(path.c_str(), &saved);
    CHECK(saved.count == 2 && cfb_pad_assign_lookup(&saved, 0xaa) == 2 && cfb_pad_assign_lookup(&saved, 0xbb) == CFB_PAD_REQUEST_DISABLED);

    // A file from before these settings holds none of them.
    std::ofstream(file) << "skip_intro = 1\nframe_rate = 60\n";
    CHECK(cfb_nintendo_controls_load(path.c_str()) == 0 && cfb_keyboard_player_load(path.c_str()) == CFB_KEYBOARD_PLAYER_1);
    cfb_pad_assign_load(path.c_str(), &saved);
    CHECK(saved.count == 0);

    // The launcher writes them as the game reads them.
    LauncherSettings launcher(file);
    launcher.Set(kNintendoControlsKey, "1");
    launcher.Set(kKeyboardPlayerKey, "2");
    launcher.Set(kControllerAssignmentsKey, "00000000000000cc:player1");
    CHECK(launcher.Save());
    CHECK(cfb_nintendo_controls_load(path.c_str()) == 1 && cfb_keyboard_player_load(path.c_str()) == CFB_KEYBOARD_PLAYER_2);
    cfb_pad_assign_load(path.c_str(), &saved);
    CHECK(saved.count == 1 && cfb_pad_assign_lookup(&saved, 0xcc) == 1);
}

// Every stored option: its default is accepted and survives a save, an older file without it keeps the default, an
// unusable value falls back to it, and lines the launcher does not manage stay.
void TestManagedSettings() {
    const std::filesystem::path dir = TempDir("managed-settings");
    const std::filesystem::path file = dir / "cfb.ini";
    std::ofstream(file) << "# kept\nfuture_option = 7\n";
    const LauncherSettings older(file);
    std::set<std::string_view> keys;
    for (const ManagedSetting& setting : ManagedSettings()) {
        CHECK(keys.insert(setting.key).second);
        CHECK(older.Get(setting.key, "unset") == "unset");
        if (!setting.default_value.empty()) CHECK(IsValidSetting(setting.key, setting.default_value));
    }

    LauncherSettings settings(file);
    settings.ResetToDefaults();
    CHECK(settings.Save());
    const LauncherSettings reloaded(file);
    for (const ManagedSetting& setting : ManagedSettings()) {
        if (IsLauncherPlacementSetting(setting.key) || IsOnlineSetting(setting.key) || setting.default_value.empty())
            continue;
        CHECK(reloaded.Get(setting.key, "unset") == setting.default_value);
    }
    CHECK(ReadFile(file).find("# kept") != std::string::npos);
    CHECK(ReadFile(file).find("future_option = 7") != std::string::npos);

    // The switches share one vocabulary, and anything else reads as the default.
    for (const char* key : {kShowLauncherKey, kVSyncKey, kUpscaleKey, kSharpenKey, kAntiAliasingKey, kFrameCounterKey,
                            kFpsInTitleKey, kResolutionInTitleKey, kNintendoControlsKey, kAllowOverlayProgramsKey,
                            kSkipIntroKey, kRemoveCutsceneBordersKey, kEnableDlcContentKey, kTrophyNotificationsKey,
                            kNoClothesKey, kDetailedLoggingKey, kOnlineEnabledKey, kLobbyVisibleKey}) {
        constexpr std::pair<const char*, bool> kWords[] = {{"1", true},  {"on", true},   {"yes", true}, {"true", true},
                                                           {"0", false}, {"off", false}, {"no", false}, {"false", false}};
        for (const auto& [value, on] : kWords) {
            std::ofstream(file, std::ios::trunc) << key << " = " << value << "\n";
            CHECK(LauncherSettings(file).GetBool(key, !on) == on);
        }
        std::ofstream(file, std::ios::trunc) << key << " = maybe\n";
        CHECK(!LauncherSettings(file).GetBool(key, false) && LauncherSettings(file).GetBool(key, true));
    }
}

void TestDlcSetting() {
    const std::filesystem::path dir = TempDir("dlc-setting");
    const auto all = ManagedSettings();
    const auto managed = std::find_if(all.begin(), all.end(),
                                      [](const ManagedSetting& setting) { return setting.key == kEnableDlcContentKey; });
    CHECK(managed != all.end() && managed->default_value == "0");
    CHECK(std::string(kEnableDlcContentKey) == "enable_dlc_content");
    CHECK(IsValidSetting(kEnableDlcContentKey, "1") && IsValidSetting(kEnableDlcContentKey, "0"));
    CHECK(!IsValidSetting(kEnableDlcContentKey, "maybe"));

    // Older files have no line: Off. An invalid value reads as Off too.
    std::ofstream(dir / "cfb.ini") << "skip_intro = 1\nframe_rate = 60\n";
    LauncherSettings legacy(dir / "cfb.ini");
    CHECK(!legacy.GetBool(kEnableDlcContentKey, false));
    std::ofstream(dir / "bad.ini") << "enable_dlc_content = maybe\n";
    CHECK(!LauncherSettings(dir / "bad.ini").GetBool(kEnableDlcContentKey, false));

    // Saved and read back without touching the other gameplay settings; Reset to Default turns it off again.
    legacy.Set(kEnableDlcContentKey, "1");
    CHECK(legacy.Save());
    LauncherSettings reloaded(dir / "cfb.ini");
    CHECK(reloaded.GetBool(kEnableDlcContentKey, false));
    CHECK(reloaded.GetBool(kSkipIntroKey, false) && reloaded.Get(kFrameRateKey, "") == "60");
    CHECK(ReadFile(dir / "cfb.ini").find("enable_dlc_content = 1") != std::string::npos);
    reloaded.ResetToDefaults();
    CHECK(!reloaded.GetBool(kEnableDlcContentKey, true) && !reloaded.GetBool(kSkipIntroKey, true));
    CHECK(reloaded.Save());
    CHECK(!LauncherSettings(dir / "cfb.ini").GetBool(kEnableDlcContentKey, true));
}

// The launcher decides once at start: the setting, and a build whose archives were verified to hold the content.
void TestDlcContent() {
    const std::filesystem::path root = TempDir("dlc-content");
    std::ofstream(root / "on.ini") << "enable_dlc_content = 1\n";
    std::ofstream(root / "off.ini") << "enable_dlc_content = 0\nskip_intro = 1\n";
    const std::string on = Utf8(root / "on.ini"), off = Utf8(root / "off.ini");
    for (const GameBuild& build : SupportedBuilds()) {
        CHECK(HasBuiltinAddons(build));
        const std::filesystem::path image = root / build.folder;
        std::filesystem::create_directories(image);
        std::ofstream(image / "image.json") << "{\"title_id\": \"" << build.title_id << "\", \"app_ver\": \""
                                            << FinishedLayer(build).app_ver << "\", \"eboot_sha256\": \""
                                            << build.eboot_sha256 << "\"}\n";
        CHECK(cfb_dlc_content(on.c_str(), Utf8(image).c_str()) == 1);
        CHECK(cfb_dlc_content(off.c_str(), Utf8(image).c_str()) == 0);
        CHECK(cfb_dlc_content(nullptr, Utf8(image).c_str()) == 0);
    }
    // An unknown executable, or a build whose archives were not verified, gets nothing.
    const std::filesystem::path unknown = root / "unknown";
    std::filesystem::create_directories(unknown);
    std::ofstream(unknown / "image.json") << "{\"title_id\": \"CUSA14836\", \"app_ver\": \"01.00\", \"eboot_sha256\": \""
                                          << std::string(64, '0') << "\"}\n";
    CHECK(cfb_dlc_content(on.c_str(), Utf8(unknown).c_str()) == 0);
    CHECK(cfb_dlc_content(on.c_str(), Utf8(root / "missing").c_str()) == 0);
    GameBuild other = SupportedBuilds()[0];
    other.asset_family = "CFB-OTHER";
    CHECK(!HasBuiltinAddons(other));
    other.asset_family = nullptr;
    CHECK(!HasBuiltinAddons(other));
    // No add-on files are looked for: nothing next to the game is read or created.
    CHECK(!std::filesystem::exists(root / "addcont"));
    const std::string runtime = ReadFile(std::filesystem::path(CFB_SOURCE_DIR) / "src" / "runtime_content.c");
    for (const char* label : {"DLCPLAYER0000000", "DLCCATHERINEV000", "DLCCATHERINEV001", "DLCCATHERINEV002",
                              "DLCPERSONA5SPPLY", "DLCEROMEGANESP00"}) {
        CHECK(runtime.find(label) != std::string::npos);
    }
    // The package import of the earlier design is gone.
    CHECK(!std::filesystem::exists(std::filesystem::path(CFB_SOURCE_DIR) / "launcher" / "dlc_content.h"));
    const std::string install = ReadFile(std::filesystem::path(CFB_SOURCE_DIR) / "launcher" / "game_install.cpp");
    const std::string pages = ReadFile(std::filesystem::path(CFB_SOURCE_DIR) / "launcher" / "launcher_pages.cpp");
    CHECK(install.find("Addon") == std::string::npos && install.find("DLC") == std::string::npos);
    CHECK(pages.find("Install DLC package") == std::string::npos);
    CHECK(pages.find("Enable all additional characters, alternate voices and bonus content already included in the game") !=
              std::string::npos &&
          pages.find("files. \"\n    \"Requires a game restart.") != std::string::npos);
}

// Options that need Catherine-specific work are neither offered by the launcher nor read by the renderer; the video
// core's generic presentation, post-processing and readouts are both, under the same keys.
void TestNoUnsupportedOptions() {
    // The other ports' game-specific settings.
    // One Frame rate: the game's own rate is not a setting of its own (gameplay_frame_rate).
    const char* unsupported[] = {"aspect_ratio", "true_ultrawide", "gameplay_frame_rate", "renderer",
                                 "menu_button_layout", "controller_rumble", "asian_menu_buttons", "voice_language",
                                 "unlock_hermes_mode", "unlock_the_pit", "show_ping", "online_match_code"};
    const char* generic[] = {"presentation", "fsr1", "rcas", "rcas_strength", "smaa", "anisotropy", "show_fps",
                             "show_fps_title", "show_resolution_title", "trophy_notifications",
                             "frame_rate"};
    const std::string renderer = ReadFile(std::filesystem::path(CFB_SOURCE_DIR) / "gpu" / "shim" / "cfb_settings.cpp");
    for (const char* key : unsupported) {
        for (const ManagedSetting& setting : ManagedSettings()) {
            CHECK(setting.key != key);
        }
        CHECK(renderer.find(std::string("key == \"") + key + "\"") == std::string::npos);
    }
    for (const char* key : generic) {
        const auto& all = ManagedSettings();
        CHECK(std::any_of(all.begin(), all.end(), [&](const ManagedSetting& setting) { return setting.key == key; }));
        CHECK(renderer.find(std::string("key == \"") + key + "\"") != std::string::npos);
    }
    CHECK(renderer.find("key == \"vsync\"") != std::string::npos);
    // Controller prompts are applied by the game process before the guest starts, never by the video core.
    CHECK(std::any_of(ManagedSettings().begin(), ManagedSettings().end(),
                      [](const ManagedSetting& setting) { return setting.key == "controller_prompts"; }));
    CHECK(renderer.find("key == \"controller_prompts\"") == std::string::npos);
    CHECK(renderer.find("key == \"graphics_card\"") != std::string::npos);
    const std::string launcher = ReadFile(std::filesystem::path(CFB_SOURCE_DIR) / "launcher" / "launcher.cpp");
    CHECK(launcher.find("PageTrophies") != std::string::npos);
    CHECK(launcher.find("UpdateController") != std::string::npos);
    CHECK(launcher.find("self_update") == std::string::npos);
    const std::string online_page = ReadFile(std::filesystem::path(CFB_SOURCE_DIR) / "launcher" / "online_page.cpp");
    for (const char* gone : {"Private match", "Public rooms", "rooms.list", "match code", "match_code", "CFB_ONLINE"}) {
        CHECK(online_page.find(gone) == std::string::npos);
    }
    // Read by the launcher, the loader and the game's online code only: the video core has no use for them.
    for (const char* key : {"text_language", "allow_overlay_programs", "render_resolution", "skip_intro",
                            "remove_cutscene_borders", "enable_dlc_content", "online_enabled", "show_in_lobby", "online_name", "online_udp_port", "online_stun",
                            "online_connection_test_port", "online_connection_test_result"}) {
        const auto& all = ManagedSettings();
        CHECK(std::any_of(all.begin(), all.end(), [&](const ManagedSetting& setting) { return setting.key == key; }));
        CHECK(renderer.find(std::string("key == \"") + key + "\"") == std::string::npos);
    }
}

void TestOptionsAndInstall() {
    CHECK(std::size(kWindowSizes) == 5);
    for (const WindowSize size : kWindowSizes) {
        CHECK(size.width * 9 == size.height * 16);
    }
    CHECK(kWindowSizes[2] == kGamePictureSize);
    CHECK(WindowSizeLabel(kGamePictureSize).find("the game's own size") != std::string::npos);
    CHECK(std::size(kPageOrder) == 9);
    CHECK(std::string(PageName(PageId::kPlay)) == "Play");
    CHECK(std::string(PageName(PageId::kDisplay)) == "Display");
    CHECK(std::string(PageName(PageId::kGraphics)) == "Graphics");
    CHECK(std::string(PageName(PageId::kGameplay)) == "Gameplay");
    CHECK(std::string(PageName(PageId::kOnline)) == "Online");
    CHECK(std::string(PageName(PageId::kControls)) == "Controls");
    CHECK(std::string(PageName(PageId::kTrophies)) == "Trophies");
    CHECK(std::string(PageName(PageId::kBugReport)) == "Bug Report");
    CHECK(std::string(PageName(PageId::kAbout)) == "About");
    CHECK(kPageOrder[2] == PageId::kGraphics && kPageOrder[3] == PageId::kGameplay && kPageOrder[4] == PageId::kOnline &&
          kPageOrder[5] == PageId::kControls && kPageOrder[6] == PageId::kTrophies && kPageOrder[7] == PageId::kBugReport &&
          kPageOrder[8] == PageId::kAbout);
    CHECK(!LauncherQuitAllowed(true));
    CHECK(LauncherQuitAllowed(false));

    for (const InstallStatus status : {InstallStatus::kInstalled, InstallStatus::kCancelled, InstallStatus::kNotPackage,
                                       InstallStatus::kUnsupportedPackage, InstallStatus::kNotGameFolder,
                                       InstallStatus::kWrongGame, InstallStatus::kWrongVersion, InstallStatus::kIncomplete,
                                       InstallStatus::kReadFailed, InstallStatus::kNoSpace, InstallStatus::kWriteFailed,
                                       InstallStatus::kPrepareFailed}) {
        const InstallMessage message = DescribeInstall(status);
        CHECK(!message.title.empty() && !message.text.empty());
    }
    CHECK(DescribeInstall(InstallStatus::kWrongVersion).text.find("CUSA14836 1.00 USA") != std::string::npos);
}

void TestKeys() {
    CfbKeyMap map;
    cfb_keys_defaults(&map);
    for (int i = 0; i < CFB_KEY_COUNT; ++i) {
        CHECK(map.scancode[i] == cfb_key_actions[i].default_scancode);
    }
    CHECK(map.scancode[CFB_KEY_HOTKEY_WINDOW_MODE] != 0);
    CHECK(cfb_keys_apply(&map, cfb_key_actions[CFB_KEY_CROSS].ini_key, "Q"));
    CHECK(map.scancode[CFB_KEY_CROSS] == SDL_SCANCODE_Q);
    CHECK(!cfb_keys_apply(&map, cfb_key_actions[CFB_KEY_CROSS].ini_key, "escape"));
    CHECK(!cfb_keys_apply(&map, "not_an_action", "Q"));
    CHECK(cfb_keys_apply(&map, cfb_key_actions[CFB_KEY_HOTKEY_WINDOW_MODE].ini_key, "f9"));
    CHECK(map.scancode[CFB_KEY_HOTKEY_WINDOW_MODE] == SDL_SCANCODE_F9);
    char name[32];
    CHECK(std::string(cfb_key_name(map.scancode[CFB_KEY_CROSS], name, sizeof(name))) == "q");
    CHECK(!cfb_key_bindable(0));
}

// Graphics card: the launcher's list (no Automatic row), the card a saved value selects, and the Vulkan device a
// listed card runs on.
void TestGraphicsCard() {
    using CfbGraphics::GpuDevice;
    using CfbGraphics::ListGpus;
    using CfbGraphics::ResolveGpu;
    const std::string nvidia = "NVIDIA GeForce RTX 4070", intel = "Intel(R) UHD Graphics 770";

    // Vulkan enumerates Intel first; the ranking puts the discrete card first, as the game's default did.
    const std::vector<std::string> names = {intel, nvidia};
    const std::vector<std::size_t> order = {1, 0};
    const std::vector<std::string> listed = ListGpus(names, order);
    CHECK(listed.size() == 2);
    CHECK(listed == (std::vector<std::string>{nvidia, intel}));
    CHECK(std::none_of(listed.begin(), listed.end(), [](const std::string& name) {
        return name.empty() || name == "automatic" || name == "Automatic";
    }));

    CHECK(ResolveGpu(listed, "") == nvidia);
    CHECK(ResolveGpu(listed, "auto") == nvidia);
    CHECK(ResolveGpu(listed, "automatic") == nvidia);
    CHECK(ResolveGpu(listed, intel) == intel);
    CHECK(ResolveGpu(listed, nvidia) == nvidia);
    CHECK(ResolveGpu(listed, "AMD Radeon RX 7800 XT") == nvidia);

    // Each row runs on its own Vulkan device, with no offset from a former Automatic row.
    CHECK(GpuDevice(names, order, listed[0]) == 1);
    CHECK(GpuDevice(names, order, listed[1]) == 0);
    CHECK(names[GpuDevice(names, order, listed[0])] == listed[0]);
    CHECK(names[GpuDevice(names, order, listed[1])] == listed[1]);
    CHECK(GpuDevice(names, order, "") == -1);
    CHECK(GpuDevice(names, order, "automatic") == -1);
    CHECK(GpuDevice(names, {0, 1}, intel) == 0 && GpuDevice(names, {0, 1}, nvidia) == 1);

    // Unusable devices (empty names) are not listed; a name shared by two devices is listed once, for the better one.
    CHECK(ListGpus({"", nvidia, ""}, {1, 0, 2}) == (std::vector<std::string>{nvidia}));
    CHECK(ListGpus({nvidia, nvidia}, {1, 0}) == (std::vector<std::string>{nvidia}));
    CHECK(GpuDevice({nvidia, nvidia}, {1, 0}, nvidia) == 1);

    const std::vector<std::string> one = ListGpus({nvidia}, {0});
    CHECK(one.size() == 1);
    CHECK(ResolveGpu(one, "") == nvidia && ResolveGpu(one, intel) == nvidia);
    CHECK(GpuDevice({nvidia}, {0}, ResolveGpu(one, "")) == 0);

    CHECK(ListGpus({}, {}).empty());
    CHECK(ListGpus({"", ""}, {0, 1}).empty());
    CHECK(ListGpus({nvidia}, {3}).empty());
    CHECK(ResolveGpu({}, "") == "");
    CHECK(ResolveGpu({}, nvidia) == "");
    CHECK(GpuDevice({}, {}, nvidia) == -1);

    // cfb.ini: a new file, the retired "automatic", a saved card, a removed card and Reset all select a listed card,
    // and the selected card is what is written.
    const std::filesystem::path dir = TempDir("graphics-card");
    const auto selected = [&](const char* line) {
        std::ofstream(dir / "cfb.ini") << line;
        LauncherSettings settings(dir / "cfb.ini");
        return ResolveGpu(listed, settings.Get(kGraphicsCardKey));
    };
    CHECK(selected("") == nvidia);
    CHECK(selected("graphics_card = automatic\n") == nvidia);
    CHECK(selected("graphics_card = auto\n") == nvidia);
    CHECK(selected("graphics_card = Intel(R) UHD Graphics 770\n") == intel);
    CHECK(selected("graphics_card = AMD Radeon RX 7800 XT\n") == nvidia);

    std::ofstream(dir / "cfb.ini") << "graphics_card = automatic\n";
    {
        LauncherSettings settings(dir / "cfb.ini");
        settings.Set(kGraphicsCardKey, ResolveGpu(listed, settings.Get(kGraphicsCardKey)));
        CHECK(settings.Save());
    }
    CHECK(LauncherSettings(dir / "cfb.ini").Get(kGraphicsCardKey) == nvidia);
    {
        LauncherSettings settings(dir / "cfb.ini");
        settings.Set(kGraphicsCardKey, intel);
        settings.ResetToDefaults();
        CHECK(settings.Get(kGraphicsCardKey) == "");
        settings.Set(kGraphicsCardKey, ResolveGpu(listed, settings.Get(kGraphicsCardKey)));
        CHECK(settings.Get(kGraphicsCardKey) == nvidia);
    }
}

void TestHash() {
    const std::filesystem::path dir = TempDir("hash");
    const std::filesystem::path file = dir / "abc.bin";
    std::ofstream(file, std::ios::binary) << "abc";
    CHECK(Sha256Hex(file) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Sha256Hex(dir / "missing.bin").empty());
}

void TestDetailedLogging() {
    const std::filesystem::path dir = TempDir("logging");
    const std::filesystem::path file = dir / "cfb.ini";
    bool managed = false;
    for (const ManagedSetting& setting : ManagedSettings()) {
        managed |= setting.key == kDetailedLoggingKey && setting.default_value == "1";
    }
    CHECK(managed);
    CHECK(LauncherSettings(file).GetBool(kDetailedLoggingKey, true));
    CHECK(cfb_detailed_logging(file.string().c_str()) == 1);
    CHECK(cfb_detailed_logging(nullptr) == 1);

    std::ofstream(file) << "detailed_logging = 0\n";
    CHECK(!LauncherSettings(file).GetBool(kDetailedLoggingKey, true));
    CHECK(cfb_detailed_logging(file.string().c_str()) == 0);
    std::ofstream(file) << "detailed_logging = 1\n";
    CHECK(cfb_detailed_logging(file.string().c_str()) == 1);
    std::ofstream(file) << "detailed_logging = true\n";
    CHECK(cfb_detailed_logging(file.string().c_str()) == 1);
    std::ofstream(file) << "detailed_logging = garbage\n";
    CHECK(cfb_detailed_logging(file.string().c_str()) == 1);
    std::ofstream(file) << "vsync = 0\n";
    CHECK(cfb_detailed_logging(file.string().c_str()) == 1);

    {
        LauncherSettings settings(file);
        settings.SetBool(kDetailedLoggingKey, false);
        CHECK(settings.Save());
        CHECK(cfb_detailed_logging(file.string().c_str()) == 0);
    }
    {
        LauncherSettings settings(file);
        CHECK(!settings.GetBool(kDetailedLoggingKey, true));
        settings.ResetToDefaults();
        CHECK(settings.Save());
    }
    CHECK(cfb_detailed_logging(file.string().c_str()) == 1);
}

void TestLogsDirectory() {
    const std::filesystem::path root = TempDir("logs-directory");
    char out[4096];

    const std::filesystem::path default_dir = root / "logs";
    CHECK(cfb_logs_directory(Utf8(default_dir).c_str(), nullptr, out, sizeof(out)));
    CHECK(PathFromUtf8(out) == default_dir);
    CHECK(!std::filesystem::exists(default_dir));

    const std::filesystem::path log = root / "nested" / "run.log";
    CHECK(cfb_logs_directory(Utf8(default_dir).c_str(), Utf8(log).c_str(), out, sizeof(out)));
    CHECK(PathFromUtf8(out) == log.parent_path());

    CHECK(cfb_logs_directory(Utf8(default_dir).c_str(), "", out, sizeof(out)));
    CHECK(PathFromUtf8(out) == default_dir);
    CHECK(!cfb_logs_directory(nullptr, nullptr, out, sizeof(out)));
    CHECK(!cfb_logs_directory(Utf8(default_dir).c_str(), Utf8(log).c_str(), nullptr, sizeof(out)));
    CHECK(!cfb_logs_directory(Utf8(default_dir).c_str(), Utf8(log).c_str(), out, 0));

    const std::filesystem::path unicode =
        root / "logs with space" / PathFromUtf8("\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E");
    CHECK(cfb_logs_directory(Utf8(unicode).c_str(), nullptr, out, sizeof(out)));
    CHECK(PathFromUtf8(out) == unicode);
}

void TestLogRetention() {
    CHECK(runtime_log_should_remove(0, 1, 0));
    CHECK(!runtime_log_should_remove(1, 1, 0));
    CHECK(!runtime_log_should_remove(0, 0, 0));
    CHECK(!runtime_log_should_remove(0, 1, 1));

    const std::filesystem::path file = TempDir("log-retention") / "run.log";
    std::ofstream(file) << "run\n";
    CHECK(std::filesystem::exists(file));
    runtime_log_set_session_path(file.string().c_str());
    runtime_log_set_detailed(0);
    runtime_log_mark_clean_exit();
    runtime_log_finalize();
    CHECK(!std::filesystem::exists(file));
}

std::string SessionLogName(unsigned number) {
    char name[64];
    std::snprintf(name, sizeof(name), "catherine_full_body_%03u.log", number);
    return name;
}

void CloseLog(void* handle) {
#ifdef _WIN32
    _close(_open_osfhandle(reinterpret_cast<intptr_t>(handle), 0));
#else
    close(static_cast<int>(reinterpret_cast<intptr_t>(handle)));
#endif
}

void TestSessionLogFiles() {
    char path[4200];
    void* handle = nullptr;
    const std::filesystem::path fresh = TempDir("session-logs-fresh") / "logs";
    CHECK(runtime_log_create(Utf8(fresh).c_str(), nullptr, path, sizeof(path), &handle));
    CloseLog(handle);
    CHECK(PathFromUtf8(path) == fresh / SessionLogName(1));
    CHECK(runtime_log_create(Utf8(fresh).c_str(), nullptr, path, sizeof(path), &handle));
    CloseLog(handle);
    CHECK(PathFromUtf8(path) == fresh / SessionLogName(2));

    const std::filesystem::path dir = TempDir("session-logs");
    for (unsigned number = 1; number <= 60; ++number) {
        std::ofstream(dir / SessionLogName(number)) << "run\n";
    }
    std::ofstream(dir / "catherine_full_body_notes.log") << "kept\n";
    std::ofstream(dir / "trg-updater.log") << "kept\n";
    CHECK(runtime_log_create(Utf8(dir).c_str(), nullptr, path, sizeof(path), &handle));
    CloseLog(handle);
    CHECK(PathFromUtf8(path) == dir / SessionLogName(61));
    CHECK(!std::filesystem::exists(dir / SessionLogName(1)));
    CHECK(!std::filesystem::exists(dir / SessionLogName(11)));
    CHECK(std::filesystem::exists(dir / SessionLogName(12)));
    CHECK(std::filesystem::exists(dir / "catherine_full_body_notes.log"));
    CHECK(std::filesystem::exists(dir / "trg-updater.log"));
    const auto numbered = [&] {
        size_t count = 0;
        for (unsigned number = 1; number <= 70; ++number) {
            count += std::filesystem::exists(dir / SessionLogName(number)) ? 1 : 0;
        }
        return count;
    };
    CHECK(numbered() == RUNTIME_LOG_KEPT_RUNS);

    const std::filesystem::path given = dir / "given" / "run.log";
    CHECK(runtime_log_create(Utf8(dir).c_str(), Utf8(given).c_str(), path, sizeof(path), &handle));
    CloseLog(handle);
    CHECK(PathFromUtf8(path) == given);
    CHECK(numbered() == RUNTIME_LOG_KEPT_RUNS);
}

bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

void TestCrashReport() {
    CHECK(std::string(crash_exception_name(0xC0000005u)) == "ACCESS_VIOLATION");
    CHECK(std::string(crash_exception_name(0xC0000409u)) == "STATUS_STACK_BUFFER_OVERRUN");
    CHECK(crash_exception_name(0x12345678u) == nullptr);
    CHECK(std::string(crash_signal_name(SIGSEGV)) == "SIGSEGV");

    CrashReport report{};
    report.event = "Windows unhandled exception";
    report.version = "9.8.7";
    report.game_build = "CUSA05262 1.01 Europe";
    report.uptime_ms = 3723456;
    report.code = 0xC0000005u;
    report.address = 0x7FF612340000ull;
    report.location = "catherine_full_body.exe+0x1234";
    report.parameter_count = 2;
    report.parameters[0] = 1;
    report.parameters[1] = 0x10;
    report.thread_id = 77;
    report.process_id = 88;
    char text[4096];
    size_t length = crash_report_format(&report, text, sizeof(text));
    std::string block(text, length);
    CHECK(length == std::strlen(text));
    CHECK(block.rfind(CRASH_REPORT_RULE "CRASH REPORT\n" CRASH_REPORT_RULE "Windows unhandled exception\n", 0) == 0);
    CHECK(Has(block, "Product: Catherine: Full Body PC 9.8.7\n"));
    CHECK(Has(block, "Game build: CUSA05262 1.01 Europe\n"));
    CHECK(Has(block, "Uptime: 01:02:03\n"));
    CHECK(Has(block, "Exception code: 0xC0000005 (ACCESS_VIOLATION)\n"));
    CHECK(Has(block, "Exception address: 0x00007FF612340000\n"));
    CHECK(Has(block, "Faulting module: catherine_full_body.exe+0x1234\n"));
    CHECK(Has(block, "Exception parameters: 2\n  parameter[0]: 0x0000000000000001\n"));
    CHECK(Has(block, "Memory access: write\nReferenced address: 0x0000000000000010\n"));
    CHECK(Has(block, "Thread ID: 77\nProcess ID: 88\n"));
    CHECK(!Has(block, "Reason:"));

    report.reason = "abort() was called";
    report.game_build = nullptr;
    report.location = nullptr;
    report.code = 0xC0000409u;
    report.parameter_count = 40;
    block.assign(text, crash_report_format(&report, text, sizeof(text)));
    CHECK(Has(block, "Reason: abort() was called\n"));
    CHECK(!Has(block, "Game build:"));
    CHECK(Has(block, "Faulting module: unknown\n"));
    CHECK(Has(block, "Exception parameters: 15\n"));
    CHECK(Has(block, "parameter[14]"));
    CHECK(!Has(block, "parameter[15]"));
    CHECK(!Has(block, "Memory access"));

    CrashReport posix{};
    posix.event = "Linux fatal signal";
    posix.signal = SIGSEGV;
    posix.signal_code = 1;
    posix.address = 0x401000;
    posix.has_referenced_address = 1;
    posix.referenced_address = 0x8;
    block.assign(text, crash_report_format(&posix, text, sizeof(text)));
    CHECK(Has(block, "Signal: 11 (SIGSEGV), code 1\nInstruction address: 0x0000000000401000\n"));
    CHECK(Has(block, "Referenced address: 0x0000000000000008\n"));
    CHECK(!Has(block, "Exception code"));
    CHECK(Has(block, "Product: Catherine: Full Body PC unknown\n"));

    char tiny[64];
    CHECK(crash_report_format(&report, tiny, sizeof(tiny)) == sizeof(tiny) - 1);
    CHECK(tiny[sizeof(tiny) - 1] == '\0');
    CHECK(crash_report_format(&report, tiny, 0) == 0);
}

const Rect kScreen{0, 0, 1920, 1040};
const std::vector<Rect> kWorkAreas{kScreen};
const Rect kNormal{200, 100, 1480, 820};

WindowState NormalState(Rect rect) { return {rect, false, false}; }

void TestPlacementVisibility() {
    const auto visible = [](const Rect& rect) { return PlacementIsVisible(WindowPlacement{rect}, kWorkAreas); };
    CHECK(visible(kNormal));
    const std::vector<Rect> two{{-1920, 0, 0, 1040}, kScreen};
    const WindowPlacement straddling{{-600, 100, 680, 820}};
    CHECK(PlacementIsVisible(straddling, two));
    CHECK(PlacementIsVisible(straddling, kWorkAreas));
    CHECK(!visible({3000, 100, 4280, 820}));   // the second monitor was unplugged
    CHECK(!visible({-1500, 100, -220, 820}));
    CHECK(!visible({200, 1030, 1480, 1750}));  // 10 pixels left above the taskbar
    CHECK(!visible({1850, 100, 3130, 820}));   // 70 pixels wide on screen
    CHECK(!visible({0, 0, 0, 0}));
    CHECK(!visible({200, 100, 300, 150}));     // smaller than any launcher
    CHECK(!PlacementIsVisible(WindowPlacement{kNormal}, std::span<const Rect>()));

    // Stored rectangles are in the display's pixels, whatever its scale: the same window at 100%, 150% and 225%.
    const Rect at_150{300, 150, 2220, 1230};
    const Rect at_225{450, 225, 3330, 1845};
    CHECK(PlacementIsVisible(WindowPlacement{at_150}, std::vector<Rect>{{0, 0, 2880, 1560}}));
    CHECK(PlacementIsVisible(WindowPlacement{at_225}, std::vector<Rect>{{0, 0, 3840, 2100}}));
    // The resolution went down: what lay inside a 4K desktop can be outside a 1080p one.
    CHECK(!PlacementIsVisible(WindowPlacement{{2600, 1200, 3500, 1760}}, kWorkAreas));

    const WindowPlacement gone{{3000, 100, 4280, 820}, true, true};
    const OpenPlacement restored = ChooseOpenPlacement(gone, kWorkAreas);
    CHECK(restored.source == PlacementSource::kOffscreen && restored.restore);
    CHECK(!PlacementIsSet(*restored.restore) && restored.restore->maximized && restored.restore->fullscreen);
    const OpenPlacement kept = ChooseOpenPlacement(WindowPlacement{kNormal, true}, kWorkAreas);
    CHECK(kept.source == PlacementSource::kSaved && kept.restore == (WindowPlacement{kNormal, true}));
}

void TestPlacementTracking() {
    PlacementTracker tracker;
    tracker.Observe(NormalState(kNormal), false, 0.0);
    CHECK(!tracker.TakeSettled(10.0));  // the first observation is what was opened
    const Rect moved{300, 150, 1580, 870};
    tracker.Observe(NormalState(moved), false, 11.0);
    CHECK(!tracker.TakeSettled(11.2));
    const auto settled = tracker.TakeSettled(11.6);
    CHECK(settled && settled->normal == moved && !settled->maximized);
    CHECK(!tracker.TakeSettled(20.0));
    tracker.Observe(NormalState({300, 150, 1000, 700}), false, 21.0);
    tracker.Observe(NormalState({300, 150, 1100, 750}), false, 21.3);
    CHECK(!tracker.TakeSettled(21.6));  // a second resize restarts the delay
    const auto resized = tracker.TakeSettled(21.9);
    CHECK(resized && resized->normal == (Rect{300, 150, 1100, 750}));
    tracker.Observe(NormalState({10, 10, 1290, 730}), false, 22.0);
    const auto closed = tracker.Flush();  // closing does not wait for the delay
    CHECK(closed && closed->normal == (Rect{10, 10, 1290, 730}));
    CHECK(!tracker.Flush());

    PlacementTracker maximized(WindowPlacement{kNormal});
    maximized.Observe(WindowState{kScreen, true, false}, false, 1.0);
    const auto zoomed = maximized.Flush();
    CHECK(zoomed && zoomed->maximized && zoomed->normal == kNormal);
    maximized.Observe(NormalState(kNormal), false, 2.0);
    const auto restored = maximized.Flush();
    CHECK(restored && !restored->maximized && restored->normal == kNormal);

    // SDL may drop the maximized flag of a minimized window; the minimized coordinates mean nothing either.
    PlacementTracker minimized(WindowPlacement{kNormal, true});
    minimized.Observe(WindowState{{-32000, -32000, -31840, -31972}, false, true}, false, 1.0);
    CHECK(!minimized.Flush());
    CHECK(minimized.Current()->maximized && minimized.Current()->normal == kNormal);

    PlacementTracker fullscreen(WindowPlacement{kNormal, true});
    fullscreen.Observe(WindowState{{0, 0, 3840, 2160}, false, false}, true, 1.0);
    const auto full = fullscreen.Flush();
    CHECK(full && full->fullscreen && full->maximized && full->normal == kNormal);
    fullscreen.Observe(WindowState{kScreen, true, false}, false, 2.0);
    const auto left = fullscreen.Flush();
    CHECK(left && !left->fullscreen && left->maximized && left->normal == kNormal);

    // A saved rectangle that was off-screen: the window opened at its default place, which is then kept.
    PlacementTracker recovered(ChooseOpenPlacement(WindowPlacement{{3000, 100, 4280, 820}}, kWorkAreas).restore);
    recovered.Observe(NormalState(kNormal), false, 0.0);
    const auto healed = recovered.TakeSettled(1.0);
    CHECK(healed && healed->normal == kNormal);
}

void TestPlacementSettings() {
    const std::filesystem::path dir = TempDir("placement");
    LauncherSettings settings(dir / "cfb.ini");
    settings.Set(kDisplayModeKey, "borderless");
    settings.Set(kWindowWidthKey, "2560");
    settings.Set(kMonitorKey, "2");
    CHECK(settings.Save());

    const WindowPlacement launcher{{-1700, 80, -420, 800}, true, true};
    const Values values = PlacementValues(launcher);
    CHECK(values.size() == 6);
    for (const auto& [key, value] : values) {
        CHECK(IsLauncherPlacementSetting(key));
    }
    for (const char* game : {kDisplayModeKey, kWindowWidthKey, kWindowHeightKey, kMonitorKey}) {
        CHECK(!IsLauncherPlacementSetting(game));
        CHECK(values.find(game) == values.end());
    }
    CHECK(settings.SaveNow(values));

    LauncherSettings reloaded(dir / "cfb.ini");
    CHECK(ReadPlacement(reloaded) == launcher);
    CHECK(reloaded.Get(kDisplayModeKey) == "borderless");  // the launcher's F11 is not the game's Display mode
    CHECK(reloaded.GetInt(kWindowWidthKey, 0) == 2560);
    CHECK(reloaded.GetInt(kMonitorKey, 0) == 2);
    reloaded.ResetToDefaults();
    CHECK(reloaded.Save());
    LauncherSettings reset(dir / "cfb.ini");
    CHECK(reset.Get(kDisplayModeKey) == "windowed");
    CHECK(ReadPlacement(reset) == launcher);
    CHECK(!PlacementIsSet(ReadPlacement(LauncherSettings(dir / "missing.ini"))));
}

void TestHangReport() {
    HangReport report{};
    report.reason = "the game presented no frame for 15 s";
    report.version = "9.8.7";
    report.game_build = "CUSA05083 1.00 USA";
    report.os = "Windows 10.0.26200";
    report.time = "2026-10-27T13:45:12";
    report.session_log = "catherine_full_body_012.log";
    report.uptime_ms = 3723456;
    report.process_id = 88;
    report.frames = 4567;
    report.threads = 41;
    report.reported = 39;
    char text[4096];
    std::string block(text, hang_report_format(&report, text, sizeof(text)));
    CHECK(block.rfind(CRASH_REPORT_RULE "HANG REPORT\n" CRASH_REPORT_RULE, 0) == 0);
    CHECK(Has(block, "Reason: the game presented no frame for 15 s\n"));
    CHECK(Has(block, "Product: Catherine: Full Body PC 9.8.7\n"));
    CHECK(Has(block, "Game build: CUSA05083 1.00 USA\nOS: Windows 10.0.26200\nTime: 2026-10-27T13:45:12\n"));
    CHECK(Has(block, "Uptime: 01:02:03\nProcess ID: 88\nSession log: catherine_full_body_012.log\n"));
    CHECK(Has(block, "Frames presented: 4567\nThreads: 41, 39 reported"));
    CHECK(!Has(block, "CRASH REPORT"));
    report.game_build = report.os = report.session_log = nullptr;
    block.assign(text, hang_report_format(&report, text, sizeof(text)));
    CHECK(!Has(block, "Game build:") && !Has(block, "OS:") && !Has(block, "Session log:"));

    std::vector<std::string> names;
    for (unsigned i = 0; i < HANG_REPORT_MAX_FRAMES + 10; ++i) {
        names.push_back("ntdll.dll+0x" + std::to_string(i));
    }
    std::vector<const char*> frames;
    for (const std::string& name : names) {
        frames.push_back(name.c_str());
    }
    HangThread thread{4242, "cfb:window\n\"x\"", nullptr, 1, 3, frames.data()};
    std::string lines(text, hang_report_format_thread(&thread, text, sizeof(text)));
    CHECK(lines == "\nThread 4242 \"cfb:window??x?\" (game window)\n  #00 ntdll.dll+0x0\n  #01 ntdll.dll+0x1\n"
                   "  #02 ntdll.dll+0x2\n");
    thread = {7, nullptr, "stack walk timed out", 0, 1, frames.data()};
    lines.assign(text, hang_report_format_thread(&thread, text, sizeof(text)));
    CHECK(lines == "\nThread 7\n  (stack walk timed out)\n  #00 ntdll.dll+0x0\n");
    thread.frame_count = static_cast<unsigned>(frames.size());
    lines.assign(text, hang_report_format_thread(&thread, text, sizeof(text)));
    CHECK(Has(lines, "  #47 ntdll.dll+0x47\n") && !Has(lines, "#48"));
    char tiny[32];
    CHECK(hang_report_format_thread(&thread, tiny, sizeof(tiny)) == sizeof(tiny) - 1 && tiny[sizeof(tiny) - 1] == '\0');
    CHECK(hang_report_format(&report, tiny, 0) == 0);

    char name[16];
    CHECK(hang_report_file_name(1, name, sizeof(name)) && std::string(name) == "hang_001.txt");
    CHECK(hang_report_file_name(1234, name, sizeof(name)) && std::string(name) == "hang_1234.txt");
    CHECK(!hang_report_file_name(1, name, 8));
    unsigned number = 0;
    CHECK(hang_report_number("hang_007.txt", &number) && number == 7);
    CHECK(hang_report_number("hang_1234.txt", &number) && number == 1234);
    CHECK(!hang_report_number("hang_007.txt.bak", &number));
    CHECK(!hang_report_number("hang_.txt", &number));
    CHECK(!hang_report_number("catherine_full_body_007.log", &number));
    CHECK(std::string(hang_report_base_name("\\Device\\HarddiskVolume3\\Windows\\System32\\ntdll.dll")) == "ntdll.dll");
    CHECK(std::string(hang_report_base_name("C:/Users/someone/Games/catherine_full_body.exe")) ==
          "catherine_full_body.exe");
    CHECK(std::string(hang_report_base_name("SDL3.dll")) == "SDL3.dll");
}

// Run last: it sends this process's stdout and stderr to a session log, which echoes them to the console.
void TestCrashReportReachesSessionLog() {
    char path[4200];
    CHECK(runtime_log_start(Utf8(TempDir("crash-log")).c_str(), nullptr, path, sizeof(path)));
    CrashReport report{};
    report.event = "Windows unhandled exception";
    report.version = "1.2.3";
    char text[1024];
    crash_report_format(&report, text, sizeof(text));
    std::fputs(text, stderr);
    std::fputs(CRASH_REPORT_RULE, stderr);
    runtime_log_flush();
    const std::string log = ReadFile(PathFromUtf8(path));
    CHECK(Has(log, CRASH_REPORT_RULE "CRASH REPORT\n"));
    CHECK(Has(log, "Product: Catherine: Full Body PC 1.2.3\n"));
    CHECK(log.size() >= std::strlen(CRASH_REPORT_RULE) &&
          log.compare(log.size() - std::strlen(CRASH_REPORT_RULE), std::string::npos, CRASH_REPORT_RULE) == 0);
}
void TestFileChooser() {
    const std::filesystem::path dir = TempDir("chooser");
    std::filesystem::create_directories(dir / "sub");
    std::filesystem::create_directories(dir / ".hidden");
    for (const char* name : {"keys.json", "config.TOML", "game.pkg", "notes.txt", ".secret.json"}) {
        std::ofstream(dir / name) << "x";
    }
    const auto names = [&dir](std::string_view extension) {
        std::string out;
        for (const FolderEntry& entry : ListFolder(dir, extension, false).entries) {
            out += entry.name + ";";
        }
        return out;
    };
    CHECK(names(".json;.toml") == "sub;config.TOML;keys.json;");
    CHECK(names(".pkg") == "sub;game.pkg;");
    CHECK(names("") == "sub;config.TOML;game.pkg;keys.json;notes.txt;");

    CHECK(GamescopeSession("gamescope-0", nullptr));
    CHECK(GamescopeSession(nullptr, "gamescope"));
    CHECK(GamescopeSession("", "KDE:gamescope"));
    CHECK(!GamescopeSession(nullptr, nullptr));
    CHECK(!GamescopeSession("", "KDE"));
#ifdef _WIN32
    CHECK(!UseBuiltInChooser());
#else
    CHECK(!HasDesktopDialog(nullptr));
    CHECK(!HasDesktopDialog(""));
    const std::filesystem::path tools_dir = dir / "fake-bin";
    std::filesystem::create_directories(tools_dir / "zenity");
    CHECK(!HasDesktopDialog(Utf8(tools_dir).c_str()));
    std::filesystem::remove(tools_dir / "zenity");
    {
        std::ofstream(tools_dir / "zenity") << "#!/bin/sh\n";
    }
    std::filesystem::permissions(tools_dir / "zenity", std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace);
    CHECK(!HasDesktopDialog(Utf8(tools_dir).c_str()));
    std::filesystem::permissions(tools_dir / "zenity", std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace);
    CHECK(HasDesktopDialog(Utf8(tools_dir).c_str()));
    std::filesystem::remove(tools_dir / "zenity");
    {
        std::ofstream(tools_dir / "kdialog") << "#!/bin/sh\n";
    }
    std::filesystem::permissions(tools_dir / "kdialog", std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace);
    CHECK(HasDesktopDialog(Utf8(tools_dir).c_str()));
#endif

    // The key chooser's own places: shadPS4's data folders, which the listing would hide.
    const char* previous = std::getenv("XDG_DATA_HOME");
    const std::string saved = previous ? previous : "";
    std::filesystem::create_directories(dir / "shadPS4");
    SetEnvironment("XDG_DATA_HOME", Utf8(dir).c_str());
    std::vector<Place> places;
    AddShadPs4Places(places);
    CHECK(!places.empty() && places.front().label == "shadPS4" && places.front().path == dir / "shadPS4");
    SetEnvironment("XDG_DATA_HOME", saved.empty() ? nullptr : saved.c_str());
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}
} // namespace

int main() {
    TestProfile();
    TestEuropeanBuilds();
    TestSfoIdentity();
    TestGameTree();
    TestBuildSelection();
    TestPinnedBuild();
    TestInstanceLabel();
    TestSettings();
    TestManagedSettings();
    TestDlcSetting();
    TestControllerSettings();
    TestDlcContent();
    TestNoUnsupportedOptions();
    TestGraphicsCard();
    TestKeys();
    TestOptionsAndInstall();
    TestHash();
    TestDetailedLogging();
    TestLogsDirectory();
    TestLogRetention();
    TestSessionLogFiles();
    TestCrashReport();
    TestHangReport();
    TestFileChooser();
    TestPlacementVisibility();
    TestPlacementTracking();
    TestPlacementSettings();
    TestCrashReportReachesSessionLog();
    std::printf("%s (%d checks, %d failures)\n", g_failures ? "FAILED" : "OK", g_checks, g_failures);
    runtime_log_flush();
    return g_failures ? 1 : 0;
}
