#include "update_config.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "paths.h"
#include "updater/update_paths.h"
#include "updater/update_platform.h"

namespace cfb {
namespace {

constexpr const char* kReleasesUrl = "https://api.github.com/repos/saulob/catherine-full-body-pc/releases/latest";
constexpr const char* kDownloadUrlPrefix = "https://github.com/saulob/catherine-full-body-pc/releases/download/";
constexpr const char* kReleaseExecutable = "catherine_full_body.exe";

std::vector<std::string> RestartArguments() {
    std::vector<std::string> arguments = trg::update::CurrentProcessArguments();
    arguments.erase(std::remove_if(arguments.begin(), arguments.end(),
                                   [](const std::string& argument) {
                                       return argument == "--launcher" || argument == "--cfb-skip-launcher" ||
                                              argument == "--cfb-game";
                                   }),
                    arguments.end());
    arguments.emplace_back("--launcher");
    return arguments;
}

} // namespace

std::string ReleasePackageName(const std::string& core_version) {
    return "CatherineFullBodyPC-v" + core_version + "-windows-x64";
}

bool IsDevelopmentInstallDir(const std::filesystem::path& install_dir) {
    std::error_code ec;
    return IsBuildTreeExecutableDir(install_dir) || std::filesystem::exists(install_dir / ".git", ec) ||
           std::filesystem::exists(install_dir / "CMakeLists.txt", ec);
}

trg::update::UpdateConfig MakeUpdateConfig(const std::filesystem::path& install_dir) {
    using trg::update::SemanticVersion;
    using trg::update::UpdatePackageKind;

    trg::update::UpdateConfig config;
    config.current_version = CFB_PORT_VERSION;
    config.releases_url = kReleasesUrl;
    config.download_url_prefix = kDownloadUrlPrefix;
    config.user_agent = std::string("CatherineFullBodyPC-Updater/") + CFB_PORT_VERSION;
    config.install_dir = install_dir;
    config.restart_arguments = RestartArguments();

    config.package_kind = UpdatePackageKind::kZip;
    config.asset_name = [](const SemanticVersion& version) { return ReleasePackageName(version.CoreString()) + ".zip"; };
    config.checksum_asset_name = [](const SemanticVersion& version) {
        return ReleasePackageName(version.CoreString()) + ".zip.sha256";
    };
    config.restart_executable = install_dir / kReleaseExecutable;
    config.required_staged_files = {kReleaseExecutable, "trg-updater.exe", "SDL3.dll", "libc++.dll", "libwinpthread-1.dll",
                                    "README.txt", "LICENSE.txt", "assets/launcher/header-art.png",
                                    "assets/launcher/sponsor-heart.png"};
    config.runtime_programs = {kReleaseExecutable, "trg-updater.exe"};
#if defined(_WIN32)
    if (IsDevelopmentInstallDir(install_dir)) {
        config.install_unsupported_reason = "This development build is not updated automatically. Use a release package.";
    } else if (!std::filesystem::exists(install_dir / "trg-updater.exe")) {
        config.install_unsupported_reason =
            "The update helper is missing from this installation. Reinstall this release to enable automatic updates.";
    } else {
        config.install_supported = true;
    }
#else
    config.install_unsupported_reason = "Automatic installation is available in the Windows release.";
#endif

    config.log = [](std::string_view text) { std::printf("Updater: %.*s\n", int(text.size()), text.data()); };
    return config;
}

} // namespace cfb
