// The in-game Online overlay's model on the game thread: fed from the local player's pad samples, read by the runtime
// UI on the present thread. With Online play off only the screen tracking runs, for the interface probe.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

extern "C" {
#include "runtime.h"
}
#include "cfb_online_view.h"
#include "cfb_ui_text.h"
#include "exit_game.h"
#include "game_patch.h"
#include "game_timing.h"
#include "native_selection_state.h"
#include "online_menu.h"
#include "runtime_online.h"

extern "C" uint64_t cfb_guest_image_base(void);
extern "C" __attribute__((weak)) uint64_t cfb_guest_image_size(void) { return 0; }

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace {
enum class Activity {
    Unknown, MainMenu, ModeSelect, OnlineMenu, Options, Ranking, Waiting, Loading, Preparing,
    Saving, Results, Story, Babel, Colosseum, Ranked, Casual, Friend
};

using Source = cfb::online::ActivitySource;
constexpr int kSourceCount = cfb::online::kActivitySourceCount;

struct NativeMenuState {
    std::mutex mutex;
    Activity activity = Activity::Unknown;
    int state = -1, cursor = -1, mode = -1;
    uint64_t seen_ms = 0;
    uint64_t source_seen[kSourceCount] = {};
    uint64_t friend_room_seen_ms = 0;
    cfb::online::NativeSelectionState selection;
};

NativeMenuState g_native_menu;
uint64_t g_image_base = 0;
bool g_friend_room_only = false;

using TitleSelect = int(CFB_GUEST_ABI *)(void*, int16_t*, const void*, int, int);
using MatchingUpdate = void(CFB_GUEST_ABI *)(void*);
using PuzzleSettingUpdate = bool(CFB_GUEST_ABI *)(void*);
using SceneTransition = void(CFB_GUEST_ABI *)(int, const void*, int, int);
using PuzzleUpdate = int64_t(CFB_GUEST_ABI *)(void*);
using BattleUpdate = int(CFB_GUEST_ABI *)(void*);
using MenuUpdate = void(CFB_GUEST_ABI *)(void*);
using NoArgsInt = int(CFB_GUEST_ABI *)();
using NoArgsBool = bool(CFB_GUEST_ABI *)();
using NamedTaskExists = bool(CFB_GUEST_ABI *)(const char*);

TitleSelect g_title_select = nullptr;
MatchingUpdate g_matching_update = nullptr;
PuzzleSettingUpdate g_puzzle_setting_update = nullptr;
SceneTransition g_scene_transition = nullptr;
PuzzleUpdate g_puzzle_update = nullptr;
BattleUpdate g_battle_update = nullptr;
MenuUpdate g_options_update = nullptr;
MenuUpdate g_options_save = nullptr;
MenuUpdate g_ranking_update = nullptr;
void (*g_title_observer)(const char*, uint32_t, int, int) = nullptr;
const void* g_last_battle = nullptr;
int g_last_round = -1;
uint64_t g_online_timing_state = 0;
int g_matchmaking_mode = -1;
int g_scene = -1;

template <typename Function>
Function GuestCode(uint64_t rva) {
    return reinterpret_cast<Function>(static_cast<uintptr_t>(g_image_base + rva));
}

template <typename T>
T ReadNative(const void* address, size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const uint8_t*>(address) + offset, sizeof(value));
    return value;
}

template <typename T>
void SetNative(void* address, size_t offset, T value) {
    std::memcpy(static_cast<uint8_t*>(address) + offset, &value, sizeof(value));
}

uint64_t NowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}

const char* PrefixForLog() { return runtime_online_active() ? "online_menu" : "menu"; }

// An invitation is only ever joined with Online play on.
int JoinMode() { return runtime_online_active() ? cfb::online::runtime_online_native_join_mode() : -1; }

const char* ActivityToken(Activity activity) {
    switch (activity) {
    case Activity::MainMenu: return "main_menu";
    case Activity::ModeSelect: return "mode_select";
    case Activity::OnlineMenu: return "online_menu";
    case Activity::Options: return "options";
    case Activity::Ranking: return "ranking";
    case Activity::Waiting: return "waiting";
    case Activity::Loading: return "loading";
    case Activity::Preparing: return "preparing";
    case Activity::Saving: return "saving";
    case Activity::Results: return "results";
    case Activity::Story: return "story";
    case Activity::Babel: return "babel";
    case Activity::Colosseum: return "colosseum";
    case Activity::Ranked: return "versus_ranked";
    case Activity::Casual: return "versus_casual";
    case Activity::Friend: return "versus_private";
    default: return "unknown";
    }
}

// One effective screen: a fresher higher-priority source wins, so matchingTask's Waiting cannot override
// puzzleSettingTask's established preparation or Friend Match room setup.
void ObserveFrom(Source source, Activity activity, int state = -1, int cursor = -1, int mode = -1) {
    std::lock_guard<std::mutex> lock(g_native_menu.mutex);
    const uint64_t now = NowMs();
    if (source == Source::kScene)
        for (uint64_t& seen : g_native_menu.source_seen) seen = 0;
    const int mine = int(source);
    g_native_menu.source_seen[mine] = now;
    const int winner = cfb::online::EffectiveActivitySource(g_native_menu.source_seen, now);
    if (winner != mine) return;
    const bool changed = cfb::online::NativeScreenChanged(
                             int(g_native_menu.activity), g_native_menu.cursor, g_native_menu.mode, int(activity),
                             cursor, mode) ||
                         (source == Source::kSelection && g_native_menu.state != state);
    if (changed) {
        std::printf("%s [t=%llu ms]: %s state %d cursor %d mode %d\n", PrefixForLog(), (unsigned long long)now,
                    ActivityToken(activity), state, cursor, mode);
    }
    g_native_menu.activity = activity;
    g_native_menu.state = state;
    g_native_menu.cursor = cursor;
    g_native_menu.mode = mode;
    g_native_menu.seen_ms = now;
}

bool FreshActivity() {
    return g_native_menu.seen_ms && NowMs() - g_native_menu.seen_ms <= 350;
}

bool HasTask(uint64_t name) {
    return GuestCode<NamedTaskExists>(0xe0f10)(GuestCode<const char*>(name));
}

bool SaveInProgress() {
    return HasTask(0x595833) || HasTask(0x637b90);
}

int StartInvitedMatch(Activity activity, int16_t* cursor, int can_cancel) {
    const int join_mode = JoinMode();
    if (join_mode != 0 && join_mode != 1 && join_mode != 2) return 0;
    if (activity == Activity::MainMenu) {
        *cursor = 3;
        ObserveFrom(Source::kTitle, Activity::Loading);
        return 1;
    }
    if (activity == Activity::ModeSelect) {
        if (can_cancel) ObserveFrom(Source::kTitle, Activity::Loading);
        return can_cancel ? 2 : 0;
    }
    if (activity != Activity::OnlineMenu) return 0;
    *cursor = static_cast<int16_t>(join_mode);
    cfb::online::runtime_online_native_join_begin(join_mode);
    ObserveFrom(Source::kTitle, Activity::Loading);
    return 1;
}

int RunTitleSelect(Activity activity, void* title, int16_t* cursor, const void* table, int count, int can_cancel) {
    if (activity == Activity::Unknown) {
        ObserveFrom(Source::kTitle, activity);
        return g_title_select(title, cursor, table, count, can_cancel);
    }
    if (SaveInProgress()) {
        ObserveFrom(Source::kTitle, Activity::Saving);
        return g_title_select(title, cursor, table, count, can_cancel);
    }
    const int current = *cursor;
    ObserveFrom(Source::kTitle, activity, activity == Activity::OnlineMenu ? 14 : -1, current,
                activity == Activity::OnlineMenu && current >= 0 && current < 3 ? current : -1);
    if (const int transition = StartInvitedMatch(activity, cursor, can_cancel)) return transition;
    const int accepted = g_title_select(title, cursor, table, count, can_cancel);
    const int selected = *cursor;
    // Commit the mode at the Online-menu confirm so a pre-match invitation keeps it through Character/Stage Select.
    if (accepted && activity == Activity::OnlineMenu && selected >= 0 && selected <= 1)
        g_matchmaking_mode = selected;
    if (!accepted && selected >= 0 && selected < count)
        ObserveFrom(Source::kTitle, activity, activity == Activity::OnlineMenu ? 14 : -1, selected,
                    activity == Activity::OnlineMenu && selected < 3 ? selected : -1);
    else
        ObserveFrom(Source::kTitle, Activity::Loading);
    return accepted;
}

extern "C" __attribute__((weak)) int cfb_no_clothes_scene_menu_take(void);

CFB_GUEST_ABI int TitleSelectHook(void* title, int16_t* cursor, const void* table, int count, int can_cancel) {
    const auto rva = reinterpret_cast<uintptr_t>(table) - g_image_base;
    const bool main_menu = cfb_exit_game_main_menu(cfb_exit_game_sites("CUSA14836-1.00"), rva, count) != 0;
    // Submenus share this routine; only the main menu returns through the patched 0x38a132.
    if (main_menu && cfb_no_clothes_scene_menu_take && cfb_no_clothes_scene_menu_take()) return 1;
    Activity activity = main_menu ? Activity::MainMenu : Activity::Unknown;
    if (rva == 0x83b5a0 || rva == 0x83b5f0 || rva == 0x83b760) activity = Activity::ModeSelect;
    if (rva == 0x83b690 && count == 5) activity = Activity::OnlineMenu;
    const int accepted = RunTitleSelect(activity, title, cursor, table, count, can_cancel);
    if (g_title_observer)
        g_title_observer(ActivityToken(activity), static_cast<uint32_t>(rva), count, cursor ? *cursor : -1);
    return accepted;
}

CFB_GUEST_ABI void MatchingUpdateHook(void* screen) {
    if (screen) {
        const int state = ReadNative<int>(screen, 4);
        if (state >= 4 && state <= 7) {
            g_matchmaking_mode = state < 6 ? state - 4 : 2;
            ObserveFrom(Source::kMatching, Activity::Waiting, state, -1, g_matchmaking_mode);
        }
    }
    g_matching_update(screen);
}

CFB_GUEST_ABI bool PuzzleSettingUpdateHook(void* setting) {
    const int state = setting ? ReadNative<int>(setting, 0x62c) : -1;
    int committed_mode = -1;
    if (setting && !g_friend_room_only) {
        const int mode = ReadNative<int>(setting, 0x630);
        const bool ranked_or_casual = ReadNative<uint8_t>(setting, 0x63d) != 0;
        cfb::online::SelectionScreen prev_screen = cfb::online::SelectionScreen::kNone;
        cfb::online::SelectionScreen cur_screen = cfb::online::SelectionScreen::kNone;
        bool changed = false;
        bool eligible = false;
        {
            std::lock_guard<std::mutex> lock(g_native_menu.mutex);
            prev_screen = g_native_menu.selection.screen;
            changed = g_native_menu.selection.Update(state, mode, ranked_or_casual);
            cur_screen = g_native_menu.selection.screen;
            committed_mode = g_native_menu.selection.committed_mode;
            eligible = g_native_menu.selection.invite_eligible();
        }
        if (committed_mode >= 0) g_matchmaking_mode = committed_mode;
        else if (state == cfb::online::NativeSelectionState::kStateCancel) g_matchmaking_mode = -1;

        if (changed) {
            const uint64_t now = NowMs();
            if (prev_screen == cfb::online::SelectionScreen::kStageSelect &&
                cur_screen == cfb::online::SelectionScreen::kWaiting) {
                std::printf("Selection [t=%llu ms]: stage_select confirmed -> waiting "
                            "(rva=0x1720c0, state=%d, mode=%d, invite_eligible=%d)\n",
                            (unsigned long long)now, state, committed_mode, eligible ? 1 : 0);
            } else if (prev_screen == cfb::online::SelectionScreen::kStageSelect &&
                       cur_screen == cfb::online::SelectionScreen::kCharacterSelect) {
                std::printf("Selection [t=%llu ms]: returned to character_select "
                            "(rva=0x1720c0, state=%d, mode=%d, invite_eligible=%d)\n",
                            (unsigned long long)now, state, committed_mode, eligible ? 1 : 0);
            } else if (state == cfb::online::NativeSelectionState::kStateCancel) {
                std::printf("Selection [t=%llu ms]: cancelled -> online_menu "
                            "(rva=0x1720c0, state=%d, invite_eligible=0)\n",
                            (unsigned long long)now, state);
            } else {
                std::printf("Selection [t=%llu ms]: %s entered "
                            "(rva=0x1720c0, state=%d, raw_mode=%d, committed_mode=%d, invite_eligible=%d)\n",
                            (unsigned long long)now, cfb::online::SelectionScreenName(cur_screen), state, mode,
                            committed_mode, eligible ? 1 : 0);
            }
        }

        if (cur_screen == cfb::online::SelectionScreen::kCharacterSelect ||
            cur_screen == cfb::online::SelectionScreen::kStageSelect ||
            cur_screen == cfb::online::SelectionScreen::kWaiting) {
            ObserveFrom(Source::kSelection, Activity::Waiting, state, -1, committed_mode);
            if (committed_mode >= 0 && JoinMode() == committed_mode)
                cfb::online::runtime_online_native_join_begin(committed_mode);
        } else if (cur_screen == cfb::online::SelectionScreen::kPreparing ||
                   cur_screen == cfb::online::SelectionScreen::kFriendMatch) {
            ObserveFrom(Source::kSelection, Activity::Preparing, state, -1, committed_mode);
        } else if (cur_screen == cfb::online::SelectionScreen::kLocalColosseum) {
            ObserveFrom(Source::kSelection, Activity::Colosseum, state, -1, -1);
        } else if (cur_screen == cfb::online::SelectionScreen::kBabel) {
            ObserveFrom(Source::kSelection, Activity::Babel, state, -1, -1);
        } else {
            ObserveFrom(Source::kSelection, Activity::Loading, state, -1, committed_mode);
        }
    }
    const bool keep = g_puzzle_setting_update(setting);
    const bool friend_room = keep && setting && state == ReadNative<int>(setting, 0x62c) &&
                             cfb::online::NativeFriendRoomScreen(state, ReadNative<int>(setting, 0x630));
    {
        std::lock_guard<std::mutex> lock(g_native_menu.mutex);
        g_native_menu.friend_room_seen_ms = friend_room ? NowMs() : 0;
        if (!keep) g_native_menu.selection.Reset();
    }
    return keep;
}

CFB_GUEST_ABI void SceneTransitionHook(int scene, const void* params, int length, int delay) {
    {
        std::lock_guard<std::mutex> lock(g_native_menu.mutex);
        g_native_menu.selection.Reset();
        g_native_menu.friend_room_seen_ms = 0;
    }
    ObserveFrom(Source::kScene, Activity::Loading);
    g_scene = scene;
    g_last_battle = nullptr;
    g_last_round = -1;
    if (scene == 2) g_matchmaking_mode = -1;
    g_scene_transition(scene, params, length, delay);
}

CFB_GUEST_ABI void OptionsUpdateHook(void* config) {
    if (g_scene == 2 && ReadNative<int>(config, 4) == 0) {
        const int state = ReadNative<int>(config, 0xc);
        if (SaveInProgress() || state == 0xc || state == 0xd) {
            ObserveFrom(Source::kTitle, Activity::Saving);
        } else if (state == 4) {
            ObserveFrom(Source::kTitle, Activity::Options);
            if (JoinMode() >= 0) {
                ObserveFrom(Source::kTitle, Activity::Saving);
                g_options_save(config);
                return;
            }
        } else {
            ObserveFrom(Source::kTitle, Activity::Loading);
        }
    }
    g_options_update(config);
}

CFB_GUEST_ABI void RankingUpdateHook(void* ranking) {
    const uint8_t state = ReadNative<uint8_t>(ranking, 0x4fa14);
    if (g_scene == 2 && ReadNative<uint8_t>(ranking, 0x18) == 0) {
        if (SaveInProgress()) {
            ObserveFrom(Source::kTitle, Activity::Saving);
        } else if (state == 3 || state == 6) {
            ObserveFrom(Source::kTitle, Activity::Ranking);
            if (JoinMode() >= 0) {
                ObserveFrom(Source::kTitle, Activity::Loading);
                GuestCode<MenuUpdate>(0x314630)(static_cast<uint8_t*>(ranking) + 0xc10);
                SetNative<uint8_t>(ranking, 0x4fa14, 7);
                return;
            }
        } else {
            ObserveFrom(Source::kTitle, Activity::Loading);
        }
    }
    g_ranking_update(ranking);
}

Activity PlayingActivity() {
    if (GuestCode<NoArgsBool>(0x22d1f0)()) {
        if (g_matchmaking_mode == 0) return Activity::Ranked;
        if (g_matchmaking_mode == 1) return Activity::Casual;
        if (g_matchmaking_mode == 2) return Activity::Friend;
        return Activity::Preparing;
    }
    return Activity::Unknown;
}

CFB_GUEST_ABI int64_t PuzzleUpdateHook(void* puzzle) {
    const int state = ReadNative<int>(puzzle, 8);
    if (state == 0x20) {
        const Activity activity = PlayingActivity();
        ObserveFrom(Source::kGameplay, activity == Activity::Unknown ? Activity::Preparing : activity);
    } else if (state <= 5) {
        ObserveFrom(Source::kGameplay, Activity::Loading);
    } else if (state == 0x58 || state == 0x59 || state == 0x5a) {
        ObserveFrom(Source::kGameplay, Activity::Results);
    } else {
        // Character / stage selection and other preparation states are in-game, never unknown.
        ObserveFrom(Source::kGameplay, Activity::Preparing);
    }
    return g_puzzle_update(puzzle);
}

// A page the game unmapped fails the read instead of faulting.
int ReadOnlineTiming(uint64_t address, void* out, size_t size, void*) {
#ifdef _WIN32
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), out,
                             size, &got) && got == size;
#else
    iovec local{out, size};
    iovec remote{reinterpret_cast<void*>(static_cast<uintptr_t>(address)), size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(size);
#endif
}

void TraceBattleTiming(const void* battle, int round, int local) {
    if (!g_online_timing_state) return;
    static const void* last_battle = nullptr;
    static int last_round = -1;
    static bool saw_mismatch = false, saw_fault = false;
    if (battle != last_battle || round != last_round) {
        last_battle = battle;
        last_round = round;
        saw_mismatch = saw_fault = false;
    }
    if (!battle || (saw_mismatch && saw_fault)) return;
    CfbOnlineTimingSample sample{};
    if (!cfb_timing_online_sample(g_online_timing_state, ReadOnlineTiming, nullptr, &sample)) return;
    const bool first_mismatch = sample.position_checks && !saw_mismatch;
    const bool first_fault = sample.fault && !saw_fault;
    if (!first_mismatch && !first_fault) return;
    saw_mismatch |= first_mismatch;
    saw_fault |= first_fault;
    std::printf("Online timing: round=%d local_slot=%d pad_stamps=%u,%u delay_records=%u delay_us=%u "
                "position_mismatches=%u fault=%u first_mismatch=%d first_fault=%d\n",
                round, local, sample.pad_stamp[0], sample.pad_stamp[1], unsigned(sample.delay_records), sample.delay_us,
                sample.position_checks, unsigned(sample.fault), int(first_mismatch), int(first_fault));
}

CFB_GUEST_ABI int BattleUpdateHook(void* battle) {
    const bool online = GuestCode<NoArgsBool>(0x22d1f0)();
    if (!online) {
        TraceBattleTiming(nullptr, -1, -1);
        ObserveFrom(Source::kGameplay, Activity::Preparing);
        return g_battle_update(battle);
    }
    const int round = ReadNative<int>(battle, 0x620);
    if (battle != g_last_battle || round != g_last_round) {
        // A new battle with the win counters reset to 0-0 after a completed match is Play Again.
        if (ReadNative<int>(battle, 0x624) == 0 && ReadNative<int>(battle, 0x628) == 0)
            cfb::online::runtime_online_native_play_again();
        if (cfb::online::runtime_online_native_match_started(-1)) {
            g_last_battle = battle;
            g_last_round = round;
        }
    }
    const int local = GuestCode<NoArgsInt>(0x1b4910)();
    const int before[] = {ReadNative<int>(battle, 0x624), ReadNative<int>(battle, 0x628)};
    const int result = g_battle_update(battle);
    if (g_online_timing_state && ReadNative<int>(battle, 0x620) == round) TraceBattleTiming(battle, round, local);
    if (local >= 0 && local < 2 && ReadNative<int>(battle, 0x620) == round + 1) {
        const int local_wins = ReadNative<int>(battle, 0x624 + 4 * local);
        const int remote_wins = ReadNative<int>(battle, 0x624 + 4 * (1 - local));
        if (local_wins == before[local] + 1 && remote_wins == before[1 - local]) {
            cfb::online::runtime_online_native_round_completed(1);
        } else if (remote_wins == before[1 - local] + 1 && local_wins == before[local]) {
            cfb::online::runtime_online_native_round_completed(0);
        } else if (local_wins == before[local] && remote_wins == before[1 - local]) {
            cfb::online::runtime_online_native_round_completed(-1);
        }
        // The native best-of-three ends the match the moment a side reaches two wins.
        if (local_wins >= 2 || remote_wins >= 2)
            cfb::online::runtime_online_native_match_completed(local_wins >= 2 ? 1 : 0);
        ObserveFrom(Source::kGameplay, Activity::Results);
    }
    return result;
}

uint8_t* ExecutablePage() {
#ifdef _WIN32
    return static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
#else
    void* page = mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return page == MAP_FAILED ? nullptr : static_cast<uint8_t*>(page);
#endif
}

void FreePage(uint8_t* page) {
#ifdef _WIN32
    VirtualFree(page, 0, MEM_RELEASE);
#else
    munmap(page, 4096);
#endif
}

void AbsoluteJump(uint8_t* out, uint64_t target) {
    const uint8_t op[] = {0xff, 0x25, 0, 0, 0, 0};
    std::memcpy(out, op, sizeof(op));
    std::memcpy(out + sizeof(op), &target, sizeof(target));
}

template <size_t Length, typename Function>
bool AddHook(CfbPatchSet& set, uint8_t* thunk, uint64_t rva, const char* name, const uint8_t (&bytes)[Length],
             Function hook, Function& original, char* error, size_t error_size) {
    static_assert(Length >= 13 && Length <= CFB_PATCH_MAX_BYTES);
    // Function entry has no live r11 value under the guest ABI.
    uint8_t replacement[Length];
    std::memset(replacement, 0x90, Length);
    const uint64_t destination = reinterpret_cast<uintptr_t>(hook);
    replacement[0] = 0x49;
    replacement[1] = 0xbb;
    std::memcpy(replacement + 2, &destination, sizeof(destination));
    replacement[10] = 0x41;
    replacement[11] = 0xff;
    replacement[12] = 0xe3;
    std::memcpy(thunk, bytes, Length);
    AbsoluteJump(thunk + Length, g_image_base + rva + Length);
    original = reinterpret_cast<Function>(thunk);
    return cfb_patch_add(&set, name, rva, bytes, replacement, Length, error, error_size);
}

} // namespace

extern "C" const char* runtime_online_native_activity(void) {
    std::lock_guard<std::mutex> lock(g_native_menu.mutex);
    return ActivityToken(FreshActivity() ? g_native_menu.activity : Activity::Unknown);
}

extern "C" int runtime_online_native_menu_state(int* state, int* cursor, int* mode, int* menu, int* waiting) {
    std::lock_guard<std::mutex> lock(g_native_menu.mutex);
    if (!FreshActivity()) return 0;
    if (state) *state = g_native_menu.state;
    if (cursor) *cursor = g_native_menu.cursor;
    if (mode) *mode = g_native_menu.mode;
    if (menu) *menu = g_native_menu.activity == Activity::OnlineMenu;
    if (waiting) *waiting = g_native_menu.activity == Activity::Waiting;
    return 1;
}

extern "C" int runtime_online_native_prematch(void) {
    std::lock_guard<std::mutex> lock(g_native_menu.mutex);
    return FreshActivity() && g_native_menu.selection.prematch_eligible() ? 1 : 0;
}

extern "C" int runtime_online_native_friend_room(void) {
    std::lock_guard<std::mutex> lock(g_native_menu.mutex);
    const uint64_t now = NowMs();
    return g_native_menu.friend_room_seen_ms &&
           now - g_native_menu.friend_room_seen_ms <= cfb::online::kActivitySourceFreshMs &&
           (g_friend_room_only || cfb::online::EffectiveActivitySource(g_native_menu.source_seen, now) ==
                                      int(Source::kSelection));
}

extern "C" int runtime_online_native_committed_mode(void) {
    std::lock_guard<std::mutex> lock(g_native_menu.mutex);
    if (FreshActivity() && g_native_menu.selection.active) return g_native_menu.selection.committed_mode;
    return g_matchmaking_mode;
}

extern "C" void runtime_online_native_set_title_observer(void (*observer)(const char*, uint32_t, int, int)) {
    g_title_observer = observer;
}

extern "C" void runtime_online_native_menu_init(const char* build_key) {
    const std::string build = build_key ? build_key : "";
    const bool full = build == "CUSA14836-1.00";
    if (!full && build != "CUSA15036-1.00" && build != "CUSA15036-1.01") {
        std::printf("%s: native screen tracking unavailable for %s\n", PrefixForLog(), build.c_str());
        return;
    }
    g_image_base = cfb_guest_image_base();
    const uint64_t size = cfb_guest_image_size();
    if (!g_image_base || size <= 0x83b690) return;
    uint8_t* page = ExecutablePage();
    if (!page) return;

    const uint8_t dispatcher[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53};
    const uint8_t matching[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x10};
    const uint8_t puzzle[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x48, 0x89, 0xfb};
    const uint8_t config[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x49, 0x89, 0xff};
    static const uint8_t save_branch[] = {0x48, 0x8d, 0x1d, 0x3b, 0xf9, 0xac, 0x00, 0x48, 0x8b, 0x3b,
                                          0x48, 0x8b, 0x07, 0xff, 0x50, 0x28};
    static const uint8_t puzzle_setting_prologue[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
                                                      0x41, 0x54, 0x53, 0x48, 0x81, 0xec, 0xa8, 0x05, 0x00, 0x00};
    static const uint8_t puzzle_setting_switch[] = {0x41, 0x8b, 0x87, 0x2c, 0x06, 0x00,
                                                    0x00, 0xff, 0xc8, 0x83, 0xf8, 0x10};
    static const uint8_t friend_room_case[] = {0x41, 0x80, 0xbf, 0x28, 0x06, 0x00, 0x00, 0x00, 0x75, 0x63,
                                                0x49, 0x8d, 0xbf, 0x10, 0x01, 0x00, 0x00, 0xbe, 0x05, 0x00, 0x00, 0x00};
    static const uint8_t friend_room_dispatch[] = {0xc7, 0x02, 0xb5, 0xff};
    if (full && std::memcmp(reinterpret_cast<uint8_t*>(g_image_base) + 0x41076, save_branch, sizeof(save_branch)) != 0) {
        std::printf("%s: options save branch not verified\n", PrefixForLog());
        FreePage(page);
        return;
    }
    const bool puzzle_setting_ok =
        std::memcmp(reinterpret_cast<uint8_t*>(g_image_base) + 0x1720c0, puzzle_setting_prologue,
                    sizeof(puzzle_setting_prologue)) == 0 &&
        std::memcmp(reinterpret_cast<uint8_t*>(g_image_base) + 0x1720fc, puzzle_setting_switch,
                    sizeof(puzzle_setting_switch)) == 0 &&
        std::memcmp(reinterpret_cast<uint8_t*>(g_image_base) + 0x6220dc, friend_room_dispatch,
                    sizeof(friend_room_dispatch)) == 0 &&
        std::memcmp(reinterpret_cast<uint8_t*>(g_image_base) + 0x172383, friend_room_case,
                    sizeof(friend_room_case)) == 0;
    if (!puzzle_setting_ok) {
        std::printf("%s: puzzleSettingTask RVA 0x1720c0 fingerprint mismatch\n", PrefixForLog());
        FreePage(page);
        return;
    }
    if (full) {
        // Use the game's save-and-exit branch with the options routine's original frame and object register.
        std::memcpy(page + 448, config, sizeof(config));
        AbsoluteJump(page + 448 + sizeof(config), g_image_base + 0x41076);
        g_options_save = reinterpret_cast<MenuUpdate>(page + 448);
    }
    CfbPatchSet set{};
    char error[256]{};
    const bool selection_hook = AddHook(set, page + 512, 0x1720c0, "puzzle setting", dispatcher,
                                        &PuzzleSettingUpdateHook, g_puzzle_setting_update, error, sizeof(error));
    const bool full_hooks = !full || (selection_hook &&
        AddHook(set, page, 0x38c9f0, "title menu", dispatcher, &TitleSelectHook, g_title_select, error, sizeof(error)) &&
        AddHook(set, page + 64, 0x16a3f0, "matching task", matching, &MatchingUpdateHook, g_matching_update, error, sizeof(error)) &&
        AddHook(set, page + 128, 0x0df170, "scene transition", dispatcher, &SceneTransitionHook, g_scene_transition, error, sizeof(error)) &&
        AddHook(set, page + 192, 0x2c5150, "puzzle task", puzzle, &PuzzleUpdateHook, g_puzzle_update, error, sizeof(error)) &&
        AddHook(set, page + 256, 0x2d6b40, "live battle", dispatcher, &BattleUpdateHook, g_battle_update, error, sizeof(error)) &&
        AddHook(set, page + 320, 0x406b0, "options task", config, &OptionsUpdateHook, g_options_update, error, sizeof(error)) &&
        AddHook(set, page + 384, 0x30f3e0, "coliseum ranking", dispatcher, &RankingUpdateHook, g_ranking_update, error, sizeof(error)));
    if (!selection_hook || !full_hooks ||
        !cfb_patch_apply(reinterpret_cast<uint8_t*>(g_image_base), size, &set, error, sizeof(error))) {
        std::printf("%s: native hooks refused (%s)\n", PrefixForLog(), error);
        FreePage(page);
        return;
    }
    g_friend_room_only = !full;
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(page), 576);
#else
    __builtin___clear_cache(reinterpret_cast<char*>(page), reinterpret_cast<char*>(page) + 576);
#endif
    if (!full) {
        std::printf("Online menu: Friend Match room observer active for %s\n", build.c_str());
        return;
    }
    const char* trace = std::getenv("CFB_DEV_GAMEPLAY_PROBE");
    if (trace && trace[0] == '1') {
        const uint32_t state = cfb_timing_online_state_rva(reinterpret_cast<const uint8_t*>(g_image_base), size,
                                                          build.c_str());
        if (state) {
            g_online_timing_state = g_image_base + state;
            std::printf("Online timing: native position check observer active\n");
        } else {
            std::printf("Online timing: native position check fingerprint differs\n");
        }
    }
    std::printf("%s: title, puzzleSettingTask (RVA 0x1720c0, fingerprint verified), matching and "
                "battle hooks active\n", PrefixForLog());
}


// Weak: tests link the runtime without the launcher's controller prompts.
extern "C" __attribute__((weak)) int cfb_controller_prompts_xbox(void);

namespace cfb::online {
namespace {

class ServiceApi final : public menu::Api {
public:
    MenuSnapshot Snapshot() override { return menu_snapshot(); }
    bool Invite(const std::string& account, const std::string& name) override { return menu_invite(account, name); }
    void Answer(const std::string& invitation, bool accept) override { menu_answer(invitation, accept); }
    void ChooseRoom(const std::string& account, const std::string& name) override { menu_choose_room(account, name); }
};

std::mutex g_mutex;
ServiceApi g_api;
menu::OnlineMenu g_menu(g_api);

double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void Copy(char* out, const std::string& text) { std::snprintf(out, CFB_ONLINE_VIEW_TEXT, "%s", text.c_str()); }

} // namespace
} // namespace cfb::online

using namespace cfb;

extern "C" uint32_t runtime_online_menu_buttons(uint32_t buttons) {
    if (!runtime_online_active()) return buttons;
    std::lock_guard<std::mutex> lock(online::g_mutex);
    return online::g_menu.Feed(buttons, online::Now());
}

extern "C" int runtime_online_menu_captures(void) {
    if (!runtime_online_active()) return 0;
    std::lock_guard<std::mutex> lock(online::g_mutex);
    return online::g_menu.Captures() ? 1 : 0;
}

extern "C" int runtime_online_menu_view(CfbOnlineView* view) {
    if (!view || !runtime_online_active()) return 0;
    std::lock_guard<std::mutex> lock(online::g_mutex);
    const online::MenuSnapshot& snap = online::g_menu.snapshot();
    const std::string prompt = menu::RoomPrompt(snap);
    const std::string note = online::g_menu.Note();
    const bool dialog_open = online::g_menu.Captures();
    if (prompt.empty() && note.empty() && !dialog_open) return 0;
    *view = CfbOnlineView{};
    const bool xbox = !cfb_controller_prompts_xbox || cfb_controller_prompts_xbox() != 0;
    online::Copy(view->prompt, CfbUiTextValue(prompt));
    if (menu::InviteShortcut(snap)) view->prompt_button = xbox ? CFB_PROMPT_XBOX_Y : CFB_PROMPT_PS_TRIANGLE;
    if (dialog_open) {
        view->dialog_open = 1;
        view->invitation = online::g_menu.page() == menu::Page::kIncoming;
        online::Copy(view->dialog_title, CfbUiTextValue(online::g_menu.Title()));
        for (const menu::Row& row : online::g_menu.Rows()) {
            if (view->row_count == CFB_ONLINE_VIEW_ROWS) break;
            view->row_selectable[view->row_count] = row.selectable;
            online::Copy(view->rows[view->row_count++], CfbUiTextValue(row.text));
        }
        view->cursor = online::g_menu.cursor();
    }
    std::snprintf(view->confirm, sizeof(view->confirm), "%s", xbox ? "A" : cfb_ui_text("Cross"));
    std::snprintf(view->back, sizeof(view->back), "%s", xbox ? "B" : cfb_ui_text("Circle"));
    online::Copy(view->note, CfbUiTextValue(note));
    return 1;
}
