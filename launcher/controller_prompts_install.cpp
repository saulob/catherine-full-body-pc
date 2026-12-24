#include <SDL3/SDL.h>

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <vector>

#include "cfb_keys.h"
#include "cfb_launcher.h"
#include "cfb_online_view.h"
#include "cfb_pad_assign.h"
#include "cfb_pad_bindings.h"
#include "cfb_sdl_compat.h"
#include "controller_prompts.h"
#include "game_translation.h"
#include "no_clothes_models.h"
#include "overlay_modules.h"
#include "settings.h"
extern "C" {
#include "runtime.h"
}
#include "utf8.h"

namespace cfb {
namespace {

// The prompts follow the controller that plays Player 1: assigned to it, else the first one Auto leaves free.
int PlayerOneIndex(const SDL_JoystickID* ids, int count, const char* settings_file) {
    CfbPadRequests saved;
    cfb_pad_assign_load(settings_file, &saved);
    int automatic = -1, other = -1;
    for (int i = 0; i < count; ++i) {
        const SDL_GUID guid = SDL_GetGamepadGUIDForID(ids[i]);
        const int request = cfb_pad_assign_lookup(&saved, cfb_pad_assign_key_from_guid(guid.data, sizeof(guid.data)));
        if (request == 1) return i;
        if (request == CFB_PAD_REQUEST_AUTO && automatic < 0) automatic = i;
        if (request > 1 && other < 0) other = i;
    }
    return automatic >= 0 ? automatic : other;
}

PadFamily DetectPad(const char* settings_file) {
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
        cfb_prepare_sdl_gamepad();
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) return PadFamily::kNone;
    }
    SDL_UpdateGamepads();
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    PadFamily family = PadFamily::kNone;
    const int first = ids ? PlayerOneIndex(ids, count, settings_file) : -1;
    if (first >= 0) {
        family = PadFamilyOfType(SDL_GetGamepadTypeForID(ids[first]));
        const char* name = SDL_GetGamepadNameForID(ids[first]);
        std::printf("Controller prompts: detected %s controller (%s)\n", std::string(PadFamilyName(family)).c_str(),
                    name ? name : "unnamed");
    } else {
        std::puts("Controller prompts: detected no controller");
    }
    SDL_free(ids);
    return family;
}

bool CustomBindings(const char* settings_file) {
    CfbPadBindings saved, defaults;
    cfb_pad_bindings_load(settings_file, &saved);
    cfb_pad_bindings_defaults(&defaults);
    return std::memcmp(&saved, &defaults, sizeof(saved)) != 0;
}

// The overlays stay registered, and their data borrowed, for the life of the process.
std::unique_ptr<prompts::Installation> installed;
std::optional<prompts::HudPromptArtwork> hud_artwork;
CfbHudPromptArtwork hud_view;

void LoadHudArtwork(const char* app0, const prompts::Pack* xbox) {
    std::string error;
    hud_artwork = prompts::LoadHudPromptArtwork(PathFromUtf8(app0), xbox, &error);
    if (!hud_artwork) {
        std::printf("Controller prompts: online HUD artwork unavailable (%s)\n", error.c_str());
        return;
    }
    const auto& [button, font] = *hud_artwork;
    hud_view = {button.rgba.data(), int(button.width), int(button.height), font.data(), int(font.size())};
}

} // namespace
} // namespace cfb

namespace {
bool g_xbox_prompts = false;
} // namespace

extern "C" int cfb_controller_prompts_xbox(void) { return g_xbox_prompts ? 1 : 0; }
extern "C" const CfbHudPromptArtwork* cfb_hud_prompt_artwork(void) {
    return cfb::hud_artwork ? &cfb::hud_view : nullptr;
}

extern "C" int cfb_controller_prompts_install(const char* settings_file, const char* app0, const char* build_label) {
    using namespace cfb;
    std::string value = "auto";
    if (settings_file && *settings_file) {
        const LauncherSettings settings(PathFromUtf8(settings_file));
        value = settings.Get(kControllerPromptsKey, "auto");
    }
    const PromptStyle requested = ParsePromptStyle(value);
    std::printf("Controller prompts: requested %s\n",
                requested == PromptStyle::kAutomatic ? "automatic" : std::string(PromptStyleKey(requested)).c_str());
    const PadFamily detected = requested == PromptStyle::kAutomatic ? DetectPad(settings_file) : PadFamily::kNone;
    const bool xbox = UsesXboxPrompts(requested, detected);
    g_xbox_prompts = false;
    hud_artwork.reset();
    std::printf("Controller prompts: Nintendo Controls %s\n",
                settings_file && *settings_file && cfb_nintendo_controls_load(settings_file) ? "on" : "off");
    std::printf("Controller prompts: effective %s%s\n", xbox ? "Xbox" : "PlayStation",
                requested == PromptStyle::kAutomatic ? " (kept for this session; a controller change applies at the next start)" : "");
    const bool pt_br = settings_file && *settings_file && cfb_text_language_is_pt_br(settings_file) != 0;
    const bool no_clothes_requested = settings_file && *settings_file && cfb_no_clothes_setting(settings_file) != 0 &&
                                      runtime_online_active() == 0;
    const bool no_clothes = no_clothes_requested && build_label && *build_label;
    if (xbox && settings_file && *settings_file && CustomBindings(settings_file)) {
        std::puts("Controller prompts: custom controller bindings are set; the prompts show the default Xbox layout");
    }
    const auto fallback = [](const std::string& why) {
        std::printf("Controller prompts: fallback to the original PlayStation prompts: %s\n", why.c_str());
        return 0;
    };
    if (!app0 || !*app0 || !build_label || !*build_label) {
        if (pt_br) std::puts("Localization: pt-BR overlay skipped (not the supported game build)");
        if (no_clothes_requested) std::puts("No Clothes: character models skipped (not the supported game build)");
        return xbox ? fallback("not the supported game build") : 0;
    }
    const auto native = [app0] {
        LoadHudArtwork(app0, nullptr);
        return 0;
    };
    const auto install_failed = [&](const std::string& why) {
        if (xbox) fallback(why);
        return native();
    };
    if (!xbox && !pt_br && !no_clothes) return native();
    const std::filesystem::path app0_path = PathFromUtf8(app0);
    prompts::ExtraEntries no_clothes_extras;
    if (no_clothes) {
        for (const std::string& entry : no_clothes::BaseEntryNames()) {
            no_clothes_extras["data/Base.cpk"].push_back(
                {entry, [app0_path, entry](prompts::Bytes& data, std::string* why) {
                     return no_clothes::ApplyBaseEntry(app0_path, entry, data, why);
                 }});
        }
    }
    std::string error;
    std::optional<prompts::Pack> pack;
    if (xbox) {
        std::printf("Controller prompts: supported build %s\n", build_label);
        pack = prompts::ParsePack(prompts::EmbeddedXboxPack(), &error);
        if (!pack) {
            if (!pt_br && !no_clothes) return install_failed(error);
            fallback(error);
        }
    }
    const uint64_t start = SDL_GetTicks();
    const auto build = [&](bool translated, const prompts::Pack* buttons, bool with_no_clothes,
                           std::string* why) -> std::optional<prompts::Installation> {
        if (translated) {
            const localization::TranslationCatalog catalog = localization::ParseCatalog(localization::EmbeddedPtBrSheets());
            std::optional<localization::TranslationInstallation> pt_install =
                localization::BuildPtBrInstallation(catalog, app0_path, buttons, why, with_no_clothes);
            if (!pt_install) return std::nullopt;
            std::printf("Localization: pt-BR built %zu resources (%zu translated, %zu English fallback, %zu mismatched, %" PRIu64 " KiB, %" PRIu64 " ms)\n",
                        pt_install->translated_entries, pt_install->translated_strings, pt_install->fallback_strings,
                        pt_install->mismatched_strings, pt_install->installation.bytes / 1024, SDL_GetTicks() - start);
            for (const prompts::ArchiveResult& archive : pt_install->installation.archives) {
                size_t resources = 0;
                for (const prompts::FilePatch& patch : archive.overlay.patches) resources += !patch.label.empty();
                std::printf("Localization: pt-BR %s replaces %zu resources (each is logged when the game first reads it)\n",
                            archive.guest.c_str(), resources);
            }
            return std::move(pt_install->installation);
        }
        const prompts::ExtraEntries* extras = with_no_clothes ? &no_clothes_extras : nullptr;
        if (!buttons) {
            const prompts::Pack empty_pack;
            return prompts::BuildInstallation(empty_pack, app0_path, 0, why, extras);
        }
        const int system_language = settings_file && *settings_file ? cfb_text_language(settings_file) : 1;
        std::optional<prompts::Installation> built = prompts::BuildInstallation(
            *buttons, app0_path, pt_br ? 0 : prompts::LanguageLetter(system_language), why, extras);
        if (built)
            std::printf("Controller prompts: validated %zu replacement resources in %zu archives (%" PRIu64 " KiB, %" PRIu64 " ms)\n",
                        built->entries, built->archives.size(), built->bytes / 1024, SDL_GetTicks() - start);
        return built;
    };

    // Most complete first. The translation and the Xbox prompts do not depend on each other, nor on No Clothes.
    struct Features {
        bool translated, xbox, no_clothes;
    };
    std::vector<Features> wanted;
    if (no_clothes) wanted.push_back({pt_br, pack.has_value(), true});
    if (pt_br || pack) wanted.push_back({pt_br, pack.has_value(), false});
    if (pt_br && pack) {
        wanted.push_back({true, false, false});
        wanted.push_back({false, true, false});
    }
    std::vector<prompts::BuildAttempt> attempts;
    for (const Features& set : wanted) {
        std::string name;
        for (const auto& [used, part] : {std::pair{set.translated, "pt-BR"}, std::pair{set.xbox, "Xbox prompts"},
                                         std::pair{set.no_clothes, "No Clothes"}}) {
            if (used) name += (name.empty() ? "" : " + ") + std::string(part);
        }
        attempts.push_back({std::move(name), [&, set](std::string* why) {
                                return build(set.translated, set.xbox ? &*pack : nullptr, set.no_clothes, why);
                            }});
    }
    std::vector<prompts::ModuleFailure> failed;
    std::optional<prompts::Built> built = prompts::FirstBuild(attempts, &failed);
    for (const prompts::ModuleFailure& failure : failed)
        std::printf("Game data overlay: %s unavailable (%s)\n", failure.module.c_str(), failure.error.c_str());
    if (!built) {
        no_clothes::ReleaseCaches();
        return install_failed(failed.empty() ? "nothing to install" : failed.back().error);
    }
    const Features used = wanted[built->attempt];
    if (pt_br && !used.translated) std::puts("Localization: pt-BR unavailable; the text stays English");
    if (!used.xbox && pack) {
        fallback("the Xbox prompts could not be built");
        pack.reset();
    }
    std::optional<prompts::Installation> installation = std::move(built->installation);
    const bool with_no_clothes = used.no_clothes;
    bool puzzle_overlaid = false;
    if (with_no_clothes) {
        prompts::ArchiveResult patch_overlay;
        error.clear();
        try {
            if (no_clothes::BuildPatchOverlay(app0_path, patch_overlay, &error)) {
                installation->archives.push_back(std::move(patch_overlay));
                puzzle_overlaid = true;
            }
        } catch (const std::exception& thrown) {
            error = thrown.what();
        }
        if (!puzzle_overlaid) std::printf("No Clothes: puzzle models unavailable (%s)\n", error.c_str());
    }
    no_clothes::ReleaseCaches();
    const size_t before = runtime_file_overlay_count();
    std::vector<RuntimeFilePatch> table;
    for (const prompts::ArchiveResult& archive : installation->archives) {
        table.clear();
        for (const prompts::FilePatch& patch : archive.overlay.patches) {
            table.push_back({patch.offset, patch.data.size(), patch.data.data(),
                             patch.label.empty() ? nullptr : patch.label.c_str()});
        }
        if (runtime_file_overlay(archive.guest.c_str(), archive.overlay.length, table.data(), table.size()) != 0) {
            // The puzzle models' archive holds nothing else, so only they are lost.
            if (puzzle_overlaid && &archive == &installation->archives.back()) {
                std::printf("No Clothes: puzzle models unavailable (%s could not be overlaid)\n", archive.guest.c_str());
                puzzle_overlaid = false;
                continue;
            }
            runtime_file_overlay_truncate(before);
            return install_failed(archive.guest + " could not be overlaid");
        }
        // The archives the Xbox set replaced entries of.
        if (xbox || pt_br)
            std::printf("Controller prompts: %s overlaid, %zu patches, %" PRIu64 " bytes\n", archive.guest.c_str(),
                        archive.overlay.patches.size(), archive.overlay.length);
    }
    installed = std::make_unique<prompts::Installation>(std::move(*installation));
    g_xbox_prompts = pack.has_value();
    LoadHudArtwork(app0, pack ? &*pack : nullptr);
    if (g_xbox_prompts) std::puts("Controller prompts: Xbox prompts installed");
    if (with_no_clothes)
        std::printf("No Clothes: character select%s models overlaid in data/Base.cpk%s\n", puzzle_overlaid ? " and puzzle" : "",
                    puzzle_overlaid ? " and data/Patch.cpk" : "");
    return 1;
}
