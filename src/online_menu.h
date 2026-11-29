// The in-game Online overlay as a model (El Chavo Kart's online_menu.h, adapted): the corner status, the Invite Friend
// shortcut, the friend picker and the invitation prompt. Pure (no ImGui, no guest memory), so it runs headless.
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "runtime_online.h"

namespace cfb::menu {

// PS4 pad bits the overlay reads.
inline constexpr uint32_t kUp = 0x10, kDown = 0x40, kTriangle = 0x1000, kCircle = 0x2000, kCross = 0x4000;
inline constexpr double kNoteSeconds = 4.0;

class Api {
public:
    virtual ~Api() = default;
    virtual online::MenuSnapshot Snapshot() = 0;
    virtual bool Invite(const std::string& account, const std::string& name) = 0;
    virtual void Answer(const std::string& invitation, bool accept) = 0;
    virtual void ChooseRoom(const std::string& account, const std::string& name) = 0;
};

// Only on the game's room screen (Puzzle / Character / Stage Select, "Waiting for player 2"): the host alone in its open
// room, connected, with nobody invited yet. The room state is the port's own Matching2 view of the game's requests.
inline bool InviteShortcut(const online::MenuSnapshot& s) {
    if (s.service != online::MenuService::kOnline || !s.online_menu || s.in_match) return false;
    return s.in_room && s.owner && s.members == 1 && s.sent == online::SentState::kNone;
}

// An invitation is offered only where taking it interrupts nothing: in the Online menu, outside any room.
inline bool CanTakeInvite(const online::MenuSnapshot& s) {
    return s.service == online::MenuService::kOnline && s.online_menu && !s.in_room && s.joining_name.empty() &&
           !s.incoming.empty();
}

inline std::string FriendStatus(const online::MenuFriend& f) {
    if (f.available) return "Available";
    if (f.in_game) return "Unavailable";
    return f.online ? "Not in the game" : "Offline";
}

// The bottom-right prompt beside the game's own Confirm and Return: the shortcut, or who was invited.
inline std::string RoomPrompt(const online::MenuSnapshot& s) {
    if (InviteShortcut(s)) return "Invite Friend";
    if (!s.online_menu || !s.in_room || s.in_match || s.sent_name.empty()) return {};
    switch (s.sent) {
    case online::SentState::kWaitingForHost:
    case online::SentState::kInvited: return s.sent_name + " invited";
    case online::SentState::kConnecting: return s.sent_name + " is joining";
    default: return {};
    }
}

enum class Page { kNone, kPicker, kIncoming, kRoomPicker };

struct Row {
    std::string text;
    bool selectable = false;
};

class OnlineMenu {
public:
    explicit OnlineMenu(Api& api) : api_(api) {}

    // One pad sample of the local player (game thread): returns the buttons the game may see. While a page is open
    // the game sees nothing; the shortcut's own press never reaches it either.
    uint32_t Feed(uint32_t buttons, double now) {
        snap_ = api_.Snapshot();
        now_ = now;
        if (snap_.note_seq != note_seq_) {
            note_seq_ = snap_.note_seq;
            note_ = snap_.note;
            note_until_ = now + kNoteSeconds;
        }
        const uint32_t pressed = buttons & ~held_;
        held_ = buttons;
        // A page that opens by itself never takes the press that was already under way (the Cross that chose Search).
        if (page_ == Page::kNone && (snap_.choosing_room || CanTakeInvite(snap_))) {
            Open(snap_.choosing_room ? Page::kRoomPicker : Page::kIncoming);
            return 0;
        }
        if (page_ == Page::kNone && (pressed & kTriangle) && InviteShortcut(snap_)) {
            Open(Page::kPicker);
            return buttons & ~kTriangle;
        }
        if (page_ == Page::kNone) return buttons;
        Validate();
        if (page_ == Page::kNone) return 0;
        if (pressed & kUp) Move(-1);
        if (pressed & kDown) Move(1);
        if (pressed & kCross) Activate();
        else if (pressed & kCircle) Back();
        return 0;
    }

    bool Captures() const { return page_ != Page::kNone; }
    Page page() const { return page_; }
    int cursor() const { return cursor_; }
    const online::MenuSnapshot& snapshot() const { return snap_; }

    std::string Title() const {
        return page_ == Page::kPicker       ? "Invite Friend"
               : page_ == Page::kIncoming   ? "Multiplayer Invitation"
               : page_ == Page::kRoomPicker ? "Join a Friend's Room"
                                            : "";
    }

    std::vector<Row> Rows() const {
        std::vector<Row> rows;
        if (page_ == Page::kPicker) {
            for (const online::MenuFriend& f : Friends()) rows.push_back({f.name + "    " + FriendStatus(f), f.available});
            if (rows.empty()) {
                rows.push_back({snap_.friends_known ? "No friends to invite. Add friends on the launcher's Online page."
                                                    : "Connecting to the online service",
                                false});
            }
            rows.push_back({"Back", true});
        } else if (page_ == Page::kRoomPicker) {
            for (const online::MenuFriend& f : RoomFriends())
                rows.push_back({f.name + "    " + (f.joinable ? std::string("Waiting in a room") : FriendStatus(f)), f.joinable});
            if (rows.empty()) rows.push_back({"No friends are waiting in a room. Friends who use Make appear here.", false});
            rows.push_back({"Back", true});
        } else if (page_ == Page::kIncoming && invitation_.has_value()) {
            rows.push_back({invitation_->name + " invited you to a match", false});
            rows.push_back({"Accept", true});
            rows.push_back({"Decline", true});
        }
        return rows;
    }

    std::string Note() const { return now_ < note_until_ ? note_ : std::string(); }

private:
    // Friends with a room to join first.
    std::vector<online::MenuFriend> RoomFriends() const {
        std::vector<online::MenuFriend> list = snap_.friends;
        std::stable_sort(list.begin(), list.end(), [](const online::MenuFriend& a, const online::MenuFriend& b) {
            return a.joinable != b.joinable ? a.joinable : a.in_game > b.in_game;
        });
        return list;
    }

    // Friends who can be invited first; a stranger is never listed.
    std::vector<online::MenuFriend> Friends() const {
        std::vector<online::MenuFriend> list = snap_.friends;
        std::stable_sort(list.begin(), list.end(), [](const online::MenuFriend& a, const online::MenuFriend& b) {
            return a.available != b.available ? a.available : a.in_game > b.in_game;
        });
        return list;
    }

    void Open(Page page) {
        page_ = page;
        invitation_.reset();
        if (page == Page::kIncoming) invitation_ = snap_.incoming.front();
        cursor_ = 0;
        Settle(1);
    }

    void Close() {
        page_ = Page::kNone;
        invitation_.reset();
    }

    // A page whose reason went away closes: the invitation ended, the service or the menu was left.
    void Validate() {
        if (page_ == Page::kIncoming) {
            const bool still = invitation_ && std::any_of(snap_.incoming.begin(), snap_.incoming.end(),
                                                          [&](const online::MenuIncoming& i) {
                                                              return i.invitation == invitation_->invitation;
                                                          });
            if (!still || !snap_.online_menu || snap_.in_room) Close();
        } else if (page_ == Page::kPicker && (!InviteShortcut(snap_) && snap_.sent == online::SentState::kNone)) {
            Close();
        } else if (page_ == Page::kRoomPicker && !snap_.choosing_room) {
            Close();
        }
    }

    void Settle(int direction) {
        const std::vector<Row> rows = Rows();
        if (rows.empty()) return;
        cursor_ = std::clamp(cursor_, 0, int(rows.size()) - 1);
        for (size_t step = 0; step < rows.size() && !rows[size_t(cursor_)].selectable; ++step)
            cursor_ = (cursor_ + direction + int(rows.size())) % int(rows.size());
    }

    void Move(int delta) {
        const std::vector<Row> rows = Rows();
        if (rows.empty()) return;
        cursor_ = (cursor_ + delta + int(rows.size())) % int(rows.size());
        Settle(delta);
    }

    void Activate() {
        const std::vector<Row> rows = Rows();
        if (cursor_ < 0 || cursor_ >= int(rows.size()) || !rows[size_t(cursor_)].selectable) return;
        if (page_ == Page::kPicker) {
            if (cursor_ == int(rows.size()) - 1) {
                Close();
                return;
            }
            const online::MenuFriend chosen = Friends()[size_t(cursor_)];
            if (api_.Invite(chosen.account, chosen.name)) Close();
        } else if (page_ == Page::kRoomPicker) {
            if (cursor_ == int(rows.size()) - 1) {
                api_.ChooseRoom("", "");
            } else {
                const online::MenuFriend chosen = RoomFriends()[size_t(cursor_)];
                api_.ChooseRoom(chosen.account, chosen.name);
            }
            Close();
        } else if (page_ == Page::kIncoming && invitation_) {
            api_.Answer(invitation_->invitation, cursor_ == 1);
            Close();
        }
    }

    void Back() {
        if (page_ == Page::kIncoming && invitation_) api_.Answer(invitation_->invitation, false);
        if (page_ == Page::kRoomPicker) api_.ChooseRoom("", "");
        Close();
    }

    Api& api_;
    online::MenuSnapshot snap_;
    Page page_ = Page::kNone;
    std::optional<online::MenuIncoming> invitation_;
    int cursor_ = 0;
    uint32_t held_ = 0;
    double now_ = 0, note_until_ = 0;
    uint64_t note_seq_ = 0;
    std::string note_;
};

} // namespace cfb::menu
