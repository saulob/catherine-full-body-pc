// Pure state adapter for Catherine: Full Body's puzzleSettingTask (CUSA14836-1.00 RVA 0x1720c0).
#pragma once

#include <cstdint>

namespace cfb::online {

// Every native observer reports an activity; a fresher higher-priority observer owns the effective screen.
enum class ActivitySource { kMatching = 0, kSelection = 1, kTitle = 2, kGameplay = 3, kScene = 4 };
inline constexpr int kActivitySourceCount = 5;
inline constexpr uint64_t kActivitySourceFreshMs = 350;

inline int EffectiveActivitySource(const uint64_t (&seen_ms)[kActivitySourceCount], uint64_t now) {
    int best = -1;
    for (int i = 0; i < kActivitySourceCount; ++i) {
        if (!seen_ms[i] || now - seen_ms[i] > kActivitySourceFreshMs) continue;
        if (i > best) best = i;
    }
    return best;
}

enum class SelectionScreen {
    kNone,
    kLoading,
    kCharacterSelect,
    kStageSelect,
    kWaiting,
    kPreparing,
    kLocalColosseum,
    kFriendMatch,
    kBabel,
};

inline const char* SelectionScreenName(SelectionScreen screen) {
    switch (screen) {
    case SelectionScreen::kLoading: return "loading";
    case SelectionScreen::kCharacterSelect: return "character_select";
    case SelectionScreen::kStageSelect: return "stage_select";
    case SelectionScreen::kWaiting: return "waiting";
    case SelectionScreen::kPreparing: return "preparing";
    case SelectionScreen::kLocalColosseum: return "local_colosseum";
    case SelectionScreen::kFriendMatch: return "friend_match";
    case SelectionScreen::kBabel: return "babel";
    default: return "none";
    }
}

// matchingTask and puzzleSettingTask report the same Waiting flow with different raw states: a logged transition is the
// effective screen only.
inline bool NativeScreenChanged(int previous_activity, int previous_cursor, int previous_mode, int activity, int cursor,
                                int mode) {
    return previous_activity != activity || previous_cursor != cursor || previous_mode != mode;
}

constexpr bool NativeFriendRoomScreen(int state, int mode) {
    constexpr int kFriendRoomMode = 3, kRoomMenu = 9;
    return mode == kFriendRoomMode && state == kRoomMenu;
}

struct NativeSelectionState {
    // puzzleSettingTask (+0x62c state, +0x630 mode, +0x63d ranked/casual flag from table 0x622130).
    static constexpr int kModeLocalColosseum = 4;
    static constexpr int kModeFriendMatch = 5;
    static constexpr int kModeRanked = 6;
    static constexpr int kModeCasual = 7;

    static constexpr int kStateCharacterSelect = 10;
    static constexpr int kStateStageSelect = 11;
    static constexpr int kStateWaiting = 13;
    static constexpr int kStateMatchFade = 14;
    static constexpr int kStateCancel = 15;
    static constexpr int kStateMatchLaunch = 17;

    SelectionScreen screen = SelectionScreen::kNone;
    int committed_mode = -1;
    int raw_state = -1;
    int raw_mode = -1;
    bool active = false;

    bool prematch_eligible() const {
        return active && (committed_mode == 0 || committed_mode == 1) &&
               (screen == SelectionScreen::kCharacterSelect || screen == SelectionScreen::kStageSelect);
    }

    bool waiting_eligible() const {
        return active && (committed_mode == 0 || committed_mode == 1) && screen == SelectionScreen::kWaiting;
    }

    bool invite_eligible() const { return prematch_eligible() || waiting_eligible(); }

    void Reset() {
        screen = SelectionScreen::kNone;
        committed_mode = -1;
        raw_state = -1;
        raw_mode = -1;
        active = false;
    }

    bool Update(int state, int mode, bool is_ranked_or_casual) {
        const SelectionScreen prev_screen = screen;
        const int prev_mode = committed_mode;
        const bool prev_active = active;
        raw_state = state;
        raw_mode = mode;
        active = true;

        if ((mode == kModeRanked || mode == kModeCasual) && is_ranked_or_casual) {
            committed_mode = mode == kModeRanked ? 0 : 1;
            if (state == kStateCharacterSelect) {
                screen = SelectionScreen::kCharacterSelect;
            } else if (state == kStateStageSelect) {
                screen = SelectionScreen::kStageSelect;
            } else if (state == kStateWaiting) {
                screen = SelectionScreen::kWaiting;
            } else if (state == kStateMatchFade || state == kStateMatchLaunch) {
                screen = SelectionScreen::kPreparing;
            } else if (state == kStateCancel) {
                screen = SelectionScreen::kLoading;
                committed_mode = -1;
            } else {
                screen = SelectionScreen::kLoading;
            }
        } else {
            committed_mode = -1;
            if (mode == kModeLocalColosseum) screen = SelectionScreen::kLocalColosseum;
            else if (mode == kModeFriendMatch) screen = SelectionScreen::kFriendMatch;
            else screen = SelectionScreen::kBabel;
        }
        return !prev_active || screen != prev_screen || committed_mode != prev_mode;
    }
};

} // namespace cfb::online
