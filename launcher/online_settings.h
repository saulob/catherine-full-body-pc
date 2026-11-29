// The Online page's settings in cfb.ini, read the same way by the launcher and the game.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "net/online_config.h"

namespace trg {
class SettingsStore;
}

namespace cfb {

class LauncherSettings;

inline constexpr char kOnlineEnabledKey[] = "online_enabled";
inline constexpr char kOnlineNameKey[] = "online_name";
// The player chose to appear in the public Lobby (Online page, Lobby tab).
inline constexpr char kLobbyVisibleKey[] = "show_in_lobby";
inline constexpr char kOnlineUdpPortKey[] = "online_udp_port";
inline constexpr char kOnlineStunKey[] = "online_stun";
// The UDP port of the last Connection test finished with Online play on; 0: none since Online play was turned on.
inline constexpr char kConnectionTestPortKey[] = "online_connection_test_port";
// What that test measured (net::encode_connection_facts), so the Online page shows it after a restart.
inline constexpr char kConnectionTestResultKey[] = "online_connection_test_result";

// Kept by "Reset all settings": none of them is a display preference.
bool IsOnlineSetting(std::string_view key);
bool IsValidOnlineSetting(std::string_view key, std::string_view value);

// The saved values with the CFB_* environment overrides not applied (net::apply_environment does that). The lobby and
// UPnP have no saved setting: only CFB_ONLINE_SERVICE_URL and CFB_UPNP change them.
net::OnlineConfig ReadOnlineConfig(const std::filesystem::path& settings_file);
net::OnlineConfig OnlineConfigOf(const trg::SettingsStore& settings);

// A shown launcher's Online play switch decides for the launcher and the game it starts: CFB_ONLINE, a developer
// override for launches without the launcher, is removed from this process (and so from the game). True when it was set.
bool DropOnlineOverrideForLauncher();

// With Online play on, PLAY waits for a Connection test finished on the UDP port the game will use, whatever its
// result. Another port (online_udp_port or CFB_UDP_PORT) asks for a new test.
bool ConnectionTestNeeded(const trg::SettingsStore& settings, bool online_on, bool testing, uint16_t port);
// Saved at once: closing the launcher without Save keeps it.
bool RecordConnectionTest(LauncherSettings& settings, uint16_t port, const std::string& result);
// Online play off forgets the test (pending until Save), so turning it on again asks for a new one.
void ForgetConnectionTestWhenOff(trg::SettingsStore& settings, bool online_on);

} // namespace cfb
