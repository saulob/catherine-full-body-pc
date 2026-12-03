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

// Only while Ranked or Casual matchmaking is running and the local player is the room's owner alone, or the host alone
// on the final native Friend Match room screen. Never while joining an accepted invitation, for a guest joined to
// another host, a host with a guest, a full room, a match or results.
inline bool InviteShortcut(const online::MenuSnapshot& s) {
    if (s.service != online::MenuService::kOnline || s.in_match || s.invite_mode < 0 || s.joining) return false;
    if (s.invite_mode == 2 ? !(s.in_room && s.room_screen) : !s.matchmaking) return false;
    if (s.in_room && (!s.owner || s.members >= 2)) return false;
    return s.sent == online::SentState::kNone;
}

// An invitation is offered only where taking it does not interrupt a match: in the Online menu, outside a room or
// while waiting for an opponent.
inline bool CanTakeInvite(const online::MenuSnapshot& s) {
    return s.service == online::MenuService::kOnline && s.can_receive_invitation && !s.in_match && !s.joining &&
           !s.incoming.empty() && s.joining_name.empty() && !(s.in_room && s.members >= 2);
}

inline std::string FriendStatus(const online::MenuFriend& f) {
    if (!f.online) return "Offline";
    if (!f.in_game) return "Unavailable - Not in game";
    if (f.availability_reason == "version_mismatch") return "Incompatible - Game build";
    if (f.availability_reason == "protocol") return "Incompatible - Online version";
    if (f.availability_reason == "dlc") return "Incompatible - DLC setting";
    if (f.availability_reason == "gameplay_rate") return "Incompatible - Frame rate";
    const auto& a = f.activity;
    if (f.available) {
        if (a == "main_menu") return "Available - Main Menu";
        if (a == "mode_select") return "Available - Mode selection";
        if (a == "online_menu") return "Available - Online Menu";
        if (a == "options") return "Available - Options";
        if (a == "ranking") return "Available - Ranking";
        if (a == "waiting") return "Available - Waiting for opponent";
        return "Available";
    }
    if (a == "loading") return "Busy - Loading";
    if (a == "preparing") return "Busy - Match preparation";
    if (a == "saving") return "Busy - Saving";
    if (a == "results") return "Busy - Results";
    if (a == "story") return "Playing - Story Mode";
    if (a == "babel") return "Playing - Babel";
    if (a == "colosseum") return "Playing - Colosseum";
    if (a == "versus_ranked") return "Playing - Ranked Match";
    if (a == "versus_casual") return "Playing - Casual Match";
    if (a == "versus_private") return "Playing - Friend Match";
    return f.availability_reason == "busy" ? "Busy" : "Unavailable - Status unknown";
}

inline const char* InviteModeName(int mode) {
    return mode == 0 ? "Ranked Match" : mode == 1 ? "Casual Match" : mode == 2 ? "Friend Match" : "match";
}

// The bottom-right prompt beside the game's own Confirm and Return: the shortcut, or who was invited and how far the
// directed join has got.
inline std::string RoomPrompt(const online::MenuSnapshot& s) {
    if (InviteShortcut(s)) return "Invite Friend";
    if (!(s.online_menu || s.native_menu || s.room_screen)) return {};
    if (s.in_match && !s.room_screen) return {};
    if (s.room_screen && !s.others.empty()) {
        const auto& other = s.others.front();
        if (other.second) return "Preparing...";
        return s.owner ? other.first + " is joining" : "Connecting...";
    }
    const bool linked = !s.others.empty() && s.others.front().second;
    if (s.joining) {
        if (s.joining_name.empty()) return {};
        return s.in_room ? "Connecting..." : "Joining " + s.joining_name;
    }
    if (s.sent_name.empty()) return {};
    switch (s.sent) {
    case online::SentState::kWaitingForHost: return s.sent_name + " will be invited";
    case online::SentState::kInvited: return s.sent_name + " invited";
    case online::SentState::kConnecting:
        if (s.in_room && s.members >= 2) return linked ? "Connecting..." : s.sent_name + " is joining";
        return "Waiting for " + s.sent_name + " to finish setup";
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
        suppressed_ &= buttons;
        if (!answered_.empty() && std::none_of(snap_.incoming.begin(), snap_.incoming.end(),
                                                [&](const online::MenuIncoming& i) { return i.invitation == answered_; }))
            answered_.clear();
        // A page that opens by itself never takes the press that was already under way (the Cross that chose Search).
        if (page_ == Page::kNone && (snap_.choosing_room || CanTakeInvite(snap_))) {
            if (snap_.choosing_room) Open(Page::kRoomPicker);
            else if (std::any_of(snap_.incoming.begin(), snap_.incoming.end(),
                                 [&](const online::MenuIncoming& i) { return i.invitation != answered_; }))
                Open(Page::kIncoming);
            else return buttons & ~suppressed_;
            return 0;
        }
        if (page_ == Page::kNone && (pressed & kTriangle) && InviteShortcut(snap_)) {
            Open(Page::kPicker);
            return buttons & ~kTriangle;
        }
        if (page_ == Page::kNone) return buttons & ~suppressed_;
        Validate();
        suppressed_ |= buttons;
        if (page_ == Page::kNone) return 0;
        if (page_ == Page::kIncoming) {
            if (pressed & kCircle) Back();
            else if (pressed & kCross) {
                answered_ = invitation_->invitation;
                api_.Answer(invitation_->invitation, true);
                Close();
            }
            return 0;
        }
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
                rows.push_back({snap_.friends_known ? "No friends added." : "Connecting to the online service",
                                false});
            } else if (std::none_of(rows.begin(), rows.end(), [](const Row& row) { return row.selectable; })) {
                rows.insert(rows.begin(), {"No friends available to invite.", false});
            }
            rows.push_back({"Back", true});
        } else if (page_ == Page::kRoomPicker) {
            for (const online::MenuFriend& f : RoomFriends())
                rows.push_back({f.name + "    " + (f.joinable ? std::string("Waiting in a room") : FriendStatus(f)), f.joinable});
            if (rows.empty()) rows.push_back({"No friends are waiting in a room. Friends who use Make appear here.", false});
            rows.push_back({"Back", true});
        } else if (page_ == Page::kIncoming && invitation_.has_value()) {
            rows.push_back({invitation_->name + " invited you to a " + InviteModeName(invitation_->mode) + ".", false});
            rows.push_back({"Accepting will take you directly to the match.", false});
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
        if (page == Page::kIncoming)
            invitation_ = *std::find_if(snap_.incoming.begin(), snap_.incoming.end(),
                                        [&](const online::MenuIncoming& i) { return i.invitation != answered_; });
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
            if (!still || !CanTakeInvite(snap_)) Close();
        } else if (page_ == Page::kPicker && !InviteShortcut(snap_)) {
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
        }
    }

    void Back() {
        if (page_ == Page::kIncoming && invitation_) {
            answered_ = invitation_->invitation;
            api_.Answer(invitation_->invitation, false);
        }
        if (page_ == Page::kRoomPicker) api_.ChooseRoom("", "");
        Close();
    }

    Api& api_;
    online::MenuSnapshot snap_;
    Page page_ = Page::kNone;
    std::optional<online::MenuIncoming> invitation_;
    int cursor_ = 0;
    uint32_t held_ = 0;
    uint32_t suppressed_ = 0;
    double now_ = 0, note_until_ = 0;
    uint64_t note_seq_ = 0;
    std::string note_;
    std::string answered_;
};

} // namespace cfb::menu
