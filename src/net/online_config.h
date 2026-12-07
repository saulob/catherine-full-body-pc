// Online settings as the game and the launcher use them: cfb.ini values (launcher/online_settings.h) with the CFB_*
// environment overrides of docs/ONLINE.md applied on top.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cfb::net {

// The UDP port the game binds for its peer-to-peer socket; when it is taken (a second instance on this PC), the system
// picks a free one.
inline constexpr uint16_t kGameUdpPort = 3658;
inline constexpr char kDefaultStunServers[] = "stun.cloudflare.com:3478,stun.l.google.com:19302";
inline constexpr char kDefaultOnlineName[] = "Player";

// The one online service (server/online) this build was configured with, CMake's CFB_ONLINE_SERVICE_URL:
// "https://host[:port]", or empty when the build has none (no online play, no report is sent).
const std::string& configured_service_url();
// "https://host[:port]" with nothing after it; plain http only to 127.0.0.1 when `allow_loopback_http` (tests).
bool valid_service_url(std::string_view url, bool allow_loopback_http = false);
// The retired Workers (cfb-reports, cfb-lobby, cfb-online): never contacted by this build, whatever is configured.
bool obsolete_service_url(std::string_view url);
// The lobby WebSocket of a service origin: https://host -> wss://host/, http://127.0.0.1:p -> ws://127.0.0.1:p/; a
// ws:// or wss:// address is kept. Empty for anything else or an obsolete service.
std::string lobby_url_of(std::string_view service);

struct OnlineConfig {
    bool enabled = false;
    std::string lobby = lobby_url_of(configured_service_url());
    std::string name = kDefaultOnlineName; // as typed; net::online_name makes it the in-game id
    bool upnp = true;
    uint16_t udp_port = 0;       // 0: the game's port, or any free one
    std::string stun = kDefaultStunServers; // "" or "off": no STUN
    uint32_t bind_ip = 0; // never configurable: a test binds loopback so it needs no firewall rule
    bool lobby_visible = false; // the player chose to appear in the public Lobby
};

// CFB_ONLINE, CFB_ONLINE_NAME, CFB_UPNP, CFB_UDP_PORT and CFB_STUN, when set, replace the saved values (a shown
// launcher removes CFB_ONLINE first: its Online play switch decides, launcher/online_settings.h);
// CFB_ONLINE_SERVICE_URL (a development service, for example http://127.0.0.1:8790) replaces the lobby.
void apply_environment(OnlineConfig& config);

// "host:port" entries of a comma list; the port defaults to 3478.
std::vector<std::pair<std::string, uint16_t>> stun_servers(const std::string& list);

bool parse_bool(const std::string& value, bool fallback);

} // namespace cfb::net
