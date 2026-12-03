#include "bug_report_page.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

#include <imgui.h>

#include "localization/ui_text.h"
#include "utf8.h"

namespace cfb {
namespace {

constexpr float kDescriptionHeight = 112.0f;
constexpr float kPreviewHeight = 300.0f;
constexpr float kSentHeight = 260.0f;
// The loading note waits this long, so a quick scan never flashes it.
constexpr double kLoadingNoteSeconds = 0.25;
constexpr double kFirstRefreshSeconds = 2.0;
constexpr double kRefreshEverySeconds = 15.0 * 60.0;
constexpr char kDot[] = " \xC2\xB7 ";

constexpr char kPrivacyNote[] =
    "Before anything is sent, the launcher takes user and computer names, private folders, addresses, e-mail addresses, "
    "passwords, tokens and report receipts out of the selected log. Automatic filtering cannot promise to catch "
    "everything, so open the preview if you want to check exactly what goes out.";
constexpr char kDumpWarning[] = "The crash report may contain fragments of process memory and personal information.";

int KeepDescriptionShort(ImGuiInputTextCallbackData* data) {
    const size_t keep = BytesOfCharacters(std::string_view(data->Buf, size_t(data->BufTextLen)), kMostDescriptionCharacters);
    if (keep < size_t(data->BufTextLen)) data->DeleteChars(int(keep), data->BufTextLen - int(keep));
    return 0;
}

void Colored(const ImVec4& color, const std::string& text, bool wrap = true) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    if (wrap) ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(TrValue(text).c_str());
    if (wrap) ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

void ReadOnlyText(const char* id, std::string& text, float height) {
    // ReadOnly: Dear ImGui never writes to the text it is given.
    ImGui::InputTextMultiline(id, text.data(), text.size() + 1, ImVec2(-FLT_MIN, height),
                              ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
}

std::string DateText(int64_t milliseconds) { return milliseconds > 0 ? LogDateText(std::time_t(milliseconds / 1000)) : "-"; }

std::string LogLine(const ReportLog& log) {
    std::string line = LogDateText(log.written) + kDot + SizeText(log.session.log.bytes);
    if (const char* role = LogRoleText(log.role)) line += kDot + std::string(Tr(role));
    if (log.diagnostics) line += kDot + std::string(Tr(log.partial_diagnostics ? "Unsupported build (package metadata only)" : "Unsupported build"));
    if (log.Crashed()) line += kDot + std::string(Tr("Crash detected")) + ": " + Tr(TerminationText(log.session.diagnostics.termination));
    return line;
}

const char* CrashStateText(CrashUploadState state) {
    switch (state) {
    case CrashUploadState::kNone: return Tr("No crash report");
    case CrashUploadState::kPending: return Tr("Crash report announced, upload not finished");
    case CrashUploadState::kUploaded: return Tr("Crash report uploaded");
    case CrashUploadState::kFailed: return Tr("Crash report upload failed");
    case CrashUploadState::kUnavailable: return Tr("Crash report no longer available on this PC");
    }
    return "";
}

// A status, translated; one the service sent that this launcher does not know is shown as it came.
std::string ReportStatusShown(const TrackedReport& report) {
    if (report.status == "fixed" && !report.fixed_version.empty())
        return TrValue("Fixed in version " + report.fixed_version);
    const char* known = ReportStatusText(report.status);
    return known ? std::string(Tr(known)) : report.status;
}

void Fact(const char* label, const std::string& value) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted(Tr(label));
    ImGui::TableSetColumnIndex(1);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(Verbatim(value.empty() ? std::string("-") : value));
    ImGui::PopTextWrapPos();
}

} // namespace

BugReportPage::BugReportPage(Places places, ReportClient client, std::function<ReportFacts()> facts, std::function<void()> open_logs)
    : places_(std::move(places)), client_(std::move(client)), facts_(std::move(facts)), open_logs_(std::move(open_logs)),
      history_(places_.user_dir / kReportHistoryFile), pending_(places_.user_dir / kPendingReportsFile) {
    history_.Load();
    pending_.Load();
    // Accepted earlier but not yet in My reports: the receipt is here, so no request is needed.
    for (const PendingSubmission& pending : std::vector<PendingSubmission>(pending_.entries())) {
        if (!pending.accepted()) continue;
        SendResult accepted;
        accepted.outcome = SendOutcome::kSent;
        accepted.ticket = pending.ticket;
        accepted.receipt = pending.receipt;
        accepted.submitted_at = pending.submitted_at;
        Adopt(pending, accepted);
    }
    next_refresh_ = kFirstRefreshSeconds;
}

BugReportPage::~BugReportPage() { Shutdown(); }

void BugReportPage::Shutdown() {
    if (std::exchange(stopped_, true)) return;
    const bool working = busy();
    const auto tasks = {&scan_task_, &preview_task_, &send_task_, &recovery_task_, &upload_task_, &status_task_, &read_task_, &feedback_task_};
    for (trg::Task* task : tasks) task->Cancel();
    for (trg::Task* task : tasks) {
        while (task->running()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        task->Finish();
    }
    if (working) std::printf("Bug report: pending work cancelled at shutdown\n");
}

bool BugReportPage::busy() const {
    return scan_task_.running() || preview_task_.running() || send_task_.running() || recovery_task_.running() || upload_task_.running() ||
           status_task_.running() || read_task_.running() || feedback_task_.running();
}

void BugReportPage::SelectDiagnosticsLog() {
    want_diagnostics_ = true;
    wanted_log_.reset();
    StartScan();
}

void BugReportPage::SelectLog(std::string log_name) {
    want_diagnostics_ = false;
    wanted_log_ = std::move(log_name);
    StartScan();
}

bool BugReportPage::HasNotification() const { return history_.HasUnseenMessage() || history_.HasUnseen(); }

PrivateFacts BugReportPage::Private() const { return GatherPrivateFacts(places_.install_folders, history_.Receipts()); }

void BugReportPage::Poll(double now) {
    now_ = now;
    if (stopped_) return;
    CollectScan();
    CollectPreview();
    CollectSend();
    CollectRecovery();
    CollectUpload();
    CollectStatus();
    CollectRead();
    CollectFeedback();
    if (preview_wanted_ && !preview_task_.running()) StartPreview();
    if (send_when_prepared_ && preview_ && !send_task_.running() && !upload_task_.running() && !recovery_task_.running()) {
        send_when_prepared_ = false;
        StartSend();
    }
    RetryHistorySave();
    if (now < kFirstRefreshSeconds) return;
    if (!std::exchange(recovery_tried_, true)) StartRecovery();
    ResumeUploads();
    if (std::exchange(refresh_wanted_, false) || now >= next_refresh_) {
        next_refresh_ = now + kRefreshEverySeconds;
        Refresh();
    }
}

void BugReportPage::StartScan() {
    if (stopped_ || scan_task_.running()) return;
    scan_ = std::make_shared<Scan>();
    scan_started_ = now_;
    scan_task_.Start("Listing logs", [scan = scan_, folder = places_.logs_dir, running = places_.running_log](trg::Task&) {
        scan->logs = FindReportLogs(folder, running);
        return std::string();
    });
}

void BugReportPage::CollectScan() {
    const trg::Task::State state = scan_task_.Finish();
    if (state == trg::Task::State::kIdle) return;
    const std::shared_ptr<Scan> scan = std::move(scan_);
    if (state != trg::Task::State::kDone || !scan) return;
    logs_ = std::move(scan->logs);
    logs_listed_ = true;
    ApplySelection();
}

// A different log is a different report: its preview is gone and its crash report box starts at its default.
void BugReportPage::ApplySelection() {
    std::optional<size_t> chosen;
    const auto named = [&](const std::string& name) -> std::optional<size_t> {
        for (size_t i = 0; i < logs_.size(); ++i) {
            if (logs_[i].name() == name) return i;
        }
        return std::nullopt;
    };
    if (std::exchange(want_diagnostics_, false)) chosen = DiagnosticsLog(logs_);
    if (!chosen && wanted_log_) chosen = named(*wanted_log_);
    wanted_log_.reset();
    if (!chosen && !selected_name_.empty()) chosen = named(selected_name_);
    if (!chosen && !logs_.empty()) chosen = DefaultReportLog(logs_);
    if (!chosen) {
        if (!selected_name_.empty()) Invalidate();
        selected_name_.clear();
        selected_ = 0;
        return;
    }
    selected_ = *chosen;
    if (logs_[selected_].name() != selected_name_) {
        selected_name_ = logs_[selected_].name();
        attach_ = DefaultAttachCrashReport(logs_[selected_]);
        Invalidate();
    } else if (attach_ && !logs_[selected_].CanAttachDump()) {
        attach_ = false;
        Invalidate();
    }
}

void BugReportPage::Invalidate() {
    ++generation_;
    preview_.reset();
    preview_text_.clear();
    preview_failure_.clear();
    preview_wanted_ = false;
    preview_open_ = false;
    if (std::exchange(send_when_prepared_, false)) {
        send_error_ = "The report changed while it was being prepared, so it was not sent. Check it and press Send report again.";
    }
}

void BugReportPage::StartPreview() {
    preview_wanted_ = false;
    problem_ = CheckDraft(description_, !logs_.empty());
    if (problem_ != DraftProblem::kNone || stopped_) {
        send_when_prepared_ = false;
        return;
    }
    if (preview_task_.running()) {
        preview_wanted_ = true;
        return;
    }
    preview_job_ = std::make_shared<Preview>();
    preview_job_->generation = generation_;
    preview_failure_.clear();
    preview_task_.Start("Preparing the preview",
                        [job = preview_job_, description = std::string(description_), log = logs_[selected_], facts = facts_(),
                         secrets = Private(), attach = attach_](trg::Task&) {
                            job->package = BuildReportPackage(description, log, facts, secrets, attach, &job->failure);
                            return std::string();
                        });
}

bool BugReportPage::PreparingCurrentDraft() const {
    return preview_wanted_ || (preview_task_.running() && preview_job_ && preview_job_->generation == generation_);
}

void BugReportPage::TogglePreview() {
    if (std::exchange(preview_open_, !preview_open_)) return;
    if (!preview_ && !PreparingCurrentDraft()) StartPreview();
}

void BugReportPage::CollectPreview() {
    const trg::Task::State state = preview_task_.Finish();
    if (state == trg::Task::State::kIdle) return;
    const std::shared_ptr<Preview> job = std::move(preview_job_);
    if (state != trg::Task::State::kDone || !job || job->generation != generation_) return;
    if (!job->package) {
        preview_failure_ = job->failure.empty() ? "The report could not be prepared." : job->failure;
        send_when_prepared_ = false;
        StartScan();
        return;
    }
    preview_ = std::make_shared<const ReportPackage>(std::move(*job->package));
    preview_text_ = ReportPreviewText(*preview_);
}

void BugReportPage::StartSend() {
    if (stopped_ || !client_.configured() || send_when_prepared_ || send_task_.running() || upload_task_.running() ||
        recovery_task_.running())
        return;
    problem_ = CheckDraft(description_, !logs_.empty());
    if (problem_ != DraftProblem::kNone) return;
    send_error_.clear();
    if (!preview_) {
        // The package the preview would show, prepared in the background and sent from Poll once ready.
        send_when_prepared_ = true;
        result_.reset();
        scroll_to_result_ = true;
        if (!PreparingCurrentDraft()) StartPreview();
        return;
    }
    // Written before it is sent: whatever happens to the launcher, the same request can be asked again later.
    const PendingSubmission* known = pending_.Find(preview_->request_id);
    const PendingSubmission pending = known ? *known : PendingOf(*preview_, NowMs());
    if (!known && !pending_.Add(pending)) {
        send_error_ = "The report could not be saved on this PC before sending, so it was not sent. Check that the user folder can be written.";
        return;
    }
    delivery_ = std::make_shared<Delivery>();
    delivery_->pending = pending;
    result_.reset();
    upload_error_.clear();
    stage_ = Stage::kSending;
    scroll_to_result_ = true;
    send_task_.Start("Sending the report", [delivery = delivery_, client = client_, user = places_.user_dir](trg::Task& task) {
        const SubmissionLock lock(user);
        if (!lock.held()) {
            delivery->result.code = "busy";
            delivery->result.outcome = SendOutcome::kBusy;
            return std::string();
        }
        delivery->result = client.FileBody(delivery->pending.body, &task);
        return std::string();
    });
}

// My reports first, then the pending entry goes. When My reports cannot be saved, the receipt stays in the protected
// pending file instead, so the report is never lost; saving is tried again.
void BugReportPage::Adopt(const PendingSubmission& pending, const SendResult& result) {
    const bool known = history_.Find(result.ticket) != nullptr;
    bool saved = false;
    if (known) {
        saved = history_.Save();
    } else {
        TrackedReport tracked = TrackedReportOf(pending, result.ticket, result.receipt, result.submitted_at);
        if (result.crash == CrashUpload::kUploaded) tracked.crash = CrashUploadState::kUploaded;
        if (result.crash == CrashUpload::kUnavailable && tracked.crash != CrashUploadState::kNone) tracked.crash = CrashUploadState::kUnavailable;
        saved = history_.Add(std::move(tracked));
    }
    remembered_ = saved;
    if (saved) {
        if (!pending_.Remove(pending.request_id)) std::printf("Bug report: the pending report file could not be updated\n");
        return;
    }
    history_unsaved_ = true;
    if (!pending.accepted() && !pending_.Accept(pending.request_id, result.ticket, result.receipt, result.submitted_at)) {
        std::printf("Bug report: neither My reports nor the pending report file could be saved; %s is kept for this session\n",
                    result.ticket.c_str());
        return;
    }
    std::printf("Bug report: My reports could not be saved; %s is kept with the pending reports until it can be\n", result.ticket.c_str());
}

void BugReportPage::RetryHistorySave() {
    if (!history_unsaved_ || now_ < next_history_retry_) return;
    next_history_retry_ = now_ + 5.0;
    if (!history_.Save()) return;
    history_unsaved_ = false;
    remembered_ = true;
    for (const PendingSubmission& pending : std::vector<PendingSubmission>(pending_.entries())) {
        if (pending.accepted() && history_.Find(pending.ticket)) pending_.Remove(pending.request_id);
    }
}

// Reports whose answer never arrived, asked again with their own request id while the service still knows it. Never a
// draft: only requests the player sent.
void BugReportPage::StartRecovery() {
    if (stopped_ || !client_.configured() || recovery_task_.running() || send_task_.running()) return;
    std::vector<PendingSubmission> due;
    const int64_t now = NowMs();
    for (const PendingSubmission& pending : pending_.entries()) {
        if (!pending.accepted() && !RecoveryExpired(pending, now)) due.push_back(pending);
    }
    if (due.empty()) return;
    recovery_ = std::make_shared<Recovery>();
    recovery_->pending = std::move(due);
    recovery_task_.Start("Confirming reports", [recovery = recovery_, client = client_, user = places_.user_dir](trg::Task& task) {
        const SubmissionLock lock(user);
        if (!lock.held()) {
            recovery->busy = true;
            return std::string();
        }
        for (const PendingSubmission& pending : recovery->pending) {
            if (task.cancelled()) break;
            recovery->results.push_back(client.FileBody(pending.body, &task));
        }
        return std::string();
    });
}

void BugReportPage::CollectRecovery() {
    const trg::Task::State state = recovery_task_.Finish();
    if (state == trg::Task::State::kIdle) return;
    const std::shared_ptr<Recovery> recovery = std::move(recovery_);
    if (!recovery) return;
    recovery_busy_ = recovery->busy;
    for (size_t i = 0; i < recovery->results.size(); ++i) {
        const SendResult& result = recovery->results[i];
        if (result.outcome == SendOutcome::kSent) {
            Adopt(recovery->pending[i], result);
        } else if (result.outcome == SendOutcome::kRefused) {
            pending_.Remove(recovery->pending[i].request_id);
        } else if (result.outcome == SendOutcome::kDeleted) {
            Forget(recovery->pending[i]);
        }
    }
}

void BugReportPage::Forget(const PendingSubmission& pending) {
    std::printf("Bug report: a pending report was deleted by the developer; it is not sent again\n");
    gone_.push_back(pending.description);
    pending_.Remove(pending.request_id);
}

// A dump announced with a report and not yet stored, after a restart included, once per session.
void BugReportPage::ResumeUploads() {
    if (!client_.configured() || upload_task_.running() || send_task_.running()) return;
    for (const TrackedReport& report : history_.reports()) {
        if (report.crash != CrashUploadState::kPending || report.unavailable || uploads_tried_.contains(report.ticket)) continue;
        StartUpload(report.ticket);
        return;
    }
}

void BugReportPage::CollectSend() {
    const trg::Task::State state = send_task_.Finish();
    if (state == trg::Task::State::kIdle) return;
    const std::shared_ptr<Delivery> delivery = std::move(delivery_);
    if (!delivery) return;
    result_ = delivery->result;
    scroll_to_result_ = true;
    if (result_->outcome != SendOutcome::kSent) {
        stage_ = result_->outcome == SendOutcome::kCancelled ? Stage::kCancelled : Stage::kFailed;
        // Refused for what it holds, or deleted by the developer: asking again can never change that.
        if (result_->outcome == SendOutcome::kRefused) pending_.Remove(delivery->pending.request_id);
        if (result_->outcome == SendOutcome::kDeleted) Forget(delivery->pending);
        return;
    }
    stage_ = Stage::kSent;
    Adopt(delivery->pending, *result_);
    if (result_->crash == CrashUpload::kFailed && !delivery->pending.dump_file.empty()) StartUpload(result_->ticket);
    description_[0] = '\0';
    problem_ = DraftProblem::kNone;
    Invalidate();
}

void BugReportPage::StartUpload(const std::string& ticket) {
    const TrackedReport* report = history_.Find(ticket);
    if (stopped_ || !report || upload_task_.running() || send_task_.running()) return;
    uploads_tried_.insert(ticket);
    upload_ = std::make_shared<Upload>();
    upload_->ticket = ticket;
    upload_error_.clear();
    if (history_.SetCrashState(ticket, CrashUploadState::kPending)) SaveHistory();
    upload_task_.Start("Uploading the crash report", [upload = upload_, client = client_, report = *report, logs = places_.logs_dir](trg::Task& task) {
        // Checked and hashed again from the file: the upload only goes ahead with the exact dump the report announced.
        const std::optional<CrashAttachment> dump = ResumeAttachment(logs, report);
        upload->outcome = dump ? client.UploadDump(report.ticket, report.receipt, *dump, &task) : CrashUpload::kUnavailable;
        return std::string();
    });
}

void BugReportPage::CollectUpload() {
    const trg::Task::State state = upload_task_.Finish();
    if (state == trg::Task::State::kIdle) return;
    const std::shared_ptr<Upload> upload = std::move(upload_);
    if (!upload) return;
    CrashUploadState saved = CrashUploadState::kFailed;
    if (upload->outcome == CrashUpload::kUploaded) saved = CrashUploadState::kUploaded;
    if (upload->outcome == CrashUpload::kUnavailable) saved = CrashUploadState::kUnavailable;
    if (upload->outcome != CrashUpload::kUploaded) {
        upload_error_ = upload->outcome == CrashUpload::kUnavailable
                            ? "The crash report is no longer available or changed, so it cannot be sent. The report itself was sent."
                            : "The crash report could not be uploaded. The report itself was sent; try the upload again later.";
    }
    if (result_ && result_->ticket == upload->ticket) {
        result_->crash = upload->outcome;
    }
    if (history_.SetCrashState(upload->ticket, saved)) SaveHistory();
}

void BugReportPage::Refresh(bool asked_by_player) {
    if (stopped_ || !client_.configured() || status_task_.running()) return;
    std::vector<TrackedReport> reports;
    for (const TrackedReport& report : history_.reports()) {
        if (!report.unavailable || asked_by_player) reports.push_back(report);
    }
    if (reports.empty()) return;
    status_ = std::make_shared<StatusCheck>();
    for (const TrackedReport& report : reports) status_->asked.push_back(report.ticket);
    status_asked_by_player_ = asked_by_player;
    status_task_.Start("Checking reports", [check = status_, client = client_, reports = std::move(reports)](trg::Task& task) {
        check->statuses = client.Statuses(reports, &task);
        return std::string();
    });
}

void BugReportPage::CollectStatus() {
    const trg::Task::State state = status_task_.Finish();
    if (state == trg::Task::State::kIdle) return;
    const std::shared_ptr<StatusCheck> check = std::move(status_);
    if (!check) return;
    status_failed_ = status_asked_by_player_ && !check->statuses;
    if (check->statuses && history_.Apply(*check->statuses, check->asked)) SaveHistory();
}

void BugReportPage::ReadSent(const TrackedReport& report) {
    if (stopped_ || read_task_.running()) return;
    sent_ticket_ = report.ticket;
    sent_text_.clear();
    sent_unavailable_ = false;
    sent_failed_ = false;
    read_ = std::make_shared<SentRead>();
    read_->ticket = report.ticket;
    read_task_.Start("Reading the report", [read = read_, client = client_, report](trg::Task& task) {
        read->answer = client.Read(report, &task);
        return std::string();
    });
}

void BugReportPage::CollectRead() {
    const trg::Task::State state = read_task_.Finish();
    if (state == trg::Task::State::kIdle) return;
    const std::shared_ptr<SentRead> read = std::move(read_);
    if (!read || read->ticket != sent_ticket_) return;
    sent_unavailable_ = read->answer.outcome == ReadOutcome::kNotFound;
    sent_failed_ = read->answer.outcome == ReadOutcome::kFailed;
    sent_text_ = read->answer.outcome == ReadOutcome::kRead ? SentReportText(read->answer) : std::string();
}

void BugReportPage::SendFeedback(const TrackedReport& report, const char* result) {
    if (stopped_ || feedback_task_.running()) return;
    feedback_error_ticket_.clear();
    feedback_ = std::make_shared<FeedbackSend>();
    feedback_->ticket = report.ticket;
    feedback_->revision = report.status_updated_at;
    feedback_->result = result;
    feedback_->facts = facts_();
    std::printf("Bug report feedback: ticket=%s result=%s revision=%lld\n", report.ticket.c_str(), result,
                static_cast<long long>(report.status_updated_at));
    feedback_task_.Start("Sending the answer", [send = feedback_, client = client_, report](trg::Task& task) {
        send->answer = client.Feedback(report, send->result, send->facts, &task);
        return std::string();
    });
}

void BugReportPage::CollectFeedback() {
    const trg::Task::State state = feedback_task_.Finish();
    if (state == trg::Task::State::kIdle) return;
    const std::shared_ptr<FeedbackSend> sent = std::move(feedback_);
    if (!sent) return;
    const FeedbackAnswer& answer = sent->answer;
    std::printf("Bug report feedback: ticket=%s result=%s code=%s\n", sent->ticket.c_str(), sent->result.c_str(), answer.code.c_str());
    if (answer.outcome == FeedbackOutcome::kSaved) {
        if (history_.RecordTestFeedback(sent->ticket, sent->revision, sent->result, answer.answered_at, sent->facts.launcher_version,
                                        sent->facts.game_build)) {
            SaveHistory();
        } else {
            refresh_wanted_ = true;
        }
        return;
    }
    if (answer.outcome == FeedbackOutcome::kStale) {
        // The service holds a newer request or another answer: what it says now is what counts.
        refresh_wanted_ = true;
        return;
    }
    feedback_error_ticket_ = sent->ticket;
    feedback_error_ = answer.outcome;
}

void BugReportPage::SaveHistory() {
    if (!history_.Save()) std::printf("Bug report: could not save My reports\n");
}

void BugReportPage::OpenReport(const std::string& ticket) {
    if (open_ticket_ == ticket) {
        open_ticket_.clear();
        fresh_reply_.clear();
        sent_ticket_.clear();
        sent_text_.clear();
        return;
    }
    open_ticket_ = ticket;
    fresh_reply_.clear();
    sent_ticket_.clear();
    sent_text_.clear();
}

// A fresh form on the current logs: nothing of the earlier report is reused or sent.
void BugReportPage::StartNewReport() {
    description_[0] = '\0';
    problem_ = DraftProblem::kNone;
    result_.reset();
    selected_name_.clear();
    Invalidate();
    StartScan();
    scroll_to_form_ = true;
}

void BugReportPage::Draw(trg::Ui& ui) {
    const int frame = ImGui::GetFrameCount();
    const bool entered = frame != last_drawn_frame_ + 1;
    last_drawn_frame_ = frame;
    if (entered) {
        StartScan();
        refresh_wanted_ = true;
    }
    if (!logs_listed_) {
        DrawLoading(ui);
        return;
    }
    const bool locked = stage_ == Stage::kSending || upload_task_.running() || send_when_prepared_;
    DrawNotice(ui);
    const float form_top = ImGui::GetCursorPosY();
    ui.Heading("1. Describe the problem");
    DrawDescription(ui, locked);
    ui.Heading("2. Choose one session log");
    DrawLogs(ui, locked);
    ui.Heading("3. Preview what will be sent (optional)");
    DrawPreview(ui, locked);
    ui.Heading("4. Send");
    DrawSend(ui);
    DrawPending(ui);
    DrawMyReports(ui);
    ui.EndRows();
    if (std::exchange(scroll_to_form_, false)) ImGui::SetScrollY(form_top);
}

void BugReportPage::DrawLoading(trg::Ui& ui) {
    if (now_ - scan_started_ < kLoadingNoteSeconds) return;
    const char* text = "Loading Bug Report...";
    const ImVec2 size = ImGui::CalcTextSize(text);
    const ImVec2 room = ImGui::GetContentRegionAvail();
    ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + std::max(0.0f, (room.x - size.x) * 0.5f),
                               ImGui::GetCursorPosY() + std::max(0.0f, room.y * 0.4f)));
    Colored(ui.theme().dim, text, false);
}

void BugReportPage::DrawNotice(trg::Ui& ui) {
    Colored(ui.theme().accent, "No personal user data is intentionally included.");
    ui.Paragraph(kPrivacyNote);
    if (!client_.configured()) {
        ui.Spacer(4);
        ui.StatusCard(trg::Status::kAttention, SendOutcomeTitle(SendOutcome::kNotConfigured),
                      "You can still prepare and preview a report. Nothing is sent anywhere; open the logs folder to share a log another way.");
        if (ui.ButtonRow("Logs folder", "Session and crash logs stay on this PC.", "Open logs folder")) open_logs_();
    }
    if (HasNotification()) {
        const bool reply = history_.HasUnseenMessage();
        if (ui.ButtonRow(reply ? "A report has a new reply" : "A report has an update",
                         reply ? "The developer replied to one of your reports." : "Its status changed since you last looked.", "Show")) {
            const std::string next = history_.NextUnseen();
            if (next != open_ticket_) OpenReport(next);
        }
    }
    ui.EndRows();
}

void BugReportPage::DrawDescription(trg::Ui& ui, bool locked) {
    ImGui::BeginDisabled(locked);
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_CallbackEdit;
    if (ImGui::InputTextMultiline("##description", description_, sizeof(description_), ImVec2(-FLT_MIN, kDescriptionHeight * ui.scale()),
                                  flags, KeepDescriptionShort)) {
        Invalidate();
        if (problem_ == DraftProblem::kDescriptionTooShort && CheckDraft(description_, true) == DraftProblem::kNone) problem_ = DraftProblem::kNone;
    }
    ImGui::EndDisabled();
    const size_t used = CountCharacters(description_);
    const std::string counter = std::to_string(used) + " / " + std::to_string(kMostDescriptionCharacters);
    Colored(used >= kMostDescriptionCharacters ? ui.theme().warn_dot : ui.theme().dim, counter, false);
    if (problem_ == DraftProblem::kDescriptionTooShort) {
        Colored(ui.theme().warn_dot, "Please describe the problem, minimum 10 characters.");
    }
    ui.Help("What were you doing, what went wrong, and does it happen every time?");
}

void BugReportPage::DrawLogs(trg::Ui& ui, bool locked) {
    if (logs_.empty()) {
        ui.Paragraph("No session log is available yet, so a report cannot be sent. Start the game once and try again. With "
                     "Detailed logging off on the About page, only sessions that crashed keep a log.");
        if (problem_ == DraftProblem::kNoLog) Colored(ui.theme().warn_dot, "There is no session log to send.");
        return;
    }
    ui.Help("The newest session logs, most recent first. Only the one you choose is sent.");
    for (size_t i = 0; i < logs_.size(); ++i) {
        const std::string details = LogLine(logs_[i]);
        ui.Row(logs_[i].name().c_str(), details.c_str());
        ImGui::PushID(int(i));
        ImGui::BeginDisabled(locked);
        if (ImGui::RadioButton(Tr("Send this log"), selected_ == i) && selected_ != i) {
            selected_ = i;
            selected_name_ = logs_[i].name();
            attach_ = DefaultAttachCrashReport(logs_[i]);
            Invalidate();
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ui.EndRows();
    if (ui.ButtonRow("Logs folder", "Every session and crash log stays in this folder.", "Open logs folder")) open_logs_();
    ui.EndRows();
    DrawAttachment(ui, locked);
}

void BugReportPage::DrawAttachment(trg::Ui& ui, bool locked) {
    const ReportLog& log = logs_[selected_];
    if (!log.session.dump) return;
    const bool attachable = log.CanAttachDump();
    ImGui::BeginDisabled(locked || !attachable);
    if (ImGui::Checkbox(Tr("Attach crash report"), &attach_)) Invalidate();
    ImGui::EndDisabled();
    ImGui::SameLine();
    Colored(ui.theme().warn_dot, kDumpWarning);
    const std::string detail = attachable ? TrValue(DumpLabel(*log.session.dump) + ", sent as a separate file after the report")
                                          : TrValue(log.session.dump->name + " cannot be attached: " +
                                                    Tr(DumpProblemText(log.session.dump_problem)));
    ui.Help(detail.c_str());
}

void BugReportPage::DrawPreview(trg::Ui& ui, bool locked) {
    const bool preparing = preview_open_ && !preview_ && PreparingCurrentDraft();
    ImGui::BeginDisabled(locked || logs_.empty());
    const bool clicked = ui.ButtonRow("Preview", "Shows exactly what Send report sends, after the privacy filter. Any change above makes a new one.",
                                      preparing ? "Preparing..." : preview_open_ ? "Hide preview" : "Show preview");
    ImGui::EndDisabled();
    ui.EndRows();
    if (clicked) TogglePreview();
    if (!preview_failure_.empty()) Colored(ui.theme().warn_dot, preview_failure_ + " Choose another log and try again.");
    if (!preview_ || !preview_open_) return;
    if (preview_->attachment) {
        Colored(ui.theme().warn_dot, TrValue("Crash report " + preview_->attachment->name + " (" + SizeText(preview_->attachment->bytes) +
                                             ") will be attached.") + " " + Tr(kDumpWarning));
    }
    ReadOnlyText("##preview", preview_text_, kPreviewHeight * ui.scale());
}

void BugReportPage::DrawSend(trg::Ui& ui) {
    const bool sending = send_task_.running();
    const bool preparing = send_when_prepared_;
    const bool uploading = upload_task_.running();
    const bool can_send = client_.configured() && !sending && !preparing && !uploading && !recovery_task_.running() && !logs_.empty();
    const char* help = client_.configured() ? "Sends the description and the selected log after the privacy filter."
                                            : "Online bug reports are not available in this build.";
    ImGui::BeginDisabled(!can_send);
    const bool clicked = ui.ButtonRow("Send report", help, preparing ? "Preparing..." : sending ? "Sending..." : "Send report", true);
    ImGui::EndDisabled();
    ui.EndRows();
    if (clicked) StartSend();
    if ((sending || preparing) && ImGui::Button(Tr("Cancel sending"))) {
        if (preparing) send_when_prepared_ = false;
        else send_task_.Cancel();
    }
    if (!send_error_.empty()) Colored(ui.theme().warn_dot, send_error_);
    DrawResult(ui);
    if (std::exchange(scroll_to_result_, false)) ImGui::SetScrollHereY(1.0f);
}

void BugReportPage::DrawPending(trg::Ui& ui) {
    std::vector<PendingSubmission> unconfirmed;
    for (const PendingSubmission& pending : pending_.entries()) {
        if (!pending.accepted()) unconfirmed.push_back(pending);
    }
    if (unconfirmed.empty() && gone_.empty()) return;
    ui.Heading("Unconfirmed reports");
    for (const std::string& description : gone_) {
        Colored(ui.theme().warn_dot, "\"" + ReportPreview(description) + "\" is no longer available: the developer removed it. It was not "
                                     "sent again; write a new report if the problem remains.");
    }
    if (unconfirmed.empty()) return;
    ui.Help("Reports you sent whose answer never arrived. They are asked again with the same request, so the service never "
            "makes a second report of one.");
    if (recovery_busy_) Colored(ui.theme().warn_dot, "Another launcher window is confirming them.");
    const bool working = recovery_task_.running() || send_task_.running();
    const int64_t now = NowMs();
    std::string retry, renew, discard;
    for (const PendingSubmission& pending : unconfirmed) {
        const bool expired = RecoveryExpired(pending, now);
        const char* state = working   ? "Confirming with the report service..."
                            : expired ? "Too old to confirm: the service recognizes a repeat for 24 hours only, so sending "
                                        "it again makes a new report."
                                      : "Not confirmed yet. It is asked again each time the launcher starts.";
        const std::string help = DateText(pending.created_at) + "\n" + Tr(state);
        ui.Row(ReportPreview(pending.description).c_str(), help.c_str());
        ImGui::PushID(pending.request_id.c_str());
        ImGui::BeginDisabled(working || !client_.configured());
        if (ImGui::Button(Tr(expired ? "Send as a new report" : "Retry now"))) (expired ? renew : retry) = pending.request_id;
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(working);
        if (ImGui::Button(Tr("Discard"))) discard = pending.request_id;
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ui.EndRows();
    if (!discard.empty()) pending_.Remove(discard);
    if (!renew.empty()) {
        const PendingSubmission renewed = Renewed(*pending_.Find(renew), NowMs());
        if (!renewed.request_id.empty() && pending_.Add(renewed)) pending_.Remove(renew);
    }
    if (!retry.empty() || !renew.empty()) StartRecovery();
}

void BugReportPage::DrawResult(trg::Ui& ui) {
    if (send_when_prepared_) {
        ui.Spacer(4);
        ui.StatusCard(trg::Status::kBusy, "Preparing your report...", "The privacy filter is applied to the selected log.");
        return;
    }
    if (send_task_.running()) {
        ui.Spacer(4);
        ui.StatusCard(trg::Status::kBusy, "Sending your report...", "This takes a few seconds.");
        return;
    }
    if (upload_task_.running()) {
        ui.Spacer(4);
        ui.StatusCard(trg::Status::kBusy, "Uploading the crash report...", "The report itself was already sent.", upload_task_.fraction());
        if (ImGui::Button(Tr("Cancel upload"))) upload_task_.Cancel();
        return;
    }
    if (!result_) return;
    ui.Spacer(4);
    if (result_->outcome != SendOutcome::kSent) {
        ui.StatusCard(trg::Status::kAttention, SendOutcomeTitle(result_->outcome), SendOutcomeAdvice(result_->outcome));
        return;
    }
    const std::string id = "Report ID: " + result_->ticket;
    ui.StatusCard(trg::Status::kReady, SendOutcomeTitle(SendOutcome::kSent), id.c_str());
    if (ImGui::Button(Tr("Copy report ID"))) {
        ImGui::SetClipboardText(result_->ticket.c_str());
        ui.SetStatus("Report ID copied.");
    }
    if (!remembered_) ui.Help("The report was sent, but it could not be added to My reports on this PC.");
    if (result_->crash == CrashUpload::kUploaded) ui.Help("The crash report was uploaded with it.");
    if (!upload_error_.empty()) {
        Colored(ui.theme().warn_dot, upload_error_);
        const TrackedReport* report = history_.Find(result_->ticket);
        if (result_->crash == CrashUpload::kFailed && report && ImGui::Button(Tr("Retry crash report upload"))) StartUpload(result_->ticket);
    }
}

void BugReportPage::DrawMyReports(trg::Ui& ui) {
    ui.Heading("My reports");
    const bool checking = status_task_.running();
    if (!history_.reports().empty() && client_.configured()) {
        ImGui::BeginDisabled(checking);
        if (ImGui::Button(Tr(checking ? "Checking..." : "Refresh"))) Refresh(true);
        ImGui::EndDisabled();
    }
    ui.Help("Only reports sent from this PC are listed here.");
    if (status_failed_) Colored(ui.theme().warn_dot, "Could not check for updates. The last known status is shown.");
    if (history_.read_only()) Colored(ui.theme().warn_dot, "My reports could not be read from this PC, so it is not saved this session.");
    if (history_.reports().empty()) {
        ui.Paragraph("No reports sent from this PC.");
        return;
    }
    std::string toggled, removed;
    // Reports with an unread reply come first; otherwise newest first.
    std::vector<TrackedReport> reports = history_.reports();
    std::stable_partition(reports.begin(), reports.end(), [](const TrackedReport& report) { return report.MessageUnseen(); });
    for (const TrackedReport& report : reports) DrawReport(ui, report, toggled, removed);
    ui.EndRows();
    if (!toggled.empty()) OpenReport(toggled);
    if (removed.empty()) return;
    if (removed == open_ticket_) OpenReport(removed);
    history_.Remove(removed);
    SaveHistory();
    std::printf("Bug report: %s removed from this PC only\n", removed.c_str());
}

void BugReportPage::DrawReport(trg::Ui& ui, const TrackedReport& report, std::string& toggled, std::string& removed) {
    const bool open = report.ticket == open_ticket_;
    std::string status = ReportStatusShown(report);
    if (report.unavailable) status += kDot + std::string(Tr("No longer available"));
    else if (report.unseen) status += kDot + std::string(Tr("Updated"));
    if (report.MessageUnseen() || fresh_reply_ == report.ticket) status += kDot + std::string(Tr("New reply"));
    const std::string help = ReportPreview(report.description) + "\n" + status + "\n" + DateText(report.submitted_at);
    // The ID scope stays inside the row: the first row opens TRG's table, which has an ID scope of its own.
    ui.Row(report.ticket.c_str(), help.c_str());
    ImGui::PushID(report.ticket.c_str());
    if (ImGui::Button(Tr(open ? "Close details" : "View details"), ImVec2(-FLT_MIN, 0))) toggled = report.ticket;
    ImGui::PopID();
    if (!open) return;
    ui.EndRows();
    ImGui::PushID(report.ticket.c_str());
    if (report.MessageUnseen()) fresh_reply_ = report.ticket;
    if (history_.MarkSeen(report.ticket)) SaveHistory();
    ImGui::Indent(12.0f * ui.scale());
    if (report.unavailable) {
        Colored(ui.theme().warn_dot, "This report is no longer available from the report service. The last known status is shown.");
    }
    if (!report.player_message.empty()) {
        Colored(ui.theme().accent, std::string(Tr("Message from developer")) +
                                       (fresh_reply_ == report.ticket ? kDot + std::string(Tr("New reply")) : std::string()));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(Verbatim(report.player_message));
        ImGui::PopTextWrapPos();
        ui.Spacer(4);
    }
    DrawPlayerTest(ui, report);
    if (ImGui::BeginTable("##facts", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed, 170.0f * ui.scale());
        ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
        Fact("Report ID", report.ticket);
        Fact("Submitted", DateText(report.submitted_at));
        Fact("Description", report.description);
        Fact("Log file", report.log_file);
        Fact("Game build", report.game_build);
        Fact("Launcher version", report.launcher_version);
        Fact("Status", ReportStatusShown(report));
        Fact("Status updated", DateText(report.status_updated_at));
        if (report.status == "fixed" && !report.fixed_version.empty()) Fact("Fixed in version", report.fixed_version);
        if (report.crash != CrashUploadState::kNone) Fact("Crash report", std::string(CrashStateText(report.crash)) + " (" + report.crash_file + ")");
        ImGui::EndTable();
    }
    DrawCrashUpload(ui, report);
    ImGui::BeginDisabled(read_task_.running() || !client_.configured());
    const bool shown = sent_ticket_ == report.ticket && !sent_text_.empty();
    if (ImGui::Button(Tr(read_task_.running() ? "Loading..." : shown ? "Hide what was sent" : "What was sent"))) {
        if (shown) {
            sent_ticket_.clear();
            sent_text_.clear();
        } else {
            ReadSent(report);
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ConfirmRemoval(ui)) removed = report.ticket;
    ui.Help("Remove from this PC removes it from this list only. The report stays with the developer.");
    if (sent_ticket_ == report.ticket) {
        if (sent_unavailable_) Colored(ui.theme().warn_dot, "This report is no longer available from the report service.");
        if (sent_failed_) Colored(ui.theme().warn_dot, "Could not read the report from the report service. Try again later.");
        if (!sent_text_.empty()) ReadOnlyText("##sent", sent_text_, kSentHeight * ui.scale());
    }
    ImGui::Unindent(12.0f * ui.scale());
    ui.Spacer(6);
    ImGui::PopID();
}

void BugReportPage::DrawPlayerTest(trg::Ui& ui, const TrackedReport& report) {
    const PlayerTest state = PlayerTestOf(report);
    if (state == PlayerTest::kNone) return;
    if (state == PlayerTest::kConfirmedFixed) {
        Colored(ui.theme().accent, "You confirmed that this issue is fixed.");
    } else if (state == PlayerTest::kStillHappening) {
        Colored(ui.theme().text, "The issue is still happening.");
        ui.Help("Please send a new bug report with your current logs, so the developer receives fresh information. This report "
                "and your answer stay as they are.");
        if (ImGui::Button(Tr("Send a new report"))) StartNewReport();
    } else {
        Colored(ui.theme().text, "Did this fix the issue?");
        const bool sending = feedback_task_.running();
        ImGui::BeginDisabled(sending || !client_.configured());
        if (ImGui::Button(Tr("Yes, fixed"))) SendFeedback(report, kTestFixed);
        ImGui::SameLine();
        if (ImGui::Button(Tr("No, still happening"))) SendFeedback(report, kTestNotFixed);
        ImGui::EndDisabled();
        if (sending && feedback_ && feedback_->ticket == report.ticket) {
            Colored(ui.theme().dim, "Sending...");
        } else if (feedback_error_ticket_ == report.ticket) {
            Colored(ui.theme().warn_dot, feedback_error_ == FeedbackOutcome::kUnreachable
                                             ? "Could not reach the report service. Your answer was not recorded; try again."
                                             : "Your answer could not be sent. Try again later.");
        }
    }
    ui.Spacer(4);
}

void BugReportPage::DrawCrashUpload(trg::Ui& ui, const TrackedReport& report) {
    if (report.crash != CrashUploadState::kFailed && report.crash != CrashUploadState::kPending) return;
    const bool this_one = upload_task_.running() && upload_ && upload_->ticket == report.ticket;
    if (this_one) {
        Colored(ui.theme().dim, "Uploading the crash report...");
        return;
    }
    ImGui::BeginDisabled(upload_task_.running() || send_task_.running() || report.unavailable || !client_.configured());
    if (ImGui::Button(Tr("Retry crash report upload"))) StartUpload(report.ticket);
    ImGui::EndDisabled();
    ui.Help("Uses this report's ID and receipt; it never sends a new report.");
}

bool BugReportPage::ConfirmRemoval(trg::Ui& ui) {
    const float scale = ui.scale();
    if (ImGui::Button(Tr("Remove from this PC"))) ImGui::OpenPopup("##remove");
    bool confirmed = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24 * scale, 20 * scale));
    const bool open = ImGui::BeginPopupModal("##remove", nullptr,
                                             ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    if (!open) return false;
    ImGui::TextUnformatted(Tr("Remove this report from this PC?"));
    ImGui::TextUnformatted(Tr("The report stays with the developer."));
    ImGui::Dummy(ImVec2(320 * scale, 6 * scale));
    if (ui.AccentButton("Remove", ImVec2(150 * scale, 0))) {
        confirmed = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(Tr("Cancel"), ImVec2(150 * scale, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return confirmed;
}

} // namespace cfb
