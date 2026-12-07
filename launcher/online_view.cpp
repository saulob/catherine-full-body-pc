#include "online_view.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <tuple>

#include "cfb_frame_rate.h"
#include "localization/ui_text.h"
#include "net/online_config.h"
#include "net/online_version.h"

namespace cfb {
namespace {

constexpr char kDot[] = " \xC2\xB7 ";

// "há 1 minuto", "há 5 minutos": the count with its unit in the singular or the plural.
std::string PortugueseCount(int64_t count, const char* one, const char* many) {
    return std::to_string(count) + " " + (count == 1 ? one : many);
}

} // namespace

const char* OnlineTabLabel(OnlineTab tab) {
    switch (tab) {
    case OnlineTab::kSettings: return Tr("Settings");
    case OnlineTab::kFriends: return Tr("Friends");
    case OnlineTab::kLobby: return Tr("Lobby");
    }
    return "";
}

std::vector<OnlineSection> OnlinePageSections(bool on, OnlineTab tab, size_t friend_requests, bool lobby_visible) {
    if (!on) {
        return {OnlineSection::kOnlinePlay};
    }
    std::vector<OnlineSection> sections{OnlineSection::kOnlinePlay, OnlineSection::kTabs};
    if (tab != OnlineTab::kSettings) sections.push_back(OnlineSection::kStatusLine);
    switch (tab) {
    case OnlineTab::kSettings:
        for (const OnlineSection section : {OnlineSection::kOnlineName, OnlineSection::kFriendCode,
                                            OnlineSection::kConnectionTest}) {
            sections.push_back(section);
        }
        break;
    case OnlineTab::kFriends:
        if (friend_requests > 0) {
            sections.push_back(OnlineSection::kFriendRequests);
        }
        sections.push_back(OnlineSection::kFriends);
        break;
    case OnlineTab::kLobby:
        sections.push_back(OnlineSection::kLobbyVisibility);
        if (lobby_visible) sections.push_back(OnlineSection::kLobbyPlayers);
        break;
    }
    return sections;
}

const char* ConnectionTestRunningNote(bool windows) {
    return windows ? Tr("If Windows asks whether to allow network access, choose Allow access so other players can connect "
                        "to you.")
                   : nullptr;
}

const char* ConnectionStateText(ConnectionState state) {
    switch (state) {
    case ConnectionState::kOffline: return Tr("Offline");
    case ConnectionState::kConnecting: return Tr("Connecting");
    case ConnectionState::kConnected: return Tr("Connected");
    case ConnectionState::kLimited: return Tr("Limited");
    case ConnectionState::kNotReady: return Tr("Not ready");
    }
    return "";
}

ConnectionStatus ConnectionStatusOf(bool online_on, OnlineLink link, const net::ConnectionFacts* last_test, bool testing) {
    using Mark = net::ConnectionReport::Mark;
    ConnectionStatus status;
    if (!online_on) {
        status.headline = Tr("Online play is off: the game makes no online connections.");
        return status;
    }
    const bool up = link == OnlineLink::kUp;
    const bool unreachable = link == OnlineLink::kUnreachable;
    if (up) {
        status.rows.push_back({Tr("Lobby"), Mark::kOk, Tr("Ready"), Tr("Connected to the online service.")});
    } else if (unreachable) {
        status.rows.push_back({Tr("Lobby"), Mark::kProblem, Tr("Not ready"),
                               Tr("Lobby unavailable: the online service cannot be reached.")});
    } else {
        status.rows.push_back({Tr("Lobby"), Mark::kNote, Tr("Connecting"), Tr("Connecting to the online service...")});
    }
    net::ConnectionReport report;
    if (last_test) {
        net::ConnectionFacts facts = *last_test;
        // While the link connects, the test's own sign-in stands; once it is up or unreachable, the link decides.
        if (up || unreachable) facts.lobby_ok = up;
        report = net::summarize_connection(facts);
        status.tested = true;
        for (size_t i = 1; i < report.lines.size(); ++i) {
            const net::ConnectionReport::Line& line = report.lines[i];
            status.rows.push_back({Tr(line.label), line.mark, Tr(net::ConnectionStatusText(line.mark)), TrValue(line.text)});
        }
    } else {
        for (const char* label : {"Public", "Direct", "Router", "Relay"}) {
            status.rows.push_back({Tr(label), Mark::kNote, Tr("Not tested"), Tr("Run the Connection test.")});
        }
    }
    if (unreachable) {
        status.state = ConnectionState::kNotReady;
        status.headline = Tr("Not ready: the online service cannot be reached right now.");
    } else if (!up) {
        status.state = ConnectionState::kConnecting;
        status.headline = Tr("Connecting to the online service...");
    } else if (testing) {
        status.state = ConnectionState::kConnected;
        status.headline = Tr("Connected. Testing how other players reach you...");
    } else if (!status.tested) {
        status.state = ConnectionState::kConnected;
        status.headline = Tr("Connected. Run the Connection test to check how other players reach you.");
    } else if (report.ready) {
        const bool direct = report.lines.size() > 2 && report.lines[2].mark == Mark::kOk;
        status.state = ConnectionState::kConnected;
        status.headline = Tr(direct ? "Connected. Ready for online play."
                                    : "Connected. Ready for online play: players who cannot connect to you directly play "
                                      "through the relay.");
    } else {
        status.state = ConnectionState::kLimited;
        status.headline = TrValue(report.verdict + ".");
    }
    return status;
}

std::string TestedAgoText(int64_t seconds) {
    if (localization::PortugueseBrazilSelected()) {
        if (seconds < 60) return "Testado agora mesmo";
        if (seconds < 3600) return "Testado h\xC3\xA1 " + PortugueseCount(seconds / 60, "minuto", "minutos");
        if (seconds < 2 * 86400) return "Testado h\xC3\xA1 " + PortugueseCount(seconds / 3600, "hora", "horas");
        return "Testado h\xC3\xA1 " + PortugueseCount(seconds / 86400, "dia", "dias");
    }
    if (seconds < 60) return "Tested just now";
    if (seconds < 3600) return "Tested " + std::to_string(seconds / 60) + " min ago";
    if (seconds < 2 * 86400) return "Tested " + std::to_string(seconds / 3600) + " h ago";
    return "Tested " + std::to_string(seconds / 86400) + " days ago";
}

ConnectionTestLook ConnectionTestLookOf(bool required) {
    return required ? ConnectionTestLook{true, true, Tr("Connection test required")} : ConnectionTestLook{};
}

const char* OnlineFrameRateNotice(bool online_on, int engine_hz) {
    return online_on && !frame_rate::OnlineAllowed(engine_hz) ? Tr(frame_rate::kOnlineRequires30) : nullptr;
}

float ConnectionTestEmphasis(double seconds_since_blocked) {
    if (seconds_since_blocked < 0.0 || seconds_since_blocked >= kConnectionTestEmphasisSeconds) return 0.0f;
    const double progress = seconds_since_blocked / kConnectionTestEmphasisSeconds;
    const double pulse = 0.5 * (1.0 - std::cos(2.0 * 3.14159265358979 * 3.0 * progress));
    return static_cast<float>(pulse * (1.0 - 0.5 * progress));
}

std::vector<OnlinePlayer> ReadOnlinePlayers(const net::Json& rows) {
    std::vector<OnlinePlayer> players;
    for (const net::Json& row : rows.items()) {
        const std::string& shown = row["display_name"].as_string();
        OnlinePlayer player{row["account"].as_string(), shown.empty() ? row["name"].as_string() : shown,
                            row["online"].as_bool(),     row["room"].as_u64() != 0,
                            row["platform"].as_string(), row["version"].as_string(),
                            int(row["online_protocol"].as_int()), row["build"].as_string(),
                            row["compat"].as_string()};
        if (player.name.empty()) {
            player.name = net::kDefaultOnlineName;
        }
        players.push_back(std::move(player));
    }
    return players;
}

const char* FriendPresence(const OnlinePlayer& player) {
    if (player.in_room) return Tr("Online, in a room");
    return player.online ? Tr("Online") : Tr("Offline");
}

FriendStatus FriendStatusOf(const OnlinePlayer& player, const std::string& local_build, const std::string& local_compat) {
    FriendStatus status{FriendPresence(player)};
    if (!player.online) {
        return status;
    }
    if (!player.platform.empty()) {
        status.text += kDot + player.platform;
    }
    if (!player.version.empty()) {
        status.text += kDot + std::string("v") + player.version;
    }
    const bool other_game = !player.compat.empty() && !local_compat.empty()
                                ? player.compat != local_compat
                                : !player.build.empty() && !local_build.empty() && player.build != local_build;
    status.incompatible = other_game || (player.in_room && !net::online_compatible(player.online_protocol));
    return status;
}

std::string FriendSectionTitle(const char* section, size_t count) {
    return std::string(Tr(section)) + " (" + std::to_string(count) + ")";
}

void SortLobbyPlayers(std::vector<LobbyPlayer>& players) {
    const auto rank = [](LobbyRelation relation) {
        switch (relation) {
        case LobbyRelation::kIncoming: return 0;
        case LobbyRelation::kPending: return 1;
        case LobbyRelation::kFriend: return 2;
        case LobbyRelation::kNone: break;
        }
        return 3;
    };
    const auto folded = [](std::string text) {
        for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
        return text;
    };
    std::stable_sort(players.begin(), players.end(), [&](const LobbyPlayer& a, const LobbyPlayer& b) {
        return std::tuple(rank(a.relation), folded(a.name), a.player) < std::tuple(rank(b.relation), folded(b.name), b.player);
    });
}

std::vector<LobbyPlayer> ReadLobbyPlayers(const net::Json& rows) {
    std::vector<LobbyPlayer> players;
    for (const net::Json& row : rows.items()) {
        LobbyPlayer player;
        player.player = row["player"].as_string();
        player.name = row["name"].as_string();
        if (player.player.empty() || player.name.empty()) continue;
        player.version = row["version"].as_string();
        const std::string state = row["state"].as_string();
        player.relation = state == "friend"     ? LobbyRelation::kFriend
                          : state == "pending"  ? LobbyRelation::kPending
                          : state == "incoming" ? LobbyRelation::kIncoming
                                                : LobbyRelation::kNone;
        player.platform = row["platform"].as_string();
        player.compat = row["compat"].as_string();
        player.online_protocol = int(row["online_protocol"].as_int());
        players.push_back(std::move(player));
    }
    SortLobbyPlayers(players);
    return players;
}

std::string LobbyVersionLabel(const LobbyPlayer& player) {
    return player.version.empty() ? std::string(Tr("Version unknown")) : "v" + player.version;
}

std::string LobbyUpdatedText(int minutes) {
    if (localization::PortugueseBrazilSelected()) {
        return minutes < 1 ? "Atualizado agora mesmo"
                           : "Atualizado h\xC3\xA1 " + PortugueseCount(minutes, "minuto", "minutos");
    }
    return minutes < 1 ? "Updated just now" : "Updated " + std::to_string(minutes) + " min ago";
}

LobbyStatus LobbyStatusOf(const LobbyPlayer& player, const std::string& local_compat, const std::string& local_version) {
    LobbyStatus status{LobbyVersionLabel(player)};
    if (!player.platform.empty()) status.text += kDot + player.platform;
    status.incompatible = (!player.compat.empty() && !local_compat.empty() && player.compat != local_compat) ||
                          (player.online_protocol != 0 && !net::online_compatible(player.online_protocol));
    status.other_version =
        !status.incompatible && !player.version.empty() && !local_version.empty() && player.version != local_version;
    return status;
}

LobbyAction LobbyActionOf(LobbyRelation relation) {
    switch (relation) {
    case LobbyRelation::kNone: return {Tr("Send friend request"), true, false};
    case LobbyRelation::kPending: return {Tr("Request sent"), false, false};
    case LobbyRelation::kFriend: return {Tr("Friend"), false, false};
    case LobbyRelation::kIncoming: return {Tr("Accept"), true, true, true};
    }
    return {};
}

LobbyListState LobbyListStateOf(OnlineLink link, bool fetched, bool problem, size_t rows) {
    if (link == OnlineLink::kUnreachable || problem) return LobbyListState::kUnavailable;
    if (!fetched) return LobbyListState::kConnecting;
    return rows == 0 ? LobbyListState::kEmpty : LobbyListState::kRows;
}

} // namespace cfb
