// The supported game builds. scripts/game_profiles.py mirrors the identity fields; tests/game_tests.cpp checks they agree.
#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace cfb {

inline constexpr char kGameTitle[] = "Catherine: Full Body";
inline constexpr char kPortRepository[] = "github.com/saulob/catherine-full-body-pc";
inline constexpr char kAuthorUrl[] = "https://github.com/saulob";
inline constexpr char kSponsorUrl[] = "https://github.com/sponsors/saulob";

// A package of a build, by its param.sfo APP_VER and VERSION. An update (CATEGORY gp) is applied over the packages
// before it.
struct PackageLayer {
    const char* app_ver;
    const char* sfo_version;
    bool update;
};

struct GameBuild {
    const char* title_id;
    const char* content_id;
    const char* version;          // the profile version: the preparation marker's "version"
    const char* folder;           // under game\prepared and game\image; distinct for each build
    const char* eboot_sha256;     // lower-case hex of the finished game's eboot.bin
    std::span<const char* const> extra_files; // files the update adds, required like the game data
    std::span<const char* const> data_files;  // the game's archives; required by a complete installation
    const char* label;            // the name the log, the launcher and the loader show
    const char* region;
    std::span<const PackageLayer> layers; // base package first; the last layer is the finished game
    // Builds whose mapped executable code is byte-identical share one family: it keys the verified patch sites.
    const char* executable_family = nullptr;
    const char* asset_family = nullptr; // builds whose data archives are byte-identical
    const char* np_comm_id = nullptr;   // the trophy set (sce_sys/npbind.dat)
    // A repack of another build's code for older system software: never offered as an update.
    bool backport = false;
};

// The key of the build's verified patch sites (CfbGameBuild.key).
const char* ExecutableFamily(const GameBuild& build);

// True when the build's data archives are the verified ones whose dlc/DLC.bin lists the built-in add-ons.
bool HasBuiltinAddons(const GameBuild& build);

std::span<const GameBuild> SupportedBuilds();

// The finished game's layer: its param.sfo is the one of the installed game.
const PackageLayer& FinishedLayer(const GameBuild& build);

// The finished package's APP_VER and VERSION, formatted for display (01.00 becomes 1.00).
std::string BuildMetadataText(const GameBuild& build);

// The build whose base package a build's update is laid over, or nullptr when the build has no update.
const GameBuild* BaseBuildOf(const GameBuild& build, std::span<const GameBuild> builds = SupportedBuilds());

// The newest build that continues this build's layers with another update, or nullptr when there is none.
const GameBuild* UpdateBuildOf(const GameBuild& build, std::span<const GameBuild> builds = SupportedBuilds());

std::string SupportedBuildsText();

// Files every complete game folder has, whatever the build. The build's data and extra files are required too.
inline constexpr const char* kSharedGameFiles[] = {
    "eboot.bin",
    "sce_discmap.plt",
    "sce_module/libc.prx",
    "sce_module/libSceFios2.prx",
    "sce_sys/param.sfo",
};

// Linked after the eboot in this order: libc.prx needs libSceFios2.prx.
inline constexpr const char* kBundledModules[] = {"libc.prx", "libSceFios2.prx"};

// Written last into a prepared game folder (scripts/game_view.py writes the same one).
inline constexpr char kPreparedMarker[] = ".cfb_view.json";

} // namespace cfb
