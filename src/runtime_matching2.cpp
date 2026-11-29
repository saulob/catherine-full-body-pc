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
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <utility>
#include <vector>
#include "game_timing.h"
#include "versus_watch.h"
#include "net/json.h"
#include "net/lobby_link.h"
#include "net/online_version.h"
#include "net/relay_frame.h"
#include "net/result_sync.h"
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
    kInviteSend, kInviteAnswer, kUserInfo};
// Invitations (ECK's order): the inviter's game hosts a hidden session first, the invitation follows once the lobby has
// the host seated; the invitee's next room search returns only that session, so the game's own join enters it.
struct Invites {
    std::vector<MenuFriend> friends;
    bool friends_known = false, friends_inflight = false;
    uint64_t friends_at = 0;
    std::string armed_account, armed_name;
    bool invite_room = false;
    std::string sent_invitation, sent_account, sent_name;
    uint64_t sent_gen = 0;
    bool sent_accepted = false;
    std::vector<MenuIncoming> incoming;
    std::map<std::string, uint64_t> gens;
// the newest generation seen for each invitation
    struct Join {
        std::string invitation, account, name;
        uint64_t room = 0, until_ms = 0;
    };
    std::optional<Join> joining;

// The game's Friend List dialog (its Search): running until a friend is picked or it is cancelled.
    enum class Dialog { kNone, kRunning, kFinished } dialog = Dialog::kNone;
    bool dialog_picked = false;
    std::string dialog_account, dialog_name;
    std::string answering;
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
    bool random = false;
    uint64_t issued_ms = 0;
    std::vector<uint64_t> accounts;
// GetUserInfoListA
};
// What a bug report may carry about this session: fixed vocabularies and counters only.
struct Diagnostics {
    std::string mode = "none", lobby_state = "none", role = "none";
    std::string connect_failure = "none", disconnect_reason = "none";
    uint64_t matches = 0;
};
struct State {
    bool initialized = false, context = false, start_wanted = false, presence = false;
    uint64_t retry_ms = 0;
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
    std::map<uint32_t, Pending> pending;
    std::vector<std::function<void()>> calls;

// the room we are in
    uint64_t room = 0;
    uint16_t me = 0, owner = 0, slots = 0;
    uint16_t owner_leaving = 0;
// the lobby handed the room on; the owner's own leave follows
    uint32_t world = 1, flags = 0;
    Json bin_int = Json::Array();
    int mode = -1;
// the game's int attribute 0x4d of our room
    net::RoomKey key{};
    std::map<uint16_t, Member> members;
    std::map<uint16_t, Signal> signals;
    std::string match;
// the lobby's id of the running match
    bool match_wanted = false, match_finished = false;

    // the game's versus rounds in this room, as versus_watch reads them
    bool round = false;        // gameplay observed and the round is running
    bool round_done = false;   // its native result latches were published
    bool round_played = false; // gameplay was observed in this round
    bool round_idle_seen = true; // an idle sample since the last result, before the next round's first action
    int rounds = 0;            // completed rounds
    int round_winner = -1;     // 0/1 from PZL_GET_WIN's flags, -1 unknown
    uint64_t round_started_ms = 0, round_done_ms = 0, round_first_win_ms = 0;
    uint64_t stage = 0;
    uint32_t stage_id = 0, floor = 0;
    uint64_t controller = 0, versus_next_ms = 0, versus_pending_ms = 0;
    int32_t controller_state = -1;
    uint8_t panels = 0;
    // result frames between the two peers: our own reliable channel, never game data
    struct ResultPending {
        bool active = false;
        uint32_t seq = 0;
        uint8_t round = 0;
        int8_t winner = -1;
        uint32_t bits = 0;
        uint32_t hash = 0;
        uint64_t sent_ms = 0;
        int attempts = 0;
        uint64_t next_ms = 0;
    } result_pending;
    struct PeerResult {
        bool valid = false, applied = false, conflict = false;
        uint8_t round = 0;
        int8_t winner = -1;
        uint32_t bits = 0;
        uint32_t seq = 0;
        uint32_t hash = 0;
        uint64_t received_ms = 0;
        net::ResultInbox inbox;
    } peer_result;
    uint32_t result_seq = 0;
    int last_board = 0;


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
};
std::mutex g_mutex;
State g;
std::atomic<int> g_service{0};
// 0 off, 1 connecting, 2 connected, 3 unavailable
uint64_t RtcTick(int64_t unix_ms) { return uint64_t(unix_ms) * 1000 + UINT64_C(62135596800000000); }
std::string SafeName(const std::string& name) { return net::online_name(name, "Player"); }
const char* ModeName(int mode) {
    switch (mode) {
    case 0: return "versus_ranked";
    case 1: return "versus_casual";
    case 2: return "versus_casual";
// Make/Search room match: a public room joined through the friend list
    default: return nullptr;
    }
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
        cb(kContextId, request, event, error, data, arg);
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
void PushRoomEvent(uint16_t event, std::shared_ptr<Block> block, const uint8_t* data) {
    if (!g.room_cb) return;
    const RoomCallback cb = g.room_cb;
    void* arg = g.room_arg;
    const uint64_t room = g.room;
    g.calls.emplace_back([=] {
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
// ---- the match: the owner closing the full room for play starts it; the game recording its online result board
// ends it; a seat lost before that abandons it ----
void SendResult(const char* outcome) {
    if (g.match.empty() || g.match_finished) return;
    g.match_finished = true;
    Json body = Json::Object();
    body.set("match", g.match);
    body.set("outcome", outcome);
    body.set("rounds", int64_t(g.rounds));
    Internal("match.result", std::move(body));
    g.diag.lobby_state = "finished";
    std::printf("Online: match %s\n", std::string(outcome) == "complete" ? "completed" : "abandoned");
}
// Complete once a round reached its native result and none is being played; anything else was abandoned.
const char* Outcome() { return g.rounds > 0 && !g.round ? "complete" : "abandon"; }

void ForgetMatch() {
    g.match.clear();
    g.match_wanted = g.match_finished = false;
    g.round = g.round_done = false;
    g.round_idle_seen = true;
    g.rounds = 0;
    g.round_winner = -1;
    g.round_started_ms = g.round_done_ms = g.round_first_win_ms = 0;
    g.result_pending = State::ResultPending{};
    g.peer_result = State::PeerResult{};
    g.result_seq = 0;
    g.last_board = 0;
}

void RequestMatch() {
    if (g.me != g.owner || !g.room || g.match_wanted || !g.match.empty() || g.members.size() != 2) return;
    const char* mode = ModeName(g.mode);
    if (!mode) return;
    g.match_wanted = true;
    Json body = Json::Object();
    body.set("room", net::u64_text(g.room));
    body.set("mode", mode);
    Internal("match.start", std::move(body), Kind::kMatchStart);
}
void MaybeStartMatch() {
    if (g.flags & kFlagClosed) RequestMatch();
}
void NoteMatchStarted(const std::string& id) {
    g.match = id;
    g.match_finished = false;
    g.diag.lobby_state = "in_match";
    ++g.diag.matches;
    std::printf("Online: match started (%s, %s)\n", g.diag.mode.c_str(), g.me == g.owner ? "host" : "client");
}
void ClearRoom() {
    if (const std::shared_ptr<net::PeerSocket> socket = g.socket.lock()) {
        for (const auto& [member, s] : g.signals) socket->forget_peer(s.account);
        socket->disable_relay();
    }
    p2p_forget_members();
    ForgetMatch();
    if (g.room) DebugLog("left the room; lockstep action holds off");
    cfb_timing_set_lockstep(0);
    g.room = 0;
    g.me = g.owner = g.slots = g.owner_leaving = 0;
    g.controller = 0;
    g.controller_state = -1;
    g.panels = 0;
    g.stage = 0;
    g.stage_id = g.floor = 0;
    g.versus_pending_ms = 0;
    g.flags = 0;
    g.mode = -1;
    g.bin_int = Json::Array();
    g.members.clear();
    g.signals.clear();
    g.last_external.clear();

// The lobby ends a hidden session's invitation with its room.
    g.inv.invite_room = false;
    g.inv.sent_invitation.clear();
    g.inv.sent_account.clear();
    g.inv.sent_name.clear();
    g.inv.sent_accepted = false;
    g.diag.role = "none";
    g.diag.mode = "none";
    if (g.diag.lobby_state != "finished") g.diag.lobby_state = "browsing";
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
    if (!g.match.empty()) SendResult(Outcome());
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
    if (!g.match.empty() && !g.match_finished) {
        NetReport("disconnect", vanished ? "timeout" : "peer_left");
        SendResult(Outcome());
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
        if (!f.account.empty()) g.inv.friends.push_back(std::move(f));
    }
    g.inv.friends_known = true;
}
void SendInvite() {
    if (!g.room || g.inv.armed_account.empty() || !LinkUsable()) return;
    Json to = Json::Array();
    to.push(g.inv.armed_account);
    Json body = Json::Object();
    body.set("room", net::u64_text(g.room));
    body.set("to", std::move(to));
    g.inv.sent_account = g.inv.armed_account;
    g.inv.sent_name = g.inv.armed_name;
    g.inv.armed_account.clear();
    g.inv.armed_name.clear();
    Internal("invite.send", std::move(body), Kind::kInviteSend);
}
// Generations only grow; an event older than what this invitation already showed belongs to a previous state.
bool Fresh(const std::string& invitation, uint64_t gen) {
    uint64_t& seen = g.inv.gens[invitation];
    if (gen < seen) return false;
    seen = gen;
    return true;
}
void DropIncoming(const std::string& invitation) {
    std::erase_if(g.inv.incoming, [&](const MenuIncoming& i) { return i.invitation == invitation; });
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
        g.inv.incoming.push_back(std::move(in));
        std::printf("Online: invitation from %s\n", g.inv.incoming.back().name.c_str());
    } else if (event == "invite.answered") {
        if (invitation != g.inv.sent_invitation) return;
        if (b["accept"].as_bool()) {
            g.inv.sent_accepted = true;
        } else {
            Note(g.inv.sent_name + " declined");
            g.inv.sent_invitation.clear();
            g.inv.sent_account.clear();
        }
    } else if (event == "invite.cancelled" || event == "invite.expired") {
        const bool mine = invitation == g.inv.sent_invitation;
        DropIncoming(invitation);
        if (g.inv.joining && g.inv.joining->invitation == invitation) g.inv.joining.reset();
        if (mine) {
            if (event == "invite.expired") Note(g.inv.sent_name + " did not answer");
            g.inv.sent_invitation.clear();
            g.inv.sent_account.clear();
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
    switch (p.kind) {
    case Kind::kInternal: return;
    case Kind::kMatchStart:
        if (!error) NoteMatchStarted(m.body["match"].as_string());
        else std::printf("Online: the lobby did not start a match (%s)\n", m.code.c_str());
        return;
    case Kind::kFriends:
        g.inv.friends_inflight = false;
        if (!error) ReadFriends(m.body);
        return;
    case Kind::kInviteSend:
        if (!error) {
            g.inv.sent_invitation = m.body["invitation"].as_string();
            g.inv.sent_gen = uint64_t(m.body["gen"].as_int());
            Fresh(g.inv.sent_invitation, g.inv.sent_gen);
            Note(g.inv.sent_name + " invited");
        } else {
            std::printf("Online: invitation refused (%s)\n", m.code.c_str());
            Note(g.inv.sent_name + " cannot be invited");
            g.inv.sent_account.clear();
            g.inv.sent_name.clear();
        }
        return;
    case Kind::kInviteAnswer: {
        const std::string invitation = std::exchange(g.inv.answering, std::string());
        auto in = std::find_if(g.inv.incoming.begin(), g.inv.incoming.end(),
                               [&](const MenuIncoming& i) { return i.invitation == invitation; });
        const MenuIncoming answered = in != g.inv.incoming.end() ? *in : MenuIncoming{};
        DropIncoming(invitation);
        if (!g.inv.answering_accept) return;
        if (error) {
            std::printf("Online: invitation could not be accepted (%s)\n", m.code.c_str());
            Note("The invitation is no longer available");
            return;
        }
        g.inv.joining = Invites::Join{invitation, answered.account, answered.name, m.body["room"].as_u64(),
                                      net::now_ms() + 60000};
        Note("Choose Search in the Online menu to join " + answered.name);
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
        }
        if (p.kind == Kind::kLeave) {
            uint8_t* left = block->alloc(0x18);
            Wr<uint64_t>(left, 0, p.room);
            data = left;
        }
        if (p.kind == Kind::kCreateJoin) {
            data = JoinResponse(*block, m.body, p.event == kEvCreateJoinA);
            if (p.event == kEvJoinA && g.inv.joining && g.inv.joining->room == g.room) g.inv.joining.reset();
            std::printf("Matching2: %s room %llu as member 0x%x (owner 0x%x, %zu member(s), %u slots)\n",
                        p.event == kEvJoinA ? "joined" : "created", (unsigned long long)g.room, g.me, g.owner,
                        g.members.size(), g.slots);
        }
    } else {
        std::printf("Matching2: request 0x%04x failed: %s\n", p.event, m.code.c_str());
        if (p.event == kEvSetExternal) g.last_external.clear();
        if (p.event == kEvJoinA && g.inv.joining) {
            Note("Unable to join " + g.inv.joining->name);
            g.inv.joining.reset();
        }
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
    Complete(p, error, block, data);
}
void OnPeer(const Json& b) {
    const uint16_t member = uint16_t(b["member"].as_int());
    if (member == g.me) return;
    Signal& s = g.signals[member];
    const net::Endpoint address{net::parse_ip(b["ip"].as_string()), uint16_t(b["port"].as_int())};
    std::vector<net::Endpoint> lan;
    for (const Json& c : b["lan"].items()) {
        const net::Endpoint e{net::parse_ip(c["ip"].as_string()), uint16_t(c["port"].as_int())};
        if (e.valid() && net::is_lan(e.ip) && lan.size() < 4) lan.push_back(e);
    }
    s.account = b["account"].as_u64();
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
        if (!g.inv.sent_invitation.empty()) {
            g.inv.sent_invitation.clear();
            g.inv.sent_account.clear();
            g.inv.sent_name.clear();
            g.inv.sent_accepted = false;
        }
        const Member joined = MemberOf(b["member"]);
        g.members[joined.id] = joined;
        std::printf("Matching2: member 0x%x joined (DLC %s)\n", joined.id, joined.dlc ? "on" : "off");
        uint8_t* data = block->alloc(0x10);
        Wr<uint8_t*>(data, 0, MemberStruct(*block, joined));
        PushRoomEvent(kRoomMemberJoinedA, block, data);
        MaybeStartMatch();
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
        if (!g.match.empty() && !g.match_finished) {
            NetReport("disconnect", why == "disconnect" ? "timeout" : why == "kicked" ? "kicked" : "peer_left");
            SendResult(Outcome());
        }
        uint8_t* data = block->alloc(0x10);
        Wr<uint8_t*>(data, 0, MemberStruct(*block, left));
        PushRoomEvent(kRoomMemberLeftA, block, data);
    } else if (m.event == "room.member_updated") {
        const Member updated = MemberOf(b["member"]);
        if (!g.members.count(updated.id)) return;
        DebugLog("member 0x%x data updated: %s", updated.id, AttrSummary(b["member"]["bin"]).c_str());
        g.members[updated.id] = updated;
        PushMemberUpdated(updated);
    } else if (m.event == "room.internal") {
        const uint32_t previous = g.flags;
        g.flags = uint32_t(b["flags"].as_int());
        MergeAttrs(g.bin_int, b["bin_int"]);
        PushInternalUpdated(previous, b["bin_int"]);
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
        NoteMatchStarted(b["match"].as_string());
    } else if (m.event == "match.ended") {
        if (b["match"].as_string() == g.match) {
            std::printf("Online: the lobby closed the match (%s)\n", b["state"].as_string().c_str());
            g.match_finished = true;
        }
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
        g.udp_inflight = g.udp_acked = false;
        g.reported_port = 0;
        g.reported_ip = 0;
        g.udp_retry_ms = 0;
        std::printf("Matching2: lobby unavailable (%s)%s\n", m.code.c_str(),
                    m.code == "wrong_game" || m.code == "proto" ? ": this lobby does not serve this version of the game" : "");
        if (g.room) g.diag.disconnect_reason = "lobby_lost";
        else g.diag.connect_failure = "lobby_unreachable";
        for (auto& [seq, p] : g.pending) Complete(p, kErrServiceDown);
        g.pending.clear();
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
    if (g.room && LinkUsable()) {
        if (!g.match.empty()) SendResult(Outcome());
        Json body = Json::Object();
        body.set("room", net::u64_text(g.room));
        Internal("room.leave", std::move(body));
    }
    ClearRoom();
    g.start_wanted = false;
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
    std::printf("DEBUG_SAULO Matching2: Make: create a public room (slots %u, mode %d, ints %s)\n", wanted, mode,
                ints.dump().c_str());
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
    const uint32_t r = Issue(Kind::kCreateJoin, "room.join", std::move(body), opt, kEvJoinA);
    if (id) *id = r;
    return 0;
}
CFB_SYSV int32_t m2_leave_room(uint16_t context, const uint8_t* request, const void* opt, uint32_t* id) {
    (void)context;
    if (!request) return kErrInvalid;
    std::lock_guard<std::mutex> lock(g_mutex);
    const uint64_t room = Rd<uint64_t>(request, 0);
    if (room == g.room && !g.match.empty()) SendResult(Outcome());
    Json body = Json::Object();
    body.set("room", net::u64_text(room));
    std::printf("Matching2: leave room %llu\n", (unsigned long long)room);
    Pending p = GamePending(Kind::kLeave, opt, kEvLeave);
    p.room = room;
    const uint32_t r = Issue(p, "room.leave", std::move(body));
    if (id) *id = r;
    if (room == g.room) ClearRoom();
    return 0;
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
    const uint8_t* list = Rd<const uint8_t*>(request, 0x20);
    const uint64_t n = Rd<uint64_t>(request, 0x28);
    for (uint64_t i = 0; list && i < n && i < 16; ++i) {
        const uint8_t op = list[i * 16];
        if (op < 1 || op > 6) continue;
        Json f = Json::Array();
        f.push(int64_t(Rd<uint16_t>(list, size_t(i * 16 + 8))));
        f.push(int64_t(op));
        f.push(int64_t(Rd<uint32_t>(list, size_t(i * 16 + 0xc))));
        filters.push(std::move(f));
    }
    std::printf("Matching2: search %s\n", filters.dump().c_str());
    body.set("filters", std::move(filters));
    Pending p = GamePending(Kind::kSearch, opt, kEvSearchA);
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
        if (!(g.flags & kFlagClosed) && !g.match.empty()) {
            SendResult(Outcome());
            ForgetMatch();
            g.diag.lobby_state = "waiting";
        }
    }
    const uint32_t r = Issue(Kind::kGame, "room.set_internal", std::move(body), opt, kEvSetInternal);
    MaybeStartMatch();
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
    Json body = Json::Object();
    body.set("room", net::u64_text(Rd<uint64_t>(request, 0)));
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
    if (g.inv.joining && net::now_ms() <= g.inv.joining->until_ms) {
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
    const bool active = it != g.signals.end() && it->second.established;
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
    if (g.room && LinkUsable()) {
        if (!g.match.empty()) SendResult(Outcome());
        Json body = Json::Object();
        body.set("room", net::u64_text(g.room));
        g.link->request("room.leave", std::move(body), true);
        ClearRoom();
    }
    if (g.link->drain(1000)) g.link->stop();
    std::printf("Matching2: left the lobby for exit\n");
}
int SampleWinner(const CfbVersusSample &v);
void CompleteRound(uint64_t now, const CfbVersusSample &v, const char *why);

void match_result_recorded(uint32_t board) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g.match.empty() || g.match_finished) return;
    if (board == 505) {
        g.last_board = 505;
        if (!g.round || g.round_done) {
            DebugLog("score board 505 outside a running round; ignored");
            return;
        }
        CfbVersusSample v;
        if (!cfb_versus_sample(&v)) return;
        if (SampleWinner(v) < 0) {
            DebugLog("score board 505 before both win flags; waiting for the result latches");
            return;
        }
        CompleteRound(net::now_ms(), v, "score board 505");
        return;
    }
    if (board < 600 || board > 610) return;
    std::printf("Online: the game recorded its online result (board %u)\n", board);
    SendResult("complete");
}

constexpr uint32_t kResultLatches = 0x300;

int SampleWinner(const CfbVersusSample &v) {
    if (v.players < 2) return -1;
    const bool first = v.win[0] != 0, second = v.win[1] != 0;
    return first != second ? (first ? 0 : 1) : -1;
}

uint32_t MatchHash() {
    uint32_t hash = 2166136261u;
    for (unsigned char c : g.match) hash = (hash ^ c) * 16777619u;
    return hash;
}

uint64_t RetryDelay() {
    int rtt = -1;
    for (const auto &[id, m] : g.members)
        if (id != g.me) rtt = std::max(rtt, p2p_rtt_ms(id));
    return std::max<uint64_t>(2000, rtt > 0 ? uint64_t(rtt) * 6 : 0);
}

bool SendResultFrame(uint8_t kind, uint8_t round, int winner, uint32_t bits, uint32_t seq, uint32_t echo) {
    net::ResultFrame frame;
    frame.kind = kind;
    frame.round = round;
    frame.winner = int8_t(winner);
    frame.bits = bits;
    frame.hash = MatchHash();
    frame.seq = seq;
    frame.echo = echo;
    uint8_t bytes[net::kResultFrameSize];
    net::EncodeResultFrame(frame, bytes);
    bool sent = false;
    for (const auto &[id, m] : g.members)
        if (id != g.me && p2p_send_control(id, bytes, sizeof(bytes))) sent = true;
    return sent;
}

void SendPendingResult(const char *why) {
    if (!g.result_pending.active) return;
    const uint64_t now = net::now_ms();
    const bool sent = SendResultFrame(1, g.result_pending.round, g.result_pending.winner, g.result_pending.bits,
                                      g.result_pending.seq, 0);
    g.result_pending.sent_ms = now;
    ++g.result_pending.attempts;
    g.result_pending.next_ms = now + RetryDelay();
    DebugLog("result frame round %u seq %u (%s) %s", g.result_pending.round, g.result_pending.seq, why,
             sent ? "sent" : "not sent: no link");
}

void BeginResultPublication(const CfbVersusSample &v, const char *why) {
    const uint8_t round = uint8_t(g.rounds);
    const int winner = SampleWinner(v);
    const uint32_t bits = v.result_bits & kResultLatches;
    if (g.result_pending.active && g.result_pending.round == round && g.result_pending.winner == winner &&
        g.result_pending.bits == bits)
        return;
    g.result_pending = State::ResultPending{};
    g.result_pending.active = true;
    g.result_pending.seq = ++g.result_seq;
    g.result_pending.round = round;
    g.result_pending.winner = int8_t(winner);
    g.result_pending.bits = bits;
    g.result_pending.attempts = 0;
    DebugLog("round %u result published: winner %d, bits 0x%x, gameover sync %d done %d, players %u (%s)", round,
             winner, bits, v.gameover_sync, v.gameover_done, v.players, why);
    SendPendingResult("immediate");
}

void CompleteRound(uint64_t now, const CfbVersusSample &v, const char *why) {
    if (!g.round || g.round_done) return;
    g.round = false;
    g.round_done = true;
    g.round_played = true;
    ++g.rounds;
    g.round_done_ms = now;
    g.round_winner = SampleWinner(v);
    DebugLog("round %d complete (%s): winner %d, win %d/%d, gameover sync %d done %d, %.0f ms after gameplay",
             g.rounds, why, g.round_winner, v.win[0], v.win[1], v.gameover_sync, v.gameover_done,
             double(now - g.round_started_ms));
    BeginResultPublication(v, why);
}

void ApplyPeerResult(const CfbVersusSample &v) {
    State::PeerResult &p = g.peer_result;
    if (!p.valid || p.applied || p.conflict) return;
    if (!g.round || g.round_done || p.round != uint8_t(g.rounds + 1)) return;
    const int local_winner = SampleWinner(v);
    if (local_winner < 0) {
        DebugLog("peer result round %u received; waiting for this game's win flags", p.round);
        return;
    }
    if (p.winner >= 0 && p.winner != local_winner) {
        p.conflict = true;
        DebugLog("peer result round %u disagrees (peer winner %d, local %d); keeping both results", p.round, p.winner,
                 local_winner);
        return;
    }
    if (!v.gameover_sync && !v.gameover_done && local_winner != v.my_player) {
        DebugLog("peer result round %u received; waiting for the local gameover animation", p.round);
        return;
    }
    if ((v.result_bits & kResultLatches) == kResultLatches) {
        p.applied = true;
        return;
    }
    if (cfb_versus_publish_result(kResultLatches)) {
        p.applied = true;
        DebugLog("round %u result latches published from the peer's verified result (winner %d)", p.round, local_winner);
    } else {
        DebugLog("round %u result arrived; the result latches could not be published here", p.round);
    }
}

void ReadResultFrames(const CfbVersusSample &v) {
    const uint64_t now = net::now_ms();
    for (const auto &[id, m] : g.members) {
        if (id == g.me) continue;
        std::vector<uint8_t> bytes;
        while (p2p_receive_control(id, bytes)) {
            net::ResultFrame frame;
            if (!net::DecodeResultFrame(bytes.data(), bytes.size(), &frame)) continue;
            if (frame.hash != MatchHash()) {
                DebugLog("result frame for another match ignored");
                continue;
            }
            if (frame.kind == net::kResultKindAck) {
                if (!g.result_pending.active || frame.echo != g.result_pending.seq) continue;
                DebugLog("round %u result acknowledged in %llu ms", frame.round,
                         (unsigned long long)(now - g.result_pending.sent_ms));
                g.result_pending.active = false;
                continue;
            }
            SendResultFrame(net::kResultKindAck, frame.round, frame.winner, frame.bits, 0, frame.seq);
            const net::ResultAccept accept = g.peer_result.inbox.Accept(frame, MatchHash(), g.rounds);
            if (accept == net::ResultAccept::kLate) {
                DebugLog("result frame round %u ignored (this match is at round %d)", frame.round, g.rounds);
                continue;
            }
            if (accept == net::ResultAccept::kDuplicate) continue;
            g.peer_result = State::PeerResult{};
            g.peer_result.valid = true;
            g.peer_result.round = frame.round;
            g.peer_result.winner = frame.winner;
            g.peer_result.bits = frame.bits;
            g.peer_result.seq = frame.seq;
            g.peer_result.hash = frame.hash;
            g.peer_result.received_ms = now;
            g.peer_result.inbox = net::ResultInbox{};
            g.peer_result.inbox.Accept(frame, MatchHash(), g.rounds);
            DebugLog("round %u result received: winner %d, bits 0x%x; this game's round %d", frame.round, frame.winner,
                     frame.bits, g.rounds + (g.round ? 1 : 0));
            ApplyPeerResult(v);
        }
    }
}

void VersusPump(uint64_t now) {
    if (!g.room || now < g.versus_next_ms) return;
    g.versus_next_ms = now + (g.match.empty() ? 50 : 16);
    CfbVersusSample v;
    if (!cfb_versus_sample(&v)) return;
    ReadResultFrames(v);
    if (v.stage_address != g.stage || v.stage_id != g.stage_id || v.floor != g.floor) {
        if (g.stage && g.round) DebugLog("round context changed while playing (stage %u floor %u -> %u/%u)",
                                         g.stage_id, g.floor, v.stage_id, v.floor);
        g.stage = v.stage_address;
        g.stage_id = v.stage_id;
        g.floor = v.floor;
        g.round = g.round_done = g.round_played = false;
        g.round_winner = -1;
    }
    const uint32_t latches = v.result_bits & kResultLatches;
    if (!v.playing && !g.round) g.round_idle_seen = true;
    if (v.playing && !g.round && !g.round_done && g.round_idle_seen && g.members.size() == 2) {
        g.round = true;
        g.round_played = true;
        g.round_idle_seen = false;
        g.round_started_ms = now;
        g.round_winner = -1;
        g.round_first_win_ms = 0;
        g.peer_result = State::PeerResult{};
        g.result_pending = State::ResultPending{};
        DebugLog("round %d started (stage %u floor %u, player %u)", g.rounds + 1, v.stage_id, v.floor, v.my_player);
        RequestMatch();
    }
    if (g.round && !g.round_done && latches == kResultLatches) CompleteRound(now, v, "native result latches");
    if (g.round_done && g.result_pending.active && g.result_pending.bits != latches) {
        g.result_pending.bits = latches;
        SendPendingResult("latches changed");
    }
    if (g.round_done && latches != kResultLatches) {
        g.round_done = false;
        g.round = false;
        g.round_played = false;
        g.round_winner = -1;
        g.round_idle_seen = !v.playing;
        DebugLog("round %d result cleared; Retry or the next round", g.rounds);
    }
    if (g.round && !g.round_done && !g.round_first_win_ms && SampleWinner(v) >= 0) {
        g.round_first_win_ms = now;
        DebugLog("round %d: native win flags set (winner %d), %.0f ms after gameplay", g.rounds + 1, SampleWinner(v),
                 double(now - g.round_started_ms));
    }
    if (g.peer_result.valid && !g.peer_result.applied && !g.peer_result.conflict) ApplyPeerResult(v);
    if (g.result_pending.active && now >= g.result_pending.next_ms) {
        if (g.result_pending.attempts >= 4) {
            DebugLog("round %u result not acknowledged after %d attempts; the game's own path decides", g.result_pending.round,
                     g.result_pending.attempts);
            g.result_pending.active = false;
        } else {
            SendPendingResult("retry");
        }
    }
    if (v.controller != g.controller || v.state != g.controller_state || v.panels != g.panels) {
        DebugLog("result controller %s, state %d -> %d, panels 0x%x (diagnostic only)",
                 v.controller ? (v.controller == g.controller ? "same" : "new") : "none", g.controller_state, v.state,
                 v.panels);
        g.controller = v.controller;
        g.controller_state = v.state;
        g.panels = v.panels;
    }
    if (g.round && !g.round_done && now >= g.versus_pending_ms) {
        g.versus_pending_ms = now + 5000;
        DebugLog("round %d waiting: latches 0x%x, win %d/%d, gameover sync %d done %d, peer result %s", g.rounds + 1,
                 latches, v.win[0], v.win[1], v.gameover_sync, v.gameover_done,
                 g.peer_result.valid ? (g.peer_result.applied ? "applied" : "received") : "none");
    }
}

void pump() {
    std::unique_lock<std::mutex> serial(g_pumping, std::try_to_lock);
    if (!serial.owns_lock()) return;
    std::vector<std::function<void()>> calls;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        HandleLobbyMessages();
        const uint64_t now = net::now_ms();
        if (g.presence && (!g.link || g.down) && now >= g.retry_ms) {
            g.retry_ms = now + 30000;
            StartLink();
        }
        ReportEndpoint(now);
        LinkMembers(now);
        VersusPump(now);
        ExpireRequests(now);
        if (g.start_wanted && g.up && (!g.inv.friends_known || now - g.inv.friends_at > 30000)) RequestFriends(now);
        if (g.inv.joining && now > g.inv.joining->until_ms) {
            Note("The invitation from " + g.inv.joining->name + " expired");
            g.inv.joining.reset();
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
    s.in_match = s.in_room && ((g.flags & kFlagClosed) || !g.match.empty() || g.round);
    s.online_menu = g.start_wanted && !s.in_match;
    s.members = int(g.members.size());
    s.invite_room = g.inv.invite_room;
    s.sent_account = !g.inv.armed_account.empty() ? g.inv.armed_account : g.inv.sent_account;
    s.sent_name = !g.inv.armed_name.empty() ? g.inv.armed_name : g.inv.sent_name;
    s.sent = !g.inv.armed_account.empty()
     ? SentState::kWaitingForHost
           : g.inv.sent_invitation.empty()
     ? SentState::kNone
           : g.inv.sent_accepted
               ? SentState::kConnecting
                                               : SentState::kInvited;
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
    if (!LinkUsable() || !g.up || !g.inv.armed_account.empty() || !g.inv.sent_invitation.empty()) return false;

// The host's own room, waiting for player 2: the invitation reserves its free seat, no other room is made.
    if (!g.room || g.me != g.owner || g.members.size() != 1 || (g.flags & kFlagClosed) || !g.match.empty()) return false;
    g.inv.armed_account = account;
    g.inv.armed_name = name;
    SendInvite();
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
    if (!LinkUsable() || !g.inv.answering.empty()) return;
    Json body = Json::Object();
    body.set("invitation", invitation);
    body.set("accept", accept);
    g.inv.answering = invitation;
    g.inv.answering_accept = accept;
    Internal("invite.answer", std::move(body), Kind::kInviteAnswer);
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
