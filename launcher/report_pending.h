// Reports the player approved whose acceptance is not yet in My reports. Each is written before anything is sent, so a
// launcher that closes, crashes or loses the answer can ask again with the same request id and get the same report back
// instead of a second one. Only the approved, filtered request is kept: never the original log.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "incident_report.h"
#include "report_history.h"

namespace cfb {

inline constexpr char kPendingReportsFile[] = "bug_report_pending.json";
inline constexpr char kSubmissionLockFile[] = "bug_report_pending.lock";
// The service answers a repeated request id for 24 hours; the margin covers a clock that differs from the service's.
inline constexpr int64_t kRecoveryWindowMs = 23ll * 3600 * 1000;

struct PendingSubmission {
    std::string request_id;
    int64_t created_at = 0;
    std::string body; // the exact request the player approved
    std::string log_file;
    std::string description;
    std::string dump_file;
    uint64_t dump_bytes = 0;
    std::string dump_sha256;
    // Set once the service accepted it, until My reports could be saved with it.
    std::string ticket;
    std::string receipt;
    int64_t submitted_at = 0;

    bool accepted() const { return !ticket.empty(); }
};

PendingSubmission PendingOf(const ReportPackage& package, int64_t now_ms);
// Sending it again after this would make a second report: the service has forgotten its request id.
bool RecoveryExpired(const PendingSubmission& pending, int64_t now_ms);
// The same approved request under a new request id, for when the player chooses to send it as a new report.
PendingSubmission Renewed(const PendingSubmission& pending, int64_t now_ms);
TrackedReport TrackedReportOf(const PendingSubmission& pending, const std::string& ticket, const std::string& receipt,
                              int64_t submitted_at);
int64_t NowMs();

class PendingSubmissions {
public:
    explicit PendingSubmissions(std::filesystem::path file) : file_(std::move(file)) {}

    // As ReportHistory: a damaged file is set aside, never overwritten; when it cannot be, nothing is saved over it.
    void Load();
    bool Save() const;

    const std::vector<PendingSubmission>& entries() const { return entries_; }
    const PendingSubmission* Find(std::string_view request_id) const;
    bool read_only() const { return read_only_; }

    bool Add(PendingSubmission pending);
    bool Accept(std::string_view request_id, const std::string& ticket, const std::string& receipt, int64_t submitted_at);
    bool Remove(std::string_view request_id);

private:
    std::filesystem::path file_;
    std::vector<PendingSubmission> entries_;
    bool read_only_ = false;
};

// Held while pending submissions are sent, in any process: one launcher sends a given request at a time.
class SubmissionLock {
public:
    explicit SubmissionLock(const std::filesystem::path& user_dir);
    ~SubmissionLock();
    SubmissionLock(const SubmissionLock&) = delete;
    SubmissionLock& operator=(const SubmissionLock&) = delete;
    bool held() const { return handle_ != nullptr; }

private:
    void* handle_ = nullptr;
#ifndef _WIN32
    std::filesystem::path path_;
#endif
};

} // namespace cfb
