// The previous session of this launcher, how it ended and the crash dump that belongs to it. Only reads: no log or dump
// is moved, changed or removed, and nothing is sent anywhere.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "session_diagnostics.h"

namespace cfb {

// The largest crash dump Alienation's crash handler (the same dump type) wrote in 79 sessions was 2.9 MB.
inline constexpr uintmax_t kMostDumpBytes = 8 * 1024 * 1024;
inline constexpr uintmax_t kFewestDumpBytes = 32;
inline constexpr size_t kDumpChunkBytes = 64 * 1024;
// The crash handler writes the dump, then the last lines of its log: the two end within this of each other.
inline constexpr int kDumpPairingSeconds = 120;
inline constexpr size_t kSessionHeadBytes = 128 * 1024;
inline constexpr size_t kSessionTailBytes = 256 * 1024;

// kNone: the dump belongs to the log and can be attached. kMissing, kNotThisLog, kStale and kOtherExecution: no dump of
// this execution. kIncomplete: streams past the end of the file, as when it is cut short or still being written.
// kChanged: no longer the file that was checked.
enum class DumpProblem {
    kNone,
    kMissing,
    kNotThisLog,
    kNotAFile,
    kUnreadable,
    kEmpty,
    kTooLarge,
    kNotADump,
    kIncomplete,
    kStale,
    kOtherExecution,
    kChanged,
};

const char* DumpProblemText(DumpProblem problem);

struct SessionLog {
    std::filesystem::path path;
    std::string name;
    std::filesystem::file_time_type written{};
    uintmax_t bytes = 0;
    bool readable = false;
};

struct CrashDump {
    std::filesystem::path path;
    std::string name;
    uintmax_t bytes = 0;
    std::filesystem::file_time_type written{};
};

// catherine_full_body_NNN.log, 3 to 10 digits; nothing else.
bool IsSessionLogName(std::string_view name);
std::optional<unsigned> SessionLogNumber(std::string_view name);
std::string SessionLogName(unsigned number);

// "catherine_full_body_003.dmp", then the crash handler's _2 to _19 names; empty for any other log name.
std::vector<std::string> DumpNamesOf(std::string_view log_name);

// Whether `dump` belongs to `log`, written by the process `process_id`: one of the log's own dump names, beside it, a
// regular file written within kDumpPairingSeconds of the log, of a size and layout a whole minidump has, whose comment
// names that process and that log. A dump of another run, a path with folders in it and a link are never accepted.
DumpProblem CheckCrashDump(const SessionLog& log, std::optional<uint64_t> process_id, const std::filesystem::path& dump);

// kNone while the checked dump is still the same whole file; run again just before its bytes are read.
DumpProblem RecheckCrashDump(const CrashDump& dump);

struct PreviousSession {
    SessionLog log;
    SessionDiagnostics diagnostics;
    std::optional<CrashDump> dump;
    DumpProblem dump_problem = DumpProblem::kMissing;

    bool Crashed() const { return IsCrash(diagnostics.termination); }
    bool CanAttachDump() const { return dump.has_value() && dump_problem == DumpProblem::kNone; }
};

// The first and last bytes of a log, whole when it is small: what classification reads. nullopt when it cannot be read.
std::optional<std::string> ReadSessionText(const std::filesystem::path& log);

PreviousSession ReadPreviousSession(const SessionLog& log);

// The session before `running_log`: the log numbered one less in `folder`, or the newest numbered log when the running
// log has no number. nullopt when there is none: a clean session whose log was discarded leaves none.
std::optional<PreviousSession> FindPreviousSession(const std::filesystem::path& folder, const std::filesystem::path& running_log);

// "Crash detected: Vulkan device lost", then one line per fact the player can read; empty without a crash.
std::vector<std::string> CrashNoticeLines(const PreviousSession& session);
// "catherine_full_body_012.dmp (1.2 MB)".
std::string DumpLabel(const CrashDump& dump);
std::string SizeText(uintmax_t bytes);

// A minidump the player chose to attach, checked again and hashed when it was prepared.
struct CrashAttachment {
    std::filesystem::path path;
    std::string name;
    uintmax_t bytes = 0;
    std::filesystem::file_time_type written{};
    std::string sha256;
    size_t chunks = 0;
};

// The crash part of a bug report. A minidump goes along only with the player's explicit `attach_minidump`, which is off
// unless they turn it on; a report is complete without one.
struct CrashReportDraft {
    std::string log_name;
    std::vector<std::pair<std::string, std::string>> facts;
    bool attachment_requested = false;
    std::optional<CrashAttachment> attachment;
    DumpProblem attachment_problem = DumpProblem::kMissing;
};

CrashReportDraft PrepareCrashReport(const PreviousSession& session, bool attach_minidump);

// Chunk `index` of the attachment, read from the file again; nullopt past the end or when the file changed since.
std::optional<std::string> ReadDumpChunk(const CrashAttachment& attachment, size_t index);

} // namespace cfb
