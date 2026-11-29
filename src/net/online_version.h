// What a client tells the lobby about itself (docs/ONLINE.md): the online protocol that decides who can play together,
// and the port version and platform players see.
#pragma once

#include <string>

namespace cfb::net {

// Raise it when a change stops this build from playing with the previous one. Builds with the same value play together
// whatever their port version; a client that sends none (older builds) counts as 0 and is never compatible.
inline constexpr int kOnlineProtocolVersion = 1;

// The lobby's game key. Players meet only with the same online protocol and the same executable family (hello
// `compat`): both peers must run the same game code.
inline constexpr char kOnlineGame[] = "CatherineFullBody";

bool online_compatible(int remote_protocol);

// The game's lockstep has no version field, its pad records follow the engine tick, and DLC characters need their
// content on both PCs: players meet only with the same build, gameplay rate and DLC setting ("cusa14836-1-00-60-base").
std::string compat_key(const std::string& build, bool engine_60, bool dlc);

// The CMake project VERSION ("0.8.0").
const std::string& port_version();

// "Windows", "Linux", or "Steam Deck" when the DMI identity is Valve's Jupiter (LCD) or Galileo (OLED).
std::string platform_name(bool windows, const std::string& dmi_vendor, const std::string& dmi_product);
const std::string& host_platform();

// "Windows · v0.8.0"; the platform alone without a version.
std::string system_type_text(const std::string& platform, const std::string& version);

} // namespace cfb::net
