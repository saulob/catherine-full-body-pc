// The launcher itself (cfb_launcher_run) on SDL's dummy video driver, driven by keyboard and mouse events through its
// Install menu, the choosers and the installer. No window, no audio, no network. A successful install needs the local
// executable, modules and metadata in game/prepared; its archives are placeholders.
#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "cfb_launcher.h"
#include "crypto.h"
#include "game_files.h"
#include "game_profile.h"
#include "install_source.h"
#include "support/synthetic_pkg.h"
#include "support/test_isolation.h"
#include "trg/platform.h"
#include "utf8.h"

using namespace cfb;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

namespace {

int g_checks = 0;
std::vector<std::string> g_failures;  // printed once stdout is the console again

#define CHECK(condition)                                                                                        \
    do {                                                                                                        \
        ++g_checks;                                                                                             \
        if (!(condition)) g_failures.push_back("FAIL line " + std::to_string(__LINE__) + ": " #condition);     \
    } while (0)

constexpr auto kStepLimit = std::chrono::seconds(30);
constexpr auto kInstallLimit = std::chrono::seconds(90);
constexpr auto kRunLimit = std::chrono::seconds(240);

#ifdef _WIN32
struct Chooser {
    std::string pick;                // what the player picks next; empty cancels
    std::vector<std::string> calls;  // one line per dialog that was opened
};

Chooser g_chooser;
#endif

} // namespace

#ifdef _WIN32
// Windows' dialogs open real windows: launcher.cpp is built into this test with these names in their place.
namespace trg {

std::string CfbTestBrowseForFile(const std::string& title, const std::vector<FileFilter>& filters) {
    g_chooser.calls.push_back("file " + title + " " + (filters.empty() ? std::string() : filters.front().patterns));
    return g_chooser.pick;
}

std::string CfbTestBrowseForFolder(const std::string& title) {
    g_chooser.calls.push_back("folder " + title);
    return g_chooser.pick;
}

void CfbTestOpenInFileManager(const std::string&) {}

} // namespace trg
#endif

namespace {

std::string ReadText(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

Bytes ReadBytes(const fs::path& path) {
    const std::string text = ReadText(path);
    return {text.begin(), text.end()};
}

void WriteBytes(const fs::path& path, const Bytes& data) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}

void WriteText(const fs::path& path, const std::string& text) { WriteBytes(path, Bytes(text.begin(), text.end())); }

bool Has(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }

size_t Count(const std::string& text, const std::string& needle) {
    size_t count = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) ++count;
    return count;
}

void SetVariable(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    if (value.empty()) {
        unsetenv(name);
    } else {
        setenv(name, value.c_str(), 1);
    }
#endif
}

std::string GenericName(const fs::path& relative) {
    const std::u8string text = relative.generic_u8string();
    return {text.begin(), text.end()};
}

// Every file below `root` with its SHA-256.
std::map<std::string, std::string> Snapshot(const fs::path& root) {
    std::map<std::string, std::string> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const Bytes data = ReadBytes(it->path());
        uint8_t digest[32];
        crypto::Sha256(data.data(), data.size(), digest);
        files[Utf8(it->path().lexically_relative(root))] = std::string(reinterpret_cast<const char*>(digest), 32);
    }
    return files;
}

// The launcher's chooser, seen from the player's side: Windows' dialogs are stood in for above, Linux runs the real
// TRG code against zenity, kdialog and xdg-open scripts first on PATH.
class Dialogs {
public:
    explicit Dialogs(const fs::path& base) {
#ifdef _WIN32
        static_cast<void>(base);
#else
        log_ = base / "dialogs.txt";
        const fs::path bin = base / "bin";
        const std::string head = "#!/bin/sh\nprintf '%s\\n' \"$(basename \"$0\") $*\" >>\"$CFB_FAKE_LOG\"\n";
        const std::string answer = "[ -n \"$CFB_FAKE_PICK\" ] || exit 1\nprintf '%s\\n' \"$CFB_FAKE_PICK\"\n";
        WriteText(bin / "zenity", head + "[ -z \"$CFB_FAKE_NO_ZENITY\" ] || exit 127\n" + answer);
        WriteText(bin / "kdialog", head + answer);
        WriteText(bin / "xdg-open", "#!/bin/sh\nexit 0\n");
        std::error_code ec;
        for (const char* name : {"zenity", "kdialog", "xdg-open"}) {
            fs::permissions(bin / name, fs::perms::owner_all, ec);
        }
        const char* path = std::getenv("PATH");
        SetVariable("PATH", bin.string() + ":" + (path ? path : "/usr/bin:/bin"));
        SetVariable("CFB_FAKE_LOG", log_.string());
#endif
    }

    void Answer(const std::string& pick) {
#ifdef _WIN32
        g_chooser = {pick, {}};
#else
        SetVariable("CFB_FAKE_PICK", pick);
        std::error_code ec;
        fs::remove(log_, ec);
#endif
    }

    std::vector<std::string> Calls() const {
#ifdef _WIN32
        return g_chooser.calls;
#else
        std::vector<std::string> calls;
        std::ifstream in(log_);
        for (std::string line; std::getline(in, line);) calls.push_back(line);
        return calls;
#endif
    }

    // One dialog of the kind the source needs, with its title and, for a file, the PKG filter.
    bool Opened(InstallSource source, const char* program = "zenity") const {
        const std::vector<std::string> calls = Calls();
        if (calls.empty()) return false;
        const std::string& call = calls.back();
        const std::string title = InstallSourceTitle(source);
#ifdef _WIN32
        static_cast<void>(program);
        return calls.size() == 1 &&
               call == (source == InstallSource::kFolder ? "folder " + title : "file " + title + " *.pkg");
#else
        const std::string name = program;
        const bool folder = source == InstallSource::kFolder;
        const std::string mode = name == "zenity" ? (folder ? "--directory" : "*.pkg")
                                                  : (folder ? "--getexistingdirectory" : "--getopenfilename");
        return calls.size() == (name == "zenity" ? 1u : 2u) && call.rfind(name + " ", 0) == 0 && Has(call, title) &&
               Has(call, mode);
#endif
    }

#ifndef _WIN32
private:
    fs::path log_;
#endif
};

// Sends the player's input to the running launcher and looks at what it drew, from the launcher's own thread.
class Driver {
public:
    Driver(std::thread::id launcher, fs::path log) : launcher_(launcher), log_(std::move(log)) {}

    bool failed() const { return failed_; }
    std::string Log() const { return ReadText(log_); }

    bool WaitFor(const std::function<bool()>& done, std::chrono::seconds limit = kStepLimit) {
        const auto deadline = std::chrono::steady_clock::now() + limit;
        while (!failed_ && std::chrono::steady_clock::now() < deadline) {
            bool met = false;
            OnLauncher([&] { met = done(); });
            if (met) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    // Only the first step that fails is reported: the ones after it depend on it.
    void Expect(bool met, const char* what) {
        ++g_checks;
        if (met || failed_) return;
        failed_ = true;
        std::string focus = "nothing";
        int popups = 0;
        OnLauncher([&] {
            const ImGuiContext& g = *ImGui::GetCurrentContext();
            if (g.NavWindow) focus = g.NavWindow->Name;
            popups = g.OpenPopupStack.Size;
        });
        g_failures.push_back(std::string("FAIL launcher step: ") + what + " (focus in " + focus + ", " +
                             std::to_string(popups) + " pop-ups open)");
    }

    void Frames(int count) {
        int start = -1;
        Expect(WaitFor([&] {
                   if (start < 0) start = ImGui::GetFrameCount();
                   return ImGui::GetFrameCount() >= start + count;
               }),
               "the launcher keeps drawing");
    }

    // Pressed and released together: Dear ImGui takes the release one frame later, so a slow frame cannot hold the key
    // long enough to repeat it.
    void Key(SDL_Keycode key, SDL_Scancode scancode) {
        OnLauncher([&] {
            for (const bool down : {true, false}) {
                SDL_Event event{};
                event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                event.key.windowID = Window();
                event.key.key = key;
                event.key.scancode = scancode;
                event.key.down = down;
                SDL_PushEvent(&event);
            }
        });
        Frames(6);
    }
    void Tab() { Key(SDLK_TAB, SDL_SCANCODE_TAB); }
    void Space() { Key(SDLK_SPACE, SDL_SCANCODE_SPACE); }
    void Up() { Key(SDLK_UP, SDL_SCANCODE_UP); }
    void Down() { Key(SDLK_DOWN, SDL_SCANCODE_DOWN); }
    void Escape() { Key(SDLK_ESCAPE, SDL_SCANCODE_ESCAPE); }

    void Click(ImVec2 at) {
        OnLauncher([&] {
            SDL_Event event{};
            event.type = SDL_EVENT_MOUSE_MOTION;
            event.motion.windowID = Window();
            event.motion.x = at.x;
            event.motion.y = at.y;
            SDL_PushEvent(&event);
        });
        Frames(3);
        for (const bool down : {true, false}) {
            OnLauncher([&] {
                SDL_Event event{};
                event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
                event.button.windowID = Window();
                event.button.button = SDL_BUTTON_LEFT;
                event.button.down = down;
                event.button.x = at.x;
                event.button.y = at.y;
                SDL_PushEvent(&event);
            });
            Frames(3);
        }
    }

    // Install or Reinstall is the first control of the Play page; focus starts from an empty corner of the page.
    void OpenInstallMenu() {
        ImVec2 corner;
        Expect(WaitFor([&] {
                   const ImGuiWindow* body = ShownWindow("##page_body");
                   if (!body || ImGui::GetFrameCount() < 30) return false;
                   corner = ImVec2(body->Pos.x + 4.0f, body->Pos.y + body->Size.y - 4.0f);
                   return true;
               }),
               "the Play page is drawn on the dummy video driver");
        Click(corner);
        // Space only on that button: the page's other controls change settings or open folders.
        bool found = false;
        for (int step = 0; step < 12 && !found && !failed_; ++step) {
            Tab();
            OnLauncher([&] { found = IsInstallButton(ImGui::GetCurrentContext()->NavId); });
        }
        Expect(found, "Install or Reinstall is reachable by keyboard");
        if (found) Space();
        Expect(WaitFor([] { return Popup() != nullptr; }), "Install or Reinstall opens its menu");
    }

    // Both entries are reached by keyboard before one is chosen.
    void Choose(InstallSource source) {
        const auto focused = [this](InstallSource entry) {
            bool met = false;
            OnLauncher([&] {
                ImGuiWindow* popup = Popup();
                met = popup && ImGui::GetCurrentContext()->NavId == popup->GetID(InstallSourceLabel(entry));
            });
            return met;
        };
        Expect(focused(InstallSource::kPackage), "the menu starts on From PKG file...");
        Down();
        Expect(focused(InstallSource::kFolder), "the menu holds From extracted folder...");
        if (source == InstallSource::kPackage) {
            Up();
            Expect(focused(InstallSource::kPackage), "the menu goes back to From PKG file...");
        }
        Space();
    }

    void CloseMenu() {
        Escape();
        Expect(WaitFor([] { return Popup() == nullptr; }), "Escape closes the menu");
    }

    void WaitForLog(const std::string& needle, size_t times = 1) {
        Expect(WaitFor([&] { return Count(Log(), needle) >= times; }, kInstallLimit), needle.c_str());
    }

    // The launcher's own chooser: moves down its list until the entry has the focus, then presses it.
    void PickEntry(const std::string& label) {
        for (int step = 0; step < 40; ++step) {
            bool found = false;
            OnLauncher([&] {
                const ImGuiWindow* list = ShownWindow("/files_");
                for (int i = 0; list && i < 64; ++i) {
                    const ImGuiID id = ImHashStr(label.c_str(), 0, ImHashData(&i, sizeof(i), list->ID));
                    found = found || ImGui::GetCurrentContext()->NavId == id;
                }
            });
            if (found) {
                Space();
                return;
            }
            Down();
        }
        Expect(false, label.c_str());
    }

    void WaitForChooser(InstallSource source) {
        Expect(WaitFor([&] {
                   const ImGuiWindow* window = Popup();
                   return window && Has(window->Name, InstallSourceTitle(source));
               }),
               "the launcher's own chooser opens");
        Frames(5);
    }

    void PressSelectThisFolder() {
        ImVec2 corner;
        OnLauncher([&] {
            if (const ImGuiWindow* window = Popup()) {
                corner = ImVec2(window->Pos.x + window->Size.x - 5.0f, window->Pos.y + window->Size.y - 5.0f);
            }
        });
        Click(corner);
        for (int step = 0; step < 20; ++step) {
            bool found = false;
            OnLauncher([&] {
                ImGuiWindow* window = Popup();
                found = window && ImGui::GetCurrentContext()->NavId == window->GetID("Select this folder");
            });
            if (found) {
                Space();
                return;
            }
            Tab();
        }
        Expect(false, "Select this folder is reachable");
    }

    static ImGuiWindow* Popup() {
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        if (g.OpenPopupStack.empty()) return nullptr;
        ImGuiWindow* window = g.OpenPopupStack.back().Window;
        return window && (window->Active || window->WasActive) ? window : nullptr;
    }

    // Runs between two frames, while the launcher pumps its events.
    void OnLauncher(const std::function<void()>& action) {
        struct Call {
            const std::function<void()>* action;
            std::thread::id launcher;
        } call{&action, launcher_};
        if (!SDL_WasInit(SDL_INIT_EVENTS)) return;
        SDL_RunOnMainThread(
            [](void* data) {
                const Call& pending = *static_cast<Call*>(data);
                if (std::this_thread::get_id() == pending.launcher && ImGui::GetCurrentContext()) (*pending.action)();
            },
            &call, true);
    }

private:
    // The button sits in one of TRG's row tables, which are on the page body's ID stack.
    static bool IsInstallButton(ImGuiID focused) {
        const ImGuiWindow* body = ShownWindow("##page_body");
        if (!body) return false;
        for (int table = 0; table < 4; ++table) {
            const ImGuiID rows = ImHashStr(("##rows" + std::to_string(table)).c_str(), 0, body->ID);
            for (const char* label : {"Install game...", "Reinstall game..."}) {
                if (focused == ImHashStr(label, 0, rows)) return true;
            }
        }
        return false;
    }

    static ImGuiWindow* ShownWindow(const char* part) {
        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
            if ((window->Active || window->WasActive) && Has(window->Name, part)) return window;
        }
        return nullptr;
    }

    static SDL_WindowID Window() {
        int count = 0;
        SDL_Window** windows = SDL_GetWindows(&count);
        const SDL_WindowID id = windows && count > 0 ? SDL_GetWindowID(windows[0]) : 0;
        SDL_free(windows);
        return id;
    }

    std::thread::id launcher_;
    fs::path log_;
    std::atomic<bool> failed_{false};
};

// The launcher prints to stdout: it goes to a file while the launcher runs.
class CapturedOutput {
public:
    explicit CapturedOutput(const fs::path& file) {
        std::fflush(stdout);
#ifdef _WIN32
        saved_ = _dup(_fileno(stdout));
        if (FILE* out = _wfopen(file.c_str(), L"wb")) {
            _dup2(_fileno(out), _fileno(stdout));
            std::fclose(out);
        }
#else
        saved_ = dup(fileno(stdout));
        if (FILE* out = std::fopen(file.c_str(), "wb")) {
            dup2(fileno(out), fileno(stdout));
            std::fclose(out);
        }
#endif
    }
    ~CapturedOutput() {
        std::fflush(stdout);
#ifdef _WIN32
        _dup2(saved_, _fileno(stdout));
        _close(saved_);
#else
        dup2(saved_, fileno(stdout));
        close(saved_);
#endif
    }
    CapturedOutput(const CapturedOutput&) = delete;
    CapturedOutput& operator=(const CapturedOutput&) = delete;

private:
    int saved_ = -1;
};

struct Instance {
    fs::path root, app0, image, user, logs;
    int runs = 0;
};

Instance MakeInstance(const fs::path& base, const char* name) {
    Instance instance;
    instance.root = base / name;
    instance.app0 = instance.root / "game" / "prepared" / "CUSA14836-1.00";
    instance.image = instance.root / "game" / "image" / "CUSA14836-1.00";
    instance.user = instance.root / "user";
    instance.logs = instance.root / "logs";
    std::error_code ec;
    fs::create_directories(instance.logs, ec);
    WriteText(instance.user / "cfb.ini", "vsync = 0\nskip_intro = 1\n");
    WriteText(instance.user / "savedata" / "CUSA14836" / "SAVE0000" / "data.bin", "the player's save");
    return instance;
}

void CheckPlayerData(const Instance& instance) {
    const std::string settings = ReadText(instance.user / "cfb.ini");
    CHECK(Has(settings, "vsync = 0") && Has(settings, "skip_intro = 1"));
    CHECK(ReadText(instance.user / "savedata" / "CUSA14836" / "SAVE0000" / "data.bin") == "the player's save");
}

bool NothingInstalled(const Instance& instance) {
    std::error_code ec;
    return !fs::exists(instance.app0, ec) && !fs::exists(instance.image, ec);
}

// One launch of the real launcher; `script` plays it, then the window is closed. Returns the launcher's output, or
// nothing when a step of the script failed: what the script was meant to produce is then not checked.
std::optional<std::string> RunLauncher(Instance& instance, const std::function<void(Driver&)>& script) {
    const fs::path log = instance.root / ("launcher-" + std::to_string(++instance.runs) + ".txt");
    const std::string app0 = Utf8(instance.app0), image = Utf8(instance.image), user = Utf8(instance.user),
                      logs = Utf8(instance.logs);
    CfbLauncherConfig config{};
    config.app0 = app0.c_str();
    config.image_dir = image.c_str();
    config.user_dir = user.c_str();
    config.logs_dir = logs.c_str();
    config.force_show = 1;
    config.launcher_renderer = "software";

    Driver driver(std::this_thread::get_id(), log);
    std::atomic<bool> closed{false};
    CfbLauncherResult result = CFB_LAUNCHER_BLOCKED;
    {
        const CapturedOutput captured(log);
        std::thread player([&] {
            script(driver);
            const auto deadline = std::chrono::steady_clock::now() + kRunLimit;
            while (!closed) {
                if (std::chrono::steady_clock::now() > deadline) {
                    std::fprintf(stderr, "FAIL the launcher did not close\n");
                    std::_Exit(3);
                }
                SDL_Event quit{};
                quit.type = SDL_EVENT_QUIT;
                SDL_PushEvent(&quit);
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        });
        result = cfb_launcher_run(&config);
        closed = true;
        player.join();
    }
    const std::string output = ReadText(log);
    CHECK(result == CFB_LAUNCHER_QUIT);
    CHECK(!Has(output, "could not open its window"));
    if (driver.failed()) {
        std::printf("--- launcher output (%s) ---\n%s\n", Utf8(log.filename()).c_str(),
                    output.substr(output.size() > 4000 ? output.size() - 4000 : 0).c_str());
        return std::nullopt;
    }
    return output;
}

// The menu, both choosers cancelled and Escape: nothing is installed or changed.
void TestMenuAndCancel(const fs::path& base, Dialogs& dialogs) {
    Instance instance = MakeInstance(base, "cancel");
    dialogs.Answer("");
    const auto output = RunLauncher(instance, [&](Driver& driver) {
        driver.OpenInstallMenu();
        driver.CloseMenu();
        driver.Expect(dialogs.Calls().empty(), "closing the menu opens no dialog");
        for (const InstallSource source : {InstallSource::kPackage, InstallSource::kFolder}) {
            driver.OnLauncher([&] { dialogs.Answer(""); });
            driver.OpenInstallMenu();
            driver.Choose(source);
            driver.Expect(driver.WaitFor([&] { return !dialogs.Calls().empty(); }), "the source's dialog opens");
            driver.Frames(20);
            driver.Expect(dialogs.Opened(source), "the dialog of the chosen source, once");
        }
    });
    if (!output) return;
    CHECK(!Has(*output, "installing the game from") && !Has(*output, "game install"));
    CHECK(NothingInstalled(instance));
    CheckPlayerData(instance);
}

// A refused choice reaches the installer through the launcher and leaves everything as it was.
void TestRefused(const fs::path& base, Dialogs& dialogs, const char* name, InstallSource source, const fs::path& pick,
                 const std::string& title) {
    Instance instance = MakeInstance(base, name);
    std::error_code ec;
    const bool file = fs::is_regular_file(pick, ec);
    const std::string before = file ? ReadText(pick) : std::string();
    dialogs.Answer(Utf8(pick));
    const auto output = RunLauncher(instance, [&](Driver& driver) {
        driver.OpenInstallMenu();
        driver.Choose(source);
        driver.WaitForLog("game install failed: " + title);
        driver.Frames(5);
        driver.Expect(dialogs.Opened(source), "the dialog of the chosen source, once");
    });
    if (!output) return;
    CHECK(Has(*output, "installing the game from " + Utf8(pick)));
    CHECK(!Has(*output, "game installed"));
    CHECK(NothingInstalled(instance));
    CHECK(file ? ReadText(pick) == before : fs::is_empty(pick, ec));
    CheckPlayerData(instance);
}

struct Fixture {
    fs::path folder, package;
    std::map<std::string, std::string> files;
    Bytes package_bytes;
};

// The local build's executable, modules and metadata with placeholders for the archives: the installer's real build
// checks accept it. False without the local game.
bool MakeFixture(const fs::path& base, Fixture& fixture) {
    const fs::path local = PathFromUtf8(CFB_SOURCE_DIR) / "game" / "prepared" / "CUSA14836-1.00";
    const GameBuild& build = SupportedBuilds()[0];
    std::error_code ec;
    if (!fs::is_regular_file(local / "eboot.bin", ec)) return false;
    synthetic_pkg::Tree tree;
    for (const char* name : {"eboot.bin", "sce_discmap.plt"}) tree[name] = ReadBytes(local / name);
    for (const char* folder : {"sce_module", "sce_sys"}) {
        for (fs::recursive_directory_iterator it(local / folder, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_regular_file(ec)) tree[GenericName(it->path().lexically_relative(local))] = ReadBytes(it->path());
        }
    }
    const auto placeholder = [&](const char* name) {
        if (!tree.count(name)) tree[name] = Bytes(64, 0x2a);
    };
    for (const char* name : kSharedGameFiles) placeholder(name);
    for (const char* name : build.extra_files) placeholder(name);
    for (const char* name : build.data_files) placeholder(name);

    fixture.folder = base / "home" / PathFromUtf8("My Games \xC3\xA9 \xE6\x97\xA5") / "CFB extracted";
    for (const auto& [name, data] : tree) WriteBytes(fixture.folder / PathFromUtf8(name), data);
    if (CheckGameTree(fixture.folder).state != GameFileState::kValid) return false;
    fixture.files = Snapshot(fixture.folder);
    fixture.package_bytes = synthetic_pkg::BuildPkg(build.content_id, tree);
    fixture.package = base / "packages" / PathFromUtf8("Catherine \xC3\xA9.pkg");
    WriteBytes(fixture.package, fixture.package_bytes);
    return true;
}

void CheckInstalled(const Instance& instance, const Fixture& fixture) {
    CHECK(Snapshot(fixture.folder) == fixture.files);
    CHECK(ReadBytes(fixture.package) == fixture.package_bytes);
    CheckPlayerData(instance);
    const GameCheck check = CheckGameFiles({instance.app0, instance.image});
    CHECK(check.state == GameFileState::kValid);
    if (check.state != GameFileState::kValid) return;
    const std::map<std::string, std::string> installed = Snapshot(instance.app0);
    std::string differing;
    for (const auto& [name, hash] : fixture.files) {
        const auto found = installed.find(name);
        if (found == installed.end() || found->second != hash) differing += " " + name;
    }
    ++g_checks;
    if (!differing.empty()) g_failures.push_back("FAIL installed files differ from the source:" + differing);
}

// Folder install, then the launcher started again: Reinstall offers both sources, a cancel keeps the game and a new
// folder install replaces it.
void TestFolderInstallAndReinstall(const fs::path& base, Dialogs& dialogs, const Fixture& fixture) {
    Instance instance = MakeInstance(base, "folder");
    dialogs.Answer(Utf8(fixture.folder));
    const auto first = RunLauncher(instance, [&](Driver& driver) {
        driver.OpenInstallMenu();
        driver.Choose(InstallSource::kFolder);
        driver.WaitForLog("game installed:");
        driver.Expect(dialogs.Opened(InstallSource::kFolder), "the folder dialog, once");
    });
    if (!first) return;
    CHECK(Has(*first, "installing the game from " + Utf8(fixture.folder)));
    CheckInstalled(instance, fixture);

    dialogs.Answer("");
    const auto second = RunLauncher(instance, [&](Driver& driver) {
        driver.OpenInstallMenu();
        driver.Choose(InstallSource::kPackage);
        driver.Frames(20);
        driver.Expect(dialogs.Opened(InstallSource::kPackage), "the PKG dialog, once");
        driver.Expect(!Has(driver.Log(), "installing the game from"), "a cancelled reinstall starts nothing");
        driver.OnLauncher([&] { dialogs.Answer(Utf8(fixture.folder)); });
        driver.OpenInstallMenu();
        driver.Choose(InstallSource::kFolder);
        driver.WaitForLog("game installed:");
    });
    if (!second) return;
    CHECK(Has(*second, "opening: game ready"));
    CheckInstalled(instance, fixture);
}

void TestPackageInstall(const fs::path& base, Dialogs& dialogs, const Fixture& fixture) {
    Instance instance = MakeInstance(base, "package");
    dialogs.Answer(Utf8(fixture.package));
    const auto output = RunLauncher(instance, [&](Driver& driver) {
        driver.OpenInstallMenu();
        driver.Choose(InstallSource::kPackage);
        driver.WaitForLog("game installed:");
        driver.Expect(dialogs.Opened(InstallSource::kPackage), "the PKG dialog, once");
    });
    if (!output) return;
    CHECK(Has(*output, "installing the game from " + Utf8(fixture.package)));
    CheckInstalled(instance, fixture);
}

#ifndef _WIN32
void TestKdialog(const fs::path& base, Dialogs& dialogs, const Fixture& fixture) {
    SetVariable("CFB_FAKE_NO_ZENITY", "1");
    Instance instance = MakeInstance(base, "kdialog");
    dialogs.Answer(Utf8(fixture.folder));
    const auto output = RunLauncher(instance, [&](Driver& driver) {
        driver.OpenInstallMenu();
        driver.Choose(InstallSource::kFolder);
        driver.WaitForLog("game installed:");
        driver.Expect(dialogs.Opened(InstallSource::kFolder, "kdialog"), "kdialog's folder dialog after zenity");
        driver.OnLauncher([&] { dialogs.Answer(""); });
        driver.OpenInstallMenu();
        driver.Choose(InstallSource::kPackage);
        driver.Frames(20);
        driver.Expect(dialogs.Opened(InstallSource::kPackage, "kdialog"), "kdialog's file dialog after zenity");
    });
    SetVariable("CFB_FAKE_NO_ZENITY", "");
    if (output) CheckInstalled(instance, fixture);
}

// The launcher's own chooser, as in Game Mode or without zenity and kdialog.
void TestBuiltInFolderChooser(const fs::path& base, Dialogs& dialogs, const Fixture& fixture) {
    SetVariable("CFB_FILE_CHOOSER", "builtin");
    dialogs.Answer("");
    Instance folder = MakeInstance(base, "builtin-folder");
    const auto output = RunLauncher(folder, [&](Driver& driver) {
        driver.OpenInstallMenu();
        driver.Choose(InstallSource::kFolder);
        driver.WaitForChooser(InstallSource::kFolder);
        driver.Escape();
        driver.Expect(driver.WaitFor([] { return Driver::Popup() == nullptr; }), "Escape closes the chooser only");
        driver.Expect(!Has(driver.Log(), "installing the game from"), "a cancelled chooser starts nothing");
        driver.OpenInstallMenu();
        driver.Choose(InstallSource::kFolder);
        driver.WaitForChooser(InstallSource::kFolder);
        driver.PickEntry("My Games \xC3\xA9 \xE6\x97\xA5/");
        driver.Frames(5);
        driver.PickEntry("CFB extracted/");
        driver.Frames(5);
        driver.PressSelectThisFolder();
        driver.WaitForLog("game installed:");
    });
    SetVariable("CFB_FILE_CHOOSER", "");
    CHECK(dialogs.Calls().empty());
    if (!output) return;
    CHECK(Has(*output, "installing the game from "));
    CheckInstalled(folder, fixture);
}

void TestBuiltInPackageChooser(const fs::path& base, Dialogs& dialogs, const Fixture& fixture) {
    SetVariable("CFB_FILE_CHOOSER", "builtin");
    dialogs.Answer("");
    Instance package = MakeInstance(base, "builtin-package");
    WriteBytes(package.root / "game.pkg", fixture.package_bytes);
    const auto output = RunLauncher(package, [&](Driver& driver) {
        driver.OpenInstallMenu();
        driver.Choose(InstallSource::kPackage);
        driver.WaitForChooser(InstallSource::kPackage);
        driver.PickEntry("game.pkg");
        driver.WaitForLog("game installed:");
    });
    SetVariable("CFB_FILE_CHOOSER", "");
    CHECK(dialogs.Calls().empty());
    CHECK(ReadBytes(package.root / "game.pkg") == fixture.package_bytes);
    if (output) CheckInstalled(package, fixture);
}
#endif

std::vector<std::string> g_scenarios;  // one line each, so a run shows which ones were played

void Scenario(const char* name, const std::function<void()>& run) {
    const size_t before = g_failures.size();
    run();
    for (size_t i = before; i < g_failures.size(); ++i) g_failures[i] += " [" + std::string(name) + "]";
    g_scenarios.push_back(std::string(g_failures.size() == before ? "passed: " : "failed: ") + name);
}

// Only SDL's dummy drivers, and no controller of this PC: nothing may appear, sound or take focus.
bool UseHeadlessSdl() {
    SetVariable("SDL_VIDEO_DRIVER", "dummy");
    SetVariable("SDL_AUDIO_DRIVER", "dummy");
    SetVariable("SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT", "0xfeed/0x0001");
    SetVariable("SDL_JOYSTICK_HIDAPI", "0");
    for (const char* name : {"DISPLAY", "WAYLAND_DISPLAY", "GAMESCOPE_WAYLAND_DISPLAY", "XDG_CURRENT_DESKTOP",
                             "XDG_DATA_HOME", "CFB_FILE_CHOOSER", "CFB_LAUNCHER_SHOTS", "CFB_GAME_BUILD",
                             "CFB_UPDATE_TEST", "CFB_FAKE_NO_ZENITY"}) {
        SetVariable(name, "");
    }
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return false;
    const char* driver = SDL_GetCurrentVideoDriver();
    const bool dummy = driver && std::string(driver) == "dummy";
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return dummy;
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    isolation::TestTemporaryRoot temporary("cfb-install-ui", PathFromUtf8(CFB_SOURCE_DIR));
    const fs::path base = temporary.path();
    if (!UseHeadlessSdl()) {
        std::printf("BLOCKED: SDL's dummy video driver is unavailable; no launcher was started\n");
        temporary.Cleanup();
        return isolation::kBlockedExitCode;
    }
    std::error_code ec;
    fs::create_directories(base / "home", ec);
    fs::create_directories(base / "empty folder", ec);
#ifndef _WIN32
    const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
    SetVariable("HOME", (base / "home").string());
    SetVariable("USER", "");
#endif
    Dialogs dialogs(base);

    Scenario("menu and cancelled dialogs", [&] { TestMenuAndCancel(base, dialogs); });
    WriteText(base / "broken.pkg", "not a package");
    WriteText(base / "dump" / "eboot.bin", "executable");
    const auto refused = [&](const char* name, InstallSource source, const fs::path& pick, const char* title) {
        Scenario(name, [&] { TestRefused(base, dialogs, name, source, pick, title); });
    };
    refused("junk-package", InstallSource::kPackage, base / "broken.pkg", "Not a PS4 package");
    refused("eboot-as-package", InstallSource::kPackage, base / "dump" / "eboot.bin", "Not a game folder");
    refused("empty-folder", InstallSource::kFolder, base / "empty folder", "Not a game folder");

    Fixture fixture;
    if (MakeFixture(base, fixture)) {
        Scenario("folder install and reinstall", [&] { TestFolderInstallAndReinstall(base, dialogs, fixture); });
        Scenario("PKG install", [&] { TestPackageInstall(base, dialogs, fixture); });
#ifndef _WIN32
        Scenario("kdialog", [&] { TestKdialog(base, dialogs, fixture); });
        Scenario("built-in folder chooser", [&] { TestBuiltInFolderChooser(base, dialogs, fixture); });
        Scenario("built-in PKG chooser", [&] { TestBuiltInPackageChooser(base, dialogs, fixture); });
#endif
    } else {
        std::printf("NOT VERIFIED: successful installs, Reinstall and the launcher's own chooser need the local game in "
                    "game/prepared/CUSA14836-1.00\n");
    }

#ifndef _WIN32
    // The temporary folder is not removed while the home folder is inside it.
    SetVariable("HOME", home);
#endif
    CHECK(temporary.Cleanup());
    for (const std::string& scenario : g_scenarios) std::printf("scenario %s\n", scenario.c_str());
    for (const std::string& failure : g_failures) std::printf("%s\n", failure.c_str());
    std::printf("launcher install tests: %d checks, %zu failures\n", g_checks, g_failures.size());
    return g_failures.empty() ? 0 : 1;
}
