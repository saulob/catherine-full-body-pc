// Online play inside the game process: the settings, Matching2 (account-id variants) over the lobby, the game's
// DGRAM_P2P socket over net::PeerSocket and the match lifecycle. The C entry points are in runtime.h.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "net/addr.h"
#include "net/identity.h"
#include "net/json.h"
#include "net/online_config.h"
#include "net/peer_socket.h"

namespace cfb::online {

struct Settings {
    bool enabled = false;
    net::OnlineConfig config;
    net::Identity identity;
    std::string online_id; // the SceNpOnlineId the game and other players see
    std::string game;
    std::string build;  // "CUSA14836-1.00"
    std::string compat; // build, gameplay rate and DLC: only identical values meet (compat_key)
    bool engine_60 = false;
    bool dlc = false;
};

const Settings& settings();

// The game tells peers apart by IPv4 address alone, so each room member gets its own virtual address (member ids are
// 0x10..0x40), the same on every PC of the room and never a real endpoint.
inline constexpr uint32_t kPeerNet = 0x7F434600; // 127.67.70.0/24
inline constexpr uint16_t kPeerPort = 3658;
inline net::Endpoint peer_endpoint(uint16_t member) { return {kPeerNet | (member & 0xffu), kPeerPort}; }
inline uint16_t peer_member(const net::Endpoint& e) {
    return (e.ip & 0xffffff00u) == kPeerNet ? uint16_t(e.ip & 0xffu) : 0;
}

// Per-frame work on the thread that calls sceNpCheckCallback: lobby messages, the endpoint exchange and every Matching2
// callback.
void pump();
// Keeps the lobby link up from now on, started again when it drops.
void start_presence();
// The game is ending: leaves the room and closes the lobby link, waiting at most a second.
void leave_for_exit();
using ScoreReply = std::function<void(std::string, net::Json)>;
bool request_online_score(const char* op, net::Json body, ScoreReply done);
void match_result_recorded(uint32_t board, int64_t score, ScoreReply done);
extern "C" int runtime_online_native_match_started(int mode);
extern "C" void runtime_online_native_round_completed(int local_won);
extern "C" void runtime_online_native_match_completed(int local_won);
extern "C" void runtime_online_native_play_again(void);
extern "C" void runtime_online_native_ranked_completed(int local_won, int64_t score);
uintptr_t matching2_export(const std::string& symbol);
uintptr_t p2p_export(const std::string& symbol);
uintptr_t score_export(const std::string& symbol);

std::shared_ptr<net::PeerSocket> peer_socket();
struct UpnpView {
    bool working = false;
    bool mapped = false;
    net::Endpoint external;
};
UpnpView upnp_view();

// The room members the P2P socket may reach: added when Matching2 starts linking a member, removed when it leaves.
void p2p_set_member(uint16_t member, uint64_t account);
void p2p_forget_member(uint16_t member);
void p2p_begin_room(uint64_t room);
void p2p_end_room();
bool p2p_member_connected(uint16_t member);
// The guest image base, for diagnostics that name a native caller by image offset.
extern "C" uint64_t cfb_guest_image_base(void);
// The member's smoothed round trip on its link, -1 while unknown.
int p2p_rtt_ms(uint16_t member);
struct P2pTotals {
    uint64_t sent = 0, received = 0, resends = 0, dropped = 0;
};
P2pTotals p2p_totals();

// What the in-game Online overlay needs, as the lobby and the game's own Matching2 calls tell it: never an address,
// a room id or a key.
enum class MenuService { kOff, kConnecting, kOnline, kUnavailable };
struct MenuFriend {
    std::string account, name;
    bool online = false, in_game = false, available = false;
    uint64_t room = 0;     // the friend's room, when the lobby lets this player see it
    bool joinable = false; // a free seat in it for this player
    std::string activity, availability_reason;
};
struct MenuIncoming {
    std::string invitation, account, name;
    uint64_t gen = 0;
    int mode = -1; // 0 Ranked, 1 Casual, 2 Friend, -1 unknown
};
enum class SentState { kNone, kWaitingForHost, kInvited, kConnecting, kConnected };
struct MenuSnapshot {
    MenuService service = MenuService::kOff;
    bool online_menu = false; // the game started its Matching2 context and is not in a match
    bool can_receive_invitation = false;
    bool in_room = false, owner = false, in_match = false;
    int mode = -1; // the room's searchable int attribute 0x4d: 0 ranked, 1 casual, 2 friend, -1 none
    int invite_mode = -1; // -1: no Invite Friend; 0 Ranked; 1 Casual; 2 Friend
    bool matchmaking = false; // Ranked or Casual matchmaking is running, including its temporary-room gaps
    int native_state = -1, native_cursor = -1; // the verified native Online-menu screen and list cursor
    bool native_menu = false, native_waiting = false;
    bool room_screen = false; // the native Friend Match room setup (Puzzle / Character / Stage Select, OK)
    bool ranked_matchmaking = false; // retained for diagnostics: Ranked matchmaking is running
    int members = 0;
    bool invite_room = false; // our room is the hidden session of an invitation
    bool joining = false;     // an accepted incoming invitation is being joined, answer in flight included
    std::string sent_account, sent_name;
    int sent_mode = -1;
    SentState sent = SentState::kNone;
    std::string joining_name; // an accepted invitation the game's next room search joins
    int joining_mode = -1;    // 0 Ranked, 1 Casual, 2 Friend
    std::vector<std::pair<std::string, bool>> others; // the other player in our room, and whether its link is up
    bool friends_known = false;
    std::vector<MenuFriend> friends;
    std::vector<MenuIncoming> incoming;
    bool choosing_room = false; // the game's Search opened its friend list: pick whose room to join
    std::string note;  // the latest short notice ("SauloB invited")
    uint64_t note_seq = 0;
};
MenuSnapshot menu_snapshot();
// The friend the next room the game hosts is for: the room is created as a hidden session and the invitation follows
// once the lobby confirms it. In such a session already (alone, nobody invited), the invitation goes at once.
bool menu_invite(const std::string& account, const std::string& name);
void menu_answer(const std::string& invitation, bool accept);
extern "C" int runtime_online_native_join_mode();
extern "C" void runtime_online_native_join_begin(int mode);
// The friend whose room the game's Search joins (an empty account cancels); answers the game's Friend List dialog.
void menu_choose_room(const std::string& account, const std::string& name);
// Ends the game's requests older than 60 s at `now_ms` (net::now_ms clock); pump() does it every frame.
void expire_requests_at(uint64_t now_ms);

// One bounded line for bug reports ("Online session: ..."), logged at changes and at exit; no address, code or key.
void log_session_summary(const char* why);

} // namespace cfb::online
