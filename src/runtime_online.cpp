// Online play for this process: the launcher's Online play setting (cfb.ini, CFB_* overrides), the profile's online
// identity, the game build and the gameplay configuration. With it on, runtime_np.c signs the initial user in and this
// layer answers Matching2, the P2P socket and the online score boards; with it off every import keeps its offline
// behaviour (runtime_services.c, runtime_extra.c).
extern "C" {
#include "runtime.h"
}

#include <cctype>
#include <cstdio>
#include <string>

#include "cfb_frame_rate.h"
#include "net/addr.h"
#include "net/identity.h"
#include "net/online_config.h"
#include "net/online_version.h"
#include "online_settings.h"
#include "runtime_online.h"

namespace cfb::online {
namespace {
Settings g_settings;
} // namespace

const Settings& settings() { return g_settings; }

} // namespace cfb::online

using namespace cfb;

extern "C" void runtime_online_configure(const char* settings_file, const char* user_dir, const char* build, int engine_hz,
                                         int dlc) {
    online::Settings& s = online::g_settings;
    s = online::Settings{};
    s.config = ReadOnlineConfig(settings_file ? settings_file : "");
    net::apply_environment(s.config);
    s.game = net::kOnlineGame;
    runtime_np_configure(0, 0, nullptr, 0);
    if (!s.config.enabled) {
        std::printf("Online: off\n");
        return;
    }
    if (!build || !*build) {
        std::printf("Online: not available for an unknown game build; playing offline\n");
        return;
    }
    if (const int requested = engine_hz > 0 ? engine_hz : frame_rate::kOnlineFps; !frame_rate::OnlineAllowed(requested)) {
        std::printf("Online: multiplayer requires 30 FPS; Frame rate is %d FPS, so the game plays offline. Choose "
                    "Gameplay > Frame rate > 30 FPS (Original) in the launcher and restart to play online\n",
                    requested);
        return;
    }
    s.identity = net::load_identity(user_dir ? user_dir : "user");
    if (!s.identity.ok()) {
        std::printf("Online: no online identity (%s); playing offline\n", s.identity.error.c_str());
        return;
    }
    s.build = build;
    s.engine_hz = engine_hz > 0 ? engine_hz : 30;
    s.dlc = dlc != 0;
    s.compat = net::compat_key(s.build, s.engine_hz, s.dlc);
    s.online_id = net::online_id(s.config.name, s.identity.account);
    s.enabled = true;
    uint32_t ip = net::default_route_ip();
    if (!ip) ip = 0x7f000001;
    runtime_np_configure(1, s.identity.account, s.online_id.c_str(), ip);
    runtime_np_set_pump(runtime_online_pump);
}

// Online is on only at 30 FPS; should the effective rate ever differ, the key carries it and the lobby refuses it.
extern "C" void runtime_online_start(int engine_hz) {
    online::Settings& s = online::g_settings;
    if (!s.enabled) return;
    const int actual = engine_hz > 0 ? engine_hz : 30;
    if (actual != s.engine_hz) {
        std::printf("Online: gameplay runs at %d FPS instead of the requested %d FPS; matching uses %d FPS\n", actual,
                    s.engine_hz, actual);
        s.engine_hz = actual;
        s.compat = net::compat_key(s.build, s.engine_hz, s.dlc);
    }
    online::start_presence();
    std::printf("Online: on as %s, build %s, gameplay %d FPS, DLC %s, protocol %d, lobby %s, UDP port %s, "
                "UPnP %s\n",
                s.online_id.c_str(), s.build.c_str(), s.engine_hz, s.dlc ? "on" : "off",
                net::kOnlineProtocolVersion, s.config.lobby.empty() ? "not set" : s.config.lobby.c_str(),
                s.config.udp_port ? std::to_string(s.config.udp_port).c_str() : "3658 or any free one",
                s.config.upnp ? "on" : "off");
}

extern "C" int runtime_online_active(void) { return online::g_settings.enabled ? 1 : 0; }

extern "C" void runtime_online_leave(void) {
    if (!online::g_settings.enabled) return;
    online::log_session_summary("exit");
    online::leave_for_exit();
}

extern "C" void runtime_online_pump(void) {
    if (online::g_settings.enabled) online::pump();
}

extern "C" uintptr_t runtime_online_resolve(const char* name) {
    if (!online::g_settings.enabled || !name) return 0;
    const char* symbol = runtime_symbol(name);
    if (!symbol) return 0;
    const std::string s(symbol);
    if (const uintptr_t f = online::matching2_export(s)) return f;
    if (const uintptr_t f = online::score_export(s)) return f;
    return online::p2p_export(s);
}
