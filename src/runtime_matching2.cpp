// libSceNpMatching2 (account-id "A" variants) over the lobby. Offsets are the ones cvPS4Network writes in requests and
// reads in responses and events:
//   request callback (u16 ctx, u32 request, u16 event, i32 error, void* data, void* arg); opt = {callback @0, arg @8}
//   context callback (u16 ctx, u16 event, u8 cause, i32 error, void* arg): 0x6f01 start over, 0x6f02 started, 0x6f03 stopped
//   room callback (u16 ctx, u64 room, u16 event, void* data, void* arg)
// The game polls SignalingGetConnectionStatus itself (its signaling and room message callbacks are empty). Callbacks
// are made only from pump() (sceNpCheckCallback, every frame), never inside a Matching2 call or with our lock held.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string_view>
#include <utility>
#include <vector>
#include "game_timing.h"
#include "net/json.h"
#include "net/lobby_link.h"
#include "net/online_version.h"
#include "net/relay_frame.h"
#include "runtime_online.h"
#define CFB_SYSV __attribute__((sysv_abi))
namespace cfb::online {namespace {using net::Json;
using RequestCallback = void(CFB_SYSV*)(uint16_t, uint32_t, uint16_t, int32_t, const void*, void*);
using ContextCallback = void(CFB_SYSV*)(uint16_t, uint16_t, uint8_t, int32_t, void*);
using RoomCallback = void(CFB_SYSV*)(uint16_t, uint64_t, uint16_t, const void*, void*);
constexpr uint16_t kContextId = 1, kServerId = 1;
enum : uint16_t {
    kEvWorlds = 0x0002, kEvSetExternal = 0x0004, kEvLeave = 0x0103, kEvKick = 0x0105, kEvRoomMessage = 0x0108,
    kEvSetInternal = 0x0109, kEvSetMember = 0x010b, kEvGetMember = 0x010c, kEvPingInfo = 0x0e01,
    kEvRoomsExternalA = 0x7005, kEvUserInfoA = 0x7008, kEvCreateJoinA = 0x7101, kEvJoinA = 0x7102, kEvSearchA = 0x7106};
enum : uint16_t { kCtxStartOver = 0x6f01, kCtxStarted = 0x6f02, kCtxStopped = 0x6f03 };
enum : uint16_t {
    kRoomKicked = 0x1103, kRoomDestroyed = 0x1104, kRoomOwnerChanged = 0x1105, kRoomInternalUpdated = 0x1106,
    kRoomMemberJoinedA = 0x8101, kRoomMemberLeftA = 0x8102, kRoomMemberUpdatedA = 0x8107};
enum : int32_t { kSignalingPending = 1, kSignalingActive = 2 };
enum : uint8_t { kCauseLeave = 1, kCauseKicked = 2, kCauseServer = 4, kCauseMemberGone = 5, kCauseConnection = 7 };
constexpr uint32_t kFlagOwnerAutoGrant = 0x80000000, kFlagClosed = 0x40000000;
constexpr uint32_t kPlatformPs4 = 3;
constexpr uint16_t kModeAttr = 0x4d;
constexpr int32_t kRttCode = 1;
// Server errors the game tells apart (room gone, full, service unavailable, busy); the rest are ours.
constexpr int32_t kErrServiceDown = int32_t(0x80550d02), kErrBusy = int32_t(0x80550d03);
constexpr int32_t kErrNoRoom = int32_t(0x80550d13), kErrRoomGone = int32_t(0x80550d15), kErrFull = int32_t(0x80550d19);
constexpr int32_t kErrRefused = int32_t(0x80550ca2), kErrInvalid = int32_t(0x80550cb1), kErrNotStarted = int32_t(0x80550cb2);
constexpr int32_t kErrNoMember = int32_t(0x80550cb4);
constexpr uint64_t kEndpointWaitMs = 5000;
// STUN and UPnP get this long after the bind before we report anyway
constexpr uint64_t kEstablishWaitMs = 8000;
// a peer is linked even if our own report is not confirmed
constexpr uint64_t kSettleMs = 500;

// a peer's endpoint must be stable this long
constexpr uint64_t kSignalingTimeoutMs = 20000;
constexpr size_t kOnlineIdChars = 16;
template <class T> T Rd(const void* p, size_t offset) {
    T v;
    std::memcpy(&v, static_cast<const uint8_t*>(p) + offset, sizeof(v));
    return v;
}
template <class T> void Wr(void* p, size_t offset, T v) { std::memcpy(static_cast<uint8_t*>(p) + offset, &v, sizeof(v)); }
int32_t ErrorOf(const std::string& code) {
    if (code == "ok") return 0;
    if (code == "not_found" || code == "incompatible" || code == "name_taken") return kErrNoRoom;
    if (code == "closed") return kErrRoomGone;
    if (code == "full") return kErrFull;
    if (code == "limit") return kErrBusy;
    if (code == net::kLinkLost || code == net::kUnreachable) return kErrServiceDown;
    return kErrRefused;
}
// Zeroed blocks the game reads during one callback (it copies what it keeps).
struct Block {
    std::vector<std::unique_ptr<uint8_t[]>> parts;
    uint8_t* alloc(size_t size) {
        parts.emplace_back(new uint8_t[size + 16]());
        return parts.back().get();
    }
    uint8_t* copy(const std::vector<uint8_t>& bytes) {
        uint8_t* p = alloc(bytes.size());
        if (!bytes.empty()) std::memcpy(p, bytes.data(), bytes.size());
        return p;
    }
};
struct Member {
    uint16_t id = 0;
    uint64_t account = 0;
    std::string name;
    int64_t joined_ms = 0;
    Json bin;
    bool dlc = false;
};
struct Signal {
    uint64_t account = 0;
    net::Endpoint address;
    std::vector<net::Endpoint> lan;
    uint64_t changed_ms = 0, linked_ms = 0;
    bool linked = false, established = false, failure_reported = false;
};
enum class Kind {
    kGame, kInternal, kResume, kUdp, kSearch, kCreateJoin, kWorlds, kRoomsExternal, kLeave, kMatchStart, kFriends,
    kInviteSend, kInviteAnswer, kInviteList, kUserInfo, kMatchRound, kMatchResult};
// Invitations (ECK's order): the inviter's game hosts a hidden session first, the invitation follows once the lobby has
// the host seated; the invitee's next room search returns only that session, so the game's own join enters it.
struct Invites {
    std::vector<MenuFriend> friends;
    bool friends_known = false, friends_inflight = false;
    uint64_t friends_at = 0;
    std::string armed_account, armed_name;
    bool invite_room = false;
    std::string sent_invitation, sent_account, sent_name;
    int sent_mode = -1;
    uint64_t sent_gen = 0;
    bool sent_accepted = false;
    struct Staged {
        std::string account, name;
        int mode = -1;
    };
    std::optional<Staged> staged;
// a friend picked before the native matchmaking room exists
    struct Intent {
        std::string invitation, account, name;
        int mode = -1;
        uint64_t gen = 0, until_ms = 0, room = 0;
        bool accepted = false;
    };
    std::optional<Intent> intent;
// the logical Ranked/Casual invitation, alive across temporary rooms
    std::vector<MenuIncoming> incoming;
    std::map<std::string, uint64_t> gens;
// the newest generation seen for each invitation
    struct Join {
        std::string invitation, account, name;
        uint64_t room = 0, until_ms = 0;
        int mode = -1;
        bool begun = false;
    };
    std::optional<Join> joining;
    int failed_join_mode = -1;

// The game's Friend List dialog (its Search): running until a friend is picked or it is cancelled.
    enum class Dialog { kNone, kRunning, kFinished } dialog = Dialog::kNone;
    bool dialog_picked = false;
    std::string dialog_account, dialog_name;
    std::string answering;
    MenuIncoming answer_payload;
// the invitation whose answer is on its way
    bool answering_accept = false;
    std::string note;
    uint64_t note_seq = 0;
};
struct Pending {
    Kind kind = Kind::kInternal;
    uint32_t request = 0;
    RequestCallback callback = nullptr;
    void* arg = nullptr;
    uint16_t event = 0;
    uint64_t room = 0;
    uint64_t match_generation = 0;
    uint64_t request_generation = 0;
    int rounds = 0;
    bool random = false;
    uint64_t issued_ms = 0;
    uint64_t cancel_ms = 0; // leave: the game is answered locally by then
    bool joined = false;    // CreateJoinRoomA answered by an actual join
    std::vector<uint64_t> accounts;
// GetUserInfoListA
};
// What a bug report may carry about this session: fixed vocabularies and counters only.
struct Diagnostics {
    std::string mode = "none", lobby_state = "none", role = "none";
    std::string connect_failure = "none", disconnect_reason = "none";
    uint64_t matches = 0;
};
struct PendingScore {
    uint32_t board;
    int64_t score;
    ScoreReply done;
};
struct NativeMatch {
    uint64_t room = 0, generation = 0, opponent = 0, closed_ms = 0;
    int mode = -1, rounds = 0, rounds_acked = 0;
    std::string id, outcome;
    std::optional<int64_t> ranked_score;
    std::vector<PendingScore> scores;
    uint16_t score_boards = 0;
    uint64_t start_retry_ms = 0, round_retry_ms = 0, result_retry_ms = 0;
    bool round_in_progress = true;
    bool result_acked = false;
};
// An invited guest's CreateJoinRoomA held until the inviter's room is known.
struct DeferredJoin {
    Pending pending;
    Json body;
    uint64_t until_ms = 0;
};
struct State {
    bool initialized = false, context = false, start_wanted = false, presence = false;
    uint64_t retry_ms = 0;
    uint64_t activity_sent_ms = 0;
    std::string activity_sent;
    ContextCallback context_cb = nullptr;
    void* context_arg = nullptr;
    RoomCallback room_cb = nullptr;
    void* room_arg = nullptr;
    RequestCallback default_cb = nullptr;
    void* default_arg = nullptr;
    std::unique_ptr<net::LobbyLink> link;
    bool up = false, lost = false, down = false;
    uint32_t your_ip = 0, public_ip = 0;
    bool lobby_on_lan = false;
    uint32_t next_request = 1;
    uint64_t request_generation = 1;
    std::map<uint32_t, Pending> pending;
    std::vector<std::function<void()>> calls;

// the room we are in
    uint64_t room = 0;
    uint64_t room_generation = 0;
    uint16_t me = 0, owner = 0, slots = 0;
    uint16_t owner_leaving = 0;
// the lobby handed the room on; the owner's own leave follows
    uint32_t world = 1, flags = 0;
    Json bin_int = Json::Array();
    int mode = -1;
// the game's int attribute 0x4d of our room
    int matchmaking_mode = -1;
// Ranked (0) or Casual (1) matchmaking is running, including the gaps between temporary rooms
    bool ranked_matchmaking = false;
// retained for diagnostics: matchmaking_mode == 0
    net::RoomKey key{};
    std::map<uint16_t, Member> members;
    std::map<uint16_t, Signal> signals;
    std::optional<NativeMatch> match;
    std::deque<NativeMatch> previous_matches;
    uint64_t next_match_generation = 1;
    std::string announced_match;


// our endpoint as reported to the lobby; the socket belongs to the P2P layer
    std::weak_ptr<net::PeerSocket> socket;
    bool relay_capable = false;
    uint64_t bound_ms = 0;
    uint16_t reported_port = 0;
    uint32_t reported_ip = 0;
    bool udp_inflight = false, udp_acked = false;
    uint64_t udp_retry_ms = 0;
    std::string last_external;
    Diagnostics diag;
    Invites inv;
    std::optional<DeferredJoin> deferred_join;
};
std::mutex g_mutex;
State g;
std::atomic<int> g_service{0};
void CancelIntent(const char* why);
void CancelDeferredJoin(int32_t error);
// 0 off, 1 connecting, 2 connected, 3 unavailable
uint64_t RtcTick(int64_t unix_ms) { return uint64_t(unix_ms) * 1000 + UINT64_C(62135596800000000); }
std::string SafeName(const std::string& name) { return net::online_name(name, "Player"); }
const char* ModeName(int mode) {
    switch (mode) {
    case 0: return "versus_ranked";
    case 1: return "versus_casual";
    case 2: return "versus_private";
// Make/Search room match: a public room joined through the friend list
    default: return nullptr;
    }
}
const char* ModeTitle(int mode) {
    switch (mode) {
    case 0: return "Ranked Match";
    case 1: return "Casual Match";
    case 2: return "Friend Match";
    default: return "match";
    }
}
extern "C" int runtime_online_native_menu_state(int* state, int* cursor, int* mode, int* menu, int* waiting)
    __attribute__((weak));
extern "C" const char* runtime_online_native_activity() __attribute__((weak));
extern "C" int runtime_online_native_prematch() __attribute__((weak));
extern "C" int runtime_online_native_friend_room() __attribute__((weak));
extern "C" int runtime_online_native_committed_mode() __attribute__((weak));

constexpr uint64_t kResultRetentionMs = 60000;

bool Invitable(std::string_view activity) {
    return activity == "main_menu" || activity == "mode_select" || activity == "online_menu" ||
           activity == "options" || activity == "ranking" || activity == "waiting" || activity == "safe_menu";
}

std::string_view ActivityNow() {
    const char* native = runtime_online_native_activity ? runtime_online_native_activity() : nullptr;
    const std::string_view activity = native ? native : "unknown";
    const bool stale = activity == "unknown" || Invitable(activity);
    if (g.match && g.match->round_in_progress && stale) return ModeName(g.match->mode);
    if (stale && g.room && g.members.size() >= 2) return "preparing";
    // An expired hook must not turn a pre-match Ranked/Casual/Friend flow (character or stage selection without an
    // opponent) into unknown: the player is available. The Waiting screen keeps its own token.
    if (activity == "unknown" && g.matchmaking_mode >= 0 && g.matchmaking_mode <= 2)
        return "waiting";
    // A just-completed match keeps the post-match Play Again / results screen recognized.
    if (activity == "unknown" && !g.previous_matches.empty() &&
        net::now_ms() - g.previous_matches.back().closed_ms < kResultRetentionMs)
        return "results";
    return activity;
}

// One guard for outgoing invitations and incoming availability: an accepted invitation or an occupied session wins
// over every native selection screen.
bool InviteOccupied() {
    if (g.inv.answering_accept || g.inv.joining || g.match) return true;
    if (g.inv.intent && g.inv.intent->accepted) return true;
    return g.room && (g.me != g.owner || g.members.size() >= 2);
}

// The inviter stays joinable while its accepted invitation is pending; the lobby checks the host's presence when the
// guest's room search joins it. Only the invited side, and a room that already has its guest, read as busy.
bool PresenceBusy() {
    return g.inv.answering_accept || g.inv.joining || (g.room && (g.me != g.owner || g.members.size() >= 2));
}

// A friend can still join an invitation already sent while the host changes the room setup.
bool FriendRoomJoinable() {
    if (!g.room || g.mode != 2 || g.me != g.owner || g.members.size() != 1 || g.match ||
        (g.flags & kFlagClosed))
        return false;
    const auto activity = ActivityNow();
    return activity == "babel" || activity == "preparing" || activity == "versus_private" ||
           activity == "waiting" || activity == "unknown";
}

bool FriendRoomScreen() {
    return g.room && g.mode == 2 && !g.match && runtime_online_native_friend_room && runtime_online_native_friend_room();
}

int InviteModeNow() {
    if (InviteOccupied()) return -1;
    if (g.room && g.mode == 2) return FriendRoomScreen() && FriendRoomJoinable() ? 2 : -1;
    const auto activity = ActivityNow();
    // A Ranked/Casual matchmaking gap (temporary room created, left or searched) keeps the mode alive.
    const bool gap = (activity == "waiting" || activity == "loading" || activity == "unknown") &&
                     (g.matchmaking_mode == 0 || g.matchmaking_mode == 1) &&
                     !(g.room && g.members.size() >= 2);
    const bool prematch = runtime_online_native_prematch && runtime_online_native_prematch();
    const int committed = runtime_online_native_committed_mode ? runtime_online_native_committed_mode() : -1;
    if (prematch && (committed == 0 || committed == 1) && !(g.room && g.members.size() >= 2)) return committed;
    if (!Invitable(activity) && activity != "unknown" && !gap) return -1;
    int state = -1, cursor = -1, mode = -1, menu = 0, waiting = 0;
    if (runtime_online_native_menu_state &&
        runtime_online_native_menu_state(&state, &cursor, &mode, &menu, &waiting) && (menu || waiting))
        return mode == 0 || mode == 1 ? mode : -1;
    if (gap) return g.matchmaking_mode;
    // A build without the native activity hook falls back to the verified room/matchmaking state.
    if (activity == "unknown") {
        if (g.room && (g.mode == 0 || g.mode == 1) && g.members.size() < 2) return g.mode;
        if (!g.room && (g.matchmaking_mode == 0 || g.matchmaking_mode == 1)) return g.matchmaking_mode;
    }
    return -1;
}
// ---- request bodies from the game's structs ----
// BinAttr {u16 id @0, data @8, size @0x10}.
Json BinAttrs(const uint8_t* array, uint64_t count) {
    Json out = Json::Array();
    for (uint64_t i = 0; array && i < count && i < 16; ++i) {
        const uint8_t* e = array + i * 0x18;
        const uint8_t* data = Rd<const uint8_t*>(e, 8);
        const uint64_t size = std::min<uint64_t>(Rd<uint64_t>(e, 0x10), 0x100);
        Json pair = Json::Array();
        pair.push(int64_t(Rd<uint16_t>(e, 0)));
        pair.push(data ? net::hex_encode(data, size_t(size)) : std::string());
        out.push(std::move(pair));
    }
    return out;
}
// IntAttr {u16 id @0, u32 value @4}.
Json IntAttrs(const uint8_t* array, uint64_t count) {
    Json out = Json::Array();
    for (uint64_t i = 0; array && i < count && i < 32; ++i) {
        Json pair = Json::Array();
        pair.push(int64_t(Rd<uint16_t>(array, size_t(i * 8))));
        pair.push(int64_t(Rd<uint32_t>(array, size_t(i * 8 + 4))));
        out.push(std::move(pair));
    }
    return out;
}
std::vector<uint8_t> Unhex(const Json& j) {
    std::vector<uint8_t> v;
    net::hex_decode(j.as_string(), v);
    return v;
}
// SceNpOnlineId (16 characters, terminator, 3 padding) at `p`.
void WriteOnlineId(uint8_t* p, const std::string& name) { std::memcpy(p, name.data(), std::min(name.size(), kOnlineIdChars)); }
// ---- response structs for the game ----
// RoomMemberDataInternalA (0x58): next @0, join date @8, peer address {account @0x10, platform @0x18}, online id @0x20,
// member id u16 @0x38, room group* @0x40, member bin attrs @0x48/@0x50 (element 0x20: update date @0, BinAttr @8).
uint8_t* MemberStruct(Block& b, const Member& m) {
    uint8_t* p = b.alloc(0x58);
    Wr<uint64_t>(p, 8, RtcTick(m.joined_ms));
    Wr<uint64_t>(p, 0x10, m.account);
    Wr<uint32_t>(p, 0x18, kPlatformPs4);
    WriteOnlineId(p + 0x20, m.name);
    Wr<uint16_t>(p, 0x38, m.id);

// Room group @0x40 stays NULL, as on PSN for a room without groups: the game keeps no group storage in the member's

// slot then, and its member-update handler (0x162160) writes a non-NULL group into that missing storage.
    const size_t count = std::min<size_t>(m.bin.size(), 16);
    if (count) {
        uint8_t* attrs = b.alloc(0x20 * count);
        for (size_t i = 0; i < count; ++i) {
            const Json& pair = m.bin.items()[i];
            if (pair.items().size() != 2) continue;
            const std::vector<uint8_t> data = Unhex(pair.items()[1]);
            uint8_t* e = attrs + i * 0x20;
            Wr<uint64_t>(e, 0, RtcTick(m.joined_ms));
            Wr<uint16_t>(e, 8, uint16_t(pair.items()[0].as_int()));
            Wr<uint8_t*>(e, 0x10, b.copy(data));
            Wr<uint64_t>(e, 0x18, data.size());
        }
        Wr<uint8_t*>(p, 0x48, attrs);
        Wr<uint64_t>(p, 0x50, count);
    }
    return p;
}
Member MemberOf(const Json& j) {
    Member m;
    m.id = uint16_t(j["id"].as_int());
    m.account = j["account"].as_u64();
    m.name = SafeName(j["name"].as_string());
    m.joined_ms = j["joined"].as_int();
    m.bin = j["bin"];
    m.dlc = j["dlc"].as_bool();
    return m;
}
// Room bin attrs internal (0x28 each): update date @0, member @8, BinAttr {id @0x10, data @0x18, size @0x20}.
uint8_t* InternalAttrs(Block& b, const Json& attrs, uint64_t& count) {
    count = attrs.size();
    if (!count) return nullptr;
    uint8_t* array = b.alloc(0x28 * count);
    for (uint64_t i = 0; i < count; ++i) {
        const Json& pair = attrs.items()[i];
        const std::vector<uint8_t> data = Unhex(pair.items().size() > 1 ? pair.items()[1] : Json());
        uint8_t* e = array + i * 0x28;
        Wr<uint16_t>(e, 0x10, uint16_t(pair.items().empty() ? 0 : pair.items()[0].as_int()));
        Wr<uint8_t*>(e, 0x18, b.copy(data));
        Wr<uint64_t>(e, 0x20, data.size());
    }
    return array;
}
// BinAttr array {id @0, data @8, size @0x10}.
uint8_t* PlainAttrs(Block& b, const Json& attrs, uint64_t& count) {
    count = 0;
    std::vector<const Json*> list;
    for (const Json& pair : attrs.items())
        if (pair.items().size() == 2) list.push_back(&pair);
    if (list.empty()) return nullptr;
    uint8_t* array = b.alloc(0x18 * list.size());
    for (const Json* pair : list) {
        const std::vector<uint8_t> data = Unhex(pair->items()[1]);
        Wr<uint16_t>(array + count * 0x18, 0, uint16_t(pair->items()[0].as_int()));
        Wr<uint8_t*>(array + count * 0x18, 8, b.copy(data));
        Wr<uint64_t>(array + count * 0x18, 0x10, data.size());
        ++count;
    }
    return array;
}
// IntAttr array {id u16 @0, value u32 @4} of what the room set.
uint8_t* RoomInts(Block& b, const Json& ints, uint64_t& count) {
    count = 0;
    if (!ints.size()) return nullptr;
    uint8_t* array = b.alloc(8 * ints.size());
    for (const Json& pair : ints.items()) {
        if (pair.items().size() != 2) continue;
        Wr<uint16_t>(array, size_t(count * 8), uint16_t(pair.items()[0].as_int()));
        Wr<uint32_t>(array, size_t(count * 8 + 4), uint32_t(pair.items()[1].as_int()));
        ++count;
    }
    return array;
}
// RoomDataExternalA (0xa8): next @0, max slots u16 @8, members u16 @0xa, flags @0xc, server u16 @0x10, world @0x14,
// room id @0x20, public slots u16 @0x38, open public slots u16 @0x3c, owner {account @0x40, platform @0x48, online id
// @0x50}, room groups @0x68/@0x70, searchable int attrs @0x78/@0x80, searchable bin attrs @0x88/@0x90, external bin
// attrs @0x98/@0xa0.
uint8_t* ExternalRoom(Block& b, const Json& r) {
    uint8_t* room = b.alloc(0xa8);
    const uint16_t slots = uint16_t(r["slots"].as_int(2)), count = uint16_t(r["count"].as_int());
    Wr<uint16_t>(room, 8, slots);
    Wr<uint16_t>(room, 0xa, count);
    Wr<uint32_t>(room, 0xc, uint32_t(r["flags"].as_int()));
    Wr<uint16_t>(room, 0x10, kServerId);
    Wr<uint32_t>(room, 0x14, uint32_t(r["world"].as_int(1)));
    Wr<uint64_t>(room, 0x20, r["id"].as_u64());
    Wr<uint16_t>(room, 0x38, slots);
    Wr<uint16_t>(room, 0x3c, uint16_t(slots > count ? slots - count : 0));
    Wr<uint64_t>(room, 0x40, r["owner_account"].as_u64());
    Wr<uint32_t>(room, 0x48, kPlatformPs4);
    WriteOnlineId(room + 0x50, SafeName(r["owner_name"].as_string()));
    uint64_t n = 0;
    Wr<uint8_t*>(room, 0x78, RoomInts(b, r["ints"], n));
    Wr<uint64_t>(room, 0x80, n);
    Wr<uint8_t*>(room, 0x98, PlainAttrs(b, r["bin_ext"], n));
    Wr<uint64_t>(room, 0xa0, n);
    return room;
}
net::RoomKey KeyOf(const std::string& hex) {
    net::RoomKey key{};
    std::vector<uint8_t> bytes;
    if (net::hex_decode(hex, bytes) && bytes.size() == key.size()) std::memcpy(key.data(), bytes.data(), key.size());
    return key;
}
std::vector<net::Endpoint> Candidates(const Signal& s) {
    std::vector<net::Endpoint> list;
    const bool same_address = s.address.ip && s.address.ip == g.public_ip;
    if (same_address) list = s.lan;
    if (s.address.valid()) list.push_back(s.address);
    if (!same_address) list.insert(list.end(), s.lan.begin(), s.lan.end());
    return list;
}
// The relay's two ends live on other threads (the socket's, the lobby link's) and must not take g_mutex.
std::mutex g_relay_mutex;
net::LobbyLink* g_relay_link = nullptr;
std::weak_ptr<net::PeerSocket> g_relay_socket;
// While the lobby link reconnects, the seat is not ours again until room.resume answers.
bool g_relay_paused = false;
bool SendRelayFrame(std::vector<uint8_t>&& frame) {
    std::lock_guard<std::mutex> lock(g_relay_mutex);
    return g_relay_link && !g_relay_paused && g_relay_link->send_binary(std::move(frame));
}
void PauseRelay(bool paused) {
    std::lock_guard<std::mutex> lock(g_relay_mutex);
    g_relay_paused = paused;
}
void ReceiveRelayFrame(const uint8_t* data, size_t size) {
    std::shared_ptr<net::PeerSocket> socket;
    {
        std::lock_guard<std::mutex> lock(g_relay_mutex);
        socket = g_relay_socket.lock();
    }
    if (socket) socket->deliver_relay(data, size);
}
void SetRelayEnds(net::LobbyLink* link, const std::shared_ptr<net::PeerSocket>& socket) {
    std::lock_guard<std::mutex> lock(g_relay_mutex);
    g_relay_link = link;
    g_relay_socket = socket;
    g_relay_paused = false;
}
void ConfigureRelay() {
    const std::shared_ptr<net::PeerSocket> socket = g.socket.lock();
    if (!socket) return;
    if (g.relay_capable && g.room && g.link) socket->enable_relay(net::relay_token(g.key), SendRelayFrame);
    else socket->disable_relay();
}
void ApplyPeers() {
    const std::shared_ptr<net::PeerSocket> socket = g.socket.lock();
    if (!socket || !g.room) return;
    socket->set_room(g.key, settings().identity.account);
    for (auto& [member, s] : g.signals) {
        if (member == g.me || !s.account) continue;
        socket->set_peer(s.account, Candidates(s), member);
        if (s.linked) p2p_set_member(member, s.account);
    }
    ConfigureRelay();
}
// ---- requests ----
bool LinkUsable() { return g.link && !g.down; }
void Complete(const Pending& p, int32_t error, std::shared_ptr<Block> block = nullptr, const void* data = nullptr) {
    if (!p.callback) return;
    const RequestCallback cb = p.callback;
    void* arg = p.arg;
    const uint32_t request = p.request;
    const uint16_t event = p.event;
    g.calls.emplace_back([=] {
        int32_t result = error;
        const void* payload = data;
        if (p.request_generation) {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (p.request_generation != g.request_generation) {
                result = kErrServiceDown;
                payload = nullptr;
            }
        }
        cb(kContextId, request, event, result, payload, arg);
        (void)block;
    });
}
Pending OfKind(Kind kind) {
    Pending p;
    p.kind = kind;
    return p;
}
Pending GamePending(Kind kind, const void* opt, uint16_t event) {
    Pending p;
    p.kind = kind;
    p.event = event;
    p.callback = opt && Rd<RequestCallback>(opt, 0) ? Rd<RequestCallback>(opt, 0) : g.default_cb;
    p.arg = opt && Rd<RequestCallback>(opt, 0) ? Rd<void*>(opt, 8) : g.default_arg;
    p.request = g.next_request++;
    if (kind == Kind::kCreateJoin || kind == Kind::kSearch || kind == Kind::kWorlds)
        p.request_generation = g.request_generation;
    return p;
}
// Sends a request for the game; answers it with "service unavailable" when there is no link.
uint32_t Issue(Pending p, const std::string& op, Json body) {
    if (!LinkUsable()) {
        Complete(p, kErrServiceDown);
        return p.request;
    }
    const uint32_t seq = g.link->request(op, std::move(body));
    p.issued_ms = net::now_ms();
    std::printf("DEBUG_SAULO Matching2: request 0x%04x #%u -> %s\n", p.event, p.request, op.c_str());
    g.pending[seq] = p;
    return p.request;
}
constexpr uint64_t kRequestTimeoutMs = 60000;
// Matching2's own "request timed out": the game takes it as a failed search or join, not as a lost service.
constexpr int32_t kErrTimedOut = int32_t(0x80550c24);
// A request of the game the lobby never answered ends with an error, so the game leaves its Connecting screen; a late
// answer then finds nothing pending and is dropped. A room waiting for player 2 is no request and never times out.
void ExpireRequests(uint64_t now) {
    bool expired = false;
    for (auto it = g.pending.begin(); it != g.pending.end();) {
        const Pending& p = it->second;
        if (p.kind == Kind::kLeave && p.cancel_ms && now >= p.cancel_ms) {
            std::printf("DEBUG_SAULO Matching2: leave request #%u answered locally; the lobby did not confirm it\n", p.request);
            Complete(p, 0);
            it = g.pending.erase(it);
            continue;
        }
        if (!p.callback || !p.issued_ms || now - p.issued_ms < kRequestTimeoutMs) {
            ++it;
            continue;
        }
        std::printf("DEBUG_SAULO Matching2: request 0x%04x #%u timed out after %llu ms\n", p.event, p.request,
                    (unsigned long long)(now - p.issued_ms));
        Complete(p, kErrTimedOut);
        it = g.pending.erase(it);
        expired = true;
    }
    if (expired) {
        g.diag.connect_failure = "signaling_timeout";
        g.inv.note = "Connection timed out";
        ++g.inv.note_seq;
    }
}
uint32_t Issue(Kind kind, const std::string& op, Json body, const void* opt, uint16_t event) {
    return Issue(GamePending(kind, opt, event), op, std::move(body));
}
void Internal(const std::string& op, Json body, Kind kind = Kind::kInternal) {
    if (!LinkUsable()) return;
    const uint32_t seq = g.link->request(op, std::move(body));
    g.pending[seq] = OfKind(kind);
}
void PublishActivity(uint64_t now) {
    if (!g.up || !LinkUsable() || g.lost) return;
    std::string activity = PresenceBusy() && !g.match ? std::string("preparing") : std::string(ActivityNow());
    if (FriendRoomJoinable()) activity = "waiting";
    const bool changed = activity != g.activity_sent;
    if (!changed && now - g.activity_sent_ms < 5000) return;
    const bool became_invitable = Invitable(activity) && !Invitable(g.activity_sent);
    g.activity_sent = activity;
    g.activity_sent_ms = now;
    Json body = Json::Object();
    body.set("state", g.activity_sent);
    Internal("presence.game", std::move(body));
    if (changed) std::printf("DEBUG_SAULO Online: activity=%s invitations=%s\n", g.activity_sent.c_str(),
                             Invitable(activity) ? "available" : "blocked");
    if (became_invitable) Internal("invite.list", Json::Object(), Kind::kInviteList);
}
void PushRoomEvent(uint16_t event, std::shared_ptr<Block> block, const uint8_t* data) {
    if (!g.room_cb) return;
    const RoomCallback cb = g.room_cb;
    void* arg = g.room_arg;
    const uint64_t room = g.room;
    const uint64_t generation = g.room_generation;
    g.calls.emplace_back([=] {
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            const bool current = room == g.room && generation == g.room_generation;
            const bool terminal = (event == kRoomDestroyed || event == kRoomKicked) &&
                                  !g.room && g.room_generation == generation + 1;
            if ((!current && !terminal) || cb != g.room_cb || arg != g.room_arg) return;
        }
        cb(kContextId, room, event, data, arg);
        (void)block;
    });
}
void PushContextEvent(uint16_t event, int32_t error) {
    if (!g.context_cb) return;
    const ContextCallback cb = g.context_cb;
    void* arg = g.context_arg;
    g.calls.emplace_back([=] { cb(kContextId, event, 0, error, arg); });
}
// DEBUG_SAULO: room and match transitions, stamped with the monotonic clock both instances' logs share.
__attribute__((format(printf, 1, 2))) void DebugLog(const char* format, ...) {
    char text[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    std::printf("DEBUG_SAULO Matching2 [t=%llu ms, room %llu]: %s\n", (unsigned long long)net::now_ms(),
                (unsigned long long)g.room, text);
}
void NetReport(const char* kind, const char* reason) {
    Json body = Json::Object();
    body.set("kind", kind);
    body.set("reason", reason);
    Internal("net.report", std::move(body));
}
constexpr size_t kResultRetentionCount = 8;

NativeMatch* MatchByGeneration(uint64_t generation) {
    if (g.match && g.match->generation == generation) return &*g.match;
    for (NativeMatch& match : g.previous_matches)
        if (match.generation == generation) return &match;
    return nullptr;
}

void MatchRequest(NativeMatch& match, Kind kind, const char* op, Json body) {
    Pending p = OfKind(kind);
    p.match_generation = match.generation;
    p.room = match.room;
    p.rounds = match.rounds;
    g.pending[g.link->request(op, std::move(body))] = std::move(p);
}

bool SendScore(const NativeMatch& match, const PendingScore& publication) {
    Json body = Json::Object();
    body.set("match", match.id);
    body.set("board", int64_t(publication.board));
    body.set("score", std::to_string(publication.score));
    return g.link->request_callback("score.record", std::move(body),
        [board = publication.board, generation = match.generation, done = publication.done]
        (std::string code, Json reply) {
            const std::string state = reply["state"].as_string();
            std::printf("DEBUG_SAULO Score: board=%u generation=%llu Worker acknowledgment=%s state=%s\n", board,
                        (unsigned long long)generation, code.c_str(), state.c_str());
            if (done) done(std::move(code), std::move(reply));
        });
}

void FlushMatch(NativeMatch& match, uint64_t now) {
    if (!LinkUsable() || !g.up || g.lost) return;
    if (match.id.empty()) {
        if (match.closed_ms || now < match.start_retry_ms) return;
        match.start_retry_ms = now + 2000;
        Json body = Json::Object();
        body.set("room", net::u64_text(match.room));
        body.set("mode", ModeName(match.mode));
        MatchRequest(match, Kind::kMatchStart, "match.start", std::move(body));
        return;
    }
    std::erase_if(match.scores, [&](const PendingScore& publication) { return SendScore(match, publication); });
    if (match.rounds > match.rounds_acked && now >= match.round_retry_ms) {
        match.round_retry_ms = now + 2000;
        Json body = Json::Object();
        body.set("match", match.id);
        body.set("rounds", int64_t(match.rounds));
        MatchRequest(match, Kind::kMatchRound, "match.round", std::move(body));
    }
    if (match.outcome.empty() || match.result_acked || now < match.result_retry_ms) return;
    match.result_retry_ms = now + 2000;
    Json body = Json::Object();
    body.set("match", match.id);
    body.set("outcome", match.outcome);
    body.set("rounds", int64_t(match.rounds));
    MatchRequest(match, Kind::kMatchResult, "match.result", std::move(body));
}

void NoteMatchStarted(NativeMatch& match, const std::string& id) {
    if (id.empty() || !match.id.empty()) return;
    match.id = id;
    ++g.diag.matches;
    DebugLog("Worker acknowledged match start room=%llu generation=%llu mode=%s", (unsigned long long)match.room,
             (unsigned long long)match.generation, ModeTitle(match.mode));
    FlushMatch(match, net::now_ms());
}

void FinishMatch(bool interrupted) {
    if (!g.match) return;
    NativeMatch& match = *g.match;
    match.closed_ms = net::now_ms();
    if (match.mode != 0 && match.outcome.empty())
        match.outcome = !interrupted && match.rounds && !match.round_in_progress ? "complete" : "abandon";
    DebugLog("retaining match generation=%llu (%s, %d rounds)", (unsigned long long)match.generation,
             match.outcome.empty() ? "awaiting native result" : match.outcome.c_str(), match.rounds);
    FlushMatch(match, match.closed_ms);
    g.previous_matches.push_back(std::move(match));
    if (g.previous_matches.size() > kResultRetentionCount) {
        for (PendingScore& publication : g.previous_matches.front().scores)
            if (publication.done) publication.done("unverified_match", Json{});
        g.previous_matches.pop_front();
    }
    g.match.reset();
    g.announced_match.clear();
    g.diag.lobby_state = "finished";
}

void PumpMatches(uint64_t now) {
    if (g.match) FlushMatch(*g.match, now);
    while (!g.previous_matches.empty() && now - g.previous_matches.front().closed_ms >= kResultRetentionMs) {
        for (PendingScore& publication : g.previous_matches.front().scores)
            if (publication.done) publication.done("unverified_match", Json{});
        g.previous_matches.pop_front();
    }
    for (NativeMatch& match : g.previous_matches) FlushMatch(match, now);
}

void ClearRoom() {
    CancelDeferredJoin(kErrNoRoom);
    if (g.room) p2p_end_room();
    FinishMatch(true);
    g.announced_match.clear();
    if (g.room) DebugLog("left the room; lockstep action holds off");
    if (g.room) ++g.room_generation;
    cfb_timing_set_lockstep(0);
    g.room = 0;
    g.me = g.owner = g.slots = g.owner_leaving = 0;
    g.flags = 0;
    g.mode = -1;
    g.bin_int = Json::Array();
    g.members.clear();
    g.signals.clear();
    g.last_external.clear();

// A matchmaking intent outlives its temporary room; it is cancelled explicitly when matchmaking is cancelled.
    g.inv.invite_room = false;
    g.diag.role = "none";
    g.diag.mode = "none";
    if (g.diag.lobby_state != "finished") g.diag.lobby_state = "browsing";
}
// The game's room screen can lead to another matchmaking mode without a LeaveRoom call. The lobby keeps one room per
// player, so the previous seat is released before the game's next create or join; both requests travel in order on the
// same link, and any late answer or event of the old room is ignored.
void DropPreviousRoom(const char* next) {
    if (!g.room) return;
    std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: room %llu still held before %s; leaving it first\n",
                (unsigned long long)net::now_ms(), (unsigned long long)g.room, next);
    FinishMatch(true);
    if (LinkUsable()) {
        Json body = Json::Object();
        body.set("room", net::u64_text(g.room));
        Internal("room.leave", std::move(body));
    }
    ClearRoom();
}
// RoomDataInternalA (0x58): public slots u16 @0 (the game bounds its member array by it), open public slots @4, max
// slots @8, server u16 @0xa, world @0xc, room id @0x18, room groups @0x30/@0x38, flags @0x40, bin attrs internal
// @0x48/@0x50.
uint8_t* InternalRoom(Block& b) {
    uint8_t* internal = b.alloc(0x58);
    const uint16_t count = uint16_t(g.members.size());
    Wr<uint16_t>(internal, 0, g.slots);
    Wr<uint16_t>(internal, 4, uint16_t(g.slots > count ? g.slots - count : 0));
    Wr<uint16_t>(internal, 8, g.slots);
    Wr<uint16_t>(internal, 0xa, kServerId);
    Wr<uint32_t>(internal, 0xc, g.world);
    Wr<uint64_t>(internal, 0x18, g.room);
    Wr<uint8_t*>(internal, 0x30, b.alloc(0x14));
    Wr<uint32_t>(internal, 0x40, g.flags);
    uint64_t attrs = 0;
    Wr<uint8_t*>(internal, 0x48, InternalAttrs(b, g.bin_int, attrs));
    Wr<uint64_t>(internal, 0x50, attrs);
    return internal;
}
// The room from a create or join answer; also becomes our room. Response {RoomDataInternalA* @0, members @8, count
// @0x10, me @0x18, owner @0x20}.
uint8_t* JoinResponse(Block& b, const Json& body, bool created) {
    ClearRoom();
    const Json& room = body["room"];
    g.room = room["id"].as_u64();
    p2p_begin_room(g.room);
    cfb_timing_set_lockstep(1);
    DebugLog("entered as member 0x%x (%s), lockstep action holds on", unsigned(body["me"].as_int()),
             created ? "created" : "joined");
    g.me = uint16_t(body["me"].as_int());
    g.owner = uint16_t(room["owner"].as_int());
    g.slots = uint16_t(room["slots"].as_int(2));
    g.world = uint32_t(room["world"].as_int(1));
    g.flags = uint32_t(room["flags"].as_int());
    g.bin_int = room["bin_int"];
    g.key = KeyOf(room["key"].as_string());
    for (const Json& pair : room["ints"].items())
        if (pair.items().size() == 2 && pair.items()[0].as_int() == kModeAttr) g.mode = int(pair.items()[1].as_int());
    g.matchmaking_mode = g.mode == 0 || g.mode == 1 ? g.mode : -1;
    g.ranked_matchmaking = g.mode == 0;
    DebugLog("room attributes: mode %d, flags 0x%x, ints %s", g.mode, unsigned(g.flags), room["ints"].dump().c_str());
    uint8_t *head = nullptr, *previous = nullptr, *me = nullptr, *owner = nullptr;
    uint64_t count = 0;
    std::vector<uint8_t*> structs;
    for (const Json& j : room["members"].items()) {
        Member m = MemberOf(j);
        if (m.id == g.me) m.name = settings().online_id;
        g.members[m.id] = m;
    }
    uint8_t* response = b.alloc(0x30);
    Wr<uint8_t*>(response, 0, InternalRoom(b));
    for (const auto& [id, m] : g.members) {
        uint8_t* p = MemberStruct(b, m);
        (previous ? Wr<uint8_t*>(previous, 0, p) : void(head = p));
        previous = p;
        if (m.id == g.me) me = p;
        if (m.id == g.owner) owner = p;
        ++count;
    }
    Wr<uint8_t*>(response, 8, head);
    Wr<uint64_t>(response, 0x10, count);
    Wr<uint8_t*>(response, 0x18, me);
    Wr<uint8_t*>(response, 0x20, owner);
    const char* mode = ModeName(g.mode);
    g.diag.mode = mode ? mode : "none";
    g.diag.role = created ? "host" : "client";
    g.diag.lobby_state = "waiting";
    g.diag.disconnect_reason = "none";
    ApplyPeers();
    return response;
}
// Search results: {start @0, total @4, count @8, RoomDataExternalA* list @0x10}; at most 20, as the game keeps.
uint8_t* SearchResponse(Block& b, const Json& body, uint32_t from, bool random) {
    uint8_t* response = b.alloc(0x20);
    std::vector<const Json*> rooms;
    for (const Json& r : body["rooms"].items())
        if (r["count"].as_int() > 0 && rooms.size() < 20) rooms.push_back(&r);
    if (random) {
        static std::mt19937 shuffle{std::random_device{}()};
        std::shuffle(rooms.begin(), rooms.end(), shuffle);
    }
    uint8_t *head = nullptr, *previous = nullptr;
    for (const Json* r : rooms) {
        uint8_t* room = ExternalRoom(b, *r);
        (previous ? Wr<uint8_t*>(previous, 0, room) : void(head = room));
        previous = room;
    }
    Wr<uint32_t>(response, 0, from);
    Wr<uint32_t>(response, 4, uint32_t(rooms.size()));
    Wr<uint32_t>(response, 8, uint32_t(rooms.size()));
    Wr<uint8_t*>(response, 0x10, head);
    if (body["incompatible"].as_int())
        std::printf("Online: search left out %lld room(s) of another build, gameplay rate, DLC setting or online version\n",
                    (long long)body["incompatible"].as_int());
    return response;
}
// {RoomDataExternalA* list @0, count @8}.
uint8_t* RoomsExternalResponse(Block& b, const Json& body) {
    uint8_t* response = b.alloc(0x10);
    uint8_t *head = nullptr, *previous = nullptr;
    uint64_t n = 0;
    for (const Json& r : body["rooms"].items()) {
        uint8_t* room = ExternalRoom(b, r);
        (previous ? Wr<uint8_t*>(previous, 0, room) : void(head = room));
        previous = room;
        ++n;
    }
    Wr<uint8_t*>(response, 0, head);
    Wr<uint64_t>(response, 8, n);
    return response;
}
// World list: {World* @0, u64 count @8}; World (0x28 bytes): world id @8, rooms @0x18, members @0x1c.
uint8_t* WorldsResponse(Block& b, const Json& body) {
    const Json& worlds = body["worlds"];
    uint8_t* response = b.alloc(0x10);
    const size_t n = std::max<size_t>(worlds.size(), 1);
    uint8_t* array = b.alloc(0x28 * n);
    for (size_t i = 0; i < n; ++i) {
        const Json& w = i < worlds.size() ? worlds.items()[i] : Json();
        Wr<uint32_t>(array + i * 0x28, 8, uint32_t(w["world"].as_int(1)));
        Wr<uint32_t>(array + i * 0x28, 0x18, uint32_t(w["rooms"].as_int()));
        Wr<uint32_t>(array + i * 0x28, 0x1c, uint32_t(w["members"].as_int()));
    }
    Wr<uint8_t*>(response, 0, array);
    Wr<uint64_t>(response, 8, n);
    return response;
}
// Kicked or destroyed: {cause u8 @0, error @4}.
void RoomGone(uint16_t event, uint8_t cause, int32_t error = 0) {
    if (!g.room) return;
    FinishMatch(true);
    auto block = std::make_shared<Block>();
    uint8_t* data = block->alloc(0x10);
    data[0] = cause;
    Wr<int32_t>(data, 4, error);
    PushRoomEvent(event, block, data);
    ClearRoom();
}
// DEBUG_SAULO: member attributes as id:size and their first bytes, to find the game's ready and start values.
std::string AttrSummary(const Json& bin) {
    std::string out;
    for (const Json& pair : bin.items()) {
        const std::string hex = pair.items().size() > 1 ? pair.items()[1].as_string() : std::string();
        char head[48];
        std::snprintf(head, sizeof(head), "%s0x%llx:%zu %s", out.empty() ? "" : ", ",
                      (unsigned long long)pair.items()[0].as_int(), hex.size() / 2, hex.substr(0, 16).c_str());
        out += head;
    }
    return out.empty() ? "none" : out;
}
// Catherine creates its rooms without OWNER_AUTO_GRANT, so on PSN the room ends with its owner. The game relies on it:
// its per-frame member copy (0x150260) reads the first `count` member slots, and a departed owner leaves slot 0 empty.
void OwnerLeft(uint16_t id, const std::string& why) {
    const bool vanished = why == "disconnect";
    std::printf("Matching2: room owner 0x%x left (%s); the room ends\n", id, why.c_str());
    g.diag.disconnect_reason = vanished ? "timeout" : "peer_left";
    if (g.match) {
        NetReport("disconnect", vanished ? "timeout" : "peer_left");
        FinishMatch(why != "leave");
    }
    Json body = Json::Object();
    body.set("room", net::u64_text(g.room));
    Internal("room.leave", std::move(body));
    DebugLog("room destroyed for the game (owner 0x%x, cause %d)", id, vanished ? kCauseMemberGone : kCauseLeave);
    RoomGone(kRoomDestroyed, vanished ? kCauseMemberGone : kCauseLeave);
}
Json HelloBody() {
    const Settings& s = settings();
    return net::hello_body(s.identity, s.online_id, s.game, true, true, s.config.lobby_visible, s.build, s.compat,
                           s.dlc ? 1 : 0, "game");
}
// ---- invitations ----
void Note(const std::string& text) {
    g.inv.note = text;
    ++g.inv.note_seq;
    std::printf("Online: %s\n", text.c_str());
}
void RequestFriends(uint64_t now) {
    if (!LinkUsable() || !g.up || g.inv.friends_inflight) return;
    g.inv.friends_inflight = true;
    g.inv.friends_at = now;
    Internal("friends.list", Json::Object(), Kind::kFriends);
}
void ReadFriends(const Json& body) {
    g.inv.friends.clear();
    for (const Json& row : body["friends"].items()) {
        MenuFriend f;
        f.account = row["account"].as_string();
        f.name = SafeName(row["display_name"].as_string().empty() ? row["name"].as_string() : row["display_name"].as_string());
        f.online = row["online"].as_bool();
        f.in_game = row["in_game"].as_bool();
        f.available = row["available"].as_bool();
        f.room = row["room"].as_u64();
        f.joinable = f.room && row["joinable"].as_bool();
        f.activity = row["activity"].as_string();
        f.availability_reason = row["availability_reason"].as_string();
        if (f.availability_reason == "version_mismatch") {
            const Settings& cfg = settings();
            if (row["online_protocol"].as_int() != net::kOnlineProtocolVersion) f.availability_reason = "protocol";
            else if (row["dlc"].as_bool() != cfg.dlc) f.availability_reason = "dlc";
            else if (row["build"].as_string() == cfg.build) f.availability_reason = "gameplay_rate";
        }
        if (!f.account.empty()) g.inv.friends.push_back(std::move(f));
    }
    g.inv.friends_known = true;
}
void SendInviteNow(const std::string& account, const std::string& name, int mode, uint64_t room) {
    if (account.empty() || !LinkUsable()) return;
    Json to = Json::Array();
    to.push(account);
    Json body = Json::Object();
    // A room of 0 is a pre-match intent: the room is attached later with invite.retarget once the game creates it.
    if (room) body.set("room", net::u64_text(room));
    body.set("to", std::move(to));
    body.set("intent", true);
    body.set("mode", ModeName(mode));
    g.inv.sent_account = account;
    g.inv.sent_name = name;
    g.inv.sent_mode = mode;
    g.inv.sent_invitation.clear();
    g.inv.sent_gen = 0;
    g.inv.sent_accepted = false;
    Invites::Intent intent;
    intent.account = account;
    intent.name = name;
    intent.mode = mode;
    intent.until_ms = net::now_ms() + 60000;
    intent.room = room;
    g.inv.intent = std::move(intent);
    Internal("invite.send", std::move(body), Kind::kInviteSend);
    std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: invitation intent for %s (%s) %s\n",
                (unsigned long long)net::now_ms(), name.c_str(), ModeTitle(mode),
                room ? "in room" : "pre-match (no room yet)");
}
void SendInviteForRoom(const std::string& account, const std::string& name, int mode) {
    if (!g.room) return;
    SendInviteNow(account, name, mode, g.room);
}
void CancelIntent(const char* why) {
    if (!g.inv.intent) return;
    const std::string name = g.inv.intent->name;
    if (!g.inv.intent->invitation.empty() && LinkUsable()) {
        Json body = Json::Object();
        body.set("invitation", g.inv.intent->invitation);
        Internal("invite.cancel", std::move(body));
    }
    std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: invitation intent for %s cancelled (%s)\n",
                (unsigned long long)net::now_ms(), name.c_str(), why);
    g.inv.intent.reset();
    g.inv.sent_invitation.clear();
    g.inv.sent_account.clear();
    g.inv.sent_name.clear();
    g.inv.sent_mode = -1;
    g.inv.sent_gen = 0;
    g.inv.sent_accepted = false;
}
void ForgetIntent() {
    g.inv.intent.reset();
    g.inv.staged.reset();
    g.inv.sent_invitation.clear();
    g.inv.sent_account.clear();
    g.inv.sent_name.clear();
    g.inv.sent_mode = -1;
    g.inv.sent_gen = 0;
    g.inv.sent_accepted = false;
}
const std::string* InviteForMode(int mode) {
    if (g.inv.joining && g.inv.joining->begun && ((mode < 0) || g.inv.joining->mode == mode))
        return &g.inv.joining->invitation;
    if (g.inv.intent && !g.inv.intent->invitation.empty() && ((mode < 0) || g.inv.intent->mode == mode))
        return &g.inv.intent->invitation;
    return nullptr;
}
void RetargetIntent() {
    if (!g.inv.intent || g.inv.intent->invitation.empty() || g.inv.intent->mode != g.mode || !g.room) return;
    Json body = Json::Object();
    body.set("invitation", g.inv.intent->invitation);
    body.set("room", net::u64_text(g.room));
    g.inv.intent->room = g.room;
    Internal("invite.retarget", std::move(body));
    std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: invitation destination moved to room %llu\n",
                (unsigned long long)net::now_ms(), (unsigned long long)g.room);
}
void MaybeInviteForRoom() {
    if (g.me != g.owner || !g.room) return;
    if (g.inv.staged) {
        const Invites::Staged staged = *g.inv.staged;
        g.inv.staged.reset();
        if (staged.mode == g.mode) SendInviteForRoom(staged.account, staged.name, staged.mode);
        return;
    }
    RetargetIntent();
}
// The guest's native CreateJoinRoomA waits for the inviter's room, then joins it as the game's own create answer.
void SendDeferredJoin(uint64_t now) {
    if (!g.deferred_join || !g.inv.joining || !g.inv.joining->room) return;
    DeferredJoin deferred = std::move(*g.deferred_join);
    g.deferred_join.reset();
    if (!LinkUsable() || g.lost) {
        Complete(deferred.pending, kErrServiceDown);
        return;
    }
    const uint64_t room = g.inv.joining->room;
    deferred.body.set("room", net::u64_text(room));
    deferred.pending.issued_ms = now;
    const uint32_t seq = g.link->request("room.join", std::move(deferred.body));
    g.pending[seq] = std::move(deferred.pending);
    DebugLog("invited guest joins the intended room %llu directly", (unsigned long long)room);
}
void CancelDeferredJoin(int32_t error) {
    if (!g.deferred_join) return;
    const Pending pending = std::move(g.deferred_join->pending);
    g.deferred_join.reset();
    Complete(pending, error);
}
// Generations only grow; an event older than what this invitation already showed belongs to a previous state.
bool Fresh(const std::string& invitation, uint64_t gen) {
    uint64_t& seen = g.inv.gens[invitation];
    if (gen < seen) return false;
    seen = gen;
    return true;
}
void ConsumeInvitation(const std::string& invitation, const std::string& counterpart, uint64_t room) {
    if (invitation.empty() || counterpart.empty()) return;
    const bool sender = g.inv.intent && g.inv.intent->invitation == invitation && g.inv.intent->account == counterpart;
    const bool recipient = g.inv.joining && g.inv.joining->invitation == invitation && g.inv.joining->account == counterpart;
    if (!sender && !recipient) return;
    if (sender) ForgetIntent();
    if (recipient) g.inv.joining.reset();
    DebugLog("invitation consumed in room %llu by the intended participants", (unsigned long long)room);
}
void FailIncomingJoin() {
    if (g.inv.joining && g.inv.joining->begun) g.inv.failed_join_mode = g.inv.joining->mode;
    g.inv.joining.reset();
}
void DropIncoming(const std::string& invitation) {
    std::erase_if(g.inv.incoming, [&](const MenuIncoming& i) { return i.invitation == invitation; });
}
void ReadInvitations(const Json& body) {
    g.inv.incoming.clear();
    for (const Json& row : body["invitations"].items()) {
        MenuIncoming in;
        in.invitation = row["invitation"].as_string();
        if (in.invitation.empty()) continue;
        in.account = row["account"].as_string();
        in.name = SafeName(row["display_name"].as_string().empty() ? row["name"].as_string() : row["display_name"].as_string());
        in.gen = uint64_t(row["gen"].as_int());
        const std::string mode = row["mode"].as_string();
        in.mode = mode == "versus_ranked" ? 0 : mode == "versus_casual" ? 1 : mode == "versus_private" ? 2 : -1;
        if (Fresh(in.invitation, in.gen)) g.inv.incoming.push_back(std::move(in));
    }
}
void OnInviteEvent(const std::string& event, const Json& b) {
    const std::string invitation = b["invitation"].as_string();
    if (invitation.empty() || !Fresh(invitation, uint64_t(b["gen"].as_int()))) return;
    if (event == "invite.received") {
        DropIncoming(invitation);
        MenuIncoming in;
        in.invitation = invitation;
        in.account = b["account"].as_string();
        in.name = SafeName(b["display_name"].as_string().empty() ? b["name"].as_string() : b["display_name"].as_string());
        in.gen = uint64_t(b["gen"].as_int());
        const std::string mode = b["mode"].as_string();
        in.mode = mode == "versus_ranked" ? 0 : mode == "versus_casual" ? 1 : mode == "versus_private" ? 2 : -1;
        g.inv.incoming.push_back(std::move(in));
        std::printf("Online: invitation from %s (%s)\n", g.inv.incoming.back().name.c_str(),
                    ModeTitle(g.inv.incoming.back().mode));
    } else if (event == "invite.destination") {
        if (!g.inv.joining || g.inv.joining->invitation != invitation ||
            g.inv.joining->account != b["account"].as_string()) return;
        g.inv.joining->room = b["room"].as_u64();
        g.inv.joining->until_ms = net::now_ms() + 60000;
        DebugLog("accepted invitation destination updated to room=%llu generation=%lld",
                 (unsigned long long)g.inv.joining->room, (long long)b["gen"].as_int());
        SendDeferredJoin(net::now_ms());
    } else if (event == "invite.used") {
        ConsumeInvitation(invitation, b["account"].as_string(), b["room"].as_u64());
        DropIncoming(invitation);
    } else if (event == "invite.answered") {
        const bool mine = invitation == g.inv.sent_invitation ||
                          (g.inv.intent && invitation == g.inv.intent->invitation);
        if (!mine) return;
        if (b["accept"].as_bool()) {
            g.inv.sent_accepted = true;
            if (g.inv.intent) {
                g.inv.intent->accepted = true;
                g.inv.intent->until_ms = net::now_ms() + 60000;
            }
            Note(g.inv.sent_name + " accepted");
        } else {
            Note(g.inv.sent_name + " declined");
            g.inv.intent.reset();
            g.inv.sent_invitation.clear();
            g.inv.sent_account.clear();
            g.inv.sent_name.clear();
            g.inv.sent_mode = -1;
            g.inv.sent_accepted = false;
        }
    } else if (event == "invite.cancelled" || event == "invite.expired") {
        const bool mine = invitation == g.inv.sent_invitation ||
                          (g.inv.intent && invitation == g.inv.intent->invitation);
        DropIncoming(invitation);
        if (g.inv.joining && g.inv.joining->invitation == invitation) FailIncomingJoin();
        if (mine) {
            if (event == "invite.expired") Note(g.inv.sent_name + " did not answer");
            g.inv.intent.reset();
            g.inv.sent_invitation.clear();
            g.inv.sent_account.clear();
            g.inv.sent_name.clear();
            g.inv.sent_mode = -1;
            g.inv.sent_accepted = false;
        }
    }
}
// UserInfoA list {list @0, count @8}; a user: next @0, online id @0x18, joined sessions @0x40 and their count @0x48; a
// joined session: server u16 @2, world @4, lobby @8, room id @0x10. A friend outside a room the player may join has none,
// which the game reports as no room found.
uint8_t* UserInfoResponse(Block& b, const Json& body, const std::vector<uint64_t>& accounts) {
    uint8_t* response = b.alloc(0x10);
    uint8_t *head = nullptr, *previous = nullptr;
    uint64_t n = 0, rooms = 0;
    for (const uint64_t account : accounts) {
        const Json* row = nullptr;
        for (const Json& r : body["friends"].items())
            if (r["account"].as_u64() == account) row = &r;
        uint8_t* user = b.alloc(0x60);
        if (row) WriteOnlineId(user + 0x18, SafeName((*row)["name"].as_string()));
        if (row && (*row)["room"].as_u64() && (*row)["joinable"].as_bool()) {
            uint8_t* session = b.alloc(0x20);
            Wr<uint16_t>(session, 2, kServerId);
            Wr<uint32_t>(session, 4, 1);
            Wr<uint64_t>(session, 0x10, (*row)["room"].as_u64());
            Wr<uint8_t*>(user, 0x40, session);
            Wr<uint64_t>(user, 0x48, 1);
            ++rooms;
        }
        (previous ? Wr<uint8_t*>(previous, 0, user) : void(head = user));
        previous = user;
        ++n;
    }
    Wr<uint8_t*>(response, 0, head);
    Wr<uint64_t>(response, 8, n);
    std::printf("DEBUG_SAULO Matching2: GetUserInfoListA answered: %llu of %llu friend(s) in a room to join\n",
                (unsigned long long)rooms, (unsigned long long)n);
    return response;
}
// ---- lobby messages ----
void OnResponse(const net::LobbyMessage& m) {
    auto it = g.pending.find(m.seq);
    if (it == g.pending.end()) return;
    const Pending p = it->second;
    g.pending.erase(it);
    const int32_t error = ErrorOf(m.code);
    if (p.request_generation && p.request_generation != g.request_generation) {
        if (p.kind == Kind::kCreateJoin && !error) {
            Json body = Json::Object();
            body.set("room", m.body["room"]["id"].as_string());
            Internal("room.leave", std::move(body));
        }
        Complete(p, kErrServiceDown);
        return;
    }
    switch (p.kind) {
    case Kind::kInternal: return;
    case Kind::kMatchStart:
    case Kind::kMatchRound:
    case Kind::kMatchResult:
        if (NativeMatch* match = MatchByGeneration(p.match_generation)) {
            if (!error && p.kind == Kind::kMatchStart) NoteMatchStarted(*match, m.body["match"].as_string());
            if ((!error || m.code == "closed") && p.kind == Kind::kMatchRound)
                match->rounds_acked = std::max(match->rounds_acked, p.rounds);
            if (p.kind == Kind::kMatchResult) {
                const std::string state = m.body["state"].as_string();
                const bool terminal = state == "completed" || state == "abandoned" || state == "disputed";
                if ((!error && terminal) || m.code == "closed" || m.code == "already_reported")
                    match->result_acked = true;
                else if (!error)
                    match->result_retry_ms = net::now_ms() + 5000;
            }
            DebugLog("Worker match acknowledgment generation=%llu code=%s state=%s",
                     (unsigned long long)match->generation, m.code.c_str(), m.body["state"].as_string().c_str());
        }
        return;
    case Kind::kFriends:
        g.inv.friends_inflight = false;
        if (!error) ReadFriends(m.body);
        return;
    case Kind::kInviteList:
        if (!error) ReadInvitations(m.body);
        return;
    case Kind::kInviteSend:
        if (!error) {
            g.inv.sent_invitation = m.body["invitation"].as_string();
            g.inv.sent_gen = uint64_t(m.body["gen"].as_int());
            Fresh(g.inv.sent_invitation, g.inv.sent_gen);
            if (g.inv.intent) {
                g.inv.intent->invitation = g.inv.sent_invitation;
                g.inv.intent->gen = g.inv.sent_gen;
                g.inv.intent->room = g.room;
                g.inv.intent->until_ms = net::now_ms() + 60000;
            }
            Note(g.inv.sent_name + " invited");
            std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: invitation %s created for %s (%s)\n",
                        (unsigned long long)net::now_ms(), g.inv.sent_invitation.c_str(), g.inv.sent_name.c_str(),
                        ModeTitle(g.inv.sent_mode));
        } else {
            std::printf("Online: invitation refused (%s)\n", m.code.c_str());
            Note(g.inv.sent_name + " cannot be invited");
            g.inv.intent.reset();
            g.inv.sent_account.clear();
            g.inv.sent_name.clear();
            g.inv.sent_mode = -1;
        }
        return;
    case Kind::kInviteAnswer: {
        const std::string invitation = std::exchange(g.inv.answering, std::string());
        const MenuIncoming answered = std::exchange(g.inv.answer_payload, MenuIncoming{});
        const bool accepted = std::exchange(g.inv.answering_accept, false);
        DropIncoming(invitation);
        if (!accepted) return;
        if (error) {
            std::printf("Online: invitation could not be accepted (%s)\n", m.code.c_str());
            Note("The invitation is no longer available");
            return;
        }
        g.inv.joining = Invites::Join{invitation, answered.account, answered.name, m.body["room"].as_u64(),
                                      net::now_ms() + 60000, answered.mode >= 0 ? answered.mode : -1};
        const std::string mode = m.body["mode"].as_string();
        if (g.inv.joining->mode < 0)
            g.inv.joining->mode = mode == "versus_ranked" ? 0 : mode == "versus_casual" ? 1 : mode == "versus_private" ? 2 : -1;
        Note("Joining " + answered.name + "'s " + ModeTitle(g.inv.joining->mode));
        std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: invitation %s accepted%s (%s)\n",
                    (unsigned long long)net::now_ms(), invitation.c_str(),
                    m.body["waiting"].as_bool() ? ", waiting for its room" : "", ModeTitle(g.inv.joining->mode));
        return;
    }
    case Kind::kUdp:
        g.udp_inflight = false;
        g.udp_acked = !error;
        std::printf("Matching2: endpoint %s\n", error ? "refused" : "reported");
        if (error) {
            g.reported_port = 0;
            g.udp_retry_ms = net::now_ms() + 5000;
        }
        return;
    case Kind::kResume:
        if (!error) {
            std::printf("Matching2: seat resumed in room %llu as member 0x%x\n", (unsigned long long)g.room, g.me);
        } else {
            std::printf("Matching2: seat lost after the reconnect (%s)\n", m.code.c_str());
            g.diag.disconnect_reason = "lobby_lost";
            RoomGone(kRoomDestroyed, kCauseConnection);
        }
        PauseRelay(false);
        g.lost = false;
        g.reported_port = 0;
        g.udp_acked = false;
        g.link->release_held();
        return;
    default: break;
    }
    auto block = std::make_shared<Block>();
    const void* data = nullptr;
    if (!error) {
        if (p.kind == Kind::kWorlds) data = WorldsResponse(*block, m.body);
        if (p.kind == Kind::kRoomsExternal) {
            data = RoomsExternalResponse(*block, m.body);
            std::printf("DEBUG_SAULO Matching2: room data for %llu room(s)\n", (unsigned long long)Rd<uint64_t>(data, 8));
        }
        if (p.kind == Kind::kUserInfo) {
            ReadFriends(m.body);
            data = UserInfoResponse(*block, m.body, p.accounts);
        }
        if (p.kind == Kind::kSearch) {
            data = SearchResponse(*block, m.body, uint32_t(m.body["from"].as_int(1)), p.random);
            std::printf("Matching2: search found %u room(s)\n", Rd<uint32_t>(data, 8));
            const long long filtered = (long long)m.body["filtered"].as_int();
            const long long full = (long long)m.body["full"].as_int();
            if (filtered || full)
                std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: search left out %lld room(s) by predicates or visibility, "
                            "%lld full or reserved\n",
                            (unsigned long long)net::now_ms(), filtered, full);
        }
        if (p.kind == Kind::kLeave) {
            uint8_t* left = block->alloc(0x18);
            Wr<uint64_t>(left, 0, p.room);
            data = left;
        }
        if (p.kind == Kind::kCreateJoin) {
            data = JoinResponse(*block, m.body, p.event == kEvCreateJoinA && !p.joined);
            const std::string used = m.body["invitation"].as_string();
            for (const auto& [member, other] : g.members) {
                if (member == g.me) continue;
                const std::string account = net::u64_text(other.account);
                const bool expected = g.inv.joining && account == g.inv.joining->account;
                ConsumeInvitation(!used.empty() ? used : expected ? g.inv.joining->invitation : std::string(), account,
                                  g.room);
            }
            MaybeInviteForRoom();
            std::printf("Matching2: %s room %llu as member 0x%x (owner 0x%x, %zu member(s), %u slots)\n",
                        p.event == kEvJoinA || p.joined ? "joined" : "created", (unsigned long long)g.room, g.me,
                        g.owner, g.members.size(), g.slots);
            if (g.members.size() >= 2) {
                std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: opponent connected (room %llu, members %zu), "
                            "invitation no longer eligible\n",
                            (unsigned long long)net::now_ms(), (unsigned long long)g.room, g.members.size());
            }
        }
    } else {
        std::printf("Matching2: request 0x%04x failed: %s\n", p.event, m.code.c_str());
        if (p.event == kEvSetExternal) g.last_external.clear();
        if (p.event == kEvJoinA && g.inv.joining)
            DebugLog("native invite join attempt will wait for its destination (%s)", m.code.c_str());
        if (p.kind == Kind::kCreateJoin) {
            g.diag.connect_failure = m.code == "incompatible" ? "incompatible"
                                   : m.code == "full"
         ? "full"
                                   : error == kErrServiceDown ? "lobby_unreachable"
                                                              : "other";
        }
        if (m.code == "incompatible")
            std::printf("Online: the room is of another build, gameplay rate, DLC setting or online version (room %s, "                        "protocol %lld; this PC %s, protocol %d)\n",
                        m.body["build"].as_string().c_str(), (long long)m.body["online_protocol"].as_int(),
                        settings().build.c_str(), net::kOnlineProtocolVersion);
    }
    if (p.kind == Kind::kLeave && !data) {
        uint8_t* left = block->alloc(0x18);
        Wr<uint64_t>(left, 0, p.room);
        data = left;
    }
    // Leaving is already cancelled locally (ClearRoom ran in the call); the game hears a successful leave even if
    // the lobby could no longer answer for the seat.
    Complete(p, p.kind == Kind::kLeave ? 0 : error, block, data);
}
void OnPeer(const Json& b) {
    const uint16_t member = uint16_t(b["member"].as_int());
    const uint64_t account = b["account"].as_u64();
    const auto roster = g.members.find(member);
    if (member == g.me || !account || roster == g.members.end() || roster->second.account != account) return;
    Signal& s = g.signals[member];
    const net::Endpoint address{net::parse_ip(b["ip"].as_string()), uint16_t(b["port"].as_int())};
    std::vector<net::Endpoint> lan;
    for (const Json& c : b["lan"].items()) {
        const net::Endpoint e{net::parse_ip(c["ip"].as_string()), uint16_t(c["port"].as_int())};
        if (e.valid() && net::is_lan(e.ip) && lan.size() < 4) lan.push_back(e);
    }
    s.account = account;
    if (address != s.address || lan != s.lan || !s.changed_ms) {
        s.address = address;
        s.lan = lan;
        s.changed_ms = net::now_ms();
    }
    std::printf("Matching2: member 0x%x endpoint known (%s, %zu LAN candidate(s))\n", member,
                address.valid() ? "direct" : "no direct address", lan.size());
    const std::shared_ptr<net::PeerSocket> socket = g.socket.lock();
    if (socket && s.account) {
        socket->set_peer(s.account, Candidates(s), member);
        for (const net::Endpoint& e : Candidates(s)) socket->punch(e);
    }
}
void MemberGone(uint16_t id) {
    auto it = g.signals.find(id);
    if (it == g.signals.end()) return;
    if (const std::shared_ptr<net::PeerSocket> socket = g.socket.lock()) socket->forget_peer(it->second.account);
    g.signals.erase(it);
    p2p_forget_member(id);
}
// RoomMemberDataInternalUpdateInfoA: {member* @0, flags* @8, team* @0x10, bin attr** @0x18, count @0x20}.
void PushMemberUpdated(const Member& m) {
    auto block = std::make_shared<Block>();
    uint8_t* member = MemberStruct(*block, m);
    uint8_t* data = block->alloc(0x28);
    Wr<uint8_t*>(data, 0, member);
    Wr<uint8_t*>(data, 8, block->alloc(4));
    Wr<uint8_t*>(data, 0x10, block->alloc(1));
    const uint64_t count = Rd<uint64_t>(member, 0x50);
    uint8_t* list = block->alloc(8 * std::max<uint64_t>(count, 1));
    for (uint64_t i = 0; i < count; ++i) Wr<uint8_t*>(list, size_t(i * 8), Rd<uint8_t*>(member, 0x48) + i * 0x20);
    Wr<uint8_t*>(data, 0x18, list);
    Wr<uint64_t>(data, 0x20, count);
    PushRoomEvent(kRoomMemberUpdatedA, block, data);
}
// RoomDataInternalUpdateInfo: {room* @0, new flags* @8, previous flags* @0x10, password masks* @0x18/@0x20, groups
// @0x28/@0x30, bin attr** @0x38, count @0x40}.
void PushInternalUpdated(uint32_t previous, const Json& changed) {
    auto block = std::make_shared<Block>();
    uint8_t* data = block->alloc(0x48);
    uint8_t* room = InternalRoom(*block);
    Wr<uint8_t*>(data, 0, room);
    uint8_t* flags = block->alloc(8);
    Wr<uint32_t>(flags, 0, g.flags);
    Wr<uint32_t>(flags, 4, previous);
    Wr<uint8_t*>(data, 8, flags);
    Wr<uint8_t*>(data, 0x10, flags + 4);
    Wr<uint8_t*>(data, 0x18, block->alloc(8));
    Wr<uint8_t*>(data, 0x20, block->alloc(8));
    uint64_t count = 0;
    uint8_t* attrs = InternalAttrs(*block, changed, count);
    uint8_t* list = block->alloc(8 * std::max<uint64_t>(count, 1));
    for (uint64_t i = 0; i < count; ++i) Wr<uint8_t*>(list, size_t(i * 8), attrs + i * 0x28);
    Wr<uint8_t*>(data, 0x38, list);
    Wr<uint64_t>(data, 0x40, count);
    PushRoomEvent(kRoomInternalUpdated, block, data);
}
// Replaces the attributes `changed` names in `into`.
void MergeAttrs(Json& into, const Json& changed) {
    Json out = Json::Array();
    for (const Json& old : into.items()) {
        bool replaced = false;
        for (const Json& c : changed.items())
            if (!old.items().empty() && !c.items().empty() && c.items()[0].as_int() == old.items()[0].as_int()) replaced = true;
        if (!replaced) out.push(old);
    }
    for (const Json& c : changed.items()) out.push(c);
    into = std::move(out);
}
void OnEvent(const net::LobbyMessage& m) {
    const Json& b = m.body;
    if (m.event == "relay.closed") {
        std::printf("Matching2: the lobby stopped relaying for this connection (%s)\n", b["reason"].as_string().c_str());
        if (const std::shared_ptr<net::PeerSocket> socket = g.socket.lock()) socket->disable_relay();
        return;
    }
    if (m.event.rfind("invite.", 0) == 0) {
        OnInviteEvent(m.event, b);
        return;
    }
    if (m.event.rfind("friend", 0) == 0) {
        g.inv.friends_at = 0;
// read again at the next pump
        return;
    }
    if (!g.room || b["room"].as_u64() != g.room) return;
    auto block = std::make_shared<Block>();
    if (m.event == "room.member_joined") {
        const Member joined = MemberOf(b["member"]);
        if (g.inv.intent && net::u64_text(joined.account) == g.inv.intent->account)
            ConsumeInvitation(g.inv.intent->invitation, net::u64_text(joined.account), g.room);
        else if (g.inv.intent && g.members.size() + 1 >= g.slots)
            CancelIntent("room full");
        g.members[joined.id] = joined;
        std::printf("Matching2: member 0x%x joined (DLC %s)\n", joined.id, joined.dlc ? "on" : "off");
        if (g.members.size() >= 2) {
            std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: opponent connected (room %llu, members %zu), "
                        "invitation no longer eligible\n",
                        (unsigned long long)net::now_ms(), (unsigned long long)g.room, g.members.size());
        }
        uint8_t* data = block->alloc(0x10);
        Wr<uint8_t*>(data, 0, MemberStruct(*block, joined));
        PushRoomEvent(kRoomMemberJoinedA, block, data);
    } else if (m.event == "room.member_left") {
        const uint16_t id = uint16_t(b["member"].as_int());
        if (id != g.me && (id == g.owner_leaving || (id == g.owner && !(g.flags & kFlagOwnerAutoGrant)))) {
            OwnerLeft(id, b["why"].as_string());
            return;
        }
        Member left;
        left.id = id;
        if (g.members.count(id)) left = g.members[id];
        g.members.erase(id);
        MemberGone(id);
        const std::string why = b["why"].as_string();
        std::printf("Matching2: member 0x%x left (%s)\n", id, why.c_str());
        g.diag.disconnect_reason = why == "disconnect" ? "timeout" : "peer_left";
        if (g.match) {
            NetReport("disconnect", why == "disconnect" ? "timeout" : why == "kicked" ? "kicked" : "peer_left");
            FinishMatch(why != "leave");
        }
        uint8_t* data = block->alloc(0x10);
        Wr<uint8_t*>(data, 0, MemberStruct(*block, left));
        PushRoomEvent(kRoomMemberLeftA, block, data);
    } else if (m.event == "room.member_updated") {
        const Member updated = MemberOf(b["member"]);
        const auto roster = g.members.find(updated.id);
        if (updated.id == g.me || roster == g.members.end() || roster->second.account != updated.account) return;
        DebugLog("member 0x%x data updated: %s", updated.id, AttrSummary(b["member"]["bin"]).c_str());
        g.members[updated.id] = updated;
        PushMemberUpdated(updated);
    } else if (m.event == "room.internal") {
        const uint32_t previous = g.flags;
        g.flags = uint32_t(b["flags"].as_int());
        MergeAttrs(g.bin_int, b["bin_int"]);
        PushInternalUpdated(previous, b["bin_int"]);
        if ((previous & kFlagClosed) && !(g.flags & kFlagClosed)) FinishMatch(false);
    } else if (m.event == "room.owner") {
        const uint16_t from = uint16_t(b["from"].as_int());
        if (from != g.me && !(g.flags & kFlagOwnerAutoGrant)) {
            g.owner_leaving = from;
            DebugLog("room owner 0x%x leaving a room without owner auto-grant; waiting for its leave", from);
            return;
        }
        g.owner = uint16_t(b["to"].as_int());
        std::printf("Matching2: room owner 0x%x -> 0x%x\n", from, g.owner);
        uint8_t* data = block->alloc(0x10);
        Wr<uint16_t>(data, 0, from);
        Wr<uint16_t>(data, 2, g.owner);
        PushRoomEvent(kRoomOwnerChanged, block, data);
    } else if (m.event == "room.kicked" || m.event == "room.gone") {
        const bool kicked = m.event == "room.kicked";
        std::printf("Matching2: %s\n", kicked ? "kicked from the room" : "the room was closed");
        RoomGone(kicked ? kRoomKicked : kRoomDestroyed, kicked ? kCauseKicked : kCauseServer);
    } else if (m.event == "match.started") {
        if (g.match) NoteMatchStarted(*g.match, b["match"].as_string());
        else g.announced_match = b["match"].as_string();
    } else if (m.event == "match.ended") {
        DebugLog("Worker settled match (%s)", b["state"].as_string().c_str());
    } else if (m.event == "peer") {
        OnPeer(b);
    } else if (m.event == "peer.gone") {
        MemberGone(uint16_t(b["member"].as_int()));
    }
}
void NoteRelayCapability(const Json& hello_reply) {
    const net::RelayCapability capability = net::relay_capability(hello_reply);
    g.relay_capable = capability.usable();
    std::printf("Matching2: lobby relay %s\n", g.relay_capable ? "available as a fallback" : "not offered");
    ConfigureRelay();
}
void NoteLobbyAddress(const std::string& ip) {
    g.your_ip = g.public_ip = net::parse_ip(ip);
    g.lobby_on_lan = net::is_lan(net::classify_text(ip));
}
void OnLink(const net::LobbyMessage& m) {
    using K = net::LobbyMessage::Kind;
    if (m.kind == K::kUp) {
        NoteRelayCapability(m.body);
        g.up = true;
        g_service = 2;
        g.activity_sent.clear();
        if (g.diag.connect_failure == "lobby_unreachable") g.diag.connect_failure = "none";
        NoteLobbyAddress(m.body["ip"].as_string());
        std::printf("Matching2: signed in to the lobby as %s (build %s, lobby %s)\n", settings().online_id.c_str(),
                    settings().build.c_str(), m.body["backend"].as_string().empty() ? "?" : m.body["backend"].as_string().c_str());
        if (g.start_wanted) PushContextEvent(kCtxStarted, 0);
    } else if (m.kind == K::kLost) {
        g.lost = true;
        g.udp_inflight = false;
        PauseRelay(true);
        std::printf("Matching2: lobby connection lost; the game is not told while it reconnects\n");
    } else if (m.kind == K::kBack) {
        NoteRelayCapability(m.body);
        NoteLobbyAddress(m.body["ip"].as_string());
        g.activity_sent.clear();
        if (g.room) {
            Json body = Json::Object();
            body.set("room", net::u64_text(g.room));
            body.set("member", int64_t(g.me));
            const uint32_t seq = g.link->request("room.resume", std::move(body), true);
            g.pending[seq] = OfKind(Kind::kResume);
        } else {
            PauseRelay(false);
            g.lost = false;
            g.reported_port = 0;
            g.link->release_held();
        }
    } else if (m.kind == K::kDown) {
        PauseRelay(false);
        g.relay_capable = false;
        ConfigureRelay();
        g.up = false;
        g.down = true;
        g.lost = false;
        g_service = 3;
        g.matchmaking_mode = -1;
        g.ranked_matchmaking = false;
        ForgetIntent();
        g.udp_inflight = g.udp_acked = false;
        g.reported_port = 0;
        g.reported_ip = 0;
        g.udp_retry_ms = 0;
        std::printf("Matching2: lobby unavailable (%s)%s\n", m.code.c_str(),
                    m.code == "wrong_game" || m.code == "proto" ? ": this lobby does not serve this version of the game" : "");
        if (g.room) g.diag.disconnect_reason = "lobby_lost";
        else g.diag.connect_failure = "lobby_unreachable";
        for (auto& [seq, p] : g.pending) Complete(p, p.kind == Kind::kLeave ? 0 : kErrServiceDown);
        g.pending.clear();
        CancelDeferredJoin(kErrServiceDown);
        g.inv.answering.clear();
        g.inv.answer_payload = MenuIncoming{};
        g.inv.answering_accept = false;
        g.retry_ms = net::now_ms() + 30000;
        RoomGone(kRoomDestroyed, kCauseConnection, kErrServiceDown);
        if (g.start_wanted) PushContextEvent(kCtxStartOver, kErrServiceDown);
    }
}
// Our endpoint goes to the lobby once the game's socket is bound and STUN / UPnP had their chance.
void ReportEndpoint(uint64_t now) {
    std::shared_ptr<net::PeerSocket> socket = peer_socket();
    if (socket != g.socket.lock()) {
        g.socket = socket;
        SetRelayEnds(g.link.get(), socket);
        g.bound_ms = now;
        g.reported_port = 0;
        g.udp_acked = false;
        g.udp_inflight = false;
        ApplyPeers();
    }
    if (!socket || !g.up || g.lost || g.udp_inflight || now < g.udp_retry_ms) return;
    net::Endpoint mapped;
    const net::StunState stun = socket->stun(&mapped);
    const UpnpView upnp = upnp_view();
    const bool pending = stun == net::StunState::kRunning || upnp.working;
    if (!g.lobby_on_lan && pending && now - g.bound_ms < kEndpointWaitMs) return;
    const net::EndpointChoice choice = net::choose_endpoint(g.your_ip, g.lobby_on_lan, socket->port(), stun, mapped,
                                                            upnp.mapped ? upnp.external : net::Endpoint{});
    g.public_ip = choice.ip;
    if (choice.port == g.reported_port && choice.ip == g.reported_ip) return;
    Json body = Json::Object();
    body.set("port", int64_t(choice.port));
    if (choice.ip != g.your_ip) body.set("public_ip", net::ip_text(choice.ip));
    Json lan = Json::Array();
    std::vector<uint32_t> addresses = net::local_ipv4_addresses();
    addresses.insert(addresses.begin(), net::parse_ip("127.0.0.1"));
    for (const uint32_t ip : addresses) {
        if (!net::is_lan(ip) || lan.size() >= 4) continue;
        Json c = Json::Object();
        c.set("ip", net::ip_text(ip));
        c.set("port", int64_t(socket->port()));
        lan.push(std::move(c));
    }
    body.set("lan", std::move(lan));
    std::printf("Matching2: %s\n", net::endpoint_choice_text(choice, g.relay_capable).c_str());
    g.reported_port = choice.port;
    g.reported_ip = choice.ip;
    g.udp_inflight = true;
    const uint32_t seq = g.link->request("udp", std::move(body));
    g.pending[seq] = OfKind(Kind::kUdp);
}
// One bounded line for bug reports. Caller holds g_mutex.
void SessionSummary(const char* why) {
    int rtt = -1;
    for (const auto& [member, m] : g.members)
        if (member != g.me) rtt = std::max(rtt, p2p_rtt_ms(member));
    static const char* const kService[] = {"off", "connecting", "connected", "unavailable"};
    const P2pTotals t = p2p_totals();
    const Diagnostics& d = g.diag;
    std::printf("Online session: service=%s mode=%s lobby_state=%s role=%s protocol=%d connect_failure=%s "                "disconnect_reason=%s rtt_ms=%d packets_sent=%llu packets_received=%llu packets_lost=%llu "                "retransmits=%llu matches=%llu (%s)\n",
                kService[std::clamp(g_service.load(), 0, 3)], d.mode.c_str(), d.lobby_state.c_str(), d.role.c_str(),
                net::kOnlineProtocolVersion, d.connect_failure.c_str(), d.disconnect_reason.c_str(), std::max(rtt, 0),
                (unsigned long long)t.sent, (unsigned long long)t.received, (unsigned long long)t.dropped,
                (unsigned long long)t.resends, (unsigned long long)d.matches, why);
}
// A member's link starts once its endpoint is known and settled and ours reached the lobby (or waited long enough);
// signaling reports it active to the game when that link is connected.
void LinkMembers(uint64_t now) {
    if (!g.room || g.socket.expired()) return;
    const bool ready = g.udp_acked || now - g.bound_ms > kEstablishWaitMs;
    for (auto& [member, s] : g.signals) {
        if (member == g.me || !s.account || !g.members.count(member)) continue;
        if (!s.linked && ready && now - s.changed_ms >= kSettleMs) {
            s.linked = true;
            s.linked_ms = now;
            std::printf("Matching2: member 0x%x linking%s\n", member,
                        Candidates(s).empty() ? " through the relay (no direct endpoint)" : "");
            p2p_set_member(member, s.account);
        }
        if (s.linked && !s.established && p2p_member_connected(member)) {
            s.established = true;
            std::printf("Matching2: member 0x%x connected\n", member);
            SessionSummary("connected");
        }
        if (s.linked && !s.established && !s.failure_reported && now - s.linked_ms > kSignalingTimeoutMs) {
            s.failure_reported = true;
            g.diag.connect_failure = g.relay_capable ? "signaling_timeout" : "relay_unavailable";
            std::printf("Matching2: member 0x%x not connected after %llu s\n", member,
                        (unsigned long long)(kSignalingTimeoutMs / 1000));
            NetReport("connect_failed", g.relay_capable ? "timeout" : "relay_unavailable");
        }
    }
}
// The lobby link (again after it went down). Caller holds g_mutex.
bool StartLink() {
    const Settings& s = settings();
    if (s.config.lobby.empty()) {
        g_service = 3;
        return false;
    }
    g_service = 1;
    SetRelayEnds(nullptr, g.socket.lock());
    g.link.reset();
    g.down = g.up = g.lost = false;
    g.activity_sent.clear();
    g.udp_inflight = g.udp_acked = false;
    g.reported_port = 0;
    g.reported_ip = 0;
    g.relay_capable = false;
    net::LobbyLink::Options options;
    options.url = s.config.lobby;
    options.hello = HelloBody;
    g.link = std::make_unique<net::LobbyLink>(std::move(options));
    g.link->set_binary_sink(ReceiveRelayFrame);
    SetRelayEnds(g.link.get(), g.socket.lock());
    g.link->start();
    std::printf("Online: connecting to the lobby\n");
    return true;
}
void HandleLobbyMessages() {
    if (!g.link) return;
    net::LobbyMessage m;
    while (g.link->poll(m)) {
        if (m.kind == net::LobbyMessage::Kind::kResponse) OnResponse(m);
        else if (m.kind == net::LobbyMessage::Kind::kEvent) OnEvent(m);
        else OnLink(m);
    }
}
std::mutex g_pumping;
// ---- entry points ----
CFB_SYSV int32_t m2_initialize(const void* param) {
    (void)param;
    std::lock_guard<std::mutex> lock(g_mutex);
    g.initialized = true;
    return 0;
}
CFB_SYSV int32_t m2_terminate() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g.initialized = false;
    return 0;
}
// CreateContextA {user id @0, service label @4, size @8}.
CFB_SYSV int32_t m2_create_context(const void* param, uint16_t* context) {
    (void)param;
    if (!context) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    *context = kContextId;
    g.context = true;
    return 0;
}
CFB_SYSV int32_t m2_register_context_callback(void* callback, void* arg) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g.context_cb = reinterpret_cast<ContextCallback>(callback);
    g.context_arg = arg;
    return 0;
}
CFB_SYSV int32_t m2_context_start(uint16_t context, uint64_t timeout) {
    (void)context, (void)timeout;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g.context) return kErrNotStarted;
    g.start_wanted = true;
    if (g.diag.lobby_state == "none") g.diag.lobby_state = "browsing";
    if (g.link && !g.down) {
        if (g.up) PushContextEvent(kCtxStarted, 0);
        return 0;
    }
    if (!StartLink()) {
        std::printf("Matching2: no lobby server is set; online play is unavailable\n");
        PushContextEvent(kCtxStartOver, kErrServiceDown);
        return 0;
    }
    std::printf("Matching2: going online\n");
    return 0;
}
void Stop() {
    CancelIntent("matchmaking cancelled");
    CancelDeferredJoin(kErrServiceDown);
    g.inv.staged.reset();
    g.inv.answering.clear();
    g.inv.answer_payload = MenuIncoming{};
    g.inv.answering_accept = false;
    if (g.inv.joining && g.inv.joining->begun) FailIncomingJoin();
    g.inv.failed_join_mode = -1;
    ++g.request_generation;
    FinishMatch(false);
    if (g.room && LinkUsable()) {
        Json body = Json::Object();
        body.set("room", net::u64_text(g.room));
        Internal("room.leave", std::move(body));
    }
    ClearRoom();
    g.start_wanted = false;
    g.matchmaking_mode = -1;
    g.ranked_matchmaking = false;
    g.reported_port = 0;
    g.udp_acked = false;
}
CFB_SYSV int32_t m2_context_stop(uint16_t context) {
    (void)context;
    std::lock_guard<std::mutex> lock(g_mutex);
    Stop();
    PushContextEvent(kCtxStopped, 0);
    std::printf("Matching2: offline\n");
    return 0;
}
CFB_SYSV int32_t m2_abort_context_start(uint16_t context) {
    (void)context;
    std::lock_guard<std::mutex> lock(g_mutex);
    g.start_wanted = false;
    return 0;
}
CFB_SYSV int32_t m2_destroy_context(uint16_t context) {
    (void)context;
    std::lock_guard<std::mutex> lock(g_mutex);
    g.context = false;
    return 0;
}
CFB_SYSV int32_t m2_get_server_id(uint16_t context, uint16_t* server) {
    (void)context;
    if (!server) return kErrInvalid;
    *server = kServerId;
    return 0;
}
CFB_SYSV int32_t m2_set_default_request_opt(uint16_t context, const void* opt) {
    (void)context;
    std::lock_guard<std::mutex> lock(g_mutex);
    g.default_cb = opt ? Rd<RequestCallback>(opt, 0) : nullptr;
    g.default_arg = opt ? Rd<void*>(opt, 8) : nullptr;
    return 0;
}
// GetWorldInfoList {server id u16 @0}: the lobby answers, so a world list proves the service is there.
CFB_SYSV int32_t m2_get_world_info_list(uint16_t context, const void* request, const void* opt, uint32_t* id) {
    (void)context, (void)request;
    std::lock_guard<std::mutex> lock(g_mutex);
    g.matchmaking_mode = -1;
    g.ranked_matchmaking = false;
    const uint32_t r = Issue(Kind::kWorlds, "worlds", Json::Object(), opt, kEvWorlds);
    if (id) *id = r;
    return 0;
}
// CreateJoinRoomA: max slots u16 @0, flags @8, world @0xc, internal attrs @0x60/@0x68, searchable int attrs @0x70/@0x78,
// external attrs @0x90/@0x98, member attrs @0xa0/@0xa8.
CFB_SYSV int32_t m2_create_join_room(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    const uint16_t wanted = Rd<uint16_t>(request, 0);
    if (!wanted) return kErrInvalid;
    Json body = Json::Object();
    body.set("world", int64_t(std::max<uint32_t>(1, Rd<uint32_t>(request, 0xc))));
    body.set("slots", int64_t(std::clamp<uint16_t>(wanted, 1, 2)));
    body.set("flags", int64_t(Rd<uint32_t>(request, 8)));
    const Json ints = IntAttrs(Rd<const uint8_t*>(request, 0x70), Rd<uint64_t>(request, 0x78));
    int mode = -1;
    for (const Json& pair : ints.items())
        if (pair.items()[0].as_int() == kModeAttr) mode = int(pair.items()[1].as_int());
    if (const char* name = ModeName(mode)) body.set("mode", name);
    body.set("ints", ints);
    body.set("bin_int", BinAttrs(Rd<const uint8_t*>(request, 0x60), Rd<uint64_t>(request, 0x68)));
    body.set("bin_ext", BinAttrs(Rd<const uint8_t*>(request, 0x90), Rd<uint64_t>(request, 0x98)));
    body.set("member_bin", BinAttrs(Rd<const uint8_t*>(request, 0xa0), Rd<uint64_t>(request, 0xa8)));
    std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: Make: create a public room (slots %u, flags 0x%x, mode %d, ints %s)\n",
                (unsigned long long)net::now_ms(), wanted, Rd<uint32_t>(request, 8), mode, ints.dump().c_str());
    if (g.inv.intent && g.inv.intent->mode != mode) CancelIntent("mode changed");
    if (g.inv.staged && g.inv.staged->mode != mode) g.inv.staged.reset();
    if (g.inv.failed_join_mode >= 0 && g.inv.failed_join_mode == mode) {
        g.inv.failed_join_mode = -1;
        const Pending p = GamePending(Kind::kCreateJoin, opt, kEvCreateJoinA);
        Complete(p, kErrNoRoom);
        if (id) *id = p.request;
        return 0;
    }
    // The invited guest already knows its opponent: its native Make joins the inviter's room instead of creating a
    // temporary one. The callback is still the game's CreateJoinRoomA answer, which native PSN also uses for a join.
    if (g.inv.joining && g.inv.joining->begun && (g.inv.joining->mode < 0 || g.inv.joining->mode == mode)) {
        if (!LinkUsable()) {
            const Pending p = GamePending(Kind::kCreateJoin, opt, kEvCreateJoinA);
            Complete(p, kErrServiceDown);
            if (id) *id = p.request;
            return 0;
        }
        DropPreviousRoom("accepted invitation");
        g.matchmaking_mode = mode == 0 || mode == 1 ? mode : -1;
        g.ranked_matchmaking = mode == 0;
        Pending p = GamePending(Kind::kCreateJoin, opt, kEvCreateJoinA);
        p.joined = true;
        const uint32_t request_id = p.request;
        Json join = Json::Object();
        join.set("member_bin", BinAttrs(Rd<const uint8_t*>(request, 0xa0), Rd<uint64_t>(request, 0xa8)));
        if (const std::string* invitation = InviteForMode(-1)) join.set("invitation", *invitation);
        CancelDeferredJoin(kErrNoRoom);
        if (g.inv.joining->room) {
            join.set("room", net::u64_text(g.inv.joining->room));
            p.issued_ms = net::now_ms();
            const uint32_t seq = g.link->request("room.join", std::move(join));
            g.pending[seq] = std::move(p);
            DebugLog("invited guest joins the intended room %llu directly",
                     (unsigned long long)g.inv.joining->room);
        } else {
            g.deferred_join = DeferredJoin{std::move(p), std::move(join), net::now_ms() + 5000};
            std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: invited guest waits for the intended room\n",
                        (unsigned long long)net::now_ms());
        }
        if (id) *id = request_id;
        return 0;
    }
    if (const std::string* invitation = InviteForMode(mode)) body.set("invitation", *invitation);
    DropPreviousRoom("room.create");
    g.matchmaking_mode = mode == 0 || mode == 1 ? mode : -1;
    g.ranked_matchmaking = mode == 0;
    Pending p = GamePending(Kind::kCreateJoin, opt, kEvCreateJoinA);
    const uint32_t r = Issue(p, "room.create", std::move(body));
    if (id) *id = r;
    return 0;
}
// JoinRoomA: room id u64 @0, password* @8, member attrs @0x18/@0x20.
CFB_SYSV int32_t m2_join_room(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    Json body = Json::Object();
    body.set("room", net::u64_text(Rd<uint64_t>(request, 0)));
    body.set("member_bin", BinAttrs(Rd<const uint8_t*>(request, 0x18), Rd<uint64_t>(request, 0x20)));
    std::printf("Matching2: join room %llu\n", (unsigned long long)Rd<uint64_t>(request, 0));
    if (g.inv.failed_join_mode >= 0) {
        g.inv.failed_join_mode = -1;
        const Pending p = GamePending(Kind::kCreateJoin, opt, kEvJoinA);
        Complete(p, kErrNoRoom);
        if (id) *id = p.request;
        return 0;
    }
    if (const std::string* invitation = InviteForMode(-1)) body.set("invitation", *invitation);
    DropPreviousRoom("room.join");
    const uint32_t r = Issue(Kind::kCreateJoin, "room.join", std::move(body), opt, kEvJoinA);
    if (id) *id = r;
    return 0;
}
CFB_SYSV int32_t m2_leave_room(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    const uint64_t room = Rd<uint64_t>(request, 0);
    if (room == g.room) FinishMatch(false);
    std::printf("Matching2: leave room %llu\n", (unsigned long long)room);
    Pending p = GamePending(Kind::kLeave, opt, kEvLeave);
    p.room = room;
    p.cancel_ms = net::now_ms() + 2000;
    uint32_t r = p.request;
    if (LinkUsable()) {
        Json body = Json::Object();
        body.set("room", net::u64_text(room));
        r = Issue(p, "room.leave", std::move(body));
    } else {
        Complete(p, 0);
    }
    if (id) *id = r;
    if (room == g.room) ClearRoom();
    return 0;
}
// Search int filter operators as the game's Matching2 uses them (Catherine's Ranked search: attr 0x4c >= lower bound,
// 0x4c <= upper bound, 0x4d == mode).
const char* SearchOperator(int op) {
    static const char* const kNames[] = {"==", "!=", "<", "<=", ">", ">="};
    return op >= 1 && op <= 6 ? kNames[op - 1] : "?";
}
// SearchRoom: option u8 @0 (0x10 random order), world @4, start @0x10, max @0x14, flag filter @0x18, flag attr @0x1c,
// int filters @0x20/@0x28 (16 bytes: operator u8 @0, attr u16 @8, value u32 @0xc).
CFB_SYSV int32_t m2_search_room(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    const uint32_t start = std::max<uint32_t>(1, Rd<uint32_t>(request, 0x10));
    Json body = Json::Object();
    body.set("from", int64_t(start));
    body.set("count", int64_t(20));
    body.set("world", int64_t(Rd<uint32_t>(request, 4)));
    body.set("flag_mask", int64_t(Rd<uint32_t>(request, 0x18)));
    body.set("flag_value", int64_t(Rd<uint32_t>(request, 0x1c)));
    Json filters = Json::Array();
    std::string predicates;
    const uint8_t* list = Rd<const uint8_t*>(request, 0x20);
    const uint64_t n = Rd<uint64_t>(request, 0x28);
    int search_mode = -1;
    for (uint64_t i = 0; list && i < n && i < 16; ++i) {
        const uint8_t op = list[i * 16];
        if (op < 1 || op > 6) continue;
        const uint16_t attr = Rd<uint16_t>(list, size_t(i * 16 + 8));
        const uint32_t value = Rd<uint32_t>(list, size_t(i * 16 + 0xc));
        if (op == 1 && attr == kModeAttr && value <= 2) search_mode = int(value);
        Json f = Json::Array();
        f.push(int64_t(attr));
        f.push(int64_t(op));
        f.push(int64_t(value));
        filters.push(std::move(f));
        char one[40];
        std::snprintf(one, sizeof(one), "%s0x%x%s%u", predicates.empty() ? "" : ", ", unsigned(attr), SearchOperator(op),
                      unsigned(value));
        predicates += one;
    }
    if (predicates.empty()) predicates = "none";
    std::printf("DEBUG_SAULO Matching2 [t=%llu ms]: search world %u from %u flags 0x%x/0x%x: %s\n",
                (unsigned long long)net::now_ms(), Rd<uint32_t>(request, 4), start, Rd<uint32_t>(request, 0x18),
                Rd<uint32_t>(request, 0x1c), predicates.c_str());
    body.set("filters", std::move(filters));
    Pending p = GamePending(Kind::kSearch, opt, kEvSearchA);
    if (g.inv.failed_join_mode >= 0 && (search_mode < 0 || search_mode == g.inv.failed_join_mode)) {
        g.inv.failed_join_mode = -1;
        Complete(p, kErrNoRoom);
        if (id) *id = p.request;
        return 0;
    }
    if (const std::string* invitation = InviteForMode(search_mode)) body.set("invitation", *invitation);
    p.random = (request[0] & 0x10) != 0;
    const uint32_t r = Issue(p, "room.search", std::move(body));
    if (id) *id = r;
    return 0;
}
// SetRoomDataInternal: room u64 @0, flag filter @8, flag attr @0xc, attrs @0x10/@0x18. The owner closes the full room
// for play here, which starts the match.
CFB_SYSV int32_t m2_set_room_internal(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    const uint32_t mask = Rd<uint32_t>(request, 8), value = Rd<uint32_t>(request, 0xc);
    Json body = Json::Object();
    body.set("room", net::u64_text(Rd<uint64_t>(request, 0)));
    body.set("flag_mask", int64_t(mask));
    body.set("flag_value", int64_t(value));
    const Json attrs = BinAttrs(Rd<const uint8_t*>(request, 0x10), Rd<uint64_t>(request, 0x18));
    body.set("bin_int", attrs);
    if (Rd<uint64_t>(request, 0) == g.room) {
        g.flags = (g.flags & ~mask) | (value & mask);
        MergeAttrs(g.bin_int, attrs);
        if (!(g.flags & kFlagClosed) && g.match) {
            FinishMatch(false);
            g.diag.lobby_state = "waiting";
        }
    }
    const uint32_t r = Issue(Kind::kGame, "room.set_internal", std::move(body), opt, kEvSetInternal);
    if (id) *id = r;
    return 0;
}
// SetRoomDataExternal: room u64 @0, int attrs @8/@0x10, external attrs @0x28/@0x30. Unchanged repeats are answered here.
CFB_SYSV int32_t m2_set_room_external(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    Json body = Json::Object();
    body.set("room", net::u64_text(Rd<uint64_t>(request, 0)));
    const Json ints = IntAttrs(Rd<const uint8_t*>(request, 8), Rd<uint64_t>(request, 0x10));
    for (const Json& pair : ints.items())
        if (pair.items()[0].as_int() == kModeAttr) g.mode = int(pair.items()[1].as_int());
    body.set("ints", ints);
    body.set("bin_ext", BinAttrs(Rd<const uint8_t*>(request, 0x28), Rd<uint64_t>(request, 0x30)));
    const std::string text = body.dump();
    uint32_t r;
    if (text == g.last_external) {
        const Pending p = GamePending(Kind::kGame, opt, kEvSetExternal);
        Complete(p, 0);
        r = p.request;
    } else {
        g.last_external = text;
        r = Issue(Kind::kGame, "room.set_external", std::move(body), opt, kEvSetExternal);
    }
    if (id) *id = r;
    return 0;
}
// SetRoomMemberDataInternal: room @0, member u16 @8 (0: self), team @0xa, flags @0x10, bin attrs @0x18/@0x20.
CFB_SYSV int32_t m2_set_member_internal(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    const uint16_t member = Rd<uint16_t>(request, 8);
    const uint64_t room = Rd<uint64_t>(request, 0);
    if (!g.room || room != g.room || (member && member != g.me)) {
        const Pending p = GamePending(Kind::kGame, opt, kEvSetMember);
        Complete(p, !g.room || room != g.room ? kErrNoRoom : kErrNoMember);
        if (id) *id = p.request;
        return 0;
    }
    Json body = Json::Object();
    body.set("room", net::u64_text(room));
    body.set("member", int64_t(member ? member : g.me));
    const Json bin = BinAttrs(Rd<const uint8_t*>(request, 0x18), Rd<uint64_t>(request, 0x20));
    body.set("member_bin", bin);
    DebugLog("own member data set: %s", AttrSummary(bin).c_str());
    if (g.members.count(g.me)) MergeAttrs(g.members[g.me].bin, bin);
    const uint32_t r = Issue(Kind::kGame, "room.set_member", std::move(body), opt, kEvSetMember);
    if (id) *id = r;
    return 0;
}
// The game never reads this answer; member data reaches it through member events.
CFB_SYSV int32_t m2_get_member_internal(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    const Pending p = GamePending(Kind::kGame, opt, kEvGetMember);
    Complete(p, g.room == Rd<uint64_t>(request, 0) ? 0 : kErrNoRoom);
    if (id) *id = p.request;
    return 0;
}
// GetRoomDataExternalList: room ids @0 with their count @8.
CFB_SYSV int32_t m2_get_rooms_external(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    const uint64_t* ids = Rd<const uint64_t*>(request, 0);
    const uint64_t n = Rd<uint64_t>(request, 8);
    if (!ids || !n || n > 20) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    Json rooms = Json::Array();
    for (uint64_t i = 0; i < n; ++i) rooms.push(net::u64_text(ids[i]));
    Json body = Json::Object();
    body.set("rooms", std::move(rooms));
    const uint32_t r = Issue(Kind::kRoomsExternal, "room.external", std::move(body), opt, kEvRoomsExternalA);
    if (id) *id = r;
    return 0;
}
// GetUserInfoListA (a friend's room): friends' rooms are not offered to the game; an empty list {list @0, count @8}.
// GetUserInfoListA {server u16 @0, account ids @8, count @0x10}: the friends the game's Search picked, with the room each
// sits in, read fresh from the lobby (event 0x7008).
CFB_SYSV int32_t m2_get_user_info_list(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    Pending p = GamePending(Kind::kUserInfo, opt, kEvUserInfoA);
    const uint64_t* ids = Rd<const uint64_t*>(request, 8);
    for (uint64_t i = 0; ids && i < Rd<uint64_t>(request, 0x10) && i < 8; ++i) p.accounts.push_back(ids[i]);
    std::printf("DEBUG_SAULO Matching2: GetUserInfoListA for %zu friend(s)\n", p.accounts.size());
    const uint32_t r = Issue(p, "friends.list", Json::Object());
    if (id) *id = r;
    return 0;
}
// ---- the game's Friend List dialog: its Search picks the friend whose room it joins ----
enum : int32_t { kDialogNone = 0, kDialogInitialized = 1, kDialogRunning = 2, kDialogFinished = 3 };
constexpr int32_t kDialogBusy = int32_t(0x80b80003);
CFB_SYSV int32_t friend_dialog_ok() { return 0; }
// OpenA(param): param mode @0x40 is single selection. An accepted invitation answers at once with its host.
CFB_SYSV int32_t friend_dialog_open(const uint8_t* param) {
    (void)param;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g.inv.dialog == Invites::Dialog::kRunning) return kDialogBusy;
    g.inv.dialog_picked = false;
    g.inv.dialog_account.clear();
    g.inv.dialog_name.clear();
    if (g.inv.joining && g.inv.joining->mode == 2 && net::now_ms() <= g.inv.joining->until_ms) {
        g.inv.dialog = Invites::Dialog::kFinished;
        g.inv.dialog_picked = true;
        g.inv.dialog_account = g.inv.joining->account;
        g.inv.dialog_name = g.inv.joining->name;
        std::printf("DEBUG_SAULO Matching2: Search: the accepted invitation picks %s\n", g.inv.dialog_name.c_str());
        return 0;
    }
    g.inv.dialog = Invites::Dialog::kRunning;
    g.inv.friends_at = 0;
    std::printf("DEBUG_SAULO Matching2: Search: friend list opened\n");
    return 0;
}
CFB_SYSV int32_t friend_dialog_status() {
    std::lock_guard<std::mutex> lock(g_mutex);
    switch (g.inv.dialog) {
    case Invites::Dialog::kRunning: return kDialogRunning;
    case Invites::Dialog::kFinished: return kDialogFinished;
    default: return kDialogInitialized;
    }
}
// GetResultA(result 0x58): result @4 (0 picked, 1 cancelled), online id @8, account id @0x20.
CFB_SYSV int32_t friend_dialog_result(uint8_t* result) {
    if (!result) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g.inv.dialog != Invites::Dialog::kFinished) return kDialogBusy;
    Wr<uint32_t>(result, 0, 0);
    Wr<int32_t>(result, 4, g.inv.dialog_picked ? 0 : 1);
    if (g.inv.dialog_picked) {
        WriteOnlineId(result + 8, g.inv.dialog_name);
        Wr<uint64_t>(result, 0x20, std::strtoull(g.inv.dialog_account.c_str(), nullptr, 10));
    }
    std::printf("DEBUG_SAULO Matching2: Search: friend list %s\n", g.inv.dialog_picked ? "picked a friend" : "cancelled");
    g.inv.dialog = Invites::Dialog::kNone;
    return 0;
}
CFB_SYSV int32_t friend_dialog_terminate() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g.inv.dialog = Invites::Dialog::kNone;
    return 0;
}
// KickoutRoomMember: room @0, member u16 @8.
CFB_SYSV int32_t m2_kickout(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    Json body = Json::Object();
    body.set("room", net::u64_text(Rd<uint64_t>(request, 0)));
    body.set("member", int64_t(Rd<uint16_t>(request, 8)));
    const uint32_t r = Issue(Kind::kGame, "room.kick", std::move(body), opt, kEvKick);
    if (id) *id = r;
    return 0;
}
// Room messages: the receiving game ignores them (its room message callback is empty), so none travel.
CFB_SYSV int32_t m2_send_room_message(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context, (void)request;
    std::lock_guard<std::mutex> lock(g_mutex);
    const Pending p = GamePending(Kind::kGame, opt, kEvRoomMessage);
    Complete(p, g.room ? 0 : kErrNoRoom);
    if (id) *id = p.request;
    return 0;
}
// SignalingGetPingInfo {room @0}: {server u16 @0, world @4, room @8, rtt u32 @0x10 (microseconds)}. A searched room has
// no link yet: its round trip is not known and reads 0, as the game's own room list would show no measurement.
CFB_SYSV int32_t m2_ping_info(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    auto block = std::make_shared<Block>();
    uint8_t* data = block->alloc(0x20);
    const uint64_t room = Rd<uint64_t>(request, 0);
    int worst = -1;
    if (room == g.room)
        for (const auto& [member, m] : g.members)
            if (member != g.me) worst = std::max(worst, p2p_rtt_ms(member));
    Wr<uint16_t>(data, 0, kServerId);
    Wr<uint32_t>(data, 4, g.world);
    Wr<uint64_t>(data, 8, room);
    Wr<uint32_t>(data, 0x10, uint32_t(std::max(worst, 0)) * 1000);
    const Pending p = GamePending(Kind::kGame, opt, kEvPingInfo);
    Complete(p, 0, block, data);
    if (id) *id = p.request;
    return 0;
}
CFB_SYSV int32_t m2_register_room_callback(uint16_t context, void* callback, void* arg) {
    (void)context;
    std::lock_guard<std::mutex> lock(g_mutex);
    g.room_cb = reinterpret_cast<RoomCallback>(callback);
    g.room_arg = arg;
    return 0;
}
// The game's signaling, lobby and room message callbacks do nothing: it polls signaling itself.
CFB_SYSV int32_t m2_register_ignored(uint16_t context, void* callback, void* arg) {
    (void)context, (void)callback, (void)arg;
    return 0;
}
// (ctx, room, member, status*, address*, port* in network order). A member is pending until its link is connected,
// then active at its own virtual address, which the P2P socket reports as its datagrams' source.
CFB_SYSV int32_t m2_connection_status(uint16_t context, uint64_t room, uint16_t member, int32_t* status, uint32_t* address,
                                      uint16_t* port) {
    (void)context;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g.room || room != g.room || member == g.me || !g.members.count(member)) return kErrNoMember;
    auto it = g.signals.find(member);
    const bool active = it != g.signals.end() && it->second.established && p2p_member_connected(member);
    const net::Endpoint at = peer_endpoint(member);
    if (status) *status = active ? kSignalingActive : kSignalingPending;
    if (address) *address = active ? __builtin_bswap32(at.ip) : 0;
    if (port) *port = active ? uint16_t(at.port >> 8 | at.port << 8) : 0;
    return 0;
}
// SignalingGetConnectionInfoA(ctx, room, member, code, info*): code 1 is the round trip in microseconds, from which the
// game derives its input delay.
CFB_SYSV int32_t m2_connection_info(uint16_t context, uint64_t room, uint16_t member, int32_t code, uint8_t* info) {
    (void)context;
    if (!info) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g.room || room != g.room || !g.members.count(member)) return kErrNoMember;
    std::memset(info, 0, 16);
    if (code == kRttCode) Wr<uint32_t>(info, 0, uint32_t(std::max(p2p_rtt_ms(member), 0)) * 1000);
    return 0;
}
struct Export {
    const char* name;
    void* function;
};
#define M2(name, fn) {name, reinterpret_cast<void*>(&fn)}
const Export kExports[] = {
    M2("sceNpMatching2Initialize", m2_initialize),
    M2("sceNpMatching2Terminate", m2_terminate),
    M2("sceNpMatching2CreateContextA", m2_create_context),
    M2("sceNpMatching2RegisterContextCallback", m2_register_context_callback),
    M2("sceNpMatching2ContextStart", m2_context_start),
    M2("sceNpMatching2ContextStop", m2_context_stop),
    M2("sceNpMatching2AbortContextStart", m2_abort_context_start),
    M2("sceNpMatching2DestroyContext", m2_destroy_context),
    M2("sceNpMatching2GetServerId", m2_get_server_id),
    M2("sceNpMatching2SetDefaultRequestOptParam", m2_set_default_request_opt),
    M2("sceNpMatching2GetWorldInfoList", m2_get_world_info_list),
    M2("sceNpMatching2CreateJoinRoomA", m2_create_join_room),
    M2("sceNpMatching2JoinRoomA", m2_join_room),
    M2("sceNpMatching2LeaveRoom", m2_leave_room),
    M2("sceNpMatching2SearchRoom", m2_search_room),
    M2("sceNpMatching2SetRoomDataInternal", m2_set_room_internal),
    M2("sceNpMatching2SetRoomDataExternal", m2_set_room_external),
    M2("sceNpMatching2SetRoomMemberDataInternal", m2_set_member_internal),
    M2("sceNpMatching2GetRoomMemberDataInternal", m2_get_member_internal),
    M2("sceNpMatching2GetRoomDataExternalList", m2_get_rooms_external),
    M2("sceNpMatching2GetUserInfoListA", m2_get_user_info_list),
    M2("sceNpMatching2KickoutRoomMember", m2_kickout),
    M2("sceNpMatching2SendRoomMessage", m2_send_room_message),
    M2("sceNpMatching2SignalingGetPingInfo", m2_ping_info),
    M2("sceNpMatching2SignalingGetConnectionStatus", m2_connection_status),
    M2("sceNpMatching2SignalingGetConnectionInfoA", m2_connection_info),
    M2("sceNpMatching2RegisterRoomEventCallback", m2_register_room_callback),
    M2("sceNpMatching2RegisterSignalingCallback", m2_register_ignored),
    M2("sceNpMatching2RegisterRoomMessageCallback", m2_register_ignored),
    M2("sceNpMatching2RegisterLobbyEventCallback", m2_register_ignored),
    M2("sceNpMatching2RegisterLobbyMessageCallback", m2_register_ignored),
    M2("sceNpFriendListDialogInitialize", friend_dialog_ok),
    M2("sceNpFriendListDialogTerminate", friend_dialog_terminate),
    M2("sceNpFriendListDialogOpenA", friend_dialog_open),
    M2("sceNpFriendListDialogUpdateStatus", friend_dialog_status),
    M2("sceNpFriendListDialogGetResultA", friend_dialog_result),};
#undef M2
}
// namespace
void leave_for_exit() {
    std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
    if (!lock.owns_lock() || !g.link) return;
    CancelIntent("exit");
    g.inv.staged.reset();
    FinishMatch(true);
    if (g.room && LinkUsable()) {
        Json body = Json::Object();
        body.set("room", net::u64_text(g.room));
        g.link->request("room.leave", std::move(body), true);
        ClearRoom();
    }
    if (g.link->drain(1000)) g.link->stop();
    std::printf("Matching2: left the lobby for exit\n");
}
bool request_online_score(const char* op, net::Json body, ScoreReply done) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!LinkUsable() || !g.up || g.lost) return false;
    return g.link->request_callback(op, std::move(body), std::move(done));
}

// Caller holds g_mutex.
bool StartNativeMatch(int mode) {
    if (!g.room || g.members.size() != 2 || !ModeName(g.mode) || (mode >= 0 && mode != g.mode)) return false;
    const auto peer = std::find_if(g.members.begin(), g.members.end(), [](const auto& entry) { return entry.first != g.me; });
    if (peer == g.members.end() || !peer->second.account || !p2p_member_connected(peer->first)) return false;
    if (g.match) {
        // A natively completed match is not reopened; a new battle after it is Play Again (handled by play_again).
        if (!g.match->outcome.empty()) return true;
        g.match->round_in_progress = true;
        return true;
    }
    NativeMatch& match = g.match.emplace();
    match.room = g.room;
    match.generation = g.next_match_generation++;
    match.opponent = peer->second.account;
    match.mode = g.mode;
    g.diag.lobby_state = "in_match";
    g.matchmaking_mode = -1;
    g.ranked_matchmaking = false;
    DebugLog("native gameplay started generation=%llu mode=%s", (unsigned long long)match.generation, ModeTitle(match.mode));
    NoteMatchStarted(match, std::exchange(g.announced_match, std::string()));
    FlushMatch(match, net::now_ms());
    return true;
}

extern "C" int runtime_online_native_match_started(int mode) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return StartNativeMatch(mode) ? 1 : 0;
}

extern "C" void runtime_online_native_round_completed(int local_won) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g.match || !g.match->round_in_progress || g.match->rounds >= 99) return;
    NativeMatch& match = *g.match;
    ++match.rounds;
    match.round_in_progress = false;
    DebugLog("native round completed generation=%llu rounds=%d local_won=%d", (unsigned long long)match.generation,
             match.rounds, local_won);
    FlushMatch(match, net::now_ms());
}

extern "C" void runtime_online_native_match_completed(int local_won) {
    std::lock_guard<std::mutex> lock(g_mutex);
    NativeMatch* match = g.match && g.match->mode != 0 ? &*g.match : nullptr;
    if (!match && !g.previous_matches.empty()) {
        NativeMatch& previous = g.previous_matches.back();
        if (previous.mode != 0 && net::now_ms() - previous.closed_ms < kResultRetentionMs) match = &previous;
    }
    if (!match || !match->outcome.empty()) return;
    (void)local_won;
    match->outcome = "complete";
    match->round_in_progress = false;
    DebugLog("native match completed generation=%llu rounds=%d", (unsigned long long)match->generation, match->rounds);
    FlushMatch(*match, net::now_ms());
}

extern "C" void runtime_online_native_play_again(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g.match && !g.match->outcome.empty()) FinishMatch(false);
}

extern "C" void runtime_online_native_ranked_completed(int local_won, int64_t score) {
    if (local_won != 0 && local_won != 1) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    NativeMatch* match = g.match && g.match->mode == 0 ? &*g.match : nullptr;
    if (!match && !g.previous_matches.empty()) {
        NativeMatch& previous = g.previous_matches.back();
        if (previous.mode == 0 && net::now_ms() - previous.closed_ms < kResultRetentionMs) match = &previous;
    }
    if (!match || match->ranked_score) return;
    match->ranked_score = score;
    match->outcome = local_won ? "win" : "loss";
    DebugLog("native Ranked result generation=%llu score=%lld outcome=%s", (unsigned long long)match->generation,
             (long long)score, match->outcome.c_str());
    FlushMatch(*match, net::now_ms());
}

void match_result_recorded(uint32_t board, int64_t score, ScoreReply done) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (board == 505) {
        // A casual/friend round; the battle transition counts it too, so only the first signal counts this round.
        if (!g.match && g.mode != 0) StartNativeMatch(-1);
        NativeMatch* match = g.match && g.match->mode != 0 ? &*g.match : nullptr;
        if (!match && !g.previous_matches.empty()) {
            NativeMatch& previous = g.previous_matches.back();
            if (previous.mode != 0 && net::now_ms() - previous.closed_ms < kResultRetentionMs) match = &previous;
        }
        if (!match) {
            if (done) done("unverified_match", Json{});
            return;
        }
        if (match->round_in_progress) {
            ++match->rounds;
            match->round_in_progress = false;
            DebugLog("native round completed from board 505 generation=%llu rounds=%d", (unsigned long long)match->generation,
                     match->rounds);
            FlushMatch(*match, net::now_ms());
        }
        if (done) done("ok", Json{});
        return;
    }
    if (board < 600 || board > 610) {
        if (done) done("unverified_match", Json{});
        return;
    }
    const uint64_t now = net::now_ms();
    NativeMatch* target = nullptr;
    NativeMatch* retry = nullptr;
    NativeMatch* fallback = nullptr;
    bool ambiguous = false;
    bool ambiguous_retry = false;
    bool ambiguous_fallback = false;
    const uint16_t bit = uint16_t(1u << (board - 600));
    auto correlate = [&](NativeMatch& match) {
        if (match.mode != 0 || (match.closed_ms && now - match.closed_ms >= kResultRetentionMs)) return;
        if (match.ranked_score) {
            if (*match.ranked_score != score) return;
            if (match.score_boards & bit) {
                ambiguous_retry |= retry != nullptr;
                retry = &match;
            } else {
                ambiguous |= target != nullptr;
                target = &match;
            }
        } else if (match.closed_ms && now - match.closed_ms <= 15000) {
            // The profile hook proves the score; this covers a build or path where the native profile update is not
            // reached, only within seconds of that room closing.
            ambiguous_fallback |= fallback != nullptr;
            fallback = &match;
        }
    };
    for (NativeMatch& match : g.previous_matches) correlate(match);
    if (g.match) correlate(*g.match);
    if (!target && !ambiguous_retry) target = retry;
    if (!target && !ambiguous_fallback) target = fallback;
    if (!target || ambiguous || target->scores.size() >= 12) {
        DebugLog("native score board=%u uncorrelated (%s)", board, ambiguous ? "ambiguous" : "no pending result");
        if (done) done("unverified_match", Json{});
        return;
    }
    DebugLog("native score board=%u correlated room=%llu generation=%llu closed=%d", board,
             (unsigned long long)target->room, (unsigned long long)target->generation, target->closed_ms != 0);
    target->scores.push_back(PendingScore{board, score, std::move(done)});
    target->score_boards |= bit;
    FlushMatch(*target, now);
}

void pump() {
    std::unique_lock<std::mutex> serial(g_pumping, std::try_to_lock);
    if (!serial.owns_lock()) return;
    std::vector<std::function<void()>> calls;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        HandleLobbyMessages();
        const uint64_t now = net::now_ms();
        if (g.deferred_join &&
            (now > g.deferred_join->until_ms || !g.inv.joining || !g.inv.joining->begun)) {
            DebugLog("invited guest did not receive the intended room in time");
            CancelDeferredJoin(kErrNoRoom);
        }
        if (g.presence && (!g.link || g.down) && now >= g.retry_ms) {
            g.retry_ms = now + 30000;
            StartLink();
        }
        ReportEndpoint(now);
        LinkMembers(now);
        PublishActivity(now);
        PumpMatches(now);
        ExpireRequests(now);
        if (g.up && (Invitable(ActivityNow()) || FriendRoomJoinable()) &&
            (!g.inv.friends_at || now - g.inv.friends_at >= 5000)) RequestFriends(now);
        if (g.inv.joining && now > g.inv.joining->until_ms) {
            Note("The invitation from " + g.inv.joining->name + " expired");
            FailIncomingJoin();
        }
        if (g.inv.intent && now > g.inv.intent->until_ms) CancelIntent("expired");
        if (g.inv.intent && g.inv.intent->room == 0) {
            const bool prematch = runtime_online_native_prematch && runtime_online_native_prematch();
            const auto activity = ActivityNow();
            if (!prematch && (activity == "online_menu" || activity == "main_menu" || activity == "mode_select"))
                CancelIntent("cancelled before matchmaking");
        }
        calls.swap(g.calls);
    }
    for (auto& call : calls) call();
}
MenuSnapshot menu_snapshot() {
    std::lock_guard<std::mutex> lock(g_mutex);
    MenuSnapshot s;
    const int service = g_service.load();
    s.service = !settings().enabled ? MenuService::kOff
              : service == 2
       ? MenuService::kOnline
              : service == 3
       ? MenuService::kUnavailable
                                   : MenuService::kConnecting;
    s.in_room = g.room != 0;
    s.owner = s.in_room && g.me == g.owner;
    s.mode = g.mode;
    s.ranked_matchmaking = g.ranked_matchmaking;
    const bool prematch = runtime_online_native_prematch && runtime_online_native_prematch();
    const int committed = runtime_online_native_committed_mode ? runtime_online_native_committed_mode() : -1;
    int native_state = -1, native_cursor = -1, native_mode = -1, native_menu = 0, native_waiting = 0;
    const bool native = runtime_online_native_menu_state &&
                        runtime_online_native_menu_state(&native_state, &native_cursor, &native_mode, &native_menu,
                                                         &native_waiting);
    if (native) {
        s.native_state = native_state;
        s.native_cursor = native_cursor;
        s.native_menu = native_menu != 0;
        s.native_waiting = native_waiting != 0;
    }
    s.matchmaking = g.matchmaking_mode == 0 || g.matchmaking_mode == 1 ||
                    (prematch && (committed == 0 || committed == 1)) ||
                    (native && native_waiting && (native_mode == 0 || native_mode == 1));
    s.in_match = s.in_room && (g.match || g.members.size() >= 2);
    const auto activity = ActivityNow();
    s.online_menu = activity == "online_menu" || activity == "waiting" || prematch;
    s.room_screen = FriendRoomScreen();
    s.can_receive_invitation = !g.lost && !InviteOccupied() && Invitable(activity);
    s.invite_mode = InviteModeNow();
    s.members = int(g.members.size());
    s.invite_room = g.inv.invite_room;
    s.joining = g.inv.answering_accept || g.inv.joining.has_value();
    s.joining_mode = g.inv.joining ? g.inv.joining->mode : -1;
    s.sent_account = g.inv.sent_account;
    if (!g.inv.armed_account.empty()) s.sent_account = g.inv.armed_account;
    else if (g.inv.intent) s.sent_account = g.inv.intent->account;
    s.sent_name = g.inv.sent_name;
    if (g.inv.staged) s.sent_name = g.inv.staged->name;
    else if (!g.inv.armed_name.empty()) s.sent_name = g.inv.armed_name;
    else if (g.inv.intent) s.sent_name = g.inv.intent->name;
    s.sent_mode = g.inv.intent ? g.inv.intent->mode : g.inv.sent_mode;
    const bool waiting_for_host = g.inv.staged || !g.inv.armed_account.empty() ||
                                  (g.inv.intent && g.inv.intent->invitation.empty() && g.inv.sent_invitation.empty());
    const bool accepted = g.inv.sent_accepted || (g.inv.intent && g.inv.intent->accepted);
    s.sent = SentState::kNone;
    if (waiting_for_host) s.sent = SentState::kWaitingForHost;
    else if (accepted) s.sent = SentState::kConnecting;
    else if (!g.inv.sent_invitation.empty()) s.sent = SentState::kInvited;
    if (g.inv.joining) s.joining_name = g.inv.joining->name;
    for (const auto& [id, m] : g.members) {
        if (id == g.me) continue;
        const auto signal = g.signals.find(id);
        s.others.emplace_back(m.name, signal != g.signals.end() && signal->second.established);
    }
    s.friends_known = g.inv.friends_known;
    s.choosing_room = g.inv.dialog == Invites::Dialog::kRunning;
    s.friends = g.inv.friends;
    s.incoming = g.inv.incoming;
    s.note = g.inv.note;
    s.note_seq = g.inv.note_seq;
    return s;
}
bool menu_invite(const std::string& account, const std::string& name) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!LinkUsable() || !g.up || g.lost || !g.inv.armed_account.empty() || g.inv.staged) return false;
    if (InviteOccupied()) return false;
    const int mode = InviteModeNow();
    if (mode != 0 && mode != 1 && mode != 2) return false;
    const auto friend_it = std::find_if(g.inv.friends.begin(), g.inv.friends.end(), [&](const MenuFriend& f) {
        return f.account == account && f.available;
    });
    if (friend_it == g.inv.friends.end()) return false;
    if (g.inv.intent && g.inv.intent->mode != mode) CancelIntent("selected mode changed");
    if (g.inv.intent) return false;
    PublishActivity(net::now_ms());
    if (mode == 2) {
        if (!FriendRoomScreen()) return false;
        SendInviteForRoom(account, name, mode);
        return true;
    }
    if (g.room && g.me == g.owner && g.members.size() == 1 && !(g.flags & kFlagClosed) && !g.match &&
        g.mode == mode && ActivityNow() == "waiting") {
        SendInviteForRoom(account, name, mode);
        return true;
    }
    // Pre-match Character/Stage Select: deliver the invitation at once, before any room exists. The game attaches the
    // room with invite.retarget when it creates one, and the invitee joins automatically then.
    if (!g.room && runtime_online_native_prematch && runtime_online_native_prematch()) {
        SendInviteNow(account, name, mode, 0);
        return true;
    }
    g.inv.staged = Invites::Staged{account, name, mode};
    Note(name + " will be invited when you start " + ModeTitle(mode));
    return true;
}
void expire_requests_at(uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ExpireRequests(now_ms);
}
void menu_choose_room(const std::string& account, const std::string& name) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g.inv.dialog != Invites::Dialog::kRunning) return;
    g.inv.dialog_picked = !account.empty();
    g.inv.dialog_account = account;
    g.inv.dialog_name = name;
    g.inv.dialog = Invites::Dialog::kFinished;
}
void menu_answer(const std::string& invitation, bool accept) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!LinkUsable() || !g.up || g.lost || !g.inv.answering.empty()) return;
    const auto invite = std::find_if(g.inv.incoming.begin(), g.inv.incoming.end(), [&](const MenuIncoming& entry) {
        return entry.invitation == invitation;
    });
    if (invite == g.inv.incoming.end() || (accept && (InviteOccupied() || !Invitable(ActivityNow())))) return;
    PublishActivity(net::now_ms());
    Json body = Json::Object();
    body.set("invitation", invitation);
    body.set("accept", accept);
    g.inv.answering = invitation;
    g.inv.answer_payload = *invite;
    g.inv.answering_accept = accept;
    Internal("invite.answer", std::move(body), Kind::kInviteAnswer);
}
int JoinModeNow() {
    if (!g.up || g.lost || !g.inv.joining || g.inv.joining->begun ||
        g.inv.joining->until_ms <= net::now_ms() || !Invitable(ActivityNow())) return -1;
    if (std::any_of(g.pending.begin(), g.pending.end(), [](const auto& entry) {
            return entry.second.kind == Kind::kCreateJoin;
        })) return -1;
    const int mode = g.inv.joining->mode;
    return mode == 0 || mode == 1 || mode == 2 ? mode : -1;
}
extern "C" int runtime_online_native_join_mode() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return JoinModeNow();
}
extern "C" void runtime_online_native_join_begin(int mode) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (mode < 0 || mode != JoinModeNow()) return;
    ++g.request_generation;
    CancelIntent("accepting an invitation");
    g.inv.staged.reset();
    DropPreviousRoom("accepted invitation");
    g.inv.failed_join_mode = -1;
    g.inv.joining->begun = true;
    DebugLog("native automatic join entered %s for %s", ModeTitle(mode), g.inv.joining->name.c_str());
}
void start_presence() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g.presence = true;
    if (!g.link || g.down) StartLink();
}
void log_session_summary(const char* why) {
    std::lock_guard<std::mutex> lock(g_mutex);
    SessionSummary(why);
}
uintptr_t matching2_export(const std::string& symbol) {
    for (const Export& e : kExports)
        if (symbol == e.name) return reinterpret_cast<uintptr_t>(e.function);
    return 0;
}
}
// namespace cfb::online
