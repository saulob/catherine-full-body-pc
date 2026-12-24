// Crash detection without a crash: the previous session's ending read from its log, its minidump's association and
// checks, the attachment the player may choose, the log numbering and the startup stages. Synthetic minidumps and logs in
// an isolated temporary folder, and headless child processes: no window, no GPU, no real process memory.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>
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
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "crash_dump.h"
#include "crash_report.h"
#include "crash_session.h"
#include "crypto.h"
#include "runtime_log.h"
#include "session_diagnostics.h"
#include "startup_stage.h"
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

unsigned long ProcessId() {
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(getpid());
#endif
}

#ifndef _WIN32
// Linux has no share modes: a file this process may not read stands for one another process holds. Root reads it
// anyway, so the caller skips the case when it is still readable.
bool MakeUnreadable(const fs::path& path) {
    std::error_code ec;
    fs::permissions(path, fs::perms::none, ec);
    return !ec && access(path.c_str(), R_OK) != 0;
}

void MakeReadable(const fs::path& path) {
    std::error_code ec;
    fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write, ec);
}
#endif

constexpr const char* kRootPrefix = "cfb-crash-tests-";
constexpr const char* kChildDirVariable = "CFB_CRASH_TEST_DIR";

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
    g_root = CanonicalTemp() / (std::string(kRootPrefix) + std::to_string(ProcessId()));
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

fs::path Folder(const char* name) {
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

size_t Count(const std::string& text, std::string_view part) {
    size_t count = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++count;
    return count;
}

fs::file_time_type FromUnix(int64_t seconds) {
    return std::chrono::file_clock::from_sys(std::chrono::sys_seconds(std::chrono::seconds(seconds)));
}

int64_t ToUnix(fs::file_time_type time) {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::file_clock::to_sys(time).time_since_epoch()).count();
}

const int64_t kBase =
    std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() - 3600;

void SetWritten(const fs::path& path, int64_t unix_seconds) {
    std::error_code ec;
    fs::last_write_time(path, FromUnix(unix_seconds), ec);
}

void Put32(std::string& out, size_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i) out[at + i] = char(value >> (8 * i));
}

struct DumpSpec {
    std::string comment;
    int64_t header_time = kBase;
    bool bad_magic = false;
    bool streams_past_end = false;
    uint32_t version = 0xA793;
    size_t padding = 256;
};

DumpSpec Spec(std::string comment, int64_t header_time = kBase) {
    DumpSpec spec;
    spec.comment = std::move(comment);
    spec.header_time = header_time;
    return spec;
}

// MINIDUMP_HEADER, a directory of a comment stream (CommentStreamA) and a thread list stream, then their data.
std::string MinidumpBytes(const DumpSpec& spec) {
    const std::string comment = spec.comment + '\0';
    constexpr size_t kHeader = 32, kDirectory = 2 * 12;
    std::string out(kHeader + kDirectory, '\0');
    std::memcpy(out.data(), spec.bad_magic ? "MDMQ" : "MDMP", 4);
    Put32(out, 4, spec.version);
    Put32(out, 8, 2);
    Put32(out, 12, uint32_t(kHeader));
    Put32(out, 20, uint32_t(spec.header_time));
    const uint32_t comment_rva = uint32_t(kHeader + kDirectory), threads_rva = comment_rva + uint32_t(comment.size());
    Put32(out, 32, 10);
    Put32(out, 36, uint32_t(comment.size()));
    Put32(out, 40, comment_rva);
    Put32(out, 44, 3);
    Put32(out, 48, uint32_t(spec.padding) + (spec.streams_past_end ? 4096u : 0u));
    Put32(out, 52, threads_rva);
    out += comment;
    for (size_t i = 0; i < spec.padding; ++i) out += char(i * 31 + 7);
    return out;
}

std::string Comment(unsigned long process, const std::string& log_name) {
    char text[512];
    CHECK(cfb_crash_dump_comment(text, sizeof(text), process, 0xC0000005ul, 77, log_name.c_str()));
    return text;
}

// The crash handler's block, formatted by production code, then its closing lines.
std::string CrashLogText(uint64_t process, const char* stage, uint32_t code = 0xC0000005u, bool current_format = true) {
    CrashReport report{};
    report.event = "Windows unhandled exception";
    report.version = "0.1.0";
    report.game_build = "CUSA14836 1.00 USA";
    report.startup_stage = current_format ? stage : nullptr;
    report.code = code;
    report.address = 0x140001234;
    report.location = "catherine_full_body.exe+0x1234";
    report.parameter_count = 2;
    report.parameters[1] = 0x10;
    report.thread_id = 77;
    report.process_id = process;
    char block[4096];
    crash_report_format(&report, block, sizeof(block));
    std::string text = "[run] 2026-11-26T10:00:00\n";
    if (current_format) text += std::string(CFB_STARTUP_PREFIX) + stage + "\n";
    else text += "Entering original x86-64 code at guest offset 0x1000\n";
    text += block;
    text += "  rax=0000000000000000\n" CRASH_REPORT_RULE;
    if (current_format) text += "Minidump: dump (next to this log)\nCrash: the process ends with exit code 3\n";
    return text;
}

fs::path WriteLog(const fs::path& folder, unsigned number, const std::string& text, int64_t written) {
    const fs::path path = folder / SessionLogName(number);
    WriteBytes(path, text);
    SetWritten(path, written);
    return path;
}

fs::path WriteDump(const fs::path& path, const DumpSpec& spec, int64_t written) {
    WriteBytes(path, MinidumpBytes(spec));
    SetWritten(path, written);
    return path;
}

SessionLog LogAt(const fs::path& path) {
    std::error_code ec;
    return SessionLog{path, Utf8(path.filename()), fs::last_write_time(path, ec), fs::file_size(path, ec), true};
}

// Every file under `folder`, its size and time: detection must leave all of them as they were.
std::map<std::string, std::pair<uintmax_t, int64_t>> Snapshot(const fs::path& folder) {
    std::map<std::string, std::pair<uintmax_t, int64_t>> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry;
        if (!it->is_regular_file(entry)) continue;
        files[Utf8(it->path())] = {it->file_size(entry), ToUnix(it->last_write_time(entry))};
    }
    return files;
}

// ---- Dump names, the writer's paths and the identity comment --------------------------------------------------------

void TestDumpNames() {
    const std::vector<std::string> names = DumpNamesOf("catherine_full_body_012.log");
    CHECK(names.size() == size_t(CFB_CRASH_DUMP_ATTEMPTS - 1));
    CHECK(names.front() == "catherine_full_body_012.dmp");
    CHECK(names[1] == "catherine_full_body_012_2.dmp");
    CHECK(names.back() == "catherine_full_body_012_19.dmp");
    for (const char* bad : {"catherine_full_body_12.log", "catherine_full_body_012.log.bak", "..\\catherine_full_body_012.log",
                            "catherine_full_body_012.dmp", "catherine_full_body_0x12.log", "catherine_full_body_12345678901.log",
                            "xcatherine_full_body_012.log", ""}) {
        CHECK(DumpNamesOf(bad).empty());
        CHECK(!IsSessionLogName(bad));
    }
    CHECK(SessionLogNumber("catherine_full_body_1234.log") == 1234u);
    CHECK(SessionLogName(7) == "catherine_full_body_007.log");

    // The crash handler and the launcher agree on every name the handler may use.
#ifdef _WIN32
    const std::string log = "C:\\games\\cfb\\logs\\catherine_full_body_012.log";
#else
    const std::string log = "/games/cfb/logs/catherine_full_body_012.log";
#endif
    for (int attempt = 1; attempt < CFB_CRASH_DUMP_ATTEMPTS; ++attempt) {
        char path[512];
        CHECK(cfb_crash_dump_path(path, sizeof(path), log.c_str(), attempt));
        CHECK(Utf8(fs::path(path).filename()) == names[size_t(attempt - 1)]);
        CHECK(fs::path(path).parent_path() == fs::path(log).parent_path());
    }
    char tiny[8];
    CHECK(!cfb_crash_dump_path(tiny, sizeof(tiny), log.c_str(), 1));
    CHECK(!cfb_crash_dump_path(tiny, sizeof(tiny), "C:\\logs.d\\run", 1));

    char comment[256];
    CHECK(cfb_crash_dump_comment(comment, sizeof(comment), 88, 0xC0000005ul, 77, log.c_str()));
    CHECK(std::string(comment) ==
          "Catherine: Full Body PC crash dump: process 88, exception 0xc0000005 on thread 77, log catherine_full_body_012.log");
    CHECK(!cfb_crash_dump_comment(tiny, sizeof(tiny), 88, 0, 77, log.c_str()));
}

// ---- Validation of one dump against its log ------------------------------------------------------------------------

void TestDumpValidation() {
    const fs::path folder = Folder("validation");
    const std::string log_name = SessionLogName(12);
    const fs::path log_path = WriteLog(folder, 12, CrashLogText(4242, "guest entry"), kBase);
    const SessionLog log = LogAt(log_path);
    const std::optional<uint64_t> pid = 4242;
    const fs::path dump = folder / "catherine_full_body_012.dmp";
    const DumpSpec valid = Spec(Comment(4242, log_name));

    WriteDump(dump, valid, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kNone);

    std::error_code ec;
    fs::remove(dump, ec);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kMissing);

    WriteBytes(dump, "");
    SetWritten(dump, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kEmpty);

    DumpSpec spec = valid;
    spec.bad_magic = true;
    WriteDump(dump, spec, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kNotADump);

    spec = valid;
    spec.version = 0x1234;
    WriteDump(dump, spec, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kNotADump);

    WriteBytes(dump, MinidumpBytes(valid).substr(0, 20));
    SetWritten(dump, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kNotADump);

    // Cut short after the directory, and a stream that ends past the file: still being written, or truncated.
    WriteBytes(dump, MinidumpBytes(valid).substr(0, 40));
    SetWritten(dump, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kIncomplete);
    spec = valid;
    spec.streams_past_end = true;
    WriteDump(dump, spec, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kIncomplete);

    spec = valid;
    spec.padding = size_t(kMostDumpBytes);
    WriteDump(dump, spec, kBase);
    CHECK(fs::file_size(dump) > kMostDumpBytes);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kTooLarge);

    // The file time pairs with the log's within kDumpPairingSeconds, both ways.
    for (const auto& [offset, expected] : std::vector<std::pair<int64_t, DumpProblem>>{
             {-kDumpPairingSeconds, DumpProblem::kNone},
             {-kDumpPairingSeconds - 1, DumpProblem::kStale},
             {kDumpPairingSeconds, DumpProblem::kNone},
             {kDumpPairingSeconds + 1, DumpProblem::kStale},
             {-86400, DumpProblem::kStale}}) {
        spec = valid;
        spec.header_time = kBase + offset;
        WriteDump(dump, spec, kBase + offset);
        CHECK(CheckCrashDump(log, pid, dump) == expected);
    }
    // So does the time the dump's own header records.
    for (const auto& [offset, expected] : std::vector<std::pair<int64_t, DumpProblem>>{
             {-kDumpPairingSeconds, DumpProblem::kNone}, {-kDumpPairingSeconds - 1, DumpProblem::kStale}, {-86400, DumpProblem::kStale}}) {
        spec = valid;
        spec.header_time = kBase + offset;
        WriteDump(dump, spec, kBase);
        CHECK(CheckCrashDump(log, pid, dump) == expected);
    }

    // Execution identity: the process and the log the dump's comment names.
    spec = valid;
    spec.comment = Comment(999, log_name);
    WriteDump(dump, spec, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kOtherExecution);
    spec.comment = Comment(4242, SessionLogName(11));
    WriteDump(dump, spec, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kOtherExecution);
    spec.comment = "";
    WriteDump(dump, spec, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kOtherExecution);
    spec.comment = Comment(42420, log_name);
    WriteDump(dump, spec, kBase);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kOtherExecution);
    WriteDump(dump, valid, kBase);
    CHECK(CheckCrashDump(log, std::nullopt, dump) == DumpProblem::kOtherExecution);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kNone);

    // Similar names never pair, whatever they hold.
    for (const char* name : {"catherine_full_body_0012.dmp", "catherine_full_body_012.dmp.tmp", "catherine_full_body_012_20.dmp",
                             "catherine_full_body_012_1.dmp", "catherine_full_body_0120.dmp", "xcatherine_full_body_012.dmp",
                             "catherine_full_body_012 .dmp", "catherine_full_body_014.dmp"}) {
        const fs::path similar = WriteDump(folder / name, valid, kBase);
        CHECK(CheckCrashDump(log, pid, similar) == DumpProblem::kNotThisLog);
    }

    // Unsafe or unexpected paths: another folder, a way out of the log's folder, a folder with the dump's name.
    const fs::path other = Folder("validation-other");
    WriteDump(other / "catherine_full_body_012.dmp", valid, kBase);
    CHECK(CheckCrashDump(log, pid, other / "catherine_full_body_012.dmp") == DumpProblem::kNotThisLog);
    CHECK(CheckCrashDump(log, pid, folder / ".." / "validation-other" / "catherine_full_body_012.dmp") == DumpProblem::kNotThisLog);
#ifndef _WIN32
    // POSIX resolves "sub/.." through sub itself.
    fs::create_directories(folder / "sub", ec);
#endif
    CHECK(CheckCrashDump(log, pid, folder / "sub" / ".." / "catherine_full_body_012.dmp") == DumpProblem::kNone);
    const fs::path nested = folder / "nested";
    fs::create_directories(nested / "catherine_full_body_012_2.dmp", ec);
    SessionLog nested_log = log;
    nested_log.path = nested / log_name;
    CHECK(CheckCrashDump(nested_log, pid, nested / "catherine_full_body_012_2.dmp") == DumpProblem::kNotAFile);
    SessionLog odd = log;
    odd.name = "notes.log";
    CHECK(CheckCrashDump(odd, pid, dump) == DumpProblem::kNotThisLog);
    const fs::path link = folder / "catherine_full_body_012_3.dmp";
    fs::create_symlink(dump, link, ec);
    if (!ec) {
        CHECK(CheckCrashDump(log, pid, link) == DumpProblem::kNotAFile);
    } else {
        std::printf("note: symbolic links unavailable here (%s); the link case is not exercised\n", ec.message().c_str());
    }

    // A dump another process holds without sharing cannot be read; once released it can.
#ifdef _WIN32
    const HANDLE held = CreateFileW(dump.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kUnreadable);
    CloseHandle(held);
#else
    if (MakeUnreadable(dump)) CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kUnreadable);
    MakeReadable(dump);
#endif
    CHECK(CheckCrashDump(log, pid, dump) == DumpProblem::kNone);

    // Generation in progress: the crash handler creates the file, then the dump writer fills it.
    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const SessionLog current = LogAt(WriteLog(folder, 13, CrashLogText(4343, "guest entry"), now));
    const fs::path pending = folder / "catherine_full_body_013.dmp";
#ifdef _WIN32
    const HANDLE fresh = CreateFileW(pending.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(fresh != INVALID_HANDLE_VALUE);
#else
    const int fresh = open(pending.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    CHECK(fresh >= 0);
#endif
    const DumpProblem while_writing = CheckCrashDump(current, 4343, pending);
    CHECK(while_writing == DumpProblem::kEmpty || while_writing == DumpProblem::kUnreadable);
#ifdef _WIN32
    CloseHandle(fresh);
#else
    if (fresh >= 0) close(fresh);
#endif
    CHECK(CheckCrashDump(current, 4343, pending) == DumpProblem::kEmpty);
    WriteBytes(pending, MinidumpBytes(Spec(Comment(4343, SessionLogName(13)), now)).substr(0, 60));
    CHECK(CheckCrashDump(current, 4343, pending) == DumpProblem::kIncomplete);
    WriteBytes(pending, MinidumpBytes(Spec(Comment(4343, SessionLogName(13)), now)));
    CHECK(CheckCrashDump(current, 4343, pending) == DumpProblem::kNone);
}

// ---- The previous session: which log, how it ended, which dump ------------------------------------------------------

void TestPreviousSessionAssociation() {
    const fs::path folder = Folder("association");
    WriteLog(folder, 10, CrashLogText(1010, "guest entry"), kBase);
    WriteDump(folder / "catherine_full_body_010.dmp", Spec(Comment(1010, SessionLogName(10))), kBase);
    WriteLog(folder, 11, CrashLogText(1011, "first frame presented"), kBase + 600);
    WriteDump(folder / "catherine_full_body_011.dmp", Spec(Comment(1011, SessionLogName(11)), kBase + 600), kBase + 600);
    const fs::path running = folder / SessionLogName(12);
    WriteBytes(running, "[run] current\n");

    const auto before = Snapshot(folder);
    std::optional<PreviousSession> previous = FindPreviousSession(folder, running);
    CHECK(previous && previous->log.name == SessionLogName(11));
    CHECK(previous && previous->Crashed() && previous->CanAttachDump());
    CHECK(previous && previous->dump->name == "catherine_full_body_011.dmp");
    CHECK(previous && previous->diagnostics.process_id == 1011u);

    // The newer file time of another session's log and dump does not make it the previous one: the number does.
    SetWritten(folder / SessionLogName(10), kBase + 7200);
    SetWritten(folder / "catherine_full_body_010.dmp", kBase + 7200);
    previous = FindPreviousSession(folder, running);
    CHECK(previous && previous->log.name == SessionLogName(11) && previous->dump->name == "catherine_full_body_011.dmp");

    // A dump of another execution under the previous log's name is never attached; a later one of its own is.
    WriteDump(folder / "catherine_full_body_011.dmp", Spec(Comment(1010, SessionLogName(10)), kBase + 600), kBase + 600);
    previous = FindPreviousSession(folder, running);
    CHECK(previous && previous->Crashed() && !previous->dump && !previous->CanAttachDump());
    WriteDump(folder / "catherine_full_body_011_2.dmp", Spec(Comment(1011, SessionLogName(11)), kBase + 601), kBase + 601);
    previous = FindPreviousSession(folder, running);
    CHECK(previous && previous->CanAttachDump() && previous->dump->name == "catherine_full_body_011_2.dmp");

    // Of two dumps of the session that can be attached, the newer; one that cannot never wins over one that can.
    WriteDump(folder / "catherine_full_body_011_3.dmp", Spec(Comment(1011, SessionLogName(11)), kBase + 605), kBase + 605);
    DumpSpec broken = Spec(Comment(1011, SessionLogName(11)), kBase + 610);
    broken.streams_past_end = true;
    WriteDump(folder / "catherine_full_body_011_4.dmp", broken, kBase + 610);
    previous = FindPreviousSession(folder, running);
    CHECK(previous && previous->dump->name == "catherine_full_body_011_3.dmp" && previous->dump_problem == DumpProblem::kNone);

    // A log without a number is not a session: the newest numbered log is the previous one.
    previous = FindPreviousSession(folder, folder / "custom.log");
    CHECK(previous && previous->log.name == SessionLogName(12) && !previous->Crashed());
    previous = FindPreviousSession(folder, folder / SessionLogName(12));
    CHECK(previous && previous->log.name == SessionLogName(11));
    CHECK(!FindPreviousSession(folder, folder / SessionLogName(1)));
    CHECK(!FindPreviousSession(folder, folder / SessionLogName(20)));
    CHECK(!FindPreviousSession(Folder("association-empty"), Folder("association-empty") / SessionLogName(5)));

    // Detection reads only: every log and dump is still there, unchanged.
    WriteDump(folder / "catherine_full_body_011_4.dmp", broken, kBase + 610);
    const auto kept = Snapshot(folder);
    (void)FindPreviousSession(folder, running);
    (void)PrepareCrashReport(*FindPreviousSession(folder, running), true);
    CHECK(Snapshot(folder) == kept);
    CHECK(before.size() + 3 == kept.size());
}

// ---- How the session ended ------------------------------------------------------------------------------------------

SessionDiagnostics Classify(const std::string& text) { return ClassifySessionLog(text); }

void TestClassification() {
    SessionDiagnostics d = Classify("[run] x\nStartup: log ready\nLauncher: closed\n" RUNTIME_LOG_CLEAN_EXIT_LINE "\n");
    CHECK(d.termination == Termination::kCleanExit && !IsCrash(d.termination));
    for (const char* legacy : {"Runtime: guest requested exit(0)\n", "Runtime: guest requested _exit(0)\n",
                               "LoadExec: /app0/eboot.bin -> x\n", "Launcher: closed\n"}) {
        CHECK(Classify(std::string("[run] old\nEntering original x86-64 code at guest offset 0x1\n") + legacy).termination ==
              Termination::kCleanExit);
    }
    CHECK(Classify("Launcher: closed, starting the game\n").termination == Termination::kUnknown);

    d = Classify(CrashLogText(88, "guest entry"));
    CHECK(d.termination == Termination::kNativeException);
    CHECK(d.exit_code == 3);
    CHECK(d.exception == "0xC0000005 (ACCESS_VIOLATION)");
    CHECK(d.faulting_module == "catherine_full_body.exe+0x1234");
    CHECK(d.process_id == 88u);
    CHECK(d.last_stage == "guest entry");
    CHECK(d.reason == "Windows unhandled exception");
    CHECK(d.minidump_note == "dump (next to this log)");

    d = Classify(CrashLogText(88, "boot image loaded", 0xC0000017u));
    CHECK(d.termination == Termination::kOutOfMemory && d.exit_code == 3);

    // Older logs: no stage, no exit line, no minidump line.
    d = Classify(CrashLogText(88, "", 0xC0000005u, false));
    CHECK(d.termination == Termination::kNativeException);
    CHECK(!d.exit_code && d.last_stage.empty() && d.reached_guest && d.process_id == 88u);

    const std::string device_lost =
        "Startup: Vulkan device created (Test GPU (NVIDIA 555.1, Vulkan 1.3))\n"
        "GPU device lost: first detected in vkQueueSubmit (submit), result -4, thread 12 (cfb:gpu), tick 77\n"
        "GPU timeline: last 2 Vulkan calls, oldest first\n"
        "GPU timeline: #1 thread 12 vkQueueSubmit (submit) draw tick 77: VK_ERROR_DEVICE_LOST (-4)\n"
        "GPU [Render_Vulkan] <Critical> vk_instance.cpp:1 ReportDeviceLost: Vulkan device lost: Test GPU, driver 0x8ab0000\n"
        "GPU [Render_Vulkan] <Critical> vk_instance.cpp:2 ReportDeviceLost: Heap 0: 7000 MiB used of 7800 MiB budget, size 8192 MiB\n"
        "Device fault: page fault\n"
        "Device fault: invalid read at 0xabc000 (precision 0x1000)\n"
        "STOP: GPU device lost: first detected in vkQueueSubmit (submit), result -4, thread 12 (cfb:gpu), tick 77; device Test GPU "
        "(NVIDIA 555.1, Vulkan 1.3); device fault: page fault (exit code 25)\n";
    d = Classify(device_lost);
    CHECK(d.termination == Termination::kDeviceLost);
    CHECK(d.exit_code == 25 && d.vulkan_operation == "vkQueueSubmit (submit)" && d.vulkan_result == -4 && d.scheduler_tick == 77u);
    CHECK(d.gpu_device == "Test GPU (NVIDIA 555.1, Vulkan 1.3)");
    CHECK(d.gpu_driver == "0x8ab0000");
    CHECK(d.device_fault == "Device fault: page fault");
    CHECK(d.heap_budget.size() == 1 && d.heap_budget[0] == "Heap 0: 7000 MiB used of 7800 MiB budget, size 8192 MiB");
    CHECK(d.gpu_timelines == 1 && d.stop_lines == 1);
    CHECK(d.last_stage == "Vulkan device created");

    // Incomplete device-loss diagnostics: the root line alone still names the loss.
    d = Classify("GPU device lost: first detected in vkQueuePresentKHR (present), result -4, thread 3 (x), tick 0\n");
    CHECK(d.termination == Termination::kDeviceLost && d.exit_code == 25 && d.stop_lines == 0 && d.device_fault.empty());
    d = Classify("GPU device lost: first detected in vkWaitForFences\n");
    CHECK(d.termination == Termination::kDeviceLost && d.vulkan_operation == "vkWaitForFences" && !d.vulkan_result && !d.scheduler_tick);

    const std::string assertion = "GPU [Debug] <Critical> assert.cpp:1 f: Assertion Failed!\nan invalid pipeline\n"
                                  "GPU timeline: last 1 Vulkan calls, oldest first\nSTOP: GPU library assertion failed (see GPU log above)\n";
    d = Classify("GPU [Render_Vulkan] <Warning> image.cpp:1 f: Out of video memory: image 64x64x1 in system memory\n" + assertion);
    CHECK(d.termination == Termination::kGpuAssertion && d.exit_code == 23 && d.gpu_timelines == 1 && d.stop_lines == 1);
    d = Classify("GPU [Debug] <Critical> assert.cpp:1 f: Assertion Failed!\nFailed allocating buffer with error ErrorOutOfDeviceMemory\n"
                 "GPU timeline: last 1 Vulkan calls, oldest first\nSTOP: GPU library assertion failed (see GPU log above)\n");
    CHECK(d.termination == Termination::kOutOfMemory && d.exit_code == 23);

    // Unrelated failures keep their own kind.
    d = Classify("Startup: log ready\nStartup: crash handler installed\nERROR: bad boot file signature\n");
    CHECK(d.termination == Termination::kStartupFailure && d.exit_code == 1 && d.last_stage == "crash handler installed");
    CHECK(d.reason == "bad boot file signature");
    d = Classify("Startup: boot image loaded\nERROR: guest memory unavailable before starting GPU or game threads\n");
    CHECK(d.termination == Termination::kOutOfMemory && d.exit_code == 1);
    d = Classify("Startup: guest entry\nSTOP: first unsupported PS4 import: foo (index 3)\n");
    CHECK(d.termination == Termination::kRuntimeFatal && d.reason == "first unsupported PS4 import: foo (index 3)");
    d = Classify("Startup: imports resolved\nSTOP: first unsupported PS4 import: foo (index 3)\n");
    CHECK(d.termination == Termination::kStartupFailure);
    d = Classify("Startup: guest entry\nSTOP: VirtualAlloc failed at 0000000100000000 (+0x1000), error 1455\n");
    CHECK(d.termination == Termination::kOutOfMemory);
    d = Classify("Startup: guest entry\nERROR: entry unexpectedly returned\n");
    CHECK(d.termination == Termination::kRuntimeFatal && d.exit_code == 1);
    d = Classify("Startup: guest entry\nRuntime: guest requested exit(3)\n");
    CHECK(d.termination == Termination::kRuntimeFatal && d.exit_code == 3);

    // Without an ending: killed, a power loss or a hang that was closed. Never a crash, never a clean exit.
    d = Classify("Startup: guest entry\nStartup: first frame presented\nHang diagnostic written: logs\\hang_001.txt (the game "
                 "window stopped answering for 5 s)\n");
    CHECK(d.termination == Termination::kUnknown && !IsCrash(d.termination) && d.last_stage == "first frame presented");
    CHECK(d.hang_report == "logs\\hang_001.txt (the game window stopped answering for 5 s)");
    CHECK(Classify("").termination == Termination::kUnknown);
    CHECK(Classify("\r\n\r\n").termination == Termination::kUnknown);

    // A crash after the clean exit was recorded is still a crash.
    CHECK(Classify(RUNTIME_LOG_CLEAN_EXIT_LINE "\n" + CrashLogText(5, "guest entry")).termination == Termination::kNativeException);

    const auto facts = SessionFacts(Classify(device_lost));
    const auto value = [&](const char* key) {
        for (const auto& [k, v] : facts) {
            if (k == key) return v;
        }
        return std::string();
    };
    CHECK(value("termination") == "device_lost" && value("exit_code") == "25" && value("vulkan_result") == "-4");
    CHECK(value("scheduler_tick") == "77" && value("gpu_driver") == "0x8ab0000" && value("gpu_timeline") == "in the log");
    CHECK(std::count_if(facts.begin(), facts.end(), [](const auto& f) { return Has(f.second, "Device fault"); }) == 1);
    CHECK(std::none_of(facts.begin(), facts.end(), [](const auto& f) { return Has(f.second, "GPU timeline: #"); }));
}

void TestLauncherDetection() {
    const fs::path folder = Folder("detection");
    const auto previous_of = [&](unsigned number, const std::string& text) {
        WriteLog(folder, number, text, kBase);
        return FindPreviousSession(folder, folder / SessionLogName(number + 1));
    };
    std::optional<PreviousSession> s = previous_of(1, "Startup: log ready\nLauncher: closed\n" RUNTIME_LOG_CLEAN_EXIT_LINE "\n");
    CHECK(s && !s->Crashed() && CrashNoticeLines(*s).empty());
    CHECK(s && PrepareCrashReport(*s, true).attachment == std::nullopt);

    s = previous_of(2, CrashLogText(202, "guest entry"));
    CHECK(s && s->Crashed() && s->diagnostics.termination == Termination::kNativeException);
    CHECK(s && !s->dump && s->dump_problem == DumpProblem::kMissing);
    const std::vector<std::string> native = s ? CrashNoticeLines(*s) : std::vector<std::string>{};
    CHECK(!native.empty() && native[0] == "Crash detected: Native exception");
    CHECK(std::find(native.begin(), native.end(), "Session log: " + SessionLogName(2)) != native.end());
    CHECK(std::find(native.begin(), native.end(), "Exit code: 3") != native.end());
    CHECK(std::find(native.begin(), native.end(), "Last startup stage: guest entry") != native.end());

    s = previous_of(3, "GPU device lost: first detected in vkQueuePresentKHR (present), result -4, thread 3 (x), tick 9\n"
                       "STOP: GPU device lost: first detected in vkQueuePresentKHR (present), result -4, thread 3 (x), tick 9; "
                       "device unknown; device fault not queried (exit code 25)\n");
    CHECK(s && s->diagnostics.termination == Termination::kDeviceLost);
    const std::vector<std::string> lost = s ? CrashNoticeLines(*s) : std::vector<std::string>{};
    CHECK(std::find(lost.begin(), lost.end(), "Vulkan: vkQueuePresentKHR (present), result -4, tick 9") != lost.end());

    s = previous_of(4, "STOP: GPU library assertion failed (see GPU log above)\n");
    CHECK(s && s->diagnostics.termination == Termination::kGpuAssertion && s->diagnostics.exit_code == 23);

    s = previous_of(5, "Startup: log ready\nERROR: cannot open boot file; install the game from the launcher first\n");
    CHECK(s && s->diagnostics.termination == Termination::kStartupFailure && s->Crashed());

    s = previous_of(6, "");
    CHECK(s && s->diagnostics.termination == Termination::kUnknown && !s->Crashed());
    s = previous_of(7, "Startup: log ready\nStartup: crash handler installed\n");
    CHECK(s && s->diagnostics.termination == Termination::kUnknown && s->diagnostics.last_stage == "crash handler installed");

    // A log another process holds cannot be read: the session is there, its ending is unknown.
    WriteLog(folder, 8, CrashLogText(808, "guest entry"), kBase);
    const fs::path held_path = folder / SessionLogName(8);
#ifdef _WIN32
    const HANDLE held = CreateFileW(held_path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE);
    s = FindPreviousSession(folder, folder / SessionLogName(9));
    CHECK(s && !s->log.readable && s->diagnostics.termination == Termination::kUnknown);
    CloseHandle(held);
#else
    if (MakeUnreadable(held_path)) {
        s = FindPreviousSession(folder, folder / SessionLogName(9));
        CHECK(s && !s->log.readable && s->diagnostics.termination == Termination::kUnknown);
    }
    MakeReadable(held_path);
#endif

    // Missing: the previous session's log was discarded (a clean exit with Detailed logging off).
    CHECK(!FindPreviousSession(folder, folder / SessionLogName(31)));
    // A folder or a link where the previous log should be is not a session.
    std::error_code ec;
    fs::create_directories(folder / SessionLogName(40), ec);
    CHECK(!FindPreviousSession(folder, folder / SessionLogName(41)));

    // A long log: the head and the tail are read, the middle is not needed.
    std::string big = "Startup: log ready\nStartup: guest entry\n";
    while (big.size() < kSessionHeadBytes + kSessionTailBytes + 4096) big += "Runtime: noise line that fills the middle of the log\n";
    big += CrashLogText(909, "first frame presented");
    s = previous_of(50, big);
    CHECK(s && s->diagnostics.termination == Termination::kNativeException && s->diagnostics.process_id == 909u);
    CHECK(s && s->diagnostics.last_stage == "first frame presented");
}

// ---- The attachment the player may choose ---------------------------------------------------------------------------

std::string Hex(const uint8_t (&digest)[32]) {
    std::string hex;
    char two[3];
    for (const uint8_t byte : digest) {
        std::snprintf(two, sizeof(two), "%02x", byte);
        hex += two;
    }
    return hex;
}

void TestAttachment() {
    const fs::path folder = Folder("attachment");
    WriteLog(folder, 21, CrashLogText(2121, "first frame presented"), kBase);
    DumpSpec spec = Spec(Comment(2121, SessionLogName(21)));
    spec.padding = 3 * kDumpChunkBytes + 123;
    const fs::path dump = WriteDump(folder / "catherine_full_body_021.dmp", spec, kBase);
    std::optional<PreviousSession> session = FindPreviousSession(folder, folder / SessionLogName(22));
    CHECK(session && session->CanAttachDump());
    if (!session || !session->CanAttachDump()) return;

    const std::vector<std::string> notice = CrashNoticeLines(*session);
    CHECK(std::find(notice.begin(), notice.end(), "Minidump: " + DumpLabel(*session->dump) +
                                                      ", attached to a bug report only if you choose") != notice.end());
    CHECK(DumpLabel(*session->dump) == "catherine_full_body_021.dmp (" + SizeText(fs::file_size(dump)) + ")");
    CHECK(SizeText(512) == "512 bytes" && SizeText(196904) == "192 KB" && SizeText(2 * 1024 * 1024 + 200 * 1024) == "2.2 MB");

    // Without the player's choice nothing of the dump is prepared, and the report is complete without it.
    const CrashReportDraft without = PrepareCrashReport(*session, false);
    CHECK(!without.attachment_requested && !without.attachment && without.attachment_problem == DumpProblem::kNone);
    CHECK(std::none_of(without.facts.begin(), without.facts.end(), [](const auto& f) { return f.first.rfind("dump_", 0) == 0; }));
    CHECK(!without.facts.empty() && without.facts[0] == std::make_pair(std::string("log_file"), SessionLogName(21)));
    CHECK(std::any_of(without.facts.begin(), without.facts.end(),
                      [](const auto& f) { return f.first == "termination" && f.second == "native_exception"; }));

    const CrashReportDraft with = PrepareCrashReport(*session, true);
    CHECK(with.attachment_requested && with.attachment && with.attachment_problem == DumpProblem::kNone);
    if (!with.attachment) return;
    const std::string bytes = ReadBytes(dump);
    uint8_t digest[32];
    CHECK(crypto::Sha256(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), digest));
    CHECK(with.attachment->sha256 == Hex(digest));
    CHECK(with.attachment->bytes == bytes.size() && with.attachment->name == "catherine_full_body_021.dmp");
    CHECK(with.attachment->chunks == (bytes.size() + kDumpChunkBytes - 1) / kDumpChunkBytes && with.attachment->chunks == 4);
    const auto fact = [&](const char* key) {
        for (const auto& [k, v] : with.facts) {
            if (k == key) return v;
        }
        return std::string();
    };
    CHECK(fact("dump_file") == "catherine_full_body_021.dmp" && fact("dump_bytes") == std::to_string(bytes.size()) &&
          fact("dump_sha256") == Hex(digest));

    // Chunks are read from the file again, bounded, and stop once the file is no longer the one that was checked.
    std::string joined;
    for (size_t i = 0; i < with.attachment->chunks; ++i) {
        const std::optional<std::string> chunk = ReadDumpChunk(*with.attachment, i);
        CHECK(chunk && chunk->size() <= kDumpChunkBytes);
        if (chunk) joined += *chunk;
    }
    CHECK(joined == bytes);
    CHECK(!ReadDumpChunk(*with.attachment, with.attachment->chunks));
    CHECK(!ReadDumpChunk(*with.attachment, size_t(-1)));
    CHECK(RecheckCrashDump(*session->dump) == DumpProblem::kNone);
    WriteBytes(dump, bytes + "x");
    SetWritten(dump, kBase);
    CHECK(RecheckCrashDump(*session->dump) == DumpProblem::kChanged);
    CHECK(!ReadDumpChunk(*with.attachment, 0));
    WriteBytes(dump, bytes);
    SetWritten(dump, kBase + 1);
    CHECK(RecheckCrashDump(*session->dump) == DumpProblem::kChanged);
    CHECK(PrepareCrashReport(*session, true).attachment_problem == DumpProblem::kChanged);
    std::error_code ec;
    fs::remove(dump, ec);
    CHECK(RecheckCrashDump(*session->dump) == DumpProblem::kMissing);
    CHECK(!ReadDumpChunk(*with.attachment, 0));

    // Asked for, but there is no dump of this session, or it cannot be sent: the report goes without one.
    WriteDump(folder / "catherine_full_body_021.dmp", spec, kBase);
    session = FindPreviousSession(folder, folder / SessionLogName(22));
    spec.streams_past_end = true;
    WriteDump(folder / "catherine_full_body_021.dmp", spec, kBase);
    session = FindPreviousSession(folder, folder / SessionLogName(22));
    CHECK(session && session->dump && session->dump_problem == DumpProblem::kIncomplete && !session->CanAttachDump());
    if (session) {
        const CrashReportDraft refused = PrepareCrashReport(*session, true);
        CHECK(refused.attachment_requested && !refused.attachment && refused.attachment_problem == DumpProblem::kIncomplete);
        const std::vector<std::string> lines = CrashNoticeLines(*session);
        CHECK(std::find(lines.begin(), lines.end(), "Minidump: catherine_full_body_021.dmp cannot be attached (incomplete)") !=
              lines.end());
    }
    fs::remove(folder / "catherine_full_body_021.dmp", ec);
    session = FindPreviousSession(folder, folder / SessionLogName(22));
    CHECK(session && PrepareCrashReport(*session, true).attachment_problem == DumpProblem::kMissing);
}

// ---- Log numbering and rotation -------------------------------------------------------------------------------------

void CloseLog(void* handle) {
#ifdef _WIN32
    CloseHandle(static_cast<HANDLE>(handle));
#else
    close(int(intptr_t(handle)));
#endif
}

void TestLogNumbering() {
    const fs::path dir = Folder("numbering");
    WriteBytes(dir / "catherine_full_body_041.dmp", "MDMP");
    char path[4200];
    void* handle = nullptr;
    CHECK(runtime_log_create(Utf8(dir).c_str(), nullptr, path, sizeof(path), &handle));
    CloseLog(handle);
    CHECK(fs::path(path).filename() == SessionLogName(42));
    WriteBytes(dir / "catherine_full_body_050_2.dmp", "MDMP");
    CHECK(runtime_log_create(Utf8(dir).c_str(), nullptr, path, sizeof(path), &handle));
    CloseLog(handle);
    CHECK(fs::path(path).filename() == SessionLogName(51));
    std::error_code ec;
    fs::create_directories(dir / "catherine_full_body_090.dmp", ec);
    WriteBytes(dir / "catherine_full_body_080.dmp.part", "x");
    CHECK(runtime_log_create(Utf8(dir).c_str(), nullptr, path, sizeof(path), &handle));
    CloseLog(handle);
    CHECK(fs::path(path).filename() == SessionLogName(52));

    // Rotation drops the dumps of the runs it drops, and only those.
    const fs::path rotated = Folder("rotation");
    for (unsigned n = 1; n <= 60; ++n) {
        WriteBytes(rotated / SessionLogName(n), "run\n");
        if (n % 3 == 0) WriteBytes(rotated / ("catherine_full_body_" + std::string(SessionLogName(n)).substr(20, 3) + ".dmp"), "MDMP");
        if (n % 5 == 0) WriteBytes(rotated / ("catherine_full_body_" + std::string(SessionLogName(n)).substr(20, 3) + "_2.dmp"), "MDMP");
    }
    WriteBytes(rotated / "catherine_full_body_notes.dmp", "kept");
    WriteBytes(rotated / "other.dmp", "kept");
    CHECK(runtime_log_create(Utf8(rotated).c_str(), nullptr, path, sizeof(path), &handle));
    CloseLog(handle);
    CHECK(fs::path(path).filename() == SessionLogName(61));
    CHECK(!fs::exists(rotated / SessionLogName(11)) && fs::exists(rotated / SessionLogName(12)));
    CHECK(!fs::exists(rotated / "catherine_full_body_009.dmp") && !fs::exists(rotated / "catherine_full_body_010_2.dmp"));
    CHECK(fs::exists(rotated / "catherine_full_body_012.dmp") && fs::exists(rotated / "catherine_full_body_015_2.dmp"));
    CHECK(fs::exists(rotated / "catherine_full_body_060.dmp") && fs::exists(rotated / "catherine_full_body_060_2.dmp"));
    CHECK(fs::exists(rotated / "catherine_full_body_notes.dmp") && fs::exists(rotated / "other.dmp"));
}

// ---- Startup stages -------------------------------------------------------------------------------------------------

void TestStageNames() {
    std::vector<std::string> names;
    for (int stage = 0; stage < CFB_STARTUP_STAGE_COUNT; ++stage) {
        const char* name = cfb_startup_stage_name(stage);
        CHECK(name && *name);
        if (name) names.push_back(name);
    }
    std::vector<std::string> sorted = names;
    std::sort(sorted.begin(), sorted.end());
    CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end());
    CHECK(!cfb_startup_stage_name(-1) && !cfb_startup_stage_name(CFB_STARTUP_STAGE_COUNT));

    CrashReport report{};
    report.event = "Windows unhandled exception";
    report.startup_stage = "guest entry";
    char text[2048];
    CHECK(Has(std::string(text, crash_report_format(&report, text, sizeof(text))), "\nStartup stage: guest entry\n"));
    report.startup_stage = nullptr;
    CHECK(!Has(std::string(text, crash_report_format(&report, text, sizeof(text))), "Startup stage"));
}

[[noreturn]] void Fail(const char* message) {
    std::fprintf(stderr, "ERROR: %s\n", message);
    runtime_log_flush();
    std::exit(1);
}

void Stages(std::initializer_list<CfbStartupStage> stages) {
    for (const CfbStartupStage stage : stages) cfb_startup_stage(stage, stage == CFB_STARTUP_GAME_BUILD ? "CUSA14836 1.00 USA" : nullptr);
}

constexpr std::initializer_list<CfbStartupStage> kBeforeGpu = {
    CFB_STARTUP_LOG_READY, CFB_STARTUP_GAME_FILES,  CFB_STARTUP_PROCESSOR, CFB_STARTUP_GAME_BUILD,
    CFB_STARTUP_CRASH_HANDLER, CFB_STARTUP_RUNTIME, CFB_STARTUP_BOOT_IMAGE, CFB_STARTUP_GUEST_MEMORY,
};

// A child that starts a session log like the loader and stops where its scenario says, as the loader would.
int RunStartupChild(const std::string& scenario) {
    const char* dir = std::getenv(kChildDirVariable);
    fs::path folder = dir ? PathFromUtf8(dir) : fs::path{};
    if (folder.empty() || !IsInside(folder, CanonicalTemp())) return 2;
    char path[4200];
    if (!runtime_log_start(dir, nullptr, path, sizeof(path))) return 2;
    if (scenario == "before-gpu") {
        Stages(kBeforeGpu);
        Fail("GPU initialization failed");
    }
    if (scenario == "runtime") {
        Stages({CFB_STARTUP_LOG_READY, CFB_STARTUP_GAME_FILES, CFB_STARTUP_PROCESSOR, CFB_STARTUP_CRASH_HANDLER});
        Fail("bad boot file signature");
    }
    if (scenario == "vulkan") {
        Stages(kBeforeGpu);
        Stages({CFB_STARTUP_VULKAN_INSTANCE});
        std::fputs("STOP: GPU library assertion failed (see GPU log above)\n", stderr);
        runtime_log_flush();
        std::_Exit(23);
    }
    if (scenario == "complete") {
        for (int stage = 0; stage < CFB_STARTUP_STAGE_COUNT; ++stage) cfb_startup_stage(CfbStartupStage(stage), nullptr);
        runtime_log_mark_clean_exit();
        runtime_log_mark_clean_exit();
        runtime_log_flush();
        std::exit(0);
    }
    if (scenario == "crash") {
        std::atomic<bool> go{false};
        std::vector<std::thread> threads;
        for (int i = 0; i < 8; ++i) {
            threads.emplace_back([&go] {
                while (!go.load()) {
                }
                cfb_startup_stage(CFB_STARTUP_LOG_READY, nullptr);
            });
        }
        go = true;
        for (std::thread& thread : threads) thread.join();
        Stages({CFB_STARTUP_LOG_READY, CFB_STARTUP_GUEST_ENTRY});
        CrashReport report{};
        report.event = "Windows unhandled exception";
        report.code = 0xC0000005u;
        report.startup_stage = cfb_startup_stage_last();
        report.process_id = ProcessId();
        char block[4096];
        crash_report_format(&report, block, sizeof(block));
        std::fputs(block, stderr);
        std::fputs(CRASH_REPORT_RULE "Crash: the process ends with exit code 3\n", stderr);
        runtime_log_flush();
        std::_Exit(3);
    }
    return 2;
}

struct ChildRun {
    int status = -1;
    std::optional<PreviousSession> session;
    std::string text;
};

ChildRun RunChild(const std::string& self, const fs::path& folder, unsigned number, const char* scenario) {
    ChildRun run;
#ifdef _WIN32
    _putenv_s(kChildDirVariable, Utf8(folder).c_str());
    const std::string command = "\"" + self + "\" --startup-child " + scenario + " >NUL 2>&1";
    run.status = std::system(command.c_str());
#else
    setenv(kChildDirVariable, Utf8(folder).c_str(), 1);
    const std::string command = "'" + self + "' --startup-child " + scenario + " >/dev/null 2>&1";
    const int status = std::system(command.c_str());
    run.status = status != -1 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    run.session = FindPreviousSession(folder, folder / SessionLogName(number + 1));
    run.text = ReadBytes(folder / SessionLogName(number));
    return run;
}

std::vector<std::string> StageLines(const std::string& text) {
    std::vector<std::string> lines;
    for (size_t at = text.find(CFB_STARTUP_PREFIX); at != std::string::npos; at = text.find(CFB_STARTUP_PREFIX, at + 1)) {
        if (at && text[at - 1] != '\n') continue;
        const size_t end = text.find('\n', at);
        std::string line = text.substr(at + std::strlen(CFB_STARTUP_PREFIX), end - at - std::strlen(CFB_STARTUP_PREFIX));
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line.substr(0, line.find(" (")));
    }
    return lines;
}

void TestStartupChildren(const std::string& self) {
    const fs::path folder = Folder("startup");

    ChildRun run = RunChild(self, folder, 1, "before-gpu");
    CHECK(run.status == 1);
    CHECK(run.session && run.session->log.name == SessionLogName(1));
    CHECK(run.session && run.session->diagnostics.termination == Termination::kStartupFailure);
    CHECK(run.session && run.session->diagnostics.last_stage == "guest memory ready");
    CHECK(run.session && run.session->diagnostics.reason == "GPU initialization failed");
    CHECK(Has(run.text, "Startup: game build identified (CUSA14836 1.00 USA)\n"));
    CHECK(!Has(run.text, "Vulkan") && !Has(run.text, "first frame") && !Has(run.text, RUNTIME_LOG_CLEAN_EXIT_LINE));

    run = RunChild(self, folder, 2, "runtime");
    CHECK(run.status == 1);
    CHECK(run.session && run.session->diagnostics.termination == Termination::kStartupFailure);
    CHECK(run.session && run.session->diagnostics.last_stage == "crash handler installed");
    CHECK(!Has(run.text, "runtime started") && !Has(run.text, "boot image loaded"));

    run = RunChild(self, folder, 3, "vulkan");
    CHECK(run.status == 23);
    CHECK(run.session && run.session->diagnostics.termination == Termination::kGpuAssertion);
    CHECK(run.session && run.session->diagnostics.exit_code == 23);
    CHECK(run.session && run.session->diagnostics.last_stage == "Vulkan instance created");
    CHECK(!Has(run.text, "Vulkan device created") && !Has(run.text, "swapchain created"));

    run = RunChild(self, folder, 4, "complete");
    CHECK(run.status == 0);
    CHECK(run.session && run.session->diagnostics.termination == Termination::kCleanExit && !run.session->Crashed());
    CHECK(run.session && run.session->diagnostics.last_stage == "first frame presented");
    const std::vector<std::string> stages = StageLines(run.text);
    CHECK(stages.size() == size_t(CFB_STARTUP_STAGE_COUNT));
    for (size_t i = 0; i < stages.size() && i < size_t(CFB_STARTUP_STAGE_COUNT); ++i) {
        CHECK(stages[i] == cfb_startup_stage_name(int(i)));
    }
    CHECK(Count(run.text, RUNTIME_LOG_CLEAN_EXIT_LINE) == 1);

    run = RunChild(self, folder, 5, "crash");
    CHECK(run.status == 3);
    CHECK(Count(run.text, "Startup: log ready") == 1);
    CHECK(Has(run.text, "Startup stage: guest entry\n"));
    CHECK(run.session && run.session->diagnostics.termination == Termination::kNativeException);
    CHECK(run.session && run.session->diagnostics.last_stage == "guest entry" && run.session->diagnostics.exit_code == 3);

    // Each child's log is the previous session of the next one, and none of them is removed.
    for (unsigned n = 1; n <= 5; ++n) CHECK(fs::exists(folder / SessionLogName(n)));
    CHECK(!fs::exists(folder / SessionLogName(6)));
}

// Every stage is logged after the step it names has succeeded, in the order the loader reaches them.
std::string ReadSource(const char* relative) { return ReadBytes(fs::path(CFB_SOURCE_DIR) / relative); }

size_t Find(const std::string& text, const std::string& part, size_t from = 0) {
    const size_t at = text.find(part, from);
    return at == std::string::npos ? std::string::npos : at;
}

bool After(const std::string& text, const std::string& later, const std::string& earlier) {
    const size_t first = Find(text, earlier), second = Find(text, later);
    return first != std::string::npos && second != std::string::npos && first < second;
}

void TestStagesFollowTheirSteps() {
    const std::string loader = ReadSource("src/loader.c");
    const char* order[] = {"CFB_STARTUP_LOG_READY", "CFB_STARTUP_GAME_FILES", "CFB_STARTUP_PROCESSOR", "CFB_STARTUP_GAME_BUILD",
                           "CFB_STARTUP_CRASH_HANDLER", "CFB_STARTUP_RUNTIME", "CFB_STARTUP_BOOT_IMAGE",
                           "CFB_STARTUP_GUEST_MEMORY", "CFB_STARTUP_GPU_READY", "CFB_STARTUP_IMPORTS", "CFB_STARTUP_MODULES",
                           "CFB_STARTUP_GUEST_ENTRY"};
    size_t last = 0;
    for (const char* stage : order) {
        const size_t at = Find(loader, std::string("cfb_startup_stage(") + stage);
        CHECK(at != std::string::npos && at > last);
        last = at == std::string::npos ? last : at;
    }
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_LOG_READY", "if (log_started) {"));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_GAME_FILES", "if (launched==CFB_LAUNCHER_BLOCKED) exit(1);"));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_PROCESSOR", "fail(message);"));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_GAME_BUILD", "if (known_build) {"));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_CRASH_HANDLER", "SetUnhandledExceptionFilter(unhandled_fault);"));
    CHECK(After(loader, "AddVectoredExceptionHandler(1, vectored_fault);", "cfb_crash_dump_install();"));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_RUNTIME", "runtime_start(strict_imports ? 0 : capabilities);"));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_BOOT_IMAGE", "fail(\"incorrect memory image size\");"));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_GUEST_MEMORY", "fail(\"guest memory unavailable before starting GPU"));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_GPU_READY", "if (cfbgpu_init(&gpu)) fail("));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_IMPORTS", "memcpy(image + relocs[i].target, &value, 8);"));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_MODULES", "if (result) fail(\"module initializer failed\");"));
    CHECK(After(loader, "cfb_startup_stage(CFB_STARTUP_GUEST_ENTRY", "entered_game=1;"));
    // The dump follows the crash handler's own report, and the process still ends with exit code 3.
    const size_t fatal = Find(loader, "static LONG fatal_exception(");
    CHECK(fatal != std::string::npos && Find(loader, "fputs(CRASH_REPORT_RULE,stderr);", fatal) <
                                            Find(loader, "cfb_crash_dump_write(info,fatal_thread);", fatal));
    CHECK(Has(loader, "TerminateProcess(GetCurrentProcess(),3);"));
    // Linux: the same order in the signal handler, which may fault again inside the GPU handler (SA_NODEFER).
    const size_t fatal_signal = Find(loader, "static void fatal_signal(");
    CHECK(fatal_signal != std::string::npos && Find(loader, "say_fault(CRASH_REPORT_RULE);", fatal_signal) <
                                                   Find(loader, "cfb_crash_dump_write_fault(uc,", fatal_signal));
    const size_t posix_setup = Find(loader, "page_size = (size_t)sysconf(_SC_PAGESIZE);");
    CHECK(posix_setup != std::string::npos &&
          Find(loader, "const int dumps = cfb_crash_dump_install();", posix_setup) <
              Find(loader, "sa.sa_flags = SA_SIGINFO|SA_NODEFER;", posix_setup) &&
          Find(loader, "sa.sa_flags = SA_SIGINFO|SA_NODEFER;", posix_setup) <
              Find(loader, "cfb_startup_stage(CFB_STARTUP_CRASH_HANDLER,dumps", posix_setup));
    CHECK(Count(loader, "AddVectoredExceptionHandler(") == 1 && Count(loader, "SetUnhandledExceptionFilter(") == 1);

    const std::string instance = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp");
    CHECK(After(instance, "cfb_startup_stage(CFB_STARTUP_VULKAN_INSTANCE", "\"No physical devices found\""));
    CHECK(After(instance, "cfb_startup_stage(CFB_STARTUP_GPU_SELECTED", "is required, but only"));
    CHECK(After(instance, "cfb_startup_stage(CFB_STARTUP_VULKAN_DEVICE", "RegisterDeviceLostReporter(this, identity);"));
    CHECK(After(instance, "RegisterDeviceLostReporter(this, identity);", "    CreateDevice();"));
    const std::string swapchain = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_swapchain.cpp");
    CHECK(After(swapchain, "cfb_startup_stage(CFB_STARTUP_SWAPCHAIN", "\"The window surface has no area at start-up\""));
    const std::string presenter = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    CHECK(After(presenter, "cfb_startup_stage(CFB_STARTUP_RENDERER", "texture_cache{rasterizer->GetTextureCache()} {"));
    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(Has(driver, "if (g_cfb_presented_frames.fetch_add(1, std::memory_order_relaxed) == 0) {\n"
                      "        cfb_startup_stage(CFB_STARTUP_FIRST_FRAME, nullptr);"));

    // Crash reporting reads the log: it makes no Vulkan call, does not reach the GPU library and adds no crash handler.
    for (const char* file : {"src/crash_dump.c", "launcher/crash_session.cpp", "launcher/session_diagnostics.cpp",
                             "launcher/crash_session.h", "launcher/session_diagnostics.h", "src/startup_stage.c"}) {
        const std::string source = ReadSource(file);
        CHECK(!source.empty());
        for (const char* call : {"vk::", "vkGet", "vkQueueSubmit(", "vkDeviceWaitIdle(", "getFaultInfoEXT", "getMemoryProperties",
                                 "cfbgpu_", "Vulkan::", "DeviceLost::", "SetUnhandledExceptionFilter", "AddVectoredExceptionHandler",
                                 "signal(", "DEBUG_SAULO"}) {
            CHECK(!Has(source, call));
        }
        // Only the crash handler deletes a file, and only the dump it failed to write.
        CHECK((!Has(source, "remove(") && !Has(source, "DeleteFile")) || std::string(file) == "src/crash_dump.c");
    }
}

#ifndef _WIN32
uint16_t Get16(const std::string& bytes, size_t at) {
    return at + 2 <= bytes.size() ? uint16_t(uint8_t(bytes[at]) | uint8_t(bytes[at + 1]) << 8) : 0;
}

uint32_t Get32(const std::string& bytes, size_t at) { return Get16(bytes, at) | uint32_t(Get16(bytes, at + 2)) << 16; }

uint64_t Get64(const std::string& bytes, size_t at) { return Get32(bytes, at) | uint64_t(Get32(bytes, at + 4)) << 32; }

// The Linux writer on this thread's own context: the launcher's checks accept it, and each stream says what it should.
void TestLinuxDumpWriter() {
    const fs::path folder = Folder("linux-dump");
    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const std::string log_name = SessionLogName(70);
    const SessionLog log = LogAt(WriteLog(folder, 70, CrashLogText(ProcessId(), "guest entry"), now));
    const fs::path dump = folder / "catherine_full_body_070.dmp";
    ucontext_t context{};
    int target = 0;
    // Before install there is no buffer: nothing is written.
    CHECK(!cfb_crash_dump_write_file(dump.c_str(), &context, SIGSEGV, SEGV_MAPERR, &target, 77, log_name.c_str()) &&
          !fs::exists(dump));
    CHECK(cfb_crash_dump_install() && cfb_crash_dump_install());
    CHECK(getcontext(&context) == 0);
    CHECK(cfb_crash_dump_write_file(dump.c_str(), &context, SIGSEGV, SEGV_MAPERR, &target, 77, log_name.c_str()));
    // Never over an existing dump.
    CHECK(!cfb_crash_dump_write_file(dump.c_str(), &context, SIGSEGV, SEGV_MAPERR, &target, 77, log_name.c_str()));
    CHECK(CheckCrashDump(log, ProcessId(), dump) == DumpProblem::kNone);
    CHECK(CheckCrashDump(log, ProcessId() + 1, dump) != DumpProblem::kNone);

    const std::string bytes = ReadBytes(dump);
    CHECK(bytes.size() > 4096 && bytes.size() <= kMostDumpBytes && bytes.compare(0, 4, "MDMP") == 0 &&
          Get32(bytes, 4) == 0xA793);
    const int64_t stamp = Get32(bytes, 20);
    CHECK(stamp >= now - 5 && stamp <= now + 60);
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> streams;
    for (uint32_t i = 0, count = Get32(bytes, 8), directory = Get32(bytes, 12); i < count; ++i) {
        const size_t entry = directory + size_t(i) * 12;
        const uint32_t size = Get32(bytes, entry + 4), rva = Get32(bytes, entry + 8);
        CHECK(size_t(rva) + size <= bytes.size());
        streams[Get32(bytes, entry)] = {size, rva};
    }
    for (const uint32_t type : {3u, 4u, 5u, 6u, 7u, 10u, 0x47670009u}) CHECK(streams.count(type) == 1);
    if (streams.size() != 7) return;

    const uint32_t exception = streams[6].second;
    CHECK(Get32(bytes, exception) == 77 && Get32(bytes, exception + 8) == uint32_t(SIGSEGV) &&
          Get32(bytes, exception + 12) == uint32_t(SEGV_MAPERR) && Get64(bytes, exception + 24) == uint64_t(uintptr_t(&target)));
    const uint32_t context_rva = Get32(bytes, exception + 164);
    CHECK(Get32(bytes, exception + 160) == 1232 && Get32(bytes, context_rva + 0x30) == 0x10000F &&
          Get64(bytes, context_rva + 0xF8) == uint64_t(context.uc_mcontext.gregs[REG_RIP]) &&
          Get64(bytes, context_rva + 0x98) == uint64_t(context.uc_mcontext.gregs[REG_RSP]));

    const uint32_t threads = streams[3].second;
    const uint64_t stack_start = Get64(bytes, threads + 4 + 24);
    const uint32_t stack_size = Get32(bytes, threads + 4 + 32), stack_rva = Get32(bytes, threads + 4 + 36);
    const uint64_t rsp = uint64_t(context.uc_mcontext.gregs[REG_RSP]);
    CHECK(Get32(bytes, threads) == 1 && stack_size >= 128 && stack_start <= rsp && rsp < stack_start + stack_size);
    // The stack bytes are this thread's: `target` lives in this frame.
    const uint64_t target_at = uint64_t(uintptr_t(&target));
    if (target_at >= stack_start && target_at + 4 <= stack_start + stack_size) {
        CHECK(int(Get32(bytes, stack_rva + size_t(target_at - stack_start))) == target);
    }

    const uint32_t system = streams[7].second;
    CHECK(Get16(bytes, system) == 9 && Get32(bytes, system + 20) == 0x8201 && bytes[system + 6] != 0);
    CHECK(Get32(bytes, streams[4].second) > 0);

    char comment[512];
    CHECK(cfb_crash_dump_comment(comment, sizeof(comment), ProcessId(), SIGSEGV, 77, log_name.c_str()));
    CHECK(bytes.compare(streams[10].second, streams[10].first, std::string(comment) + '\0') == 0);
    const std::string maps = bytes.substr(streams[0x47670009u].second, streams[0x47670009u].first);
    CHECK(Has(maps, "[stack]") && maps.back() == '\n');
}
#endif

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--startup-child") {
        // A child whose product code hangs ends here, so no run leaves it behind.
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::seconds(60));
            std::_Exit(124);
        }).detach();
        return RunStartupChild(argv[2]);
    }
    const std::string self = fs::absolute(argc > 0 ? argv[0] : "cfb-crash-tests").string();
    if (!MakeRoot()) {
        std::printf("crash tests: could not make an isolated temporary folder\n");
        return 1;
    }
    TestDumpNames();
    TestDumpValidation();
    TestPreviousSessionAssociation();
    TestClassification();
    TestLauncherDetection();
    TestAttachment();
    TestLogNumbering();
    TestStageNames();
    TestStartupChildren(self);
    TestStagesFollowTheirSteps();
#ifndef _WIN32
    TestLinuxDumpWriter();
#endif
    RemoveRoot();
    CHECK(!fs::exists(g_root));
    std::printf("crash tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
