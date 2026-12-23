// The launcher's view of user\cfb.ini, the file the video core reads at start.
// The video core reads it the same way (gpu/shim/cfb_settings.cpp); booleans are written as 1/0.
#pragma once

#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>

#include "trg/settings.h"

namespace cfb {

inline constexpr char kShowLauncherKey[] = "show_launcher";
inline constexpr char kDisplayModeKey[] = "display_mode";
inline constexpr char kWindowWidthKey[] = "window_width";
inline constexpr char kWindowHeightKey[] = "window_height";
inline constexpr char kMonitorKey[] = "monitor";
inline constexpr char kVSyncKey[] = "vsync";
inline constexpr char kGraphicsCardKey[] = "graphics_card";
// The video core's presentation and post-processing, read once at game start; all off by default.
inline constexpr char kPresentationKey[] = "presentation";
inline constexpr char kUpscaleKey[] = "fsr1";
inline constexpr char kSharpenKey[] = "rcas";
inline constexpr char kSharpenStrengthKey[] = "rcas_strength";
inline constexpr char kAntiAliasingKey[] = "smaa";
inline constexpr char kAnisotropyKey[] = "anisotropy";
// A cfb::frame_rate choice (src/cfb_frame_rate.h), read when the game starts. 30 FPS (Original) by default.
inline constexpr char kFrameRateKey[] = "frame_rate";
inline constexpr char kFrameCounterKey[] = "show_fps";
inline constexpr char kFpsInTitleKey[] = "show_fps_title";
inline constexpr char kResolutionInTitleKey[] = "show_resolution_title";
// The button art the game shows (launcher/controller_prompts.h), read when the game starts. Automatic by default.
inline constexpr char kControllerPromptsKey[] = "controller_prompts";
// Trades Cross with Circle and Square with Triangle on every gamepad (src/cfb_pad_face.h), read when the game starts. Off
// by default.
inline constexpr char kNintendoControlsKey[] = "nintendo_controls";
// Which player the keyboard plays: 1, 2 or disabled (src/cfb_keyboard_player.h), read when the game starts. 1 by default.
inline constexpr char kKeyboardPlayerKey[] = "keyboard_player";
// The player each controller model plays, "<model key>:player1" entries joined by commas (src/cfb_pad_assign.h); models that
// are not listed are Auto. Read when the game starts.
inline constexpr char kControllerAssignmentsKey[] = "controller_assignments";
// Windows: Play starts the game as a process of its own (launcher/game_process.h). Off by default.
inline constexpr char kAllowOverlayProgramsKey[] = "allow_overlay_programs";
// A cfb_resolutions key (src/render_resolution.h), read when the game starts. Native by default.
inline constexpr char kRenderResolutionKey[] = "render_resolution";
inline constexpr char kNativeResolution[] = "native";
// Skips the start-up logos and the opening movie (src/skip_intro.h), read when the game starts. Off by default.
inline constexpr char kSkipIntroKey[] = "skip_intro";
// Leaves out the black bars of real-time cutscenes (src/cutscene_borders.h), read when the game starts. Off by default.
inline constexpr char kRemoveCutsceneBordersKey[] = "remove_cutscene_borders";
// Lists the add-ons whose content the game's archives hold (src/runtime_content.c), read when the game starts. Off by
// default.
inline constexpr char kEnableDlcContentKey[] = "enable_dlc_content";
// The in-game notice of a trophy just earned, drawn by the video core. On by default.
inline constexpr char kTrophyNotificationsKey[] = "trophy_notifications";
// Hides the clothes of the main characters and shows their bodies (src/no_clothes.h, launcher/no_clothes_models.h).
// Off by default, and off during Online Play.
inline constexpr char kNoClothesKey[] = "no_clothes";
// The game's menus and subtitles: the PS4 system language the game reads at start. English by default.
inline constexpr char kTextLanguageKey[] = "text_language";
inline constexpr char kDefaultTextLanguage[] = "english";
inline constexpr char kPortugueseBrazilKey[] = "pt-BR";

struct TextLanguage {
    std::string_view key;
    std::string_view label;
    int system_language;  // SCE_SYSTEM_PARAM_LANG_*
};

// The text sets installed with the supported USA build (event_F/G/I/S and the F_/G_/I_/S_ menu files of its CPKs),
// plus Portuguese (Brazil), which uses English as its internal native base and overlays pt-BR resources at runtime.
inline constexpr TextLanguage kTextLanguages[] = {
    {"english", "English", 1}, {"pt-BR", "Português (Brasil)", 1}, {"french", "French", 2},
    {"italian", "Italian", 5}, {"german", "German", 4},           {"spanish", "Spanish", 3},
};

// The system language for a saved text_language; English for a missing or unknown one.
int SystemLanguageOf(std::string_view text_language);
bool IsPortugueseBrazil(std::string_view text_language);
inline constexpr int kDefaultSharpenStrength = 75;
// Keeps the run log of normal sessions; crash logs are kept whatever it says.
inline constexpr char kDetailedLoggingKey[] = "detailed_logging";
inline constexpr char kLauncherXKey[] = "launcher_x";
inline constexpr char kLauncherYKey[] = "launcher_y";
inline constexpr char kLauncherWidthKey[] = "launcher_width";
inline constexpr char kLauncherHeightKey[] = "launcher_height";
inline constexpr char kLauncherMaximizedKey[] = "launcher_maximized";
inline constexpr char kLauncherFullscreenKey[] = "launcher_fullscreen";

inline constexpr int kDefaultWindowWidth = 1920;
inline constexpr int kDefaultWindowHeight = 1080;

using Values = std::map<std::string, std::string, std::less<>>;

struct ManagedSetting {
    std::string_view key;
    std::string_view default_value;
};

// Every setting the launcher stores, with the value the game uses when the file does not set it.
std::span<const ManagedSetting> ManagedSettings();

// The launcher window's own placement, kept apart from the game's window settings and from Reset.
bool IsLauncherPlacementSetting(std::string_view key);

// False for a value the game would not accept for the key (it uses the default then, and so does the launcher).
bool IsValidSetting(std::string_view key, std::string_view value);

// Pending launcher edits over the saved values. Nothing is written until Save() or SaveNow(); lines of the file
// the launcher does not manage (comments and settings the runtime adds) are kept as they are.
class LauncherSettings final : public trg::SettingsStore {
public:
    explicit LauncherSettings(std::filesystem::path file);

    std::string Get(std::string_view key, std::string_view def = {}) const override;
    void Set(std::string_view key, std::string value) override;
    bool Save() override;
    void ResetToDefaults() override;

    // Writes some settings now and leaves the other pending edits pending.
    bool SaveNow(const Values& values);

    const std::filesystem::path& file() const { return file_; }

private:
    bool WriteFile(const Values& changes);

    std::filesystem::path file_;
    Values saved_;
    Values pending_;
};

// The launcher opens when the game files are not ready, or when the setting is On or Shift is held, unless it was
// skipped once. A game that is not ready always shows it: it is where the files are installed.
bool LauncherWanted(bool game_ready, bool show_setting, bool shift_held, bool skip_once);

} // namespace cfb
