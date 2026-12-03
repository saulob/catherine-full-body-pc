// What the launcher's models and view helpers say, in every state they can be in, collected from the production
// functions and checked after the Portuguese (Brazil) translation: nothing may stay English but names and technical terms.
#pragma once

#include <cctype>
#include <ctime>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "crash_session.h"
#include "incident_report.h"
#include "localization/ui_text.h"
#include "net/connection_test.h"
#include "online_view.h"
#include "options.h"
#include "report_history.h"
#include "session_diagnostics.h"

namespace view_audit {

struct Sample {
    std::string where, text;
};

// Words that Portuguese does not use; a translated text that still holds one has an English part left.
inline bool EnglishWord(const std::string& word) {
    static const std::set<std::string> english = {
        "the", "is", "are", "was", "were", "be", "been", "to", "of", "and", "or", "for", "with", "without", "not", "your",
        "you", "this", "that", "these", "those", "it", "its", "from", "by", "in", "at", "can", "may", "might", "will",
        "would", "should", "could", "has", "have", "had", "does", "did", "any", "some", "other", "another", "more", "most",
        "new", "old", "first", "last", "next", "please", "try", "again", "check", "cannot", "ready", "play", "game",
        "connect", "connected", "connecting", "connection", "service", "players", "player", "public", "direct",
        "relay", "turned", "off", "answered", "answer", "found", "found:", "only", "each", "every", "when", "joining",
        "room", "probably", "verified", "opened", "port", "address", "network", "block", "blocked", "already",
        "using", "program", "security", "automatic", "setup", "available", "offered", "needs", "tested", "ago", "just",
        "now", "updated", "report", "crash", "session", "gameplay", "launcher", "friend", "friends", "request",
        "sent", "version", "unknown", "status", "fixed", "closed", "duplicate", "bug", "investigating", "awaiting", "test",
        "cannot", "reproduce", "display", "primary", "own", "size", "installed", "missing", "error", "failed", "limited",
        "running", "waiting", "invited", "invitation", "accept", "decline", "back", "select", "confirm", "cancel"};
    return english.contains(word);
}

// Technical names that are the same in Portuguese.
inline bool Kept(const std::string& word) {
    static const std::set<std::string> kept = {"udp", "upnp", "stun", "nat", "lobby", "ms", "pc", "v", "windows", "linux",
                                               "ok", "fsr", "smaa", "vulkan", "gpu", "wi-fi", "ip", "ipv4", "ipv6", "id"};
    return kept.contains(word);
}

inline std::vector<std::string> EnglishWordsIn(const std::string& text) {
    std::vector<std::string> found;
    std::string word;
    const auto flush = [&] {
        if (!word.empty() && EnglishWord(word) && !Kept(word)) found.push_back(word);
        word.clear();
    };
    for (const unsigned char c : text) {
        if (std::isalpha(c) || c >= 0x80) word.push_back(char(std::tolower(c)));
        else if ((c == '\'' || c == '-') && !word.empty()) word.push_back(char(c));
        else flush();
    }
    flush();
    return found;
}

inline void Add(std::vector<Sample>& out, const char* where, const std::string& text) {
    if (!text.empty()) out.push_back({where, text});
}

inline std::vector<Sample> Collect() {
    using namespace cfb;
    std::vector<Sample> out;

    for (const OnlineTab tab : kOnlineTabs) Add(out, "OnlineTabLabel", OnlineTabLabel(tab));
    for (const ConnectionState state : {ConnectionState::kOffline, ConnectionState::kConnecting, ConnectionState::kConnected,
                                        ConnectionState::kLimited, ConnectionState::kNotReady})
        Add(out, "ConnectionStateText", ConnectionStateText(state));
    if (const char* note = ConnectionTestRunningNote(true)) Add(out, "ConnectionTestRunningNote", note);
    Add(out, "ConnectionTestLookOf", ConnectionTestLookOf(true).required_text);
    for (const int64_t seconds : {0, 30, 59, 60, 119, 120, 3599, 3600, 7199, 7200, 86399, 2 * 86400, 3 * 86400, 40 * 86400})
        Add(out, "TestedAgoText", TestedAgoText(seconds));
    for (const int minutes : {0, 1, 2, 59}) Add(out, "LobbyUpdatedText", LobbyUpdatedText(minutes));
    for (const char* section : {"Friends", "Incoming requests", "Outgoing requests", "Players in Lobby"})
        Add(out, "FriendSectionTitle", FriendSectionTitle(section, 3));
    Add(out, "LobbyVersionLabel", LobbyVersionLabel(LobbyPlayer{}));
    for (const LobbyRelation relation : {LobbyRelation::kNone, LobbyRelation::kPending, LobbyRelation::kFriend, LobbyRelation::kIncoming})
        Add(out, "LobbyActionOf", LobbyActionOf(relation).text);
    for (const bool online : {false, true})
        for (const bool room : {false, true}) {
            OnlinePlayer player;
            player.online = online;
            player.in_room = room;
            Add(out, "FriendPresence", FriendPresence(player));
        }

    // Every state of the connection section: the link, whether a test ran, and everything a test can have measured.
    using Router = net::ConnectionFacts::Router;
    std::set<std::string> seen;
    const auto status_of = [&](bool on, OnlineLink link, const net::ConnectionFacts* facts, bool testing) {
        const ConnectionStatus status = ConnectionStatusOf(on, link, facts, testing);
        std::vector<std::string> texts = {status.headline};
        for (const ConnectionStatusRow& row : status.rows) {
            texts.push_back(row.label);
            texts.push_back(row.status);
            texts.push_back(row.text);
        }
        for (const std::string& text : texts)
            if (!text.empty() && seen.insert(text).second) Add(out, "ConnectionStatusOf", text);
    };
    for (const OnlineLink link : {OnlineLink::kOff, OnlineLink::kConnecting, OnlineLink::kUp, OnlineLink::kUnreachable})
        for (const bool testing : {false, true}) {
            status_of(false, link, nullptr, testing);
            status_of(true, link, nullptr, testing);
        }
    for (unsigned bits = 0; bits < (1u << 10) * 3; ++bits) {
        net::ConnectionFacts facts;
        facts.identity_ok = bits & 1;
        facts.lobby_ok = bits & 2;
        facts.relay_ok = bits & 4;
        facts.port_open = bits & 8;
        facts.stun_off = bits & 16;
        facts.udp_ok = bits & 32;
        facts.public_address = bits & 64;
        facts.second_answer = bits & 128;
        facts.same_mapping = bits & 256;
        facts.upnp_off = bits & 512;
        facts.router = bits >> 10 == 0 ? Router::kNone : bits >> 10 == 1 ? Router::kMapped : Router::kMappedBehindNat;
        for (const int64_t latency : {int64_t(-1), int64_t(45)}) {
            facts.lobby_latency_ms = latency;
            facts.udp_port = latency < 0 ? 0 : 3658;
            for (const OnlineLink link : {OnlineLink::kUp, OnlineLink::kConnecting, OnlineLink::kUnreachable})
                status_of(true, link, &facts, false);
            status_of(true, OnlineLink::kUp, &facts, true);
        }
    }

    // The window size and monitor lists.
    Add(out, "WindowSizeLabel", WindowSizeLabel(kGamePictureSize));
    std::vector<Display> displays(2);
    displays[0].primary = true;
    displays[0].bounds = {0, 0, 2560, 1440};
    displays[0].name = "DELL U2720Q";
    displays[1].bounds = {2560, 0, 1920, 1080};
    for (const int monitor : {1, 2, 3}) Add(out, "MonitorLabel", MonitorLabel(monitor, displays));

    // What the Bug Report page names: statuses, session kinds, outcomes, terminations and crash dump problems.
    for (const char* status : {"new", "investigating", "awaiting_player_test", "fixed", "cannot_reproduce", "duplicate",
                               "not_a_bug", "closed"})
        if (const char* text = ReportStatusText(status)) Add(out, "ReportStatusText", cfb::TrValue(text));
    for (const LogRole role : {LogRole::kCurrentSession, LogRole::kLastGameplay, LogRole::kGameplay, LogRole::kLauncherOnly})
        if (const char* text = LogRoleText(role)) Add(out, "LogRoleText", cfb::TrValue(text));
    for (int i = 0; i <= int(SendOutcome::kDeleted); ++i) {
        Add(out, "SendOutcomeTitle", cfb::TrValue(SendOutcomeTitle(SendOutcome(i))));
        Add(out, "SendOutcomeAdvice", cfb::TrValue(SendOutcomeAdvice(SendOutcome(i))));
    }
    for (const Termination termination : {Termination::kCleanExit, Termination::kDeviceLost, Termination::kGpuAssertion,
                                          Termination::kOutOfMemory, Termination::kNativeException, Termination::kRuntimeFatal,
                                          Termination::kStartupFailure, Termination::kUnknown})
        Add(out, "TerminationText", cfb::TrValue(TerminationText(termination)));
    for (int i = 0; i <= int(DumpProblem::kChanged); ++i)
        Add(out, "DumpProblemText", cfb::TrValue(DumpProblemText(DumpProblem(i))));

    // The sidebar, the Friends and Lobby tabs in every presence and relation, and dates.
    for (const PageId page : kPageOrder) Add(out, "PageName", cfb::Tr(PageName(page)));
    for (const bool online : {false, true}) {
        for (const bool in_room : {false, true}) {
            OnlinePlayer player;
            player.online = online;
            player.in_room = in_room && online;
            Add(out, "FriendPresence", FriendPresence(player));
            Add(out, "FriendStatusOf", FriendStatusOf(player, "CUSA14836-1.00", "cfb").text);
        }
    }
    for (const char* section : {"Friends", "Incoming requests", "Outgoing requests"})
        Add(out, "FriendSectionTitle", FriendSectionTitle(section, 2));
    Add(out, "kFriendsOnlyByRequest", cfb::Tr(kFriendsOnlyByRequest));
    for (const LobbyRelation relation : {LobbyRelation::kNone, LobbyRelation::kPending, LobbyRelation::kFriend,
                                         LobbyRelation::kIncoming})
        if (const char* text = LobbyActionOf(relation).text) Add(out, "LobbyActionOf", cfb::Tr(text));
    Add(out, "kLobbyEmpty", cfb::Tr(kLobbyEmpty));
    Add(out, "kLobbyUnavailable", cfb::Tr(kLobbyUnavailable));
    for (const std::time_t when : {std::time_t(0), std::time_t(1767225600), std::time_t(1798761599)})
        Add(out, "LogDateText", LogDateText(when, true));
    return out;
}

} // namespace view_audit
