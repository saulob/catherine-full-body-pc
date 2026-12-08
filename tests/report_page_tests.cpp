// The Bug Report page on real Dear ImGui and TRG, without a window or a renderer: the logs listed in the background, one
// Send report press sending the package the optional preview shows, one request at a time, failures that keep the form, the crash
// report only after the report was accepted, My reports refreshes, replies and player tests, navigation, shutdown and
// DPI. The report service is a scripted one in this process; synthetic logs and dumps in an isolated temporary folder.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "bug_report_page.h"
#include "build_diagnostics.h"
#include "crash_dump.h"
#include "crash_report.h"
#include "report_json.h"
#include "report_pending.h"
#include "startup_stage.h"
#include "trg/launcher.h"
#include "trg/settings.h"
#include "utf8.h"

namespace fs = std::filesystem;

namespace cfb {

// What the tests read and drive inside the page; the page itself only draws and collects.
struct BugReportPageProbe {
    BugReportPage& p;
    bool listed() const { return p.logs_listed_; }
    size_t logs() const { return p.logs_.size(); }
    std::string selected() const { return p.selected_name_; }
    bool attach() const { return p.attach_; }
    void SetAttach(bool on) {
        p.attach_ = on;
        p.Invalidate();
    }
    void Describe(const char* text) {
        std::snprintf(p.description_, sizeof(p.description_), "%s", text);
        p.Invalidate();
    }
    std::string description() const { return p.description_; }
    void Send() { p.StartSend(); }
    void Preview() { p.StartPreview(); }
    void TogglePreview() { p.TogglePreview(); }
    bool preview_open() const { return p.preview_open_; }
    bool preparing_send() const { return p.send_when_prepared_; }
    std::string send_error() const { return p.send_error_; }
    std::shared_ptr<const ReportPackage> preview() const { return p.preview_; }
    bool previewing() const { return p.preview_task_.running() || p.preview_wanted_ || p.preview_job_ != nullptr; }
    bool sending() const { return p.send_task_.running() || p.delivery_ != nullptr; }
    bool uploading() const { return p.upload_task_.running() || p.upload_ != nullptr; }
    bool checking() const { return p.status_task_.running() || p.status_ != nullptr; }
    bool feedback_pending() const { return p.feedback_task_.running() || p.feedback_ != nullptr; }
    const std::optional<SendResult>& result() const { return p.result_; }
    ReportHistory& history() { return p.history_; }
    void Open(const std::string& ticket) { p.OpenReport(ticket); }
    std::string open() const { return p.open_ticket_; }
    void NewReport() { p.StartNewReport(); }
    void Feedback(const std::string& ticket, const char* result) { p.SendFeedback(*p.history_.Find(ticket), result); }
};

} // namespace cfb

using namespace cfb;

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

constexpr const char* kRootPrefix = "cfb-report-page-tests-";
fs::path g_root;

fs::path CanonicalTemp() {
    std::error_code ec;
    const fs::path temp = fs::weakly_canonical(fs::temp_directory_path(ec), ec);
    return ec ? fs::path{} : temp;
}

bool IsInside(const fs::path& path, const fs::path& folder) {
    std::error_code ec;
    const fs::path relative = fs::relative(path, folder, ec);
    return !ec && !relative.empty() && *relative.begin() != ".." && relative != ".";
}

bool SafeRoot(const fs::path& root) {
    const fs::path temp = CanonicalTemp();
    std::error_code ec;
    const fs::path source = fs::weakly_canonical(CFB_SOURCE_DIR, ec);
    if (temp.empty() || ec || root.empty() || root.parent_path() != temp) return false;
    const std::string name = Utf8(root.filename());
    if (name.rfind(kRootPrefix, 0) != 0 || name == "." || name == ".." || name == ".git" || name == ".claude") return false;
    return root != source && !IsInside(root, source) && !IsInside(source, root);
}

fs::path Folder(const std::string& name) {
    const fs::path folder = g_root / name;
    std::error_code ec;
    fs::create_directories(folder, ec);
    return IsInside(folder, g_root) ? folder : fs::path{};
}

void WriteBytes(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), std::streamsize(bytes.size()));
}

bool Has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

size_t Count(const std::vector<std::string>& list, const std::string& item) { return size_t(std::count(list.begin(), list.end(), item)); }

const int64_t kBase =
    std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() - 3600;

void SetWritten(const fs::path& path, int64_t unix_seconds) {
    std::error_code ec;
    fs::last_write_time(path, std::chrono::file_clock::from_sys(std::chrono::sys_seconds(std::chrono::seconds(unix_seconds))), ec);
}

void Put32(std::string& out, size_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i) out[at + i] = char(value >> (8 * i));
}

std::string MinidumpBytes(unsigned long process, const std::string& log_name, size_t padding) {
    char text[512];
    cfb_crash_dump_comment(text, sizeof(text), process, 0xC0000005ul, 77, log_name.c_str());
    const std::string comment = std::string(text) + '\0';
    std::string out(56, '\0');
    std::memcpy(out.data(), "MDMP", 4);
    Put32(out, 4, 0xA793);
    Put32(out, 8, 2);
    Put32(out, 12, 32);
    Put32(out, 20, uint32_t(kBase));
    Put32(out, 32, 10);
    Put32(out, 36, uint32_t(comment.size()));
    Put32(out, 40, 56);
    Put32(out, 44, 3);
    Put32(out, 48, uint32_t(padding));
    Put32(out, 52, uint32_t(56 + comment.size()));
    out += comment;
    for (size_t i = 0; i < padding; ++i) out += char((i * 17 + 3) & 0xFF);
    return out;
}

std::string CrashLog(uint64_t process) {
    CrashReport report{};
    report.event = "Windows unhandled exception";
    report.version = "0.1.0";
    report.game_build = "CUSA14836 1.00 USA";
    report.startup_stage = "guest entry";
    report.code = 0xC0000005u;
    report.address = 0x140001234;
    report.location = "catherine_full_body.exe+0x1234";
    report.thread_id = 77;
    report.process_id = process;
    char block[4096];
    crash_report_format(&report, block, sizeof(block));
    return "Launcher: closed, starting the game\n" + std::string(CFB_STARTUP_PREFIX) + "guest entry\n" + block +
           CRASH_REPORT_RULE "Minidump: dump (next to this log)\nCrash: the process ends with exit code 3\n";
}

struct Places {
    fs::path logs, user, running;
};

Places MakePlaces(const std::string& name) {
    Places places{Folder(name + "/logs"), Folder(name + "/user"), {}};
    WriteBytes(places.logs / SessionLogName(7), CrashLog(4242));
    SetWritten(places.logs / SessionLogName(7), kBase);
    WriteBytes(places.logs / "catherine_full_body_007.dmp", MinidumpBytes(4242, SessionLogName(7), 3 * 65536 + 100));
    SetWritten(places.logs / "catherine_full_body_007.dmp", kBase);
    places.running = places.logs / SessionLogName(8);
    WriteBytes(places.running, "Launcher: opening\nLauncher: install failed\n" + std::string(kDiagnosticsBegin) +
                                   "\nformat 1; read-only\n[SUMMARY]\n  identity: unsupported\n" + kDiagnosticsEnd + "\n");
    SetWritten(places.running, kBase + 10);
    return places;
}

// The report service, scripted: reports, statuses, feedback and dumps, and a hold that keeps a request waiting until it
// is released or its task is cancelled.
class FakeService {
public:
    ReportPost Post() {
        return [this](const std::string& url, const std::string& body, const std::string&, int, trg::Task* task) {
            return Handle(url, body, task);
        };
    }
    void Hold(bool on) {
        std::lock_guard<std::mutex> lock(mutex_);
        hold_ = on;
    }
    int waiting() {
        std::lock_guard<std::mutex> lock(mutex_);
        return waiting_;
    }
    std::vector<std::string> ops() {
        std::lock_guard<std::mutex> lock(mutex_);
        return ops_;
    }
    std::vector<std::string> bodies() {
        std::lock_guard<std::mutex> lock(mutex_);
        return bodies_;
    }
    void FailFiles(int count) {
        std::lock_guard<std::mutex> lock(mutex_);
        fail_files_ = count;
    }
    // Takes the next `count` reports and loses their answers.
    void LoseAnswers(int count) {
        std::lock_guard<std::mutex> lock(mutex_);
        lose_answers_ = count;
    }
    void Delete(const std::string& ticket) {
        std::lock_guard<std::mutex> lock(mutex_);
        reports_.erase(ticket);
        for (auto& [request, made] : requests_) {
            if (made == ticket) made.clear();
        }
    }
    void Identity(std::string service) {
        std::lock_guard<std::mutex> lock(mutex_);
        service_ = std::move(service);
    }
    int checks() {
        std::lock_guard<std::mutex> lock(mutex_);
        return checks_;
    }
    size_t reports() {
        std::lock_guard<std::mutex> lock(mutex_);
        return requests_.size();
    }
    void SetStatus(const std::string& ticket, const std::string& status, int64_t at, const std::string& message) {
        std::lock_guard<std::mutex> lock(mutex_);
        Report& report = reports_[ticket];
        report.status = status;
        report.status_ms = at;
        report.message = message;
    }
    std::string feedback(const std::string& ticket) {
        std::lock_guard<std::mutex> lock(mutex_);
        return reports_[ticket].feedback;
    }
    uint64_t dump_stored(const std::string& ticket) {
        std::lock_guard<std::mutex> lock(mutex_);
        return reports_[ticket].stored;
    }

private:
    struct Report {
        std::string receipt;
        std::string status = "new";
        int64_t status_ms = 1000;
        std::string message;
        std::string feedback;
        int64_t feedback_revision = 0;
        uint64_t dump_bytes = 0;
        uint64_t stored = 0;
        bool complete = false;
    };

    static HttpAnswer Reply(const std::string& fields) {
        return {"", "{\"proto\":1,\"service\":\"cfb-online\"," + fields + "}", 200, false, false, true};
    }

    HttpAnswer Handle(const std::string& url, const std::string& body, trg::Task* task) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (body.empty() && url.ends_with("/v1/service")) {
            ++checks_;
            return {"", "{\"code\":\"ok\",\"proto\":1,\"service\":\"" + service_ + "\"}", 200, false, false, true};
        }
        const bool chunk = Has(url, "/dump");
        const std::optional<Json> json = chunk ? std::nullopt : Json::parse(body);
        ops_.push_back(chunk ? "chunk" : json ? (*json)["op"].as_string() : "?");
        bodies_.push_back(chunk ? std::string() : body);
        ++waiting_;
        while (hold_) {
            if (task && task->cancelled()) {
                --waiting_;
                return {"Cancelled.", "", 0, false, true, true};
            }
            lock.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            lock.lock();
        }
        --waiting_;
        if (chunk) {
            const std::string ticket = body.substr(4, 10);
            uint64_t offset = 0;
            for (int i = 0; i < 8; ++i) offset |= uint64_t(uint8_t(body[78 + i])) << (8 * i);
            Report& report = reports_[ticket];
            if (offset != report.stored) return Reply("\"code\":\"bad_offset\",\"stored\":" + std::to_string(report.stored));
            report.stored += body.size() - 86;
            return Reply("\"code\":\"ok\",\"stored\":" + std::to_string(report.stored) + ",\"bytes\":" + std::to_string(report.dump_bytes));
        }
        const std::string op = (*json)["op"].as_string();
        if (op == "incident.file") {
            if (fail_files_ > 0) {
                --fail_files_;
                return {"Could not reach the server.", "", 0, false, false, true};
            }
            const std::string request = (*json)["request_id"].as_string();
            const bool repeated = requests_.contains(request);
            if (!repeated) {
                const std::string fresh = std::string("CFB-AAAAA") + "ABCDEFGHJK"[reports_.size() % 10];
                Report& report = reports_[fresh];
                report.receipt = std::string(64, char('a' + reports_.size() % 6));
                report.dump_bytes = uint64_t((*json)["dump_bytes"].as_int());
                requests_[request] = fresh;
            }
            const std::string ticket = requests_[request];
            if (ticket.empty()) return Reply("\"code\":\"report_deleted\"");
            const Report& report = reports_[ticket];
            if (lose_answers_ > 0) {
                --lose_answers_;
                return {"The server took too long to answer.", "", 0, true, false, true};
            }
            return Reply("\"code\":\"ok\",\"ticket\":\"" + ticket + "\",\"receipt\":\"" + report.receipt + "\",\"submitted_at\":1000" +
                         (report.dump_bytes ? ",\"dump\":\"expected\"" : "") + (repeated ? ",\"replayed\":true" : ""));
        }
        const std::string ticket = (*json)["ticket"].as_string();
        if (op == "incident.dump") {
            const Report& report = reports_[ticket];
            return Reply("\"code\":\"ok\",\"bytes\":" + std::to_string(report.dump_bytes) + ",\"stored\":" + std::to_string(report.stored) +
                         ",\"complete\":" + (report.complete ? "true" : "false"));
        }
        if (op == "incident.dump_end") {
            Report& report = reports_[ticket];
            report.complete = report.stored == report.dump_bytes;
            return Reply(report.complete ? "\"code\":\"ok\",\"complete\":true" : "\"code\":\"dump_incomplete\"");
        }
        if (op == "incident.status") {
            std::string list;
            for (const Json& claim : (*json)["reports"].items()) {
                const auto found = reports_.find(claim["ticket"].as_string());
                if (found == reports_.end() || found->second.receipt != claim["receipt"].as_string()) continue;
                const Report& r = found->second;
                list += std::string(list.empty() ? "" : ",") + "{\"ticket\":\"" + found->first + "\",\"status\":\"" + r.status +
                        "\",\"status_updated_at\":" + std::to_string(r.status_ms) + ",\"player_message\":\"" + r.message + "\"" +
                        (r.feedback.empty() || r.feedback_revision != r.status_ms ? "" : ",\"test_feedback\":\"" + r.feedback + "\"") + "}";
            }
            return Reply("\"code\":\"ok\",\"reports\":[" + list + "]");
        }
        if (op == "incident.feedback") {
            Report& report = reports_[ticket];
            if (report.status != "awaiting_player_test" || report.status_ms != (*json)["revision"].as_int()) return Reply("\"code\":\"stale_request\"");
            if (!report.feedback.empty() && report.feedback_revision == report.status_ms && report.feedback != (*json)["result"].as_string()) {
                return Reply("\"code\":\"already_answered\"");
            }
            report.feedback = (*json)["result"].as_string();
            report.feedback_revision = report.status_ms;
            return Reply("\"code\":\"ok\",\"test_feedback\":\"" + report.feedback + "\",\"test_feedback_at\":5000");
        }
        return Reply("\"code\":\"unsupported_operation\"");
    }

    std::mutex mutex_;
    bool hold_ = false;
    int waiting_ = 0;
    int fail_files_ = 0;
    int lose_answers_ = 0;
    int checks_ = 0;
    std::string service_ = "cfb-online";
    std::map<std::string, std::string> requests_;
    std::vector<std::string> ops_;
    std::vector<std::string> bodies_;
    std::map<std::string, Report> reports_;
};

ReportFacts Facts() { return {"0.1.0", "CUSA14836 1.00 USA", "APP_VER 1.00", "CUSA14836", "Windows 11 (build 26200)"}; }

// The launcher's own TRG frame around the page, as LauncherApp draws it: Poll every frame, Draw while it is open.
class Harness {
public:
    Harness(const Places& places, FakeService& service, float scale = 1.0f, const std::string& endpoint = "http://127.0.0.1:9")
        : scale_(scale) {
        BugReportPage::Places where{places.logs, places.running, places.user, {places.logs.parent_path()}};
        page_ = std::make_unique<BugReportPage>(where, ReportClient(endpoint, service.Post(), true), [] { return Facts(); },
                                                [this] { ++opened_logs_; });
        context_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        fonts_.regular = io.Fonts->AddFontDefault();
        fonts_.size = 13.0f;
        io.DisplaySize = ImVec2(1280 * scale, 720 * scale);
        trg::LauncherConfig config;
        config.settings = &settings_;
        config.fonts = fonts_;
        config.save_on_play = false;
        config.theme = trg::Theme::Midnight();
        config.pages.push_back({"Play", "", [](trg::Ui& ui) { ui.Info("Page", "Play"); }, nullptr, nullptr});
        config.pages.push_back({"Bug Report", "", [this](trg::Ui& ui) { page_->Draw(ui); }, [this] { return page_->HasNotification(); }, nullptr});
        launcher_ = std::make_unique<trg::Launcher>(std::move(config));
        launcher_->GoToPage(1);
    }
    ~Harness() {
        page_.reset();
        launcher_.reset();
        ImGui::DestroyContext(context_);
    }
    Harness(const Harness&) = delete;
    Harness& operator=(const Harness&) = delete;

    trg::Result Frames(int count = 1) {
        trg::Result result = trg::Result::kNone;
        for (int i = 0; i < count; ++i) {
            ImGuiIO& io = ImGui::GetIO();
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::GetStyle().FontScaleDpi = scale_;
            ImGui::NewFrame();
            page_->Poll(ImGui::GetTime());
            const trg::Result frame = launcher_->Frame();
            if (frame != trg::Result::kNone) result = frame;
            ImGui::Render();
        }
        return result;
    }
    // Frames until `done`, at most for `seconds`; the page keeps drawing meanwhile.
    bool Until(const std::function<bool()>& done, double seconds = 10.0) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (!done()) {
            if (std::chrono::steady_clock::now() > deadline) return false;
            Frames();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return true;
    }
    void Key(ImGuiKey key) {
        ImGui::GetIO().AddKeyEvent(key, true);
        Frames();
        ImGui::GetIO().AddKeyEvent(key, false);
        Frames(2);
    }
    BugReportPage& page() { return *page_; }
    BugReportPageProbe probe() { return {*page_}; }
    trg::Launcher& launcher() { return *launcher_; }
    int opened_logs() const { return opened_logs_; }

    static ImGuiWindow* Body() {
        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
            if (std::strstr(window->Name, "##page_body") && window->Active) return window;
        }
        return nullptr;
    }

private:
    float scale_;
    std::unique_ptr<BugReportPage> page_;
    ImGuiContext* context_ = nullptr;
    trg::Fonts fonts_;
    trg::MemorySettings settings_;
    std::unique_ptr<trg::Launcher> launcher_;
    int opened_logs_ = 0;
};

void TestOpeningAndSelection() {
    const Places places = MakePlaces("open");
    FakeService service;
    Harness h(places, service);
    CHECK(!h.probe().listed());
    CHECK(h.Until([&] { return h.probe().listed(); }));
    CHECK(h.probe().logs() == 2);
    CHECK(h.probe().selected() == SessionLogName(7));
    CHECK(h.probe().attach());
    CHECK(service.ops().empty());

    // An unsupported build opens the form on its own diagnostics log; nothing is sent by that.
    h.page().SelectDiagnosticsLog();
    CHECK(h.Until([&] { return h.probe().selected() == SessionLogName(8); }));
    CHECK(!h.probe().attach());
    CHECK(!h.probe().preview());
    h.page().SelectLog(SessionLogName(7));
    CHECK(h.Until([&] { return h.probe().selected() == SessionLogName(7); }));
    CHECK(service.ops().empty());
}

void TestSinglePressSend() {
    const Places places = MakePlaces("send");
    FakeService service;
    Harness h(places, service);
    CHECK(h.Until([&] { return h.probe().listed(); }));
    BugReportPageProbe probe = h.probe();
    probe.Describe("short");
    probe.Send();
    h.Frames(3);
    CHECK(!probe.preview() && !probe.sending() && service.ops().empty());

    // A change while the report is prepared stops that send; nothing leaves.
    probe.Describe("The game crashes when the first stage loads");
    probe.Send();
    CHECK(probe.preparing_send() && !probe.preview_open());
    probe.Describe("The game crashes when the first stage loads twice");
    CHECK(!probe.preparing_send() && !probe.send_error().empty());
    h.Frames(5);
    CHECK(service.ops().empty() && !probe.sending());

    // The optional preview opens and closes without sending, and a changed draft closes it.
    probe.Describe("The game crashes when the second stage loads");
    probe.TogglePreview();
    CHECK(h.Until([&] { return probe.preview() != nullptr; }));
    CHECK(probe.preview_open() && service.ops().empty());
    const std::shared_ptr<const ReportPackage> approved = probe.preview();
    CHECK(approved && approved->attachment);
    probe.TogglePreview();
    CHECK(!probe.preview_open() && probe.preview() == approved);
    probe.TogglePreview();
    CHECK(probe.preview_open() && probe.preview() == approved);
    probe.Describe("The game crashes when the second stage loads");
    CHECK(!probe.preview_open() && !probe.preview());

    // A late preview of a changed draft never replaces the current one.
    probe.Preview();
    probe.Describe("The game crashes when the third stage loads");
    CHECK(h.Until([&] { return !probe.previewing(); }));
    CHECK(!probe.preview());
    probe.Describe("The game crashes when the second stage loads");
    probe.Preview();
    CHECK(h.Until([&] { return probe.preview() != nullptr; }));
    probe.SetAttach(false);
    CHECK(!probe.preview());
    probe.SetAttach(true);
    probe.Preview();
    CHECK(h.Until([&] { return probe.preview() != nullptr; }));
    const std::shared_ptr<const ReportPackage> shown = probe.preview();

    // One request at a time, and exactly the previewed one.
    service.Hold(true);
    probe.Send();
    probe.Send();
    CHECK(h.Until([&] { return service.waiting() == 1; }));
    probe.Send();
    h.Frames(5);
    CHECK(service.ops().size() == 1);
    // Leaving the page does not stop the request; its answer is collected wherever the player is.
    h.launcher().GoToPage(0);
    service.Hold(false);
    CHECK(h.Until([&] { return probe.result().has_value() && !probe.uploading() && service.dump_stored("CFB-AAAAAA") > 0; }));
    h.launcher().GoToPage(1);
    const std::vector<std::string> ops = service.ops();
    CHECK(ops.size() >= 4 && ops[0] == "incident.file" && ops[1] == "incident.dump" && ops.back() == "incident.dump_end");
    CHECK(Count(ops, "chunk") == 4);
    const std::optional<Json> sent = Json::parse(service.bodies()[0]);
    CHECK(sent && sent->dump() == ReportRequestBody(*shown).dump());
    CHECK(probe.result() && probe.result()->outcome == SendOutcome::kSent);
    const TrackedReport* tracked = probe.history().Find("CFB-AAAAAA");
    CHECK(tracked && tracked->crash == CrashUploadState::kUploaded && tracked->crash_file == "catherine_full_body_007.dmp");
    CHECK(probe.description().empty() && !probe.preview());
    CHECK(fs::exists(places.user / kReportHistoryFile));

    // One press with no preview opened: the package is prepared and sent, unticked dump neither announced nor uploaded.
    probe.Describe("The game crashes again after the update");
    probe.SetAttach(false);
    service.Hold(true);
    probe.Send();
    CHECK(!probe.preview_open());
    CHECK(h.Until([&] { return service.waiting() == 1; }));
    const std::shared_ptr<const ReportPackage> prepared = probe.preview();
    CHECK(prepared && !prepared->attachment && !probe.preview_open());
    probe.Send();
    h.Frames(3);
    service.Hold(false);
    CHECK(h.Until([&] { return !probe.sending() && probe.result() && probe.result()->ticket == "CFB-AAAAAB"; }));
    h.Frames(5);
    const std::vector<std::string> later = service.ops();
    CHECK(later.back() == "incident.file" && Count(later, "incident.file") == 2);
    const std::optional<Json> second = Json::parse(service.bodies().back());
    CHECK(second && !second->has("dump_file"));
    CHECK(prepared && second && second->dump() == ReportRequestBody(*prepared).dump());
    CHECK(Has(service.bodies().back(), "The game crashes again after the update"));
    CHECK(probe.description().empty() && !probe.preview() && !probe.preparing_send());
}

void TestFailureKeepsTheForm() {
    const Places places = MakePlaces("failure");
    FakeService service;
    Harness h(places, service);
    CHECK(h.Until([&] { return h.probe().listed(); }));
    BugReportPageProbe probe = h.probe();
    probe.SetAttach(false);
    probe.Describe("Sound stops after a few minutes of play");
    probe.Preview();
    CHECK(h.Until([&] { return probe.preview() != nullptr; }));
    const std::string request = probe.preview()->request_id;
    service.FailFiles(2);
    probe.Send();
    CHECK(h.Until([&] { return !probe.sending() && probe.result().has_value(); }));
    CHECK(probe.result()->outcome == SendOutcome::kUnreachable);
    CHECK(probe.description() == "Sound stops after a few minutes of play");
    CHECK(probe.selected() == SessionLogName(7));
    CHECK(probe.preview() && probe.preview()->request_id == request);
    probe.Send();
    CHECK(h.Until([&] { return !probe.sending() && probe.result() && probe.result()->outcome == SendOutcome::kSent; }));
    const std::vector<std::string> bodies = service.bodies();
    CHECK(bodies.size() == 3);
    for (const std::string& body : bodies) CHECK(Has(body, "\"request_id\":\"" + request + "\""));
}

void TestMyReports() {
    const Places places = MakePlaces("mine");
    FakeService service;
    {
        Harness h(places, service);
        CHECK(h.Until([&] { return h.probe().listed(); }));
        BugReportPageProbe probe = h.probe();
        probe.SetAttach(false);
        for (const char* text : {"First problem with the menus", "Second problem with the menus"}) {
            probe.Describe(text);
            probe.Preview();
            CHECK(h.Until([&] { return probe.preview() != nullptr; }));
            probe.Send();
            CHECK(h.Until([&] { return !probe.sending() && probe.result() && probe.result()->outcome == SendOutcome::kSent; }));
        }
        CHECK(probe.history().reports().size() == 2);
        service.SetStatus("CFB-AAAAAA", "awaiting_player_test", 2000, "Please try 0.2.0");
        service.SetStatus("CFB-AAAAAB", "investigating", 2000, "");

        // A refresh keeps what is shown, and a second one waits for the first.
        service.Hold(true);
        h.page().Refresh(true);
        CHECK(h.Until([&] { return service.waiting() == 1; }));
        h.page().Refresh(true);
        h.page().Refresh();
        h.Frames(5);
        CHECK(probe.history().reports().size() == 2);
        CHECK(Count(service.ops(), "incident.status") == 1);
        service.Hold(false);
        CHECK(h.Until([&] { return !probe.checking(); }));
        CHECK(h.page().HasNotification());
        CHECK(probe.history().HasUnseenMessage());
        // Entering the page clears nothing; opening one report clears only its own reply.
        h.launcher().GoToPage(0);
        h.Frames(2);
        h.launcher().GoToPage(1);
        h.Frames(4);
        CHECK(probe.history().Find("CFB-AAAAAA")->MessageUnseen());
        probe.Open("CFB-AAAAAB");
        h.Frames(3);
        CHECK(probe.history().Find("CFB-AAAAAA")->MessageUnseen());
        CHECK(!probe.history().Find("CFB-AAAAAB")->unseen);
    }
    {
        // After a restart the reply is still new, until its report is opened.
        Harness h(places, service);
        BugReportPageProbe probe = h.probe();
        CHECK(probe.history().Find("CFB-AAAAAA")->MessageUnseen() && h.page().HasNotification());
        probe.Open("CFB-AAAAAA");
        h.Until([&] { return h.probe().listed(); });
        h.Frames(3);
        CHECK(!probe.history().Find("CFB-AAAAAA")->MessageUnseen());

        // The player test: answered once, the status is the developer's.
        probe.Feedback("CFB-AAAAAA", kTestNotFixed);
        CHECK(h.Until([&] { return !probe.feedback_pending(); }));
        CHECK(service.feedback("CFB-AAAAAA") == kTestNotFixed);
        CHECK(PlayerTestOf(*probe.history().Find("CFB-AAAAAA")) == PlayerTest::kStillHappening);
        CHECK(probe.history().Find("CFB-AAAAAA")->status == kAwaitingPlayerTest);
        probe.Feedback("CFB-AAAAAA", kTestFixed);
        CHECK(h.Until([&] { return !probe.feedback_pending() && !probe.checking(); }));
        CHECK(service.feedback("CFB-AAAAAA") == kTestNotFixed);

        // Send a new report: a fresh form on the current logs; the earlier report and its answer stay as they were.
        probe.Describe("Text that must not be reused");
        probe.NewReport();
        CHECK(probe.description().empty() && !probe.preview());
        CHECK(h.Until([&] { return h.probe().listed() && !h.probe().selected().empty(); }));
        CHECK(PlayerTestOf(*probe.history().Find("CFB-AAAAAA")) == PlayerTest::kStillHappening);
        const size_t files = Count(service.ops(), "incident.file");
        h.Frames(10);
        CHECK(Count(service.ops(), "incident.file") == files);
    }
}

void TestShutdown() {
    const Places places = MakePlaces("shutdown");
    FakeService service;
    Harness h(places, service);
    CHECK(h.Until([&] { return h.probe().listed(); }));
    BugReportPageProbe probe = h.probe();
    probe.SetAttach(false);
    probe.Describe("A report that is still being sent at shutdown");
    probe.Preview();
    CHECK(h.Until([&] { return probe.preview() != nullptr; }));
    service.Hold(true);
    probe.Send();
    CHECK(h.Until([&] { return service.waiting() == 1; }));
    const auto started = std::chrono::steady_clock::now();
    h.page().Shutdown();
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(2));
    CHECK(!h.page().busy());
    service.Hold(false);
    h.Frames(5);
    CHECK(!probe.result().has_value());
    CHECK(probe.history().reports().empty());
}

void TestNotConfigured() {
    const Places places = MakePlaces("offline");
    FakeService service;
    Harness h(places, service, 1.0f, "");
    CHECK(h.Until([&] { return h.probe().listed(); }));
    BugReportPageProbe probe = h.probe();
    probe.Describe("Nothing may be sent without a report service");
    probe.Preview();
    CHECK(h.Until([&] { return probe.preview() != nullptr; }));
    probe.Send();
    h.page().Refresh(true);
    h.Frames(10);
    CHECK(service.ops().empty() && !probe.result());
}

void TestScalesAndKeys() {
    for (const float scale : {1.0f, 1.25f, 1.5f, 2.25f}) {
        const Places places = MakePlaces("scale" + std::to_string(int(scale * 100)));
        FakeService service;
        Harness h(places, service, scale);
        CHECK(h.Until([&] { return h.probe().listed(); }));
        BugReportPageProbe probe = h.probe();
        probe.Describe("A problem shown at every display scale");
        probe.Send();
        CHECK(h.Until([&] { return probe.result() && !probe.uploading(); }));
        service.SetStatus(probe.result()->ticket, "awaiting_player_test", 3000, "Please try this build");
        h.page().Refresh(true);
        CHECK(h.Until([&] { return !probe.checking(); }));
        probe.Open(probe.result()->ticket);
        h.Frames(4);
        const ImGuiWindow* body = Harness::Body();
        CHECK(body != nullptr);
        if (body) CHECK(body->ScrollMax.x <= 0.5f);
        h.Key(ImGuiKey_Tab);
        h.Key(ImGuiKey_DownArrow);
        h.Key(ImGuiKey_GamepadDpadDown);
        CHECK(ImGui::GetCurrentContext()->NavId != 0);
        CHECK(h.launcher().page() == 1);
    }
}


PendingSubmissions PendingStore(const Places& places) {
    PendingSubmissions store(places.user / kPendingReportsFile);
    store.Load();
    return store;
}

void SendApproved(Harness& h, const char* text) {
    BugReportPageProbe probe = h.probe();
    CHECK(h.Until([&] { return probe.listed(); }));
    probe.SetAttach(false);
    probe.Describe(text);
    probe.Preview();
    CHECK(h.Until([&] { return probe.preview() != nullptr; }));
    probe.Send();
    CHECK(h.Until([&] { return !probe.sending() && probe.result().has_value(); }));
}

// Ages a harness past the moment the page starts its own work after opening.
void Settle(Harness& h) { h.Frames(150); }

void TestRecoveryAfterRestart() {
    const Places places = MakePlaces("recover");
    FakeService service;
    std::string body;
    {
        Harness h(places, service);
        service.LoseAnswers(2);
        SendApproved(h, "Accepted, but the answer never came back");
        CHECK(h.probe().result()->outcome == SendOutcome::kTimeout);
        CHECK(h.probe().history().reports().empty());
        const PendingSubmissions store = PendingStore(places);
        CHECK(store.entries().size() == 1 && !store.entries()[0].accepted());
        body = store.entries()[0].body;
        CHECK(service.reports() == 1);
    }
    CHECK(Has(body, "Accepted, but the answer never came back"));
    Harness h(places, service);
    BugReportPageProbe probe = h.probe();
    CHECK(h.Until([&] { return probe.history().reports().size() == 1; }));
    CHECK(probe.history().reports()[0].ticket == "CFB-AAAAAA");
    CHECK(service.reports() == 1);
    CHECK(Count(service.bodies(), body) == 3);
    CHECK(h.Until([&] { return PendingStore(places).entries().empty(); }));
    Settle(h);
    CHECK(Count(service.ops(), "incident.file") == 3);
}

void TestHistoryFailureAfterAcceptance() {
    const Places places = MakePlaces("history-fails");
    FakeService service;
    const fs::path blocker = places.user / "bug_reports.json.new";
    fs::create_directories(blocker);
    WriteBytes(blocker / "keep", "x");
    {
        Harness h(places, service);
        SendApproved(h, "Accepted while My reports cannot be saved");
        CHECK(h.probe().result()->outcome == SendOutcome::kSent);
        const PendingSubmissions store = PendingStore(places);
        CHECK(store.entries().size() == 1 && store.entries()[0].accepted() && store.entries()[0].ticket == "CFB-AAAAAA");
        CHECK(!fs::exists(places.user / kReportHistoryFile));
    }
    std::error_code ec;
    fs::remove_all(blocker, ec);
    Harness h(places, service);
    BugReportPageProbe probe = h.probe();
    CHECK(probe.history().Find("CFB-AAAAAA") != nullptr);
    CHECK(fs::exists(places.user / kReportHistoryFile));
    CHECK(PendingStore(places).entries().empty());
    Settle(h);
    CHECK(Count(service.ops(), "incident.file") == 1);
}

void TestExpiredSubmission() {
    const Places places = MakePlaces("expired");
    FakeService service;
    {
        PendingSubmissions store = PendingStore(places);
        ReportPackage package;
        package.request_id = NewRequestId();
        package.fields = {{"description", "Description", "Approved long ago"}, {"log_file", "Log file", SessionLogName(7)},
                          {"log_text", "Log", "line\n"}};
        CHECK(store.Add(PendingOf(package, NowMs() - 25ll * 3600 * 1000)));
    }
    Harness h(places, service);
    CHECK(h.Until([&] { return h.probe().listed(); }));
    Settle(h);
    CHECK(Count(service.ops(), "incident.file") == 0);
    CHECK(PendingStore(places).entries().size() == 1);
}

void TestDeletedWhileUnconfirmed() {
    const Places places = MakePlaces("deleted");
    FakeService service;
    {
        Harness h(places, service);
        service.LoseAnswers(2);
        SendApproved(h, "Taken, its answers lost, then deleted");
        CHECK(h.probe().result()->outcome == SendOutcome::kTimeout);
    }
    service.Delete("CFB-AAAAAA");
    {
        Harness h(places, service);
        CHECK(h.Until([&] { return PendingStore(places).entries().empty(); }));
        CHECK(h.probe().history().reports().empty());
        Settle(h);
        CHECK(Count(service.ops(), "incident.file") == 3);
        CHECK(service.reports() == 1);
    }
    Harness later(places, service);
    Settle(later);
    CHECK(Count(service.ops(), "incident.file") == 3);
}

void TestWrongService() {
    const Places places = MakePlaces("wrong-service");
    FakeService service;
    service.Identity("dcp-lobby");
    Harness h(places, service);
    SendApproved(h, "This must never reach another game's service");
    CHECK(h.probe().result()->outcome == SendOutcome::kUnsupportedProtocol);
    CHECK(service.ops().empty() && service.checks() >= 1);
    h.page().Refresh(true);
    Settle(h);
    CHECK(service.ops().empty());
}
} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = int(getpid());
#endif
    g_root = CanonicalTemp() / (std::string(kRootPrefix) + std::to_string(pid));
    std::error_code ec;
    if (!SafeRoot(g_root) || (fs::exists(g_root, ec) && !fs::remove_all(g_root, ec)) || !fs::create_directory(g_root, ec)) {
        std::printf("FAIL: could not create an isolated temporary folder\n");
        return 1;
    }
    TestOpeningAndSelection();
    TestSinglePressSend();
    TestFailureKeepsTheForm();
    TestMyReports();
    TestShutdown();
    TestRecoveryAfterRestart();
    TestHistoryFailureAfterAcceptance();
    TestExpiredSubmission();
    TestWrongService();
    TestDeletedWhileUnconfirmed();
    TestNotConfigured();
    TestScalesAndKeys();
    if (SafeRoot(g_root)) fs::remove_all(g_root, ec);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
