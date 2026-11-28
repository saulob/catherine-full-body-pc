#include "game_profile.h"

#include <algorithm>
#include <string_view>

namespace cfb {
namespace {

// PS4 metadata is "NN.NN"; the launcher shows "N.NN".
std::string DisplayVersion(std::string_view version) {
    size_t first = 0;
    while (first + 1 < version.size() && version[first] == '0' && version[first + 1] != '.') {
        ++first;
    }
    return std::string(version.substr(first));
}

constexpr PackageLayer kUsaLayers[] = {{"01.00", "01.00", false}};
constexpr PackageLayer kEuropeLayers[] = {{"01.00", "01.00", false}};
constexpr PackageLayer kEuropeBackportLayers[] = {{"01.00", "01.00", false}, {"01.01", "01.00", true}};

constexpr const char* kDataFiles[] = {"data/Base.cpk",   "data/Model.cpk",  "data/Patch.cpk",
                                      "data/Puzzle.cpk", "data/Shader.cpk", "data/keyfree.cpk"};
constexpr const char* kBackportFiles[] = {"sce_discmap_patch.plt"};

constexpr char kWesternCode[] = "CUSA14836-1.00";
constexpr char kWesternAssets[] = "CFB-WEST-1.00";
constexpr char kWesternTrophies[] = "NPWR17582_00";

// The European executables differ from the USA one only in regional NP data (title ID, NP title secret, the
// sceNpSetContentRestriction age 18 for 17) and, for the backport, the SDK version stamps.
constexpr GameBuild kGameBuilds[] = {
    {"CUSA14836", "UP2611-CUSA14836_00-CATHERINEFBUS009", "1.00", "CUSA14836-1.00",
     "715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d", {}, kDataFiles, "CUSA14836 1.00 USA", "USA",
     kUsaLayers, kWesternCode, kWesternAssets, kWesternTrophies},
    {"CUSA15036", "EP0177-CUSA15036_00-CATHERINEFBEU009", "1.00", "CUSA15036-1.00",
     "c60bf0f29d5000f385c4cc53c43173c1d80d496e1794bd6b7e2b3f668a328942", {}, kDataFiles, "CUSA15036 1.00 EU", "Europe",
     kEuropeLayers, kWesternCode, kWesternAssets, kWesternTrophies},
    {"CUSA15036", "EP0177-CUSA15036_00-CATHERINEFBEU009", "1.01", "CUSA15036-1.01",
     "77082df94e4ee69650a7d456c41fb26307f1d76927698158c8e8bc01de99bef0", kBackportFiles, kDataFiles,
     "CUSA15036 1.01 EU (SDK 5.05 backport)", "Europe", kEuropeBackportLayers, kWesternCode, kWesternAssets,
     kWesternTrophies, true},
};

bool SameLayer(const PackageLayer& a, const PackageLayer& b) {
    return std::string_view(a.app_ver) == b.app_ver && std::string_view(a.sfo_version) == b.sfo_version &&
           a.update == b.update;
}

} // namespace

std::span<const GameBuild> SupportedBuilds() {
    return kGameBuilds;
}

const PackageLayer& FinishedLayer(const GameBuild& build) {
    return build.layers.back();
}

std::string BuildMetadataText(const GameBuild& build) {
    const PackageLayer& finished = FinishedLayer(build);
    return "APP_VER " + DisplayVersion(finished.app_ver) + " \xC2\xB7 VERSION " + DisplayVersion(finished.sfo_version);
}

const GameBuild* BaseBuildOf(const GameBuild& build, std::span<const GameBuild> builds) {
    if (build.layers.size() < 2) {
        return nullptr;
    }
    for (const GameBuild& candidate : builds) {
        if (std::string_view(candidate.title_id) == build.title_id && candidate.layers.size() == 1 &&
            SameLayer(candidate.layers.front(), build.layers.front())) {
            return &candidate;
        }
    }
    return nullptr;
}

const char* ExecutableFamily(const GameBuild& build) {
    return build.executable_family ? build.executable_family : build.folder;
}

bool HasBuiltinAddons(const GameBuild& build) {
    return build.asset_family && std::string_view(build.asset_family) == kWesternAssets;
}

const GameBuild* UpdateBuildOf(const GameBuild& build, std::span<const GameBuild> builds) {
    const GameBuild* found = nullptr;
    for (const GameBuild& candidate : builds) {
        if (candidate.backport || std::string_view(candidate.title_id) != build.title_id ||
            candidate.layers.size() <= build.layers.size()) {
            continue;
        }
        if (!std::equal(build.layers.begin(), build.layers.end(), candidate.layers.begin(), SameLayer)) {
            continue;
        }
        if (!found || candidate.layers.size() > found->layers.size()) {
            found = &candidate;
        }
    }
    return found;
}

std::string SupportedBuildsText() {
    const std::span<const GameBuild> builds = SupportedBuilds();
    std::string text;
    for (size_t i = 0; i < builds.size(); ++i) {
        if (i > 0) {
            text += i + 1 == builds.size() ? " and " : ", ";
        }
        text += builds[i].label;
    }
    return text;
}

} // namespace cfb
