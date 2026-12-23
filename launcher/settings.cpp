#include "settings.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <deque>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <system_error>
#include <utility>
#include <vector>

#include "cfb_frame_rate.h"
#include "cfb_keyboard_player.h"
#include "cfb_keys.h"
#include "cfb_pad_assign.h"
#include "cfb_pad_bindings.h"
#include "cfb_launcher.h"
#include "online_settings.h"
#include "render_resolution.h"
#include "utf8.h"

namespace cfb {
namespace {

constexpr ManagedSetting kBaseSettings[] = {
    {kShowLauncherKey, "1"},
    {kDisplayModeKey, "windowed"},
    {kWindowWidthKey, "1920"},
    {kWindowHeightKey, "1080"},
    {kMonitorKey, "1"},
    {kVSyncKey, "1"},
    {kGraphicsCardKey, ""},
    {kPresentationKey, "letterbox"},
    {kUpscaleKey, "0"},
    {kSharpenKey, "0"},
    {kSharpenStrengthKey, "75"},
    {kAntiAliasingKey, "0"},
    {kAnisotropyKey, "0"},
    {kFrameRateKey, frame_rate::kDefault.id},
    {kFrameCounterKey, "0"},
    {kFpsInTitleKey, "0"},
    {kResolutionInTitleKey, "0"},
    {kControllerPromptsKey, "auto"},
    {kNintendoControlsKey, "0"},
    {kKeyboardPlayerKey, "1"},
    {kControllerAssignmentsKey, ""},
    {kAllowOverlayProgramsKey, "0"},
    {kRenderResolutionKey, kNativeResolution},
    {kSkipIntroKey, "0"},
    {kRemoveCutsceneBordersKey, "0"},
    {kEnableDlcContentKey, "0"},
    {kTrophyNotificationsKey, "1"},
    {kNoClothesKey, "0"},
    {kTextLanguageKey, kDefaultTextLanguage},
    {kDetailedLoggingKey, "1"},
    {kLauncherXKey, ""},
    {kLauncherYKey, ""},
    {kLauncherWidthKey, ""},
    {kLauncherHeightKey, ""},
    {kLauncherMaximizedKey, "0"},
    {kLauncherFullscreenKey, "0"},
    {kOnlineEnabledKey, "0"},
    {kLobbyVisibleKey, "0"},
    {kOnlineNameKey, net::kDefaultOnlineName},
    {kOnlineUdpPortKey, "0"},
    {kOnlineStunKey, net::kDefaultStunServers},
    {kConnectionTestPortKey, "0"},
    {kConnectionTestResultKey, ""},
};

// Settings the launcher no longer has: nothing reads them, and the next save leaves them out of the file.
constexpr std::string_view kRemovedKeys[] = {"controller_rumble", "online_match_code"};

bool IsRemovedSettingLine(std::string_view line) {
    const size_t start = line.find_first_not_of(" \t");
    if (start == std::string_view::npos) return false;
    const size_t equals = line.find('=', start);
    if (equals == std::string_view::npos) return false;
    std::string_view key = line.substr(start, equals - start);
    key = key.substr(0, key.find_last_not_of(" \t") + 1);
    return std::find(std::begin(kRemovedKeys), std::end(kRemovedKeys), key) != std::end(kRemovedKeys);
}

// The file without the lines of removed settings, replaced whole and only when it held one.
bool DropRemovedSettings(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return true;
    std::string text((std::istreambuf_iterator<char>(in)), {}), kept;
    in.close();
    bool dropped = false;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string_view line(text.data() + at, end - at);
        if (IsRemovedSettingLine(line)) {
            dropped = true;
        } else {
            kept.append(line);
            if (end < text.size()) kept.push_back('\n');
        }
        at = end + 1;
    }
    if (!dropped) return true;
    std::filesystem::path temp = file;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!(out << kept) || !out.flush()) return false;
    }
    std::error_code ec;
    std::filesystem::rename(temp, file, ec);
    return !ec;
}

constexpr std::string_view kPlacementKeys[] = {kLauncherXKey,         kLauncherYKey,         kLauncherWidthKey,
                                                kLauncherHeightKey,    kLauncherMaximizedKey, kLauncherFullscreenKey};

constexpr char kFileHeader[] =
    "# Catherine: Full Body user settings (the launcher and the game write this file).\n"
    "# Remove a line to use the default.\n";

} // namespace

std::span<const ManagedSetting> ManagedSettings() {
    static const std::vector<ManagedSetting> settings = [] {
        static std::deque<std::string> default_names;
        std::vector<ManagedSetting> all(std::begin(kBaseSettings), std::end(kBaseSettings));
        for (const CfbKeyInfo& action : cfb_key_actions) {
            char name[32];
            default_names.emplace_back(cfb_key_name(action.default_scancode, name, sizeof(name)));
            all.push_back({action.ini_key, default_names.back()});
        }
        for (const CfbPadInfo& action : cfb_pad_actions) {
            all.push_back({action.ini_key, cfb_pad_source_name(action.default_source)});
        }
        return all;
    }();
    return settings;
}

bool IsValidSetting(std::string_view key, std::string_view value) {
    const auto one_of = [&](std::initializer_list<std::string_view> values) {
        return std::find(values.begin(), values.end(), value) != values.end();
    };
    if (std::any_of(std::begin(cfb_key_actions), std::end(cfb_key_actions),
                    [&](const CfbKeyInfo& action) { return key == action.ini_key; })) {
        return cfb_key_from_name(std::string(value).c_str()) != 0;
    }
    if (std::any_of(std::begin(cfb_pad_actions), std::end(cfb_pad_actions),
                    [&](const CfbPadInfo& action) { return key == action.ini_key; })) {
        CfbPadBindings bindings;
        return cfb_pad_bindings_apply(&bindings, std::string(key).c_str(), std::string(value).c_str()) != 0;
    }
    if (key == kDisplayModeKey) {
        return one_of({"windowed", "borderless"});
    }
    if (key == kPresentationKey) {
        return one_of({"letterbox", "stretch"});
    }
    if (key == kTextLanguageKey) {
        return std::any_of(std::begin(kTextLanguages), std::end(kTextLanguages),
                           [&](const TextLanguage& language) { return language.key == value; });
    }
    if (key == kControllerPromptsKey) {
        return one_of({"auto", "xbox", "playstation"});
    }
    if (key == kKeyboardPlayerKey) {
        return cfb_keyboard_player_from_name(std::string(value).c_str()) >= 0;
    }
    if (key == kControllerAssignmentsKey) {
        // The game's contract (cfb_pad_assign_load): unusable entries are skipped, the usable ones still apply.
        CfbPadRequests parsed;
        cfb_pad_assign_parse(std::string(value).c_str(), &parsed);
        return true;
    }
    if (key == kAnisotropyKey) {
        return one_of({"0", "2", "4", "8", "16"});
    }
    if (key == kRenderResolutionKey) {
        return cfb_resolution_find(std::string(value).c_str()) >= 0;
    }
    if (key == kFrameRateKey) {
        return frame_rate::Find(value) != nullptr;
    }
    if (IsOnlineSetting(key)) {
        return IsValidOnlineSetting(key, value);
    }
    if (key == kSharpenStrengthKey) {
        int strength = -1;
        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), strength);
        return error == std::errc() && end == value.data() + value.size() && strength >= 0 && strength <= 100;
    }
    if (key == kUpscaleKey || key == kSharpenKey || key == kAntiAliasingKey || key == kFrameCounterKey ||
        key == kFpsInTitleKey || key == kResolutionInTitleKey ||
        key == kVSyncKey || key == kShowLauncherKey || key == kDetailedLoggingKey || key == kAllowOverlayProgramsKey ||
        key == kSkipIntroKey || key == kEnableDlcContentKey || key == kTrophyNotificationsKey ||
        key == kNintendoControlsKey || key == kNoClothesKey || key == kRemoveCutsceneBordersKey) {
        // The video core's CfbSettings::ParseBool vocabulary, so both sides agree on every value.
        return one_of({"1", "on", "yes", "true", "0", "off", "no", "false"});
    }
    return true;
}

bool IsLauncherPlacementSetting(std::string_view key) {
    for (const std::string_view placement_key : kPlacementKeys) {
        if (placement_key == key) {
            return true;
        }
    }
    return false;
}

LauncherSettings::LauncherSettings(std::filesystem::path file) : file_(std::move(file)) {
    true_value = "1";
    false_value = "0";
    const trg::TextFileSettings stored(Utf8(file_));
    for (const ManagedSetting& setting : ManagedSettings()) {
        if (stored.Has(setting.key)) {
            saved_[std::string(setting.key)] = stored.Get(setting.key);
        }
    }
    pending_ = saved_;
}

std::string LauncherSettings::Get(std::string_view key, std::string_view def) const {
    const auto it = pending_.find(key);
    if (it == pending_.end() || it->second.empty() || !IsValidSetting(key, it->second)) {
        return std::string(def);
    }
    return it->second;
}

void LauncherSettings::Set(std::string_view key, std::string value) {
    pending_[std::string(key)] = std::move(value);
}

bool LauncherSettings::Save() {
    Values changes;
    for (const auto& [key, value] : pending_) {
        const auto saved = saved_.find(key);
        if (saved == saved_.end() || saved->second != value) {
            changes.emplace(key, value);
        }
    }
    if (changes.empty()) {
        return true;
    }
    if (!WriteFile(changes)) {
        return false;
    }
    for (const auto& [key, value] : changes) {
        saved_[key] = value;
    }
    return true;
}

bool LauncherSettings::SaveNow(const Values& values) {
    if (!WriteFile(values)) {
        return false;
    }
    for (const auto& [key, value] : values) {
        saved_[key] = value;
        pending_[key] = value;
    }
    return true;
}

void LauncherSettings::ResetToDefaults() {
    for (const ManagedSetting& setting : ManagedSettings()) {
        if (!IsLauncherPlacementSetting(setting.key) && !IsOnlineSetting(setting.key)) {
            pending_[std::string(setting.key)] = std::string(setting.default_value);
        }
    }
}

bool LauncherSettings::WriteFile(const Values& changes) {
    std::error_code ec;
    std::filesystem::create_directories(file_.parent_path(), ec);
    if (!std::filesystem::exists(file_, ec)) {
        std::ofstream(file_) << kFileHeader;
    } else if (!DropRemovedSettings(file_)) {
        return false;
    }
    trg::TextFileSettings file(Utf8(file_));
    for (const auto& [key, value] : changes) {
        file.Set(key, value);
    }
    return file.Save();
}

int SystemLanguageOf(std::string_view text_language) {
    for (const TextLanguage& language : kTextLanguages) {
        if (language.key == text_language) return language.system_language;
    }
    return kTextLanguages[0].system_language;
}

bool IsPortugueseBrazil(std::string_view text_language) {
    return text_language == kPortugueseBrazilKey;
}

bool LauncherWanted(bool game_ready, bool show_setting, bool shift_held, bool skip_once) {
    if (!game_ready) {
        return true;
    }
    return !skip_once && (shift_held || show_setting);
}

} // namespace cfb

extern "C" int cfb_detailed_logging(const char* settings_file) {
    using namespace cfb;
    if (!settings_file || !*settings_file) {
        return 1;
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return settings.GetBool(kDetailedLoggingKey, true) ? 1 : 0;
}

extern "C" int cfb_text_language(const char* settings_file) {
    using namespace cfb;
    if (!settings_file || !*settings_file) {
        return SystemLanguageOf(kDefaultTextLanguage);
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return SystemLanguageOf(settings.Get(kTextLanguageKey, kDefaultTextLanguage));
}

extern "C" int cfb_text_language_is_pt_br(const char* settings_file) {
    using namespace cfb;
    if (!settings_file || !*settings_file) {
        return 0;
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return IsPortugueseBrazil(settings.Get(kTextLanguageKey, kDefaultTextLanguage)) ? 1 : 0;
}

extern "C" int cfb_render_resolution(const char* settings_file) {
    using namespace cfb;
    if (!settings_file || !*settings_file) {
        return 0;
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return cfb_resolution_index(settings.Get(kRenderResolutionKey, kNativeResolution).c_str());
}

extern "C" const char* cfb_frame_rate_label(const char* settings_file) {
    using namespace cfb;
    if (!settings_file || !*settings_file) {
        return frame_rate::kDefault.label;
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return frame_rate::Parse(settings.Get(kFrameRateKey, frame_rate::kDefault.id)).label;
}

extern "C" int cfb_frame_rate_engine_hz(const char* settings_file) {
    using namespace cfb;
    if (!settings_file || !*settings_file) {
        return frame_rate::EngineHz(frame_rate::kDefault);
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return frame_rate::EngineHz(frame_rate::Parse(settings.Get(kFrameRateKey, frame_rate::kDefault.id)));
}

extern "C" int cfb_frame_rate_requested(const char* settings_file) {
    using namespace cfb;
    if (!settings_file || !*settings_file) return frame_rate::kDefault.fps;
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return frame_rate::Parse(settings.Get(kFrameRateKey, frame_rate::kDefault.id)).fps;
}

extern "C" int cfb_no_clothes_setting(const char* settings_file) {
    using namespace cfb;
    if (!settings_file || !*settings_file) {
        return 0;
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return settings.GetBool(kNoClothesKey, false) ? 1 : 0;
}

extern "C" int cfb_skip_intro(const char* settings_file) {
    using namespace cfb;
    if (!settings_file || !*settings_file) {
        return 0;
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return settings.GetBool(kSkipIntroKey, false) ? 1 : 0;
}

extern "C" int cfb_remove_cutscene_borders(const char* settings_file) {
    using namespace cfb;
    if (!settings_file || !*settings_file) {
        return 0;
    }
    const LauncherSettings settings(PathFromUtf8(settings_file));
    return settings.GetBool(kRemoveCutsceneBordersKey, false) ? 1 : 0;
}
