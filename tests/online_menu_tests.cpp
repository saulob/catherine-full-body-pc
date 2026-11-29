// The in-game Online overlay's model (src/online_menu.h) against a scripted service: where the Invite Friend shortcut
// shows, what Triangle (Y) does there and nowhere else, the friend picker, the invitation prompt, input held from the
// game while a page is open, and the corner lines. No window, no network.
#include <cstdio>
#include <string>
#include <vector>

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
    s.friends_known = true;
    s.friends = {{"2", "SauloB", true, true, true}, {"3", "Busy", true, true, false}, {"4", "Launcher", true, false, false},
                 {"5", "Away", false, false, false}};
    return s;
}

// The host alone in its open room: the game's room screen.
online::MenuSnapshot InRoom() {
    online::MenuSnapshot s = InMenu();
    s.in_room = s.owner = true;
    s.members = 1;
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
    CHECK(menu::RoomPrompt(sent) == "SauloB is joining");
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
    CHECK(rows.size() == 5 && rows[0].text == "SauloB    Available" && rows[0].selectable);
    CHECK(!rows[1].selectable && !rows[2].selectable && !rows[3].selectable && rows[4].text == "Back");
    CHECK(rows[2].text == "Launcher    Not in the game" && rows[3].text == "Away    Offline");
    CHECK(m.Feed(menu::kTriangle, 0.2) == 0 && m.Feed(menu::kCircle, 0.3) == 0 && m.page() == menu::Page::kNone);
    CHECK(api.invited.empty() && api.answers.empty()); // opening and closing invite nobody
    CHECK(m.Feed(menu::kCircle, 0.4) == menu::kCircle);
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
    // Leaving the room closes the picker.
    m.Feed(0, 1.5);
    m.Feed(menu::kTriangle, 1.6);
    api.snap.in_room = false;
    CHECK(m.Feed(0, 1.7) == 0 && m.page() == menu::Page::kNone);
    // No friends: one line saying where to add them, then Back.
    api.snap = InRoom();
    api.snap.friends.clear();
    m.Feed(menu::kTriangle, 2.0);
    CHECK(m.Rows().size() == 2 && m.Rows()[0].text.find("Add friends on the launcher") != std::string::npos);
}

void Incoming() {
    Script api;
    api.snap = InMenu();
    api.snap.incoming = {{"inv1", "1", "SauloA", 7}};
    menu::OnlineMenu m(api);
    online::MenuSnapshot playing = api.snap;
    playing.in_room = playing.in_match = true;
    api.snap = playing;
    CHECK(m.Feed(menu::kCross, 0) == menu::kCross && m.page() == menu::Page::kNone); // never over a match
    api.snap = InMenu();
    api.snap.incoming = {{"inv1", "1", "SauloA", 7}};
    CHECK(m.Feed(menu::kCross, 0.1) == 0 && m.page() == menu::Page::kIncoming && m.Title() == "Multiplayer Invitation");
    CHECK(m.Rows()[0].text == "SauloA invited you to a match" && m.cursor() == 1);
    CHECK(api.answers.empty()); // the held Cross does not answer
    m.Feed(0, 0.2);
    m.Feed(menu::kCross, 0.3);
    CHECK(api.answers.size() == 1 && api.answers[0] == "inv1:yes" && m.page() == menu::Page::kNone);
    // Circle declines; an invitation that ends closes its prompt with no answer.
    Script other;
    other.snap = InMenu();
    other.snap.incoming = {{"inv2", "1", "SauloA", 8}};
    menu::OnlineMenu n(other);
    n.Feed(0, 0);
    n.Feed(menu::kCircle, 0.1);
    CHECK(other.answers.size() == 1 && other.answers[0] == "inv2:no");
    other.snap.incoming = {{"inv3", "1", "SauloA", 9}};
    n.Feed(0, 0.2);
    CHECK(n.page() == menu::Page::kIncoming);
    other.snap.incoming.clear();
    n.Feed(0, 0.3);
    CHECK(n.page() == menu::Page::kNone && other.answers.size() == 1);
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
    Notes();
    std::printf("online menu tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
