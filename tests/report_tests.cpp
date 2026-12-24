// Bug Report without a window or a live service: the privacy filter, the bounded log and its diagnostics block, the logs
// offered, the package and its preview, the crash attachment, My reports on disk, the protocol client over a scripted
// transport, TRG's HTTPS POST on a loopback server, and the launcher against the real Worker code run by Node on
// loopback (server/online/local/server.js, in-memory storage). Synthetic logs and minidumps in an isolated temporary
// folder; nothing is sent beyond 127.0.0.1.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <aclapi.h>
#include <io.h>
#include <process.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
using SOCKET = int;
constexpr SOCKET INVALID_SOCKET = -1;
inline int closesocket(SOCKET s) { return close(s); }
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "build_diagnostics.h"
#include "crash_dump.h"
#include "crash_report.h"
#include "crash_session.h"
#include "incident_report.h"
#include "net/online_config.h"
#include "puzzle_log.h"
#include "report_history.h"
#include "report_json.h"
#include "report_pending.h"
#include "report_scrubber.h"
#include "runtime_log.h"
#include "startup_stage.h"
#include "trg/download.h"
#include "trg/platform.h"
#include "utf8.h"

using namespace cfb;
namespace fs = std::filesystem;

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

constexpr const char* kRootPrefix = "cfb-report-tests-";
constexpr const char* kAdminToken = "cfb-report-tests-admin-token-0123456789";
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

// The one folder these tests write to: a fresh child of the system temporary folder, outside the source tree.
bool SafeRoot(const fs::path& root) {
    const fs::path temp = CanonicalTemp();
    std::error_code ec;
    const fs::path source = fs::weakly_canonical(CFB_SOURCE_DIR, ec);
    if (temp.empty() || ec || root.empty() || root.parent_path() != temp) return false;
    const std::string name = Utf8(root.filename());
    if (name.rfind(kRootPrefix, 0) != 0 || name == "." || name == ".." || name == ".git" || name == ".claude") return false;
    return root != source && !IsInside(root, source) && !IsInside(source, root);
}

bool MakeRoot() {
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = int(getpid());
#endif
    g_root = CanonicalTemp() / (std::string(kRootPrefix) + std::to_string(pid));
    if (!SafeRoot(g_root)) return false;
    std::error_code ec;
    if (fs::exists(g_root, ec)) fs::remove_all(g_root, ec);
    return fs::create_directory(g_root, ec) && !ec;
}

void RemoveRoot() {
    if (!SafeRoot(g_root)) return;
    std::error_code ec;
    fs::remove_all(g_root, ec);
}

fs::path Folder(const std::string& name) {
    const fs::path folder = g_root / name;
    std::error_code ec;
    fs::create_directories(folder, ec);
    return IsInside(folder, g_root) ? folder : fs::path{};
}

std::string ReadBytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void WriteBytes(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), std::streamsize(bytes.size()));
}

bool Has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

const int64_t kBase =
    std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() - 3600;

void SetWritten(const fs::path& path, int64_t unix_seconds) {
    std::error_code ec;
    fs::last_write_time(path, std::chrono::file_clock::from_sys(std::chrono::sys_seconds(std::chrono::seconds(unix_seconds))), ec);
}

void Put32(std::string& out, size_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i) out[at + i] = char(value >> (8 * i));
}

// MINIDUMP_HEADER, a comment stream naming the process and the log, and a thread list stream of `padding` bytes.
std::string MinidumpBytes(unsigned long process, const std::string& log_name, size_t padding, int64_t header_time = kBase) {
    char text[512];
    cfb_crash_dump_comment(text, sizeof(text), process, 0xC0000005ul, 77, log_name.c_str());
    const std::string comment = std::string(text) + '\0';
    constexpr size_t kHeader = 32, kDirectory = 2 * 12;
    std::string out(kHeader + kDirectory, '\0');
    std::memcpy(out.data(), "MDMP", 4);
    Put32(out, 4, 0xA793);
    Put32(out, 8, 2);
    Put32(out, 12, uint32_t(kHeader));
    Put32(out, 20, uint32_t(header_time));
    const uint32_t comment_rva = uint32_t(kHeader + kDirectory), threads_rva = comment_rva + uint32_t(comment.size());
    Put32(out, 32, 10);
    Put32(out, 36, uint32_t(comment.size()));
    Put32(out, 40, comment_rva);
    Put32(out, 44, 3);
    Put32(out, 48, uint32_t(padding));
    Put32(out, 52, threads_rva);
    out += comment;
    for (size_t i = 0; i < padding; ++i) out += char((i * 131 + 7) & 0xFF);
    return out;
}

std::string CrashLogText(uint64_t process) {
    CrashReport report{};
    report.event = "Windows unhandled exception";
    report.version = "0.1.0";
    report.game_build = "CUSA14836 1.00 USA";
    report.startup_stage = "guest entry";
    report.code = 0xC0000005u;
    report.address = 0x140001234;
    report.location = "catherine_full_body.exe+0x1234";
    report.parameter_count = 2;
    report.parameters[1] = 0x10;
    report.thread_id = 77;
    report.process_id = process;
    char block[4096];
    crash_report_format(&report, block, sizeof(block));
    std::string text = "[run] 2026-11-26T10:00:00\nLauncher: closed, starting the game\n";
    text += std::string(CFB_STARTUP_PREFIX) + "guest entry\n";
    text += block;
    text += "  rax=0000000000000000\n" CRASH_REPORT_RULE;
    text += "Minidump: dump (next to this log)\nCrash: the process ends with exit code 3\n";
    return text;
}

fs::path WriteLog(const fs::path& folder, unsigned number, const std::string& text, int64_t written = kBase) {
    const fs::path path = folder / SessionLogName(number);
    WriteBytes(path, text);
    SetWritten(path, written);
    return path;
}

// A crashed session's log and its own valid minidump of `padding` stream bytes.
fs::path WriteCrash(const fs::path& folder, unsigned number, size_t padding, uint64_t process = 4242) {
    const fs::path log = WriteLog(folder, number, CrashLogText(process));
    const fs::path dump = folder / DumpNamesOf(SessionLogName(number)).front();
    WriteBytes(dump, MinidumpBytes((unsigned long)process, SessionLogName(number), padding));
    SetWritten(dump, kBase);
    return log;
}

std::vector<std::string> DiagnosticsBlock(size_t detail_lines, bool partial = false) {
    std::vector<std::string> lines{kDiagnosticsBegin, "format 1; read-only: nothing was installed, extracted, patched or executed",
                                   "[SOURCE]", "  kind: package"};
    if (partial) lines.push_back("  eboot.bin: NOT EVALUATED: the package's file system cannot be read (encrypted for a console)");
    lines.push_back("[EXECUTABLE]");
    for (size_t i = 0; i < detail_lines; ++i) {
        char line[200];
        std::snprintf(line, sizeof(line), "  import %04zu: NID gX5UXbqzTVc#libkernel at RVA 0x%06zx sha256 %064zx", i, 0x1000 + i * 16, i);
        lines.push_back(line);
    }
    lines.push_back("[SUMMARY]");
    lines.push_back("  identity: Catherine: Full Body CUSA14836, unsupported APP_VER 01.02");
    lines.push_back("  executable fingerprint: expected 715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d, found "
                    "a3f1b2c4d5e6f708192a3b4c5d6e7f8091a2b3c4d5e6f708192a3b4c5d6e7f80");
    lines.push_back("  remaining requirements for support:");
    lines.push_back("    - a GameBuild entry in launcher/game_profile.cpp");
    lines.push_back("  This report does not show that the build can be supported, and no feature or build was enabled.");
    lines.push_back(kDiagnosticsEnd);
    return lines;
}

std::string Joined(const std::vector<std::string>& lines) {
    std::string text;
    for (const std::string& line : lines) text += line + "\n";
    return text;
}

// Everything the code under test prints while `work` runs.
std::string CaptureOutput(const std::function<void()>& work) {
    const fs::path file = g_root / "captured.txt";
    std::fflush(stdout);
#ifdef _WIN32
    const int saved = _dup(_fileno(stdout));
    FILE* sink = _wfopen(file.c_str(), L"wb");
    if (!sink || saved < 0) return {};
    _dup2(_fileno(sink), _fileno(stdout));
    work();
    std::fflush(stdout);
    _dup2(saved, _fileno(stdout));
    _close(saved);
#else
    const int saved = dup(fileno(stdout));
    FILE* sink = std::fopen(file.c_str(), "wb");
    if (!sink || saved < 0) return {};
    dup2(fileno(sink), fileno(stdout));
    work();
    std::fflush(stdout);
    dup2(saved, fileno(stdout));
    close(saved);
#endif
    std::fclose(sink);
    return ReadBytes(file);
}

PrivateFacts Facts(std::vector<std::string> secrets = {}) {
    PrivateFacts facts;
    facts.user_names = {"Marisol", "marisol.k"};
    facts.machine_names = {"MARISOL-DESKTOP"};
    facts.profile_folders = {"C:\\Users\\Marisol"};
    facts.install_folders = {"D:\\Games\\Catherine Full Body PC"};
    facts.secrets = std::move(secrets);
    return facts;
}

ReportFacts TestFacts() { return {"0.1.0", "CUSA14836 1.00 USA", "APP_VER 1.00 \xC2\xB7 VERSION 1.00", "CUSA14836", "Windows 11 (build 26200)"}; }

// ---- Privacy filter -------------------------------------------------------------------------------------------------

void TestScrubber() {
    const std::string receipt(64, 'a');
    const PrivateFacts facts = Facts({receipt});
    const auto scrub = [&](const std::string& text) { return ScrubText(text, facts); };

    const std::string paths = scrub("Launcher: settings file C:\\Users\\Marisol\\AppData\\Local\\cfb\\cfb.ini\n"
                                    "Loader: app0 D:\\Games\\Catherine Full Body PC\\game\\prepared\\CUSA14836-1.00\\eboot.bin\n"
                                    "open E:\\Private Stuff\\Marisol notes\\save.bin failed\n"
                                    "share \\\\nas-01\\backup\\cfb\\save0\\data.bin\n"
                                    "home /home/marisol/.local/share/cfb/log.txt\n");
    CHECK(!Has(paths, "Marisol") && !Has(paths, "marisol") && !Has(paths, "Private Stuff") && !Has(paths, "nas-01"));
    CHECK(Has(paths, "<home>\\AppData\\Local\\cfb\\cfb.ini"));
    CHECK(Has(paths, "<install>\\game\\prepared\\CUSA14836-1.00\\eboot.bin"));
    CHECK(Has(paths, "<folder>\\save.bin"));
    CHECK(Has(paths, "<network-path>"));

    const std::string names = scrub("user Marisol on MARISOL-DESKTOP; peer marisol.k says hi\n");
    CHECK(!Has(names, "Marisol") && !Has(names, "MARISOL-DESKTOP") && Has(names, "<user>") && Has(names, "<computer>"));

    const std::string secrets = scrub("password=hunter2 token: abcdef123 Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.sig\n"
                                      "receipt " + receipt + " receipt=0123abcd passcode=0000000000000000000000000000000\n"
                                      "fetch https://cdn.example.com/files/pack.zip?sig=AbC123&expires=99#frag and "
                                      "https://user:pw@example.org/x\n"
                                      "contact marisol.k@example.com about it\n");
    for (const char* leaked : {"hunter2", "abcdef123", "eyJhbGciOiJIUzI1NiJ9", "0123abcd", "AbC123", "expires=99", "user:pw",
                               "@example.com", "0000000000000000000000000000000"}) {
        CHECK(!Has(secrets, leaked));
    }
    CHECK(!Has(secrets, receipt));
    CHECK(Has(secrets, "https://cdn.example.com/files/pack.zip?sig=<secret>&expires=<secret>"));
    CHECK(Has(secrets, "<email>"));

    const std::string addresses = scrub("peer 203.0.113.45:9000 and 2001:db8::1 via 127.0.0.1; driver 566.36.0.0, Vulkan 1.3.280\n");
    CHECK(!Has(addresses, "203.0.113.45") && !Has(addresses, "2001:db8::1"));
    CHECK(Has(addresses, "127.0.0.1") && Has(addresses, "566.36.0.0") && Has(addresses, "1.3.280"));

    // What a report is for stays exactly as it was.
    const std::vector<std::string> technical = {
        "eboot.bin SHA-256 715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d",
        "  import 0012: NID gX5UXbqzTVc#libkernel at RVA 0x0012c0 bound to host",
        "  libc.prx mapped at 0x0000000801000000 size 0x1c000, SELF segment 2 -> ELF PT_LOAD 1",
        "Crash: exception 0xC0000005 (ACCESS_VIOLATION) at catherine_full_body.exe+0x1234 in module libSceFios2.prx",
        "  #3 0x00007ff6a1b2c3d4 catherine_full_body.exe!RuntimeThreadEntry+0x44",
        "GPU: NVIDIA GeForce RTX 4070 (vendor 0x10de, device 0x2786), driver 566.36.0.0, Vulkan 1.3.280",
        "Vulkan device lost in vkQueueSubmit (submit), result -4, tick 123456",
        "game build CUSA14836 1.00 USA, TITLE_ID CUSA14836, CONTENT_ID UP2611-CUSA14836_00-CATHERINEFBUS009",
        "[12:34:56.789] Runtime: frame 4801 took 16.7 ms",
    };
    for (const std::string& line : technical) {
        const std::string scrubbed = scrub(line + "\n");
        CHECK(scrubbed == line + "\n");
        if (scrubbed != line + "\n") std::printf("  scrubbed: %s", scrubbed.c_str());
    }
    for (const std::string& line : DiagnosticsBlock(5, true)) CHECK(scrub(line + "\n") == line + "\n");

    CHECK(scrub("a\r\nb\x01" "c\x7f\n\xff\xfe") == "a\nbc\n??");
    const std::string tabs = scrub("col1\tcol2\n");
    CHECK(tabs == "col1\tcol2\n");
}

// ---- The bounded log -------------------------------------------------------------------------------------------------

std::string Filler(size_t lines, const char* prefix) {
    std::string text;
    for (size_t i = 0; i < lines; ++i) {
        char line[160];
        std::snprintf(line, sizeof(line), "%s %06zu: Runtime: something happened at 0x%08zx\n", prefix, i, i * 4096);
        text += line;
    }
    return text;
}

bool WholeLines(const std::string& fitted, const std::string& original) {
    size_t start = 0;
    while (start < fitted.size()) {
        const size_t end = std::min(fitted.find('\n', start), fitted.size());
        const std::string line = fitted.substr(start, end - start);
        if (line.rfind("[... ", 0) != 0 && !Has(original, line + "\n") && !original.ends_with(line)) return false;
        start = end + 1;
    }
    return true;
}

// The reduction is exercised at a budget the fixtures exceed; the production limit is checked in TestLargeLogs.
constexpr size_t kReducedBudget = 64 * 1024;

void TestFitLog() {
    bool clipped = true;
    const std::string small = "Launcher: opening\nRuntime: guest thread started\n";
    CHECK(FitReportLog(small, kReducedBudget, clipped) == small);
    CHECK(!clipped);

    const std::string big = "Launcher: version 0.1.0\nLauncher: GPU NVIDIA\n" + Filler(4000, "mid") + "Crash: the last line\n";
    const std::string fitted = FitReportLog(big, kReducedBudget, clipped);
    CHECK(clipped);
    CHECK(fitted.size() <= kReducedBudget);
    CHECK(fitted.rfind("Launcher: version 0.1.0\n", 0) == 0);
    CHECK(fitted.ends_with("Crash: the last line\n"));
    CHECK(Has(fitted, "lines left out here to fit the report ...]"));
    CHECK(WholeLines(fitted, big));

    const std::string block = Joined(DiagnosticsBlock(120));
    const std::string with_block = "Launcher: version 0.1.0\n" + Filler(2000, "before") + block + Filler(2000, "after") + "Launcher: closed\n";
    const std::string kept = FitReportLog(with_block, kReducedBudget, clipped);
    CHECK(clipped);
    CHECK(kept.size() <= kReducedBudget);
    CHECK(Has(kept, block));
    CHECK(kept.rfind("Launcher: version 0.1.0\n", 0) == 0);
    CHECK(kept.ends_with("Launcher: closed\n"));
    CHECK(WholeLines(kept, with_block));

    const std::vector<std::string> huge_lines = DiagnosticsBlock(1500);
    const std::string huge = Filler(100, "before") + Joined(huge_lines) + Filler(100, "after");
    const std::string reduced = FitReportLog(huge, kReducedBudget, clipped);
    CHECK(reduced.size() <= kReducedBudget);
    CHECK(Has(reduced, std::string(kDiagnosticsBegin) + "\nformat 1;"));
    const size_t summary = reduced.find("[SUMMARY]\n");
    CHECK(summary != std::string::npos);
    CHECK(Has(reduced.substr(summary), Joined({huge_lines.end() - 7, huge_lines.end()})));
    CHECK(Has(reduced, "  import 0000: NID gX5UXbqzTVc#libkernel"));
    const size_t omitted = reduced.find("[... ", reduced.find(kDiagnosticsBegin));
    CHECK(omitted != std::string::npos && omitted < summary);
    CHECK(WholeLines(reduced, huge));
    for (size_t at = reduced.find("sha256 "); at != std::string::npos; at = reduced.find("sha256 ", at + 1)) {
        const std::string hash = reduced.substr(at + 7, 64);
        CHECK(hash.size() == 64 && std::all_of(hash.begin(), hash.end(), [](char c) { return std::isxdigit((unsigned char)c); }));
    }

    const std::string partial = Joined(DiagnosticsBlock(10, true)) + Filler(3000, "after");
    const std::string fitted_partial = FitReportLog(partial, kReducedBudget, clipped);
    CHECK(Has(fitted_partial, Joined(DiagnosticsBlock(10, true))));
    CHECK(fitted_partial.size() <= kReducedBudget);
}

// ---- The puzzle capture in a report ----------------------------------------------------------------------------------

std::string PuzzleLogSection(const char* kind, unsigned index, const std::string& visible, const std::string& text,
                             const std::string& fixture) {
    std::vector<char> out(2 * (visible.size() + text.size() + fixture.size()) + 4096);
    std::vector<uint8_t> scratch(text.size() + fixture.size() + 4096);
    const size_t size = cfb_puzzle_log_section(out.data(), out.size(), kind, index, visible.data(), visible.size(), text.data(),
                                               text.size(), reinterpret_cast<const uint8_t*>(fixture.data()), fixture.size(),
                                               scratch.data(), scratch.size());
    CHECK(size > 0);
    return std::string(out.data(), size);
}

std::string EpisodeText(unsigned episode, size_t steps, const std::string& extra = "") {
    std::string text = "EPISODE " + std::to_string(episode) +
                       " | pull (action 3) | actor 1047de72a0 | stage 1 floor 1 difficulty 2 | steps 12 before, 90 after | events 4 "
                       "(dropped 0)\n" + extra;
    for (size_t i = 0; i < steps; ++i) {
        char line[220];
        std::snprintf(line, sizeof(line),
                      "  after frame=%zu ns=%zu rendered=%zu action=3 tick=%zu state=%zx/0 grid=(%zu,18,13) target=(7,18,13) "
                      "below_actor=1/104aaf0460/0/kind1\n",
                      7000 + 2 * i + episode * 1000, 606245027319500 + i * 16666666, 6998 + 2 * i, i % 14, 0x2001 + i / 30, i % 8);
        text += line;
    }
    return text;
}

std::string EpisodeFixture(unsigned episode, const std::string& extra = "") {
    std::string bytes(4096, '\0');
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = char((i * 7 + episode * 13) % 251 < 40 ? (i * 31 + episode) & 0xff : 0);
    return bytes + extra;
}

struct PuzzleLog {
    std::string text, whole_text, whole_fixture, start;
};

// A gameplay session as the game writes it: episode sections as they complete, then TIMING VALIDATION and the final
// section with the whole capture. `private_text` goes into episode 1 and so into the whole capture; `private_fixture`
// into episode 2's fixture.
PuzzleLog MakePuzzleLog(size_t steps, const std::string& private_text = "", const std::string& private_fixture = "") {
    PuzzleLog log;
    log.start = "PUZZLE CAPTURE START | format 1 | boot image SHA-256 b0a3b576c138dbf396bfba16fd03fe090cfeb9d62cc07e3863ec19cb0a541498 | "
                "engine 60 FPS | build CUSA14836-1.00 | image base 0x800000000 | board owner RVA 0xb5ca48";
    const std::string header = "PUZZLE CAPTURE | build CUSA14836-1.00 | grid: board owner RVA 0xb5ca48 +0x78260 verified | episodes 4 "
                               "(pull 4, push 0) | pulls not stored 9\nCapture usable: yes\n";
    log.text = "Launcher: version 0.1.0\nLauncher: build CUSA14836 1.00 USA: executable family CUSA14836-1.00\n"
               "Launcher: closed, starting the game\n" + std::string(CFB_STARTUP_PREFIX) + "guest entry\n"
               "Render resolution: requested 1440p\nFrame rate: 60 FPS\nWindow: Windowed\n" + Filler(100, "start") + log.start + "\n";
    log.whole_text = "Boot image SHA-256 b0a3b576c138dbf396bfba16fd03fe090cfeb9d62cc07e3863ec19cb0a541498 | engine 60 FPS\n" + header;
    for (unsigned e = 1; e <= 4; ++e) {
        const std::string episode = EpisodeText(e, steps, e == 1 ? private_text : "");
        const std::string fixture = EpisodeFixture(e, e == 2 ? private_fixture : "");
        log.text += Filler(80, "play") + PuzzleLogSection("episode", e, episode, episode, fixture);
        log.whole_text += episode;
        log.whole_fixture += fixture;
    }
    log.text += "Session: ended normally\n\nTIMING VALIDATION\n"
                "Requested FPS: 60 | Engine target: 60 FPS | Display refresh: 60.000000 | Effective VSync: off\n"
                "Block occupancy: 14 push/pull moves | destination committed at the player's completion 14\n"
                "Build: CUSA14836-1.00 | Gameplay: ps4-estimates.r1 | Baseline compatibility: compatible\n"
                "Overall result: PARTIAL VALIDATION | Confirmed regressions: 0\n";
    log.text += PuzzleLogSection("final", 4, header + "Episodes 1 to 4: in the episode sections above\n", log.whole_text, log.whole_fixture);
    log.text += "PUZZLE CAPTURE: embedded in this log (final section, 4 episodes written as they completed); support and rendering "
                "unverified\nSession: log kept (it holds diagnostics)\n";
    return log;
}

// The PAYLOAD and DATA lines of the section whose BEGIN line starts with `begin`.
std::string PayloadLines(const std::string& log, const std::string& begin) {
    const size_t section = log.find(std::string(CFB_PUZZLE_LOG_BEGIN) + begin);
    const size_t from = log.find("PUZZLE PAYLOAD | ", section);
    const size_t to = log.find(CFB_PUZZLE_LOG_END, from);
    return section == std::string::npos || from == std::string::npos || to == std::string::npos ? std::string("missing")
                                                                                               : log.substr(from, to - from);
}

std::vector<std::string> LinesStarting(const std::string& text, std::string_view prefix) {
    std::vector<std::string> found;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        if (std::string_view(text).substr(at, end - at).starts_with(prefix)) found.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    return found;
}

void TestPuzzleReport() {
    const PuzzleLog log = MakePuzzleLog(260);
    CHECK(log.text.size() > 2 * kReducedBudget);
    bool clipped = false;
    const std::string fitted = FitReportLog(log.text, kReducedBudget, clipped);
    CHECK(clipped && fitted.size() <= kReducedBudget);
    const std::string first = fitted.substr(0, fitted.find('\n'));
    CHECK(first.rfind("Bug Report: left out to stay within 64 KiB: ", 0) == 0);
    CHECK(Has(first, "the encoded captures of 4 earlier sections (the final 4 one holds the retained capture)"));
    CHECK(Has(first, "puzzle step records (the encoded capture holds the retained ones)"));
    CHECK(!Has(first, "TIMING VALIDATION") && !Has(first, "start record"));
    const std::string rest = fitted.substr(first.size() + 1);
    CHECK(rest.rfind("Launcher: version 0.1.0\n", 0) == 0 && rest.ends_with("Session: log kept (it holds diagnostics)\n"));
    CHECK(WholeLines(rest, log.text));
    CHECK(Has(fitted, log.start + "\n"));
    for (std::string_view mark : {std::string_view(CFB_PUZZLE_LOG_BEGIN), std::string_view(CFB_PUZZLE_LOG_END), std::string_view("EPISODE "),
                                  std::string_view("PUZZLE PAYLOAD | ")}) {
        for (const std::string& line : LinesStarting(log.text, mark)) CHECK(Has(fitted, line + "\n"));
    }
    CHECK(Has(fitted, PayloadLines(log.text, "final 4")));
    CHECK(Has(PayloadLines(log.text, "final 4"), "| text " + std::to_string(log.whole_text.size()) + " | fixture " +
                                                     std::to_string(log.whole_fixture.size()) + " | "));
    CHECK(Has(fitted, log.text.substr(log.text.find("TIMING VALIDATION\n"), log.text.find(CFB_PUZZLE_LOG_BEGIN "final") -
                                                                             log.text.find("TIMING VALIDATION\n"))));
    // What was kept still decodes to the whole capture: lengths and CRC-32 of the text and fixture match.
    const ReportPuzzle kept = CheckPuzzleCapture(fitted, fitted, Facts());
    CHECK(kept.text == fitted);
    CHECK(kept.capture == "complete (final section, 4 episodes, 4 episode sections)");

    // A budget too small for the whole capture names it instead of sending part of it.
    const std::string small = FitReportLog(log.text, 12 * 1024, clipped);
    CHECK(small.size() <= 12 * 1024 && Has(small, log.start + "\n"));
    CHECK(Has(small.substr(0, small.find('\n')), "the encoded capture of final 4"));
    CHECK(!Has(small, "PUZZLE DATA "));

    // The privacy filter cannot see inside the encoding: a capture holding a private fact is never sent.
    const PuzzleLog leaky = MakePuzzleLog(40, "  note: user Marisol\n", std::string("M\0A\0R\0I\0S\0O\0L\0", 14));
    const std::string scrubbed = ScrubText(leaky.text, Facts());
    CHECK(!Has(scrubbed, "Marisol"));
    const ReportPuzzle filtered = CheckPuzzleCapture(leaky.text, scrubbed, Facts());
    CHECK(Has(filtered.capture, "the encoded capture of final 4 was left out: it holds private details"));
    CHECK(Has(filtered.capture, "the encoded capture of episode 1 was left out: it holds private details"));
    CHECK(Has(filtered.capture, "the encoded capture of episode 2 was left out: it holds private details"));
    CHECK(!Has(filtered.capture, "episode 3 was left out") && !Has(filtered.capture, "episode 4 was left out"));
    CHECK(Has(filtered.text, PayloadLines(leaky.text, "episode 3")) && Has(filtered.text, PayloadLines(leaky.text, "episode 4")));
    CHECK(!Has(filtered.text, PayloadLines(leaky.text, "final 4")));
    CHECK(LinesStarting(filtered.text, "PUZZLE PAYLOAD | format 1 | none (left out by the Bug Report)").size() == 3);
    CHECK(LinesStarting(filtered.text, CFB_PUZZLE_LOG_END).size() == 5);
    const ReportPuzzle clean = CheckPuzzleCapture(log.text, log.text, PrivateFacts());
    CHECK(clean.text == log.text);

    // A damaged encoded line is left out; an encoded line the filter changed is sent as the game wrote it.
    std::string damaged = log.text;
    const size_t data = damaged.find("PUZZLE DATA ", damaged.find(CFB_PUZZLE_LOG_BEGIN "episode 3"));
    damaged[data + 20] = damaged[data + 20] == 'A' ? 'B' : 'A';
    CHECK(Has(CheckPuzzleCapture(damaged, damaged, PrivateFacts()).capture, "the encoded capture of episode 3 was left out: it is damaged"));
    std::string mangled = log.text;
    const size_t line_end = mangled.find('\n', data);
    mangled.replace(data + 12, line_end - data - 12, "<user>");
    const ReportPuzzle restored = CheckPuzzleCapture(log.text, mangled, PrivateFacts());
    CHECK(restored.text == log.text && !Has(restored.capture, "left out"));

    // Older logs and logs without a capture say so.
    CHECK(CheckPuzzleCapture("a\nPUZZLE CAPTURE: saved beside this log (.puzzle.txt)\n", "a\nPUZZLE CAPTURE: saved beside this log (.puzzle.txt)\n",
                             Facts()).capture == "in side files beside the log, not sent (older format)");
    CHECK(CheckPuzzleCapture("Launcher: opening\n", "Launcher: opening\n", Facts()).capture == "none");
    const std::string interrupted = log.text.substr(0, log.text.find("Session: ended normally"));
    const ReportPuzzle partial = CheckPuzzleCapture(interrupted, interrupted, Facts());
    CHECK(partial.capture == "incomplete (no final section, 4 episode sections)");

    // The report's log is the gameplay session, not the launcher session it was sent from, and says what it holds.
    const fs::path logs = Folder("puzzle-logs");
    WriteLog(logs, 74, log.text, kBase - 600);
    const fs::path running = WriteLog(logs, 75, "Launcher: opening\nBug report: the report service was not confirmed (service_not_found)\n", kBase);
    const std::vector<ReportLog> found = FindReportLogs(logs, running);
    CHECK(found.size() == 2);
    if (found.size() != 2) return;
    const size_t chosen = DefaultReportLog(found);
    CHECK(found[chosen].name() == SessionLogName(74));
    CHECK(Has(ReportSessionLine(found[chosen], log.text, "complete"),
              "Bug Report session: " + SessionLogName(74) + " | Last gameplay | build CUSA14836-1.00 | frame rate requested 60 | Engine "
              "target: 60 FPS | Display refresh: 60.000000 | Effective VSync: off | render 1440p | window Windowed | puzzle capture complete"));
    const std::optional<ReportPackage> package =
        BuildReportPackage("The block slid after I let go of the ledge", found[chosen], TestFacts(), Facts(), false);
    CHECK(package.has_value());
    if (!package) return;
    const std::string& text = package->Value("log_text");
    CHECK(text.size() <= kMostReportLogBytes && package->Value("log_clipped") == "no");
    CHECK(text.rfind("Bug Report session: " + SessionLogName(74) + " | Last gameplay", 0) == 0);
    CHECK(Has(text.substr(0, text.find('\n')), "| puzzle capture complete (final section, 4 episodes, 4 episode sections)"));
    CHECK(Has(text, PayloadLines(log.text, "final 4")));
    CHECK(Has(ReportPreviewText(*package), PayloadLines(log.text, "final 4")));
}

// ---- The log limit of the whole pipeline ----------------------------------------------------------------------------

// A log of exactly `size` bytes: a first line, `unit` repeated, then one filler line to the size.
std::string ExactLog(size_t size, const std::string& unit = "Runtime: heartbeat ok\n") {
    std::string text = "Launcher: version 0.1.0\n";
    while (text.size() + unit.size() + 80 < size) text += unit;
    const size_t rest = size - text.size();
    return text + "Runtime: " + std::string(rest - 10, 'x') + "\n";
}

std::optional<ReportPackage> LargeReportPackage(const fs::path& logs, unsigned number, const std::string& text) {
    const fs::path path = WriteLog(logs, number, text);
    const std::string name = SessionLogName(number);
    for (const ReportLog& log : FindReportLogs(logs, path)) {
        if (log.name() == name) return BuildReportPackage("The block slid after I let go of the ledge", log, TestFacts(), Facts(), false);
    }
    return std::nullopt;
}

void TestLargeLogs() {
    CHECK(kMostReportLogBytes == 1048576);
    CHECK(kMostReportRequestBytes == 2 * kMostReportLogBytes + 64 * 1024);
    const fs::path logs = Folder("large-logs");
    const unsigned probed = 200;
    unsigned number = probed;
    const std::optional<ReportPackage> probe = LargeReportPackage(logs, number++, ExactLog(1024));
    CHECK(probe.has_value());
    if (!probe) return;
    const std::string session = probe->Value("log_text").substr(0, probe->Value("log_text").find('\n') + 1);
    CHECK(session.rfind("Bug Report session: " + SessionLogName(probed) + " | ", 0) == 0);
    // The session line names the log it describes; nothing else in it depends on these logs.
    const auto session_of = [&](unsigned log) {
        std::string line = session;
        const std::string name = SessionLogName(probed);
        const size_t at = line.find(name);
        if (at != std::string::npos) line.replace(at, name.size(), SessionLogName(log));
        return line;
    };

    // A log that fits is sent whole: every line, nothing marked as left out.
    for (const size_t size : {size_t(64) << 10, size_t(256) << 10, size_t(512) << 10}) {
        const std::string log = ExactLog(size);
        CHECK(ScrubText(log, Facts()) == log);
        const unsigned sent = number++;
        const std::optional<ReportPackage> package = LargeReportPackage(logs, sent, log);
        CHECK(package.has_value());
        if (!package) continue;
        CHECK(package->Value("log_clipped") == "no" && package->Value("log_text") == session_of(sent) + log);
    }

    // Exactly the limit is whole; one byte more is reduced and says so.
    const size_t room = kMostReportLogBytes - session.size();
    const std::string exact = ExactLog(room);
    const unsigned limit_log = number++;
    const std::optional<ReportPackage> at_limit = LargeReportPackage(logs, limit_log, exact);
    CHECK(at_limit.has_value());
    if (at_limit) {
        CHECK(at_limit->Value("log_text").size() == kMostReportLogBytes && at_limit->Value("log_clipped") == "no");
        CHECK(at_limit->Value("log_text") == session_of(limit_log) + exact);
    }
    const unsigned over_log = number++;
    const std::optional<ReportPackage> over = LargeReportPackage(logs, over_log, ExactLog(room + 1));
    CHECK(over.has_value());
    if (over) {
        const std::string& text = over->Value("log_text");
        CHECK(text.size() <= kMostReportLogBytes && over->Value("log_clipped") == "yes");
        CHECK(text.rfind(session_of(over_log), 0) == 0 && Has(text, "Launcher: version 0.1.0\n") && Has(text, "lines left out here to fit the report ...]"));
    }

    // A capture of four episodes and the later play fits whole, payloads included, and keeps its integrity.
    const PuzzleLog puzzle = MakePuzzleLog(260);
    CHECK(puzzle.text.size() > 2 * kReducedBudget && puzzle.text.size() < kMostReportLogBytes / 2);
    const std::optional<ReportPackage> whole = LargeReportPackage(logs, number++, puzzle.text);
    CHECK(whole.has_value());
    if (whole) {
        const std::string& text = whole->Value("log_text");
        CHECK(whole->Value("log_clipped") == "no" && text.size() < kMostReportLogBytes);
        CHECK(text.substr(text.find('\n') + 1) == puzzle.text);
        CHECK(!Has(text.substr(0, text.find('\n')), "left out"));
        for (const char* section : {"episode 1", "episode 2", "episode 3", "episode 4", "final 4"}) {
            CHECK(Has(text, PayloadLines(puzzle.text, section)));
        }
        CHECK(CheckPuzzleCapture(puzzle.text, puzzle.text, PrivateFacts()).text == puzzle.text);
    }

    // Multibyte text and the JSON escapes of quotes, tabs and newlines survive the request; the body stays within what the
    // service accepts, also for a log made of nothing the JSON must escape.
    std::string utf8 = "Launcher: version 0.1.0\n";
    while (utf8.size() < 600 * 1024) utf8 += "Runtime: \xE2\x82\xAC \xC3\xB1 \xE6\x97\xA5\xE6\x9C\xAC \"quoted\" tab\there done\n";
    for (const std::string& log : {utf8, ExactLog(room, std::string(63, '"') + "\n")}) {
        const std::optional<ReportPackage> package = LargeReportPackage(logs, number++, log);
        CHECK(package.has_value());
        if (!package) continue;
        const std::string body = ReportRequestBody(*package).dump();
        CHECK(body.size() <= kMostReportRequestBytes);
        const std::optional<Json> parsed = Json::parse(body, 8);
        CHECK(parsed.has_value() && (*parsed)["log_text"].as_string() == package->Value("log_text"));
    }
}

// ---- Logs, package, preview and attachment ---------------------------------------------------------------------------

void TestLogsAndPackage() {
    const fs::path logs = Folder("logs");
    WriteLog(logs, 1, "Launcher: opening\nLauncher: closed\n", kBase - 400);
    WriteLog(logs, 2, "Launcher: opening\nLauncher: closed, starting the game\n" + std::string(CFB_STARTUP_PREFIX) +
                          "guest entry\nRuntime: clean exit\n" RUNTIME_LOG_CLEAN_EXIT_LINE "\n", kBase - 300);
    WriteCrash(logs, 3, 70000);
    const fs::path running = WriteLog(logs, 4, "Launcher: opening\nLauncher: install failed\n" + Joined(DiagnosticsBlock(8, true)), kBase + 5);
    WriteBytes(logs / "notes.txt", "C:\\Users\\Marisol\\secret.txt\n");
    WriteBytes(logs / "catherine_full_body_12.log", "wrong name\n");

    const std::vector<ReportLog> found = FindReportLogs(logs, running);
    CHECK(found.size() == 3);
    if (found.size() != 3) return;
    CHECK(found[0].name() == SessionLogName(4) && found[0].running && found[0].role == LogRole::kCurrentSession);
    CHECK(found[0].diagnostics && found[0].partial_diagnostics && !found[0].Crashed());
    CHECK(found[1].name() == SessionLogName(3) && found[1].Crashed() && found[1].CanAttachDump());
    CHECK(found[2].name() == SessionLogName(2) && !found[2].Crashed() && found[2].started_game);
    CHECK(DefaultReportLog(found) == 1);
    CHECK(DiagnosticsLog(found) == size_t(0));
    CHECK(DefaultAttachCrashReport(found[1]));
    CHECK(!DefaultAttachCrashReport(found[0]));

    const std::string receipt(64, 'b');
    std::string failure;
    const std::optional<ReportPackage> diagnosed =
        BuildReportPackage("  The installer refused my copy of the game.  ", found[0], TestFacts(), Facts({receipt}), false, &failure);
    CHECK(diagnosed.has_value());
    if (diagnosed) {
        CHECK(diagnosed->Value("description") == "The installer refused my copy of the game.");
        CHECK(diagnosed->Value("log_file") == SessionLogName(4));
        CHECK(diagnosed->Value("log_clipped") == "no");
        CHECK(Has(diagnosed->Value("log_text"), Joined(DiagnosticsBlock(8, true))));
        CHECK(!diagnosed->attachment && !diagnosed->attachment_requested);
        CHECK(diagnosed->request_id.size() == 32);
        const std::string preview = ReportPreviewText(*diagnosed);
        const Json body = ReportRequestBody(*diagnosed);
        for (const ReportField& field : diagnosed->fields) {
            CHECK(body[field.key].as_string() == field.value);
            CHECK(Has(preview, field.value));
        }
        CHECK(Has(preview, "Crash report: not attached"));
        CHECK(!body.has("dump_file") && !body.has("receipt"));
        CHECK(body["request_id"].as_string() == diagnosed->request_id);
        CHECK(!Has(body.dump(), receipt) && !Has(preview, receipt));
    }

    const std::optional<ReportPackage> crash = BuildReportPackage("The game crashed after the intro", found[1], TestFacts(), Facts(), true);
    CHECK(crash && crash->attachment && crash->attachment->name == "catherine_full_body_003.dmp");
    if (crash && crash->attachment) {
        const Json body = ReportRequestBody(*crash);
        CHECK(body["dump_file"].as_string() == "catherine_full_body_003.dmp");
        CHECK(uint64_t(body["dump_bytes"].as_int()) == crash->attachment->bytes);
        CHECK(body["dump_sha256"].as_string() == crash->attachment->sha256);
        const std::string preview = ReportPreviewText(*crash);
        CHECK(Has(preview, "catherine_full_body_003.dmp (") && Has(preview, "will be attached as a separate file"));
        CHECK(Has(preview, "may contain fragments of process memory and personal information"));
        CHECK(!Has(preview, "MDMP"));
        CHECK(crash->attachment->chunks == size_t((crash->attachment->bytes + kDumpChunkBytes - 1) / kDumpChunkBytes));
    }
    const std::optional<ReportPackage> unchecked = BuildReportPackage("The game crashed after the intro", found[1], TestFacts(), Facts(), false);
    CHECK(unchecked && !unchecked->attachment && !ReportRequestBody(*unchecked).has("dump_file"));
    CHECK(crash && unchecked && crash->request_id != unchecked->request_id);

    CHECK(CheckDraft("short", true) == DraftProblem::kDescriptionTooShort);
    CHECK(CheckDraft("   \n  0123456789  ", true) == DraftProblem::kNone);
    CHECK(CheckDraft("A long enough description", false) == DraftProblem::kNoLog);
    std::string none;
    CHECK(!BuildReportPackage("   ", found[1], TestFacts(), Facts(), false, &none) && !none.empty());

    // A log that disappeared after it was listed is never replaced by another one.
    fs::remove(found[2].path());
    std::string gone;
    CHECK(!BuildReportPackage("The second session misbehaved", found[2], TestFacts(), Facts(), false, &gone));
    CHECK(gone == "The selected log could not be read.");
}

void TestDumpAssociation() {
    const fs::path folder = Folder("dumps");
    const auto listed = [&](unsigned number) -> std::optional<ReportLog> {
        for (const ReportLog& log : FindReportLogs(folder, {}, 20)) {
            if (log.name() == SessionLogName(number)) return log;
        }
        return std::nullopt;
    };
    WriteCrash(folder, 10, 500);
    CHECK(listed(10) && listed(10)->CanAttachDump());

    WriteLog(folder, 11, CrashLogText(4242));
    CHECK(listed(11) && !listed(11)->session.dump && !listed(11)->CanAttachDump());

    WriteCrash(folder, 12, 500, 4242);
    WriteBytes(folder / "catherine_full_body_012.dmp", MinidumpBytes(999, SessionLogName(12), 500));
    SetWritten(folder / "catherine_full_body_012.dmp", kBase);
    CHECK(listed(12) && !listed(12)->CanAttachDump());

    WriteCrash(folder, 13, 500);
    WriteBytes(folder / "catherine_full_body_013.dmp", MinidumpBytes(4242, SessionLogName(13), 500).substr(0, 40));
    SetWritten(folder / "catherine_full_body_013.dmp", kBase);
    CHECK(listed(13) && !listed(13)->CanAttachDump());

    WriteCrash(folder, 14, size_t(kMostDumpBytes) + 10);
    CHECK(listed(14) && !listed(14)->CanAttachDump());
    CHECK(listed(14) && listed(14)->session.dump_problem == DumpProblem::kTooLarge);

    WriteCrash(folder, 15, 500);
    std::string corrupt = ReadBytes(folder / "catherine_full_body_015.dmp");
    corrupt[0] = 'X';
    WriteBytes(folder / "catherine_full_body_015.dmp", corrupt);
    SetWritten(folder / "catherine_full_body_015.dmp", kBase);
    CHECK(listed(15) && !listed(15)->CanAttachDump());

    WriteCrash(folder, 16, 500);
    WriteBytes(folder / "catherine_full_body_016.dmp", MinidumpBytes(4242, SessionLogName(15), 500));
    SetWritten(folder / "catherine_full_body_016.dmp", kBase);
    CHECK(listed(16) && !listed(16)->CanAttachDump());

    WriteCrash(folder, 17, 500);
    SetWritten(folder / "catherine_full_body_017.dmp", kBase - 3600);
    CHECK(listed(17) && !listed(17)->CanAttachDump());

    // A link in place of the dump is never followed, whatever it points at.
    WriteLog(folder, 18, CrashLogText(4242));
    const fs::path elsewhere = Folder("elsewhere") / "catherine_full_body_018.dmp";
    WriteBytes(elsewhere, MinidumpBytes(4242, SessionLogName(18), 500));
    SetWritten(elsewhere, kBase);
    std::error_code ec;
    fs::create_symlink(elsewhere, folder / "catherine_full_body_018.dmp", ec);
    if (!ec) CHECK(listed(18) && !listed(18)->CanAttachDump());

    // A dump that changes after its package was built is not read back.
    const std::optional<ReportLog> log = listed(10);
    const std::optional<ReportPackage> package = log ? BuildReportPackage("A crash to report here", *log, TestFacts(), Facts(), true) : std::nullopt;
    CHECK(package && package->attachment);
    if (package && package->attachment) {
        CHECK(ReadDumpChunk(*package->attachment, 0).has_value());
        WriteBytes(folder / "catherine_full_body_010.dmp", MinidumpBytes(4242, SessionLogName(10), 501));
        SetWritten(folder / "catherine_full_body_010.dmp", kBase);
        CHECK(!ReadDumpChunk(*package->attachment, 0).has_value());
    }
}

// ---- My reports on disk ------------------------------------------------------------------------------------------------

TrackedReport Tracked(const std::string& ticket, int64_t at, char receipt = 'c') {
    TrackedReport report;
    report.ticket = ticket;
    report.receipt = std::string(64, receipt);
    report.submitted_at = at;
    report.status_updated_at = at;
    report.description = "A problem worth reporting";
    report.log_file = SessionLogName(3);
    return report;
}

bool OnlyUserMayOpen(const fs::path& file) {
#ifndef _WIN32
    struct stat st{};
    return lstat(file.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && (st.st_mode & 0077) == 0;
#else
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(file.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &descriptor) !=
        ERROR_SUCCESS) {
        return false;
    }
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    GetSecurityDescriptorControl(descriptor, &control, &revision);
    const bool ok = (control & SE_DACL_PROTECTED) && dacl && dacl->AceCount == 1;
    LocalFree(descriptor);
    return ok;
#endif
}

void TestHistory() {
    const fs::path folder = Folder("history");
    const fs::path file = folder / kReportHistoryFile;
    {
        ReportHistory history(file);
        history.Load();
        CHECK(history.reports().empty() && !history.read_only());
        CHECK(history.Add(Tracked("CFB-AAAAAA", 1000)));
        CHECK(history.Add(Tracked("CFB-BBBBBB", 2000, 'd')));
        CHECK(OnlyUserMayOpen(file));
        CHECK(!fs::exists(folder / "bug_reports.json.new"));
    }
    ReportHistory history(file);
    history.Load();
    CHECK(history.reports().size() == 2 && history.reports()[0].ticket == "CFB-BBBBBB");

    // A status change alone is an update, never a new reply; a new message is a reply until that report is opened.
    CHECK(history.Apply({{"CFB-AAAAAA", "investigating", 3000, "", "", "", 0}}));
    CHECK(history.HasUnseen() && !history.HasUnseenMessage());
    CHECK(history.Apply({{"CFB-BBBBBB", "awaiting_player_test", 4000, "", "Please try 0.2.0", "", 0},
                         {"CFB-AAAAAA", "investigating", 3000, "", "Looking into it", "", 0}}));
    CHECK(history.HasUnseenMessage() && history.NextUnseen() == "CFB-BBBBBB");
    CHECK(history.Save());
    {
        ReportHistory restarted(file);
        restarted.Load();
        CHECK(restarted.HasUnseenMessage() && restarted.Find("CFB-AAAAAA")->MessageUnseen());
    }
    CHECK(history.MarkSeen("CFB-BBBBBB"));
    CHECK(!history.Find("CFB-BBBBBB")->MessageUnseen() && history.Find("CFB-AAAAAA")->MessageUnseen());
    CHECK(history.Find("CFB-BBBBBB")->message_seen_revision == 4000);
    CHECK(!history.Apply({{"CFB-BBBBBB", "awaiting_player_test", 4000, "", "Please try 0.2.0", "", 0}}));
    CHECK(history.Apply({{"CFB-BBBBBB", "fixed", 5000, "0.2.0", "Please try 0.2.0", "", 0}}));
    CHECK(!history.Find("CFB-BBBBBB")->MessageUnseen() && history.Find("CFB-BBBBBB")->unseen);
    CHECK(ReportStatusLine(*history.Find("CFB-BBBBBB")) == "Fixed in version 0.2.0");
    CHECK(history.Apply({{"CFB-BBBBBB", "closed", 6000, "0.2.0", "Please try 0.2.0", "", 0}}));
    CHECK(history.Find("CFB-BBBBBB")->fixed_version.empty());

    // Player test answers belong to their request.
    CHECK(history.Apply({{"CFB-AAAAAA", "awaiting_player_test", 7000, "", "Try this", "", 0}}));
    CHECK(PlayerTestOf(*history.Find("CFB-AAAAAA")) == PlayerTest::kAwaitingAnswer);
    CHECK(!history.RecordTestFeedback("CFB-AAAAAA", 6999, kTestFixed, 7100, "0.2.0", "CUSA14836 1.00 USA"));
    CHECK(history.RecordTestFeedback("CFB-AAAAAA", 7000, kTestNotFixed, 7100, "0.2.0", "CUSA14836 1.00 USA"));
    CHECK(PlayerTestOf(*history.Find("CFB-AAAAAA")) == PlayerTest::kStillHappening);
    CHECK(history.Find("CFB-AAAAAA")->test_launcher_version == "0.2.0");
    CHECK(history.Apply({{"CFB-AAAAAA", "awaiting_player_test", 8000, "", "Try this", "", 0}}));
    CHECK(PlayerTestOf(*history.Find("CFB-AAAAAA")) == PlayerTest::kAwaitingAnswer);
    CHECK(history.Apply({{"CFB-AAAAAA", "awaiting_player_test", 8000, "", "Try this", "fixed", 8100}}));
    CHECK(PlayerTestOf(*history.Find("CFB-AAAAAA")) == PlayerTest::kConfirmedFixed);

    // A report the service no longer knows keeps its last state.
    CHECK(history.Apply({}, {"CFB-BBBBBB"}));
    CHECK(history.Find("CFB-BBBBBB")->unavailable && history.Find("CFB-BBBBBB")->status == "closed");
    CHECK(history.SetCrashState("CFB-AAAAAA", CrashUploadState::kFailed));
    CHECK(history.Save());
    {
        ReportHistory restarted(file);
        restarted.Load();
        CHECK(restarted.Find("CFB-AAAAAA")->crash == CrashUploadState::kFailed);
        CHECK(restarted.Find("CFB-BBBBBB")->unavailable);
        CHECK(restarted.Remove("CFB-BBBBBB") && restarted.Save());
        CHECK(!Has(ReadBytes(file), "CFB-BBBBBB") && Has(ReadBytes(file), "CFB-AAAAAA"));
    }

    // A failed save leaves the saved history as it was.
    const std::string saved = ReadBytes(file);
    fs::create_directory(folder / "bug_reports.json.new");
    WriteBytes(folder / "bug_reports.json.new" / "keep", "x");
    ReportHistory blocked(file);
    blocked.Load();
    CHECK(!blocked.Add(Tracked("CFB-CCCCCC", 9000)));
    CHECK(ReadBytes(file) == saved);
    fs::remove_all(folder / "bug_reports.json.new");

    // A damaged file is set aside under a name not taken yet; earlier copies stay.
    WriteBytes(file, "{\"reports\": [ broken");
    WriteBytes(folder / "bug_reports.json.damaged", "the first damaged copy");
    ReportHistory damaged(file);
    const std::string out = CaptureOutput([&] { damaged.Load(); });
    CHECK(damaged.reports().empty() && !damaged.read_only());
    CHECK(ReadBytes(folder / "bug_reports.json.damaged") == "the first damaged copy");
    CHECK(ReadBytes(folder / "bug_reports.json.damaged-2") == "{\"reports\": [ broken");
    CHECK(Has(out, "damaged-2"));
    CHECK(damaged.Add(Tracked("CFB-DDDDDD", 9000)));
    for (int n = 3; n <= 9; ++n) WriteBytes(folder / ("bug_reports.json.damaged-" + std::to_string(n)), "taken");
    WriteBytes(file, "not json");
    ReportHistory stuck(file);
    stuck.Load();
    CHECK(stuck.read_only() && !stuck.Add(Tracked("CFB-EEEEEE", 9000)));
    CHECK(ReadBytes(file) == "not json");

    // Entries that are not reports of this service are dropped; receipts never reach the log.
    WriteBytes(file, "{\"version\":1,\"reports\":[{\"ticket\":\"DCP-AAAAAA\",\"receipt\":\"" + std::string(64, 'e') +
                         "\",\"status\":\"new\"},{\"ticket\":\"CFB-FFFFFF\",\"receipt\":\"short\",\"status\":\"new\"},"
                         "{\"ticket\":\"CFB-GGGGGG\",\"receipt\":\"" + std::string(64, 'f') + "\",\"status\":\"new\"}]}");
    ReportHistory filtered(file);
    const std::string loaded = CaptureOutput([&] { filtered.Load(); });
    CHECK(filtered.reports().size() == 1 && filtered.reports()[0].ticket == "CFB-GGGGGG");
    CHECK(!Has(loaded, std::string(64, 'f')));
}

// ---- The client over a scripted transport ------------------------------------------------------------------------------

struct Scripted {
    struct Call {
        std::string url, body, type;
        int retries = 0;
    };
    std::vector<Call> calls;
    std::vector<HttpAnswer> answers;
    std::function<HttpAnswer(const Call&)> handler;
    // The identity check, kept apart from the calls that carry anything private.
    HttpAnswer identity{"", "{\"code\":\"ok\",\"proto\":1,\"service\":\"cfb-online\"}", 200, false, false, true};
    std::vector<std::string> checks;

    ReportPost Post() {
        return [this](const std::string& url, const std::string& body, const std::string& type, int retries, trg::Task*) {
            if (type.empty() && body.empty()) {
                checks.push_back(url);
                return identity;
            }
            calls.push_back({url, body, type, retries});
            if (handler) return handler(calls.back());
            if (answers.empty()) return HttpAnswer{"no answer", "", 0, false, false, true};
            HttpAnswer answer = answers.front();
            if (answers.size() > 1) answers.erase(answers.begin());
            return answer;
        };
    }
};

HttpAnswer Ok(const std::string& body) { return {"", body, 200, false, false, true}; }
HttpAnswer Timeout() { return {"The server took too long to answer.", "", 0, true, false, true}; }
HttpAnswer Unreachable() { return {"Could not reach the server.", "", 0, false, false, true}; }
HttpAnswer Status(int code) { return {"The server answered.", "", code, false, false, true}; }

std::string Filed(const std::string& extra = "") {
    return "{\"code\":\"ok\",\"proto\":1,\"service\":\"cfb-online\",\"ticket\":\"CFB-ABCDEF\",\"receipt\":\"" + std::string(64, '1') +
           "\",\"submitted_at\":1700000000000" + extra + "}";
}

ReportPackage SmallPackage() {
    ReportPackage package;
    package.request_id = NewRequestId();
    package.fields = {{"description", "Description", "The game froze"}, {"launcher_version", "Launcher version", "0.1.0"},
                      {"game_build", "Game build", "CUSA14836 1.00 USA"}, {"game_version", "Game version", "APP_VER 1.00"},
                      {"title_id", "TITLE_ID", "CUSA14836"}, {"operating_system", "Operating system", "Windows 11 (build 26200)"},
                      {"log_file", "Log file", "catherine_full_body_003.log"}, {"log_clipped", "Log shortened to fit", "no"},
                      {"log_text", "Log after privacy filtering", "line\n"}};
    return package;
}

void TestClient() {
    CHECK(ValidReportEndpoint("https://cfb-reports.example.workers.dev"));
    CHECK(ValidReportEndpoint("https://reports.example.com:8443"));
    for (const char* bad : {"", "http://reports.example.com", "https://reports.example.com/", "https://reports.example.com/v1",
                            "https://user@reports.example.com", "https://reports.example.com?x=1", "https://localhost",
                            "https://REPORTS.example.com", "ftp://reports.example.com", "https://reports.example.com:0",
                            "https://reports.example.com:70000", "http://127.0.0.1:8080"}) {
        CHECK(!ValidReportEndpoint(bad));
    }
    CHECK(ValidReportEndpoint("http://127.0.0.1:8080", true));
    CHECK(ConfiguredReportEndpoint().empty() == !ValidReportEndpoint(CFB_ONLINE_SERVICE_URL_FOR_TESTS));
    // One service for everything; the retired separate Workers are never a destination, whatever a build configured.
    CHECK(ValidReportEndpoint("https://cfb.saulobenigno.workers.dev"));
    CHECK(!ValidReportEndpoint("https://cfb-online.saulobenigno.workers.dev"));
    CHECK(!ValidReportEndpoint("https://cfb-reports.saulobenigno.workers.dev"));
    CHECK(!ValidReportEndpoint("https://cfb-lobby.saulobenigno.workers.dev"));
    CHECK(ConfiguredReportEndpoint() == cfb::net::configured_service_url() || ConfiguredReportEndpoint().empty());

    const ReportPackage package = SmallPackage();
    {
        Scripted none;
        const ReportClient client("", none.Post(), true);
        CHECK(!client.configured());
        CHECK(client.File(package, nullptr).outcome == SendOutcome::kNotConfigured);
        CHECK(!client.Statuses({Tracked("CFB-AAAAAA", 1)}, nullptr));
        CHECK(none.calls.empty() && none.checks.empty());
    }
    const auto send = [&](std::vector<HttpAnswer> answers, size_t calls) {
        Scripted scripted;
        scripted.answers = std::move(answers);
        const ReportClient client("http://127.0.0.1:9", scripted.Post(), true);
        const SendResult result = client.File(package, nullptr);
        CHECK(scripted.calls.size() == calls);
        for (const Scripted::Call& call : scripted.calls) {
            CHECK(call.body == scripted.calls.front().body && call.retries == 0 && call.type == "application/json");
            CHECK(call.url == "http://127.0.0.1:9/v1/incident");
        }
        return result;
    };
    CHECK(send({Ok(Filed())}, 1).outcome == SendOutcome::kSent);
    const SendResult lost = send({Timeout(), Ok(Filed(",\"replayed\":true"))}, 2);
    CHECK(lost.outcome == SendOutcome::kSent && lost.repeated && lost.ticket == "CFB-ABCDEF");
    CHECK(send({Timeout(), Timeout()}, 2).outcome == SendOutcome::kTimeout);
    CHECK(send({Unreachable(), Unreachable()}, 2).outcome == SendOutcome::kUnreachable);
    CHECK(send({Status(503), Status(502)}, 2).outcome == SendOutcome::kServiceUnavailable);
    CHECK(send({Ok("not json"), Ok("{}")}, 2).outcome == SendOutcome::kServiceError);
    CHECK(send({Status(429)}, 1).outcome == SendOutcome::kRateLimited);
    CHECK(send({Status(413)}, 1).outcome == SendOutcome::kRefused);
    // Not deployed, or nothing at that path: never presented as an old launcher, and never repeated.
    const SendResult missing = send({Status(404)}, 1);
    CHECK(missing.outcome == SendOutcome::kServiceNotFound && missing.code == "service_not_found" && missing.ticket.empty());
    CHECK(send({Status(405)}, 1).outcome == SendOutcome::kUnsupportedProtocol);
    CHECK(send({Status(401)}, 1).outcome == SendOutcome::kUnauthorized);
    CHECK(send({Status(403)}, 1).outcome == SendOutcome::kUnauthorized);
    {
        Scripted scripted;
        scripted.identity = Status(404);
        const ReportClient client("http://127.0.0.1:9", scripted.Post(), true);
        const SendResult result = client.File(package, nullptr);
        CHECK(result.outcome == SendOutcome::kServiceNotFound && scripted.calls.empty() && !client.verified());
        scripted.identity = Status(503);
        CHECK(client.File(package, nullptr).outcome == SendOutcome::kServiceUnavailable && scripted.calls.empty());
        scripted.identity = Timeout();
        CHECK(client.File(package, nullptr).outcome == SendOutcome::kTimeout && scripted.calls.empty());
        scripted.identity = Unreachable();
        CHECK(client.File(package, nullptr).outcome == SendOutcome::kUnreachable && scripted.calls.empty());
        // Once the service is deployed the same client sends: a failure never left anything behind.
        scripted.identity = Ok("{\"code\":\"ok\",\"proto\":1,\"service\":\"cfb-online\"}");
        scripted.answers = {Ok(Filed())};
        const SendResult sent = client.File(package, nullptr);
        CHECK(sent.outcome == SendOutcome::kSent && sent.ticket == "CFB-ABCDEF" && scripted.calls.size() == 1);
    }
    for (SendOutcome outcome : {SendOutcome::kServiceUnavailable, SendOutcome::kServiceNotFound, SendOutcome::kUnauthorized}) {
        CHECK(*SendOutcomeTitle(outcome) && *SendOutcomeAdvice(outcome));
        CHECK(std::string(SendOutcomeTitle(outcome)) != SendOutcomeTitle(SendOutcome::kUnsupportedProtocol));
    }
    CHECK(Has(SendOutcomeAdvice(SendOutcome::kServiceNotFound), "HTTP 404"));
    CHECK(send({Ok("{\"code\":\"bad_request\",\"proto\":1,\"service\":\"cfb-online\"}")}, 1).outcome == SendOutcome::kRefused);
    CHECK(send({Ok("{\"code\":\"incident_hourly_limit\",\"proto\":1,\"service\":\"cfb-online\"}")}, 1).outcome == SendOutcome::kRecentLimit);
    CHECK(send({Ok("{\"code\":\"incident_daily_limit\",\"proto\":1,\"service\":\"cfb-online\"}")}, 1).outcome == SendOutcome::kDailyLimit);
    CHECK(send({Ok("{\"code\":\"limit\",\"proto\":1,\"service\":\"cfb-online\"}")}, 1).outcome == SendOutcome::kRateLimited);
    CHECK(send({Ok("{\"code\":\"unsupported_protocol\",\"proto\":1,\"service\":\"cfb-online\"}")}, 1).outcome == SendOutcome::kUnsupportedProtocol);
    CHECK(send({Ok("{\"code\":\"ok\",\"proto\":1,\"service\":\"dcp-lobby\",\"ticket\":\"CFB-ABCDEF\"}")}, 1).outcome == SendOutcome::kUnsupportedProtocol);
    CHECK(send({Ok("{\"code\":\"ok\",\"proto\":2,\"service\":\"cfb-online\"}")}, 1).outcome == SendOutcome::kUnsupportedProtocol);
    CHECK(send({Ok("{\"code\":\"ok\",\"proto\":1,\"service\":\"cfb-online\",\"ticket\":\"DCP-ABCDEF\",\"receipt\":\"x\"}")}, 1).outcome ==
          SendOutcome::kServiceError);
    CHECK(send({{"Cancelled.", "", 0, false, true, true}}, 1).outcome == SendOutcome::kCancelled);
    const SendResult refused_redirect = send({{"The server redirected too many times.", "", 0, false, false, false}}, 1);
    CHECK(refused_redirect.outcome == SendOutcome::kUnsupportedProtocol);

    {
        Scripted scripted;
        scripted.answers = {Timeout()};
        const ReportClient client("http://127.0.0.1:9", scripted.Post(), true);
        trg::Task task;
        task.Start("send", [&](trg::Task& self) {
            self.Cancel();
            CHECK(client.File(package, &self).outcome == SendOutcome::kCancelled);
            return std::string();
        });
        while (task.running()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        task.Finish();
        CHECK(scripted.calls.size() == 1);
    }

    // Receipts never reach the log, whatever happens.
    {
        Scripted scripted;
        scripted.answers = {Ok(Filed())};
        const ReportClient client("http://127.0.0.1:9", scripted.Post(), true);
        const std::string out = CaptureOutput([&] {
            client.File(package, nullptr);
            TrackedReport report = Tracked("CFB-ABCDEF", 1, '1');
            report.status = kAwaitingPlayerTest;
            client.Feedback(report, kTestFixed, TestFacts(), nullptr);
            client.Statuses({report}, nullptr);
            client.Read(report, nullptr);
        });
        CHECK(Has(out, "CFB-ABCDEF") && !Has(out, std::string(64, '1')));
    }

    // Feedback outcomes, and the transport's own repeats for requests that are safe to repeat.
    const auto feedback = [&](const std::string& reply, FeedbackOutcome expected, const char* result = kTestFixed) {
        Scripted scripted;
        scripted.answers = {Ok(reply)};
        const ReportClient client("http://127.0.0.1:9", scripted.Post(), true);
        TrackedReport report = Tracked("CFB-ABCDEF", 5);
        report.status = kAwaitingPlayerTest;
        const FeedbackAnswer answer = client.Feedback(report, result, TestFacts(), nullptr);
        CHECK(answer.outcome == expected);
        CHECK(scripted.calls.size() == 1 && scripted.calls[0].retries > 0);
        const std::optional<Json> body = Json::parse(scripted.calls[0].body);
        CHECK(body && (*body)["revision"].as_int() == 5 && (*body)["result"].as_string() == result &&
              (*body)["receipt"].as_string() == report.receipt);
        return answer;
    };
    const std::string service = ",\"proto\":1,\"service\":\"cfb-online\"";
    feedback("{\"code\":\"ok\"" + service + ",\"test_feedback\":\"fixed\",\"test_feedback_at\":9}", FeedbackOutcome::kSaved);
    feedback("{\"code\":\"ok\"" + service + ",\"test_feedback\":\"not_fixed\"}", FeedbackOutcome::kFailed);
    CHECK(feedback("{\"code\":\"already_answered\"" + service + ",\"test_feedback\":\"not_fixed\"}", FeedbackOutcome::kStale).accepted ==
          kTestNotFixed);
    feedback("{\"code\":\"stale_request\"" + service + "}", FeedbackOutcome::kStale);
    feedback("{\"code\":\"not_found\"" + service + "}", FeedbackOutcome::kStale);

    // A dump upload that cannot get through stops after three attempts and never files a report.
    {
        const fs::path folder = Folder("retry-limit");
        WriteCrash(folder, 30, 200000);
        const std::vector<ReportLog> logs = FindReportLogs(folder, {});
        const std::optional<ReportPackage> crash =
            logs.empty() ? std::nullopt : BuildReportPackage("A crash for the retry test", logs[0], TestFacts(), Facts(), true);
        CHECK(crash && crash->attachment);
        if (crash && crash->attachment) {
            Scripted scripted;
            scripted.handler = [&](const Scripted::Call& call) {
                if (Has(call.url, "/dump")) return Unreachable();
                return Ok("{\"code\":\"ok\"" + service + ",\"bytes\":" + std::to_string(crash->attachment->bytes) +
                          ",\"stored\":0,\"complete\":false}");
            };
            const ReportClient client("http://127.0.0.1:9", scripted.Post(), true);
            CHECK(client.UploadDump("CFB-ABCDEF", std::string(64, '1'), *crash->attachment, nullptr) == CrashUpload::kFailed);
            size_t begins = 0, chunks = 0;
            for (const Scripted::Call& call : scripted.calls) {
                if (Has(call.url, "/dump")) ++chunks;
                else if (Has(call.body, "incident.dump\"")) ++begins;
                CHECK(!Has(call.body, "incident.file"));
            }
            CHECK(begins == size_t(kDumpUploadAttempts) && chunks == size_t(kDumpUploadAttempts));
        }
    }
}

// ---- TRG's POST over a loopback socket -------------------------------------------------------------------------------

// A peer that stops answering ends the receive instead of hanging the test.
void BoundReceive(SOCKET peer) {
#ifdef _WIN32
    const DWORD limit = 10000;
#else
    const timeval limit{10, 0};
#endif
    setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&limit), sizeof(limit));
}

class LoopbackServer {
public:
    using Answer = std::function<std::string(const std::string& request)>;
    explicit LoopbackServer(Answer answer, bool first_bytes_only = false) : answer_(std::move(answer)), first_bytes_only_(first_bytes_only) {
        listener_ = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in where{};
        where.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &where.sin_addr);
        bind(listener_, reinterpret_cast<sockaddr*>(&where), sizeof(where));
        listen(listener_, 4);
        socklen_t length = sizeof(where);
        getsockname(listener_, reinterpret_cast<sockaddr*>(&where), &length);
        port_ = ntohs(where.sin_port);
        thread_ = std::thread([this] { Run(); });
    }
    ~LoopbackServer() {
        stop_ = true;
#ifdef _WIN32
        closesocket(listener_);
        thread_.join();
#else
        // close() does not wake a thread blocked in accept() on Linux; shutdown() does.
        shutdown(listener_, SHUT_RDWR);
        thread_.join();
        closesocket(listener_);
#endif
    }
    std::string Url() const { return "http://127.0.0.1:" + std::to_string(port_); }
    std::vector<std::string> requests() {
        std::lock_guard<std::mutex> lock(mutex_);
        return requests_;
    }

private:
    void Run() {
        while (!stop_) {
            const SOCKET client = accept(listener_, nullptr, nullptr);
            if (client == INVALID_SOCKET) continue;
            BoundReceive(client);
            std::string request;
            char buffer[4096];
            size_t wanted = std::string::npos;
            for (;;) {
                if (first_bytes_only_ && !request.empty()) break;
                const size_t head = request.find("\r\n\r\n");
                if (head != std::string::npos && wanted == std::string::npos) {
                    const size_t at = request.find("Content-Length: ");
                    wanted = head + 4 + (at == std::string::npos ? 0 : std::stoul(request.substr(at + 16)));
                }
                if (wanted != std::string::npos && request.size() >= wanted) break;
                const int got = recv(client, buffer, sizeof(buffer), 0);
                if (got <= 0) break;
                request.append(buffer, size_t(got));
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                requests_.push_back(request);
            }
            const std::string reply = answer_(request);
            if (reply == "silent") {
                std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            } else {
                send(client, reply.data(), int(reply.size()), 0);
            }
            closesocket(client);
        }
    }

    Answer answer_;
    bool first_bytes_only_ = false;
    SOCKET listener_ = INVALID_SOCKET;
    unsigned short port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    std::mutex mutex_;
    std::vector<std::string> requests_;
};

std::string HttpReply(int status, const std::string& body, const std::string& extra = "") {
    return "HTTP/1.1 " + std::to_string(status) + " Scripted\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\nConnection: close\r\n" + extra + "\r\n" + body;
}

void TestHttpPost() {
    const std::string body = "{\"op\":\"incident.status\",\"reports\":[]}";
    {
        LoopbackServer server([&](const std::string&) { return HttpReply(200, "{\"answer\":true}"); });
        std::string out;
        trg::HttpReport report;
        trg::HttpOptions options;
        options.report = &report;
        CHECK(trg::HttpPost(server.Url() + "/v1/incident", body, "application/json", out, nullptr, options).empty());
        CHECK(out == "{\"answer\":true}" && report.status == 200);
        const std::vector<std::string> requests = server.requests();
        CHECK(requests.size() == 1 && requests[0].rfind("POST /v1/incident HTTP/1.1\r\n", 0) == 0);
        CHECK(Has(requests[0], "Content-Type: application/json\r\n") && requests[0].ends_with(body));
    }
    {
        LoopbackServer server([&](const std::string&) { return HttpReply(302, "", "Location: /elsewhere\r\n"); });
        std::string out;
        trg::HttpReport report;
        trg::HttpOptions options;
        options.report = &report;
        options.max_retries = 3;
        CHECK(!trg::HttpPost(server.Url() + "/v1/incident", body, "application/json", out, nullptr, options).empty());
        CHECK(report.reason == "policy" && server.requests().size() == 1);
    }
    {
        LoopbackServer server([&](const std::string&) { return HttpReply(503, "{}"); });
        std::string out;
        trg::HttpReport report;
        trg::HttpOptions options;
        options.report = &report;
        options.retry_delay_ms = 10;
        trg::HttpPost(server.Url() + "/v1/incident", body, "application/json", out, nullptr, options);
        CHECK(server.requests().size() == 3);
        options.max_retries = 0;
        trg::HttpPost(server.Url() + "/v1/incident", body, "application/json", out, nullptr, options);
        CHECK(server.requests().size() == 4);
    }
    {
        LoopbackServer server([&](const std::string&) { return std::string("silent"); });
        const ReportPost post = HttpReportPost(server.Url());
        trg::Task task;
        HttpAnswer answer;
        const auto started = std::chrono::steady_clock::now();
        task.Start("post", [&](trg::Task& self) {
            answer = post(server.Url() + "/v1/incident", body, "application/json", 0, &self);
            return std::string();
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        task.Cancel();
        while (task.running()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        task.Finish();
        CHECK(answer.cancelled);
        CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(1400));
    }
    {
        // The production transport never leaves the configured origin.
        LoopbackServer server([&](const std::string&) { return HttpReply(200, "{}"); });
        const ReportPost post = HttpReportPost("http://127.0.0.1:1");
        const HttpAnswer answer = post(server.Url() + "/v1/incident", body, "application/json", 0, nullptr);
        CHECK(!answer.error.empty() && !answer.delivered && server.requests().empty());
    }
    {
        // A report read back carries its whole log.
        const std::string large = "{\"log_text\":\"" + std::string(kMostReportLogBytes, 'x') + "\"}";
        LoopbackServer server([&](const std::string&) { return HttpReply(200, large); });
        const ReportPost post = HttpReportPost(server.Url());
        const HttpAnswer answer = post(server.Url() + "/v1/incident", body, "application/json", 0, nullptr);
        CHECK(answer.error.empty() && answer.body == large);
    }
}

// ---- The launcher against the real Worker code on loopback ------------------------------------------------------------

class WorkerProcess {
public:
#ifndef _WIN32
    bool Start() {
        const char* node = std::getenv("CFB_NODE");
        if (!node || !*node) return false;
        int out[2] = {-1, -1}, in[2] = {-1, -1};
        if (pipe2(out, O_CLOEXEC) != 0) return false;
        if (pipe2(in, O_CLOEXEC) != 0) {
            close(out[0]);
            close(out[1]);
            return false;
        }
        const std::string script = (fs::path(CFB_SOURCE_DIR) / "server" / "online" / "local" / "server.js").string();
        std::vector<std::string> environment;
        for (char** entry = environ; *entry; ++entry)
            if (std::strncmp(*entry, "CFB_DASHBOARD_TOKEN=", 20) != 0) environment.emplace_back(*entry);
        environment.push_back(std::string("CFB_DASHBOARD_TOKEN=") + kAdminToken);
        std::vector<char*> envp;
        for (std::string& entry : environment) envp.push_back(entry.data());
        envp.push_back(nullptr);
        std::string program = node, port_flag = "--port", port_value = "0", unlimited = "--unlimited", script_arg = script;
        char* argv[] = {program.data(), script_arg.data(), port_flag.data(), port_value.data(), unlimited.data(), nullptr};
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
        posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
        posix_spawn_file_actions_adddup2(&actions, out[1], STDERR_FILENO);
        posix_spawn_file_actions_addchdir_np(&actions, g_root.c_str());
        const bool started = posix_spawn(&pid_, node, &actions, nullptr, argv, envp.data()) == 0;
        posix_spawn_file_actions_destroy(&actions);
        close(out[1]);
        close(in[0]);
        stdin_write_ = in[1];
        if (!started) {
            pid_ = -1;
            close(out[0]);
            return false;
        }
        std::string text;
        char buffer[256];
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        // Node 22 may print its SQLite ExperimentalWarning before the address, as build.sh's lobby allows.
        const auto listening = [&text] {
            const size_t at = text.find("listening ");
            return at != std::string::npos && text.find('\n', at) != std::string::npos;
        };
        while (std::chrono::steady_clock::now() < deadline && !listening()) {
            pollfd ready{out[0], POLLIN, 0};
            const int polled = poll(&ready, 1, 20);
            if (polled < 0 && errno == EINTR) continue;
            if (polled < 0) break;
            if (polled == 0) continue;
            const ssize_t got = read(out[0], buffer, sizeof(buffer));
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) break;
            text.append(buffer, size_t(got));
        }
        close(out[0]);
#else
    bool Start() {
        const char* node = std::getenv("CFB_NODE");
        if (!node || !*node) return false;
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        HANDLE out_read = nullptr, out_write = nullptr, in_read = nullptr;
        if (!CreatePipe(&out_read, &out_write, &inherit, 0) || !CreatePipe(&in_read, &stdin_write_, &inherit, 0)) return false;
        SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(stdin_write_, HANDLE_FLAG_INHERIT, 0);
        const fs::path script = fs::path(CFB_SOURCE_DIR) / "server" / "online" / "local" / "server.js";
        std::wstring command = L"\"" + fs::path(node).wstring() + L"\" \"" + script.wstring() + L"\" --port 0 --unlimited";
        SetEnvironmentVariableW(L"CFB_DASHBOARD_TOKEN", L"cfb-report-tests-admin-token-0123456789");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = in_read;
        startup.hStdOutput = out_write;
        startup.hStdError = out_write;
        const bool started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                            g_root.c_str(), &startup, &process_);
        SetEnvironmentVariableW(L"CFB_DASHBOARD_TOKEN", nullptr);
        CloseHandle(out_write);
        CloseHandle(in_read);
        if (!started) {
            CloseHandle(out_read);
            return false;
        }
        std::string text;
        char buffer[256];
        DWORD got = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < deadline && !Has(text, "\n")) {
            DWORD available = 0;
            if (!PeekNamedPipe(out_read, nullptr, 0, nullptr, &available, nullptr)) break;
            if (available == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            if (!ReadFile(out_read, buffer, sizeof(buffer), &got, nullptr) || got == 0) break;
            text.append(buffer, got);
        }
        CloseHandle(out_read);
#endif
        const size_t at = text.find("listening ");
        if (at == std::string::npos) {
            std::printf("  worker did not start: %s\n", text.c_str());
            return false;
        }
        url_ = text.substr(at + 10, text.find('\n', at) - at - 10);
        while (!url_.empty() && (url_.back() == '\r' || url_.back() == ' ')) url_.pop_back();
        port_ = std::stoi(url_.substr(url_.rfind(':') + 1));
        return true;
    }
#ifndef _WIN32
    ~WorkerProcess() {
        if (stdin_write_ >= 0) close(stdin_write_);
        if (pid_ <= 0) return;
        int status = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (waitpid(pid_, &status, WNOHANG) == 0) {
            if (std::chrono::steady_clock::now() >= deadline) {
                kill(pid_, SIGKILL);
                waitpid(pid_, &status, 0);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
#else
    ~WorkerProcess() {
        if (stdin_write_) CloseHandle(stdin_write_);
        if (process_.hProcess) {
            if (WaitForSingleObject(process_.hProcess, 5000) != WAIT_OBJECT_0) TerminateProcess(process_.hProcess, 1);
            CloseHandle(process_.hProcess);
            CloseHandle(process_.hThread);
        }
    }
#endif
    const std::string& url() const { return url_; }

    // An admin request on its own connection: what the dashboard sends, with the token as a Bearer header.
    std::pair<int, std::string> Admin(const std::string& method, const std::string& path, const std::string& body = "") const {
        SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
        BoundReceive(s);
        sockaddr_in where{};
        where.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &where.sin_addr);
        where.sin_port = htons(uint16_t(port_));
        if (connect(s, reinterpret_cast<sockaddr*>(&where), sizeof(where)) != 0) {
            closesocket(s);
            return {0, ""};
        }
        const std::string request = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " + kAdminToken +
                                    "\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: " +
                                    std::to_string(body.size()) + "\r\n\r\n" + body;
        send(s, request.data(), int(request.size()), 0);
        std::string reply;
        char buffer[8192];
        for (int got; (got = recv(s, buffer, sizeof(buffer), 0)) > 0;) reply.append(buffer, size_t(got));
        closesocket(s);
        const size_t head = reply.find("\r\n\r\n");
        if (reply.size() < 12 || head == std::string::npos) return {0, ""};
        return {std::stoi(reply.substr(9, 3)), reply.substr(head + 4)};
    }

private:
#ifdef _WIN32
    PROCESS_INFORMATION process_{};
    HANDLE stdin_write_ = nullptr;
#else
    pid_t pid_ = -1;
    int stdin_write_ = -1;
#endif
    std::string url_;
    int port_ = 0;
};

void TestEndToEnd() {
    WorkerProcess worker;
    if (!worker.Start()) {
        ++g_failures;
        std::printf("FAIL end-to-end: the Worker could not be started (CFB_NODE must name Node.js 22.15 or later)\n");
        return;
    }
    const ReportPost http = HttpReportPost(worker.url());
    const ReportClient client(worker.url(), http, true);
    const fs::path logs = Folder("e2e-logs");
    WriteLog(logs, 40, "Launcher: opening\nLauncher: closed, starting the game\n" + std::string(CFB_STARTUP_PREFIX) +
                           "guest entry\nRuntime: user C:\\Users\\Marisol\\Documents\\x.txt\n");
    WriteCrash(logs, 41, 2 * kDumpChunkBytes + 1000);
    const std::vector<ReportLog> found = FindReportLogs(logs, {});
    CHECK(found.size() == 2);
    if (found.size() != 2) return;

    // A report, its stored copy identical to the preview, and its status.
    const std::optional<ReportPackage> plain = BuildReportPackage("The music stops after the first stage", found[1], TestFacts(), Facts(), false);
    CHECK(plain.has_value());
    if (!plain) return;
    const SendResult sent = client.File(*plain, nullptr);
    CHECK(sent.outcome == SendOutcome::kSent && sent.crash == CrashUpload::kNotRequested);
    const ReadAnswer read = client.Read(Tracked(sent.ticket, 1, '0'), nullptr);
    CHECK(read.outcome == ReadOutcome::kNotFound);
    TrackedReport tracked = TrackedReportOf(*plain, sent.ticket, sent.receipt, sent.submitted_at);
    const ReadAnswer stored = client.Read(tracked, nullptr);
    CHECK(stored.outcome == ReadOutcome::kRead);
    for (const ReportField& field : plain->fields) CHECK(stored.package.Value(field.key) == field.value);
    CHECK(!Has(stored.package.Value("log_text"), "Marisol"));
    std::optional<std::vector<ReportStatus>> statuses = client.Statuses({tracked}, nullptr);
    CHECK(statuses && statuses->size() == 1 && (*statuses)[0].status == "new");

    // A lost answer after the service took the report: the repeat gets the same report back, not a second one.
    int dropped = 0;
    const ReportPost lossy = [&](const std::string& url, const std::string& body, const std::string& type, int retries, trg::Task* task) {
        HttpAnswer answer = http(url, body, type, retries, task);
        if (Has(body, "incident.file") && dropped++ == 0) return Timeout();
        return answer;
    };
    const std::optional<ReportPackage> again = BuildReportPackage("Audio crackles in the menus every time", found[1], TestFacts(), Facts(), false);
    const SendResult repeated = ReportClient(worker.url(), lossy, true).File(*again, nullptr);
    CHECK(repeated.outcome == SendOutcome::kSent && repeated.repeated);
    const auto [list_status, list] = worker.Admin("GET", "/admin/api/incidents");
    const std::optional<Json> listed = Json::parse(list);
    CHECK(list_status == 200 && listed && (*listed)["incidents"].size() == 2);

    // Status, developer message, player test and feedback through the dashboard's own API.
    const auto set_status = [&](const std::string& ticket, const std::string& change) {
        return worker.Admin("POST", "/admin/api/incidents/" + ticket + "/status", change).first;
    };
    CHECK(set_status(sent.ticket, "{\"status\":\"awaiting_player_test\",\"fixed_version\":\"\",\"player_message\":\"Please try 0.2.0\"}") == 200);
    ReportHistory history(Folder("e2e-user") / kReportHistoryFile);
    history.Load();
    history.Add(tracked);
    statuses = client.Statuses(history.reports(), nullptr);
    CHECK(statuses && history.Apply(*statuses, {sent.ticket}));
    CHECK(history.Find(sent.ticket)->MessageUnseen() && PlayerTestOf(*history.Find(sent.ticket)) == PlayerTest::kAwaitingAnswer);
    const TrackedReport asked = *history.Find(sent.ticket);
    FeedbackAnswer answer = client.Feedback(asked, kTestNotFixed, TestFacts(), nullptr);
    CHECK(answer.outcome == FeedbackOutcome::kSaved);
    CHECK(client.Feedback(asked, kTestNotFixed, TestFacts(), nullptr).outcome == FeedbackOutcome::kSaved);
    answer = client.Feedback(asked, kTestFixed, TestFacts(), nullptr);
    CHECK(answer.outcome == FeedbackOutcome::kStale && answer.accepted == kTestNotFixed);
    CHECK(history.RecordTestFeedback(sent.ticket, asked.status_updated_at, kTestNotFixed, 1, "0.1.0", "CUSA14836 1.00 USA"));
    const auto [detail_status, detail] = worker.Admin("GET", "/admin/api/incidents/" + sent.ticket);
    const std::optional<Json> admin_view = Json::parse(detail);
    CHECK(detail_status == 200 && admin_view && (*admin_view)["player_feedback"].as_string() == "not_fixed");
    CHECK(admin_view && (*admin_view)["status"].as_string() == kAwaitingPlayerTest);
    CHECK(!Has(detail, sent.receipt));
    CHECK(set_status(sent.ticket, "{\"status\":\"awaiting_player_test\",\"fixed_version\":\"\",\"player_message\":\"Please try 0.2.1\"}") == 200);
    CHECK(client.Feedback(asked, kTestFixed, TestFacts(), nullptr).outcome == FeedbackOutcome::kStale);
    statuses = client.Statuses(history.reports(), nullptr);
    CHECK(statuses && history.Apply(*statuses));
    CHECK(PlayerTestOf(*history.Find(sent.ticket)) == PlayerTest::kAwaitingAnswer && history.Find(sent.ticket)->MessageUnseen());

    // A crash report: accepted first, then uploaded in 64 KiB chunks, interrupted, resumed and stored byte for byte.
    const std::optional<ReportPackage> crash = BuildReportPackage("The game crashed when loading stage two", found[0], TestFacts(), Facts(), true);
    CHECK(crash && crash->attachment);
    if (!crash || !crash->attachment) return;
    std::vector<std::string> order;
    std::vector<std::pair<uint64_t, size_t>> chunks;
    int chunk_failures = 0;
    const ReportPost tap = [&](const std::string& url, const std::string& body, const std::string& type, int retries, trg::Task* task) {
        if (type.empty()) return http(url, body, type, retries, task);
        if (Has(url, "/dump")) {
            uint64_t offset = 0;
            for (int i = 0; i < 8; ++i) offset |= uint64_t(uint8_t(body[78 + i])) << (8 * i);
            chunks.push_back({offset, body.size() - 86});
            order.push_back("chunk");
            if (offset == kDumpChunkBytes && chunk_failures++ == 0) {
                http(url, body, type, retries, task);
                return Unreachable();
            }
        } else {
            const std::optional<Json> json = Json::parse(body);
            order.push_back(json ? (*json)["op"].as_string() : "?");
        }
        return http(url, body, type, retries, task);
    };
    const ReportClient tapped(worker.url(), tap, true);
    const SendResult filed = tapped.File(*crash, nullptr);
    CHECK(filed.outcome == SendOutcome::kSent && filed.crash == CrashUpload::kFailed);
    CHECK(order.size() == 1 && order[0] == "incident.file");
    CHECK(tapped.UploadDump(filed.ticket, filed.receipt, *crash->attachment, nullptr) == CrashUpload::kUploaded);
    for (const auto& [offset, size] : chunks) {
        CHECK(offset % kDumpChunkBytes == 0);
        CHECK(size == std::min<uint64_t>(kDumpChunkBytes, crash->attachment->bytes - offset));
    }
    CHECK(chunk_failures == 1);
    const auto [dump_status, dump] = worker.Admin("GET", "/admin/api/incidents/" + filed.ticket + "/dump");
    CHECK(dump_status == 200 && dump == ReadBytes(found[0].session.dump->path));
    CHECK(tapped.UploadDump(filed.ticket, filed.receipt, *crash->attachment, nullptr) == CrashUpload::kUploaded);
    CHECK(tapped.UploadDump(filed.ticket, std::string(64, '9'), *crash->attachment, nullptr) == CrashUpload::kUnavailable);

    // Retry after a restart: the history and the dump beside its log are enough, with the same Report ID and receipt.
    const std::optional<ReportPackage> later = BuildReportPackage("Another crash, uploaded after a restart", found[0], TestFacts(), Facts(), true);
    const SendResult pending = client.File(*later, nullptr);
    CHECK(pending.outcome == SendOutcome::kSent && pending.crash == CrashUpload::kFailed);
    {
        ReportHistory saved(Folder("e2e-user") / kReportHistoryFile);
        saved.Load();
        CHECK(saved.Add(TrackedReportOf(*later, pending.ticket, pending.receipt, pending.submitted_at)));
    }
    ReportHistory reloaded(Folder("e2e-user") / kReportHistoryFile);
    reloaded.Load();
    const TrackedReport* resumed = reloaded.Find(pending.ticket);
    CHECK(resumed && resumed->crash == CrashUploadState::kPending);
    const std::optional<CrashAttachment> attachment = resumed ? ResumeAttachment(logs, *resumed) : std::nullopt;
    CHECK(attachment && attachment->sha256 == later->attachment->sha256);
    if (attachment) CHECK(client.UploadDump(pending.ticket, pending.receipt, *attachment, nullptr) == CrashUpload::kUploaded);

    // A dump that changed is not uploaded; the report stays.
    const std::optional<ReportPackage> changing = BuildReportPackage("A crash whose dump then changed", found[0], TestFacts(), Facts(), true);
    const SendResult accepted = client.File(*changing, nullptr);
    WriteBytes(found[0].session.dump->path, MinidumpBytes(4242, found[0].name(), 2 * kDumpChunkBytes + 999));
    SetWritten(found[0].session.dump->path, kBase);
    CHECK(client.UploadDump(accepted.ticket, accepted.receipt, *changing->attachment, nullptr) == CrashUpload::kUnavailable);
    TrackedReport changed_report = TrackedReportOf(*changing, accepted.ticket, accepted.receipt, accepted.submitted_at);
    CHECK(!ResumeAttachment(logs, changed_report));

    // Deleted by the developer: the player's launcher keeps its last state and shows it as no longer available.
    CHECK(worker.Admin("DELETE", "/admin/api/incidents/" + sent.ticket).first == 200);
    statuses = client.Statuses(history.reports(), nullptr);
    CHECK(statuses && statuses->empty());
    CHECK(history.Apply(*statuses, {sent.ticket}) && history.Find(sent.ticket)->unavailable);
    CHECK(history.Find(sent.ticket)->status == kAwaitingPlayerTest);
    CHECK(client.Read(tracked, nullptr).outcome == ReadOutcome::kNotFound);
    CHECK(client.Feedback(*history.Find(sent.ticket), kTestFixed, TestFacts(), nullptr).outcome == FeedbackOutcome::kStale);
    CHECK(worker.Admin("GET", "/admin/api/incidents/" + filed.ticket + "/dump").first == 200);
    CHECK(worker.Admin("DELETE", "/admin/api/incidents/" + filed.ticket).first == 200);
    CHECK(worker.Admin("GET", "/admin/api/incidents/" + filed.ticket + "/dump").first == 404);
}


// ---- The service is confirmed before anything private leaves -----------------------------------------------------------

void TestServiceIdentity() {
    const ReportPackage package = SmallPackage();
    const std::string receipt(64, '1');
    TrackedReport tracked = Tracked("CFB-ABCDEF", 5, '1');
    tracked.status = kAwaitingPlayerTest;
    const CrashAttachment dump{"x.dmp", "x.dmp", 100, {}, std::string(64, '2'), 1};
    const auto everything = [&](const ReportClient& client) {
        client.File(package, nullptr);
        client.Statuses({tracked}, nullptr);
        client.Read(tracked, nullptr);
        client.Feedback(tracked, kTestFixed, TestFacts(), nullptr);
        client.UploadDump("CFB-ABCDEF", receipt, dump, nullptr);
    };
    for (const char* identity : {"{\"code\":\"ok\",\"proto\":1,\"service\":\"dcp-lobby\"}", "{\"code\":\"ok\",\"proto\":2,\"service\":\"cfb-online\"}",
                                 "{\"service\":\"cfb-online\"}", "{\"code\":\"ok\",\"proto\":1,\"service\":\"cfb-reports\"}",
                                 "not json"}) {
        Scripted other;
        other.identity = Ok(identity);
        const ReportClient client("http://127.0.0.1:9", other.Post(), true);
        CHECK(client.File(package, nullptr).outcome != SendOutcome::kSent);
        everything(client);
        CHECK(other.calls.empty());
        CHECK(!other.checks.empty() && other.checks[0] == "http://127.0.0.1:9/v1/service");
        CHECK(!client.verified());
    }
    for (const HttpAnswer& failed : {Status(404), Status(302), Unreachable(), Timeout()}) {
        Scripted down;
        down.identity = failed;
        const ReportClient client("http://127.0.0.1:9", down.Post(), true);
        everything(client);
        CHECK(down.calls.empty());
    }

    // The identity holds for the exact origin: copies share it, another client asks again.
    Scripted scripted;
    scripted.answers = {Ok(Filed())};
    const ReportClient client("http://127.0.0.1:9", scripted.Post(), true);
    CHECK(client.File(package, nullptr).outcome == SendOutcome::kSent && client.verified());
    const ReportClient copy = client;
    copy.File(package, nullptr);
    CHECK(scripted.checks.size() == 1 && copy.verified());
    const ReportClient elsewhere("http://127.0.0.1:10", scripted.Post(), true);
    CHECK(!elsewhere.verified());
    elsewhere.File(package, nullptr);
    CHECK(scripted.checks.size() == 2 && scripted.checks[1] == "http://127.0.0.1:10/v1/service");

    // Answering as something else later drops the identity, so the next request asks first again.
    scripted.answers = {Ok("{\"code\":\"ok\",\"proto\":1,\"service\":\"dcp-lobby\"}"), Ok(Filed())};
    CHECK(client.File(package, nullptr).outcome == SendOutcome::kUnsupportedProtocol && !client.verified());
    client.File(package, nullptr);
    CHECK(scripted.checks.size() == 3);

    // Production takes https only; plain http to loopback only for tests that ask for it.
    Scripted unused;
    for (const char* endpoint : {"http://127.0.0.1:9", "http://reports.example.com", "https://reports.example.com/v1", ""}) {
        const ReportClient refused(endpoint, unused.Post());
        CHECK(!refused.configured());
        everything(refused);
    }
    CHECK(unused.calls.empty() && unused.checks.empty());
    CHECK(ReportClient("https://cfb-reports.example.workers.dev", unused.Post()).configured());
}

// ---- Approved requests kept before they are sent ------------------------------------------------------------------------

void TestPending() {
    const fs::path logs = Folder("pending-logs");
    WriteCrash(logs, 50, 1000);
    const std::vector<ReportLog> found = FindReportLogs(logs, {});
    CHECK(found.size() == 1);
    if (found.empty()) return;
    const std::string original = ReadBytes(found[0].path()) + "Runtime: C:\\Users\\Marisol\\Documents\\notes.txt\n";
    WriteBytes(found[0].path(), original);
    SetWritten(found[0].path(), kBase);
    const std::optional<ReportPackage> package =
        BuildReportPackage("Pending reports keep only what was approved", FindReportLogs(logs, {})[0], TestFacts(), Facts(), true);
    CHECK(package && package->attachment);
    if (!package || !package->attachment) return;
    const PendingSubmission pending = PendingOf(*package, 1000);
    CHECK(pending.body == ReportRequestBody(*package).dump() && pending.request_id == package->request_id);
    CHECK(pending.dump_file == package->attachment->name && pending.dump_sha256 == package->attachment->sha256);

    const fs::path folder = Folder("pending-user");
    const fs::path file = folder / kPendingReportsFile;
    {
        PendingSubmissions store(file);
        store.Load();
        CHECK(store.Add(pending) && !store.Add(pending));
    }
    CHECK(OnlyUserMayOpen(file));
    const std::string saved = ReadBytes(file);
    CHECK(!Has(saved, "Marisol") && Has(saved, "<home>"));
    CHECK(!Has(saved, "MDMP"));
    PendingSubmissions store(file);
    store.Load();
    CHECK(store.entries().size() == 1 && store.entries()[0].body == pending.body);
    CHECK(store.Accept(pending.request_id, "CFB-PPPPPP", std::string(64, '7'), 2000));
    {
        PendingSubmissions again(file);
        again.Load();
        CHECK(again.Find(pending.request_id) && again.Find(pending.request_id)->accepted());
        const TrackedReport tracked = TrackedReportOf(*again.Find(pending.request_id), "CFB-PPPPPP", std::string(64, '7'), 2000);
        CHECK(tracked.description == "Pending reports keep only what was approved" && tracked.crash == CrashUploadState::kPending);
        CHECK(tracked.crash_sha256 == pending.dump_sha256);
    }
    CHECK(store.Remove(pending.request_id) && store.entries().empty());

    // Reports with a full log each, waiting while the service is unreachable, all load again.
    {
        PendingSubmission large = pending;
        std::optional<Json> request = Json::parse(large.body);
        CHECK(request.has_value());
        if (request) {
            request->set("log_text", std::string(kMostReportLogBytes, 'x'));
            large.body = request->dump();
        }
        PendingSubmissions many(folder / "many.json");
        many.Load();
        for (int i = 0; i < 6; ++i) CHECK(many.Add(Renewed(large, 6000 + i)));
        PendingSubmissions reloaded(folder / "many.json");
        reloaded.Load();
        CHECK(reloaded.entries().size() == 6 && !reloaded.read_only() && !fs::exists(folder / "many.json.damaged"));
    }

    CHECK(!RecoveryExpired(pending, 1000 + kRecoveryWindowMs - 1));
    CHECK(RecoveryExpired(pending, 1000 + kRecoveryWindowMs));
    CHECK(RecoveryExpired(pending, 1000 - 2 * kRecoveryWindowMs));
    const PendingSubmission renewed = Renewed(pending, 5000);
    CHECK(renewed.request_id != pending.request_id && renewed.created_at == 5000);
    const std::optional<Json> body = Json::parse(renewed.body);
    CHECK(body && (*body)["request_id"].as_string() == renewed.request_id && (*body)["log_text"].as_string() == package->Value("log_text"));

    // An entry whose request does not carry its own id, or is not a report, is never loaded: it could send anything.
    Json forged = Json::Object();
    Json list = Json::Array();
    Json entry = Json::Object();
    entry.set("request_id", std::string(32, 'a'));
    entry.set("body", std::string("{\"op\":\"incident.file\",\"request_id\":\"") + std::string(32, 'b') + "\"}");
    list.push(entry);
    Json other = Json::Object();
    other.set("request_id", std::string(32, 'c'));
    other.set("body", std::string("{\"op\":\"incident.status\",\"request_id\":\"") + std::string(32, 'c') + "\"}");
    list.push(other);
    forged.set("pending", std::move(list));
    WriteBytes(file, forged.dump());
    PendingSubmissions filtered(file);
    filtered.Load();
    CHECK(filtered.entries().empty());

    WriteBytes(file, "{ broken");
    PendingSubmissions damaged(file);
    CaptureOutput([&] { damaged.Load(); });
    CHECK(damaged.entries().empty() && !damaged.read_only() && ReadBytes(folder / "bug_report_pending.json.damaged") == "{ broken");

    // One holder of the submission lock at a time, in any process; it goes with its holder.
    {
        const SubmissionLock first(folder);
        CHECK(first.held());
        const SubmissionLock second(folder);
        CHECK(!second.held());
    }
    CHECK(SubmissionLock(folder).held());
    CHECK(!fs::exists(folder / kSubmissionLockFile));
}

// ---- TLS and redirects of the identity check ---------------------------------------------------------------------------

void TestTransportSecurity() {
    {
        LoopbackServer server([&](const std::string&) { return HttpReply(302, "", "Location: https://elsewhere.example/v1/service\r\n"); });
        const ReportClient client(server.Url(), HttpReportPost(server.Url()), true);
        CHECK(client.File(SmallPackage(), nullptr).outcome == SendOutcome::kUnsupportedProtocol);
        const std::vector<std::string> requests = server.requests();
        CHECK(requests.size() == 1 && requests[0].rfind("GET /v1/service HTTP/1.1\r\n", 0) == 0);
    }
    {
        // A server that is not TLS: the handshake fails, nothing is asked and nothing private is sent.
        LoopbackServer server([&](const std::string&) { return std::string("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}"); }, true);
        const std::string endpoint = "https://127.0.0.1:" + server.Url().substr(server.Url().rfind(':') + 1);
        CHECK(ValidReportEndpoint(endpoint));
        const ReportClient client(endpoint, HttpReportPost(endpoint));
        const SendResult result = client.File(SmallPackage(), nullptr);
        CHECK(result.outcome != SendOutcome::kSent && !client.verified());
        for (const std::string& request : server.requests()) {
            CHECK(!request.empty() && uint8_t(request[0]) == 0x16);
            CHECK(!Has(request, "/v1/") && !Has(request, "incident") && !Has(request, "The game froze"));
        }
    }
    const std::string download = ReadBytes(fs::path(CFB_TRG_SOURCE) / "src" / "download.cpp");
    CHECK(!download.empty());
    for (const char* weakening : {"SECURITY_FLAG_IGNORE", "WINHTTP_OPTION_SECURITY_FLAGS", "--insecure", "\"-k\""}) {
        CHECK(!Has(download, weakening));
    }
}

// ---- Recovery of an accepted report whose answer was lost ----------------------------------------------------------------

void TestRecovery() {
    WorkerProcess worker;
    if (!worker.Start()) {
        ++g_failures;
        std::printf("FAIL recovery: the Worker could not be started (CFB_NODE must name Node.js 22.15 or later)\n");
        return;
    }
    const ReportPost http = HttpReportPost(worker.url());
    const fs::path logs = Folder("recovery-logs");
    WriteCrash(logs, 60, 1000);
    const std::vector<ReportLog> found = FindReportLogs(logs, {});
    const fs::path user = Folder("recovery-user");
    const auto count = [&](const std::string& description) {
        const std::optional<Json> list = Json::parse(worker.Admin("GET", "/admin/api/incidents").second);
        size_t n = 0;
        for (const Json& incident : list ? (*list)["incidents"].items() : std::vector<Json>{}) n += incident["preview"].as_string() == description;
        return n;
    };

    // Taken by the service, the answer lost twice: the launcher knows only what it wrote before sending.
    const std::optional<ReportPackage> package = BuildReportPackage("Accepted while the answer was lost", found[0], TestFacts(), Facts(), false);
    CHECK(package.has_value());
    if (!package) return;
    {
        PendingSubmissions store(user / kPendingReportsFile);
        store.Load();
        CHECK(store.Add(PendingOf(*package, NowMs())));
        const ReportPost deaf = [&](const std::string& url, const std::string& body, const std::string& type, int retries, trg::Task* task) {
            const HttpAnswer answer = http(url, body, type, retries, task);
            return type.empty() ? answer : Timeout();
        };
        CHECK(ReportClient(worker.url(), deaf, true).FileBody(store.entries()[0].body, nullptr).outcome == SendOutcome::kTimeout);
    }
    CHECK(count("Accepted while the answer was lost") == 1);

    // After a restart: the same request, byte for byte, gets the same report back and no second one.
    PendingSubmissions restarted(user / kPendingReportsFile);
    restarted.Load();
    CHECK(restarted.entries().size() == 1 && restarted.entries()[0].body == ReportRequestBody(*package).dump());
    const ReportClient client(worker.url(), http, true);
    SendResult recovered;
    const std::string out = CaptureOutput([&] { recovered = client.FileBody(restarted.entries()[0].body, nullptr); });
    CHECK(recovered.outcome == SendOutcome::kSent && recovered.repeated);
    CHECK(!Has(out, recovered.receipt) && !Has(out, package->request_id));
    CHECK(count("Accepted while the answer was lost") == 1);
    const TrackedReport tracked = TrackedReportOf(restarted.entries()[0], recovered.ticket, recovered.receipt, recovered.submitted_at);
    CHECK(client.Read(tracked, nullptr).outcome == ReadOutcome::kRead);

    // The request id alone proves nothing: other contents under it are refused, and it opens no report.
    Json changed = Json::parse(restarted.entries()[0].body).value_or(Json::Object());
    changed.set("description", "Something the player never approved");
    CHECK(client.FileBody(changed.dump(), nullptr).outcome == SendOutcome::kRefused);
    TrackedReport guessed = tracked;
    guessed.receipt = package->request_id + package->request_id;
    CHECK(client.Read(guessed, nullptr).outcome == ReadOutcome::kNotFound);
    CHECK(count("Something the player never approved") == 0);
    const std::string admin = worker.Admin("GET", "/admin/api/incidents/" + recovered.ticket).second;
    CHECK(!Has(admin, recovered.receipt) && !Has(admin, package->request_id));

    // Two launchers recovering at once: one holds the lock and sends, the other sends nothing.
    const std::optional<ReportPackage> twice = BuildReportPackage("Recovered by two launchers at once", found[0], TestFacts(), Facts(), false);
    const std::string body = ReportRequestBody(*twice).dump();
    const ReportPost slow = [&](const std::string& url, const std::string& b, const std::string& type, int retries, trg::Task* task) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        return http(url, b, type, retries, task);
    };
    std::atomic<int> sent{0}, busy{0};
    const auto recover = [&] {
        const SubmissionLock lock(user);
        if (!lock.held()) {
            ++busy;
            return;
        }
        if (ReportClient(worker.url(), slow, true).FileBody(body, nullptr).outcome == SendOutcome::kSent) ++sent;
    };
    std::thread a(recover), b(recover);
    a.join();
    b.join();
    CHECK(sent == 1 && busy == 1);
    CHECK(count("Recovered by two launchers at once") == 1);

    // Taken, its answer lost, then deleted by the developer: recovery is told so and never makes it again.
    const std::optional<ReportPackage> deleted = BuildReportPackage("Taken, answer lost, then deleted", found[0], TestFacts(), Facts(), false);
    const PendingSubmission lost = PendingOf(*deleted, NowMs());
    const ReportPost silent = [&](const std::string& url, const std::string& b2, const std::string& type, int retries, trg::Task* task) {
        const HttpAnswer answer = http(url, b2, type, retries, task);
        return type.empty() ? answer : Timeout();
    };
    CHECK(ReportClient(worker.url(), silent, true).FileBody(lost.body, nullptr).outcome == SendOutcome::kTimeout);
    std::string ticket;
    if (const std::optional<Json> list = Json::parse(worker.Admin("GET", "/admin/api/incidents").second)) {
        for (const Json& incident : (*list)["incidents"].items()) {
            if (incident["preview"].as_string() == "Taken, answer lost, then deleted") ticket = incident["ticket"].as_string();
        }
    }
    CHECK(!ticket.empty() && worker.Admin("DELETE", "/admin/api/incidents/" + ticket).first == 200);
    for (int attempt = 0; attempt < 2; ++attempt) {
        const SendResult again = client.FileBody(lost.body, nullptr);
        CHECK(again.outcome == SendOutcome::kDeleted && again.receipt.empty() && again.ticket.empty());
    }
    CHECK(count("Taken, answer lost, then deleted") == 0);
}
} // namespace

// The game's "Online session:" line becomes the service's whitelisted `online` object; anything else in the log stays
// out of it, and a service from before the online diagnostics never receives the field.
void TestOnlineDiagnostics() {
    CHECK(!OnlineDiagnostics("Online: off\nGame started\n"));
    const std::string log =
        "Online session: service=connecting mode=none lobby_state=none role=none protocol=1 connect_failure=none "
        "disconnect_reason=none rtt_ms=0 packets_sent=0 packets_received=0 packets_lost=0 retransmits=0 matches=0 (x)\n"
        "Matching2: member 0x20 connected\n"
        "Online session: service=connected mode=versus_casual lobby_state=in_match role=host protocol=1 "
        "connect_failure=nat disconnect_reason=peer_left rtt_ms=99999 packets_sent=12 packets_received=34 packets_lost=5 "
        "retransmits=6 matches=2 ip=10.0.0.1 code=ABCD-2345 (exit)\n";
    const std::optional<Json> online = OnlineDiagnostics(log);
    CHECK(online.has_value());
    if (!online) return;
    CHECK((*online)["service"].as_string() == "connected" && (*online)["mode"].as_string() == "versus_casual" &&
          (*online)["lobby_state"].as_string() == "in_match" && (*online)["role"].as_string() == "host" &&
          (*online)["protocol"].as_int() == 1 && (*online)["connect_failure"].as_string() == "nat" &&
          (*online)["disconnect_reason"].as_string() == "peer_left" && (*online)["rtt_ms"].as_int() == 60000 &&
          (*online)["packets_sent"].as_int() == 12 && (*online)["packets_received"].as_int() == 34 &&
          (*online)["packets_lost"].as_int() == 5 && (*online)["retransmits"].as_int() == 6);
    CHECK(!online->has("ip") && !online->has("code") && !online->has("matches") && online->members().size() == 12);
    const std::optional<Json> odd = OnlineDiagnostics("Online session: service=hacked mode=coop rtt_ms=-4 role=host\n");
    CHECK(odd && !odd->has("service") && !odd->has("rtt_ms") && (*odd)["mode"].as_string() == "coop" && odd->members().size() == 2);

    ReportPackage package = SmallPackage();
    package.online = online;
    CHECK(ReportPreviewText(package).find("Online: service=connected mode=versus_casual") != std::string::npos);
    CHECK(ReportRequestBody(package).has("online"));
    const auto sent_online = [&](const char* identity) {
        Scripted scripted;
        scripted.identity.body = identity;
        scripted.answers = {Ok("{\"code\":\"ok\",\"proto\":1,\"service\":\"cfb-online\",\"ticket\":\"CFB-AAAAAA\","
                               "\"receipt\":\"" + std::string(64, 'a') + "\"}")};
        const ReportClient client("http://127.0.0.1:9", scripted.Post(), true);
        client.File(package, nullptr);
        CHECK(scripted.calls.size() == 1);
        const std::optional<Json> body = scripted.calls.empty() ? std::nullopt : Json::parse(scripted.calls[0].body);
        CHECK(body && (*body)["request_id"].as_string() == package.request_id);
        return body && body->has("online");
    };
    CHECK(!sent_online("{\"code\":\"ok\",\"proto\":1,\"service\":\"cfb-online\"}"));
    CHECK(sent_online("{\"code\":\"ok\",\"proto\":1,\"service\":\"cfb-online\",\"features\":[\"online\"]}"));
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    if (!MakeRoot()) {
        std::printf("FAIL: could not create an isolated temporary folder\n");
        return 1;
    }
    TestScrubber();
    TestFitLog();
    TestPuzzleReport();
    TestLargeLogs();
    TestLogsAndPackage();
    TestDumpAssociation();
    TestHistory();
    TestClient();
    TestOnlineDiagnostics();
    TestServiceIdentity();
    TestPending();
    TestHttpPost();
    TestTransportSecurity();
    TestEndToEnd();
    TestRecovery();
    RemoveRoot();
#ifdef _WIN32
    WSACleanup();
#endif
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
