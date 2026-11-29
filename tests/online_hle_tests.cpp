// The game's side of online play without the game: this test calls the Matching2 ("A"), libSceNet DGRAM_P2P and
// NpScore entry points the way cvPS4Network and cvPS4UdpSocket do (request structs, callbacks pumped like
// sceNpCheckCallback, 1600-byte datagrams, a one-byte MSG_PEEK readiness test), while other players use the lobby
// protocol and their own peer sockets. Needs CFB_TEST_LOBBY=ws://127.0.0.1:<port>/ pointing at a running development
// lobby (server/online/local/server.js); every socket is bound to loopback.
#include <algorithm>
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
#include "net/result_sync.h"
#include "net/peer_socket.h"
#include "runtime_online.h"
#include "versus_watch.h"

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
constexpr char kCompatDlc[] = "cusa14836-1-00-60-dlc";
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

int ReadDirect(uint64_t address, void* out, size_t size, void*) {
    SIZE_T got = 0;
    return address && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(uintptr_t(address)), out,
                                        size, &got) && got == size;
}

int OrDirect(uint64_t address, const void* data, size_t size, void*) {
    if (!address || !data || size != 4) return 0;
    uint32_t bits;
    std::memcpy(&bits, data, sizeof(bits));
    *reinterpret_cast<uint32_t*>(uintptr_t(address)) |= bits;
    return 1;
}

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
    static net::LobbyLink::Options Options(const std::string& url, const net::Identity& id, const char* name,
                                           const char* compat) {
        net::LobbyLink::Options o;
        o.url = url;
        o.hello = [id, name = std::string(name), compat = std::string(compat)] {
            return net::hello_body(id, name, net::kOnlineGame, true, true, false, kUsa, compat, 0, "game");
        };
        return o;
    }
    Player(const std::string& url, const fs::path& dir, const char* name, const char* compat = kCompat60)
        : id(net::load_identity(dir)), link(Options(url, id, name, compat)) {
        link.start();
        Next([](const net::LobbyMessage& m) { return m.kind == net::LobbyMessage::Kind::kUp; });
    }
    ~Player() {
        socket.reset();
        link.stop();
    }
    std::optional<net::LobbyMessage> Next(const std::function<bool(const net::LobbyMessage&)>& match, int seconds = 10) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (std::chrono::steady_clock::now() < deadline) {
            online::pump();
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
    std::optional<net::LobbyMessage> Event(const char* name, int seconds = 10) {
        return Next([&](const net::LobbyMessage& m) { return m.kind == net::LobbyMessage::Kind::kEvent && m.event == name; },
                    seconds);
    }
    std::string Join(uint64_t room_id, const std::vector<uint8_t>& member_attr = {}, const char* code = nullptr) {
        net::Json body = net::Json::Object();
        body.set("room", net::u64_text(room_id));
        if (!member_attr.empty()) body.set("member_bin", Attr(0x59, member_attr));
        if (code) body.set("code", code);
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
        auto peer = Next([](const net::LobbyMessage& m) { return m.kind == net::LobbyMessage::Kind::kEvent && m.event == "peer"; });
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
using ScoreCtx = int32_t SYSV (*)(const void*, uint64_t);
using ScoreRequest = int32_t SYSV (*)(int32_t);
using ScoreRecord = int32_t SYSV (*)(int32_t, uint32_t, int64_t, const void*, const void*, uint32_t*);
using ScorePoll = int32_t SYSV (*)(int32_t, int32_t*);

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

uint32_t CreateRoomAsGame(uint16_t ctx, const void* opt, uint32_t mode, uint32_t tier, const std::vector<uint8_t>& member) {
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
    CHECK(PumpUntil([&] { return RequestById(id); }));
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
    CHECK(net::compat_key(kUsa, true, false) == kCompat60 && net::compat_key(kUsa, false, false) == kCompat30 &&
          net::compat_key(kUsa, true, true) == kCompatDlc);
    CHECK(net::compat_key("CUSA15036-1.01", true, false) == "cusa15036-1-01-60-base");
    CHECK(net::compat_key("CUSA15036-1.01", true, true).size() <= 32);

    // Result frames beside the game's stream: encode/decode, the RTT-aware retry, and the duplicate/late rules.
    {
        net::ResultFrame frame;
        frame.kind = net::kResultKindResult;
        frame.round = 3;
        frame.winner = 1;
        frame.bits = 0x300;
        frame.hash = 0xdeadbeef;
        frame.seq = 7;
        uint8_t bytes[net::kResultFrameSize];
        CHECK(net::EncodeResultFrame(frame, bytes));
        net::ResultFrame decoded;
        CHECK(net::DecodeResultFrame(bytes, sizeof(bytes), &decoded) && decoded.kind == frame.kind &&
              decoded.round == 3 && decoded.winner == 1 && decoded.bits == 0x300 && decoded.hash == 0xdeadbeef &&
              decoded.seq == 7 && decoded.echo == 0);
        uint8_t bad[net::kResultFrameSize] = {};
        std::memcpy(bad, bytes, sizeof(bad));
        bad[0] = 'X';
        CHECK(!net::DecodeResultFrame(bad, sizeof(bad), &decoded));
        CHECK(!net::DecodeResultFrame(bytes, sizeof(bytes) - 1, &decoded));
        CHECK(net::ResultRetryDelayMs(-1) == 2000 && net::ResultRetryDelayMs(0) == 2000 &&
              net::ResultRetryDelayMs(50) == 2300);
        CHECK(net::ResultRoundInRange(3, 3) && net::ResultRoundInRange(2, 3) &&
              !net::ResultRoundInRange(1, 3) && !net::ResultRoundInRange(5, 3));
        net::ResultInbox inbox;
        CHECK(inbox.Accept(frame, frame.hash, 2) == net::ResultAccept::kNew);
        CHECK(inbox.Accept(frame, frame.hash, 2) == net::ResultAccept::kDuplicate);
        net::ResultFrame older = frame;
        older.seq = 6;
        CHECK(inbox.Accept(older, frame.hash, 2) == net::ResultAccept::kDuplicate);
        net::ResultFrame newer = frame;
        newer.round = 4;
        newer.seq = 8;
        CHECK(inbox.Accept(newer, frame.hash, 3) == net::ResultAccept::kNew);
        net::ResultFrame late = frame;
        late.round = 2;
        late.seq = 9;
        CHECK(inbox.Accept(late, frame.hash, 3) == net::ResultAccept::kLate);
        net::ResultFrame foreign = frame;
        foreign.hash = 1;
        CHECK(inbox.Accept(foreign, frame.hash, 3) == net::ResultAccept::kForeign);
        net::ResultFrame too_far = frame;
        too_far.round = 6;
        CHECK(inbox.Accept(too_far, frame.hash, 3) == net::ResultAccept::kLate);
    }

    g_settings.enabled = true;
    g_settings.game = net::kOnlineGame;
    g_settings.build = kUsa;
    g_settings.compat = kCompat60;
    g_settings.engine_60 = true;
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
    // The runtime's result frames travel beside the game's messages on the same reliable link.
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

    // A player whose gameplay rate differs (30 FPS against 60 FPS) and one with other DLC content never see the room.
    {
        Player slow(url, base / "slow", "Slow30", kCompat30), dlc(url, base / "dlc", "DlcOn", kCompatDlc);
        net::Json search = net::Json::Object();
        search.set("world", 1);
        net::Json found = slow.Call("room.search", search);
        CHECK(found["total"].as_int() == 0 && found["incompatible"].as_int() >= 1);
        CHECK(slow.Join(room_id) == "incompatible");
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

    // The owner closes the full room for play: the lobby starts the match; the game recording its result board ends it.
    SetClosed(ctx, opt, room_id, true);
    auto started = bravo.Event("match.started");
    CHECK(started && started->body["mode"].as_string() == "versus_casual" && started->body["match"].as_string().size() == 32);
    const int32_t title = Fn<ScoreCtx>("sceNpScoreCreateNpTitleCtxA")(nullptr, 0);
    const int32_t score = Fn<ScoreRequest>("sceNpScoreCreateRequest")(title);
    uint32_t rank = 99;
    CHECK(Fn<ScoreRecord>("sceNpScoreRecordScoreAsync")(score, 603, 4200, nullptr, nullptr, &rank) == 0 && rank == 0);
    int32_t result = -1;
    CHECK(Fn<ScorePoll>("sceNpScorePollAsync")(score, &result) == 0 && result == 0);
    if (started) {
        net::Json report = net::Json::Object();
        report.set("match", started->body["match"]);
        report.set("outcome", "complete");
        net::Json state = bravo.Call("match.result", report, &code);
        CHECK(code == "ok");
        auto ended = bravo.Event("match.ended");
        CHECK(ended && ended->body["state"].as_string() == "completed");
    }
    SetClosed(ctx, opt, room_id, false);

    // A second match the guest abandons by leaving: the game hears the member leave; the lobby closes the match.
    SetClosed(ctx, opt, room_id, true);
    auto second = bravo.Event("match.started");
    CHECK(second.has_value());
    before = g_seen.rooms.size();
    bravo.Leave();
    CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8102, 0x20); }));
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
          joined_room->names == std::vector<std::string>({"Delta", "Alpha"}));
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
        CHECK(after && after->error == 0 && after->room != delta_room);
        if (after) LeaveAsGame(ctx, opt, after->room);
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

        // The host invites from its existing room (Make): no other room, the seat is reserved for the friend.
        const Seen::Request* hosted = RequestById(CreateRoomAsGame(ctx, opt, 2, 3, host_member));
        CHECK(hosted && hosted->error == 0 && hosted->me == 0x10);
        const uint64_t a_room = hosted ? hosted->room : 0;
        CHECK(online::menu_snapshot().in_room && online::menu_snapshot().owner);
        CHECK(online::menu_invite(charlie_account, "Charlie"));
        auto received = charlie.Event("invite.received");
        CHECK(received && received->body["room"].as_u64() == a_room);
        CHECK(PumpUntil([] { return online::menu_snapshot().sent == online::SentState::kInvited; }));
        CHECK(!online::menu_invite(charlie_account, "Charlie"));
        {
            Player stranger(url, base / "stranger", "Stranger");
            CHECK(stranger.Join(a_room) == "full");
        }
        net::Json yes = net::Json::Object();
        yes.set("invitation", received ? received->body["invitation"].as_string() : std::string());
        yes.set("accept", true);
        charlie.Call("invite.answer", yes, &code);
        CHECK(code == "ok");
        size_t before = g_seen.rooms.size();
        CHECK(charlie.Join(a_room) == "ok");
        CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
        CHECK(online::menu_snapshot().sent == online::SentState::kNone && online::menu_snapshot().members == 2);
        charlie.Leave();
        // A room waiting for player 2 is no pending request: nothing times out.
        CHECK(PumpUntil([] { return online::menu_snapshot().members == 1; }));
        online::expire_requests_at(net::now_ms() + 600000);
        online::pump();
        CHECK(online::menu_snapshot().in_room && online::menu_snapshot().owner);
        LeaveAsGame(ctx, opt, a_room);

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
    // ---- Versus rounds as the game holds them: gameplay is a stepped player action, a result is
    // PZL_COMPE_RESULT_END_SYNC's stage +0x48 latches, and a Retry clears them. The result controller allocated during
    // preparation must never count as a round or a result. Two rounds (a Retry) complete one match; a guest leaving
    // mid-round abandons the next.
    {
        std::vector<uint8_t> manager(0x700), stage(0x600), handle(0x20), owner(0x3000), controller(0x6000);
        std::vector<uint8_t> player[2] = {std::vector<uint8_t>(0x800), std::vector<uint8_t>(0x800)};
        uint64_t manager_at = 0;
        const auto at = [](std::vector<uint8_t>& v) { return uint64_t(uintptr_t(v.data())); };
        const uint64_t player_vtable = 0x833490;
        Wr<uint64_t>(manager.data(), 0x668, at(stage));
        Wr<uint64_t>(stage.data(), 0xf8, at(handle));
        Wr<uint64_t>(handle.data(), 0x10, at(owner));
        Wr<uint32_t>(stage.data(), 0x18, 301);
        Wr<uint32_t>(stage.data(), 0x1c, 1);
        Wr<uint32_t>(stage.data(), 0x514, 0);
        Wr<uint64_t>(manager.data(), 0x88, at(player[0]));
        Wr<uint64_t>(manager.data(), 0x90, at(player[1]));
        for (auto& p : player) Wr<uint64_t>(p.data(), 0, player_vtable);
        uint64_t player_table[2] = {at(player[0]), at(player[1])};
        cfb_versus_watch_start(uint64_t(uintptr_t(&manager_at)), uint64_t(uintptr_t(player_table)), player_vtable,
                               ReadDirect, OrDirect, nullptr);
        const auto state = [&](uint32_t bits, uint32_t action0, uint32_t action1, int32_t win0, int32_t win1,
                               uint8_t gameover, bool controller_shown) {
            Wr<uint32_t>(stage.data(), 0x48, bits);
            Wr<uint32_t>(player[0].data(), 0x178, action0);
            Wr<uint32_t>(player[1].data(), 0x178, action1);
            Wr<uint32_t>(player[0].data(), 0x5f0, uint32_t(win0));
            Wr<uint32_t>(player[1].data(), 0x5f0, uint32_t(win1));
            Wr<uint32_t>(owner.data(), 0x2df0, gameover);
            owner[0x118] = 0x04; // timer started and finished, as PZL_GAMEOVER reads it
            Wr<uint64_t>(owner.data(), 0x6a28, controller_shown ? at(controller) : 0);
            Wr<int32_t>(controller.data(), 0x1c, 7);
            controller[0x94] = 2;
            controller[0x3b58] = 0;
            controller[0x5918] = 0;
            for (int i = 0; i < 12; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(6));
                online::pump();
            }
        };
        const auto report = [&](Player& p, const std::string& match, const char* outcome) {
            net::Json body = net::Json::Object();
            body.set("match", match);
            body.set("outcome", outcome);
            std::string code;
            const net::Json reply = p.Call("match.result", body, &code);
            return reply["state"].as_string();
        };
        const int32_t vs_sock = Fn<Socket>("sceNetSocket")("cvPS4UdpSocket", 2, 6, 0);
        uint8_t vs_address[16];
        Address(vs_address, 0, uint16_t(3658 >> 8 | (3658 & 0xff) << 8), kVport);
        CHECK(Fn<Bind>("sceNetBind")(vs_sock, vs_address, 16) == 0);
        for (int pass = 0; pass < 2; ++pass) {
            const Seen::Request* made = RequestById(CreateRoomAsGame(ctx, opt, 2, 3, host_member));
            CHECK(made && made->error == 0);
            const uint64_t room = made ? made->room : 0;
            Player rival(url, base / (pass ? "versus-abandon" : "versus-complete"), pass ? "Quitter" : "Rival");
            size_t before = g_seen.rooms.size();
            CHECK(rival.Join(room, std::vector<uint8_t>(16, 1)) == "ok");
            CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8101, 0x20); }));
            for (int i = 0; i < 30; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                online::pump();
            }
            CHECK(rival.Dial(g_settings.identity.account));
            // A stage and its result controller during preparation are not a round: no player action is running.
            manager_at = at(manager);
            for (int i = 0; i < 5; ++i) state(0, 0, 0, 0, 0, 0, true);
            CHECK(!rival.Event("match.started", 1).has_value());
            // Player 0 starts an action: gameplay, and the owner names the match.
            state(0, 0x2001, 0, 0, 0, 0, true);
            const auto started = rival.Event("match.started");
            CHECK(started.has_value() && online::menu_snapshot().in_match);
            const std::string match = started ? started->body["match"].as_string() : "";
            if (pass == 0) {
                // Native result latches, with the winner in PZL_GET_WIN's field.
                state(0x300, 0, 0, 1, 0, 0x10, true);
                // Retry clears the latches; the result screen is idle, then player 1 begins the second round.
                state(0, 0, 0, 0, 0, 0, true);
                state(0, 0, 0x2001, 0, 1, 0x10, true);
                CHECK((Rd<uint32_t>(stage.data(), 0x48) & 0x300) == 0);
                // Player 2's verified result arrives on the runtime control stream: this game's win flags already
                // agree, so it publishes the same latches at once and acknowledges the frame.
                uint32_t match_hash = 2166136261u;
                for (unsigned char c : match) match_hash = (match_hash ^ c) * 16777619u;
                net::ResultFrame peer;
                peer.kind = net::kResultKindResult;
                peer.round = 2;
                peer.winner = 1;
                peer.hash = match_hash;
                peer.seq = 42;
                uint8_t peer_bytes[net::kResultFrameSize];
                CHECK(net::EncodeResultFrame(peer, peer_bytes));
                for (int i = 0; i < 1000 && rival.socket &&
                                    rival.socket->state(rival.peer_link) != net::LinkState::kConnected;
                     ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                const bool peer_link_up = rival.socket && rival.peer_link >= 0 &&
                                          rival.socket->state(rival.peer_link) == net::LinkState::kConnected;
                CHECK(peer_link_up);
                CHECK(peer_link_up && rival.socket->send_control(rival.peer_link, peer_bytes, sizeof(peer_bytes)));
                for (int i = 0; i < 40; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(6));
                    online::pump();
                }
                CHECK((Rd<uint32_t>(stage.data(), 0x48) & 0x300) == 0x300);
                std::vector<uint8_t> ack;
                bool acknowledged = false;
                for (int i = 0; i < 100 && !acknowledged && peer_link_up; ++i) {
                    if (rival.socket->receive_control(rival.peer_link, ack)) acknowledged = ack.size() == sizeof(peer_bytes);
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                }
                CHECK(acknowledged);
                // Retry again; a conflicting peer result is never forced, then the host's board 505 completes round 3.
                state(0, 0, 0, 0, 0, 0, true);
                state(0, 0x2001, 0x2001, 1, 0, 0, true);
                net::ResultFrame conflicting = peer;
                conflicting.round = 3;
                conflicting.seq = 43;
                conflicting.winner = 1; // this game says player 0 won
                CHECK(net::EncodeResultFrame(conflicting, peer_bytes));
                CHECK(rival.socket->send_control(rival.peer_link, peer_bytes, sizeof(peer_bytes)));
                for (int i = 0; i < 20; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(6));
                    online::pump();
                }
                CHECK((Rd<uint32_t>(stage.data(), 0x48) & 0x300) == 0);
                ack.clear();
                while (rival.socket->receive_control(rival.peer_link, ack)) ack.clear();
                online::match_result_recorded(505);
                CHECK(!rival.Event("match.started", 1).has_value()); // one match for three rounds
                state(0x300, 0, 0, 1, 0, 0x10, true); // the result screen: no new round yet
                LeaveAsGame(ctx, opt, room);
                CHECK(report(rival, match, "complete") == "completed");
            } else {
                before = g_seen.rooms.size();
                rival.Leave(); // mid-round
                CHECK(PumpUntil([&] { return SawRoomEvent(before, 0x8102, 0x20); }));
                CHECK(report(rival, match, "complete") == "abandoned");
                LeaveAsGame(ctx, opt, room);
            }
            manager_at = 0;
            Wr<uint64_t>(owner.data(), 0x6a28, 0);
            online::pump();
        }
        CHECK(Fn<Close>("sceNetSocketClose")(vs_sock) == 0);
        cfb_versus_watch_stop();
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
