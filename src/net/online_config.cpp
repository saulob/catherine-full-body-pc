#include "net/online_config.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <utility>


#ifndef CFB_ONLINE_SERVICE_URL
#error "CFB_ONLINE_SERVICE_URL comes from CMake (empty for a build without online services)"
#endif

namespace cfb::net {
namespace {

const char* Env(const char* name) {
    const char* value = std::getenv(name);
    return value && *value ? value : nullptr;
}

std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
    return s.substr(start);
}

// The authority of a URL with this scheme: host[:port], nothing after it but an optional "/".
std::string_view Authority(std::string_view url, std::string_view scheme) {
    if (!url.starts_with(scheme)) return {};
    std::string_view rest = url.substr(scheme.size());
    if (rest.ends_with('/')) rest.remove_suffix(1);
    return rest;
}

bool ValidAuthority(std::string_view rest, bool need_dot) {
    if (rest.empty() || rest.size() > 253 || rest.front() == '.' || rest.front() == '-' || rest.front() == ':') return false;
    for (const char c : rest)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':')) return false;
    const size_t colon = rest.find(':');
    if (colon != std::string_view::npos) {
        const std::string_view port = rest.substr(colon + 1);
        if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string_view::npos) return false;
        const long value = std::strtol(std::string(port).c_str(), nullptr, 10);
        if (value < 1 || value > 65535) return false;
    }
    return !need_dot || rest.substr(0, colon).find('.') != std::string_view::npos;
}

std::string_view Host(std::string_view url) {
    for (const std::string_view scheme : {"https://", "http://", "wss://", "ws://"}) {
        if (!url.starts_with(scheme)) continue;
        std::string_view rest = url.substr(scheme.size());
        return rest.substr(0, std::min(rest.find_first_of(":/"), rest.size()));
    }
    return {};
}

} // namespace

const std::string& configured_service_url() {
    static const std::string url = [] {
        const std::string configured = CFB_ONLINE_SERVICE_URL;
        return valid_service_url(configured) && !obsolete_service_url(configured) ? configured : std::string();
    }();
    return url;
}

bool valid_service_url(std::string_view url, bool allow_loopback_http) {
    if (url.starts_with("https://")) return url.back() != '/' && ValidAuthority(Authority(url, "https://"), true);
    if (allow_loopback_http && url.starts_with("http://127.0.0.1:"))
        return url.back() != '/' && ValidAuthority(Authority(url, "http://"), true);
    return false;
}

bool obsolete_service_url(std::string_view url) {
    const std::string_view host = Host(url);
    return host == "cfb-reports.saulobenigno.workers.dev" || host == "cfb-lobby.saulobenigno.workers.dev" ||
           host == "cfb-online.saulobenigno.workers.dev";
}

std::string lobby_url_of(std::string_view service) {
    if (service.empty() || obsolete_service_url(service)) return {};
    if (service.starts_with("wss://") || service.starts_with("ws://")) return std::string(service);
    if (service.starts_with("https://")) {
        const std::string_view rest = Authority(service, "https://");
        return ValidAuthority(rest, false) ? "wss://" + std::string(rest) + "/" : std::string();
    }
    if (service.starts_with("http://")) {
        const std::string_view rest = Authority(service, "http://");
        return ValidAuthority(rest, false) ? "ws://" + std::string(rest) + "/" : std::string();
    }
    return {};
}

bool parse_bool(const std::string& value, bool fallback) {
    const std::string v = Trim(value);
    if (v == "1" || v == "on" || v == "true" || v == "yes") return true;
    if (v == "0" || v == "off" || v == "false" || v == "no") return false;
    return fallback;
}

void apply_environment(OnlineConfig& config) {
    if (const char* v = Env("CFB_ONLINE")) config.enabled = parse_bool(v, config.enabled);
    if (const char* v = Env("CFB_ONLINE_SERVICE_URL")) config.lobby = lobby_url_of(Trim(v));
    if (const char* v = Env("CFB_ONLINE_NAME")) config.name = v;
    if (const char* v = Env("CFB_UPNP")) config.upnp = parse_bool(v, config.upnp);
    if (const char* v = Env("CFB_UDP_PORT")) {
        const long port = std::strtol(v, nullptr, 10);
        if (port >= 0 && port <= 65535) config.udp_port = uint16_t(port);
    }
    if (const char* v = Env("CFB_STUN")) config.stun = v;
}

std::vector<std::pair<std::string, uint16_t>> stun_servers(const std::string& list) {
    std::vector<std::pair<std::string, uint16_t>> out;
    if (Trim(list) == "off") return out;
    size_t start = 0;
    while (start <= list.size()) {
        const size_t comma = list.find(',', start);
        const std::string item = Trim(list.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
        if (!item.empty()) {
            const size_t colon = item.rfind(':');
            uint16_t port = 3478;
            std::string host = item;
            if (colon != std::string::npos) {
                const long p = std::strtol(item.c_str() + colon + 1, nullptr, 10);
                host = item.substr(0, colon);
                if (p > 0 && p <= 65535) port = uint16_t(p);
            }
            if (!host.empty()) out.emplace_back(host, port);
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return out;
}

} // namespace cfb::net
