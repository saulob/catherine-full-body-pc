// My reports: the reports this PC sent, kept in the user folder. This file is the only link between a player and their
// reports; the report service holds no list of them. Each entry's receipt proves ownership of that one report.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cfb {

// statusBatch in server/online/src/reports/incidents.js.
inline constexpr size_t kMostTrackedReports = 50;
inline constexpr char kReportHistoryFile[] = "bug_reports.json";

inline constexpr char kAwaitingPlayerTest[] = "awaiting_player_test";
inline constexpr char kTestFixed[] = "fixed";
inline constexpr char kTestNotFixed[] = "not_fixed";

// The crash dump announced with a report: kPending until it was stored, kFailed when the upload can be tried again,
// kUnavailable when the file is gone or changed.
enum class CrashUploadState { kNone, kPending, kUploaded, kFailed, kUnavailable };

struct ReportStatus {
    std::string ticket;
    std::string status;
    int64_t updated_at = 0;
    std::string fixed_version;
    std::string player_message;
    // Empty when there is no answer to the open test request yet.
    std::string test_feedback;
    int64_t test_feedback_at = 0;
};

struct TrackedReport {
    std::string ticket;
    std::string receipt;
    int64_t submitted_at = 0;
    std::string description;
    std::string log_file;
    std::string launcher_version;
    std::string game_build;
    std::string title_id;
    std::string operating_system;
    std::string status = "new";
    int64_t status_updated_at = 0;
    std::string fixed_version;
    std::string player_message;
    // The status time the message appeared or changed at, and the one the player last saw.
    int64_t message_revision = 0;
    int64_t message_seen_revision = 0;
    // The answer belongs to the request whose status time is test_feedback_revision.
    std::string test_feedback;
    int64_t test_feedback_revision = 0;
    int64_t test_feedback_at = 0;
    std::string test_launcher_version;
    std::string test_game_build;
    bool unseen = false;
    // The service answered a check without this report: it was deleted there. Its last known state stays.
    bool unavailable = false;
    CrashUploadState crash = CrashUploadState::kNone;
    std::string crash_file;
    uint64_t crash_bytes = 0;
    std::string crash_sha256;

    bool MessageUnseen() const { return !player_message.empty() && message_revision > message_seen_revision; }
};

// The files that hold receipts: read whole, or nullopt; written to a new file that only this user can open and moved
// into place, so a failed or interrupted write leaves the previous file as it was.
inline constexpr size_t kMostPrivateFileBytes = 4 * 1024 * 1024;
bool Occupied(const std::filesystem::path& path);
// Empty, and so treated as damaged, above most_bytes.
std::optional<std::string> ReadPrivateFile(const std::filesystem::path& file, size_t most_bytes = kMostPrivateFileBytes);
bool WritePrivateFile(const std::filesystem::path& file, const std::string& text);
// Moves a damaged file to the first unused .damaged name; false when there is none, and the file stays.
bool SetAsideDamaged(const std::filesystem::path& file);

enum class PlayerTest { kNone, kAwaitingAnswer, kConfirmedFixed, kStillHappening };
// An answer counts only for the request it was given to: a newer request (a later status time) is open again.
PlayerTest PlayerTestOf(const TrackedReport& report);

// nullptr for a status this launcher does not know.
const char* ReportStatusText(std::string_view status);
// "Investigating", or "Fixed in version 0.2.0".
std::string ReportStatusLine(const TrackedReport& report);
// The start of the description on one line.
std::string ReportPreview(std::string_view description);
const char* CrashUploadStateKey(CrashUploadState state);

class ReportHistory {
public:
    explicit ReportHistory(std::filesystem::path file) : file_(std::move(file)) {}

    // A damaged file is set aside under a name not yet used, never overwritten, and the history starts empty. When it
    // cannot be set aside, the history stays empty and is not saved over it.
    void Load();
    // Written to a new file that only this user can open and moved into place, so an interrupted or failed save
    // leaves the previous history as it was.
    bool Save() const;

    const std::filesystem::path& file() const { return file_; }
    const std::vector<TrackedReport>& reports() const { return reports_; }
    const TrackedReport* Find(std::string_view ticket) const;
    bool read_only() const { return read_only_; }
    bool HasUnseen() const;
    bool HasUnseenMessage() const;
    // The report to show first: one with an unseen developer message before one with only a status change, the most
    // recently updated first. Empty when nothing is unseen.
    std::string NextUnseen() const;
    std::vector<std::string> Receipts() const;

    // The history changes in memory even when saving fails; false says it was not saved.
    bool Add(TrackedReport report);
    // Newer facts for the reports held here; a difference marks the report unseen, and a new or changed developer
    // message gets the status time as its revision. A report in `asked` that the answer leaves out is marked
    // unavailable. False when nothing changed.
    bool Apply(const std::vector<ReportStatus>& statuses, const std::vector<std::string>& asked = {});
    // Only this report's current reply and status change; the others keep theirs.
    bool MarkSeen(std::string_view ticket);
    // False when the report is no longer at that open request.
    bool RecordTestFeedback(std::string_view ticket, int64_t revision, std::string_view result, int64_t answered_at,
                            std::string_view launcher_version, std::string_view game_build);
    bool SetCrashState(std::string_view ticket, CrashUploadState state);
    // This PC's entry only; the report stays with the service.
    bool Remove(std::string_view ticket);

private:
    TrackedReport* FindMutable(std::string_view ticket);

    std::filesystem::path file_;
    std::vector<TrackedReport> reports_;
    bool read_only_ = false;
};

} // namespace cfb
