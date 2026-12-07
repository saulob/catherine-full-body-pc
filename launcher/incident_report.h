// The Bug Report page's work without a window: the logs it offers, the report it builds and the sending of it.
//
// A report is built once into a ReportPackage, which holds the filtered text itself. The preview and the request both
// read that package, so what the player approved is exactly what goes out, whatever happens to the log file after.
#pragma once

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "crash_session.h"
#include "report_history.h"
#include "report_json.h"
#include "report_scrubber.h"

namespace trg {
class Task;
}

namespace cfb {

inline constexpr size_t kMostReportLogs = 8;
inline constexpr size_t kFewestDescriptionCharacters = 10;
inline constexpr size_t kMostDescriptionCharacters = 500;
// server/online/src/reports/incidents.js INCIDENT.logBytes.
inline constexpr size_t kMostReportLogBytes = 1024 * 1024;
// server/online/src/reports/incidents.js INCIDENT.requestBytes: the JSON escapes of the log at most double it.
inline constexpr size_t kMostReportRequestBytes = 2 * kMostReportLogBytes + 64 * 1024;
// The start of a log (versions, system and game identity) kept when the rest does not fit.
inline constexpr size_t kReportLogHeadBytes = 8 * 1024;
inline constexpr int kDumpUploadAttempts = 3;
inline constexpr int kReportProtocol = 1;
inline constexpr char kReportService[] = "cfb-online";

enum class LogRole { kNone, kCurrentSession, kLastGameplay, kGameplay, kLauncherOnly };

struct ReportLog {
    PreviousSession session; // the log, how it ended and the crash dump that belongs to it
    std::time_t written = 0;
    bool running = false;
    bool started_game = false;
    bool diagnostics = false;         // holds an unsupported-build diagnostics block
    bool partial_diagnostics = false; // ... from package metadata only
    LogRole role = LogRole::kNone;

    const std::string& name() const { return session.log.name; }
    const std::filesystem::path& path() const { return session.log.path; }
    bool Crashed() const { return session.Crashed(); }
    // Only a dump that passed every check of crash_session.h for this log.
    bool CanAttachDump() const { return session.CanAttachDump(); }
};

// The numbered session logs in `folder`: `running_log` first, then by number, newest first. A launcher session that
// closed without starting the game, crashing or diagnosing a build is left out. Only reads.
std::vector<ReportLog> FindReportLogs(const std::filesystem::path& folder, const std::filesystem::path& running_log,
                                      size_t most = kMostReportLogs);
// The log a report is most likely about: the newest that started the game or crashed, else the newest other one.
size_t DefaultReportLog(const std::vector<ReportLog>& logs);
// The newest log with unsupported-build diagnostics.
std::optional<size_t> DiagnosticsLog(const std::vector<ReportLog>& logs);
// Lote 11: a valid matching dump is attached unless the player unticks it.
bool DefaultAttachCrashReport(const ReportLog& log);

const char* LogRoleText(LogRole role);
// "Nov 5, 2026 03:51", or "05/11/2026 03:51" in Portuguese (Brazil), local time, 24 hours.
std::string LogDateText(std::time_t written, bool portuguese);
// In the language the launcher shows.
std::string LogDateText(std::time_t written);

size_t CountCharacters(std::string_view text);
// The bytes of `text` that hold its first `most` UTF-8 characters.
size_t BytesOfCharacters(std::string_view text, size_t most);

enum class DraftProblem { kNone, kDescriptionTooShort, kNoLog };
// Spaces around the description do not count toward its length.
DraftProblem CheckDraft(std::string_view description, bool has_log);

// The fields of this launcher, the installed game and this PC that go with every report.
struct ReportFacts {
    std::string launcher_version;
    std::string game_build;
    std::string game_version;
    std::string title_id;
    std::string operating_system;
};

// "Windows 11 (build 26200)".
std::string OperatingSystemText();

struct ReportField {
    std::string_view key;   // the request's member
    std::string_view label; // what the preview calls it
    std::string value;
};

struct ReportPackage {
    std::vector<ReportField> fields;
    // Names this one report; sent again only with these same fields, so a lost answer never makes a second report.
    std::string request_id;
    bool attachment_requested = false;
    // Hashed when the package was built and read back from the file, rechecked, when it is sent.
    std::optional<CrashAttachment> attachment;
    DumpProblem attachment_problem = DumpProblem::kNone;
    // The game's last "Online session:" line as the service's whitelisted `online` object; empty when it played offline.
    std::optional<Json> online;

    const std::string& Value(std::string_view key) const;
};

// The last "Online session:" line of a game log, reduced to the fields and values the report service accepts.
std::optional<Json> OnlineDiagnostics(std::string_view log_text);

// The whole of `scrubbed` when it fits in `budget` bytes; else its start, an unsupported-build diagnostics block whole
// (or its beginning, summary and end when even that is too long) and its end, on whole lines, with a line saying how
// many lines were left out wherever some were. `clipped` says whether anything was left out.
// A log with puzzle capture sections keeps, within four fifths of `budget`: the capture start record, each section's
// delimiters and summary lines, the TIMING VALIDATION block, a crash note and the encoded whole capture; a first line
// names what did not fit.
std::string FitReportLog(std::string_view scrubbed, size_t budget, bool& clipped);

struct ReportPuzzle {
    std::string text;    // the log, with any encoded capture that may not be sent replaced by a "none" payload line
    std::string capture; // how complete the log's puzzle capture is, and what was left out
};
// Decodes and checks every encoded capture of `raw`, the log `scrubbed` was filtered from: one that is damaged, or whose
// text or replay fixture holds a private fact, is left out (the filter cannot see inside the encoding); the others are
// sent exactly as `raw` holds them.
ReportPuzzle CheckPuzzleCapture(std::string_view raw, std::string_view scrubbed, const PrivateFacts& facts);
// The first line of a report's log: the session, its role, build, frame rate settings and puzzle capture.
std::string ReportSessionLine(const ReportLog& log, std::string_view scrubbed, std::string_view capture);

// Reads and filters the log, bounds it and prepares the attachment the player asked for. nullopt (and why) when the log
// cannot be read or holds nothing.
std::optional<ReportPackage> BuildReportPackage(std::string_view description, const ReportLog& log, const ReportFacts& facts,
                                                const PrivateFacts& private_facts, bool attach_crash_dump,
                                                std::string* failure = nullptr);

struct ReadAnswer;

// The exact text of the request's fields, then the attachment by name and size only.
std::string ReportPreviewText(const ReportPackage& package);
// What the service holds of a sent report, in the same form.
std::string SentReportText(const ReadAnswer& answer);
Json ReportRequestBody(const ReportPackage& package);
// What My reports keeps of a sent report.
TrackedReport TrackedReportOf(const ReportPackage& package, const std::string& ticket, const std::string& receipt,
                              int64_t submitted_at);

// "https://host[:port]" with nothing after it; plain http to 127.0.0.1 only when `allow_loopback_http` (tests).
bool ValidReportEndpoint(std::string_view endpoint, bool allow_loopback_http = false);
// The online service this build was configured with (CFB_ONLINE_SERVICE_URL), or empty: then nothing is ever sent.
std::string ConfiguredReportEndpoint();

enum class SendOutcome {
    kSent,
    kRecentLimit,
    kDailyLimit,
    kRateLimited,
    kUnreachable,
    kTimeout,
    kRefused,
    kServiceError,
    kServiceUnavailable, // a 5xx answer
    kServiceNotFound,    // 404: nothing answers at this address, as when the service is not deployed
    kUnauthorized,       // 401 or 403
    kUnsupportedProtocol,
    kNotConfigured,
    kCancelled,
    kBusy,
    // The service deleted the report this request made: it is never made again.
    kDeleted,
};

// kFailed: the report was accepted, its dump did not arrive; it can be sent again for the same report. kUnavailable:
// the dump is gone, changed or refused and cannot be sent.
enum class CrashUpload { kNotRequested, kUploaded, kFailed, kUnavailable };

struct SendResult {
    SendOutcome outcome = SendOutcome::kServiceError;
    std::string ticket;
    // Proves ownership of this one report. Never logged.
    std::string receipt;
    int64_t submitted_at = 0;
    bool repeated = false; // the service answered a repeat of a request it had already taken
    CrashUpload crash = CrashUpload::kNotRequested;
    std::string code;
};

const char* SendOutcomeTitle(SendOutcome outcome);
const char* SendOutcomeAdvice(SendOutcome outcome);

// What one HTTP request returned. `delivered` is false only when the request certainly did not reach the service.
struct HttpAnswer {
    std::string error; // empty on a 200 answer
    std::string body;
    int status = 0;
    bool timed_out = false;
    bool cancelled = false;
    bool delivered = true;
};

// url, body, content type (empty for a GET without a body), transport retries for a request that is safe to repeat,
// cancellation.
using ReportPost = std::function<HttpAnswer(const std::string&, const std::string&, const std::string&, int, trg::Task*)>;

// The production transport: TRG's HttpPost and HttpGet (Lote 8 limits, timeouts, TLS checks and log lines), only to
// `endpoint`'s origin, never following a redirect.
ReportPost HttpReportPost(const std::string& endpoint);

enum class FeedbackOutcome { kSaved, kStale, kUnreachable, kFailed };

struct FeedbackAnswer {
    FeedbackOutcome outcome = FeedbackOutcome::kFailed;
    std::string code;
    std::string accepted; // the answer the service holds for the request, when it said
    int64_t answered_at = 0;
};

enum class ReadOutcome { kRead, kNotFound, kFailed };
struct ReadAnswer {
    ReadOutcome outcome = ReadOutcome::kFailed;
    ReportPackage package;
    std::string dump_file;
    uint64_t dump_bytes = 0;
};

// The launcher side of server/online: every private operation proves ownership with the report's receipt only, and
// goes only to a configured origin whose service identity was confirmed first. Copies share that confirmation. Every
// call blocks: run it on a trg::Task, which also cancels it.
class ReportClient {
public:
    // An endpoint ValidReportEndpoint refuses leaves the client unconfigured: it then never sends anything.
    ReportClient(std::string endpoint, ReportPost post, bool allow_loopback_http = false);
    bool configured() const { return !endpoint_.empty(); }
    bool verified() const;

    // Sends the package; on a lost answer, sends the same request once more, which the service answers with the report
    // it already took.
    SendResult File(const ReportPackage& package, trg::Task* task) const;
    // The same for a request already built and approved, sent byte for byte.
    SendResult FileBody(const std::string& body, trg::Task* task) const;
    // Uploads an accepted report's dump from where the service's copy ends, at most kDumpUploadAttempts times.
    CrashUpload UploadDump(const std::string& ticket, const std::string& receipt, const CrashAttachment& dump, trg::Task* task) const;
    // nullopt when the service could not answer. An answer leaves out each report whose receipt it does not know.
    std::optional<std::vector<ReportStatus>> Statuses(const std::vector<TrackedReport>& reports, trg::Task* task) const;
    ReadAnswer Read(const TrackedReport& report, trg::Task* task) const;
    FeedbackAnswer Feedback(const TrackedReport& report, std::string_view result, const ReportFacts& facts, trg::Task* task) const;

    struct Reply {
        std::string code; // the service's answer code, or the transport's: unreachable, timeout, cancelled, ...
        Json body;
    };
    Reply Call(const Json& request, int retries, trg::Task* task) const;

    // "ok" once the configured origin answered as this service and protocol; else why not.
    std::string Verify(trg::Task* task) const;
    // The verified service accepts a report's online diagnostics (its /v1/service lists "online").
    bool takes_online() const;

private:
    struct Identity {
        std::mutex mutex;
        std::string origin;
        bool online = false;
    };
    Reply Chunk(const std::string& ticket, const std::string& receipt, uint64_t offset, const std::string& data, trg::Task* task) const;
    void Forget() const;

    std::string endpoint_;
    ReportPost post_;
    std::shared_ptr<Identity> identity_;
};

SendOutcome SendOutcomeOf(const std::string& code);
FeedbackOutcome FeedbackOutcomeOf(const std::string& code);
std::vector<ReportStatus> ReadReportStatuses(const Json& answer);
// The dump frame of server/online/src/reports/incidents.js DUMP_FRAME.
std::string DumpFrame(const std::string& ticket, const std::string& receipt, uint64_t offset, std::string_view data);

// The attachment of a report sent earlier, found again beside its log and checked as when it was sent: the same name,
// size and SHA-256. nullopt when it is gone or changed.
std::optional<CrashAttachment> ResumeAttachment(const std::filesystem::path& logs_dir, const TrackedReport& report);

// A fresh random request id (128 bits, hex).
std::string NewRequestId();

} // namespace cfb
