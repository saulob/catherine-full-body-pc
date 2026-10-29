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

constexpr const char* kUsaDataFiles[] = {"data/Base.cpk",   "data/Model.cpk",  "data/Patch.cpk",
                                         "data/Puzzle.cpk", "data/Shader.cpk", "data/keyfree.cpk"};

constexpr GameBuild kGameBuilds[] = {
    {
        "CUSA14836",
        "UP2611-CUSA14836_00-CATHERINEFBUS009",
        "1.00",
        "CUSA14836-1.00",
        "715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d",
        {},
        kUsaDataFiles,
        "CUSA14836 1.00 USA",
        "USA",
        kUsaLayers,
    },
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

const GameBuild* UpdateBuildOf(const GameBuild& build, std::span<const GameBuild> builds) {
    const GameBuild* found = nullptr;
    for (const GameBuild& candidate : builds) {
        if (std::string_view(candidate.title_id) != build.title_id || candidate.layers.size() <= build.layers.size()) {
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
