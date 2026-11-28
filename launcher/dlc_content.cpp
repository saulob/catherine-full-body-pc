#include <cstdio>

#include "cfb_launcher.h"
#include "game_files.h"
#include "settings.h"
#include "utf8.h"

extern "C" int cfb_dlc_content(const char* settings_file, const char* image_dir) {
    using namespace cfb;
    bool enabled = false;
    if (settings_file && *settings_file) {
        enabled = LauncherSettings(PathFromUtf8(settings_file)).GetBool(kEnableDlcContentKey, false);
    }
    std::printf("DLC content: %s\n", enabled ? "enabled" : "disabled");
    if (!enabled) {
        return 0;
    }
    const GameBuild* build = BuildOfImageDir(image_dir);
    if (!build || !HasBuiltinAddons(*build)) {
        std::printf("DLC content: not exposed: %s\n",
                    build ? "this build's archives are not verified to hold it" : "not a supported game build");
        return 0;
    }
    return 1;
}
