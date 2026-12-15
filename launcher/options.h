// What the Display page offers and how it labels it.
#pragma once

#include <string>
#include <vector>

#include "cfb_displays.h"
#include "cfb_keys.h"
#include "cfb_pad_bindings.h"
#include "trg/settings.h"

namespace cfb {

struct WindowSize {
    int width = 0;
    int height = 0;
    bool operator==(const WindowSize&) const = default;
};

// In pixels, 16:9. The game's own picture is 1920 x 1080.
inline constexpr WindowSize kWindowSizes[] = {{1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
inline constexpr WindowSize kGamePictureSize{1920, 1080};

enum class PageId { kPlay, kDisplay, kGraphics, kGameplay, kOnline, kControls, kTrophies, kBugReport, kAbout };

inline constexpr PageId kPageOrder[] = {PageId::kPlay,     PageId::kDisplay,  PageId::kGraphics,
                                        PageId::kGameplay, PageId::kOnline,   PageId::kControls,
                                        PageId::kTrophies, PageId::kBugReport, PageId::kAbout};

const char* PageName(PageId page);

// The window a requested size becomes on this display: unchanged when it fits, else shrunk to fit, keeping its shape.
WindowSize FitGameWindow(WindowSize requested, const Display& display);

// Whether the size fits the display, so the game window is not larger than the screen.
bool WindowSizeFits(WindowSize size, const Display& display);

// "1920 × 1080", with a note on the game's own picture size.
std::string WindowSizeLabel(WindowSize size);

// "Display 2 (primary)   2560 × 1440   Name". Monitor settings are 1-based.
std::string MonitorLabel(int monitor, const std::vector<Display>& displays);

// The Controls page's bindings, stored one key name per action in the settings (cfb_keys.h).
// "Space", "Left Shift", "Enter", "F10".
std::string KeyDisplayName(int scancode);
// The saved key of an action; the default when the setting is missing or names no usable key.
int SavedKey(const trg::SettingsStore& settings, CfbKeyAction action);
void SetKey(trg::SettingsStore& settings, CfbKeyAction action, int scancode);
// Puts every keyboard control and port hotkey back to its default and nothing else.
void ResetKeys(trg::SettingsStore& settings);

// The Controls page's controller bindings, one SDL gamepad button name per PS4 button (cfb_pad_bindings.h).
CfbPadBindings SavedPadBindings(const trg::SettingsStore& settings);
// False, and nothing saved, for a source the action cannot take (Guide, or a trigger other than its own).
bool SetPadSource(trg::SettingsStore& settings, CfbPadAction action, int source);
// Puts every controller binding back to the runtime's built-in layout and nothing else.
void ResetPads(trg::SettingsStore& settings);
// Puts Nintendo Controls, Keyboard Player and the controller assignments back to their defaults and nothing else.
void ResetControllerOptions(trg::SettingsStore& settings);
// "A", "LB", "View", "LT", in Xbox terms like the rest of the page.
std::string PadSourceLabel(int source);
// The source's label, a reminder that L2/R2 keep their trigger, and the other PS4 buttons the source also presses.
std::string PadBindingLabel(const CfbPadBindings& bindings, CfbPadAction action);

struct PadLayoutRow {
    std::string controller;
    std::string ps4;
};
// What each Xbox input presses with no bindings changed, from the runtime's own defaults.
std::vector<PadLayoutRow> DefaultPadLayout();

} // namespace cfb
