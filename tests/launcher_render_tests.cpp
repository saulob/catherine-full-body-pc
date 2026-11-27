// Launcher renderer and loop tests: renderer order and fallback, module pinning, each attempt's synthetic and real first
// frame, startup stages per attempt, open and release order with fake SDL calls, the 60 Hz frame cap, minimized behavior
// and loop telemetry on a simulated clock. No window, no SDL, no renderer, no Direct3D.
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "frame_pacer.h"
#include "launcher_renderer.h"
#include "launcher_startup.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ++g_failures;                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
        }                                                                                                      \
    } while (0)

using namespace cfb;

constexpr int64_t kT = kLauncherFrameNs;
constexpr int64_t kMs = kNsPerMs;
constexpr int64_t kSecond = kNsPerSecond;

std::string ReadSource(const std::string& path) {
    std::ifstream file(std::string(CFB_SOURCE_DIR) + "/" + path, std::ios::binary);
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

size_t Count(const std::string& text, const std::string& needle) {
    size_t count = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) {
        ++count;
    }
    return count;
}

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

std::string Between(const std::string& text, const std::string& from, const std::string& to) {
    const size_t begin = text.find(from);
    if (begin == std::string::npos) {
        return {};
    }
    const size_t end = text.find(to, begin + from.size());
    return text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
}

bool InOrder(const std::string& text, std::initializer_list<const char*> needles) {
    size_t at = 0;
    for (const char* needle : needles) {
        at = text.find(needle, at);
        if (at == std::string::npos) {
            return false;
        }
        at += std::string_view(needle).size();
    }
    return true;
}

// ---- Renderer selection and lifetime ----

// Every SDL, Dear ImGui, module and launcher content call the selection makes, in order, with the resources each one
// needs alive. Startup stages go through the host's own StartupRecorder at the points the host reaches them.
class FakeGraphics final : public LauncherGraphicsOps {
public:
    std::vector<std::string> calls;
    // "<step>" fails on every attempt, "<step>@<renderer>" on that renderer's, "<step>#<n>" on its n-th call only.
    // The real frame's steps are "upload_textures", "clear", "draw" and "present"; the synthetic ones "probe_*".
    std::set<std::string> failing;
    std::map<std::string, int> live;
    std::vector<std::string> pinned;
    std::vector<std::string> written;  // startup lines as the host writes them
    StartupRecorder startup;
    int misuse = 0;
    int shown = 0;
    std::string current;  // the renderer being attempted
    int presents = 0;

    void StartSdl(LauncherGraphics& open) {
        Acquire("sdl");
        open.sdl = true;
    }

    void BeginAttempt(std::string_view name) override {
        calls.push_back("begin:" + RendererAttemptLabel(name));
        current = RendererAttemptLabel(name);
        presents = 0;
        startup.BeginAttempt();
    }
    void EndAttempt(bool accepted) override {
        calls.push_back(accepted ? "accepted" : "rejected");
        for (const std::string& line : startup.EndAttempt(accepted, presents, 0)) {
            written.push_back(line);
        }
    }
    bool PinModule(std::string_view module) override {
        calls.push_back("pin:" + std::string(module));
        if (live["renderer"] != 0 || live["window"] != 0) {
            ++misuse;  // pinned after something of the attempt exists
        }
        if (Fails("pin")) {
            return false;
        }
        pinned.emplace_back(module);
        return true;
    }
    bool OpenWindow() override {
        if (!Step("open_window", "window", "sdl")) {
            return false;
        }
        Write(startup.Reached(LauncherStage::kWindow, 0));
        return true;
    }
    bool CreateRenderer(std::string_view) override {
        if (live["renderer"] != 0) {
            ++misuse;
        }
        return Step("create:" + current, "renderer", "window", "create");
    }
    bool CreateImGuiContext() override { return Step("imgui_context", "imgui", "renderer"); }
    bool InitImGuiPlatform() override { return Step("imgui_platform", "imgui_platform", "imgui"); }
    bool InitImGuiRenderer() override { return Step("imgui_renderer", "imgui_renderer", "imgui"); }
    bool CreateProbeTexture() override { return Step("probe_texture", "probe_texture", "imgui_renderer"); }
    bool UploadProbeTexture() override { return Use("probe_upload", "probe_texture"); }
    bool DrawProbeTexture() override { return Use("probe_draw", "probe_texture"); }
    void DestroyProbeTexture() override { Release("destroy_probe_texture", "probe_texture", {"renderer"}); }
    bool LoadResources() override {
        Forbid({"probe_texture"});
        Write(startup.Reached(LauncherStage::kRenderer, 0, "renderer=" + current));
        Write(startup.Reached(LauncherStage::kImGui, 0));
        Write(startup.Reached(LauncherStage::kVsync, 0));
        if (!Step("load_resources", "resources", "imgui_renderer")) {
            return false;
        }
        Write(startup.Reached(LauncherStage::kFonts, 0));
        Write(startup.Reached(LauncherStage::kTextures, 0));
        Write(startup.Reached(LauncherStage::kPages, 0));
        return true;
    }
    void BuildFrame() override {
        calls.push_back("build");
        Require("resources");
    }
    bool UploadFrameTextures() override { return Use("upload_textures", "resources"); }
    bool DrawFrame() override { return Use("draw", "resources"); }
    void ReleaseResources() override { Release("release_resources", "resources", {"renderer", "imgui", "imgui_renderer"}); }
    bool ClearFrame() override { return Use(live["resources"] ? "clear" : "probe_clear", "renderer"); }
    bool PresentFrame() override {
        const bool frame = live["resources"] != 0;
        presents += frame ? 1 : 0;
        return Use(frame ? "present" : "probe_present", "renderer");
    }

    void DestroyTextures() override {
        calls.push_back("destroy_textures");
        Require("renderer");
        Forbid({"probe_texture", "resources"});
    }
    void ShutdownImGuiRenderer() override {
        Forbid({"resources"});
        Release("shutdown_imgui_renderer", "imgui_renderer", {"imgui", "renderer"});
    }
    void ShutdownImGuiPlatform() override { Release("shutdown_imgui_platform", "imgui_platform", {"imgui"}); }
    void DestroyImGuiContext() override {
        Forbid({"imgui_platform", "imgui_renderer", "resources"});
        Release("destroy_imgui_context", "imgui", {});
    }
    void DestroyRenderer() override {
        Forbid({"imgui", "imgui_platform", "imgui_renderer", "probe_texture", "resources"});
        Release("destroy_renderer", "renderer", {"window"});
    }
    void DestroyWindow() override {
        Forbid({"renderer"});
        Release("destroy_window", "window", {"sdl"});
    }
    void QuitSdl() override {
        Forbid({"window", "renderer", "imgui"});
        Release("quit_sdl", "sdl", {});
    }
    std::string LastError() override { return "fake " + last_failed_; }

    bool AllReleased() const {
        for (const auto& [name, count] : live) {
            if (count != 0) {
                return false;
            }
        }
        return true;
    }
    size_t Calls(const std::string& call) const {
        size_t count = 0;
        for (const std::string& c : calls) {
            count += c == call ? 1 : 0;
        }
        return count;
    }
    size_t IndexOf(const std::string& call, size_t from = 0) const {
        for (size_t i = from; i < calls.size(); ++i) {
            if (calls[i] == call) {
                return i;
            }
        }
        return calls.size();
    }
    bool Written(const std::string& part) const {
        for (const std::string& line : written) {
            if (Contains(line, part)) {
                return true;
            }
        }
        return false;
    }

private:
    void Write(const std::optional<std::string>& line) {
        if (line) {
            written.push_back(*line);
        }
    }
    bool Fails(const std::string& step) {
        const int call = ++steps_[step];
        if (failing.count(step) || failing.count(step + "@" + current) || failing.count(step + "#" + std::to_string(call))) {
            last_failed_ = step;
            return true;
        }
        return false;
    }
    bool Step(const std::string& call, const std::string& resource, const std::string& needs, const std::string& step = "") {
        calls.push_back(call);
        Require(needs);
        if (Fails(step.empty() ? call : step)) {
            return false;
        }
        Acquire(resource);
        return true;
    }
    bool Use(const std::string& call, const std::string& needs) {
        calls.push_back(call);
        Require(needs);
        return !Fails(call);
    }
    void Acquire(const std::string& resource) {
        if (live[resource]++ != 0) {
            ++misuse;
        }
    }
    void Require(const std::string& resource) {
        if (live[resource] != 1) {
            ++misuse;
        }
    }
    void Forbid(const std::vector<std::string>& resources) {
        for (const std::string& resource : resources) {
            if (live[resource] != 0) {
                ++misuse;
            }
        }
    }
    void Release(const std::string& call, const std::string& resource, const std::vector<std::string>& needs) {
        calls.push_back(call);
        for (const std::string& need : needs) {
            Require(need);
        }
        if (live[resource]-- != 1) {
            ++misuse;
        }
    }
    std::string last_failed_;
    std::map<std::string, int> steps_;
};

const std::vector<std::string> kProbeFrame = {"probe_texture", "probe_upload", "probe_clear", "probe_draw", "probe_present",
                                              "destroy_probe_texture"};
const std::vector<std::string> kRealFrame = {"load_resources", "build", "upload_textures", "clear", "draw", "present"};

std::vector<std::string> Attempt(const std::string& renderer, bool pins) {
    std::vector<std::string> calls = {"begin:" + renderer};
    if (pins) {
        calls.insert(calls.end(), {"pin:d3d11.dll", "pin:dxgi.dll"});
    }
    calls.insert(calls.end(), {"open_window", "create:" + renderer, "imgui_context", "imgui_platform", "imgui_renderer"});
    calls.insert(calls.end(), kProbeFrame.begin(), kProbeFrame.end());
    calls.insert(calls.end(), kRealFrame.begin(), kRealFrame.end());
    calls.push_back("accepted");
    return calls;
}

const std::vector<std::string> kFullRelease = {"release_resources",       "destroy_textures",      "shutdown_imgui_renderer",
                                               "shutdown_imgui_platform", "destroy_imgui_context", "destroy_renderer",
                                               "destroy_window",          "quit_sdl"};

std::vector<std::string> CallsFrom(const FakeGraphics& fake, size_t first) {
    return {fake.calls.begin() + static_cast<long>(first), fake.calls.end()};
}

void TestRendererOrder() {
    CHECK((LauncherRendererOrder(true) == std::vector<std::string_view>{"direct3d11", "software"}));
    CHECK((LauncherRendererOrder(true, kAutoRenderer) == std::vector<std::string_view>{"direct3d11", "software"}));
    const std::vector<std::string_view> elsewhere = LauncherRendererOrder(false);
    CHECK(elsewhere.size() == 2 && elsewhere.front().empty() && elsewhere.back() == "software");
    // Software recovery mode: one attempt, nothing accelerated, on every platform.
    for (const bool windows : {true, false}) {
        CHECK((LauncherRendererOrder(windows, kSoftwareRenderer) == std::vector<std::string_view>{"software"}));
    }
    CHECK(ParseLauncherRenderer("auto") == kAutoRenderer && ParseLauncherRenderer("software") == kSoftwareRenderer);
    for (const char* bad : {"", "Software", "direct3d11", "opengl", "vulkan", "auto ", "soft"}) {
        CHECK(!ParseLauncherRenderer(bad));
    }
    CHECK((RendererModulesToPin("direct3d11") == std::vector<std::string_view>{"d3d11.dll", "dxgi.dll"}));
    CHECK(RendererModulesToPin("software").empty() && RendererModulesToPin("").empty() && RendererModulesToPin("opengl").empty());
    CHECK(RendererAttemptLabel("") == "accelerated");
    CHECK(RendererAttemptLabel("software") == "software");
}

void TestWindowsPrefersDirect3D11() {
    FakeGraphics fake;
    LauncherGraphics open;
    fake.StartSdl(open);
    const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(true));
    CHECK(opened.ok() && opened.renderer == "direct3d11" && !opened.fallback && opened.failed.empty());
    CHECK(opened.pinned == 2 && opened.presents == 1);
    // Accepted only after the launcher's own resources and real first frame were presented.
    CHECK(fake.calls == Attempt("direct3d11", true));
    CHECK(fake.Calls("create:software") == 0);
    CHECK(fake.IndexOf("pin:dxgi.dll") < fake.IndexOf("open_window"));
    CHECK(fake.IndexOf("pin:d3d11.dll") < fake.IndexOf("create:direct3d11"));
    CHECK(open.window && open.renderer && open.imgui && open.imgui_platform && open.imgui_renderer && open.resources &&
          !open.probe_texture);
    CHECK(fake.written.size() == 9 && fake.Written("stage=first_present status=ok") && fake.Written("attempts=1"));

    const size_t before = fake.calls.size();
    ReleaseLauncherGraphics(open, fake);
    CHECK(CallsFrom(fake, before) == kFullRelease);
    CHECK(fake.AllReleased() && fake.misuse == 0);
    // Teardown never unloads them: they stay pinned for the rest of the process.
    CHECK((fake.pinned == std::vector<std::string>{"d3d11.dll", "dxgi.dll"}));
}

// Each step of the Direct3D 11 attempt failing, the synthetic probe and the real first frame alike: its own resources
// released in order, once, the modules still pinned, nothing of it in the startup log, and software opened on a new
// window with the launcher's content loaded again.
void TestEveryDirect3D11FailureFallsBackToSoftware() {
    const std::vector<std::string> context = {"release_resources",       "destroy_textures",      "shutdown_imgui_renderer",
                                              "shutdown_imgui_platform", "destroy_imgui_context", "destroy_renderer",
                                              "destroy_window"};
    const std::vector<std::string> probe = {"destroy_probe_texture",   "destroy_textures",      "shutdown_imgui_renderer",
                                            "shutdown_imgui_platform", "destroy_imgui_context", "destroy_renderer",
                                            "destroy_window"};
    struct Case {
        std::string step;
        GraphicsStage stage;
        std::vector<std::string> discard;
    };
    const std::vector<Case> cases = {
        {"open_window", GraphicsStage::kWindow, {}},
        {"create", GraphicsStage::kRenderer, {"destroy_window"}},
        {"imgui_context", GraphicsStage::kImGuiContext, {"destroy_textures", "destroy_renderer", "destroy_window"}},
        {"imgui_platform",
         GraphicsStage::kImGuiPlatform,
         {"destroy_textures", "destroy_imgui_context", "destroy_renderer", "destroy_window"}},
        {"imgui_renderer",
         GraphicsStage::kImGuiRenderer,
         {"destroy_textures", "shutdown_imgui_platform", "destroy_imgui_context", "destroy_renderer", "destroy_window"}},
        {"probe_texture",
         GraphicsStage::kProbeTexture,
         {"destroy_textures", "shutdown_imgui_renderer", "shutdown_imgui_platform", "destroy_imgui_context", "destroy_renderer",
          "destroy_window"}},
        {"probe_upload", GraphicsStage::kProbeTexture, probe},
        {"probe_clear", GraphicsStage::kProbeClear, probe},
        {"probe_draw", GraphicsStage::kProbeDraw, probe},
        {"probe_present", GraphicsStage::kProbePresent, probe},
        // The synthetic frame worked; the launcher's real resources or first frame did not.
        {"load_resources", GraphicsStage::kResources, std::vector<std::string>(context.begin() + 1, context.end())},
        {"upload_textures", GraphicsStage::kFontAtlas, context},
        {"clear", GraphicsStage::kClear, context},
        {"draw", GraphicsStage::kDraw, context},
        {"present", GraphicsStage::kPresent, context},
    };
    for (const Case& c : cases) {
        FakeGraphics fake;
        // The window opens before the renderer is named: the first window is Direct3D 11's.
        fake.failing.insert(c.step == "open_window" ? "open_window#1" : c.step + "@direct3d11");
        LauncherGraphics open;
        fake.StartSdl(open);
        const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(true));
        CHECK(opened.ok() && opened.renderer == "software" && opened.fallback);
        CHECK(opened.failed.size() == 1);
        if (opened.failed.size() == 1) {
            CHECK(opened.failed[0].name == "direct3d11" && opened.failed[0].stage == c.stage);
            CHECK(opened.failed[0].error == "fake " + c.step);
        }
        // The failed step (the last of three presents), exactly what that attempt opened, its rejection, then software.
        const size_t failed_at = fake.IndexOf("rejected") - c.discard.size() - 1;
        const std::string failed_call = c.step == "create" ? "create:direct3d11" : c.step;
        CHECK(fake.calls[failed_at] == failed_call);
        const std::vector<std::string> discard(fake.calls.begin() + static_cast<long>(failed_at) + 1,
                                               fake.calls.begin() + static_cast<long>(fake.IndexOf("rejected")));
        CHECK(discard == c.discard);
        const std::vector<std::string> software(fake.calls.begin() + static_cast<long>(fake.IndexOf("rejected")) + 1,
                                                fake.calls.end());
        CHECK(software == Attempt("software", false));
        CHECK(fake.Calls("open_window") == 2 && fake.Calls("accepted") == 1 && fake.Calls("rejected") == 1);
        if (c.step == "present") {
            CHECK(fake.Calls("present") == size_t(kFirstFrameAttempts) + 1 && fake.Calls("build") == size_t(kFirstFrameAttempts) + 1);
        }
        CHECK(fake.misuse == 0);
        CHECK((fake.pinned == std::vector<std::string>{"d3d11.dll", "dxgi.dll"}) && opened.pinned == 2);
        // Only the accepted attempt reached the startup log, each stage once, in order.
        CHECK(fake.written.size() == 9 && fake.Written("renderer=software") && !fake.Written("renderer=direct3d11"));
        CHECK(Contains(fake.written.front(), "stage=window") && Contains(fake.written.back(), "stage=first_present"));
        const std::string line = RendererSelectedLine("software", LauncherRendererOrder(true), opened);
        CHECK(line == "Launcher telemetry: renderer_selected renderer=software requested=auto order=direct3d11,software "
                      "fallback=1 pinned_modules=2 fallback_from=direct3d11 fallback_stage=" +
                          std::string(GraphicsStageName(c.stage)));
        ReleaseLauncherGraphics(open, fake);
        CHECK(fake.AllReleased() && fake.misuse == 0);
        CHECK(fake.Calls("quit_sdl") == 1 && fake.Calls("release_resources") == fake.Calls("load_resources") -
                                                                                   (c.step == "load_resources" ? 1 : 0));
    }
}

// A present that fails once is drawn again and recovers inside the same attempt; no fallback.
void TestFirstFramePresentRetried() {
    FakeGraphics fake;
    fake.failing.insert("present#1");
    LauncherGraphics open;
    fake.StartSdl(open);
    const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(true));
    CHECK(opened.ok() && opened.renderer == "direct3d11" && !opened.fallback && opened.presents == 2);
    CHECK(fake.Calls("build") == 2 && fake.Calls("present") == 2 && fake.Calls("load_resources") == 1);
    CHECK(fake.Written("stage=first_present status=ok") && fake.Written("attempts=2"));
    ReleaseLauncherGraphics(open, fake);
    CHECK(fake.AllReleased() && fake.misuse == 0);
}

void TestPinFailureSkipsDirect3D11() {
    FakeGraphics fake;
    fake.failing.insert("pin");
    LauncherGraphics open;
    fake.StartSdl(open);
    const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(true));
    CHECK(opened.ok() && opened.renderer == "software" && opened.fallback && opened.pinned == 0);
    CHECK(opened.failed.size() == 1 && opened.failed[0].stage == GraphicsStage::kPin &&
          opened.failed[0].error == "cannot keep d3d11.dll loaded");
    // Nothing of Direct3D 11 was created: no window, no renderer, no device to tear down.
    CHECK(fake.Calls("create:direct3d11") == 0 && fake.Calls("open_window") == 1);
    std::vector<std::string> expected = {"begin:direct3d11", "pin:d3d11.dll", "rejected"};
    const std::vector<std::string> software = Attempt("software", false);
    expected.insert(expected.end(), software.begin(), software.end());
    CHECK(fake.calls == expected);
    ReleaseLauncherGraphics(open, fake);
    CHECK(fake.AllReleased() && fake.misuse == 0);
}

void TestSoftwareRecoverySkipsDirect3D11() {
    for (const bool windows : {true, false}) {
        FakeGraphics fake;
        LauncherGraphics open;
        fake.StartSdl(open);
        const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(windows, kSoftwareRenderer));
        CHECK(opened.ok() && opened.renderer == "software" && !opened.fallback && opened.pinned == 0);
        CHECK(fake.calls == Attempt("software", false));
        for (const std::string& call : fake.calls) {
            CHECK(call.find("pin:") == std::string::npos && call != "create:direct3d11" && call != "create:accelerated");
        }
        ReleaseLauncherGraphics(open, fake);
        CHECK(fake.AllReleased() && fake.misuse == 0);
    }
}

void TestLinuxAcceleratedThenSoftware() {
    FakeGraphics fake;
    fake.failing.insert("present@accelerated");
    LauncherGraphics open;
    fake.StartSdl(open);
    GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(false));
    CHECK(opened.ok() && opened.renderer == "software" && opened.fallback && opened.pinned == 0);
    CHECK(fake.Calls("create:accelerated") == 1 && fake.Calls("create:software") == 1);
    CHECK(fake.Calls("pin:d3d11.dll") == 0);
    opened.requested = "auto";
    CHECK(RendererSelectedLine("software", LauncherRendererOrder(false), opened) ==
          "Launcher telemetry: renderer_selected renderer=software requested=auto order=accelerated,software fallback=1 "
          "pinned_modules=0 fallback_from=accelerated fallback_stage=present");
    ReleaseLauncherGraphics(open, fake);
    CHECK(fake.AllReleased() && fake.misuse == 0);

    FakeGraphics first;
    LauncherGraphics first_open;
    first.StartSdl(first_open);
    const GraphicsOpen accelerated = OpenLauncherGraphics(first_open, first, LauncherRendererOrder(false));
    CHECK(accelerated.ok() && accelerated.renderer == "accelerated" && !accelerated.fallback);
    CHECK(first.calls == Attempt("accelerated", false));
    ReleaseLauncherGraphics(first_open, first);
    CHECK(first.AllReleased() && first.misuse == 0);
}

// No renderer presents: every attempt released, SDL alone left for the host to quit, nothing claimed in the log, and the
// host's failure line names the last step.
void TestBothRenderersFail() {
    for (const bool windows : {true, false}) {
        for (const char* step : {"create", "imgui_platform", "probe_upload", "load_resources", "upload_textures", "draw",
                                 "present"}) {
            FakeGraphics fake;
            fake.failing.insert(step);
            LauncherGraphics open;
            fake.StartSdl(open);
            const GraphicsOpen opened = OpenLauncherGraphics(open, fake, LauncherRendererOrder(windows));
            CHECK(!opened.ok() && opened.renderer.empty() && !opened.fallback && opened.presents == 0);
            CHECK(opened.failed.size() == 2);
            CHECK(!open.window && !open.renderer && !open.imgui && !open.imgui_platform && !open.imgui_renderer &&
                  !open.probe_texture && !open.resources && open.sdl);
            CHECK(fake.live["window"] == 0 && fake.live["renderer"] == 0 && fake.live["imgui"] == 0 && fake.live["resources"] == 0);
            CHECK(fake.written.empty() && fake.Calls("accepted") == 0);
            const std::optional<std::string> failure = RendererStartupFailure(fake.startup.committed(), opened, 0);
            CHECK(failure && Contains(*failure, "stage=renderer status=failed") && Contains(*failure, "attempts=2 step="));
            const size_t before = fake.calls.size();
            ReleaseLauncherGraphics(open, fake);
            CHECK((CallsFrom(fake, before) == std::vector<std::string>{"quit_sdl"}));
            CHECK(fake.AllReleased() && fake.misuse == 0);
            CHECK(fake.pinned.size() == (windows ? 2u : 0u));
        }
    }
    FakeGraphics nothing;
    LauncherGraphics nothing_open;
    const GraphicsOpen none = OpenLauncherGraphics(nothing_open, nothing, {});
    CHECK(!none.ok() && none.failure == GraphicsStage::kRenderer && nothing.calls.empty());
}

void TestStartupRecorder() {
    StartupRecorder recorder(0);
    CHECK(recorder.Reached(LauncherStage::kVideo, 1) && recorder.Reached(LauncherStage::kDisplays, 2));
    // Held back during an attempt, dropped when it is rejected.
    recorder.BeginAttempt();
    CHECK(!recorder.Reached(LauncherStage::kWindow, 3) && !recorder.Reached(LauncherStage::kRenderer, 4));
    CHECK(recorder.in_attempt());
    CHECK(recorder.EndAttempt(false, 0, 5).empty() && !recorder.in_attempt());
    CHECK(recorder.committed().last() == LauncherStage::kDisplays);
    // The next attempt logs the same stages, written all at once with its first frame when accepted.
    recorder.BeginAttempt();
    CHECK(!recorder.Reached(LauncherStage::kWindow, 6) && !recorder.Reached(LauncherStage::kRenderer, 7));
    const std::vector<std::string> lines = recorder.EndAttempt(true, 2, 8);
    CHECK(lines.size() == 4 && Contains(lines[0], "stage=window status=ok") && Contains(lines[1], "stage=renderer") &&
          Contains(lines[2], "stage=first_frame") && Contains(lines[3], "stage=first_present status=ok") &&
          Contains(lines[3], "attempts=2"));
    // Afterwards stages are written at once again, never repeated.
    CHECK(recorder.Reached(LauncherStage::kShown, 9) && !recorder.Reached(LauncherStage::kShown, 10));
    CHECK(!recorder.Reached(LauncherStage::kWindow, 11));
}

void TestReleaseIsNotRepeated() {
    FakeGraphics fake;
    LauncherGraphics open;
    fake.StartSdl(open);
    CHECK(OpenLauncherGraphics(open, fake, LauncherRendererOrder(true)).ok());
    ReleaseLauncherGraphics(open, fake);
    const size_t after_first = fake.calls.size();
    ReleaseLauncherGraphics(open, fake);
    ReleaseLauncherGraphics(open, fake);
    CHECK(fake.calls.size() == after_first);
    CHECK(fake.misuse == 0 && fake.Calls("release_resources") == 1);

    FakeGraphics none;
    LauncherGraphics closed;
    ReleaseLauncherGraphics(closed, none);
    CHECK(none.calls.empty());

    FakeGraphics sdl_only;
    LauncherGraphics sdl;
    sdl_only.StartSdl(sdl);
    ReleaseLauncherGraphics(sdl, sdl_only);
    CHECK((sdl_only.calls == std::vector<std::string>{"quit_sdl"}));
    CHECK(sdl_only.AllReleased() && sdl_only.misuse == 0);
}

void TestHostWiring() {
    const std::string host = ReadSource("launcher/host.cpp");
    CHECK(!host.empty());
    CHECK(Contains(host, "LauncherRendererOrder(kWindows, options.renderer)"));
    CHECK(Contains(host, "OpenLauncherGraphics(graphics_, ops, order)"));
    CHECK(Contains(host, "ReleaseLauncherGraphics(graphics_, ops)"));
    CHECK(Count(host, "SDL_CreateRenderer(") == 1);
    CHECK(Count(host, "SDL_DestroyRenderer(") == 1);
    CHECK(Count(host, "SDL_CreateWindowWithProperties(") == 1);
    CHECK(Count(host, "SDL_DestroyWindow(") == 1);
    CHECK(Count(host, "SDL_Quit()") == 1);
    CHECK(Count(host, "ImGui_ImplSDLRenderer3_Shutdown()") == 1);
    CHECK(!Contains(host, "SDL_HINT_RENDER_DRIVER"));
    CHECK(!Contains(host, "getenv"));
    CHECK(Contains(host, "SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION, \"0\", SDL_HINT_OVERRIDE)"));
    CHECK(Contains(host, "kWindows && name == kSoftwareRenderer"));
    // Pinned with the loader's own pin flag and never released by the launcher.
    CHECK(InOrder(Between(host, "bool PinSystemModule(std::string_view name) {", "#else"),
                  {"LoadLibraryW(wide.c_str())", "GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, wide.c_str(), &pinned)"}));
    CHECK(Contains(host, "bool PinModule(std::string_view module) override { return PinSystemModule(module); }"));
    CHECK(!Contains(host, "FreeLibrary") && !Contains(host, "SDL_UnloadObject"));
    // The real first frame: the content's own frame, each new texture uploaded and checked, draw commands flushed.
    CHECK(InOrder(Between(host, "void BuildFrame() override {", "void ReleaseResources() override"),
                  {"host_.BeginFrame();", "host_.content_->draw();", "host_.PrepareDrawData();",
                   "return host_.UploadTextures();", "ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), host_.renderer_);",
                   "return SDL_FlushRenderer(host_.renderer_);"}));
    CHECK(InOrder(Between(host, "bool LauncherHost::UploadTextures() {", "bool LauncherHost::PresentFrame() {"),
                  {"ImTextureStatus_WantCreate", "ImGui_ImplSDLRenderer3_UpdateTexture(texture);",
                   "texture->TexID == ImTextureID_Invalid", "return false;"}));
    CHECK(Contains(host, "return host_.content_->load(host_);") && Contains(host, "host_.content_->unload();"));
    CHECK(Count(host, "SDL_RenderPresent(") == 2);
    // Shown once, after a renderer was accepted.
    const std::string open = Between(host, "bool LauncherHost::Open(", "bool LauncherHost::OpenWindow() {");
    CHECK(InOrder(open, {"OpenLauncherGraphics(graphics_, ops, order)", "if (!opened.ok()) {", "Close();", "return false;",
                         "Show();", "return true;"}));
    CHECK(Count(host, "SDL_ShowWindow(") == 1 && Count(host, "Show();") == 1);

    // One limiter: the loop's sleep. Simulated VSync is turned off by DecideVsync.
    CHECK(Count(host, "SDL_Delay") == 1);
    CHECK(Contains(host, "SDL_DelayNS(static_cast<Uint64>(ns))"));
    CHECK(Contains(host, "DecideVsync(set, value, software, surface_vsync)"));
    CHECK(Contains(host, "if (state.turn_off) {\n        SDL_SetRenderVSync(renderer_, 0);"));
    CHECK(Contains(host, "loop_.WaitForFrame(ops)"));
    CHECK(Contains(host, "loop_.FrameDrawn(ops, presented,"));
    CHECK(Contains(host, "GetThreadTimes(GetCurrentThread()"));
    CHECK(Contains(host, "clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time)"));
    CHECK(!Contains(host, "GetProcessTimes"));

    const std::string launcher = ReadSource("launcher/launcher.cpp");
    CHECK(Contains(launcher, "if (!host_.WaitForFrame()) {"));
    CHECK(Contains(launcher, "while (dialog.open() && host.WaitForFrame()) {"));
    CHECK(Count(launcher, "options.renderer = RequestedRenderer(config") == 2);
    CHECK(!Contains(launcher, "PumpEvents"));
    CHECK(!Contains(launcher, "Minimized()"));
    CHECK(!Contains(launcher, "SDL_Delay"));
    // --launcher-renderer is checked before anything starts and reaches the launcher only.
    const std::string loader = ReadSource("src/loader.c");
    CHECK(InOrder(loader, {"!strcmp(argv[i], \"--launcher-renderer\")", "cfb_launcher_renderer_known(argv[i+1])", "return 1;",
                           "launcher_renderer=argv[++i];", "log_path[0] ? log_path : NULL,launcher_renderer,1};"}));

    // The game's window and Vulkan presenter are not paced by the launcher.
    for (const char* path : {"gpu/shim/window.cpp", "gpu/shim/cfbgpu.cpp"}) {
        const std::string game = ReadSource(path);
        CHECK(!game.empty());
        CHECK(!Contains(game, "frame_pacer.h"));
        CHECK(!Contains(game, "LauncherLoop"));
        CHECK(!Contains(game, "SDL_CreateRenderer"));
    }
}

void TestVsyncDecision() {
    // Windows GDI software renderer: SDL would only simulate VSync, so it is turned off.
    VsyncState gdi = DecideVsync(true, 1, true, false);
    CHECK(gdi.requested && !gdi.effective && gdi.turn_off);
    CHECK(PacingModeLine("software", gdi) == "Launcher telemetry: frame_pacing renderer=software requested_vsync=1 "
                                             "effective_vsync=0 pacing=frame_cap target_hz=60");
    VsyncState surface = DecideVsync(true, 1, true, true);
    CHECK(surface.effective && !surface.turn_off);
    VsyncState accelerated = DecideVsync(true, 1, false, false);
    CHECK(accelerated.effective && !accelerated.turn_off);
    VsyncState refused = DecideVsync(false, 0, false, false);
    CHECK(!refused.effective && !refused.turn_off);
    VsyncState adaptive = DecideVsync(true, -1, false, false);
    CHECK(!adaptive.effective && adaptive.turn_off);
}

// ---- Loop on a simulated clock ----

struct Interval {
    int64_t begin = 0;
    int64_t end = 0;
};

class SimPlatform final : public LoopPlatform {
public:
    int64_t now = 7 * kSecond + 123'457;  // not on any frame grid
    int64_t cpu = 0;
    bool cpu_available = true;
    int64_t close_at = std::numeric_limits<int64_t>::max();
    int64_t oversleep_ns = 0;
    std::vector<Interval> minimized;
    int64_t pumps = 0;
    int64_t sleeps = 0;
    int64_t slept_ns = 0;
    int64_t cpu_queries = 0;
    int64_t bad_sleeps = 0;
    std::vector<int64_t> pump_times;
    std::vector<std::string> logs;

    bool PumpEvents() override {
        ++pumps;
        pump_times.push_back(now);
        return now < close_at;
    }
    bool Minimized() override {
        for (const Interval& interval : minimized) {
            if (now >= interval.begin && now < interval.end) {
                return true;
            }
        }
        return false;
    }
    int64_t NowNs() override { return now; }
    void SleepNs(int64_t ns) override {
        ++sleeps;
        bad_sleeps += ns <= 0 || ns > kMinimizedSleepNs ? 1 : 0;
        slept_ns += ns;
        now += ns + oversleep_ns;
        cpu += 2'000;  // waking costs a little CPU
    }
    int64_t ThreadCpuNs() override {
        ++cpu_queries;
        return cpu_available ? cpu : -1;
    }
    void Log(const std::string& line) override { logs.push_back(line); }

    bool MinimizedAt(int64_t t) const {
        for (const Interval& interval : minimized) {
            if (t >= interval.begin && t < interval.end) {
                return true;
            }
        }
        return false;
    }
    size_t LogsWith(const std::string& token) const {
        size_t count = 0;
        for (const std::string& line : logs) {
            count += Contains(line, token) ? 1 : 0;
        }
        return count;
    }
    std::string FirstLogWith(const std::string& token) const {
        for (const std::string& line : logs) {
            if (Contains(line, token)) {
                return line;
            }
        }
        return {};
    }
};

// What one frame costs. `present` gets the time present starts and returns how long it takes (blocking or not).
struct FrameCost {
    int64_t build_ns = 1 * kMs;
    int64_t submit_ns = 500'000;
    std::function<int64_t(int64_t frame, int64_t start)> present = [](int64_t, int64_t) { return 500'000; };
    std::function<int64_t(int64_t frame)> stall = [](int64_t) { return 0; };  // extra build time
};

struct RunResult {
    std::vector<int64_t> starts;
    bool closed = false;
};

// Drives the loop like LauncherHost: wait, build, submit, present, report.
RunResult Run(LauncherLoop& loop, SimPlatform& platform, int64_t duration, const FrameCost& cost = {}) {
    RunResult result;
    const int64_t end = platform.now + duration;
    while (platform.now < end) {
        if (!loop.WaitForFrame(platform)) {
            result.closed = true;
            break;
        }
        const int64_t frame = static_cast<int64_t>(result.starts.size());
        result.starts.push_back(platform.now);
        const int64_t build = cost.build_ns + cost.stall(frame);
        platform.now += build + cost.submit_ns;
        platform.cpu += build + cost.submit_ns;
        const int64_t present = cost.present(frame, platform.now);
        platform.now += present;
        loop.FrameDrawn(platform, platform.now, {build, cost.submit_ns, present});
    }
    return result;
}

int64_t MinGap(const std::vector<int64_t>& starts, size_t from = 1) {
    int64_t gap = std::numeric_limits<int64_t>::max();
    for (size_t i = std::max<size_t>(from, 1); i < starts.size(); ++i) {
        gap = std::min(gap, starts[i] - starts[i - 1]);
    }
    return gap;
}

// No three frames ever start within one frame interval: no catch-up burst.
bool NoBurst(const std::vector<int64_t>& starts) {
    for (size_t i = 2; i < starts.size(); ++i) {
        if (starts[i] - starts[i - 2] < kT) {
            return false;
        }
    }
    return true;
}

size_t FramesBetween(const std::vector<int64_t>& starts, int64_t begin, int64_t end) {
    size_t count = 0;
    for (const int64_t start : starts) {
        count += start >= begin && start < end ? 1 : 0;
    }
    return count;
}

void TestPacerDeadlines() {
    CHECK(kLauncherTargetHz == 60);
    CHECK(kT == 16'666'666);

    FramePacer pacer;
    CHECK(pacer.Next(1000).draw);
    FrameWait wait = pacer.Next(1000 + 5 * kMs);
    CHECK(!wait.draw && wait.wait_ns == kT - 5 * kMs);
    CHECK(pacer.Next(1000 + kT).draw);
    wait = pacer.Next(1000 + kT + 1);
    CHECK(!wait.draw && wait.wait_ns == kT - 1);

    // A deadline more than one interval ahead (the clock went back) starts over instead of waiting long.
    FramePacer back;
    back.Next(10 * kSecond);
    wait = back.Next(9 * kSecond);
    CHECK(!wait.draw && wait.wait_ns == kT);

    // Interval 0 (hidden screenshots) never waits.
    FramePacer free(0);
    for (int i = 0; i < 100; ++i) {
        CHECK(free.Next(i).draw);
    }
}

void TestFractionalIntervalsKeepLongTermRate() {
    for (const int64_t interval : {kT, kNsPerSecond / 144, kNsPerSecond / 7, int64_t(16'683'333)}) {
        FramePacer pacer(interval);
        int64_t now = 3 * kSecond + 777;
        const int64_t end = now + 3600 * kSecond;
        int64_t frames = 0;
        while (now < end) {
            const FrameWait next = pacer.Next(now);
            if (next.draw) {
                ++frames;
                now += 1 * kMs < interval ? 1 * kMs : interval / 2;
            } else {
                now += next.wait_ns;
            }
        }
        const int64_t expected = 3600 * kSecond / interval;
        CHECK(frames >= expected - 1 && frames <= expected + 1);
    }
}

void TestFastRendererCappedAt60() {
    SimPlatform platform;
    LauncherLoop loop;
    loop.SetRenderer("software");
    const RunResult run = Run(loop, platform, 60 * kSecond);
    CHECK(run.starts.size() >= 3599 && run.starts.size() <= 3601);
    CHECK(MinGap(run.starts) >= kT - 1);
    int64_t max_gap = 0;
    for (size_t i = 1; i < run.starts.size(); ++i) {
        max_gap = std::max(max_gap, run.starts[i] - run.starts[i - 1]);
    }
    CHECK(max_gap <= kT + 1);
    CHECK(platform.bad_sleeps == 0);
    // At most one pump without a sleep before each frame: no busy wait.
    CHECK(platform.pumps <= 2 * static_cast<int64_t>(run.starts.size()) + 1);
    CHECK(platform.sleeps <= static_cast<int64_t>(run.starts.size()));
}

void TestLongTermDriftWithTimerOvershoot() {
    for (const int64_t overshoot : {int64_t(0), int64_t(500'000), int64_t(1'900'000)}) {
        SimPlatform platform;
        platform.oversleep_ns = overshoot;
        LauncherLoop loop;
        const RunResult run = Run(loop, platform, 3600 * kSecond);
        CHECK(run.starts.size() >= 215999 && run.starts.size() <= 216001);
        CHECK(NoBurst(run.starts));
        CHECK(platform.bad_sleeps == 0);
    }
}

void TestSlowRendererNeverSleeps() {
    SimPlatform platform;
    LauncherLoop loop;
    FrameCost cost;
    cost.build_ns = 20 * kMs;
    cost.submit_ns = 3 * kMs;
    cost.present = [](int64_t, int64_t) { return 2 * kMs; };
    const RunResult run = Run(loop, platform, 10 * kSecond, cost);
    CHECK(run.starts.size() >= 399 && run.starts.size() <= 401);
    CHECK(MinGap(run.starts) == 25 * kMs);
    CHECK(platform.sleeps == 0);
    CHECK(platform.pumps == static_cast<int64_t>(run.starts.size()));
}

int64_t BlockUntilVsync(int64_t start, int64_t period, int64_t phase) {
    const int64_t next = ((start - phase) / period + 1) * period + phase;
    return next - start;
}

void TestBlockingPresentation() {
    // A 60 Hz display that blocks in present: the cap adds no extra frame of delay and never halves the rate.
    for (const int64_t period : {int64_t(16'666'667), int64_t(16'683'350)}) {
        SimPlatform platform;
        LauncherLoop loop;
        FrameCost cost;
        cost.present = [period](int64_t, int64_t start) { return BlockUntilVsync(start, period, 3 * kMs); };
        const RunResult run = Run(loop, platform, 60 * kSecond, cost);
        const double hz = double(run.starts.size()) * double(kSecond) / double(60 * kSecond);
        CHECK(hz >= double(kSecond) / double(period) - 0.1);
        CHECK(hz <= 60.05);
        // The cap's sleep only replaces time present would have blocked: it never costs a display refresh.
        int64_t max_gap = 0;
        for (size_t i = 2; i < run.starts.size(); ++i) {
            max_gap = std::max(max_gap, run.starts[i] - run.starts[i - 1]);
        }
        CHECK(max_gap <= period + 1);
        CHECK(NoBurst(run.starts));
    }
    // A 144 Hz display that blocks: still capped at 60.
    SimPlatform platform;
    LauncherLoop loop;
    FrameCost cost;
    cost.present = [](int64_t, int64_t start) { return BlockUntilVsync(start, kNsPerSecond / 144, 1 * kMs); };
    const RunResult run = Run(loop, platform, 60 * kSecond, cost);
    CHECK(run.starts.size() >= 3595 && run.starts.size() <= 3601);
    CHECK(MinGap(run.starts) >= kT - kNsPerSecond / 144);
    CHECK(NoBurst(run.starts));
}

// Direct3D 11 keeps VSync on and blocks in present until the display's next refresh; the 60 Hz cap is the only limiter
// above it. Fast presents (VSync off) and the software renderer's slower ones are capped the same way.
void TestDisplayRefreshRates() {
    CHECK(DecideVsync(true, 1, false, false).effective && !DecideVsync(true, 1, false, false).turn_off);
    for (const int hz : {60, 120, 144, 165, 240, 360}) {
        const int64_t period = kNsPerSecond / hz;
        struct Mode {
            const char* renderer;
            std::function<int64_t(int64_t, int64_t)> present;
        };
        const std::vector<Mode> modes = {
            {"direct3d11", [period](int64_t, int64_t start) { return BlockUntilVsync(start, period, 2 * kMs); }},
            {"direct3d11", [](int64_t, int64_t) { return 200'000; }},
            {"software", [](int64_t, int64_t) { return 4 * kMs; }},
        };
        for (const Mode& mode : modes) {
            SimPlatform platform;
            LauncherLoop loop;
            loop.SetRenderer(mode.renderer);
            FrameCost cost;
            cost.present = mode.present;
            const RunResult run = Run(loop, platform, 30 * kSecond, cost);
            const double rate = double(run.starts.size()) / 30.0;
            CHECK(rate <= 60.05);
            CHECK(rate >= (hz == 60 ? double(kNsPerSecond) / double(period) - 0.1 : 59.9));
            CHECK(NoBurst(run.starts));
            CHECK(MinGap(run.starts) >= kT - period);
            CHECK(platform.bad_sleeps == 0);
            CHECK(platform.LogsWith("launcher_frame_pacing_excessive") == 0);
            CHECK(platform.LogsWith("launcher_present_stall") == 0);
            const std::string sample = platform.FirstLogWith("loop_sample");
            CHECK(Contains(sample, std::string("renderer=") + mode.renderer) && Contains(sample, "effective_hz="));
        }
    }
}

void TestShortAndLongStalls() {
    for (const int64_t stall : {int64_t(5 * kMs), int64_t(30 * kMs), int64_t(500 * kMs), int64_t(3 * kSecond)}) {
        SimPlatform platform;
        LauncherLoop loop;
        FrameCost cost;
        constexpr int64_t stalled_frame = 120;
        cost.stall = [stall](int64_t frame) { return frame == stalled_frame ? stall : 0; };
        const RunResult run = Run(loop, platform, 20 * kSecond, cost);
        CHECK(NoBurst(run.starts));
        CHECK(platform.bad_sleeps == 0);
        // Right after the stall: one late frame, then the cap again; a short stall's debt is not repaid twice.
        const int64_t after = run.starts[stalled_frame + 1];
        CHECK(FramesBetween(run.starts, after, after + kT) <= 2);
        CHECK(FramesBetween(run.starts, after, after + kSecond) <= 61);
        // A frame a whole interval late or more starts a new schedule instead of repaying it.
        if (stall + cost.build_ns + cost.submit_ns >= 2 * kT) {
            CHECK(run.starts[stalled_frame + 2] - run.starts[stalled_frame + 1] == kT);
        }
    }
    // Irregular stalls of every size never produce a burst or drift above 60 Hz.
    SimPlatform platform;
    LauncherLoop loop;
    FrameCost cost;
    cost.stall = [](int64_t frame) { return ((frame * 7919) % 97) * kMs / 3; };
    const RunResult run = Run(loop, platform, 120 * kSecond, cost);
    CHECK(NoBurst(run.starts));
    CHECK(run.starts.size() <= 120 * 60 + 1);
}

void TestMinimizedStopsRenderingAndKeepsEvents() {
    SimPlatform platform;
    const int64_t begin = platform.now + 2 * kSecond;
    const int64_t end = begin + 3 * kSecond;
    platform.minimized.push_back({begin, end});
    LauncherLoop loop;
    const RunResult run = Run(loop, platform, 6 * kSecond);
    CHECK(FramesBetween(run.starts, begin, end) == 0);
    for (const int64_t start : run.starts) {
        CHECK(!platform.MinimizedAt(start));
    }
    // Events keep being handled every 30 ms, and no more often.
    int64_t pumps = 0;
    int64_t previous = 0;
    int64_t max_pump_gap = 0;
    for (const int64_t at : platform.pump_times) {
        if (at >= begin && at < end) {
            ++pumps;
            if (previous) {
                max_pump_gap = std::max(max_pump_gap, at - previous);
            }
            previous = at;
        }
    }
    CHECK(pumps >= 3 * kSecond / kMinimizedSleepNs - 1 && pumps <= 3 * kSecond / kMinimizedSleepNs + 2);
    CHECK(max_pump_gap <= kMinimizedSleepNs);
    CHECK(platform.bad_sleeps == 0);
    // CPU and wakeups while minimized: one sleep per 30 ms instead of one frame per 16.7 ms.
    CHECK(FramesBetween(platform.pump_times, begin, end) < FramesBetween(run.starts, platform.now - kSecond, platform.now) * 3);
}

void TestRestoreResumesAtOnceWithoutCatchUp() {
    SimPlatform platform;
    const int64_t begin = platform.now + 1 * kSecond + 3 * kMs;
    const int64_t end = begin + 2 * kSecond + 7 * kMs;
    platform.minimized.push_back({begin, end});
    LauncherLoop loop;
    const RunResult run = Run(loop, platform, 5 * kSecond);
    size_t first_after = 0;
    while (first_after < run.starts.size() && run.starts[first_after] < end) {
        ++first_after;
    }
    CHECK(first_after < run.starts.size());
    // Drawn at the first poll after restore, at most one minimized sleep after it.
    CHECK(run.starts[first_after] - end < kMinimizedSleepNs);
    // The schedule starts over: the next frame is one interval later, not a burst of missed frames.
    CHECK(run.starts[first_after + 1] - run.starts[first_after] == kT);
    CHECK(FramesBetween(run.starts, end, end + kSecond) <= 61);
    CHECK(NoBurst(run.starts));
    CHECK(platform.LogsWith("window_minimized transition=1 visible_ms=") == 1);
    CHECK(platform.LogsWith("window_restored transition=2 minimized_ms=20") == 1);
}

void TestCloseStaysResponsive() {
    // While visible: the close is seen at the next poll, within one frame interval.
    SimPlatform visible;
    visible.close_at = visible.now + kSecond + 4 * kMs;
    LauncherLoop loop;
    RunResult run = Run(loop, visible, 10 * kSecond);
    CHECK(run.closed);
    CHECK(visible.now - visible.close_at <= kT);

    // While minimized: within one minimized sleep.
    SimPlatform minimized;
    minimized.minimized.push_back({minimized.now + kSecond, minimized.now + 100 * kSecond});
    minimized.close_at = minimized.now + 5 * kSecond + 11 * kMs;
    LauncherLoop minimized_loop;
    run = Run(minimized_loop, minimized, 60 * kSecond);
    CHECK(run.closed);
    CHECK(minimized.now - minimized.close_at <= kMinimizedSleepNs);
}

void TestRepeatedMinimizeRestore() {
    SimPlatform platform;
    int64_t at = platform.now + 500 * kMs;
    for (int i = 0; i < 50; ++i) {
        platform.minimized.push_back({at, at + 300 * kMs + i * kMs});
        at += 700 * kMs + i * kMs;
    }
    LauncherLoop loop;
    const RunResult run = Run(loop, platform, at - platform.now + kSecond);
    for (const int64_t start : run.starts) {
        CHECK(!platform.MinimizedAt(start));
    }
    CHECK(NoBurst(run.starts));
    CHECK(platform.bad_sleeps == 0);
    for (const Interval& interval : platform.minimized) {
        size_t first = 0;
        while (first < run.starts.size() && run.starts[first] < interval.end) {
            ++first;
        }
        CHECK(first + 1 < run.starts.size());
        if (first + 1 < run.starts.size()) {
            CHECK(run.starts[first] - interval.end < kMinimizedSleepNs);
            CHECK(run.starts[first + 1] - run.starts[first] == kT);
        }
    }
    // Bounded log: 16 transitions, the last says the rest are not logged.
    CHECK(platform.LogsWith("Launcher telemetry: window_") == static_cast<size_t>(VisibilityLog::kLoggedTransitions));
    CHECK(platform.LogsWith("further_transitions=not_logged") == 1);
    CHECK(platform.LogsWith("transition=17") == 0);
    // Minimized intervals are never sampled: the frame cap is never reported as exceeded.
    CHECK(platform.LogsWith("launcher_frame_pacing_excessive") == 0);
    CHECK(platform.LogsWith("launcher_present_stall") == 0);
}

// ---- Telemetry ----

void TestSampleFrequencyAndTimes() {
    SimPlatform platform;
    LauncherLoop loop;
    loop.SetRenderer("software");
    FrameCost cost;
    cost.build_ns = 2 * kMs;
    cost.submit_ns = 1 * kMs;
    cost.present = [](int64_t, int64_t) { return 3 * kMs; };
    Run(loop, platform, 60 * kSecond, cost);
    CHECK(platform.LogsWith("loop_sample") == 1);
    const std::string line = platform.FirstLogWith("loop_sample");
    CHECK(Contains(line, "Launcher telemetry: loop_sample renderer=software frames="));
    CHECK(Contains(line, "effective_hz=60.0"));
    CHECK(Contains(line, "avg_build_ms=2.0 avg_submit_ms=1.0 avg_present_ms=3.0"));
    // 6 ms of each 16.7 ms frame is spent drawing; the rest is the cap's wait.
    CHECK(Contains(line, "avg_wait_ms=10.7"));
    CHECK(Contains(line, "present_pct=18 wait_pct=63"));
    // UI thread CPU: building and submitting (3 ms per frame) plus wakeups, not the wall-clock present time.
    CHECK(Contains(line, "ui_thread_cpu_pct=18"));
    // The CPU time is read when a 5 s window starts or ends, never per frame.
    CHECK(platform.cpu_queries >= 10 && platform.cpu_queries <= 12);
    CHECK(platform.logs.size() == 1);
}

void TestMonitorDirectly() {
    LoopMonitor monitor;
    int64_t cpu_calls = 0;
    int64_t cpu = 0;
    const auto cpu_ns = [&] {
        ++cpu_calls;
        return cpu;
    };
    int64_t now = 0;
    std::vector<LoopSample> samples;
    // 200 Hz frames with 1 ms build, 1 ms submit, 1 ms present: above the cap.
    for (int i = 0; i < 200 * 30; ++i) {
        now += 5 * kMs;
        cpu += 2 * kMs;
        if (const auto sample = monitor.FrameDrawn(now, {1 * kMs, 1 * kMs, 1 * kMs}, cpu_ns)) {
            samples.push_back(*sample);
        }
    }
    // 30 s: 5 s of warmup, then four whole 5 s windows.
    CHECK(samples.size() == 4);
    CHECK(samples[0].first && !samples[1].first);
    CHECK(samples[0].frames == 1000);
    CHECK(samples[1].frames == 1000);  // windows are counted separately
    CHECK(samples[0].hz > 199.0 && samples[0].hz < 201.0);
    CHECK(samples[0].cpu_pct == 40);
    CHECK(samples[0].total.build_ns == 1000 * kMs);
    CHECK(samples[0].excessive_rate);
    for (size_t i = 1; i < samples.size(); ++i) {
        CHECK(!samples[i].excessive_rate);  // reported once
    }
    CHECK(cpu_calls == 5);  // the first window's start, then one per sample: not 6000 per-frame reads
    CHECK(Contains(ExcessiveRateLine("Direct3D 11", samples[0]),
                   "event=launcher_frame_pacing_excessive target_hz=60 renderer=direct3d_11 frames=1000"));

    // Reset (minimized) starts a new warmup; the minimized time is not in the next sample.
    monitor.Reset();
    now += 100 * kSecond;
    int64_t warm = 0;
    std::optional<LoopSample> next;
    while (!next) {
        now += kT;
        ++warm;
        next = monitor.FrameDrawn(now, {1 * kMs, 1 * kMs, 1 * kMs}, cpu_ns);
    }
    CHECK(next->elapsed_ns < LoopMonitor::kWindowNs + kT);
    CHECK(warm * kT >= LoopMonitor::kWarmupNs + LoopMonitor::kWindowNs);
    CHECK(next->hz > 59.0 && next->hz < 61.0);
    CHECK(!next->excessive_rate && !next->present_stall && !next->first);
}

void TestPresentStallReportedOnce() {
    SimPlatform platform;
    LauncherLoop loop;
    loop.SetRenderer("software");
    FrameCost cost;
    cost.present = [](int64_t, int64_t) { return 80 * kMs; };
    Run(loop, platform, 120 * kSecond, cost);
    CHECK(platform.LogsWith("event=launcher_present_stall") == 1);
    const std::string line = platform.FirstLogWith("event=launcher_present_stall");
    CHECK(Contains(line, "max_present_ms=80.0"));
    CHECK(Contains(line, "threshold_ms=50"));
    CHECK(platform.LogsWith("launcher_frame_pacing_excessive") == 0);
    CHECK(platform.logs.size() == 2);  // the first sample and the stall
}

void TestIntentionalIdleIsNotAStall() {
    SimPlatform platform;
    LauncherLoop loop;
    Run(loop, platform, 60 * kSecond);
    const std::string line = platform.FirstLogWith("loop_sample");
    CHECK(Contains(line, "present_pct=3 "));
    CHECK(Contains(line, "wait_pct=8"));
    CHECK(platform.LogsWith("launcher_present_stall") == 0);
    CHECK(platform.LogsWith("launcher_frame_pacing_excessive") == 0);
}

void TestUnavailableCpuTime() {
    SimPlatform platform;
    platform.cpu_available = false;
    LauncherLoop loop;
    Run(loop, platform, 20 * kSecond);
    const std::string line = platform.FirstLogWith("loop_sample");
    CHECK(Contains(line, "ui_thread_cpu_pct=unavailable"));
    CHECK(!Contains(line, "ui_thread_cpu_pct=-1"));

    LoopSample sample;
    CHECK(Contains(LoopSampleLine("software", sample), "frames=0 elapsed_ms=0 effective_hz=0.0 avg_build_ms=0.0"));
}

void TestHiddenScreenshotsAreNotSampled() {
    SimPlatform platform;
    LauncherLoop loop(0);
    const RunResult run = Run(loop, platform, 2 * kSecond);
    CHECK(run.starts.size() > 900);  // only the 2 ms frame cost limits it
    CHECK(platform.sleeps == 0);
    CHECK(platform.logs.empty());
    CHECK(platform.cpu_queries == 0);
}

void TestLoggingIsBoundedOverAnHour() {
    SimPlatform platform;
    int64_t at = platform.now + 30 * kSecond;
    for (int i = 0; i < 40; ++i) {
        platform.minimized.push_back({at, at + 20 * kSecond});
        at += 80 * kSecond;
    }
    LauncherLoop loop;
    FrameCost cost;
    cost.present = [](int64_t frame, int64_t) { return frame % 1000 < 10 ? 120 * kMs : kMs; };
    Run(loop, platform, 3600 * kSecond, cost);
    CHECK(platform.logs.size() <= 1 + 1 + 1 + static_cast<size_t>(VisibilityLog::kLoggedTransitions));
    CHECK(platform.LogsWith("loop_sample") == 1);
    CHECK(platform.cpu_queries < 3600 / 5 + 50);
}

void TestRendererLabels() {
    CHECK(RendererLabel("software") == "software");
    CHECK(RendererLabel("Direct3D 11") == "direct3d_11");
    CHECK(RendererLabel("") == "unknown");
    CHECK(RendererLabel("a/b\\c\"d") == "a_b_c_d");
    GraphicsOpen opened;
    opened.renderer = "direct3d11";
    opened.pinned = 2;
    CHECK(RendererSelectedLine("direct3d11", LauncherRendererOrder(true), opened) ==
          "Launcher telemetry: renderer_selected renderer=direct3d11 requested=auto order=direct3d11,software fallback=0 "
          "pinned_modules=2");
    opened.requested = "software";
    opened.renderer = "software";
    opened.pinned = 0;
    CHECK(RendererSelectedLine("software", LauncherRendererOrder(true, kSoftwareRenderer), opened) ==
          "Launcher telemetry: renderer_selected renderer=software requested=software order=software fallback=0 "
          "pinned_modules=0");
    CHECK(RendererRequestLine("auto", LauncherRendererOrder(false)) == "Launcher: renderer requested=auto order=accelerated,software");
    const RendererAttempt failed{"direct3d11", GraphicsStage::kPresent, "DXGI_ERROR_DEVICE_REMOVED\nline two"};
    CHECK(RendererAttemptLine(failed) ==
          "Launcher: renderer attempt=direct3d11 result=failed stage=present reason=DXGI_ERROR_DEVICE_REMOVED line two");
    CHECK(LogText(std::string(500, 'x')).size() == 200 && LogText("") == "unknown error");
}

} // namespace

int main() {
    TestRendererOrder();
    TestWindowsPrefersDirect3D11();
    TestEveryDirect3D11FailureFallsBackToSoftware();
    TestPinFailureSkipsDirect3D11();
    TestSoftwareRecoverySkipsDirect3D11();
    TestLinuxAcceleratedThenSoftware();
    TestFirstFramePresentRetried();
    TestBothRenderersFail();
    TestStartupRecorder();
    TestReleaseIsNotRepeated();
    TestHostWiring();
    TestVsyncDecision();
    TestPacerDeadlines();
    TestFractionalIntervalsKeepLongTermRate();
    TestFastRendererCappedAt60();
    TestLongTermDriftWithTimerOvershoot();
    TestSlowRendererNeverSleeps();
    TestBlockingPresentation();
    TestDisplayRefreshRates();
    TestShortAndLongStalls();
    TestMinimizedStopsRenderingAndKeepsEvents();
    TestRestoreResumesAtOnceWithoutCatchUp();
    TestCloseStaysResponsive();
    TestRepeatedMinimizeRestore();
    TestSampleFrequencyAndTimes();
    TestMonitorDirectly();
    TestPresentStallReportedOnce();
    TestIntentionalIdleIsNotAStall();
    TestUnavailableCpuTime();
    TestHiddenScreenshotsAreNotSampled();
    TestLoggingIsBoundedOverAnHour();
    TestRendererLabels();
    std::printf("launcher render tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
