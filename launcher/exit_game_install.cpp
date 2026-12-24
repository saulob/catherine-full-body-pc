#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <exception>
#include <memory>
#include <vector>

#include "cfb_launcher.h"
#include "exit_game_art.h"
extern "C" {
#include "runtime.h"
}
#include "utf8.h"

namespace {
// The overlay stays registered, and its data borrowed, for the life of the process.
std::unique_ptr<cfb::prompts::Installation> installed;
} // namespace

extern "C" int cfb_exit_game_art_install(const char* settings_file, const char* app0, int label) {
    using namespace cfb;
    if (!app0 || !*app0) {
        std::puts("Exit Game: label art unavailable (no game folder)");
        return 0;
    }
    const bool pt_br = settings_file && *settings_file && cfb_text_language_is_pt_br(settings_file) != 0;
    const int system_language = settings_file && *settings_file ? cfb_text_language(settings_file) : 1;
    const char language = pt_br ? 'P' : prompts::LanguageLetter(system_language);
    const char* name = language == 'P' ? "Portuguese (Brazil)" : language == 'F' ? "French" : language == 'I' ? "Italian" : language == 'G' ? "German" : language == 'S' ? "Spanish" : "English";
    const auto start = std::chrono::steady_clock::now();
    if (!label && language != 'P') return 0;
    const bool with_no_clothes = label && cfb_no_clothes_setting(settings_file) != 0 && !runtime_online_active();
    std::string error;
    bool no_clothes_installed = false;
    std::vector<std::string> applied;
    std::optional<prompts::Installation> installation;
    try {
        installation = exit_game::BuildInstallation(PathFromUtf8(app0), language, &error, with_no_clothes,
                                                    &no_clothes_installed, label != 0, &applied);
    } catch (const std::exception& thrown) {
        error = thrown.what();
    }
    if (!installation) {
        std::printf("%s unavailable (%s)\n", label ? "Exit Game: label art" : "Localization: Model.cpk artwork",
                    error.c_str());
        return 0;
    }
    const bool labelled = std::find(applied.begin(), applied.end(), exit_game::kLabelModule) != applied.end();
    const size_t before = runtime_file_overlay_count();
    std::vector<RuntimeFilePatch> table;
    for (const prompts::ArchiveResult& archive : installation->archives) {
        table.clear();
        for (const prompts::FilePatch& patch : archive.overlay.patches) {
            table.push_back({patch.offset, patch.data.size(), patch.data.data(),
                             patch.label.empty() ? nullptr : patch.label.c_str()});
        }
        if (runtime_file_overlay(archive.guest.c_str(), archive.overlay.length, table.data(), table.size()) != 0) {
            runtime_file_overlay_truncate(before);
            std::printf("Model.cpk overlay: %s could not be overlaid\n", archive.guest.c_str());
            return 0;
        }
    }
    installed = std::make_unique<prompts::Installation>(std::move(*installation));
    if (labelled) {
        std::printf("Exit Game: label art composed from the %s menu atlas and set in the %s title scene model "
                    "(%" PRIu64 " KiB, %" PRIu64 " ms)\n",
                    name, name, installed->bytes / 1024,
                    uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()));
    }
    if (with_no_clothes && no_clothes_installed)
        std::puts("No Clothes: character models overlaid in data/Model.cpk");
    const size_t portuguese = applied.size() - (labelled ? 1 : 0);
    if (language == 'P' && portuguese)
        std::printf("Localization: pt-BR artwork installed in data/Model.cpk (%zu modules)\n", portuguese);
    return labelled ? 1 : 0;
}
