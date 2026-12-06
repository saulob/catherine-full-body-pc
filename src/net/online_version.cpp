#include "net/online_version.h"

#include <cctype>
#include <fstream>

#ifndef CFB_PORT_VERSION
#error "CFB_PORT_VERSION comes from the CMake project VERSION"
#endif

namespace cfb::net {
#ifndef _WIN32
namespace {

std::string FirstLine(const char* path) {
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return line;
}

} // namespace
#endif

bool online_compatible(int remote_protocol) { return remote_protocol == kOnlineProtocolVersion; }

std::string compat_key(const std::string& build, int engine_hz, bool dlc) {
    std::string key;
    for (const char c : build) key += std::isalnum(static_cast<unsigned char>(c)) ? char(std::tolower(c)) : '-';
    return key + "-" + std::to_string(engine_hz > 0 ? engine_hz : 30) + (dlc ? "-dlc" : "-base");
}

const std::string& port_version() {
    static const std::string version = CFB_PORT_VERSION;
    return version;
}

std::string platform_name(bool windows, const std::string& dmi_vendor, const std::string& dmi_product) {
    if (windows) return "Windows";
    if (dmi_vendor == "Valve" && (dmi_product == "Jupiter" || dmi_product == "Galileo")) return "Steam Deck";
    return "Linux";
}

const std::string& host_platform() {
#ifdef _WIN32
    static const std::string platform = platform_name(true, "", "");
#else
    static const std::string platform =
        platform_name(false, FirstLine("/sys/class/dmi/id/sys_vendor"), FirstLine("/sys/class/dmi/id/product_name"));
#endif
    return platform;
}

std::string system_type_text(const std::string& platform, const std::string& version) {
    return version.empty() ? platform : platform + " \xC2\xB7 v" + version;
}

} // namespace cfb::net
