#pragma once

#include <filesystem>
#include <string>

#include "updater/update_controller.h"

namespace cfb {

trg::update::UpdateConfig MakeUpdateConfig(const std::filesystem::path& install_dir);

// The release package's name for a version, without the extension: CatherineFullBodyPC-v<version>-windows-x64.
std::string ReleasePackageName(const std::string& core_version);
// The Linux release: CatherineFullBodyPC-v<version>-x86_64.AppImage.
std::string ReleaseAppImageName(const std::string& core_version);

// A repository checkout or its build tree, never a release folder: it is not updated in place.
bool IsDevelopmentInstallDir(const std::filesystem::path& install_dir);

} // namespace cfb
