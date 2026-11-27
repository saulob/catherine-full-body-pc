// The launcher's Bug Report page: describe the problem, choose one session log, optionally preview exactly what goes
// out, send it, then follow it in My reports. Every slow step runs on a trg::Task the page owns; the page only draws and collects.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "incident_report.h"
#include "report_history.h"
#include "report_pending.h"
#include "trg/launcher.h"
#include "trg/platform.h"

namespace cfb {

class BugReportPage {
public:
    struct Places {
        std::filesystem::path logs_dir;
        std::filesystem::path running_log;
        std::filesystem::path user_dir;
        std::vector<std::filesystem::path> install_folders;
    };

    BugReportPage(Places places, ReportClient client, std::function<ReportFacts()> facts, std::function<void()> open_logs);
    ~BugReportPage();
    BugReportPage(const BugReportPage&) = delete;
    BugReportPage& operator=(const BugReportPage&) = delete;

    // Every frame, whichever page is open: finished work is collected here, on the UI thread.
    void Poll(double now);
    void Draw(trg::Ui& ui);
    // A status check of My reports unless one is running or nothing is tracked; returns at once.
    void Refresh(bool asked_by_player = false);
    // For the sidebar: a report has a new reply or an update the player has not opened.
    bool HasNotification() const;
    // Opens the form on the newest log with unsupported-build diagnostics, or on `log_name`, once the logs are listed.
    void SelectDiagnosticsLog();
    void SelectLog(std::string log_name);
    // Cancels and joins every task; nothing they finish afterwards is read.
    void Shutdown();
    bool busy() const;

private:
    friend struct BugReportPageProbe;
    enum class Stage { kIdle, kLoading, kSending, kSent, kFailed, kCancelled };

    struct Scan {
        std::vector<ReportLog> logs;
    };
    struct Preview {
        uint64_t generation = 0;
        std::optional<ReportPackage> package;
        std::string failure;
    };
    struct Delivery {
        PendingSubmission pending;
        SendResult result;
    };
    struct Recovery {
        std::vector<PendingSubmission> pending;
        std::vector<SendResult> results;
        bool busy = false;
    };
    struct Upload {
        std::string ticket;
        CrashUpload outcome = CrashUpload::kFailed;
    };
    struct StatusCheck {
        std::vector<std::string> asked;
        std::optional<std::vector<ReportStatus>> statuses;
    };
    struct SentRead {
        std::string ticket;
        ReadAnswer answer;
    };
    struct FeedbackSend {
        std::string ticket;
        int64_t revision = 0;
        std::string result;
        ReportFacts facts;
        FeedbackAnswer answer;
    };

    void StartScan();
    void CollectScan();
    void ApplySelection();
    void Invalidate();
    void StartPreview();
    void TogglePreview();
    bool PreparingCurrentDraft() const;
    void CollectPreview();
    void StartSend();
    void CollectSend();
    void Adopt(const PendingSubmission& pending, const SendResult& result);
    void RetryHistorySave();
    void StartRecovery();
    void CollectRecovery();
    void ResumeUploads();
    void Forget(const PendingSubmission& pending);
    void StartUpload(const std::string& ticket);
    void CollectUpload();
    void CollectStatus();
    void ReadSent(const TrackedReport& report);
    void CollectRead();
    void SendFeedback(const TrackedReport& report, const char* result);
    void CollectFeedback();
    void SaveHistory();
    void OpenReport(const std::string& ticket);
    void StartNewReport();
    PrivateFacts Private() const;

    void DrawLoading(trg::Ui& ui);
    void DrawNotice(trg::Ui& ui);
    void DrawDescription(trg::Ui& ui, bool locked);
    void DrawLogs(trg::Ui& ui, bool locked);
    void DrawAttachment(trg::Ui& ui, bool locked);
    void DrawPreview(trg::Ui& ui, bool locked);
    void DrawSend(trg::Ui& ui);
    void DrawResult(trg::Ui& ui);
    void DrawPending(trg::Ui& ui);
    void DrawMyReports(trg::Ui& ui);
    void DrawReport(trg::Ui& ui, const TrackedReport& report, std::string& toggled, std::string& removed);
    void DrawPlayerTest(trg::Ui& ui, const TrackedReport& report);
    void DrawCrashUpload(trg::Ui& ui, const TrackedReport& report);
    bool ConfirmRemoval(trg::Ui& ui);

    Places places_;
    ReportClient client_;
    std::function<ReportFacts()> facts_;
    std::function<void()> open_logs_;
    ReportHistory history_;
    PendingSubmissions pending_;

    trg::Task scan_task_;
    std::shared_ptr<Scan> scan_;
    std::vector<ReportLog> logs_;
    bool logs_listed_ = false;
    double scan_started_ = 0.0;
    std::optional<std::string> wanted_log_;
    bool want_diagnostics_ = false;
    bool preview_wanted_ = false;
    std::string selected_name_;
    size_t selected_ = 0;
    bool attach_ = false;

    char description_[kMostDescriptionCharacters * 4 + 1] = {};
    DraftProblem problem_ = DraftProblem::kNone;
    uint64_t generation_ = 1;
    trg::Task preview_task_;
    std::shared_ptr<Preview> preview_job_;
    std::shared_ptr<const ReportPackage> preview_;
    std::string preview_text_;
    std::string preview_failure_;
    bool preview_open_ = false;
    // Send was pressed before the package existed: it goes out as soon as this generation is prepared.
    bool send_when_prepared_ = false;

    Stage stage_ = Stage::kIdle;
    trg::Task send_task_;
    std::shared_ptr<Delivery> delivery_;
    std::optional<SendResult> result_;
    bool remembered_ = true;
    std::string send_error_;

    trg::Task recovery_task_;
    std::shared_ptr<Recovery> recovery_;
    bool recovery_tried_ = false;
    bool recovery_busy_ = false;
    bool history_unsaved_ = false;
    double next_history_retry_ = 0.0;
    std::set<std::string> uploads_tried_;
    std::vector<std::string> gone_;

    trg::Task upload_task_;
    std::shared_ptr<Upload> upload_;
    std::string upload_error_;

    trg::Task status_task_;
    std::shared_ptr<StatusCheck> status_;
    bool status_asked_by_player_ = false;
    bool status_failed_ = false;
    double next_refresh_ = 0.0;
    bool refresh_wanted_ = false;

    trg::Task read_task_;
    std::shared_ptr<SentRead> read_;
    std::string sent_ticket_;
    std::string sent_text_;
    bool sent_unavailable_ = false;
    bool sent_failed_ = false;

    trg::Task feedback_task_;
    std::shared_ptr<FeedbackSend> feedback_;
    std::string feedback_error_ticket_;
    FeedbackOutcome feedback_error_ = FeedbackOutcome::kFailed;

    std::string open_ticket_;
    std::string fresh_reply_;
    int last_drawn_frame_ = -2;
    double now_ = 0.0;
    bool scroll_to_form_ = false;
    bool scroll_to_result_ = false;
    bool stopped_ = false;
};

} // namespace cfb
