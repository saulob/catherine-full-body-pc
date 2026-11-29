#include <SDL3/SDL.h>

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "cfb_launcher.h"
#include "cfb_pad_bindings.h"
#include "controller_prompts.h"
#include "settings.h"
extern "C" {
#include "runtime.h"
}
#include "utf8.h"

namespace cfb {
namespace {

PadFamily DetectPad() {
    if (!SDL_WasInit(SDL_INIT_GAMEPAD) && !SDL_InitSubSystem(SDL_INIT_GAMEPAD)) return PadFamily::kNone;
    SDL_UpdateGamepads();
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    PadFamily family = PadFamily::kNone;
    if (ids && count > 0) {
        family = PadFamilyOfType(SDL_GetGamepadTypeForID(ids[0]));
        const char* name = SDL_GetGamepadNameForID(ids[0]);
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

} // namespace
} // namespace cfb

namespace {
bool g_xbox_prompts = false;
} // namespace

extern "C" int cfb_controller_prompts_xbox(void) { return g_xbox_prompts ? 1 : 0; }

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
    const PadFamily detected = requested == PromptStyle::kAutomatic ? DetectPad() : PadFamily::kNone;
    const bool xbox = UsesXboxPrompts(requested, detected);
    g_xbox_prompts = xbox;
    std::printf("Controller prompts: effective %s%s\n", xbox ? "Xbox" : "PlayStation",
                requested == PromptStyle::kAutomatic ? " (kept for this session; a controller change applies at the next start)" : "");
    if (!xbox) return 0;
    if (settings_file && *settings_file && CustomBindings(settings_file)) {
        std::puts("Controller prompts: custom controller bindings are set; the prompts show the default Xbox layout");
    }
    const auto fallback = [](const std::string& why) {
        std::printf("Controller prompts: fallback to the original PlayStation prompts: %s\n", why.c_str());
        return 0;
    };
    if (!app0 || !*app0 || !build_label) return fallback("not the supported game build");
    std::printf("Controller prompts: supported build %s\n", build_label);
    std::string error;
    const std::optional<prompts::Pack> pack = prompts::ParsePack(prompts::EmbeddedXboxPack(), &error);
    if (!pack) return fallback(error);
    const uint64_t start = SDL_GetTicks();
    const int system_language = settings_file && *settings_file ? cfb_text_language(settings_file) : 1;
    const char language = prompts::LanguageLetter(system_language);
    // DEBUG_SAULO: the text language whose copies of the menus and messages get the Xbox prompts.
    std::printf("DEBUG_SAULO Controller prompts: text language %d (%s copies)\n", system_language,
                language ? std::string(1, language).c_str() : "English");
    std::optional<prompts::Installation> installation =
        prompts::BuildInstallation(*pack, PathFromUtf8(app0), language, &error);
    if (!installation) return fallback(error);
    std::printf("Controller prompts: validated %zu replacement resources in %zu archives (%" PRIu64 " KiB, %" PRIu64 " ms)\n",
                installation->entries, installation->archives.size(), installation->bytes / 1024, SDL_GetTicks() - start);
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
            return fallback(archive.guest + " could not be overlaid");
        }
        // DEBUG_SAULO: the archives the Xbox set replaced entries of.
        std::printf("DEBUG_SAULO Controller prompts: %s overlaid, %zu patches, %" PRIu64 " bytes\n", archive.guest.c_str(),
                    archive.overlay.patches.size(), archive.overlay.length);
    }
    installed = std::make_unique<prompts::Installation>(std::move(*installation));
    std::puts("Controller prompts: Xbox prompts installed");
    return 1;
}
