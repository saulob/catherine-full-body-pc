#include "file_browser.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <system_error>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "localization/ui_text.h"
#include "utf8.h"

namespace fs = std::filesystem;

namespace cfb {
namespace {

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

bool HasExtension(const fs::path& name, std::string_view extensions) {
    if (extensions.empty()) {
        return true;
    }
    const std::string own = Lower(Utf8(name.extension()));
    for (size_t at = 0;;) {
        const size_t end = extensions.find(';', at);
        if (own == Lower(std::string(extensions.substr(at, end == std::string_view::npos ? end : end - at)))) {
            return true;
        }
        if (end == std::string_view::npos) {
            return false;
        }
        at = end + 1;
    }
}

fs::path HomeFolder() {
    for (const char* variable : {"HOME", "USERPROFILE"}) {
        if (const char* value = std::getenv(variable); value && *value) {
            return PathFromUtf8(value);
        }
    }
    return {};
}

void AddIfFolder(std::vector<Place>& places, std::string label, const fs::path& path) {
    std::error_code ec;
    if (path.empty() || !fs::is_directory(path, ec)) {
        return;
    }
    for (const Place& place : places) {
        if (place.path == path) {
            return;
        }
    }
    places.push_back({std::move(label), path});
}

#ifndef _WIN32
void AddChildren(std::vector<Place>& places, const fs::path& parent) {
    std::error_code ec;
    std::vector<fs::path> children;
    for (fs::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_ec;
        if (it->is_directory(type_ec) && !Utf8(it->path().filename()).starts_with('.')) {
            children.push_back(it->path());
        }
    }
    std::sort(children.begin(), children.end());
    for (const fs::path& child : children) {
        AddIfFolder(places, Utf8(child.filename()), child);
    }
}
#endif

} // namespace

FolderListing ListFolder(const fs::path& folder, std::string_view extension, bool show_hidden) {
    FolderListing listing;
    listing.folder = folder;
    std::error_code ec;
    fs::directory_iterator it(folder, ec), end;
    if (ec) {
        return listing;
    }
    listing.readable = true;
    for (; it != end; it.increment(ec)) {
        if (ec) {
            break;
        }
        std::error_code type_ec;
        const fs::path name = it->path().filename();
        FolderEntry entry;
        entry.name = Utf8(name);
        if (entry.name.empty() || (!show_hidden && entry.name.front() == '.')) {
            continue;
        }
        entry.directory = it->is_directory(type_ec);
        if (!entry.directory) {
            if (!it->is_regular_file(type_ec) || !HasExtension(name, extension)) {
                continue;
            }
            const uintmax_t size = it->file_size(type_ec);
            entry.size = type_ec ? 0 : uint64_t(size);
        }
        listing.entries.push_back(std::move(entry));
    }
    std::sort(listing.entries.begin(), listing.entries.end(), [](const FolderEntry& a, const FolderEntry& b) {
        if (a.directory != b.directory) {
            return a.directory;
        }
        const std::string left = Lower(a.name), right = Lower(b.name);
        return left != right ? left < right : a.name < b.name;
    });
    return listing;
}

std::vector<Place> StandardPlaces(const fs::path& program_folder) {
    std::vector<Place> places;
    AddIfFolder(places, Tr("Program folder"), program_folder);
    const fs::path home = HomeFolder();
    if (!home.empty()) {
        AddIfFolder(places, Tr("Home"), home);
        for (const char* name : {"Downloads", "Desktop", "Documents"}) {
            AddIfFolder(places, Tr(name), home / name);
        }
    }
#ifndef _WIN32
    // SteamOS mounts the SD card at /run/media/<device>, other desktops at /run/media/<user>/<name> or /media/<user>.
    AddChildren(places, "/run/media");
    if (const char* user = std::getenv("USER"); user && *user) {
        AddChildren(places, fs::path("/run/media") / user);
        AddChildren(places, fs::path("/media") / user);
    }
    AddChildren(places, "/media");
    AddChildren(places, "/mnt");
    AddIfFolder(places, Tr("Computer"), "/");
#endif
    return places;
}

fs::path StartingFolder(const std::vector<Place>& places, std::string_view extension) {
    for (const Place& place : places) {
        const FolderListing listing = ListFolder(place.path, extension, false);
        for (const FolderEntry& entry : listing.entries) {
            if (!entry.directory) {
                return place.path;
            }
        }
    }
    return places.empty() ? fs::current_path() : places.front().path;
}

void AddShadPs4Places(std::vector<Place>& places) {
    const fs::path home = HomeFolder();
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data) {
        AddIfFolder(places, "shadPS4", PathFromUtf8(data) / "shadPS4");
    }
    if (!home.empty()) {
        AddIfFolder(places, "shadPS4", home / ".local" / "share" / "shadPS4");
        AddIfFolder(places, "shadPS4 (Flatpak)", home / ".var" / "app" / "net.shadps4.shadPS4" / "data" / "shadPS4");
    }
}

std::string FormatSize(uint64_t bytes) {
    char text[32];
    constexpr double kKilo = 1024.0;
    if (bytes >= (1ull << 30)) {
        std::snprintf(text, sizeof(text), "%.1f GB", double(bytes) / (kKilo * kKilo * kKilo));
    } else if (bytes >= (1ull << 20)) {
        std::snprintf(text, sizeof(text), "%.1f MB", double(bytes) / (kKilo * kKilo));
    } else {
        std::snprintf(text, sizeof(text), "%llu KB", static_cast<unsigned long long>((bytes + 1023) / 1024));
    }
    return text;
}

std::string_view FileChooserPreference() {
    const char* value = std::getenv("CFB_FILE_CHOOSER");
    const std::string text = Lower(value ? value : "");
    return text == "builtin" ? "builtin" : text == "native" ? "native" : "";
}

bool GamescopeSession(const char* wayland_display, const char* current_desktop) {
    if (wayland_display && *wayland_display) {
        return true;
    }
    return current_desktop && std::string_view(current_desktop).find("gamescope") != std::string_view::npos;
}

bool InGamescopeSession() {
    return GamescopeSession(std::getenv("GAMESCOPE_WAYLAND_DISPLAY"), std::getenv("XDG_CURRENT_DESKTOP"));
}

bool HasDesktopDialog([[maybe_unused]] const char* path_env) {
#ifdef _WIN32
    return false;
#else
    if (!path_env || !*path_env) {
        return false;
    }
    const std::string_view dirs(path_env);
    for (size_t start = 0; start <= dirs.size();) {
        const size_t colon = dirs.find(':', start);
        const std::string_view dir =
            colon == std::string_view::npos ? dirs.substr(start) : dirs.substr(start, colon - start);
        if (!dir.empty()) {
            const fs::path base(dir);
            for (const char* tool : {"zenity", "kdialog"}) {
                const fs::path candidate = base / tool;
                struct stat st {};
                if (stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
                    access(candidate.c_str(), X_OK) == 0) {
                    return true;
                }
            }
        }
        if (colon == std::string_view::npos) {
            break;
        }
        start = colon + 1;
    }
    return false;
#endif
}

bool UseBuiltInChooser() {
#ifdef _WIN32
    return false;
#else
    const std::string_view preference = FileChooserPreference();
    if (!preference.empty()) {
        return preference == "builtin";
    }
    // A desktop dialog under Gamescope is not usable with a controller.
    if (InGamescopeSession()) {
        return true;
    }
    return !HasDesktopDialog(std::getenv("PATH"));
#endif
}

} // namespace cfb
