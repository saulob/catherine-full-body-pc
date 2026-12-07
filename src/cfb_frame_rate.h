// The one Frame rate the player picks: cfb.ini frame_rate, for the launcher, the video core and the game start.
#pragma once

#include <string_view>

namespace cfb::frame_rate {

// The game's logic is authored in 30 Hz steps (docs/GAME_PATCHES.md, Frame rate); its play counter counts 60 a second.
inline constexpr int kGameplayFps = 30;
inline constexpr int kPlayCounterHz = 60;

struct Choice {
    const char* id; ///< the stored value
    int fps;        ///< frames a second the whole engine runs and renders; 0 is Unlimited
    const char* label;
    bool available = true; ///< Unlimited is kept only to read older settings; it is not offered (kUnlimitedUnavailable)
};

inline constexpr Choice kChoices[] = {
    {"30", 30, "30 FPS (Original)"}, {"60", 60, "60 FPS"},   {"90", 90, "90 FPS"},   {"120", 120, "120 FPS"},
    {"144", 144, "144 FPS"},         {"165", 165, "165 FPS"}, {"240", 240, "240 FPS"}, {"0", 0, "Unlimited", false},
};

inline constexpr const Choice& kDefault = kChoices[0];

inline constexpr char kHelp[] =
    "Select the rendering frame rate. Gameplay retains its original speed. 30 FPS is the original PS4 game. Higher "
    "choices run and draw the whole game that many times a second, with its timing converted to the original 30 Hz "
    "steps; a display with a lower refresh shows fewer of the frames. Applies at the next game start.";

inline constexpr char kUnlimitedUnavailable[] =
    "Unlimited is not available yet: the game's timing corrections need a fixed frame rate. Choose a frame rate in "
    "Gameplay.";

constexpr const Choice* Find(std::string_view id) {
    for (const Choice& choice : kChoices) {
        if (id == choice.id) {
            return &choice;
        }
    }
    return nullptr;
}

// A missing or unknown value is the original game.
constexpr const Choice& Parse(std::string_view id) {
    const Choice* choice = Find(id);
    return choice ? *choice : kDefault;
}

// The engine rate a choice runs at: its frame rate, 30 for the original, 0 when it cannot start the game.
constexpr int EngineHz(const Choice& choice) {
    return choice.available ? choice.fps : 0;
}

// Online multiplayer runs only at the original rate in this version; the lobby refuses any other.
inline constexpr int kOnlineFps = 30;
constexpr bool OnlineAllowed(int engine_hz) {
    return engine_hz == kOnlineFps;
}

inline constexpr char kOnlineRequires30[] =
    "Online multiplayer requires 30 FPS in this version. Choose Gameplay > Frame rate > 30 FPS (Original) and restart "
    "the game to play online. Bug Report keeps working at any frame rate.";

} // namespace cfb::frame_rate
