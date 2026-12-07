// The Online page without a window or a network: its tabs and sections, the connection status built from the live link
// and the last Connection test, the stored test result, friends, the public Lobby's players, and the Online play switch:
// saved, never overridden while the launcher is shown, and off holding no link.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "cfb_frame_rate.h"
#include "net/connection_test.h"
#include "net/crypto.h"
#include "net/identity.h"
#include "net/json.h"
#include "net/online_config.h"
#include "online_client.h"
#include "online_settings.h"
#include "online_view.h"
#include "settings.h"

using namespace cfb;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++g_checks;                                             \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

using Mark = net::ConnectionReport::Mark;

void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) {
        setenv(name, value, 1);
    } else {
        unsetenv(name);
    }
#endif
}

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        path = std::filesystem::temp_directory_path() / ("cfb-online-view-" + std::to_string(net::random_u64()));
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

net::ConnectionFacts ReadyFacts() {
    net::ConnectionFacts f;
    f.lobby_ok = true;
    f.relay_ok = true;
    f.lobby_latency_ms = 42;
    f.udp_port = 3658;
    f.udp_ok = true;
    f.second_answer = true;
    f.same_mapping = true;
    return f;
}

std::vector<std::string> Labels(const ConnectionStatus& status) {
    std::vector<std::string> labels;
    for (const ConnectionStatusRow& row : status.rows) labels.push_back(row.label);
    return labels;
}

net::Json Parse(const char* text) { return *net::Json::parse(text); }

bool Has(const std::vector<OnlineSection>& sections, OnlineSection section) {
    return std::find(sections.begin(), sections.end(), section) != sections.end();
}

void Sections() {
    // Off: only the switch, whatever the tab or the Lobby setting.
    for (const OnlineTab tab : kOnlineTabs) {
        CHECK(OnlinePageSections(false, tab, 3, true) == std::vector<OnlineSection>{OnlineSection::kOnlinePlay});
    }
    const auto settings = OnlinePageSections(true, OnlineTab::kSettings, 0, false);
    CHECK(settings == (std::vector<OnlineSection>{OnlineSection::kOnlinePlay, OnlineSection::kTabs, OnlineSection::kOnlineName,
                                                  OnlineSection::kFriendCode, OnlineSection::kConnectionTest}));
    const auto friends = OnlinePageSections(true, OnlineTab::kFriends, 2, false);
    CHECK(friends.size() == 5 && friends[2] == OnlineSection::kStatusLine && friends[3] == OnlineSection::kFriendRequests &&
          friends[4] == OnlineSection::kFriends);
    CHECK(!Has(OnlinePageSections(true, OnlineTab::kFriends, 0, false), OnlineSection::kFriendRequests));
    // The Lobby: its switch, then the players only for a player shown in it.
    const auto hidden = OnlinePageSections(true, OnlineTab::kLobby, 0, false);
    CHECK(Has(hidden, OnlineSection::kLobbyVisibility) && !Has(hidden, OnlineSection::kLobbyPlayers));
    const auto shown = OnlinePageSections(true, OnlineTab::kLobby, 0, true);
    CHECK(shown.back() == OnlineSection::kLobbyPlayers && Has(shown, OnlineSection::kLobbyVisibility) &&
          Has(shown, OnlineSection::kStatusLine));
    CHECK(!Has(OnlinePageSections(true, OnlineTab::kSettings, 0, true), OnlineSection::kLobbyPlayers));
    std::vector<std::string> tabs;
    for (const OnlineTab tab : kOnlineTabs) tabs.push_back(OnlineTabLabel(tab));
    CHECK(tabs == (std::vector<std::string>{"Settings", "Friends", "Lobby"}));
}

// lobby.list rows: requests first, then pending, friends and everyone else by name; the handle is kept for the requests
// but nothing shown carries an account, an address or a friend code.
void Lobby() {
    const auto players = ReadLobbyPlayers(Parse(R"([
        {"player":"00000000000000000000000000000001","name":"zed","version":"0.8.0","state":"none"},
        {"player":"00000000000000000000000000000002","name":"Alpha","version":"0.7.0","state":"friend"},
        {"player":"00000000000000000000000000000003","name":"Mia","version":"","state":"pending"},
        {"player":"00000000000000000000000000000004","name":"Bob","version":"0.8.0","state":"incoming"},
        {"player":"00000000000000000000000000000005","name":"carl","version":"0.8.0","state":"none",
         "platform":"Steam Deck","compat":"cusa14836-1-00-60-dlc","online_protocol":1,
         "account":"777777","friend_code":"WXYZ-2345","ip":"203.0.113.9"},
        {"player":"","name":"NoHandle","state":"none"},
        {"player":"00000000000000000000000000000006","name":"","state":"none"}])"));
    CHECK(players.size() == 5);
    std::vector<std::string> names;
    for (const LobbyPlayer& p : players) names.push_back(p.name);
    CHECK(names == (std::vector<std::string>{"Bob", "Mia", "Alpha", "carl", "zed"}));
    CHECK(players[0].relation == LobbyRelation::kIncoming && players[1].relation == LobbyRelation::kPending &&
          players[2].relation == LobbyRelation::kFriend && players[4].relation == LobbyRelation::kNone);
    CHECK(players[0].player == "00000000000000000000000000000004");

    const std::string compat = "cusa14836-1-00-60-base";
    const LobbyStatus bob = LobbyStatusOf(players[0], compat, "0.8.0");
    CHECK(bob.text == "v0.8.0" && !bob.incompatible && !bob.other_version);
    const LobbyStatus mia = LobbyStatusOf(players[1], compat, "0.8.0");
    CHECK(mia.text == "Version unknown" && !mia.incompatible && !mia.other_version);
    const LobbyStatus alpha = LobbyStatusOf(players[2], compat, "0.8.0");
    CHECK(alpha.text == "v0.7.0" && alpha.other_version && !alpha.incompatible);
    const LobbyStatus carl = LobbyStatusOf(players[3], compat, "0.8.0");
    CHECK(carl.text == "v0.8.0 \xC2\xB7 Steam Deck" && carl.incompatible && !carl.other_version);
    CHECK(!LobbyStatusOf(players[3], "cusa14836-1-00-60-dlc", "0.8.0").incompatible);
    CHECK(!LobbyStatusOf(players[3], "", "").incompatible);
    LobbyPlayer old_protocol = players[4];
    old_protocol.online_protocol = 999;
    CHECK(LobbyStatusOf(old_protocol, compat, "0.8.0").incompatible);
    for (const LobbyPlayer& p : players) {
        const std::string shown = p.name + LobbyStatusOf(p, compat, "0.8.0").text + LobbyActionOf(p.relation).text;
        CHECK(shown.find(p.player) == std::string::npos && shown.find("0000") == std::string::npos);
        CHECK(shown.find("777777") == std::string::npos && shown.find("WXYZ") == std::string::npos &&
              shown.find("203.0") == std::string::npos);
    }

    CHECK(std::string(LobbyActionOf(LobbyRelation::kNone).text) == "Send friend request" && LobbyActionOf(LobbyRelation::kNone).enabled);
    const LobbyAction accept = LobbyActionOf(LobbyRelation::kIncoming);
    CHECK(std::string(accept.text) == "Accept" && accept.enabled && accept.primary && accept.decline);
    CHECK(!LobbyActionOf(LobbyRelation::kPending).enabled && !LobbyActionOf(LobbyRelation::kFriend).enabled);
    CHECK(std::string(LobbyActionOf(LobbyRelation::kFriend).text) == "Friend");
    CHECK(LobbyUpdatedText(0) == "Updated just now" && LobbyUpdatedText(3) == "Updated 3 min ago");

    CHECK(LobbyListStateOf(OnlineLink::kConnecting, false, false, 0) == LobbyListState::kConnecting);
    CHECK(LobbyListStateOf(OnlineLink::kUnreachable, true, false, 4) == LobbyListState::kUnavailable);
    CHECK(LobbyListStateOf(OnlineLink::kUp, false, true, 0) == LobbyListState::kUnavailable);
    CHECK(LobbyListStateOf(OnlineLink::kUp, true, false, 0) == LobbyListState::kEmpty);
    CHECK(LobbyListStateOf(OnlineLink::kUp, true, false, 2) == LobbyListState::kRows);
    CHECK(std::string(kLobbyEmpty).find("No players") == 0 && std::string(kLobbyUnavailable).find("not available") != std::string::npos);

    LobbyRefresh refresh;
    CHECK(refresh.Due(0.0));
    refresh.Start(0.0);
    CHECK(refresh.active() && !refresh.Due(1.0) && !refresh.Manual(1.0));
    refresh.Finish();
    CHECK(!refresh.Manual(2.0) && refresh.Manual(6.0) && refresh.Due(6.0));
    refresh.Start(6.0);
    refresh.Fail(7.0);
    CHECK(!refresh.Due(30.0) && refresh.Due(37.0));
}

void StatusOffline() {
    const ConnectionStatus off = ConnectionStatusOf(false, OnlineLink::kOff, nullptr, false);
    CHECK(off.state == ConnectionState::kOffline && off.rows.empty());
    CHECK(std::string(ConnectionStateText(off.state)) == "Offline");
    const net::ConnectionFacts ready = ReadyFacts();
    CHECK(ConnectionStatusOf(false, OnlineLink::kUp, &ready, false).rows.empty());
}

void StatusWithoutTest() {
    const ConnectionStatus connecting = ConnectionStatusOf(true, OnlineLink::kConnecting, nullptr, false);
    CHECK(connecting.state == ConnectionState::kConnecting);
    CHECK(Labels(connecting) == (std::vector<std::string>{"Lobby", "Public", "Direct", "Router", "Relay"}));
    CHECK(std::string(connecting.rows[0].status) == "Connecting");
    for (size_t i = 1; i < connecting.rows.size(); ++i) CHECK(std::string(connecting.rows[i].status) == "Not tested");
    const ConnectionStatus up = ConnectionStatusOf(true, OnlineLink::kUp, nullptr, false);
    CHECK(up.state == ConnectionState::kConnected && !up.tested && std::string(up.rows[0].status) == "Ready");
    // Nothing but the live lobby link is ever shown Ready without a measurement.
    for (size_t i = 1; i < up.rows.size(); ++i) CHECK(up.rows[i].mark != Mark::kOk);
    const ConnectionStatus down = ConnectionStatusOf(true, OnlineLink::kUnreachable, nullptr, false);
    CHECK(down.state == ConnectionState::kNotReady && down.rows[0].mark == Mark::kProblem);
    CHECK(down.rows[0].text.find("Lobby unavailable") == 0);
}

void StatusFromTest() {
    const net::ConnectionFacts ready = ReadyFacts();
    const ConnectionStatus ok = ConnectionStatusOf(true, OnlineLink::kUp, &ready, false);
    CHECK(ok.state == ConnectionState::kConnected && ok.tested);
    CHECK(Labels(ok) == (std::vector<std::string>{"Lobby", "Public", "Direct", "Router", "Relay"}));
    CHECK(ok.rows[1].mark == Mark::kOk && ok.rows[2].mark == Mark::kOk && ok.rows[4].mark == Mark::kOk);
    CHECK(ok.rows[3].mark == Mark::kNote && ok.rows[3].text.find("not required") != std::string::npos);
    CHECK(ok.headline == "Connected. Ready for online play.");

    // A symmetric NAT: direct is limited, the relay keeps multiplayer working.
    net::ConnectionFacts symmetric = ready;
    symmetric.same_mapping = false;
    const ConnectionStatus relay = ConnectionStatusOf(true, OnlineLink::kUp, &symmetric, false);
    CHECK(relay.state == ConnectionState::kConnected && relay.rows[2].mark == Mark::kNote && relay.rows[4].mark == Mark::kOk);
    CHECK(relay.headline.find("relay") != std::string::npos);

    // No relay and no direct path: limited.
    net::ConnectionFacts closed = symmetric;
    closed.relay_ok = false;
    const ConnectionStatus limited = ConnectionStatusOf(true, OnlineLink::kUp, &closed, false);
    CHECK(limited.state == ConnectionState::kLimited && limited.rows[4].mark == Mark::kProblem);
    CHECK(limited.headline.rfind("Limited", 0) == 0);

    // The UDP port could not be opened.
    net::ConnectionFacts port = ready;
    port.port_open = false;
    const ConnectionStatus blocked = ConnectionStatusOf(true, OnlineLink::kUp, &port, false);
    CHECK(blocked.state == ConnectionState::kLimited && blocked.rows[1].mark == Mark::kProblem);

    // The live link wins over the test's sign-in: an unreachable lobby makes the relay unusable now.
    const ConnectionStatus lost = ConnectionStatusOf(true, OnlineLink::kUnreachable, &ready, false);
    CHECK(lost.state == ConnectionState::kNotReady && lost.rows[4].mark == Mark::kProblem);
    // While the link connects, the test's measurements stand.
    const ConnectionStatus reconnecting = ConnectionStatusOf(true, OnlineLink::kConnecting, &ready, false);
    CHECK(reconnecting.state == ConnectionState::kConnecting && reconnecting.rows[4].mark == Mark::kOk);
    CHECK(ConnectionStatusOf(true, OnlineLink::kUp, &ready, true).headline.find("Testing") != std::string::npos);
    CHECK(ConnectionTestLookOf(true).panel && ConnectionTestLookOf(true).primary_button && !ConnectionTestLookOf(false).panel);
    CHECK(ConnectionTestEmphasis(-1.0) == 0.0f && ConnectionTestEmphasis(kConnectionTestEmphasisSeconds) == 0.0f &&
          ConnectionTestEmphasis(0.4) > 0.0f);
    CHECK(ConnectionTestRunningNote(true) != nullptr && ConnectionTestRunningNote(false) == nullptr);
}

// Online play is 30 FPS only: above it the page explains why the game plays offline and PLAY needs no test.
void OnlineFrameRate() {
    CHECK(frame_rate::OnlineAllowed(30) && frame_rate::kOnlineFps == frame_rate::kGameplayFps);
    for (const frame_rate::Choice& choice : frame_rate::kChoices) {
        const int hz = frame_rate::EngineHz(choice);
        CHECK(frame_rate::OnlineAllowed(hz) == (hz == 30));
        CHECK(OnlineFrameRateNotice(false, hz) == nullptr);
        CHECK((OnlineFrameRateNotice(true, hz) == nullptr) == (hz == 30));
    }
    const char* notice = OnlineFrameRateNotice(true, 60);
    CHECK(notice && std::string(notice).find("requires 30 FPS") != std::string::npos &&
          std::string(notice).find("30 FPS (Original)") != std::string::npos &&
          std::string(notice).find("restart") != std::string::npos && std::string(notice).find("Bug Report") != std::string::npos);
}

void FactsCodec() {
    net::ConnectionFacts f = ReadyFacts();
    f.router = net::ConnectionFacts::Router::kMappedBehindNat;
    f.upnp_off = true;
    const std::string text = net::encode_connection_facts(f, 1762900000);
    CHECK(text.find('.') == std::string::npos); // no address of any kind
    net::ConnectionFacts back;
    int64_t when = 0;
    CHECK(net::decode_connection_facts(text, back, when) && when == 1762900000);
    CHECK(back.lobby_ok && back.relay_ok && back.udp_ok && back.second_answer && back.same_mapping && back.upnp_off);
    CHECK(back.router == net::ConnectionFacts::Router::kMappedBehindNat && back.udp_port == 3658 && back.lobby_latency_ms == 42);
    CHECK(net::summarize_connection(back).verdict == net::summarize_connection(f).verdict);
    for (const char* bad : {"", "2:11111111101:3658:1:5", "1:1111111110:3658:1:5", "1:11111111131:3658:1:5",
                            "1:11111111101:70000:1:5", "1:11111111101:3658:1:0", "garbage"}) {
        CHECK(!net::decode_connection_facts(bad, back, when));
    }
    CHECK(TestedAgoText(5) == "Tested just now" && TestedAgoText(300) == "Tested 5 min ago");
    CHECK(TestedAgoText(7200) == "Tested 2 h ago" && TestedAgoText(3 * 86400) == "Tested 3 days ago");
}

// The stored test: Play waits for one finished on the game's port, a restart shows it, Online play off forgets it.
void StoredTest() {
    TempDir temp;
    const std::filesystem::path file = temp.path / "cfb.ini";
    LauncherSettings settings(file);
    CHECK(!ConnectionTestNeeded(settings, false, false, 3658));
    CHECK(ConnectionTestNeeded(settings, true, false, 3658));
    const std::string result = net::encode_connection_facts(ReadyFacts(), 1762900000);
    CHECK(RecordConnectionTest(settings, 3658, result));
    CHECK(!ConnectionTestNeeded(settings, true, false, 3658) && ConnectionTestNeeded(settings, true, true, 3658));
    CHECK(ConnectionTestNeeded(settings, true, false, 4000));
    {
        const LauncherSettings reread(file);
        CHECK(reread.Get(kConnectionTestResultKey, "") == result && !ConnectionTestNeeded(reread, true, false, 3658));
        net::ConnectionFacts facts;
        int64_t when = 0;
        CHECK(net::decode_connection_facts(reread.Get(kConnectionTestResultKey, ""), facts, when) && when == 1762900000);
    }
    ForgetConnectionTestWhenOff(settings, true);
    CHECK(!ConnectionTestNeeded(settings, true, false, 3658));
    ForgetConnectionTestWhenOff(settings, false);
    CHECK(ConnectionTestNeeded(settings, true, false, 3658) && settings.Get(kConnectionTestResultKey, "").empty());
    CHECK(net::connection_test_port(net::OnlineConfig{}) == net::kGameUdpPort);
}

void Friends() {
    const std::string build = "CUSA14836-1.00", compat = "CUSA14836-1.00";
    const auto friends = ReadOnlinePlayers(Parse(R"([
        {"account":"1","name":"Alpha","online":true,"room":"4096","build":"CUSA15036-1.00","compat":"CUSA14836-1.00",
         "online_protocol":1,"platform":"Windows","version":"0.3.0"},
        {"account":"2","name":"Bravo","online":true,"room":"4097","build":"CUSA15036-1.01","compat":"CUSA99999-1.00",
         "online_protocol":1},
        {"account":"3","name":"Charlie","online":true,"room":"4098","build":"CUSA14836-1.00","online_protocol":0},
        {"account":"4","name":"Delta","online":false,"compat":"CUSA99999-1.00"},
        {"account":"5","name":"Echo","online":true,"online_protocol":1,"build":"CUSA14836-1.00"},
        {"account":"6","name":"Player","display_name":"Player-1A2B3C","online":true,"build":"CUSA15036-1.00"}])"));
    CHECK(friends.size() == 6);
    // Another build of the same executable family plays together.
    const FriendStatus alpha = FriendStatusOf(friends[0], build, compat);
    CHECK(alpha.text == "Online, in a room \xC2\xB7 Windows \xC2\xB7 v0.3.0" && !alpha.incompatible);
    CHECK(FriendStatusOf(friends[1], build, compat).incompatible);
    // In a room of another online protocol.
    CHECK(FriendStatusOf(friends[2], build, compat).incompatible);
    CHECK(FriendStatusOf(friends[3], build, compat).text == "Offline" && !FriendStatusOf(friends[3], build, compat).incompatible);
    CHECK(FriendStatusOf(friends[4], build, compat).text == "Online" && !FriendStatusOf(friends[4], build, compat).incompatible);
    // Without a family on either side the build decides.
    CHECK(friends[5].name == "Player-1A2B3C" && FriendStatusOf(friends[5], build, compat).incompatible);
    CHECK(!FriendStatusOf(friends[5], "CUSA15036-1.00", "").incompatible);
    CHECK(!FriendStatusOf(friends[4], "", "").incompatible);
    CHECK(std::string(FriendPresence(friends[0])) == "Online, in a room" && std::string(FriendPresence(friends[4])) == "Online" &&
          std::string(FriendPresence(friends[3])) == "Offline");
    CHECK(FriendSectionTitle("Friends", 2) == "Friends (2)" && FriendSectionTitle("Outgoing requests", 0) == "Outgoing requests (0)");
    const auto requests = ReadOnlinePlayers(Parse(R"([{"account":"9","name":"Bravo","ms":1},{"account":"10"}])"));
    CHECK(requests.size() == 2 && requests[0].name == "Bravo" && !requests[0].online && requests[1].name == "Player");
}

// cfb.ini files from builds with private match codes: the old key is no setting, invalid nowhere, and the next save
// leaves only its line out.
void OldMatchCodeIgnored() {
    CHECK(!IsOnlineSetting("online_match_code"));
    TempDir temp;
    const std::filesystem::path file = temp.path / "cfb.ini";
    std::ofstream(file) << "online_enabled = 1\nonline_match_code = ABCD-EFGH\nonline_name = Vincent\nunknown_line = 1\n";
    {
        LauncherSettings settings(file);
        const net::OnlineConfig config = OnlineConfigOf(settings);
        CHECK(config.enabled && config.name == "Vincent");
        settings.Set(kOnlineUdpPortKey, "4000");
        CHECK(settings.Save());
    }
    std::ifstream in(file);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    CHECK(text.find("online_match_code") == std::string::npos);
    CHECK(text.find("online_enabled = 1") != std::string::npos && text.find("online_name = Vincent") != std::string::npos &&
          text.find("unknown_line = 1") != std::string::npos);
    const net::OnlineConfig after = ReadOnlineConfig(file);
    CHECK(after.enabled && after.name == "Vincent" && after.udp_port == 4000);
}

// Every online setting is managed, validated, and kept by "Reset all settings"; Online play is off by default.
// One service for the lobby and the reports: the build's origin over wss://, a development service over ws://, and the
// retired separate Workers never used, whatever is configured or set in the environment.
void ServiceEndpoints() {
    const std::string& service = net::configured_service_url();
    CHECK(service.empty() || service == "https://cfb.saulobenigno.workers.dev" || net::valid_service_url(service));
    CHECK(net::OnlineConfig{}.lobby == net::lobby_url_of(service));
    CHECK(net::lobby_url_of("https://cfb.saulobenigno.workers.dev") == "wss://cfb.saulobenigno.workers.dev/");
    CHECK(net::lobby_url_of("http://127.0.0.1:8790") == "ws://127.0.0.1:8790/");
    CHECK(net::lobby_url_of("ws://192.168.1.20:8790/") == "ws://192.168.1.20:8790/");
    CHECK(net::lobby_url_of("https://cfb-lobby.saulobenigno.workers.dev").empty());
    CHECK(net::lobby_url_of("wss://cfb-lobby.saulobenigno.workers.dev").empty());
    CHECK(net::lobby_url_of("https://cfb-reports.saulobenigno.workers.dev").empty());
    CHECK(net::lobby_url_of("https://cfb-online.saulobenigno.workers.dev").empty());
    CHECK(net::lobby_url_of("ftp://example.com").empty() && net::lobby_url_of("").empty());
    CHECK(net::valid_service_url("https://cfb.saulobenigno.workers.dev"));
    CHECK(!net::valid_service_url("https://cfb.saulobenigno.workers.dev/") &&
          !net::valid_service_url("http://cfb.saulobenigno.workers.dev") &&
          !net::valid_service_url("http://127.0.0.1:8790") && net::valid_service_url("http://127.0.0.1:8790", true));
    CHECK(net::obsolete_service_url("https://cfb-reports.saulobenigno.workers.dev") &&
          net::obsolete_service_url("wss://cfb-lobby.saulobenigno.workers.dev/") &&
          net::obsolete_service_url("https://cfb-online.saulobenigno.workers.dev") &&
          !net::obsolete_service_url("https://cfb.saulobenigno.workers.dev"));
    net::OnlineConfig config;
    SetEnv("CFB_ONLINE_SERVICE_URL", "http://127.0.0.1:8790");
    net::apply_environment(config);
    CHECK(config.lobby == "ws://127.0.0.1:8790/");
    SetEnv("CFB_ONLINE_SERVICE_URL", "https://cfb-lobby.saulobenigno.workers.dev");
    net::apply_environment(config);
    CHECK(config.lobby.empty());
    SetEnv("CFB_ONLINE_SERVICE_URL", nullptr);
}

void OnlineSettingKeys() {
    const auto all = ManagedSettings();
    const auto managed = [&](const char* key, const char* value) {
        return std::any_of(all.begin(), all.end(), [&](const ManagedSetting& s) { return s.key == key && s.default_value == value; });
    };
    CHECK(managed(kOnlineEnabledKey, "0") && managed(kLobbyVisibleKey, "0") && managed(kOnlineNameKey, net::kDefaultOnlineName) && managed(kOnlineUdpPortKey, "0") &&
          managed(kOnlineStunKey, net::kDefaultStunServers) && managed(kConnectionTestPortKey, "0") &&
          managed(kConnectionTestResultKey, ""));
    for (const char* removed : {"show_ping", "online_match_code"}) {
        CHECK(std::none_of(all.begin(), all.end(), [&](const ManagedSetting& s) { return s.key == removed; }));
    }
    CHECK(IsValidSetting(kOnlineEnabledKey, "1") && IsValidSetting(kOnlineEnabledKey, "off") && !IsValidSetting(kOnlineEnabledKey, "2"));
    CHECK(IsValidSetting(kLobbyVisibleKey, "1") && IsValidSetting(kLobbyVisibleKey, "0") && !IsValidSetting(kLobbyVisibleKey, "x"));
    CHECK(IsValidSetting(kOnlineUdpPortKey, "65535") && !IsValidSetting(kOnlineUdpPortKey, "65536") &&
          !IsValidSetting(kOnlineUdpPortKey, "-1") && !IsValidSetting(kOnlineUdpPortKey, ""));
    CHECK(IsValidSetting(kOnlineNameKey, "Vincent") && !IsValidSetting(kOnlineNameKey, std::string(65, 'a')));
    CHECK(!IsValidSetting(kConnectionTestResultKey, "garbage") && IsValidSetting(kConnectionTestResultKey, ""));

    TempDir temp;
    const std::filesystem::path file = temp.path / "cfb.ini";
    {
        LauncherSettings settings(file);
        CHECK(!OnlineConfigOf(settings).enabled && OnlineConfigOf(settings).name == net::kDefaultOnlineName);
        CHECK(!OnlineConfigOf(settings).lobby_visible);
        settings.Set(kOnlineEnabledKey, "1");
        settings.Set(kLobbyVisibleKey, "1");
        settings.Set(kOnlineNameKey, "Vincent");
        settings.Set(kOnlineUdpPortKey, "4000");
        settings.Set(kVSyncKey, "0");
        CHECK(settings.Save());
        settings.ResetToDefaults();
        CHECK(settings.Save());
    }
    const LauncherSettings after(file);
    CHECK(after.GetBool(kVSyncKey, false));
    const net::OnlineConfig config = OnlineConfigOf(after);
    CHECK(config.enabled && config.lobby_visible && config.name == "Vincent" && config.udp_port == 4000);
}

// The switch is saved in cfb.ini and read back by the launcher and the game alike; turning it off is saved too.
void SwitchPersists() {
    TempDir temp;
    const std::filesystem::path file = temp.path / "cfb.ini";
    std::ofstream(file) << "frame_rate = 60\n";
    {
        LauncherSettings settings(file);
        settings.Set(kOnlineEnabledKey, "1");
        CHECK(settings.Save());
    }
    CHECK(ReadOnlineConfig(file).enabled);
    {
        LauncherSettings settings(file);
        CHECK(settings.GetBool(kOnlineEnabledKey, false));
        settings.Set(kOnlineEnabledKey, "0");
        CHECK(settings.Save());
    }
    CHECK(!ReadOnlineConfig(file).enabled && LauncherSettings(file).Get("frame_rate", "") == "60");

    // A shown launcher drops CFB_ONLINE, so the game it starts reads the same saved switch the page shows; launches
    // without the launcher keep it as the developer override.
    SetEnv("CFB_ONLINE", "1");
    net::OnlineConfig direct = ReadOnlineConfig(file);
    net::apply_environment(direct);
    CHECK(direct.enabled);
    CHECK(DropOnlineOverrideForLauncher());
    CHECK(std::getenv("CFB_ONLINE") == nullptr || *std::getenv("CFB_ONLINE") == 0);
    net::OnlineConfig game = ReadOnlineConfig(file);
    net::apply_environment(game);
    CHECK(!game.enabled);
    CHECK(!DropOnlineOverrideForLauncher());
    SetEnv("CFB_ONLINE", nullptr);
}

// Online play off: no link, no identity made, nothing sent, the Lobby forgotten.
void OffMeansNoLink() {
    TempDir temp;
    OnlineClient client(temp.path);
    net::OnlineConfig config;
    config.lobby = "ws://127.0.0.1:9/";
    const OnlineClient::Game game{"CUSA14836-1.00", "CUSA14836-1.00", 1};
    for (int frame = 0; frame < 120; ++frame) client.Update(false, config, game, frame / 60.0);
    client.Update(false, config, game, 2.0);
    CHECK(!client.linked() && client.state().link == OnlineLink::kOff);
    CHECK(!std::filesystem::exists(temp.path / net::kIdentityFileName));
    CHECK(client.state().friend_code.empty() && client.state().friends.empty());
    // A friend request with no link reports the service unreachable instead of queueing anything.
    client.AddFriend("ABCD-EFGH");
    CHECK(!client.linked() && client.state().notice.find("did not answer") != std::string::npos);
    client.RequestFromLobby("00000000000000000000000000000001");
    client.RefreshLobby(3.0);
    CHECK(!client.linked() && !client.LobbyRefreshing() && client.state().lobby.empty() && !client.state().lobby_fetched);

    // On, then off again: the link is dropped at once and everything it held is forgotten.
    config.lobby_visible = true;
    client.Update(true, config, game, 4.0);
    CHECK(client.linked() && client.state().link == OnlineLink::kConnecting);
    client.Update(false, config, game, 4.1);
    CHECK(!client.linked() && client.state().link == OnlineLink::kOff && client.state().lobby.empty() &&
          client.state().notice.empty());

    PlayAttemptDetector attempts;
    CHECK(!attempts.Pressed(10) && attempts.Pressed(10) && !attempts.Pressed(11));
    CHECK(std::string(kConnectionTestRequired).find("Connection test") != std::string::npos);
}

} // namespace

int main() {
    for (const char* name : {"CFB_ONLINE", "CFB_ONLINE_SERVICE_URL", "CFB_ONLINE_NAME", "CFB_UPNP", "CFB_UDP_PORT", "CFB_STUN"}) {
        SetEnv(name, nullptr);
    }
    Sections();
    StatusOffline();
    StatusWithoutTest();
    StatusFromTest();
    OnlineFrameRate();
    FactsCodec();
    StoredTest();
    Friends();
    Lobby();
    OldMatchCodeIgnored();
    ServiceEndpoints();
    OnlineSettingKeys();
    SwitchPersists();
    OffMeansNoLink();
    std::printf("%s (%d checks, %d failures)\n", g_failures ? "FAILED" : "online view tests OK", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
