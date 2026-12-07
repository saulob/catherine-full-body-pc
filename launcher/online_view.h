// What the Online page shows, apart from drawing it: its tabs and sections, the connection status, friends and the
// players the public Lobby lists.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "net/connection_test.h"
#include "net/json.h"

namespace cfb {

// The launcher's own lobby link.
enum class OnlineLink { kOff, kConnecting, kUp, kUnreachable };

enum class OnlineSection {
    kOnlinePlay,
    kTabs,
    kStatusLine,
    kFriendRequests,
    kOnlineName,
    kFriendCode,
    kConnectionTest,
    kFriends,
    kLobbyVisibility,
    kLobbyPlayers
};

enum class OnlineTab { kSettings, kFriends, kLobby };
inline constexpr OnlineTab kOnlineTabs[] = {OnlineTab::kSettings, OnlineTab::kFriends, OnlineTab::kLobby};
const char* OnlineTabLabel(OnlineTab tab);

// With online play off only its switch is shown; on, the tabs and the sections of the selected one follow it. The
// Lobby's players are listed only to a player shown in it.
std::vector<OnlineSection> OnlinePageSections(bool on, OnlineTab tab, size_t friend_requests, bool lobby_visible);

inline constexpr char kConnectionTestRequired[] = "Run the Connection test on the Online page before playing online.";

// Online play on with a Frame rate above 30 FPS: the game starts offline, so the page says why and PLAY needs no
// Connection test. Null when there is nothing to say.
const char* OnlineFrameRateNotice(bool online_on, int engine_hz);

// What the Online page says about the connection: the Lobby row is the launcher's link as it is now; Public, Direct,
// Router and Relay come from the last finished Connection test, never assumed.
enum class ConnectionState { kOffline, kConnecting, kConnected, kLimited, kNotReady };
const char* ConnectionStateText(ConnectionState state);

struct ConnectionStatusRow {
    std::string label;
    net::ConnectionReport::Mark mark = net::ConnectionReport::Mark::kNote;
    const char* status = ""; // Ready, Limited, Not ready, Connecting or Not tested
    std::string text;
};

struct ConnectionStatus {
    ConnectionState state = ConnectionState::kOffline;
    std::string headline;
    std::vector<ConnectionStatusRow> rows;
    bool tested = false;
};

// `last_test` is null when no test has finished with Online play on.
ConnectionStatus ConnectionStatusOf(bool online_on, OnlineLink link, const net::ConnectionFacts* last_test, bool testing);
// "Tested just now", "Tested 5 min ago", "Tested 3 h ago", "Tested 2 days ago".
std::string TestedAgoText(int64_t seconds);
// Under the running Connection test on Windows, whose firewall may ask about the multiplayer port's first use; none
// elsewhere.
const char* ConnectionTestRunningNote(bool windows);

// How the Connection test section is drawn: while PLAY waits for the test it is a panel with the Run test button as the
// primary action; otherwise the plain row.
struct ConnectionTestLook {
    bool panel = false;
    bool primary_button = false;
    const char* required_text = nullptr;
};
ConnectionTestLook ConnectionTestLookOf(bool required);

// The panel's border and tint, 0 to 1, for the seconds since a blocked PLAY pointed at it: a few soft pulses that fade
// out; 0 before and after.
inline constexpr double kConnectionTestEmphasisSeconds = 2.5;
float ConnectionTestEmphasis(double seconds_since_blocked);

// The launcher asks whether PLAY may start every frame to grey its button, and once more when PLAY is pressed.
class PlayAttemptDetector {
public:
    bool Pressed(int frame) {
        const bool again = frame == last_frame_;
        last_frame_ = frame;
        return again;
    }

private:
    int last_frame_ = -1;
};

struct OnlinePlayer {
    std::string account; // names the player in lobby requests; never shown
    std::string name;
    bool online = false;
    bool in_room = false;
    // What the friend's own client advertised while online; empty or 0 when it did not say.
    std::string platform;
    std::string version;
    int online_protocol = 0;
    std::string build;  // the friend's game build ("CUSA14836-1.00")
    std::string compat; // its executable family: who plays together
};

// The rows of friends.list "friends" or friends.requests "incoming"/"outgoing".
std::vector<OnlinePlayer> ReadOnlinePlayers(const net::Json& rows);
const char* FriendPresence(const OnlinePlayer& player);

// The Friends tab's headings with their counts: "Friends (2)", "Incoming requests (1)", "Outgoing requests (0)".
std::string FriendSectionTitle(const char* section, size_t count);
inline constexpr char kFriendsOnlyByRequest[] =
    "Players you meet online are not your friends until one sends a friend request and the other accepts it.";

// The line under a friend's name: "Online, in a room · Windows · v0.8.0", and whether to add "Incompatible": online on
// another executable family than `local_compat` (or, when either side did not say, another build than `local_build`),
// or in a room of another online protocol.
struct FriendStatus {
    std::string text;
    bool incompatible = false;
};
FriendStatus FriendStatusOf(const OnlinePlayer& player, const std::string& local_build, const std::string& local_compat);

// What the lobby says this player is to the one reading the list.
enum class LobbyRelation { kNone, kPending, kFriend, kIncoming };

// A row of lobby.list "players": the handle, the shown name, the version and the relation. Platform, compat and
// online_protocol are read when a lobby sends them; empty or 0 otherwise.
struct LobbyPlayer {
    std::string player; // the handle of this listing; never shown
    std::string name;
    std::string version;
    LobbyRelation relation = LobbyRelation::kNone;
    std::string platform;
    std::string compat;
    int online_protocol = 0;
};

// Requests to answer first, then pending, friends and everyone else, by name within each.
void SortLobbyPlayers(std::vector<LobbyPlayer>& players);
// The rows of lobby.list "players", sorted; a row without a handle or a name is left out.
std::vector<LobbyPlayer> ReadLobbyPlayers(const net::Json& rows);
std::string LobbyVersionLabel(const LobbyPlayer& player);
std::string LobbyUpdatedText(int minutes);

// The line under a listed player's name: "v0.8.0 · Windows" ("Version unknown" without one); "Incompatible" for another
// executable family or online protocol when the lobby says; "Other version" for another port version than
// `local_version` (informative: the online protocol and the family decide who plays together).
struct LobbyStatus {
    std::string text;
    bool incompatible = false;
    bool other_version = false;
};
LobbyStatus LobbyStatusOf(const LobbyPlayer& player, const std::string& local_compat, const std::string& local_version);

struct LobbyAction {
    const char* text = nullptr;
    bool enabled = false;
    bool primary = false;
    bool decline = false; // Decline sits beside it
};
LobbyAction LobbyActionOf(LobbyRelation relation);

// What the Lobby list area shows: its rows, or a line instead of them.
enum class LobbyListState { kRows, kConnecting, kUnavailable, kEmpty };
LobbyListState LobbyListStateOf(OnlineLink link, bool fetched, bool problem, size_t rows);
inline constexpr char kLobbyEmpty[] = "No players are currently visible in the Lobby.";
inline constexpr char kLobbyUnavailable[] = "The Lobby is not available right now.";

// When the Lobby list is read: rarely by itself, at once for a friend event or the button, one read at a time.
class LobbyRefresh {
public:
    static constexpr double kAutoSeconds = 300.0;
    // The lobby gives back one read every 5 s.
    static constexpr double kManualGapSeconds = 5.0;
    static constexpr double kRetrySeconds = 30.0;

    bool active() const { return active_; }
    bool Due(double now) const { return !active_ && now >= next_; }
    void Start(double now) {
        active_ = true;
        started_ = now;
        next_ = now + kAutoSeconds;
    }
    void Finish() { active_ = false; }
    void Fail(double now) {
        active_ = false;
        next_ = next_ < now + kRetrySeconds ? next_ : now + kRetrySeconds;
    }
    void Soon(double now) { next_ = now; }
    bool Manual(double now) {
        if (active_ || now - started_ < kManualGapSeconds) return false;
        next_ = now;
        return true;
    }
    void Reset() {
        active_ = false;
        next_ = 0;
    }

private:
    bool active_ = false;
    double next_ = 0;
    double started_ = -1e9;
};

} // namespace cfb
