// The game's side of online play without the game: this test calls the Matching2 ("A"), libSceNet DGRAM_P2P and
// NpScore entry points the way cvPS4Network and cvPS4UdpSocket do (request structs, callbacks pumped like
// sceNpCheckCallback, 1600-byte datagrams, a one-byte MSG_PEEK readiness test), while other players use the lobby
// protocol and their own peer sockets. Needs CFB_TEST_LOBBY=ws://127.0.0.1:<port>/ pointing at a running development
// lobby (server/online/local/server.js); every socket is bound to loopback.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "net/identity.h"
#include "net/lobby_link.h"
#include "net/online_version.h"
#include "net/peer_socket.h"
#include "native_selection_state.h"
#include "online_menu.h"
#include "runtime_online.h"

#define SYSV __attribute__((sysv_abi))

namespace fs = std::filesystem;
using namespace cfb;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);          \
            ++g_failures;                                                \
        }                                                                \
    } while (0)

online::Settings g_settings;

// The production game reads the native Online-menu screen through a verified trampoline; these tests script it.
int g_native_state = -1, g_native_cursor = -1, g_native_mode = -1, g_native_menu = 0, g_native_waiting = 0;
const char* g_native_activity = "main_menu";
extern "C" const char* runtime_online_native_activity() { return g_native_activity; }
online::NativeSelectionState g_native_selection;
extern "C" int runtime_online_native_prematch() { return g_native_selection.prematch_eligible() ? 1 : 0; }
extern "C" int runtime_online_native_friend_room() {
    return g_native_selection.active &&
           online::NativeFriendRoomScreen(g_native_selection.raw_state, g_native_selection.raw_mode);
}
extern "C" int runtime_online_native_committed_mode() {
    return g_native_selection.active ? g_native_selection.committed_mode : -1;
}
extern "C" int runtime_online_native_menu_state(int* state, int* cursor, int* mode, int* menu, int* waiting) {
    if (g_native_state < 0) return 0;
    if (state) *state = g_native_state;
    if (cursor) *cursor = g_native_cursor;
    if (mode) *mode = g_native_mode;
    if (menu) *menu = g_native_menu;
    if (waiting) *waiting = g_native_waiting;
    return 1;
}
void NativeMenu(int cursor) {
    g_native_selection.Reset();
    g_native_state = 14;
    g_native_cursor = cursor;
    g_native_mode = cursor == 4 ? 0 : cursor == 5 ? 1 : cursor == 6 ? 2 : -1;
    g_native_menu = 1;
    g_native_waiting = 0;
    g_native_activity = "online_menu";
}
void NativeSelection(int state, int mode, bool ranked_or_casual) {
    g_native_selection.Update(state, mode, ranked_or_casual);
    g_native_state = state;
    g_native_cursor = -1;
    g_native_mode = g_native_selection.committed_mode;
    g_native_menu = 0;
    g_native_waiting = g_native_selection.invite_eligible() ? 1 : 0;
    g_native_activity = g_native_selection.invite_eligible() ? "waiting"
                      : g_native_selection.screen == online::SelectionScreen::kLocalColosseum ? "colosseum"
                      : g_native_selection.screen == online::SelectionScreen::kFriendMatch    ? "preparing"
                      : g_native_selection.screen == online::SelectionScreen::kBabel          ? "babel"
                                                                                              : "loading";
}
void NativeWaiting() {
    g_native_selection.Reset();
    g_native_state = 4;
    g_native_cursor = -1;
    g_native_mode = 0;
    g_native_menu = 0;
    g_native_waiting = 1;
    g_native_activity = "waiting";
}


template <class T> T Rd(const void* p, size_t offset) {
    T v;
    std::memcpy(&v, static_cast<const uint8_t*>(p) + offset, sizeof(v));
    return v;
}
template <class T> void Wr(void* p, size_t offset, T v) { std::memcpy(static_cast<uint8_t*>(p) + offset, &v, sizeof(v)); }

template <class F> F Fn(const char* name) {
    uintptr_t f = online::matching2_export(name);
    if (!f) f = online::p2p_export(name);
    if (!f) f = online::score_export(name);
    if (!f) std::printf("missing export %s\n", name);
    return reinterpret_cast<F>(f);
}

constexpr char kUsa[] = "CUSA14836-1.00";
constexpr char kCompat60[] = "cusa14836-1-00-60-base";
constexpr char kCompat30[] = "cusa14836-1-00-30-base";
constexpr char kCompatDlc[] = "cusa14836-1-00-30-dlc";
constexpr uint32_t kClosed = 0x40000000;
constexpr int32_t kEAgain = int32_t(0x80410123);
constexpr uint16_t kVport = 12345;
constexpr size_t kDatagram = 1600;

struct Seen {
    std::vector<std::pair<uint16_t, int32_t>> context;
    struct Request {
        uint32_t id = 0;
        uint16_t event = 0;
        int32_t error = 0;
        uint64_t room = 0, world_count = 0, me_account = 0, owner_account = 0;
        uint32_t world = 0, count = 0, total = 0;
        uint16_t me = 0, slots = 0, public_slots = 0, mode = 0xffff, tier = 0xffff;
        bool me_group = false;
        std::string me_name, owner_name;
        std::vector<std::string> names;
        std::vector<uint8_t> ext55;
    };
    std::vector<Request> requests;
    struct Room {
        uint16_t event = 0, member = 0;
        uint64_t account = 0;
        std::string name;
        std::vector<uint8_t> attr;
        uint32_t flags = 0;
        int32_t error = 0;
    };
    std::vector<Room> rooms;
} g_seen;

std::string IdAt(const uint8_t* p) { return std::string(reinterpret_cast<const char*>(p), strnlen(reinterpret_cast<const char*>(p), 16)); }

std::vector<uint8_t> MemberAttr(const uint8_t* member) {
    const uint8_t* attrs = Rd<const uint8_t*>(member, 0x48);
    if (!attrs || !Rd<uint64_t>(member, 0x50)) return {};
    const uint8_t* bytes = Rd<const uint8_t*>(attrs, 0x10);
    return std::vector<uint8_t>(bytes, bytes + Rd<uint64_t>(attrs, 0x18));
}

// The game's member slots as its own code fills them. Join (0x8101, 0x15d0f0): the slot keeps group storage only when
// the room has groups (Catherine's rooms have none) and allocates each member attribute at its joined size. Update
// (0x8107, 0x162160): a non-NULL group @0x40 is copied into that storage and each attribute into its buffer. Anything
// that would write through missing storage or past a buffer is a fault of the real game (session 003: guest 0x1622AA).
struct NativeSlot {
    std::vector<uint64_t> sizes;
};
std::map<std::string, NativeSlot> g_native_slots;
int g_native_faults = 0;

void NativeSlotJoined(const uint8_t* member) {
    NativeSlot slot;
    const uint8_t* attrs = Rd<const uint8_t*>(member, 0x48);
    for (uint64_t i = 0; attrs && i < Rd<uint64_t>(member, 0x50); ++i) slot.sizes.push_back(Rd<uint64_t>(attrs + i * 0x20, 0x18));
    g_native_slots[IdAt(member + 0x20)] = slot;
}

void NativeSlotUpdated(const uint8_t* member) {
    const auto it = g_native_slots.find(IdAt(member + 0x20));
    if (it == g_native_slots.end()) return; // the game finds no slot and copies nothing
    if (Rd<const uint8_t*>(member, 0x40)) {
        std::printf("native fault: member update carries a room group the slot has no storage for\n");
        ++g_native_faults;
    }
    const uint8_t* attrs = Rd<const uint8_t*>(member, 0x48);
    const uint64_t count = Rd<uint64_t>(member, 0x50);
    for (uint64_t i = 0; attrs && i < count; ++i) {
        if (i >= it->second.sizes.size() || Rd<uint64_t>(attrs + i * 0x20, 0x18) > it->second.sizes[i]) {
            std::printf("native fault: member update attribute %llu does not fit its slot\n", (unsigned long long)i);
            ++g_native_faults;
        }
    }
}

SYSV void OnContext(uint16_t ctx, uint16_t event, uint8_t cause, int32_t error, void* arg) {
    (void)ctx, (void)cause, (void)arg;
    g_seen.context.push_back({event, error});
}

SYSV void OnRequest(uint16_t ctx, uint32_t id, uint16_t event, int32_t error, const void* data, void* arg) {
    (void)ctx, (void)arg;
    Seen::Request r;
    r.id = id;
    r.event = event;
    r.error = error;
    if (data && !error && (event == 0x7101 || event == 0x7102)) {
        const uint8_t* internal = Rd<const uint8_t*>(data, 0);
        r.public_slots = Rd<uint16_t>(internal, 0);
        r.slots = Rd<uint16_t>(internal, 8);
        r.world = Rd<uint32_t>(internal, 0xc);
        r.room = Rd<uint64_t>(internal, 0x18);
        const uint8_t* me = Rd<const uint8_t*>(data, 0x18);
        r.me = Rd<uint16_t>(me, 0x38);
        r.me_account = Rd<uint64_t>(me, 0x10);
        r.me_name = IdAt(me + 0x20);
        r.me_group = Rd<const uint8_t*>(me, 0x40) != nullptr;
        for (const uint8_t* m = Rd<const uint8_t*>(data, 8); m; m = Rd<const uint8_t*>(m, 0)) {
            r.names.push_back(IdAt(m + 0x20));
            NativeSlotJoined(m);
        }
        r.count = uint32_t(Rd<uint64_t>(data, 0x10));
    }
    if (data && !error && event == 0x0002) {
        r.world_count = Rd<uint64_t>(data, 8);
        r.world = Rd<uint32_t>(Rd<const uint8_t*>(data, 0), 8);
    }
    if (data && !error && event == 0x7106) {
        r.total = Rd<uint32_t>(data, 4);
        r.count = Rd<uint32_t>(data, 8);
        const uint8_t* room = Rd<const uint8_t*>(data, 0x10);
        if (room) {
            r.room = Rd<uint64_t>(room, 0x20);
            r.slots = Rd<uint16_t>(room, 8);
            r.owner_account = Rd<uint64_t>(room, 0x40);
            r.owner_name = IdAt(room + 0x50);
            const uint8_t* ints = Rd<const uint8_t*>(room, 0x78);
            for (uint64_t i = 0; ints && i < Rd<uint64_t>(room, 0x80); ++i) {
                if (Rd<uint16_t>(ints, i * 8) == 0x4d) r.mode = uint16_t(Rd<uint32_t>(ints, i * 8 + 4));
                if (Rd<uint16_t>(ints, i * 8) == 0x4c) r.tier = uint16_t(Rd<uint32_t>(ints, i * 8 + 4));
            }
            const uint8_t* ext = Rd<const uint8_t*>(room, 0x98);
            if (ext && Rd<uint64_t>(room, 0xa0) && Rd<uint16_t>(ext, 0) == 0x55) {
                const uint8_t* bytes = Rd<const uint8_t*>(ext, 8);
                r.ext55.assign(bytes, bytes + Rd<uint64_t>(ext, 0x10));
            }
        }
    }
    if (data && !error && event == 0x7005) {
        r.count = uint32_t(Rd<uint64_t>(data, 8));
        const uint8_t* room = Rd<const uint8_t*>(data, 0);
        if (room) {
            r.room = Rd<uint64_t>(room, 0x20);
            const uint8_t* ints = Rd<const uint8_t*>(room, 0x78);
            // The game keeps a friend's room only with two int attrs, mode 0x4d second and equal to 2.
            if (ints && Rd<uint64_t>(room, 0x80) == 2 && Rd<uint16_t>(ints, 8) == 0x4d) r.mode = uint16_t(Rd<uint32_t>(ints, 12));
        }
    }
    if (data && !error && event == 0x7008) {
        r.count = uint32_t(Rd<uint64_t>(data, 8));
        const uint8_t* user = Rd<const uint8_t*>(data, 0);
        if (user && Rd<uint64_t>(user, 0x48) == 1) r.room = Rd<uint64_t>(Rd<const uint8_t*>(user, 0x40), 0x10);
    }
    if (data && !error && event == 0x0103) r.room = Rd<uint64_t>(data, 0);
    g_seen.requests.push_back(std::move(r));
}

SYSV void OnRoom(uint16_t ctx, uint64_t room, uint16_t event, const void* data, void* arg) {
    (void)ctx, (void)room, (void)arg;
    Seen::Room r;
    r.event = event;
    if ((event == 0x8101 || event == 0x8102) && data) {
        const uint8_t* member = Rd<const uint8_t*>(data, 0);
        r.member = Rd<uint16_t>(member, 0x38);
        r.account = Rd<uint64_t>(member, 0x10);
        r.name = IdAt(member + 0x20);
        r.attr = MemberAttr(member);
        if (event == 0x8101) NativeSlotJoined(member);
    }
    if (event == 0x8107 && data) {
        const uint8_t* member = Rd<const uint8_t*>(data, 0);
        NativeSlotUpdated(member);
        r.member = Rd<uint16_t>(member, 0x38);
        const uint8_t* const* list = Rd<const uint8_t* const*>(data, 0x18);
        if (list && Rd<uint64_t>(data, 0x20)) {
            const uint8_t* bytes = Rd<const uint8_t*>(list[0], 0x10);
            r.attr.assign(bytes, bytes + Rd<uint64_t>(list[0], 0x18));
        }
    }
    if (event == 0x1106 && data) r.flags = Rd<uint32_t>(Rd<const uint8_t*>(data, 8), 0);
    if (event == 0x1105 && data) r.member = Rd<uint16_t>(data, 2);
    if ((event == 0x1103 || event == 0x1104) && data) r.error = Rd<int32_t>(data, 4);
    g_seen.rooms.push_back(r);
}

bool PumpUntil(const std::function<bool()>& done, int timeout_ms = 8000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        online::pump();
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return done();
}

const Seen::Request* RequestById(uint32_t id) {
    for (const auto& r : g_seen.requests)
        if (r.id == id) return &r;
    return nullptr;
}

bool SawRoomEvent(size_t from, uint16_t event, uint16_t member) {
    for (size_t i = from; i < g_seen.rooms.size(); ++i)
        if (g_seen.rooms[i].event == event && g_seen.rooms[i].member == member) return true;
    return false;
}

const Seen::Room* LastRoomEvent(uint16_t event) {
    for (auto it = g_seen.rooms.rbegin(); it != g_seen.rooms.rend(); ++it)
        if (it->event == event) return &*it;
    return nullptr;
}

const uint32_t kLoopback = net::parse_ip("127.0.0.1");

net::Json Attr(int id, const std::vector<uint8_t>& bytes) {
    net::Json pair = net::Json::Array();
    pair.push(int64_t(id));
    pair.push(net::hex_encode(bytes.data(), bytes.size()));
    net::Json list = net::Json::Array();
    list.push(std::move(pair));
    return list;
}

net::Json IntPair(int id, int value) {
    net::Json pair = net::Json::Array();
    pair.push(int64_t(id));
    pair.push(int64_t(value));
    return pair;
}

// A player on another PC: a lobby link with its events, and its own peer socket on loopback.
struct Player {
    net::Identity id;
    net::LobbyLink link;
    std::vector<net::LobbyMessage> inbox;
    std::shared_ptr<net::PeerSocket> socket;
    net::Json room;
    int me = 0, peer_link = -1;
    const char* activity = "waiting";
    uint64_t presence_at = 0;
    static net::LobbyLink::Options Options(const std::string& url, const net::Identity& id, const char* name,
                                           const char* compat) {
        net::LobbyLink::Options o;
        o.url = url;
        o.hello = [id, name = std::string(name), compat = std::string(compat)] {
            return net::hello_body(id, name, net::kOnlineGame, true, true, false, kUsa, compat, 0, "game");
        };
        return o;
    }
    Player(const std::string& url, const fs::path& dir, const char* name, const char* compat = kCompat30)
        : id(net::load_identity(dir)), link(Options(url, id, name, compat)) {
        link.start();
        Next([](const net::LobbyMessage& m) { return m.kind == net::LobbyMessage::Kind::kUp; });
        SetActivity("waiting");
    }
    ~Player() {
        socket.reset();
        link.stop();
    }
    std::optional<net::LobbyMessage> Next(const std::function<bool(const net::LobbyMessage&)>& match, int seconds = 10) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (std::chrono::steady_clock::now() < deadline) {
            online::pump();
            if (presence_at && net::now_ms() - presence_at >= 5000) {
                net::Json body = net::Json::Object();
                body.set("state", activity);
                link.request("presence.game", std::move(body));
                presence_at = net::now_ms();
            }
            net::LobbyMessage m;
            while (link.poll(m)) inbox.push_back(std::move(m));
            for (size_t i = 0; i < inbox.size(); ++i) {
                if (!match(inbox[i])) continue;
                net::LobbyMessage found = std::move(inbox[i]);
                inbox.erase(inbox.begin() + ptrdiff_t(i));
                return found;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return std::nullopt;
    }
    net::Json Call(const char* op, net::Json body, std::string* code_out = nullptr) {
        const uint32_t seq = link.request(op, std::move(body));
        auto m = Next([&](const net::LobbyMessage& r) { return r.kind == net::LobbyMessage::Kind::kResponse && r.seq == seq; });
        if (code_out) *code_out = m ? m->code : "timeout";
        return m ? m->body : net::Json::Object();
    }
    void SetActivity(const char* value) {
        activity = value;
        presence_at = net::now_ms();
        net::Json body = net::Json::Object();
        body.set("state", value);
        std::string code;
        Call("presence.game", std::move(body), &code);
        CHECK(code == "ok");
    }
    std::optional<net::LobbyMessage> Event(const char* name, int seconds = 10) {
        return Next([&](const net::LobbyMessage& m) { return m.kind == net::LobbyMessage::Kind::kEvent && m.event == name; },
                    seconds);
    }
    std::string Join(uint64_t room_id, const std::vector<uint8_t>& member_attr = {}, const char* code = nullptr,
                     const char* invitation = nullptr) {
        net::Json body = net::Json::Object();
        body.set("room", net::u64_text(room_id));
        if (!member_attr.empty()) body.set("member_bin", Attr(0x59, member_attr));
        if (code) body.set("code", code);
        if (invitation) body.set("invitation", invitation);
        std::string result;
        const net::Json reply = Call("room.join", body, &result);
        if (result == "ok") {
            room = reply["room"];
            me = int(reply["me"].as_int());
        }
        return result;
    }
    void Leave() {
        net::Json body = net::Json::Object();
        body.set("room", room["id"]);
        Call("room.leave", body);
        socket.reset();
        peer_link = -1;
    }
    // Opens a peer socket, reports it and dials the game (member `game_member`) once the lobby tells its endpoint.
    bool Dial(uint64_t game_account) {
        net::PeerSocket::Options options;
        options.bind_ip = kLoopback;
        std::string error;
        socket = net::PeerSocket::open(options, &error);
        if (!socket) return false;
        net::Json udp = net::Json::Object();
        udp.set("port", int64_t(socket->port()));
        net::Json lan = net::Json::Array();
        net::Json c = net::Json::Object();
        c.set("ip", "127.0.0.1");
        c.set("port", int64_t(socket->port()));
        lan.push(std::move(c));
        udp.set("lan", std::move(lan));
        link.request("udp", udp);
        auto peer = Next([&](const net::LobbyMessage& m) {
            return m.kind == net::LobbyMessage::Kind::kEvent && m.event == "peer" &&
                   m.body["room"].as_u64() == room["id"].as_u64();
        });
        if (!peer) return false;
        net::RoomKey key{};
        std::vector<uint8_t> bytes;
        net::hex_decode(room["key"].as_string(), bytes);
        if (bytes.size() != key.size()) return false;
        std::memcpy(key.data(), bytes.data(), key.size());
        socket->set_room(key, id.account);
        std::vector<net::Endpoint> candidates;
        if (peer->body["port"].as_int()) candidates.push_back({net::parse_ip(peer->body["ip"].as_string()), uint16_t(peer->body["port"].as_int())});
        for (const net::Json& e : peer->body["lan"].items())
            candidates.push_back({net::parse_ip(e["ip"].as_string()), uint16_t(e["port"].as_int())});
        socket->set_peer(game_account, candidates, uint16_t(peer->body["member"].as_int()));
        peer_link = socket->connect(game_account);
        return peer_link >= 0;
    }
};

using Init = int32_t SYSV (*)(const void*);
using CreateContext = int32_t SYSV (*)(const void*, uint16_t*);
using RegisterCtx = int32_t SYSV (*)(void*, void*);
using Register = int32_t SYSV (*)(uint16_t, void*, void*);
using SetOpt = int32_t SYSV (*)(uint16_t, const void*);
using Start = int32_t SYSV (*)(uint16_t, uint64_t);
using Stop = int32_t SYSV (*)(uint16_t);
using ServerId = int32_t SYSV (*)(uint16_t, uint16_t*);
using Request = int32_t SYSV (*)(uint16_t, const void*, const void*, uint32_t*);
using Status = int32_t SYSV (*)(uint16_t, uint64_t, uint16_t, int32_t*, uint32_t*, uint16_t*);
using Info = int32_t SYSV (*)(uint16_t, uint64_t, uint16_t, int32_t, uint8_t*);
using Socket = int32_t SYSV (*)(const char*, int32_t, int32_t, int32_t);
using SockOpt = int32_t SYSV (*)(int32_t, int32_t, int32_t, const void*, uint32_t);
using Bind = int32_t SYSV (*)(int32_t, const uint8_t*, uint32_t);
using SendTo = int64_t SYSV (*)(int32_t, const void*, uint64_t, int32_t, const uint8_t*, uint32_t);
using RecvFrom = int64_t SYSV (*)(int32_t, void*, uint64_t, int32_t, uint8_t*, uint32_t*);
using Close = int32_t SYSV (*)(int32_t);
using ScoreCtx = int32_t SYSV (*)(uint32_t, int32_t);
using ScoreRequest = int32_t SYSV (*)(int32_t);
using ScoreRecord = int32_t SYSV (*)(int32_t, uint32_t, int64_t, const void*, const void*, uint32_t*, const uint64_t*,
                                     const void*);
using ScorePoll = int32_t SYSV (*)(int32_t, int32_t*);
using ScoreRange = int32_t SYSV (*)(int32_t, uint32_t, uint32_t, void*, uint64_t, void*, uint64_t, void*, uint64_t,
                                    uint64_t, uint64_t*, uint32_t*, const void*);
using ScoreFriends = int32_t SYSV (*)(int32_t, uint32_t, int32_t, void*, uint64_t, void*, uint64_t, void*, uint64_t,
                                      uint64_t, uint64_t*, uint32_t*, const void*);
using ScoreAccounts = int32_t SYSV (*)(int32_t, uint32_t, const uint64_t*, uint64_t, void*, uint64_t, void*, uint64_t,
                                       void*, uint64_t, uint64_t, uint64_t*, uint32_t*, const void*);
using ScoreBoard = int32_t SYSV (*)(int32_t, uint32_t, void*, const void*);

void CheckNativeRankings(uint64_t unranked, int64_t points) {
    const int32_t title = Fn<ScoreCtx>("sceNpScoreCreateNpTitleCtxA")(0, 0);
    const auto request = Fn<ScoreRequest>("sceNpScoreCreateRequest");
    const auto drop = Fn<ScoreRequest>("sceNpScoreDeleteRequest");
    const auto read_range = Fn<ScoreRange>("sceNpScoreGetRankingByRangeA");
    const auto read_accounts = Fn<ScoreAccounts>("sceNpScoreGetRankingByAccountIdAsync");
    const auto read_friends = Fn<ScoreFriends>("sceNpScoreGetFriendsRankingA");
    const auto wait = Fn<ScorePoll>("sceNpScoreWaitAsync");
    CHECK(title > 0);
    const int32_t id = request(title);
    CHECK(id > 0);
    alignas(8) uint8_t rank[0x90] = {};
    uint32_t total = 99;
    uint64_t date = 0;
    CHECK(read_range(id, 610, 1, rank, sizeof(rank), nullptr, 0, nullptr, 0, 1, &date, &total, nullptr) == 1);
    CHECK(IdAt(rank) == g_settings.online_id && Rd<uint32_t>(rank, 0x5c) == 1 && Rd<uint32_t>(rank, 0x60) == 1 &&
          Rd<int64_t>(rank, 0x70) == points && Rd<uint64_t>(rank, 0x78) == date && date > 62135596800000000ULL &&
          Rd<uint64_t>(rank, 0x80) == g_settings.identity.account && total == 1);
    CHECK(read_range(id, 610, 2, rank, sizeof(rank), nullptr, 0, nullptr, 0, 1, &date, &total, nullptr) == 0);
    CHECK(total == 1 && Rd<uint64_t>(rank, 0x80) == 0);
    CHECK(read_range(id, 1000, 1, rank, sizeof(rank), nullptr, 0, nullptr, 0, 1, &date, &total, nullptr) == 0);
    CHECK(total == 0 && date == 0);
    // The native game pages past the last entry; an offset beyond the known total is a verified empty page
    // served locally, and a repeated first page is served from the short-lived snapshot without a new request.
    CHECK(read_range(id, 1000, 101, rank, sizeof(rank), nullptr, 0, nullptr, 0, 1, &date, &total, nullptr) == 0);
    CHECK(total == 0 && date == 0 && Rd<uint64_t>(rank, 0x80) == 0);
    CHECK(read_range(id, 1000, 1, rank, sizeof(rank), nullptr, 0, nullptr, 0, 1, &date, &total, nullptr) == 0);
    CHECK(total == 0);
    CHECK(read_range(id, 610, 101, rank, sizeof(rank), nullptr, 0, nullptr, 0, 1, &date, &total, nullptr) == 0);
    CHECK(total == 1 && date == 0);
    // The native game pages 1, 101, ..., 901; every page past the single entry is a verified empty page served
    // locally with the known total, never a Worker error.
    int32_t collected = -1;
    CHECK(read_range(id, 610, 901, rank, sizeof(rank), nullptr, 0, nullptr, 0, 1, &date, &total, nullptr) == 0);
    CHECK(total == 1);
    CHECK(read_friends(id, 610, 1, rank, sizeof(rank), nullptr, 0, nullptr, 0, 1, &date, &total, nullptr) == 1);
    CHECK(total == 1 && Rd<uint64_t>(rank, 0x80) == g_settings.identity.account);
    const uint64_t accounts[] = {unranked, g_settings.identity.account};
    alignas(8) uint8_t records[2][0x98] = {};
    CHECK(read_accounts(id, 610, accounts, sizeof(accounts), records, sizeof(records), nullptr, 0, nullptr, 0, 2,
                        &date, &total, nullptr) == 0);
    CHECK(wait(id, &collected) == 0 && collected == 1);
    CHECK(total == 1 && Rd<int32_t>(records[0], 0) == 0 && Rd<int32_t>(records[1], 0) == 1 &&
          IdAt(records[1] + 8) == g_settings.online_id && Rd<int64_t>(records[1], 0x78) == points);
    alignas(8) uint8_t info[24] = {};
    CHECK(Fn<ScoreBoard>("sceNpScoreGetBoardInfo")(id, 610, info, nullptr) == 0);
    CHECK(Rd<uint32_t>(info, 4) == 1 && Rd<uint32_t>(info, 8) == 0);
    CHECK(Fn<ScoreRequest>("sceNpScoreAbortRequest")(id) == 0);
    CHECK(Fn<ScorePoll>("sceNpScorePollAsync")(id, &collected) == 0 && collected == int32_t(0x80550707));
    CHECK(drop(id) == 0);
    CHECK(Fn<ScoreRequest>("sceNpScoreDeleteNpTitleCtx")(title) == 0);
}

void Address(uint8_t* out, uint32_t ip_be, uint16_t port_be, uint16_t vport) {
    std::memset(out, 0, 16);
    out[0] = 16;
    out[1] = 2;
    Wr<uint16_t>(out, 2, port_be);
    Wr<uint32_t>(out, 4, ip_be);
    Wr<uint16_t>(out, 8, uint16_t(vport >> 8 | vport << 8));
}

// cvNetwork's room description (attrs 0x55 and 0x57, the same 0x38 bytes): mode, the owner's online id, closed flag.
std::vector<uint8_t> Description(uint32_t mode, const std::string& owner) {
    std::vector<uint8_t> d(0x38);
    Wr<uint32_t>(d.data(), 0, mode);
    std::memcpy(d.data() + 4, owner.data(), std::min<size_t>(owner.size(), 16));
    return d;
}

// The game's game-message datagram: {u16 0x630, u16 kind 1, u32, u64 time, 6 records of 0x108}.
std::vector<uint8_t> Datagram(uint32_t stamp) {
    std::vector<uint8_t> d(kDatagram);
    Wr<uint16_t>(d.data(), 0, 0x630);
    Wr<uint16_t>(d.data(), 2, 1);
    Wr<uint64_t>(d.data(), 8, uint64_t(stamp) * 1000);
    for (int r = 0; r < 6; ++r) {
        uint8_t* record = d.data() + 0x10 + r * 0x108;
        record[0] = 1;
        Wr<uint32_t>(record, 0x100, 20);
        Wr<uint32_t>(record, 0x104, stamp - uint32_t(5 - r));
    }
    return d;
}

uint32_t CreateRoomAsGame(uint16_t ctx, const void* opt, uint32_t mode, uint32_t tier, const std::vector<uint8_t>& member,
                          bool wait = true) {
    const std::vector<uint8_t> desc = Description(mode, g_settings.online_id);
    uint8_t ints[16] = {};
    Wr<uint16_t>(ints, 0, 0x4c);
    Wr<uint32_t>(ints, 4, tier);
    Wr<uint16_t>(ints, 8, 0x4d);
    Wr<uint32_t>(ints, 12, mode);
    uint8_t internal[0x18] = {}, external[0x18] = {}, member_attr[0x18] = {};
    Wr<uint16_t>(internal, 0, 0x57);
    Wr<const uint8_t*>(internal, 8, desc.data());
    Wr<uint64_t>(internal, 0x10, desc.size());
    Wr<uint16_t>(external, 0, 0x55);
    Wr<const uint8_t*>(external, 8, desc.data());
    Wr<uint64_t>(external, 0x10, desc.size());
    Wr<uint16_t>(member_attr, 0, 0x59);
    Wr<const uint8_t*>(member_attr, 8, member.data());
    Wr<uint64_t>(member_attr, 0x10, member.size());
    uint8_t signaling[8] = {1};
    uint8_t request[0xc0] = {};
    Wr<uint16_t>(request, 0, 2);
    Wr<uint32_t>(request, 0xc, 1);
    Wr<uint8_t*>(request, 0x60, internal);
    Wr<uint64_t>(request, 0x68, 1);
    Wr<uint8_t*>(request, 0x70, ints);
    Wr<uint64_t>(request, 0x78, 2);
    Wr<uint8_t*>(request, 0x90, external);
    Wr<uint64_t>(request, 0x98, 1);
    Wr<uint8_t*>(request, 0xa0, member_attr);
    Wr<uint64_t>(request, 0xa8, 1);
    Wr<uint8_t*>(request, 0xb0, signaling);
    uint32_t id = 0;
    CHECK(Fn<Request>("sceNpMatching2CreateJoinRoomA")(ctx, request, opt, &id) == 0);
    if (wait) CHECK(PumpUntil([&] { return RequestById(id); }));
    return id;
}

uint32_t SearchAsGame(uint16_t ctx, const void* opt, uint32_t mode) {
    uint8_t filter[16] = {};
    filter[0] = 1; // EQ
    Wr<uint16_t>(filter, 8, 0x4d);
    Wr<uint32_t>(filter, 0xc, mode);
    uint16_t attrs[3] = {0x55, 0x4c, 0x4d};
    uint8_t request[0x50] = {};
    request[0] = 0x10;
    Wr<uint32_t>(request, 4, 1);
    Wr<uint32_t>(request, 0x14, 20);
    Wr<uint32_t>(request, 0x18, 0x60000000);
    Wr<uint8_t*>(request, 0x20, filter);
    Wr<uint64_t>(request, 0x28, 1);
    Wr<uint16_t*>(request, 0x40, attrs);
    Wr<uint64_t>(request, 0x48, 3);
    uint32_t id = 0;
    CHECK(Fn<Request>("sceNpMatching2SearchRoom")(ctx, request, opt, &id) == 0);
    CHECK(PumpUntil([&] { return RequestById(id); }));
    return id;
}

// Catherine's Ranked search as the game builds it: 0x4c >= 0, 0x4c <= upper bound, 0x4d == 0. The upper bound grows
// 1, 2, 3, 9 (the table of the game's own expansion).
uint32_t SearchRankedAsGame(uint16_t ctx, const void* opt, uint32_t upper) {
    struct Filter {
        uint8_t op;
        uint16_t attr;
        uint32_t value;
    } filters[3] = {{6, 0x4c, 0}, {4, 0x4c, upper}, {1, 0x4d, 0}};
    uint8_t list[3 * 16] = {};
    for (size_t i = 0; i < 3; ++i) {
        list[i * 16] = filters[i].op;
        Wr<uint16_t>(list, i * 16 + 8, filters[i].attr);
        Wr<uint32_t>(list, i * 16 + 0xc, filters[i].value);
    }
    uint8_t request[0x50] = {};
    request[0] = 0x10;
    Wr<uint32_t>(request, 4, 1);
    Wr<uint32_t>(request, 0x10, 1);
    Wr<uint32_t>(request, 0x14, 20);
    Wr<uint32_t>(request, 0x18, 0x60000000);
    Wr<uint8_t*>(request, 0x20, list);
    Wr<uint64_t>(request, 0x28, 3);
    uint32_t id = 0;
    CHECK(Fn<Request>("sceNpMatching2SearchRoom")(ctx, request, opt, &id) == 0);
    CHECK(PumpUntil([&] { return RequestById(id); }));
    return id;
}

// A player of another PC hosts a room of its own: the attributes the game publishes, and the lobby's mode label.
uint64_t PeerRoom(Player& player, uint32_t tier, uint32_t mode, const std::string& name) {
    net::Json create = net::Json::Object();
    create.set("world", 1);
    create.set("slots", 2);
    net::Json ints = net::Json::Array();
    net::Json tier_pair = net::Json::Array();
    tier_pair.push(int64_t(0x4c));
    tier_pair.push(int64_t(tier));
    ints.push(std::move(tier_pair));
    net::Json mode_pair = net::Json::Array();
    mode_pair.push(int64_t(0x4d));
    mode_pair.push(int64_t(mode));
    ints.push(std::move(mode_pair));
    create.set("ints", ints);
    create.set("bin_ext", Attr(0x55, Description(mode, name)));
    create.set("mode", std::string(mode == 0 ? "versus_ranked" : mode == 1 ? "versus_casual" : "versus_private"));
    std::string code;
    const net::Json made = player.Call("room.create", create, &code);
    CHECK(code == "ok");
    player.room = made["room"];
    player.me = int(made["me"].as_int());
    return made["room"]["id"].as_u64();
}

uint32_t JoinAsGame(uint16_t ctx, const void* opt, uint64_t room, const std::vector<uint8_t>& member) {
    uint8_t member_attr[0x18] = {};
    Wr<uint16_t>(member_attr, 0, 0x59);
    Wr<const uint8_t*>(member_attr, 8, member.data());
    Wr<uint64_t>(member_attr, 0x10, member.size());
    uint8_t request[0x28] = {};
    Wr<uint64_t>(request, 0, room);
    Wr<uint8_t*>(request, 0x18, member_attr);
    Wr<uint64_t>(request, 0x20, 1);
    uint32_t id = 0;
    CHECK(Fn<Request>("sceNpMatching2JoinRoomA")(ctx, request, opt, &id) == 0);
    CHECK(PumpUntil([&] { return RequestById(id); }));
    return id;
}

void LeaveAsGame(uint16_t ctx, const void* opt, uint64_t room) {
    uint8_t request[0x18] = {};
    Wr<uint64_t>(request, 0, room);
    uint32_t id = 0;
    CHECK(Fn<Request>("sceNpMatching2LeaveRoom")(ctx, request, opt, &id) == 0);
    CHECK(PumpUntil([&] { return RequestById(id); }));
    CHECK(RequestById(id) && RequestById(id)->error == 0 && RequestById(id)->room == room);
}

void SetClosed(uint16_t ctx, const void* opt, uint64_t room, bool closed) {
    uint8_t request[0x40] = {};
    Wr<uint64_t>(request, 0, room);
    Wr<uint32_t>(request, 8, kClosed);
    Wr<uint32_t>(request, 0xc, closed ? kClosed : 0);
    uint32_t id = 0;
    CHECK(Fn<Request>("sceNpMatching2SetRoomDataInternal")(ctx, request, opt, &id) == 0);
    CHECK(PumpUntil([&] { return RequestById(id); }));
    CHECK(RequestById(id) && RequestById(id)->error == 0);
}

// Signaling as cvPS4Network polls it every frame: pending until the member's link is up, then active at its own
// address; returns that address (network order) and port.
bool WaitActive(uint16_t ctx, uint64_t room, uint16_t member, uint32_t* ip, uint16_t* port) {
    int32_t status = 0;
    return PumpUntil([&] {
        return Fn<Status>("sceNpMatching2SignalingGetConnectionStatus")(ctx, room, member, &status, ip, port) == 0 && status == 2;
    }, 15000);
}

// The game's own datagrams both ways: 1600 bytes out to the signaled address, a one-byte MSG_PEEK readiness test, the
// read with MSG_DONTWAIT reporting the member's own address and the game's vport, then EAGAIN.
void ExchangeDatagrams(int32_t sock, Player& player, uint32_t ip, uint16_t port) {
    uint8_t to[16];
    Address(to, ip, port, kVport);
    const std::vector<uint8_t> out = Datagram(100);
    CHECK(Fn<SendTo>("sceNetSendto")(sock, out.data(), out.size(), 0x80, to, 16) == int64_t(out.size()));
    std::vector<uint8_t> got;
    CHECK(PumpUntil([&] { return player.socket->receive(player.peer_link, got); }));
    CHECK(got == out);
    uint8_t buffer[0x800], from[16];
    uint32_t from_size = 16;
    for (uint32_t stamp = 200; stamp < 203; ++stamp) {
        const std::vector<uint8_t> in = Datagram(stamp);
        CHECK(player.socket->send(player.peer_link, in.data(), in.size()));
    }
    for (uint32_t stamp = 200; stamp < 203; ++stamp) {
        CHECK(PumpUntil([&] {
            from_size = 16;
            return Fn<RecvFrom>("sceNetRecvfrom")(sock, buffer, 1, 0x82, from, &from_size) == 1;
        }));
        from_size = 16;
        const int64_t n = Fn<RecvFrom>("sceNetRecvfrom")(sock, buffer, sizeof(buffer), 0x80, from, &from_size);
        CHECK(n == int64_t(kDatagram) && std::memcmp(buffer, Datagram(stamp).data(), kDatagram) == 0);
        CHECK(from_size == 16 && Rd<uint32_t>(from, 4) == ip && Rd<uint16_t>(from, 8) == uint16_t(kVport >> 8 | kVport << 8));
    }
    from_size = 16;
    CHECK(Fn<RecvFrom>("sceNetRecvfrom")(sock, buffer, 1, 0x82, from, &from_size) == kEAgain);
    CHECK(Fn<RecvFrom>("sceNetRecvfrom")(sock, buffer, sizeof(buffer), 0x80, from, &from_size) == kEAgain);
    // The game addresses itself at 127.0.0.1 among its peers: that datagram goes nowhere, as on the console.
    Address(to, __builtin_bswap32(kLoopback), uint16_t(3658 >> 8 | (3658 & 0xff) << 8), kVport);
    CHECK(Fn<SendTo>("sceNetSendto")(sock, out.data(), out.size(), 0x80, to, 16) == int64_t(out.size()));
}

} // namespace

namespace cfb::online {
const Settings& settings() { return g_settings; }
} // namespace cfb::online

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // A stuck exchange must fail the suite, never hang the runner.
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::minutes(4));
        std::printf("online HLE tests: FAILED (timed out)\n");
        std::_Exit(2);
    }).detach();
    const char* url = std::getenv("CFB_TEST_LOBBY");
    if (!url || !*url) {
        std::printf("CFB_TEST_LOBBY is not set: start server/online/local/server.js and point it there\n");
        return 1;
    }
    std::random_device random;
    const fs::path base = fs::temp_directory_path() / ("cfb-online-hle-" + std::to_string(random()));
    fs::create_directories(base);

    // Builds, gameplay rates and DLC settings each give their own key; only identical keys meet.
    CHECK(net::compat_key(kUsa, 60, false) == kCompat60 && net::compat_key(kUsa, 30, false) == kCompat30 &&
          net::compat_key(kUsa, 30, true) == kCompatDlc && net::compat_key(kUsa, 0, false) == kCompat30);
    CHECK(net::compat_key("CUSA15036-1.01", 60, false) == "cusa15036-1-01-60-base");
    CHECK(net::compat_key("CUSA14836-1.00", 120, false) == "cusa14836-1-00-120-base" &&
          net::compat_key(kUsa, 144, false) != kCompat60);
    CHECK(net::compat_key("CUSA15036-1.01", 240, true).size() <= 32);

    g_settings.enabled = true;
    g_settings.game = net::kOnlineGame;
    g_settings.build = kUsa;
    g_settings.compat = kCompat30;
    g_settings.engine_hz = 30;
    g_settings.identity = net::load_identity(base / "alpha");
    g_settings.online_id = "Alpha";
    g_settings.config.enabled = true;
    g_settings.config.lobby = "ws://127.0.0.1:1/";
    g_settings.config.stun = "off";
    g_settings.config.upnp = false;
    g_settings.config.bind_ip = kLoopback;
    CHECK(g_settings.identity.ok());

    uint8_t opt[0x18] = {};
    Wr<void*>(opt, 0, reinterpret_cast<void*>(&OnRequest));
    Wr<uint32_t>(opt, 0x10, 30000000);
    CHECK(Fn<Init>("sceNpMatching2Initialize")(nullptr) == 0);
    uint16_t ctx = 0;
    uint8_t ctx_param[0x10] = {};
    Wr<int32_t>(ctx_param, 0, 1);
    CHECK(Fn<CreateContext>("sceNpMatching2CreateContextA")(ctx_param, &ctx) == 0 && ctx == 1);
    CHECK(Fn<RegisterCtx>("sceNpMatching2RegisterContextCallback")(reinterpret_cast<void*>(&OnContext), nullptr) == 0);
    CHECK(Fn<Register>("sceNpMatching2RegisterRoomEventCallback")(ctx, reinterpret_cast<void*>(&OnRoom), nullptr) == 0);
    CHECK(Fn<Register>("sceNpMatching2RegisterSignalingCallback")(ctx, nullptr, nullptr) == 0);
    CHECK(Fn<SetOpt>("sceNpMatching2SetDefaultRequestOptParam")(ctx, opt) == 0);

    // An unreachable lobby: the context starts over with "service unavailable", and nothing else happens.
    CHECK(Fn<Start>("sceNpMatching2ContextStart")(ctx, 0) == 0);
    CHECK(PumpUntil([] { return !g_seen.context.empty(); }, 40000));
    CHECK(!g_seen.context.empty() && g_seen.context[0] == std::make_pair(uint16_t(0x6f01), int32_t(0x80550d02)));
    CHECK(Fn<Stop>("sceNpMatching2ContextStop")(ctx) == 0);
    CHECK(PumpUntil([] { return g_seen.context.size() >= 2; }));

    g_settings.config.lobby = url;
    g_seen.context.clear();
    online::start_presence();
    CHECK(Fn<Start>("sceNpMatching2ContextStart")(ctx, 0) == 0);
    CHECK(PumpUntil([] {
        return std::find(g_seen.context.begin(), g_seen.context.end(), std::make_pair(uint16_t(0x6f02), int32_t(0))) !=
               g_seen.context.end();
    }, 15000));
    uint16_t server = 0;
    CHECK(Fn<ServerId>("sceNpMatching2GetServerId")(ctx, &server) == 0 && server == 1);
    uint8_t worlds_request[8] = {1};
    uint32_t worlds = 0;
    CHECK(Fn<Request>("sceNpMatching2GetWorldInfoList")(ctx, worlds_request, nullptr, &worlds) == 0);
    CHECK(PumpUntil([&] { return RequestById(worlds); }));
    CHECK(RequestById(worlds) && RequestById(worlds)->error == 0 && RequestById(worlds)->world_count >= 1 &&
          RequestById(worlds)->world == 1);

    // Malformed calls are refused without touching anything.
    CHECK(Fn<Request>("sceNpMatching2CreateJoinRoomA")(ctx, nullptr, opt, nullptr) != 0);
    CHECK(Fn<Request>("sceNpMatching2JoinRoomA")(ctx, nullptr, opt, nullptr) != 0);
    CHECK(Fn<Request>("sceNpMatching2SearchRoom")(ctx, nullptr, opt, nullptr) != 0);
    CHECK(Fn<Socket>("sceNetSocket")("tcp", 2, 1, 0) < 0);

    // cvPS4UdpSocket: DGRAM_P2P, SO_REUSEPORT, bound to 3658 with vport 12345.
    const int32_t sock = Fn<Socket>("sceNetSocket")("cvPS4UdpSocket", 2, 6, 0);
    CHECK(sock > 0);
    const int32_t one = 1;
    CHECK(Fn<SockOpt>("sceNetSetsockopt")(sock, 0xffff, 0x200, &one, 4) == 0);
    uint8_t buffer[0x800], from[16];
    uint32_t from_size = 16;
    CHECK(Fn<RecvFrom>("sceNetRecvfrom")(sock, buffer, 1, 0x82, from, &from_size) < 0); // not bound yet
    uint8_t short_address[8] = {};
    CHECK(Fn<Bind>("sceNetBind")(sock, short_address, sizeof(short_address)) < 0);
    uint8_t bind_address[16];
    Address(bind_address, 0, uint16_t(3658 >> 8 | (3658 & 0xff) << 8), kVport);
    CHECK(Fn<Bind>("sceNetBind")(sock, bind_address, 16) == 0);
    CHECK(online::peer_socket() != nullptr);
    // A second instance on this PC asks for the same port: the system gives it another one, and the first keeps its own.
    if (const std::shared_ptr<net::PeerSocket> first = online::peer_socket()) {
        net::PeerSocket::Options second_options;
        second_options.bind_ip = kLoopback;
        second_options.port = first->port();
        std::string error;
        const std::shared_ptr<net::PeerSocket> second = net::PeerSocket::open(second_options, &error);
        CHECK(second && second->port() != first->port() && online::peer_socket()->port() == first->port());
    }
    // The transport's control channel stays separate from game messages on the same reliable link.
    {
        net::PeerSocket::Options first_options, second_options;
        first_options.bind_ip = kLoopback;
        second_options.bind_ip = kLoopback;
        std::string error;
        const std::shared_ptr<net::PeerSocket> first = net::PeerSocket::open(first_options, &error);
        const std::shared_ptr<net::PeerSocket> second = net::PeerSocket::open(second_options, &error);
        CHECK(first && second && first->port() != second->port());
        if (first && second) {
            net::RoomKey key{};
            for (size_t i = 0; i < key.size(); ++i) key[i] = uint8_t(i + 1);
            first->set_room(key, 0x1111);
            second->set_room(key, 0x2222);
            first->set_peer(0x2222, {net::Endpoint{kLoopback, second->port()}});
            second->set_peer(0x1111, {net::Endpoint{kLoopback, first->port()}});
            const int a = first->connect(0x2222), b = second->connect(0x1111);
            for (int i = 0; i < 500 && (first->state(a) != net::LinkState::kConnected ||
                                        second->state(b) != net::LinkState::kConnected);
                 ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            CHECK(first->state(a) == net::LinkState::kConnected && second->state(b) == net::LinkState::kConnected);
            const uint8_t control[8] = {1, 2, 3, 4, 5, 6, 7, 8};
            const uint8_t game[6] = {9, 9, 9, 9, 9, 9};
            CHECK(first->send_control(a, control, sizeof(control)) && first->send(a, game, sizeof(game)));
            std::vector<uint8_t> got;
            for (int i = 0; i < 500 && !second->control_readable(b); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            CHECK(second->receive_control(b, got) && got.size() == sizeof(control) &&
                  std::memcmp(got.data(), control, sizeof(control)) == 0);
            for (int i = 0; i < 500 && !second->readable(b); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            CHECK(second->receive(b, got) && got.size() == sizeof(game) && std::memcmp(got.data(), game, sizeof(game)) == 0);
            first->close(a);
            second->close(b);
        }
    }
    std::vector<uint8_t> huge(0x10001);
    uint8_t nowhere[16];
    Address(nowhere, __builtin_bswap32(online::kPeerNet | 0x20), 0, kVport);
    CHECK(Fn<SendTo>("sceNetSendto")(sock, huge.data(), huge.size(), 0x80, nowhere, 16) < 0);

    // ---- The game hosts a casual match ----
    const std::vector<uint8_t> host_member(16, 0xa1);
    const uint32_t created = CreateRoomAsGame(ctx, opt, 1, 3, host_member);
    const Seen::Request* room = RequestById(created);
    CHECK(room && room->error == 0 && room->event == 0x7101 && room->me == 0x10 && room->slots == 2 &&
          room->public_slots == 2 && room->me_name == "Alpha" && room->me_account == g_settings.identity.account &&
          !room->me_group && room->count == 1);
    if (!room || room->error) return 1;
    const uint64_t room_id = room->room;

    // Online play is 30 FPS only: a game at 60 FPS is refused by the lobby; one with other DLC content never sees the room.
    {
        Player fast(url, base / "fast", "Fast60", kCompat60), dlc(url, base / "dlc", "DlcOn", kCompatDlc);
        net::Json search = net::Json::Object();
        search.set("world", 1);
        std::string code;
        fast.Call("room.search", search, &code);
        CHECK(code == "frame_rate");
        CHECK(fast.Join(room_id) == "frame_rate");
        net::Json found = dlc.Call("room.search", search);
        CHECK(found["total"].as_int() == 0 && found["incompatible"].as_int() >= 1);
        CHECK(dlc.Join(room_id) == "incompatible");
    }

    Player bravo(url, base / "bravo", "Bravo");
    net::Json search = net::Json::Object();
    search.set("world", 1);
    net::Json filters = net::Json::Array();
    net::Json casual = net::Json::Array();
    casual.push(int64_t(0x4d));
    casual.push(int64_t(1));
    casual.push(int64_t(1));
    filters.push(casual);
    search.set("filters", filters);
    net::Json found = bravo.Call("room.search", search);
    CHECK(found["total"].as_int() == 1 && found["rooms"].items().size() == 1 &&
          found["rooms"].items()[0]["id"].as_u64() == room_id);
    const std::vector<uint8_t> bravo_member = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    size_t before = g_seen.rooms.size();
    CHECK(bravo.Join(room_id, bravo_member) == "ok" && bravo.me == 0x20);
    CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
    const Seen::Room* joined = LastRoomEvent(0x8101);
    CHECK(joined && joined->name == "Bravo" && joined->account == bravo.id.account && joined->attr == bravo_member);
    {
        Player charlie(url, base / "charlie", "Charlie");
        CHECK(charlie.Join(room_id) == "full");
    }

    // Signaling: pending, then the member's own virtual address once its link is up; the round trip drives the delay.
    int32_t status = -1;
    uint32_t peer_ip = 0;
    uint16_t peer_port = 0;
    CHECK(Fn<Status>("sceNpMatching2SignalingGetConnectionStatus")(ctx, room_id, 0x20, &status, &peer_ip, &peer_port) == 0);
    CHECK(status == 1 && peer_ip == 0);
    CHECK(Fn<Status>("sceNpMatching2SignalingGetConnectionStatus")(ctx, room_id, 0x30, &status, &peer_ip, &peer_port) != 0);
    CHECK(bravo.Dial(g_settings.identity.account));
    CHECK(WaitActive(ctx, room_id, 0x20, &peer_ip, &peer_port));
    CHECK(__builtin_bswap32(peer_ip) == (online::kPeerNet | 0x20) && peer_ip != __builtin_bswap32(kLoopback));
    uint8_t info[16] = {};
    CHECK(Fn<Info>("sceNpMatching2SignalingGetConnectionInfoA")(ctx, room_id, 0x20, 1, info) == 0);
    CHECK(Rd<uint32_t>(info, 0) < 300000);
    CHECK(PumpUntil([&] { return bravo.socket->state(bravo.peer_link) == net::LinkState::kConnected; }));
    ExchangeDatagrams(sock, bravo, peer_ip, peer_port);

    // The guest updates its member data (character choice): the host's game hears 0x8107 with the new bytes.
    before = g_seen.rooms.size();
    const std::vector<uint8_t> chosen(16, 0x42);
    net::Json update = net::Json::Object();
    update.set("room", net::u64_text(room_id));
    update.set("member", int64_t(0x20));
    update.set("member_bin", Attr(0x59, chosen));
    std::string code;
    bravo.Call("room.set_member", update, &code);
    CHECK(code == "ok");
    CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8107, 0x20); }));
    CHECK(LastRoomEvent(0x8107) && LastRoomEvent(0x8107)->attr == chosen);

    SetClosed(ctx, opt, room_id, true);
    online::runtime_online_native_match_started(1);
    auto started = bravo.Event("match.started");
    CHECK(started && started->body["mode"].as_string() == "versus_casual" && started->body["match"].as_string().size() == 32);
    online::runtime_online_native_round_completed(1);
    SetClosed(ctx, opt, room_id, false);
    if (started) {
        auto ended = bravo.Event("match.ended");
        CHECK(ended && ended->body["state"].as_string() == "completed");
    }
    // A second session: the guest leaves normally after a completed round, which preserves it as completed.
    SetClosed(ctx, opt, room_id, true);
    online::runtime_online_native_match_started(1);
    auto second = bravo.Event("match.started");
    CHECK(second.has_value());
    online::runtime_online_native_round_completed(1);
    before = g_seen.rooms.size();
    bravo.Leave();
    CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8102, 0x20); }));
    auto ended = bravo.Event("match.ended");
    CHECK(ended && ended->body["state"].as_string() == "completed");
    CHECK(Fn<Status>("sceNpMatching2SignalingGetConnectionStatus")(ctx, room_id, 0x20, &status, &peer_ip, &peer_port) != 0);
    LeaveAsGame(ctx, opt, room_id);

    // ---- The game joins: Delta hosts a casual room; the game's search finds it (0xa8 elements) and joins ----
    Player delta(url, base / "delta", "Delta");
    net::Json create = net::Json::Object();
    create.set("world", 1);
    create.set("slots", 2);
    net::Json ints = net::Json::Array();
    ints.push(IntPair(0x4c, 5));
    ints.push(IntPair(0x4d, 1));
    create.set("ints", ints);
    create.set("bin_ext", Attr(0x55, Description(1, "Delta")));
    create.set("mode", "versus_casual");
    net::Json made = delta.Call("room.create", create, &code);
    CHECK(code == "ok");
    delta.room = made["room"];
    delta.me = int(made["me"].as_int());
    const uint64_t delta_room = made["room"]["id"].as_u64();
    const Seen::Request* searched = RequestById(SearchAsGame(ctx, opt, 1));
    CHECK(searched && searched->error == 0 && searched->event == 0x7106 && searched->count == 1 &&
          searched->room == delta_room && searched->slots == 2 && searched->mode == 1 && searched->tier == 5 &&
          searched->owner_name == "Delta" && searched->owner_account == delta.id.account && searched->ext55.size() == 0x38);
    uint8_t external_request[0x20] = {};
    Wr<const uint64_t*>(external_request, 0, &delta_room);
    Wr<uint64_t>(external_request, 8, 1);
    uint32_t external = 0;
    CHECK(Fn<Request>("sceNpMatching2GetRoomDataExternalList")(ctx, external_request, opt, &external) == 0);
    CHECK(PumpUntil([&] { return RequestById(external); }));
    CHECK(RequestById(external) && RequestById(external)->event == 0x7005 && RequestById(external)->count == 1);
    const Seen::Request* joined_room = RequestById(JoinAsGame(ctx, opt, delta_room, host_member));
    CHECK(joined_room && joined_room->error == 0 && joined_room->event == 0x7102 && joined_room->me == 0x20 &&
          joined_room->names == std::vector<std::string>({"Delta", "Alpha"}) && !online::menu_snapshot().owner);
    CHECK(delta.Dial(g_settings.identity.account));
    CHECK(WaitActive(ctx, delta_room, 0x10, &peer_ip, &peer_port));
    CHECK(__builtin_bswap32(peer_ip) == (online::kPeerNet | 0x10));
    CHECK(PumpUntil([&] { return delta.socket->state(delta.peer_link) == net::LinkState::kConnected; }));
    ExchangeDatagrams(sock, delta, peer_ip, peer_port);
    // The host closes the room for play: the client's game hears the internal update with the closed flag.
    net::Json internal = net::Json::Object();
    internal.set("room", net::u64_text(delta_room));
    internal.set("flag_mask", int64_t(kClosed));
    internal.set("flag_value", int64_t(kClosed));
    before = g_seen.rooms.size();
    delta.Call("room.set_internal", internal, &code);
    CHECK(code == "ok");
    CHECK(PumpUntil([&] {
        for (size_t i = before; i < g_seen.rooms.size(); ++i)
            if (g_seen.rooms[i].event == 0x1106 && (g_seen.rooms[i].flags & kClosed)) return true;
        return false;
    }));
    // The host leaves mid-match. Catherine's rooms have no owner auto-grant, so the client's game hears the room end
    // (0x1104), never an owner change or the owner's member leave: its member copy (0x150260) reads slots from the first,
    // and the owner's is slot 0 (session 005: guest 0x15090D).
    before = g_seen.rooms.size();
    delta.Leave();
    CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x1104, 0); }));
    CHECK(!SawRoomEvent(before, 0x8102, 0x10) && !SawRoomEvent(before, 0x1105, 0x20));
    online::pump();
    CHECK(online::menu_snapshot().in_room == false);
    {
        const Seen::Request* after = RequestById(CreateRoomAsGame(ctx, opt, 2, 3, host_member));
        CHECK(after && after->error == 0 && after->room != delta_room && online::menu_snapshot().owner);
        if (after) LeaveAsGame(ctx, opt, after->room);
    }

    // ---- Ranked Match: the same temporary rooms the game makes, its filters, and a room already held ----
    {
        std::string code;
        Player rank(url, base / "ranked", "RankPeer");

        // The game's own Ranked room carries tier 0 and mode 0; the exact predicates of the latest logs find it.
        const Seen::Request* hosted = RequestById(CreateRoomAsGame(ctx, opt, 0, 0, host_member));
        CHECK(hosted && hosted->error == 0 && hosted->me == 0x10 && online::menu_snapshot().mode == 0 &&
              online::menu_snapshot().ranked_matchmaking);
        const uint64_t ranked_room = hosted ? hosted->room : 0;
        NativeWaiting();
        CHECK(online::menu_snapshot().native_waiting && online::menu_snapshot().invite_mode == 0);
        CHECK(menu::InviteShortcut(online::menu_snapshot()));
        const Seen::Request* peer_sees = RequestById(SearchRankedAsGame(ctx, opt, 1));
        CHECK(peer_sees && peer_sees->error == 0 && peer_sees->count == 1 && peer_sees->room == ranked_room &&
              peer_sees->tier == 0 && peer_sees->mode == 0 && peer_sees->owner_name == "Alpha");
        // The other Ranked client joins the game's room; both links come up and the game becomes the match's host.
        size_t before = g_seen.rooms.size();
        CHECK(rank.Join(ranked_room) == "ok" && rank.me == 0x20);
        CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
        CHECK(rank.Dial(g_settings.identity.account));
        CHECK(WaitActive(ctx, ranked_room, 0x20, &peer_ip, &peer_port));
        CHECK(PumpUntil([&] { return online::p2p_member_connected(0x20); }));
        SetClosed(ctx, opt, ranked_room, true);
        online::runtime_online_native_match_started(0);
        auto ranked_start = rank.Event("match.started");
        CHECK(ranked_start && ranked_start->body["mode"].as_string() == "versus_ranked");
        const int64_t ranked_points = 4;
        online::runtime_online_native_ranked_completed(1, ranked_points);
        // The score is held until the lobby acknowledges the match, which can be after the peer hears of it.
        const auto recorded = std::make_shared<std::atomic<int>>(0);
        online::match_result_recorded(610, ranked_points, [recorded](std::string reply, net::Json) {
            recorded->store(reply == "ok" ? 1 : -1);
        });
        CHECK(PumpUntil([&] { return recorded->load() != 0; }) && recorded->load() == 1);
        CheckNativeRankings(12345, ranked_points);
        before = g_seen.rooms.size();
        rank.Leave();
        CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8102, 0x20); }));
        LeaveAsGame(ctx, opt, ranked_room);
        online::pump();
        CHECK(!online::menu_snapshot().in_room);

        // The game finds the other Ranked client's room, exactly as the native create / leave / search cycle does.
        const uint64_t peer_rank = PeerRoom(rank, 0, 0, "RankPeer");
        const Seen::Request* found_peer = RequestById(SearchRankedAsGame(ctx, opt, 1));
        CHECK(found_peer && found_peer->error == 0 && found_peer->count == 1 && found_peer->room == peer_rank &&
              found_peer->tier == 0 && found_peer->mode == 0 && found_peer->owner_name == "RankPeer");
        const Seen::Request* game_joined = RequestById(JoinAsGame(ctx, opt, peer_rank, host_member));
        CHECK(game_joined && game_joined->error == 0 && game_joined->me == 0x20 &&
              online::menu_snapshot().mode == 0 && online::menu_snapshot().ranked_matchmaking);
        LeaveAsGame(ctx, opt, peer_rank);
        rank.Leave();
        online::pump();
        // A casual room's 0x4c sentinel is left out; widening the tier bound to 2 finds the tier-2 room.
        Player casual_peer(url, base / "ranked-casual", "CasualPeer");
        const uint64_t casual_room = PeerRoom(casual_peer, 0xf0a00100, 1, "CasualPeer");
        Player tier2_peer(url, base / "ranked-tier2", "Tier2Peer");
        const uint64_t tier2 = PeerRoom(tier2_peer, 2, 0, "Tier2Peer");
        const Seen::Request* narrow = RequestById(SearchRankedAsGame(ctx, opt, 1));
        CHECK(narrow && narrow->error == 0 && narrow->count == 0);
        const Seen::Request* wide = RequestById(SearchRankedAsGame(ctx, opt, 2));
        CHECK(wide && wide->error == 0 && wide->count == 1 && wide->room == tier2 && wide->tier == 2);
        CHECK(casual_room && casual_room != tier2);
        casual_peer.Leave();
        tier2_peer.Leave();
        online::pump();

        // Repeated create / leave / search cycles of Ranked Matchmaking keep working without restarting.
        for (int cycle = 0; cycle < 3; ++cycle) {
            const Seen::Request* made = RequestById(CreateRoomAsGame(ctx, opt, 0, 0, host_member));
            CHECK(made && made->error == 0 && made->me == 0x10);
            if (made) LeaveAsGame(ctx, opt, made->room);
            const Seen::Request* searched = RequestById(SearchRankedAsGame(ctx, opt, 1));
            CHECK(searched && searched->error == 0);
            online::pump();
            CHECK(!online::menu_snapshot().in_room);
        }
        CHECK(g_native_faults == 0);
    }

    // ---- A room left behind: another mode's room.create must release the old seat, never in_room ----
    {
        std::string code;
        Player guest(url, base / "left-behind", "LeftBehind");
        const Seen::Request* old = RequestById(CreateRoomAsGame(ctx, opt, 1, 0, host_member));
        CHECK(old && old->error == 0 && online::menu_snapshot().mode == 1);
        const uint64_t old_room = old ? old->room : 0;
        CHECK(guest.Join(old_room) == "ok");
        size_t before = g_seen.rooms.size();
        guest.Leave();
        CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8102, 0x20); }));
        CHECK(online::menu_snapshot().in_room && online::menu_snapshot().owner); // the host is alone in the old room
        // A search while still in the room changes nothing.
        const Seen::Request* searched_in_room = RequestById(SearchAsGame(ctx, opt, 1));
        CHECK(searched_in_room && searched_in_room->error == 0 && online::menu_snapshot().in_room &&
              online::menu_snapshot().mode == 1);
        // The game's next Ranked room.create arrives without LeaveRoom: the old seat is released first.
        const Seen::Request* next = RequestById(CreateRoomAsGame(ctx, opt, 0, 0, host_member));
        CHECK(next && next->error == 0 && next->me == 0x10 && next->room != old_room &&
              online::menu_snapshot().mode == 0 && online::menu_snapshot().ranked_matchmaking);
        // The old room is gone from the lobby; a late LeaveRoom for it is answered without touching the new room.
        CHECK(guest.Join(old_room) == "not_found");
        const uint64_t new_room = next ? next->room : 0;
        LeaveAsGame(ctx, opt, old_room);
        online::pump();
        CHECK(online::menu_snapshot().in_room && new_room && online::menu_snapshot().mode == 0);
        LeaveAsGame(ctx, opt, new_room);
        online::pump();
        CHECK(!online::menu_snapshot().in_room);
        // Mode 2 is Friend Match: the host alone on the native room screen offers Invite Friend.
        const Seen::Request* friend_room = RequestById(CreateRoomAsGame(ctx, opt, 2, 0, host_member));
        CHECK(friend_room && friend_room->error == 0 && online::menu_snapshot().mode == 2);
        const uint64_t friend_id = friend_room ? friend_room->room : 0;
        NativeSelection(7, 3, false);
        CHECK(online::menu_snapshot().invite_mode < 0 && !online::menu_snapshot().room_screen);
        NativeSelection(9, 3, false);
        CHECK(online::menu_snapshot().invite_mode == 2 && online::menu_snapshot().room_screen);
        CHECK(menu::InviteShortcut(online::menu_snapshot()) &&
              menu::RoomPrompt(online::menu_snapshot()) == "Invite Friend");
        const std::string friend_account = net::u64_text(guest.id.account);
        CHECK(!online::menu_invite(friend_account, "LeftBehind")); // not a friend
        NativeMenu(6);
        LeaveAsGame(ctx, opt, friend_id);
        CHECK(g_native_faults == 0);
    }

    // ---- Make / Search between friends, invitations from the room, timeouts ----
    {
        using FriendOpen = int32_t SYSV (*)(const uint8_t*);
        using FriendStatus = int32_t SYSV (*)();
        using FriendResult = int32_t SYSV (*)(uint8_t*);
        std::string error, code;
        net::LobbySession self;
        net::Json hello_reply;
        CHECK(self.open(url, net::hello_body(g_settings.identity, "Alpha", net::kOnlineGame, false), &hello_reply, &error));
        Player charlie(url, base / "charlie-friend", "Charlie");
        net::Json add = net::Json::Object();
        add.set("code", hello_reply["friend_code"].as_string());
        charlie.Call("friends.add", add, &code);
        CHECK(code == "ok");
        net::Json accept = net::Json::Object();
        accept.set("account", net::u64_text(charlie.id.account));
        self.call("friends.accept", accept, &code);
        CHECK(code == "ok");
        self.close();
        const std::string charlie_account = net::u64_text(charlie.id.account);

        // The game's Search: its Friend List dialog, the friend's room from GetUserInfoListA, the room's attributes,
        // then the game's own JoinRoomA. Returns the joined room (0 when it failed or was cancelled).
        const auto search_friend = [&](bool pick) -> uint64_t {
            uint8_t param[0xb0] = {};
            Wr<uint32_t>(param, 0x40, 1);
            CHECK(Fn<FriendOpen>("sceNpFriendListDialogOpenA")(param) == 0);
            if (pick) {
                if (Fn<FriendStatus>("sceNpFriendListDialogUpdateStatus")() != 3) {
                    CHECK(PumpUntil([&] {
                        for (const online::MenuFriend& f : online::menu_snapshot().friends)
                            if (f.account == charlie_account && f.joinable) return true;
                        return false;
                    }, 20000));
                    CHECK(online::menu_snapshot().choosing_room);
                    online::menu_choose_room(charlie_account, "Charlie");
                }
            } else {
                online::menu_choose_room("", "");
            }
            CHECK(Fn<FriendStatus>("sceNpFriendListDialogUpdateStatus")() == 3);
            uint8_t result[0x58] = {};
            CHECK(Fn<FriendResult>("sceNpFriendListDialogGetResultA")(result) == 0);
            if (!pick) {
                CHECK(Rd<int32_t>(result, 4) == 1);
                return 0;
            }
            CHECK(Rd<int32_t>(result, 4) == 0 && Rd<uint64_t>(result, 0x20) == charlie.id.account &&
                  IdAt(result + 8) == "Charlie");
            uint64_t account = Rd<uint64_t>(result, 0x20);
            uint8_t users[0x28] = {};
            Wr<uint16_t>(users, 0, 1);
            Wr<uint64_t*>(users, 8, &account);
            Wr<uint64_t>(users, 0x10, 1);
            uint32_t info = 0;
            CHECK(Fn<Request>("sceNpMatching2GetUserInfoListA")(ctx, users, opt, &info) == 0);
            CHECK(PumpUntil([&] { return RequestById(info); }));
            const Seen::Request* friend_info = RequestById(info);
            CHECK(friend_info && friend_info->error == 0 && friend_info->event == 0x7008 && friend_info->count == 1);
            if (!friend_info || !friend_info->room) return 0;
            const uint64_t room = friend_info->room;
            uint16_t attrs[3] = {0x55, 0x4c, 0x4d};
            uint8_t external_request[0x20] = {};
            Wr<const uint64_t*>(external_request, 0, &room);
            Wr<uint64_t>(external_request, 8, 1);
            Wr<uint16_t*>(external_request, 0x10, attrs);
            Wr<uint64_t>(external_request, 0x18, 3);
            uint32_t external_id = 0;
            CHECK(Fn<Request>("sceNpMatching2GetRoomDataExternalList")(ctx, external_request, opt, &external_id) == 0);
            CHECK(PumpUntil([&] { return RequestById(external_id); }));
            const Seen::Request* data = RequestById(external_id);
            CHECK(data && data->count == 1 && data->room == room && data->mode == 2);
            const Seen::Request* joined = RequestById(JoinAsGame(ctx, opt, room, host_member));
            CHECK(joined && joined->error == 0 && joined->me == 0x20);
            return joined && !joined->error ? room : 0;
        };

        // Session 002 again: B (Charlie) makes a public mode-2 room and waits; A's Search finds it and joins it.
        net::Json make = net::Json::Object();
        make.set("world", 1);
        make.set("slots", 2);
        net::Json make_ints = net::Json::Array();
        make_ints.push(IntPair(0x4c, 3));
        make_ints.push(IntPair(0x4d, 2));
        make.set("ints", make_ints);
        make.set("bin_ext", Attr(0x55, Description(2, "Charlie")));
        make.set("mode", "versus_casual");
        net::Json made = charlie.Call("room.create", make, &code);
        CHECK(code == "ok");
        charlie.room = made["room"];
        const uint64_t b_room = made["room"]["id"].as_u64();
        CHECK(search_friend(false) == 0); // Back in the friend list: no request, no room
        const uint64_t joined_b = search_friend(true);
        CHECK(joined_b == b_room);
        auto b_saw = charlie.Event("room.member_joined");
        CHECK(b_saw && b_saw->body["member"]["name"].as_string() == "Alpha");
        LeaveAsGame(ctx, opt, b_room);
        charlie.Leave();

        // Invite before matchmaking: the native Online menu has Casual highlighted; the friend is chosen, then the
        // first native Casual room carries the invitation. No extra room and no native state is written.
        NativeMenu(5);
        CHECK(online::menu_snapshot().native_menu && online::menu_snapshot().invite_mode == 1);
        CHECK(online::menu_invite(charlie_account, "Charlie"));
        CHECK(!charlie.Event("invite.received", 1).has_value()); // nothing is sent before the mode starts
        const Seen::Request* hosted = RequestById(CreateRoomAsGame(ctx, opt, 1, 0, host_member));
        CHECK(hosted && hosted->error == 0 && hosted->me == 0x10);
        const uint64_t a_room = hosted ? hosted->room : 0;
        // Pre-match Stage Select with no opponent: an expired native hook must read as available, not unknown.
        g_native_activity = "unknown";
        CHECK(online::menu_snapshot().can_receive_invitation);
        g_native_activity = "online_menu";
        auto received = charlie.Event("invite.received");
        CHECK(received && received->body["room"].as_u64() == a_room &&
              received->body["mode"].as_string() == "versus_casual");
        CHECK(PumpUntil([] { return online::menu_snapshot().sent == online::SentState::kInvited; }));
        CHECK(!online::menu_invite(charlie_account, "Charlie")); // one invitation at a time
        // The native matchmaking cycle replaces its temporary room; the intent follows to the next one.
        LeaveAsGame(ctx, opt, a_room);
        const Seen::Request* next = RequestById(CreateRoomAsGame(ctx, opt, 1, 0, host_member));
        CHECK(next && next->error == 0 && next->room != a_room);
        const uint64_t join_room = next ? next->room : 0;
        auto destination = charlie.Event("invite.destination");
        CHECK(destination && destination->body["room"].as_u64() == join_room &&
              destination->body["mode"].as_string() == "versus_casual");
        {
            Player stranger(url, base / "stranger", "Stranger");
            CHECK(stranger.Join(join_room) == "full");
        }
        net::Json yes = net::Json::Object();
        yes.set("invitation", received ? received->body["invitation"].as_string() : std::string());
        yes.set("accept", true);
        charlie.Call("invite.answer", yes, &code);
        CHECK(code == "ok");
        size_t before = g_seen.rooms.size();
        CHECK(charlie.Join(join_room) == "ok");
        CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
        CHECK(online::menu_snapshot().sent == online::SentState::kNone && online::menu_snapshot().members == 2);
        charlie.Leave();
        // A room waiting for player 2 is no pending request: nothing times out.
        CHECK(PumpUntil([] { return online::menu_snapshot().members == 1; }));
        online::expire_requests_at(net::now_ms() + 600000);
        online::pump();
        CHECK(online::menu_snapshot().in_room && online::menu_snapshot().owner);
        LeaveAsGame(ctx, opt, join_room);

        // Ranked pre-start invitation uses the same logical intent and keeps the Ranked mode.
        NativeMenu(4);
        CHECK(online::menu_snapshot().invite_mode == 0);
        CHECK(online::menu_invite(charlie_account, "Charlie"));
        const Seen::Request* ranked_invite = RequestById(CreateRoomAsGame(ctx, opt, 0, 0, host_member));
        CHECK(ranked_invite && ranked_invite->error == 0);
        auto ranked_received = charlie.Event("invite.received");
        CHECK(ranked_received && ranked_received->body["mode"].as_string() == "versus_ranked");
        net::Json no = net::Json::Object();
        no.set("invitation", ranked_received ? ranked_received->body["invitation"].as_string() : std::string());
        no.set("accept", false);
        charlie.Call("invite.answer", no, &code);
        CHECK(code == "ok");
        LeaveAsGame(ctx, opt, ranked_invite ? ranked_invite->room : 0);

        // The highlighted native mode decides the invitation: a Ranked room still held must not label a Casual pick.
        const Seen::Request* held_ranked = RequestById(CreateRoomAsGame(ctx, opt, 0, 0, host_member));
        CHECK(held_ranked && held_ranked->error == 0 && online::menu_snapshot().mode == 0);
        NativeMenu(5);
        CHECK(online::menu_snapshot().invite_mode == 1);
        CHECK(online::menu_invite(charlie_account, "Charlie"));
        const Seen::Request* switched = RequestById(CreateRoomAsGame(ctx, opt, 1, 0, host_member));
        CHECK(switched && switched->error == 0 && (!held_ranked || switched->room != held_ranked->room));
        auto switched_invite = charlie.Event("invite.received");
        CHECK(switched_invite && switched_invite->body["mode"].as_string() == "versus_casual");
        net::Json changed = net::Json::Object();
        changed.set("invitation", switched_invite ? switched_invite->body["invitation"].as_string() : std::string());
        changed.set("accept", false);
        charlie.Call("invite.answer", changed, &code);
        CHECK(code == "ok");
        LeaveAsGame(ctx, opt, switched ? switched->room : 0);

        // Friend Match keeps Make/Search and adds Invite Friend on the host's room screen.
        NativeMenu(6);
        CHECK(online::menu_snapshot().invite_mode < 0 && !online::menu_invite(charlie_account, "Charlie"));
        CHECK(PumpUntil([&] {
            for (const online::MenuFriend& f : online::menu_snapshot().friends)
                if (f.account == charlie_account) return f.available;
            return false;
        }));
        const Seen::Request* friend_room = RequestById(CreateRoomAsGame(ctx, opt, 2, 0, host_member));
        CHECK(friend_room && friend_room->error == 0 && online::menu_snapshot().mode == 2);
        const uint64_t friend_id = friend_room ? friend_room->room : 0;
        for (const int state : {4, 6, 7, 8, 10, 11, 15}) {
            NativeSelection(state, 3, false);
            const auto loading = online::menu_snapshot();
            CHECK(loading.in_room && loading.owner && loading.invite_mode < 0 && !loading.room_screen);
            CHECK(menu::RoomPrompt(loading).empty() && !online::menu_invite(charlie_account, "Charlie"));
        }
        NativeSelection(9, 3, false);
        CHECK(PumpUntil([&] { return online::menu_snapshot().invite_mode == 2; }));
        CHECK(online::menu_snapshot().room_screen && menu::InviteShortcut(online::menu_snapshot()) &&
              menu::RoomPrompt(online::menu_snapshot()) == "Invite Friend");
        g_native_selection.Reset();
        g_native_activity = "unknown";
        CHECK(!menu::InviteShortcut(online::menu_snapshot()) && !online::menu_invite(charlie_account, "Charlie"));
        NativeSelection(9, 3, false);
        CHECK(online::menu_invite(charlie_account, "Charlie"));
        auto friend_invite = charlie.Event("invite.received");
        CHECK(friend_invite && friend_invite->body["room"].as_u64() == friend_id &&
              friend_invite->body["mode"].as_string() == "versus_private");
        {
            net::Json yes = net::Json::Object();
            yes.set("invitation", friend_invite ? friend_invite->body["invitation"].as_string() : std::string());
            yes.set("accept", true);
            const net::Json answer = charlie.Call("invite.answer", yes, &code);
            CHECK(code == "ok" && answer["room"].as_u64() == friend_id);
        }
        CHECK(PumpUntil([] { return online::menu_snapshot().sent == online::SentState::kConnecting; }));
        CHECK(menu::RoomPrompt(online::menu_snapshot()) == "Waiting for Charlie to finish setup");
        CHECK(!menu::InviteShortcut(online::menu_snapshot()));
        {
            const size_t before_join = g_seen.rooms.size();
            CHECK(charlie.Join(friend_id, {}, nullptr,
                               friend_invite ? friend_invite->body["invitation"].as_string().c_str() : nullptr) == "ok");
            CHECK(PumpUntil([&] { return SawRoomEvent(before_join, 0x8101, 0x20); }));
            const online::MenuSnapshot joined_snap = online::menu_snapshot();
            CHECK(joined_snap.members == 2 && !menu::InviteShortcut(joined_snap) &&
                  menu::RoomPrompt(joined_snap) == "Charlie is joining");
        }
        charlie.Leave();
        PumpUntil([] { return online::menu_snapshot().members == 1; });
        LeaveAsGame(ctx, opt, friend_id);
        g_native_activity = "online_menu";

        // Native puzzleSettingTask Character Select and Stage Select before any room or matchingTask exists:
        // Invite Friend is visible, sends a room-less invitation immediately, survives acceptance before Confirm,
        // retargets onto the native room after Confirm, and hides once the opponent connects.
        NativeSelection(10, 6, true); // Ranked Character Select
        {
            const online::MenuSnapshot s = online::menu_snapshot();
            CHECK(!s.in_room && s.invite_mode == 0 && s.matchmaking && s.can_receive_invitation);
            CHECK(menu::InviteShortcut(s) && menu::RoomPrompt(s) == "Invite Friend");
        }
        NativeSelection(11, 6, true); // Ranked Stage Select
        {
            const online::MenuSnapshot s = online::menu_snapshot();
            CHECK(!s.in_room && s.invite_mode == 0 && s.matchmaking && s.can_receive_invitation);
            CHECK(menu::InviteShortcut(s) && menu::RoomPrompt(s) == "Invite Friend");
        }
        CHECK(online::menu_invite(charlie_account, "Charlie"));
        auto prematch_received = charlie.Event("invite.received");
        CHECK(prematch_received && prematch_received->body["room"].as_u64() == 0 &&
              prematch_received->body["mode"].as_string() == "versus_ranked");
        CHECK(PumpUntil([] { return online::menu_snapshot().sent == online::SentState::kInvited; }));
        CHECK(menu::RoomPrompt(online::menu_snapshot()) == "Charlie invited");
        // Charlie accepts while Alpha is still browsing Stage Select (before Confirm).
        {
            net::Json yes = net::Json::Object();
            yes.set("invitation", prematch_received ? prematch_received->body["invitation"].as_string() : std::string());
            yes.set("accept", true);
            charlie.Call("invite.answer", yes, &code);
            CHECK(code == "ok");
        }
        CHECK(PumpUntil([] { return online::menu_snapshot().sent == online::SentState::kConnecting; }));
        CHECK(menu::RoomPrompt(online::menu_snapshot()) == "Waiting for Charlie to finish setup");
        CHECK(!menu::InviteShortcut(online::menu_snapshot()));
        // Returning to Character Select and back to Stage Select keeps the accepted pre-match invitation intact.
        NativeSelection(10, 6, true);
        NativeSelection(11, 6, true);
        CHECK(online::menu_snapshot().sent == online::SentState::kConnecting);
        CHECK(!menu::InviteShortcut(online::menu_snapshot()));
        // Alpha presses Confirm -> Waiting -> native room created -> retargeted -> Charlie joins -> shortcut hidden.
        NativeSelection(13, 6, true);
        const Seen::Request* confirmed_room = RequestById(CreateRoomAsGame(ctx, opt, 0, 0, host_member));
        CHECK(confirmed_room && confirmed_room->error == 0);
        const uint64_t prematch_room = confirmed_room ? confirmed_room->room : 0;
        auto prematch_dest = charlie.Event("invite.destination");
        CHECK(prematch_dest && prematch_dest->body["room"].as_u64() == prematch_room);
        const std::string prematch_invitation =
            prematch_received ? prematch_received->body["invitation"].as_string() : std::string();
        {
            const size_t before_join = g_seen.rooms.size();
            CHECK(charlie.Join(prematch_room, {}, nullptr, prematch_invitation.c_str()) == "ok");
            CHECK(PumpUntil([&] { return SawRoomEvent(before_join, 0x8101, 0x20); }));
            const online::MenuSnapshot joined_snap = online::menu_snapshot();
            CHECK(!menu::InviteShortcut(joined_snap) && joined_snap.members == 2 &&
                  joined_snap.sent == online::SentState::kNone);
        }
        charlie.Leave();
        LeaveAsGame(ctx, opt, prematch_room);

        // Cancelling Casual Stage Select back to the Online menu cancels an uncommitted room-less invitation.
        NativeSelection(11, 7, true);
        CHECK(menu::InviteShortcut(online::menu_snapshot()) && online::menu_snapshot().invite_mode == 1);
        CHECK(online::menu_invite(charlie_account, "Charlie"));
        auto casual_prematch = charlie.Event("invite.received");
        CHECK(casual_prematch && casual_prematch->body["room"].as_u64() == 0 &&
              casual_prematch->body["mode"].as_string() == "versus_casual");
        CHECK(PumpUntil([] { return online::menu_snapshot().sent == online::SentState::kInvited; }));
        NativeSelection(15, 7, true);
        NativeMenu(4);
        CHECK(PumpUntil([] { return online::menu_snapshot().sent == online::SentState::kNone; }));
        CHECK(charlie.Event("invite.cancelled").has_value());
        NativeSelection(11, 7, true);
        CHECK(menu::InviteShortcut(online::menu_snapshot()) && online::menu_snapshot().invite_mode == 1);

        // Local Colosseum and Friend Match selection screens never expose Invite Friend.
        NativeSelection(11, 4, false);
        CHECK(!menu::InviteShortcut(online::menu_snapshot()) && online::menu_snapshot().invite_mode < 0);
        NativeSelection(11, 5, false);
        CHECK(!menu::InviteShortcut(online::menu_snapshot()) && online::menu_snapshot().invite_mode < 0);
        NativeMenu(4);

        // Charlie invites the game from its room: Accept, then the game's Search goes straight to that room.
        made = charlie.Call("room.create", make, &code);
        CHECK(code == "ok");
        charlie.room = made["room"];
        const uint64_t c_room = made["room"]["id"].as_u64();
        net::Json send = net::Json::Object();
        send.set("room", net::u64_text(c_room));
        net::Json to = net::Json::Array();
        to.push(net::u64_text(g_settings.identity.account));
        send.set("to", to);
        charlie.Call("invite.send", send, &code);
        CHECK(code == "ok");
        CHECK(PumpUntil([] { return !online::menu_snapshot().incoming.empty(); }));
        CHECK(online::menu_snapshot().incoming[0].name == "Charlie");
        online::menu_answer(online::menu_snapshot().incoming[0].invitation, true);
        CHECK(PumpUntil([] { return !online::menu_snapshot().joining_name.empty(); }));
        CHECK(search_friend(true) == c_room);
        CHECK(online::menu_snapshot().joining_name.empty());
        LeaveAsGame(ctx, opt, c_room);
        // A declined invitation tells the sender.
        charlie.Call("invite.send", send, &code);
        CHECK(PumpUntil([] { return !online::menu_snapshot().incoming.empty(); }));
        online::menu_answer(online::menu_snapshot().incoming[0].invitation, false);
        auto answered = charlie.Next([](const net::LobbyMessage& m) {
            return m.kind == net::LobbyMessage::Kind::kEvent && m.event == "invite.answered" && !m.body["accept"].as_bool();
        });
        CHECK(answered.has_value());
        charlie.Leave();

        // Accepting from the main menu starts the invitee's own Casual matchmaking and joins the invited friend, not a
        // random compatible room; the invitation is consumed by the intended pair and never expires.
        g_native_activity = "main_menu";
        net::Json auto_make = net::Json::Object();
        auto_make.set("world", 1);
        auto_make.set("slots", 2);
        net::Json auto_ints = net::Json::Array();
        auto_ints.push(IntPair(0x4c, 0));
        auto_ints.push(IntPair(0x4d, 1));
        auto_make.set("ints", auto_ints);
        auto_make.set("bin_ext", Attr(0x55, Description(1, "Charlie")));
        auto_make.set("mode", "versus_casual");
        const net::Json auto_room = charlie.Call("room.create", auto_make, &code);
        CHECK(code == "ok");
        charlie.room = auto_room["room"];
        const uint64_t auto_id = auto_room["room"]["id"].as_u64();
        net::Json auto_send = net::Json::Object();
        auto_send.set("room", net::u64_text(auto_id));
        net::Json auto_to = net::Json::Array();
        auto_to.push(net::u64_text(g_settings.identity.account));
        auto_send.set("to", auto_to);
        auto_send.set("intent", true);
        auto_send.set("mode", "versus_casual");
        charlie.Call("invite.send", auto_send, &code);
        CHECK(code == "ok");
        CHECK(PumpUntil([] { return !online::menu_snapshot().incoming.empty(); }));
        CHECK(online::menu_snapshot().can_receive_invitation && online::menu_snapshot().incoming[0].mode == 1);
        online::menu_answer(online::menu_snapshot().incoming[0].invitation, true);
        CHECK(PumpUntil([] { return online::menu_snapshot().joining_name == "Charlie"; }));
        CHECK(online::menu_snapshot().joining && !online::menu_snapshot().can_receive_invitation);
        CHECK(online::menu_snapshot().invite_mode < 0 && !menu::InviteShortcut(online::menu_snapshot()));
        CHECK(!online::menu_invite(charlie_account, "Charlie"));
        {
            bool busy = false;
            for (int attempt = 0; attempt < 50 && !busy; ++attempt) {
                const net::Json list = charlie.Call("friends.list", net::Json::Object(), &code);
                for (const net::Json& f : list["friends"].items())
                    if (f["account"].as_string() == net::u64_text(g_settings.identity.account))
                        busy = !f["available"].as_bool() && f["activity"].as_string() == "preparing";
                if (!busy) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            CHECK(busy); // presence tells other friends the accepted invitation is busy, not available
        }
        NativeSelection(10, 7, true); // invited Casual Character Select
        CHECK(online::menu_snapshot().joining && !menu::InviteShortcut(online::menu_snapshot()));
        NativeSelection(11, 7, true); // invited Casual Stage Select
        CHECK(online::menu_snapshot().joining && !menu::InviteShortcut(online::menu_snapshot()));
        CHECK(online::runtime_online_native_join_mode() == 1);
        online::runtime_online_native_join_begin(1);
        CHECK(online::menu_snapshot().joining && !menu::InviteShortcut(online::menu_snapshot()));
        {
            Player stranger(url, base / "invited-stranger", "Stranger");
            CHECK(stranger.Join(auto_id) == "full"); // the reserved seat is never an unrelated opponent
        }
        const uint64_t join_started_ms = net::now_ms();
        const size_t join_ops = g_seen.requests.size();
        const Seen::Request* joined_auto = RequestById(CreateRoomAsGame(ctx, opt, 1, 0, host_member));
        CHECK(joined_auto && joined_auto->error == 0 && joined_auto->event == 0x7101 &&
              joined_auto->room == auto_id && joined_auto->me == 0x20);
        CHECK(!menu::InviteShortcut(online::menu_snapshot()));
        CHECK(PumpUntil([] { return online::menu_snapshot().joining_name.empty(); }));
        size_t creates = 0, leaves = 0, searches = 0, joins = 0;
        for (size_t i = join_ops; i < g_seen.requests.size(); ++i) {
            const uint16_t event = g_seen.requests[i].event;
            creates += event == 0x7101;
            joins += event == 0x7102;
            searches += event == 0x7106;
            leaves += event == 0x0103;
        }
        std::printf("HEADLESS invited Casual join: elapsed=%llu ms create=%zu leave=%zu search=%zu join=%zu\n",
                    (unsigned long long)(net::now_ms() - join_started_ms), creates, leaves, searches, joins);
        CHECK(online::menu_snapshot().in_room && online::menu_snapshot().members == 2);
        CHECK(!online::menu_snapshot().can_receive_invitation && !menu::InviteShortcut(online::menu_snapshot()));
        LeaveAsGame(ctx, opt, auto_id);
        charlie.Leave();
        CHECK(PumpUntil([] { return !online::menu_snapshot().in_room; }));
        CHECK(online::menu_snapshot().can_receive_invitation && menu::InviteShortcut(online::menu_snapshot()));

        // A Friend Match host invites the game from its room; after acceptance the guest's native CreateJoinRoomA
        // joins that room directly, with no temporary room and no public search.
        {
            const uint64_t friend_room = PeerRoom(charlie, 0, 2, "Charlie");
            net::Json send = net::Json::Object();
            send.set("room", net::u64_text(friend_room));
            send.set("to", [&] {
                net::Json to = net::Json::Array();
                to.push(net::u64_text(g_settings.identity.account));
                return to;
            }());
            send.set("intent", true);
            send.set("mode", "versus_private");
            charlie.Call("invite.send", send, &code);
            CHECK(code == "ok");
            CHECK(PumpUntil([] { return !online::menu_snapshot().incoming.empty(); }));
            CHECK(online::menu_snapshot().incoming[0].mode == 2);
            online::menu_answer(online::menu_snapshot().incoming[0].invitation, true);
            CHECK(PumpUntil([] { return online::menu_snapshot().joining_name == "Charlie"; }));
            CHECK(online::menu_snapshot().joining_mode == 2);
            CHECK(online::runtime_online_native_join_mode() == 2);
            online::runtime_online_native_join_begin(2);
            const uint64_t join_started_ms = net::now_ms();
            const size_t join_ops = g_seen.requests.size();
            const Seen::Request* friend_join = RequestById(CreateRoomAsGame(ctx, opt, 2, 0, host_member));
            CHECK(friend_join && friend_join->error == 0 && friend_join->event == 0x7101 &&
                  friend_join->room == friend_room && friend_join->me == 0x20);
            CHECK(PumpUntil([] { return online::menu_snapshot().joining_name.empty(); }));
            size_t creates = 0, leaves = 0, searches = 0, joins = 0;
            for (size_t i = join_ops; i < g_seen.requests.size(); ++i) {
                const uint16_t event = g_seen.requests[i].event;
                creates += event == 0x7101;
                joins += event == 0x7102;
                searches += event == 0x7106;
                leaves += event == 0x0103;
            }
            std::printf("HEADLESS invited Friend Match join: elapsed=%llu ms create=%zu leave=%zu search=%zu join=%zu\n",
                        (unsigned long long)(net::now_ms() - join_started_ms), creates, leaves, searches, joins);
            CHECK(online::menu_snapshot().in_room && online::menu_snapshot().mode == 2 &&
                  online::menu_snapshot().members == 2 && !menu::InviteShortcut(online::menu_snapshot()));
            NativeSelection(9, 3, false);
            CHECK(online::menu_snapshot().room_screen && !menu::InviteShortcut(online::menu_snapshot()));
            LeaveAsGame(ctx, opt, friend_room);
            charlie.Leave();
            PumpUntil([] { return !online::menu_snapshot().in_room; });
            NativeMenu(6);
        }

        // The invitee finishes setup before the inviter has a room: its native Make waits for the destination and then
        // joins it, still as the game's CreateJoinRoomA answer.
        {
            NativeWaiting();
            online::pump();
            {
                const std::string alpha_account = net::u64_text(g_settings.identity.account);
                bool available = false;
                for (int attempt = 0; attempt < 50 && !available; ++attempt) {
                    const net::Json list = charlie.Call("friends.list", net::Json::Object(), &code);
                    for (const net::Json& f : list["friends"].items())
                        if (f["account"].as_string() == alpha_account) available = f["available"].as_bool();
                    if (!available) std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                CHECK(available);
            }
            net::Json early_send = net::Json::Object();
            net::Json early_to = net::Json::Array();
            early_to.push(net::u64_text(g_settings.identity.account));
            early_send.set("to", early_to);
            early_send.set("intent", true);
            early_send.set("mode", "versus_ranked");
            const net::Json early = charlie.Call("invite.send", early_send, &code);
            CHECK(code == "ok");
            CHECK(PumpUntil([] { return !online::menu_snapshot().incoming.empty(); }));
            online::menu_answer(online::menu_snapshot().incoming[0].invitation, true);
            CHECK(PumpUntil([] { return online::menu_snapshot().joining_name == "Charlie"; }));
            CHECK(online::runtime_online_native_join_mode() == 0);
            online::runtime_online_native_join_begin(0);
            const uint64_t started_ms = net::now_ms();
            const uint32_t pending = CreateRoomAsGame(ctx, opt, 0, 0, host_member, false);
            CHECK(!RequestById(pending));
            net::Json early_make = net::Json::Object();
            early_make.set("world", 1);
            early_make.set("slots", 2);
            net::Json early_ints = net::Json::Array();
            early_ints.push(IntPair(0x4c, 0));
            early_ints.push(IntPair(0x4d, 0));
            early_make.set("ints", early_ints);
            early_make.set("mode", "versus_ranked");
            const net::Json early_room = charlie.Call("room.create", early_make, &code);
            CHECK(code == "ok");
            charlie.room = early_room["room"];
            const uint64_t early_id = early_room["room"]["id"].as_u64();
            net::Json early_retarget = net::Json::Object();
            early_retarget.set("invitation", early["invitation"].as_string());
            early_retarget.set("room", net::u64_text(early_id));
            charlie.Call("invite.retarget", early_retarget, &code);
            CHECK(code == "ok");
            CHECK(PumpUntil([&] { return RequestById(pending); }));
            const Seen::Request* early_join = RequestById(pending);
            CHECK(early_join && early_join->error == 0 && early_join->event == 0x7101 &&
                  early_join->room == early_id && early_join->me == 0x20);
            std::printf("HEADLESS invited join after the inviter's room: elapsed=%llu ms\n",
                        (unsigned long long)(net::now_ms() - started_ms));
            CHECK(PumpUntil([] { return online::menu_snapshot().joining_name.empty(); }));
            CHECK(online::menu_snapshot().in_room && online::menu_snapshot().members == 2);
            LeaveAsGame(ctx, opt, early_id);
            charlie.Leave();
            PumpUntil([] { return !online::menu_snapshot().in_room; });
            g_native_activity = "online_menu";
        }

        // The destination room may be replaced while the invitation is accepted; the shortcut stays hidden, and a
        // cancelled invitation restores it.
        NativeWaiting();
        online::pump();
        {
            const std::string alpha_account = net::u64_text(g_settings.identity.account);
            bool available = false;
            for (int attempt = 0; attempt < 50 && !available; ++attempt) {
                const net::Json list = charlie.Call("friends.list", net::Json::Object(), &code);
                for (const net::Json& f : list["friends"].items())
                    if (f["account"].as_string() == alpha_account) available = f["available"].as_bool();
                if (!available) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            CHECK(available);
        }
        net::Json late_send = net::Json::Object();
        net::Json late_to = net::Json::Array();
        late_to.push(net::u64_text(g_settings.identity.account));
        late_send.set("to", late_to);
        late_send.set("intent", true);
        late_send.set("mode", "versus_ranked");
        const net::Json late = charlie.Call("invite.send", late_send, &code);
        CHECK(code == "ok");
        CHECK(PumpUntil([] { return !online::menu_snapshot().incoming.empty(); }));
        online::menu_answer(online::menu_snapshot().incoming[0].invitation, true);
        CHECK(PumpUntil([] { return online::menu_snapshot().joining_name == "Charlie"; }));
        CHECK(online::menu_snapshot().joining && !menu::InviteShortcut(online::menu_snapshot()));
        net::Json replacement_make = net::Json::Object();
        replacement_make.set("world", 1);
        replacement_make.set("slots", 2);
        net::Json replacement_ints = net::Json::Array();
        replacement_ints.push(IntPair(0x4c, 0));
        replacement_ints.push(IntPair(0x4d, 0));
        replacement_make.set("ints", replacement_ints);
        replacement_make.set("bin_ext", Attr(0x55, Description(1, "Charlie")));
        replacement_make.set("mode", "versus_ranked");
        const net::Json replacement_room = charlie.Call("room.create", replacement_make, &code);
        CHECK(code == "ok");
        charlie.room = replacement_room["room"];
        const uint64_t replacement = replacement_room["room"]["id"].as_u64();
        net::Json retarget = net::Json::Object();
        retarget.set("invitation", late["invitation"].as_string());
        retarget.set("room", net::u64_text(replacement));
        charlie.Call("invite.retarget", retarget, &code);
        CHECK(code == "ok");
        online::pump();
        CHECK(online::menu_snapshot().joining && !menu::InviteShortcut(online::menu_snapshot()));
        net::Json cancel = net::Json::Object();
        cancel.set("invitation", late["invitation"].as_string());
        charlie.Call("invite.cancel", cancel, &code);
        CHECK(code == "ok");
        CHECK(PumpUntil([] { return online::menu_snapshot().joining_name.empty(); }));
        CHECK(online::menu_snapshot().can_receive_invitation && menu::InviteShortcut(online::menu_snapshot()));
        charlie.Leave();
        // Safe browsing menus may receive invitations; gameplay, loading, saving and results may not.
        for (const char* safe : {"main_menu", "mode_select", "online_menu", "options", "ranking", "waiting", "safe_menu"}) {
            g_native_activity = safe;
            CHECK(online::menu_snapshot().can_receive_invitation);
        }
        for (const char* blocked : {"loading", "preparing", "saving", "results", "story", "babel", "colosseum",
                                    "versus_ranked", "versus_casual", "versus_private"}) {
            g_native_activity = blocked;
            CHECK(!online::menu_snapshot().can_receive_invitation);
        }
        g_native_activity = "online_menu";

        // A request the service never answers in 60 s ends with Matching2's timeout; its late answer is dropped, and
        // the next request works.
        uint8_t worlds_again[8] = {1};
        uint32_t slow = 0;
        CHECK(Fn<Request>("sceNpMatching2GetWorldInfoList")(ctx, worlds_again, opt, &slow) == 0);
        online::expire_requests_at(net::now_ms() + 61000);
        CHECK(PumpUntil([&] { return RequestById(slow); }));
        CHECK(RequestById(slow) && RequestById(slow)->error == int32_t(0x80550c24));
        PumpUntil([] { return false; }, 500);
        int answers = 0;
        for (const Seen::Request& r : g_seen.requests) answers += r.id == slow;
        CHECK(answers == 1);
        CHECK(online::menu_snapshot().note == "Connection timed out");
        uint32_t retry = 0;
        CHECK(Fn<Request>("sceNpMatching2GetWorldInfoList")(ctx, worlds_again, opt, &retry) == 0);
        CHECK(PumpUntil([&] { return RequestById(retry); }));
        CHECK(RequestById(retry) && RequestById(retry)->error == 0);
    }

    // Friends' rooms are not offered (an empty list), and room messages are answered locally.
    uint8_t users[0x28] = {};
    uint32_t user_info = 0;
    CHECK(Fn<Request>("sceNpMatching2GetUserInfoListA")(ctx, users, opt, &user_info) == 0);
    CHECK(PumpUntil([&] { return RequestById(user_info); }));
    CHECK(RequestById(user_info) && RequestById(user_info)->event == 0x7008 && RequestById(user_info)->count == 0);

    // Shutdown in the game's order: close the socket, stop the context, leave for exit.
    CHECK(Fn<Close>("sceNetSocketClose")(sock) == 0);
    CHECK(online::peer_socket() == nullptr);
    CHECK(Fn<Close>("sceNetSocketClose")(sock) < 0);

    // ---- Session 003: a room made, left and made again on a new socket, then a full start ----
    {
        std::string code;
        const int32_t first = Fn<Socket>("sceNetSocket")("cvPS4UdpSocket", 2, 6, 0);
        uint8_t address[16];
        Address(address, 0, uint16_t(3658 >> 8 | (3658 & 0xff) << 8), kVport);
        CHECK(first > 0 && Fn<Bind>("sceNetBind")(first, address, 16) == 0);
        const Seen::Request* old_room = RequestById(CreateRoomAsGame(ctx, opt, 2, 3, host_member));
        CHECK(old_room && old_room->error == 0);
        if (old_room) LeaveAsGame(ctx, opt, old_room->room);
        CHECK(Fn<Close>("sceNetSocketClose")(first) == 0 && online::peer_socket() == nullptr);
        const int32_t second = Fn<Socket>("sceNetSocket")("cvPS4UdpSocket", 2, 6, 0);
        CHECK(second > first && Fn<Bind>("sceNetBind")(second, address, 16) == 0);
        const Seen::Request* made = RequestById(CreateRoomAsGame(ctx, opt, 2, 3, host_member));
        CHECK(made && made->error == 0 && made->me == 0x10 && (!old_room || made->room != old_room->room));
        const uint64_t room = made ? made->room : 0;
        // The host's own member data, then the guest joins with its own.
        uint8_t own[0x18] = {};
        const std::vector<uint8_t> host_choice(16, 0x11);
        Wr<uint16_t>(own, 0, 0x59);
        Wr<const uint8_t*>(own, 8, host_choice.data());
        Wr<uint64_t>(own, 0x10, host_choice.size());
        uint8_t set_request[0x28] = {};
        Wr<uint64_t>(set_request, 0, room);
        Wr<uint8_t*>(set_request, 0x18, own);
        Wr<uint64_t>(set_request, 0x20, 1);
        uint32_t set_id = 0;
        CHECK(Fn<Request>("sceNpMatching2SetRoomMemberDataInternal")(ctx, set_request, opt, &set_id) == 0);
        CHECK(PumpUntil([&] { return RequestById(set_id); }));
        Player guest(url, base / "session-003-guest", "Guest003");
        const std::vector<uint8_t> guest_join(16, 0x21);
        size_t before = g_seen.rooms.size();
        CHECK(guest.Join(room, guest_join) == "ok" && guest.me == 0x20);
        CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
        // The guest sees the host's member data as it was set before the join.
        bool host_seen = false;
        for (const net::Json& m : guest.room["members"].items()) {
            if (m["id"].as_int() != 0x10) continue;
            for (const net::Json& pair : m["bin"].items())
                host_seen = host_seen || (pair.items()[0].as_int() == 0x59 && pair.items()[1].as_string() == net::hex_encode(host_choice.data(), 16));
        }
        CHECK(host_seen);
        // The guest changes its choices twice before the host starts (the crashing order of session 003).
        for (uint8_t choice : {uint8_t(0x22), uint8_t(0x23)}) {
            net::Json update = net::Json::Object();
            update.set("room", net::u64_text(room));
            update.set("member", int64_t(0x20));
            update.set("member_bin", Attr(0x59, std::vector<uint8_t>(16, choice)));
            before = g_seen.rooms.size();
            guest.Call("room.set_member", update, &code);
            CHECK(code == "ok");
            CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8107, 0x20); }));
            CHECK(LastRoomEvent(0x8107) && LastRoomEvent(0x8107)->attr == std::vector<uint8_t>(16, choice));
        }
        CHECK(g_native_faults == 0);
        CHECK(guest.Dial(g_settings.identity.account));
        uint32_t ip = 0;
        uint16_t port = 0;
        CHECK(WaitActive(ctx, room, 0x20, &ip, &port));
        CHECK(PumpUntil([&] { return guest.socket->state(guest.peer_link) == net::LinkState::kConnected; }));
        SetClosed(ctx, opt, room, true);
        online::runtime_online_native_match_started(2);
        online::runtime_online_native_round_completed(1);
        CHECK(guest.Event("match.started").has_value());
        ExchangeDatagrams(second, guest, ip, port);
        // The guest's game closes its link before the lobby hears it leave (session 005's order): the runtime does
        // not dial it again, and the game's datagrams to it are lost quietly, as UDP loses them.
        guest.socket->close(guest.peer_link);
        CHECK(PumpUntil([&] { return !online::p2p_member_connected(0x20); }));
        const uint64_t dropped = online::p2p_totals().dropped;
        std::this_thread::sleep_for(std::chrono::milliseconds(2300));
        uint8_t to_guest[16];
        Address(to_guest, ip, port, kVport);
        const std::vector<uint8_t> late = Datagram(300);
        for (int i = 0; i < 5; ++i)
            CHECK(Fn<SendTo>("sceNetSendto")(second, late.data(), late.size(), 0x80, to_guest, 16) == int64_t(late.size()));
        CHECK(!online::p2p_member_connected(0x20) && online::p2p_totals().dropped == dropped);
        // The guest disappears: the host hears it leave and can make a room again.
        before = g_seen.rooms.size();
        guest.Leave();
        CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8102, 0x20); }));
        CHECK(Fn<Status>("sceNpMatching2SignalingGetConnectionStatus")(ctx, room, 0x20, nullptr, nullptr, nullptr) != 0);
        LeaveAsGame(ctx, opt, room);
        const Seen::Request* again = RequestById(CreateRoomAsGame(ctx, opt, 2, 3, host_member));
        CHECK(again && again->error == 0);
        Player back(url, base / "session-003-back", "Back003");
        CHECK(again && back.Join(again->room, guest_join) == "ok");
        if (again) LeaveAsGame(ctx, opt, again->room);
        CHECK(Fn<Close>("sceNetSocketClose")(second) == 0);
        CHECK(g_native_faults == 0);
    }
    // Preparation never starts a match. Completed rounds survive either kind of exit.
    {
        const int32_t vs_sock = Fn<Socket>("sceNetSocket")("cvPS4UdpSocket", 2, 6, 0);
        uint8_t vs_address[16];
        Address(vs_address, 0, uint16_t(3658 >> 8 | (3658 & 0xff) << 8), kVport);
        CHECK(Fn<Bind>("sceNetBind")(vs_sock, vs_address, 16) == 0);
        for (int pass = 0; pass < 3; ++pass) {
            const Seen::Request* made = RequestById(CreateRoomAsGame(ctx, opt, 2, 3, host_member));
            CHECK(made && made->error == 0);
            const uint64_t room = made ? made->room : 0;
            Player rival(url, base / ("versus-" + std::to_string(pass)), "Rival");
            size_t before = g_seen.rooms.size();
            CHECK(rival.Join(room, std::vector<uint8_t>(16, 1)) == "ok");
            CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
            CHECK(rival.Dial(g_settings.identity.account));
            CHECK(WaitActive(ctx, room, 0x20, nullptr, nullptr));
            if (pass == 0) {
                CHECK(!rival.Event("match.started", 1).has_value());
                SetClosed(ctx, opt, room, true);
                CHECK(!rival.Event("match.started", 1).has_value());
                online::runtime_online_native_match_started(2);
                const auto started = rival.Event("match.started");
                CHECK(started.has_value());
                online::match_result_recorded(505, 0, {});
                online::runtime_online_native_match_started(2);
                online::runtime_online_native_round_completed(0);
                SetClosed(ctx, opt, room, false);
                const auto ended = rival.Event("match.ended");
                CHECK(ended && ended->body["state"].as_string() == "completed" && ended->body["rounds"].as_int() == 2);
            } else if (pass == 1) {
                // A completed round followed by the guest's normal departure keeps the session completed.
                SetClosed(ctx, opt, room, true);
                online::runtime_online_native_match_started(2);
                const auto started = rival.Event("match.started");
                CHECK(started.has_value());
                online::runtime_online_native_round_completed(1);
                before = g_seen.rooms.size();
                rival.Leave();
                CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8102, 0x20); }));
                const auto ended = rival.Event("match.ended");
                CHECK(ended && ended->body["state"].as_string() == "completed");
            } else {
                SetClosed(ctx, opt, room, true);
                online::runtime_online_native_match_started(2);
                CHECK(rival.Event("match.started").has_value());
                online::runtime_online_native_round_completed(1);
                online::runtime_online_native_match_started(2);
                LeaveAsGame(ctx, opt, room);
                const auto ended = rival.Event("match.ended");
                CHECK(ended && ended->body["state"].as_string() == "abandoned" && ended->body["rounds"].as_int() == 1);
                CHECK(!online::menu_snapshot().in_room);
            }
            if (pass != 2) LeaveAsGame(ctx, opt, room);
            online::pump();
        }
        CHECK(Fn<Close>("sceNetSocketClose")(vs_sock) == 0);
    }

    // The native best-of-three ends the match complete the moment a side reaches two wins (2-0 and 2-1), and
    // Play Again starts a new generation in the same room.
    {
        const int32_t vs_sock = Fn<Socket>("sceNetSocket")("cvPS4UdpSocket", 2, 6, 0);
        uint8_t vs_address[16];
        Address(vs_address, 0, uint16_t(3658 >> 8 | (3658 & 0xff) << 8), kVport);
        CHECK(Fn<Bind>("sceNetBind")(vs_sock, vs_address, 16) == 0);
        for (int pass = 0; pass < 2; ++pass) {
            const Seen::Request* made = RequestById(CreateRoomAsGame(ctx, opt, 1, 0, host_member));
            CHECK(made && made->error == 0);
            const uint64_t room = made ? made->room : 0;
            Player rival(url, base / ("bes3-" + std::to_string(pass)), "Rival");
            size_t before = g_seen.rooms.size();
            CHECK(rival.Join(room, std::vector<uint8_t>(16, 1)) == "ok");
            CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
            CHECK(rival.Dial(g_settings.identity.account));
            CHECK(WaitActive(ctx, room, 0x20, nullptr, nullptr));
            SetClosed(ctx, opt, room, true);
            online::runtime_online_native_match_started(1);
            CHECK(rival.Event("match.started").has_value());
            online::runtime_online_native_round_completed(1);
            if (pass == 0) {
                online::runtime_online_native_round_completed(1);
            } else {
                online::runtime_online_native_round_completed(0);
                online::runtime_online_native_round_completed(1);
            }
            online::runtime_online_native_match_completed(1);
            const auto ended = rival.Event("match.ended");
            CHECK(ended && ended->body["state"].as_string() == "completed");
            CHECK(ended && ended->body["rounds"].as_int() >= 1);
            // A duplicate completion report changes nothing.
            online::runtime_online_native_match_completed(1);
            LeaveAsGame(ctx, opt, room);
            online::pump();
        }
        // Play Again: a new battle after a completed match opens a new generation in the same room.
        {
            const Seen::Request* made = RequestById(CreateRoomAsGame(ctx, opt, 1, 0, host_member));
            CHECK(made && made->error == 0);
            Player rival(url, base / "bes3-again", "Rival");
            size_t before = g_seen.rooms.size();
            CHECK(rival.Join(made->room, std::vector<uint8_t>(16, 1)) == "ok");
            CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
            CHECK(rival.Dial(g_settings.identity.account));
            CHECK(WaitActive(ctx, made->room, 0x20, nullptr, nullptr));
            SetClosed(ctx, opt, made->room, true);
            online::runtime_online_native_match_started(1);
            online::runtime_online_native_round_completed(1);
            online::runtime_online_native_round_completed(1);
            online::runtime_online_native_match_completed(1);
            CHECK(rival.Event("match.ended").has_value());
            online::runtime_online_native_play_again();
            online::runtime_online_native_match_started(1);
            CHECK(rival.Event("match.started").has_value()); // the second match.started
            LeaveAsGame(ctx, opt, made->room);
            online::pump();
        }
        CHECK(Fn<Close>("sceNetSocketClose")(vs_sock) == 0);
    }

    // The host keeps its P2P socket after a session. The next session's socket must take over the same transport (one
    // active owner per generation), and both directions must work there — the Casual-after-Ranked failure.
    {
        const int32_t kept = Fn<Socket>("sceNetSocket")("cvPS4UdpSocket", 2, 6, 0);
        uint8_t address[16];
        Address(address, 0, uint16_t(3658 >> 8 | (3658 & 0xff) << 8), kVport);
        CHECK(kept > 0 && Fn<Bind>("sceNetBind")(kept, address, 16) == 0);
        const Seen::Request* first = RequestById(CreateRoomAsGame(ctx, opt, 0, 0, host_member));
        CHECK(first && first->error == 0);
        Player gen(url, base / "generation", "GenPeer");
        size_t before = g_seen.rooms.size();
        CHECK(first && gen.Join(first->room, host_member) == "ok");
        CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
        CHECK(gen.Dial(g_settings.identity.account));
        CHECK(WaitActive(ctx, first->room, 0x20, nullptr, nullptr));
        CHECK(PumpUntil([&] { return gen.socket->state(gen.peer_link) == net::LinkState::kConnected; }));
        uint32_t gen_ip = 0;
        uint16_t gen_port = 0;
        CHECK(Fn<Status>("sceNpMatching2SignalingGetConnectionStatus")(ctx, first->room, 0x20, nullptr, &gen_ip, &gen_port) == 0);
        ExchangeDatagrams(kept, gen, gen_ip, gen_port);
        LeaveAsGame(ctx, opt, first->room);
        gen.Leave();
        online::pump();

        // No close of `kept`: the game creates the next socket and binds the same game port.
        const int32_t next = Fn<Socket>("sceNetSocket")("cvPS4UdpSocket", 2, 6, 0);
        CHECK(next > kept && Fn<Bind>("sceNetBind")(next, address, 16) == 0);
        const Seen::Request* casual = RequestById(CreateRoomAsGame(ctx, opt, 1, 0, host_member));
        CHECK(casual && casual->error == 0);
        before = g_seen.rooms.size();
        CHECK(casual && gen.Join(casual->room, host_member) == "ok");
        CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
        CHECK(gen.Dial(g_settings.identity.account));
        CHECK(WaitActive(ctx, casual->room, 0x20, nullptr, nullptr));
        CHECK(PumpUntil([&] { return gen.socket->state(gen.peer_link) == net::LinkState::kConnected; }));
        CHECK(Fn<Status>("sceNpMatching2SignalingGetConnectionStatus")(ctx, casual->room, 0x20, nullptr, &gen_ip, &gen_port) == 0);
        ExchangeDatagrams(next, gen, gen_ip, gen_port);
        CHECK(online::p2p_totals().sent > 0 && online::p2p_totals().received > 0);
        LeaveAsGame(ctx, opt, casual->room);
        online::pump();
        CHECK(Fn<Close>("sceNetSocketClose")(next) == 0);
        CHECK(Fn<Close>("sceNetSocketClose")(kept) == 0);
        gen.Leave();
        online::pump();
        CHECK(g_native_faults == 0);
    }

    const size_t contexts = g_seen.context.size();
    CHECK(Fn<Stop>("sceNpMatching2ContextStop")(ctx) == 0);
    CHECK(PumpUntil([&] { return g_seen.context.size() > contexts; }));
    CHECK(g_seen.context.back().first == 0x6f03);
    online::log_session_summary("test");
    online::leave_for_exit();

    // Only this run's own folder directly under the system temporary directory is ever removed.
    std::error_code ignored;
    const fs::path temp = fs::weakly_canonical(fs::temp_directory_path(), ignored);
    const fs::path own = fs::weakly_canonical(base, ignored);
    if (own.parent_path() == temp && own.filename().string().rfind("cfb-online-hle-", 0) == 0) fs::remove_all(own, ignored);
    std::printf("online HLE tests: %s (%d failures)\n", g_failures ? "FAILED" : "OK", g_failures);
    return g_failures ? 1 : 0;
}
