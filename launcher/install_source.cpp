#include "install_source.h"

#include "localization/ui_text.h"

namespace cfb {

const char* InstallSourceLabel(InstallSource source) {
    return Tr(source == InstallSource::kPackage ? "From PKG file..." : "From extracted folder...");
}

const char* InstallSourceTitle(InstallSource source) {
    return source == InstallSource::kFolder ? "Select your Catherine: Full Body extracted game folder"
                                            : "Select your Catherine: Full Body package";
}

std::string ChooseInstallSource(InstallSource source, const SourceChoosers& choosers) {
    const char* title = Tr(InstallSourceTitle(source));
    if (source == InstallSource::kFolder) {
        return choosers.folder ? choosers.folder(title) : std::string();
    }
    return choosers.file ? choosers.file(title, {{Tr("PS4 packages (*.pkg)"), "*.pkg"}}) : std::string();
}

} // namespace cfb
