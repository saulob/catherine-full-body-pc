#include "options.h"

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_keyboard.h>

#include "localization/ui_text.h"
#include "settings.h"

namespace cfb {
namespace {

constexpr char kTimes[] = " \xC3\x97 ";

std::string Dimensions(int width, int height) {
    return std::to_string(width) + kTimes + std::to_string(height);
}

} // namespace

const char* PageName(PageId page) {
    switch (page) {
    case PageId::kPlay: return "Play";
    case PageId::kDisplay: return "Display";
    case PageId::kGraphics: return "Graphics";
    case PageId::kGameplay: return "Gameplay";
    case PageId::kOnline: return "Online";
    case PageId::kControls: return "Controls";
    case PageId::kTrophies: return "Trophies";
    case PageId::kBugReport: return "Bug Report";
    case PageId::kAbout: return "About";
    }
    return "";
}

WindowSize FitGameWindow(WindowSize requested, const Display& display) {
    FitToDisplay(requested.width, requested.height, display);
    return requested;
}

bool WindowSizeFits(WindowSize size, const Display& display) {
    return FitGameWindow(size, display) == size;
}

std::string WindowSizeLabel(WindowSize size) {
    std::string label = Dimensions(size.width, size.height);
    if (size == kGamePictureSize) {
        label += std::string("   ") + Tr("(the game's own size)");
    }
    return label;
}

std::string MonitorLabel(int monitor, const std::vector<Display>& displays) {
    const std::string number = std::to_string(monitor);
    if (monitor < 1 || monitor > static_cast<int>(displays.size())) {
        return TrValue("Display " + number + " (not connected)");
    }
    const Display& display = displays[static_cast<size_t>(monitor - 1)];
    std::string label = TrValue("Display " + number + (display.primary ? " (primary)" : "")) + "   " +
                        Dimensions(display.bounds.w, display.bounds.h);
    if (!display.name.empty() && display.name != "Generic PnP Monitor") {
        label += "   " + display.name;
    }
    return label;
}

std::string KeyDisplayName(int scancode) {
    if (scancode == SDL_SCANCODE_RETURN) {
        return "Enter";
    }
    return cfb_key_bindable(scancode) ? SDL_GetScancodeName(static_cast<SDL_Scancode>(scancode)) : std::string();
}

namespace {

std::string DefaultKeyName(CfbKeyAction action) {
    char name[32];
    return cfb_key_name(cfb_key_actions[action].default_scancode, name, sizeof(name));
}

} // namespace

int SavedKey(const trg::SettingsStore& settings, CfbKeyAction action) {
    const int saved = cfb_key_from_name(settings.Get(cfb_key_actions[action].ini_key).c_str());
    return saved ? saved : cfb_key_actions[action].default_scancode;
}

void SetKey(trg::SettingsStore& settings, CfbKeyAction action, int scancode) {
    char name[32];
    if (cfb_key_name(scancode, name, sizeof(name))[0]) {
        settings.Set(cfb_key_actions[action].ini_key, name);
    }
}

void ResetKeys(trg::SettingsStore& settings) {
    for (int action = 0; action < CFB_KEY_COUNT; ++action) {
        settings.Set(cfb_key_actions[action].ini_key, DefaultKeyName(static_cast<CfbKeyAction>(action)));
    }
}

CfbPadBindings SavedPadBindings(const trg::SettingsStore& settings) {
    CfbPadBindings bindings;
    cfb_pad_bindings_defaults(&bindings);
    for (const CfbPadInfo& action : cfb_pad_actions) {
        cfb_pad_bindings_apply(&bindings, action.ini_key, settings.Get(action.ini_key).c_str());
    }
    return bindings;
}

bool SetPadSource(trg::SettingsStore& settings, CfbPadAction action, int source) {
    if (!cfb_pad_source_allowed(action, source)) {
        return false;
    }
    settings.Set(cfb_pad_actions[action].ini_key, cfb_pad_source_name(source));
    return true;
}

void ResetPads(trg::SettingsStore& settings) {
    for (int action = 0; action < CFB_PAD_COUNT; ++action) {
        SetPadSource(settings, static_cast<CfbPadAction>(action), cfb_pad_actions[action].default_source);
    }
}

void ResetControllerOptions(trg::SettingsStore& settings) {
    settings.Set(kNintendoControlsKey, "0");
    settings.Set(kKeyboardPlayerKey, "1");
    settings.Set(kControllerAssignmentsKey, "");
}

std::string PadSourceLabel(int source) {
    switch (source) {
    case CFB_PAD_SOURCE_LEFT_TRIGGER: return "LT";
    case CFB_PAD_SOURCE_RIGHT_TRIGGER: return "RT";
    case SDL_GAMEPAD_BUTTON_SOUTH: return "A";
    case SDL_GAMEPAD_BUTTON_EAST: return "B";
    case SDL_GAMEPAD_BUTTON_WEST: return "X";
    case SDL_GAMEPAD_BUTTON_NORTH: return "Y";
    case SDL_GAMEPAD_BUTTON_BACK: return "View";
    case SDL_GAMEPAD_BUTTON_START: return "Menu";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "LS (press)";
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "RS (press)";
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return "LB";
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return "RB";
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return "D-pad up";
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "D-pad down";
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "D-pad left";
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "D-pad right";
    case SDL_GAMEPAD_BUTTON_MISC1: return "Share";
    case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1: return "Right paddle 1";
    case SDL_GAMEPAD_BUTTON_LEFT_PADDLE1: return "Left paddle 1";
    case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2: return "Right paddle 2";
    case SDL_GAMEPAD_BUTTON_LEFT_PADDLE2: return "Left paddle 2";
    case SDL_GAMEPAD_BUTTON_TOUCHPAD: return "Touchpad";
    }
    const char* name = cfb_pad_source_name(source);
    return *name ? std::string("Button ") + name : std::string();
}

std::string PadBindingLabel(const CfbPadBindings& bindings, CfbPadAction action) {
    const int source = bindings.source[action];
    std::string label = TrValue(PadSourceLabel(source));
    if ((action == CFB_PAD_L2 || action == CFB_PAD_R2) && source != cfb_pad_actions[action].default_source) {
        label += std::string(" (") + Tr(action == CFB_PAD_L2 ? "and LT" : "and RT") + ")";
    }
    std::string shared;
    for (int other = 0; other < CFB_PAD_COUNT; ++other) {
        if (other != action && bindings.source[other] == source) {
            shared += (shared.empty() ? "" : ", ") + std::string(Tr(cfb_pad_actions[other].label));
        }
    }
    return shared.empty() ? label : label + "   (" + Tr("also") + " " + shared + ")";
}

std::vector<PadLayoutRow> DefaultPadLayout() {
    std::vector<PadLayoutRow> rows;
    for (const CfbPadInfo& action : cfb_pad_actions) {
        if (action.default_source == SDL_GAMEPAD_BUTTON_DPAD_UP) {
            rows.push_back({"D-pad", "D-pad"});
        } else if (action.default_source < SDL_GAMEPAD_BUTTON_DPAD_UP || action.default_source > SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
            const std::string ps4 = action.default_source == SDL_GAMEPAD_BUTTON_BACK
                                        ? "Touchpad, pressed on its left side (a PlayStation controller's own touchpad works too)"
                                        : std::string(action.label);
            rows.push_back({PadSourceLabel(action.default_source), ps4});
        }
    }
    rows.push_back({"Left stick", "Left stick"});
    rows.push_back({"Right stick", "Right stick"});
    return rows;
}

} // namespace cfb
