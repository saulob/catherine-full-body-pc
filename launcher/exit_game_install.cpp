#include <chrono>
#include <cinttypes>
#include <cstdio>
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

extern "C" int cfb_exit_game_art_install(const char* settings_file, const char* app0) {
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
    const bool with_no_clothes = cfb_no_clothes_setting(settings_file) != 0 && !runtime_online_active();
    std::string error;
    bool no_clothes_installed = false;
    std::optional<prompts::Installation> installation =
        exit_game::BuildInstallation(PathFromUtf8(app0), language, &error, with_no_clothes, &no_clothes_installed);
    if (!installation) {
        std::printf("Exit Game: label art unavailable (%s)\n", error.c_str());
        return 0;
    }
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
            std::printf("Exit Game: label art unavailable (%s could not be overlaid)\n", archive.guest.c_str());
            return 0;
        }
    }
    installed = std::make_unique<prompts::Installation>(std::move(*installation));
    std::printf("Exit Game: label art composed from the %s menu atlas and set in the %s title scene model "
                "(%" PRIu64 " KiB, %" PRIu64 " ms)\n",
                name, name, installed->bytes / 1024,
                uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()));
    if (with_no_clothes && no_clothes_installed)
        std::puts("No Clothes: character models overlaid in data/Model.cpk");
    if (language == 'P')
        std::printf("Localization: pt-BR artwork installed in data/Model.cpk: %zu models (field/bg/f091_001.GMD titlemenu.dds, "
                    "field/obj/m091_008.GMD pressanybutton.dds)\n",
                    installed->entries);
    return 1;
}
