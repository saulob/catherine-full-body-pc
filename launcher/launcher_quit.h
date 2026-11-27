#pragma once

namespace cfb {

// Escape cancels pop-ups and the keyboard capture, so a TRG Quit that coincides with an Escape press
// is ignored. The Quit button, Alt+F4 and the window close button quit without Escape.
inline bool LauncherQuitAllowed(bool escape_pressed) { return !escape_pressed; }

// Whether a TRG Quit request ends the launcher: never while the game is starting.
inline bool LauncherQuits(bool quit_requested, bool starting, bool escape_pressed) {
    return quit_requested && !starting && LauncherQuitAllowed(escape_pressed);
}

} // namespace cfb
