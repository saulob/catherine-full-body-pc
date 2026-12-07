// The update configuration of cfb-updater-ui (tools\test.ps1 -UpdaterUI): the release's own, except that everything
// comes from this PC and from that command's CFB_UPDATE_TEST variables, and only the folder it prepares is updated.
// Never linked into a release.

#define MakeUpdateConfig MakeReleaseUpdateConfig
#include "../launcher/update_config.cpp"
#undef MakeUpdateConfig

#include <cstdlib>
#include <optional>

#include "support/loopback_url.h"

namespace cfb {
namespace {

std::optional<std::string> TestVariable(const char* name) {
    const char* mode = std::getenv("CFB_UPDATE_TEST");
    const char* value = std::getenv(name);
    if (!mode || std::string_view(mode) != "1" || !value || !*value) return std::nullopt;
    return std::string(value);
}

} // namespace

trg::update::UpdateConfig MakeUpdateConfig(const std::filesystem::path& install_dir) {
    trg::update::UpdateConfig config = MakeReleaseUpdateConfig(install_dir);
    if (const auto version = TestVariable("CFB_UPDATE_TEST_CURRENT_VERSION")) {
        config.current_version = *version;
        std::printf("Updater test mode: reporting version %s\n", config.current_version.c_str());
    }
    if (const auto json = TestVariable("CFB_UPDATE_TEST_RELEASE_JSON")) {
        config.release_json_override = trg::update::PathFromUtf8(*json);
    }
    if (const auto hash = TestVariable("CFB_UPDATE_TEST_ASSET_SHA256")) config.sha256_override = *hash;
    config.url_filter = [](const std::string& url) { return IsLoopbackUrl(url); };
    std::error_code ec;
    if (!std::filesystem::is_regular_file(install_dir / "updater-ui-test.txt", ec)) {
        config.install_supported = false;
        config.install_unsupported_reason = "This test launcher updates only the folder prepared by its test command.";
    }
    return config;
}

} // namespace cfb
