// The in-game Online overlay's model (src/online_menu.h) against a scripted service: where the Invite Friend shortcut
// shows, what Triangle (Y) does there and nowhere else, the friend picker, the invitation prompt, input held from the
// game while a page is open, and the corner lines. No window, no network.
#include <cstdio>
#include <string>
#include <vector>

#include "native_selection_state.h"
#include "online_menu.h"

namespace {

int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        ++g_checks;                                                    \
        if (!(cond)) {                                                 \
            ++g_failures;                                              \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);        \
        }                                                              \
    } while (0)

using namespace cfb;
using online::MenuService;
using online::SentState;

struct Script final : menu::Api {
    online::MenuSnapshot snap;
    std::vector<std::string> invited, answers;
    bool accept_invites = true;
    online::MenuSnapshot Snapshot() override { return snap; }
    bool Invite(const std::string& account, const std::string& name) override {
        invited.push_back(account + ":" + name);
        return accept_invites;
    }
    void Answer(const std::string& invitation, bool accept) override { answers.push_back(invitation + (accept ? ":yes" : ":no")); }
    void ChooseRoom(const std::string& account, const std::string& name) override { chosen.push_back(account + ":" + name); }
    std::vector<std::string> chosen;
};

online::MenuSnapshot InMenu() {
    online::MenuSnapshot s;
    s.service = MenuService::kOnline;
    s.online_menu = true;
    s.can_receive_invitation = true;
    s.friends_known = true;
    s.friends = {{"2", "SauloB", true, true, true, 0, false, "options", ""},
                 {"3", "Busy", true, true, false, 0, false, "story", "busy"},
                 {"4", "Launcher", true, false, false, 0, false, "unknown", "not_in_game"},
                 {"5", "Away", false, false, false, 0, false, "offline", "offline"}};
    return s;
}

// The host alone in its open room: the game's room screen.
online::MenuSnapshot InRoom() {
    online::MenuSnapshot s = InMenu();
    s.in_room = s.owner = true;
    s.members = 1;
    s.invite_mode = 1;
    s.matchmaking = true;
    return s;
}

void Shortcut() {
    online::MenuSnapshot s = InRoom();
    CHECK(menu::InviteShortcut(s) && menu::RoomPrompt(s) == "Invite Friend");
    CHECK(!menu::InviteShortcut(InMenu()) && menu::RoomPrompt(InMenu()).empty()); // the Make / Search screen
    online::MenuSnapshot off = s;
    off.service = MenuService::kOff;
    CHECK(!menu::InviteShortcut(off));
    online::MenuSnapshot connecting = s;
    connecting.service = MenuService::kConnecting;
    CHECK(!menu::InviteShortcut(connecting));
    online::MenuSnapshot guest = s;
    guest.owner = false;
    guest.members = 2;
    CHECK(!menu::InviteShortcut(guest));
    online::MenuSnapshot full = s;
    full.members = 2;
    CHECK(!menu::InviteShortcut(full) && menu::RoomPrompt(full).empty());
    online::MenuSnapshot playing = s;
    playing.in_match = true;
    CHECK(!menu::InviteShortcut(playing) && menu::RoomPrompt(playing).empty());
    online::MenuSnapshot sent = s;
    sent.sent = SentState::kInvited;
    sent.sent_name = "SauloB";
    CHECK(!menu::InviteShortcut(sent) && menu::RoomPrompt(sent) == "SauloB invited");
    sent.sent = SentState::kConnecting;
    CHECK(menu::RoomPrompt(sent) == "Waiting for SauloB to finish setup");
    sent.in_room = false;
    CHECK(menu::RoomPrompt(sent) == "Waiting for SauloB to finish setup");
    online::MenuSnapshot joined = s;
    joined.sent = SentState::kConnecting;
    joined.sent_name = "SauloB";
    joined.members = 2;
    joined.others = {{"SauloB", false}};
    CHECK(menu::RoomPrompt(joined) == "SauloB is joining");
    joined.others = {{"SauloB", true}};
    CHECK(menu::RoomPrompt(joined) == "Connecting...");
    // An accepted incoming invitation hides the shortcut even before any room exists.
    online::MenuSnapshot joining = s;
    joining.joining = true;
    joining.joining_name = "SauloA";
    joining.in_room = false;
    CHECK(!menu::InviteShortcut(joining) && menu::RoomPrompt(joining) == "Joining SauloA");
    joining.in_room = true;
    CHECK(!menu::InviteShortcut(joining) && menu::RoomPrompt(joining) == "Connecting...");
    online::MenuSnapshot joining_outside = InMenu();
    joining_outside.matchmaking = true;
    joining_outside.invite_mode = 0;
    joining_outside.joining = true;
    CHECK(!menu::InviteShortcut(joining_outside) && !menu::CanTakeInvite(joining_outside));
    // Ranked and Casual keep the shortcut while their temporary room waits; the Friend Match host alone in its room
    // screen offers it too, and a guest or a connected opponent does not.
    online::MenuSnapshot ranked = s;
    ranked.mode = 0;
    ranked.invite_mode = 0;
    CHECK(menu::InviteShortcut(ranked) && menu::RoomPrompt(ranked) == "Invite Friend");
    online::MenuSnapshot casual = s;
    casual.mode = 1;
    casual.invite_mode = 1;
    CHECK(menu::InviteShortcut(casual));
    online::MenuSnapshot friend_mode = s;
    friend_mode.mode = 2;
    friend_mode.invite_mode = 2;
    friend_mode.matchmaking = false;
    CHECK(!menu::InviteShortcut(friend_mode) && menu::RoomPrompt(friend_mode).empty());
    Script friend_api;
    friend_api.snap = friend_mode;
    menu::OnlineMenu friend_menu(friend_api);
    CHECK(friend_menu.Feed(menu::kTriangle, 1.0) == menu::kTriangle && !friend_menu.Captures());
    friend_mode.room_screen = true;
    CHECK(menu::InviteShortcut(friend_mode) && menu::RoomPrompt(friend_mode) == "Invite Friend");
    friend_api.snap = friend_mode;
    friend_menu.Feed(0, 1.1);
    CHECK(friend_menu.Feed(menu::kTriangle, 1.2) == 0 && friend_menu.page() == menu::Page::kPicker);
    friend_api.snap.room_screen = false;
    friend_menu.Feed(0, 1.3);
    CHECK(!friend_menu.Captures() && friend_api.invited.empty());
    friend_mode.owner = false;
    CHECK(!menu::InviteShortcut(friend_mode));
    friend_mode.owner = true;
    friend_mode.members = 2;
    friend_mode.others = {{"SauloB", false}};
    CHECK(!menu::InviteShortcut(friend_mode) && menu::RoomPrompt(friend_mode) == "SauloB is joining");
    friend_mode.others = {{"SauloB", true}};
    CHECK(menu::RoomPrompt(friend_mode) == "Preparing...");
    friend_mode.others.clear();
    CHECK(!menu::InviteShortcut(friend_mode) && menu::RoomPrompt(friend_mode).empty());
    // Nothing to take without an invitation; a full room is never interrupted, not even while waiting.
    online::MenuSnapshot searching = InMenu();
    CHECK(!menu::CanTakeInvite(searching));
    searching.incoming = {{"inv1", "1", "SauloA", 7}};
    CHECK(menu::CanTakeInvite(searching));
    searching.in_room = true;
    searching.members = 2;
    CHECK(!menu::CanTakeInvite(searching));
    // Before matchmaking: the native Online menu with Ranked or Casual highlighted never offers the shortcut.
    online::MenuSnapshot pre = InMenu();
    pre.native_menu = true;
    pre.invite_mode = 0;
    CHECK(!menu::InviteShortcut(pre));
    pre.invite_mode = 1;
    CHECK(!menu::InviteShortcut(pre));
    pre.invite_mode = -1;
    CHECK(!menu::InviteShortcut(pre));
    // The shortcut appears only once Ranked/Casual matchmaking reaches the native Waiting screen, and stays
    // through its temporary-room gaps; Friend Match (no Ranked/Casual mode) never offers it.
    online::MenuSnapshot waiting = InMenu();
    waiting.matchmaking = true;
    waiting.online_menu = true;
    waiting.invite_mode = 1;
    CHECK(menu::InviteShortcut(waiting) && menu::RoomPrompt(waiting) == "Invite Friend");
    waiting.invite_mode = 0;
    CHECK(menu::InviteShortcut(waiting));
    waiting.invite_mode = -1;
    CHECK(!menu::InviteShortcut(waiting));
    waiting.invite_mode = 1;
    waiting.members = 2;
    waiting.in_room = true;
    CHECK(!menu::InviteShortcut(waiting)); // an opponent has joined
    // A guest joined to another host never offers the shortcut, even alone in the room.
    waiting.members = 1;
    waiting.owner = false;
    CHECK(!menu::InviteShortcut(waiting));
    waiting.owner = true;
    CHECK(menu::InviteShortcut(waiting)); // the host alone is eligible
    online::MenuSnapshot gap = InMenu();
    gap.matchmaking = true;
    gap.invite_mode = 1;
    gap.sent_name = "SauloB";
    gap.sent = SentState::kInvited;
    CHECK(menu::RoomPrompt(gap) == "SauloB invited"); // the status survives the temporary-room gap
}

void Picker() {
    Script api;
    api.snap = InMenu();
    menu::OnlineMenu m(api);
    CHECK(m.Feed(menu::kTriangle, 0) == menu::kTriangle && m.page() == menu::Page::kNone); // not the room screen
    api.snap = InRoom();
    CHECK(m.Feed(menu::kCross, 0) == menu::kCross); // nothing open: the game keeps its buttons
    CHECK(m.Feed(0, 0) == 0);
    CHECK(m.Feed(menu::kTriangle, 0.1) == 0 && m.page() == menu::Page::kPicker && m.Captures());
    CHECK(api.invited.empty());
    const std::vector<menu::Row> rows = m.Rows();
    CHECK(rows.size() == 5 && rows[0].text == "SauloB    Available - Options" && rows[0].selectable);
    CHECK(!rows[1].selectable && !rows[2].selectable && !rows[3].selectable && rows[4].text == "Back");
    CHECK(rows[1].text == "Busy    Playing - Story Mode");
    CHECK(rows[2].text == "Launcher    Unavailable - Not in game" && rows[3].text == "Away    Offline");
    CHECK(m.Feed(menu::kTriangle, 0.2) == 0 && m.Feed(menu::kCircle, 0.3) == 0 && m.page() == menu::Page::kNone);
    CHECK(api.invited.empty() && api.answers.empty()); // opening and closing invite nobody
    CHECK(m.Feed(menu::kCircle, 0.4) == 0);
    m.Feed(0, 0.5);
    m.Feed(menu::kTriangle, 0.6);
    m.Feed(0, 0.7);
    m.Feed(menu::kDown, 0.8); // only selectable rows: SauloB, Back
    CHECK(m.cursor() == 4);
    m.Feed(0, 0.9);
    m.Feed(menu::kDown, 1.0);
    CHECK(m.cursor() == 0);
    m.Feed(0, 1.1);
    api.accept_invites = false;
    m.Feed(menu::kCross, 1.2);
    CHECK(api.invited.size() == 1 && api.invited[0] == "2:SauloB" && m.page() == menu::Page::kPicker);
    api.accept_invites = true;
    m.Feed(0, 1.3);
    m.Feed(menu::kCross, 1.4);
    CHECK(api.invited.size() == 2 && m.page() == menu::Page::kNone);
    // The picker survives the host/search transitions and closes when Online is left.
    m.Feed(0, 1.5);
    m.Feed(menu::kTriangle, 1.6);
    api.snap.in_room = false;
    CHECK(m.Feed(0, 1.7) == 0 && m.page() == menu::Page::kPicker);
    // An accepted incoming invitation or an opponent taking the seat closes it at once.
    api.snap.joining = true;
    CHECK(m.Feed(0, 1.75) == 0 && m.page() == menu::Page::kNone);
    api.snap = InRoom();
    m.Feed(0, 1.76);
    m.Feed(menu::kTriangle, 1.77);
    CHECK(m.page() == menu::Page::kPicker);
    api.snap.members = 2;
    CHECK(m.Feed(0, 1.78) == 0 && m.page() == menu::Page::kNone);
    api.snap.online_menu = false;
    api.snap.matchmaking = false;
    api.snap.invite_mode = -1;
    CHECK(m.Feed(0, 1.8) == 0 && m.page() == menu::Page::kNone);
    api.snap = InRoom();
    api.snap.friends.clear();
    m.Feed(menu::kTriangle, 2.0);
    CHECK(m.Rows().size() == 2 && m.Rows()[0].text == "No friends added.");
    api.snap.friends = InRoom().friends;
    api.snap.friends[0].available = false;
    api.snap.friends[0].activity = "results";
    m.Feed(0, 2.1);
    CHECK(m.Rows().size() == 6 && m.Rows()[0].text == "No friends available to invite.");
    CHECK(m.Rows()[1].text == "SauloB    Busy - Results" && !m.Rows()[1].selectable);
    const size_t prior = api.invited.size();
    m.Feed(menu::kCross, 2.2);
    CHECK(api.invited.size() == prior);
}

void Incoming() {
    Script api;
    api.snap = InMenu();
    api.snap.incoming = {{"inv1", "1", "SauloA", 7, 0}};
    menu::OnlineMenu m(api);
    online::MenuSnapshot playing = api.snap;
    playing.in_room = playing.in_match = true;
    api.snap = playing;
    CHECK(m.Feed(menu::kCross, 0) == menu::kCross && m.page() == menu::Page::kNone); // never over a match
    api.snap = InMenu();
    api.snap.online_menu = false;
    api.snap.incoming = {{"inv1", "1", "SauloA", 7, 0}};
    CHECK(m.Feed(menu::kCross, 0.1) == 0 && m.page() == menu::Page::kIncoming && m.Title() == "Multiplayer Invitation");
    CHECK(m.Rows()[0].text == "SauloA invited you to a Ranked Match.");
    CHECK(m.Rows()[1].text == "Accepting will take you directly to the match.");
    CHECK(api.answers.empty()); // the held Cross does not answer
    m.Feed(0, 0.2);
    m.Feed(menu::kCross, 0.3);
    CHECK(api.answers.size() == 1 && api.answers[0] == "inv1:yes" && m.page() == menu::Page::kNone);
    CHECK(m.Feed(0, 0.21) == 0 && m.page() == menu::Page::kNone); // the answered invitation does not reopen
    api.snap.incoming.clear();
    CHECK(m.Feed(menu::kCross, 0.35) == menu::kCross); // no popup: the game keeps its press
    CHECK(m.Feed(0, 0.36) == 0);
    CHECK(m.Feed(menu::kCross, 0.37) == menu::kCross);
    // Circle declines; an invitation that ends closes its prompt with no answer.
    Script other;
    other.snap = InMenu();
    other.snap.incoming = {{"inv2", "1", "SauloA", 8}};
    menu::OnlineMenu n(other);
    n.Feed(0, 0);
    n.Feed(menu::kCircle, 0.1);
    CHECK(other.answers.size() == 1 && other.answers[0] == "inv2:no");
    other.snap.incoming.clear();
    CHECK(n.Feed(menu::kCircle, 0.15) == 0);
    other.snap.incoming = {{"inv3", "1", "SauloA", 9}};
    n.Feed(0, 0.2);
    CHECK(n.page() == menu::Page::kIncoming);
    other.snap.ranked_matchmaking = true; // Ranked matchmaking may be invited into: the prompt stays
    other.snap.matchmaking = true;
    n.Feed(0, 0.25);
    CHECK(n.page() == menu::Page::kIncoming);
    other.snap.incoming.clear();
    n.Feed(0, 0.3);
    CHECK(n.page() == menu::Page::kNone && other.answers.size() == 1);
    other.snap.incoming = {{"inv4", "1", "SauloA", 10, 1}};
    other.snap.can_receive_invitation = false;
    CHECK(n.Feed(menu::kCross, 0.4) == menu::kCross && n.page() == menu::Page::kNone);
}

// The game's Search opens its friend list: friends waiting in a joinable room can be picked; Back cancels the search.
void RoomPicker() {
    Script api;
    api.snap = InMenu();
    api.snap.friends[0].room = 4098;
    api.snap.friends[0].joinable = true;
    api.snap.choosing_room = true;
    menu::OnlineMenu m(api);
    CHECK(m.Feed(menu::kCross, 0) == 0 && m.page() == menu::Page::kRoomPicker && m.Title() == "Join a Friend's Room");
    CHECK(m.Rows().size() >= 2 && m.Rows()[0].text == "SauloB    Waiting in a room" && m.Rows()[0].selectable &&
          !m.Rows()[1].selectable);
    CHECK(api.chosen.empty()); // the Cross that chose Search picks nothing
    m.Feed(0, 0.1);
    m.Feed(menu::kCross, 0.2);
    CHECK(api.chosen.size() == 1 && api.chosen[0] == "2:SauloB" && m.page() == menu::Page::kNone);
    api.snap.choosing_room = true;
    m.Feed(0, 0.3);
    m.Feed(menu::kCircle, 0.4);
    CHECK(api.chosen.size() == 2 && api.chosen[1] == ":");
    api.snap.friends[0].joinable = false;
    m.Feed(0, 0.5);
    CHECK(m.Rows()[0].text.find("No friends are waiting") == std::string::npos && !m.Rows()[0].selectable);
    api.snap.friends.clear();
    m.Feed(0, 0.6);
    CHECK(m.Rows()[0].text.find("No friends are waiting in a room") == 0);
}

void NativeSelectionFlow() {
    for (int state = 1; state <= 17; ++state) CHECK(online::NativeFriendRoomScreen(state, 3) == (state == 9));
    CHECK(!online::NativeFriendRoomScreen(9, 4) && !online::NativeFriendRoomScreen(9, 6));
    online::NativeSelectionState sel;
    CHECK(!sel.active && !sel.prematch_eligible() && !sel.invite_eligible() && sel.committed_mode == -1);
    // Ranked: loading -> Character Select -> Stage Select -> back to Character Select -> Stage Select -> Waiting -> Match.
    CHECK(sel.Update(6, 6, true));
    CHECK(sel.screen == online::SelectionScreen::kLoading && sel.committed_mode == 0 && !sel.prematch_eligible());
    CHECK(sel.Update(10, 6, true));
    CHECK(sel.screen == online::SelectionScreen::kCharacterSelect && sel.prematch_eligible() && sel.invite_eligible());
    CHECK(!sel.Update(10, 6, true));
    CHECK(sel.Update(11, 6, true));
    CHECK(sel.screen == online::SelectionScreen::kStageSelect && sel.prematch_eligible() && sel.invite_eligible());
    CHECK(sel.Update(10, 6, true));
    CHECK(sel.screen == online::SelectionScreen::kCharacterSelect && sel.prematch_eligible());
    CHECK(sel.Update(11, 6, true));
    CHECK(sel.Update(13, 6, true));
    CHECK(sel.screen == online::SelectionScreen::kWaiting && !sel.prematch_eligible() && sel.waiting_eligible() &&
          sel.invite_eligible());
    CHECK(sel.Update(14, 6, true));
    CHECK(sel.screen == online::SelectionScreen::kPreparing && !sel.invite_eligible());
    // Cancel from selection clears committed mode and eligibility.
    CHECK(sel.Update(10, 7, true));
    CHECK(sel.committed_mode == 1 && sel.prematch_eligible());
    CHECK(sel.Update(15, 7, true));
    CHECK(sel.committed_mode == -1 && !sel.invite_eligible());
    // Local Colosseum, Friend Match and Babel are never eligible.
    CHECK(sel.Update(11, 4, false));
    CHECK(sel.screen == online::SelectionScreen::kLocalColosseum && !sel.invite_eligible() && sel.committed_mode == -1);
    CHECK(sel.Update(11, 5, false));
    CHECK(sel.screen == online::SelectionScreen::kFriendMatch && !sel.invite_eligible() && sel.committed_mode == -1);
    CHECK(sel.Update(10, 0, false));
    CHECK(sel.screen == online::SelectionScreen::kBabel && !sel.invite_eligible() && sel.committed_mode == -1);
    sel.Reset();
    CHECK(!sel.active && !sel.invite_eligible());
}

void NativeTransitions() {
    // matchingTask (4) and puzzleSettingTask (13) alternate two raw states for the same Waiting flow.
    CHECK(!online::NativeScreenChanged(6, -1, 0, 6, -1, 0));
    CHECK(online::NativeScreenChanged(6, -1, 0, 5, -1, 0));
    CHECK(online::NativeScreenChanged(6, -1, 0, 6, 2, 0));
    CHECK(online::NativeScreenChanged(6, -1, 0, 6, -1, 1));
    // The effective screen is the freshest highest-priority source: matchmaking never overrides an established
    // selection/preparation, and a stale higher source gives way.
    uint64_t seen[online::kActivitySourceCount] = {};
    CHECK(online::EffectiveActivitySource(seen, 1000) == -1);
    seen[int(online::ActivitySource::kMatching)] = 1000;
    seen[int(online::ActivitySource::kSelection)] = 1000;
    CHECK(online::EffectiveActivitySource(seen, 1200) == int(online::ActivitySource::kSelection));
    seen[int(online::ActivitySource::kTitle)] = 1000;
    CHECK(online::EffectiveActivitySource(seen, 1200) == int(online::ActivitySource::kTitle));
    seen[int(online::ActivitySource::kGameplay)] = 1000;
    CHECK(online::EffectiveActivitySource(seen, 1200) == int(online::ActivitySource::kGameplay));
    seen[int(online::ActivitySource::kScene)] = 1000;
    CHECK(online::EffectiveActivitySource(seen, 1200) == int(online::ActivitySource::kScene));
    CHECK(online::EffectiveActivitySource(seen, 1700) == -1);
    seen[int(online::ActivitySource::kMatching)] = 1650;
    seen[int(online::ActivitySource::kSelection)] = 1651;
    CHECK(online::EffectiveActivitySource(seen, 1700) == int(online::ActivitySource::kSelection));
}

void Notes() {
    Script api;
    api.snap = InMenu();
    menu::OnlineMenu m(api);
    api.snap.note = "SauloB invited";
    api.snap.note_seq = 1;
    m.Feed(0, 10.0);
    CHECK(m.Note() == "SauloB invited");
    m.Feed(0, 13.9);
    CHECK(m.Note() == "SauloB invited");
    m.Feed(0, 14.1);
    CHECK(m.Note().empty());
}

} // namespace

int main() {
    Shortcut();
    Picker();
    Incoming();
    RoomPicker();
    NativeSelectionFlow();
    NativeTransitions();
    Notes();
    std::printf("online menu tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
