#include "report_pending.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <optional>
#include <system_error>

#include "report_json.h"
#include "utf8.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cfb {
namespace fs = std::filesystem;
namespace {

constexpr int kPendingVersion = 1;
constexpr size_t kMostPending = 20;
// Each entry holds its whole request, escaped once more.
constexpr size_t kMostPendingBytes = kMostPending * 2 * kMostReportRequestBytes;

bool IsLowerHex(std::string_view text, size_t size) {
    return text.size() == size && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

Json EntryJson(const PendingSubmission& pending) {
    Json entry = Json::Object();
    entry.set("request_id", pending.request_id);
    entry.set("created_at", pending.created_at);
    entry.set("body", pending.body);
    entry.set("log_file", pending.log_file);
    entry.set("description", pending.description);
    entry.set("dump_file", pending.dump_file);
    entry.set("dump_bytes", int64_t(pending.dump_bytes));
    entry.set("dump_sha256", pending.dump_sha256);
    entry.set("ticket", pending.ticket);
    entry.set("receipt", pending.receipt);
    entry.set("submitted_at", pending.submitted_at);
    return entry;
}

// Only an entry whose request still carries its own request id is kept: anything else could send something unapproved.
std::optional<PendingSubmission> EntryOf(const Json& entry) {
    PendingSubmission pending;
    pending.request_id = entry["request_id"].as_string();
    pending.created_at = entry["created_at"].as_int();
    pending.body = entry["body"].as_string();
    pending.log_file = entry["log_file"].as_string();
    pending.description = entry["description"].as_string();
    pending.dump_file = entry["dump_file"].as_string();
    pending.dump_bytes = uint64_t(std::max<int64_t>(0, entry["dump_bytes"].as_int()));
    pending.dump_sha256 = entry["dump_sha256"].as_string();
    pending.ticket = entry["ticket"].as_string();
    pending.receipt = entry["receipt"].as_string();
    pending.submitted_at = entry["submitted_at"].as_int();
    const std::optional<Json> body = Json::parse(pending.body);
    if (!IsLowerHex(pending.request_id, 32) || !body || (*body)["request_id"].as_string() != pending.request_id ||
        (*body)["op"].as_string() != "incident.file") {
        return std::nullopt;
    }
    if (pending.accepted() && !IsLowerHex(pending.receipt, 64)) return std::nullopt;
    return pending;
}

} // namespace

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

PendingSubmission PendingOf(const ReportPackage& package, int64_t now_ms) {
    PendingSubmission pending;
    pending.request_id = package.request_id;
    pending.created_at = now_ms;
    pending.body = ReportRequestBody(package).dump();
    pending.log_file = package.Value("log_file");
    pending.description = package.Value("description");
    if (package.attachment) {
        pending.dump_file = package.attachment->name;
        pending.dump_bytes = package.attachment->bytes;
        pending.dump_sha256 = package.attachment->sha256;
    }
    return pending;
}

bool RecoveryExpired(const PendingSubmission& pending, int64_t now_ms) {
    return now_ms - pending.created_at >= kRecoveryWindowMs || now_ms < pending.created_at - kRecoveryWindowMs;
}

PendingSubmission Renewed(const PendingSubmission& pending, int64_t now_ms) {
    PendingSubmission renewed = pending;
    std::optional<Json> body = Json::parse(pending.body);
    renewed.request_id = NewRequestId();
    renewed.created_at = now_ms;
    renewed.ticket.clear();
    renewed.receipt.clear();
    renewed.submitted_at = 0;
    if (body && !renewed.request_id.empty()) {
        body->set("request_id", renewed.request_id);
        renewed.body = body->dump();
    }
    return renewed;
}

TrackedReport TrackedReportOf(const PendingSubmission& pending, const std::string& ticket, const std::string& receipt,
                              int64_t submitted_at) {
    const Json body = Json::parse(pending.body).value_or(Json::Object());
    TrackedReport report;
    report.ticket = ticket;
    report.receipt = receipt;
    report.submitted_at = submitted_at;
    report.status_updated_at = submitted_at;
    report.description = body["description"].as_string();
    report.log_file = body["log_file"].as_string();
    report.launcher_version = body["launcher_version"].as_string();
    report.game_build = body["game_build"].as_string();
    report.title_id = body["title_id"].as_string();
    report.operating_system = body["operating_system"].as_string();
    if (!pending.dump_file.empty()) {
        report.crash = CrashUploadState::kPending;
        report.crash_file = pending.dump_file;
        report.crash_bytes = pending.dump_bytes;
        report.crash_sha256 = pending.dump_sha256;
    }
    return report;
}

void PendingSubmissions::Load() {
    entries_.clear();
    read_only_ = false;
    if (!Occupied(file_)) return;
    const std::optional<std::string> text = ReadPrivateFile(file_, kMostPendingBytes);
    if (!text) {
        read_only_ = true;
        std::printf("Bug report: %s could not be read; nothing is sent or saved this session\n", Utf8(file_.filename()).c_str());
        return;
    }
    const std::optional<Json> root = Json::parse(*text);
    if (!root || !root->is_object() || !(*root)["pending"].is_array()) {
        read_only_ = !SetAsideDamaged(file_);
        return;
    }
    for (const Json& entry : (*root)["pending"].items()) {
        std::optional<PendingSubmission> pending = EntryOf(entry);
        if (pending && !Find(pending->request_id) && entries_.size() < kMostPending) entries_.push_back(std::move(*pending));
    }
}

bool PendingSubmissions::Save() const {
    if (read_only_) return false;
    Json list = Json::Array();
    for (const PendingSubmission& pending : entries_) list.push(EntryJson(pending));
    Json root = Json::Object();
    root.set("version", kPendingVersion);
    root.set("pending", std::move(list));
    return WritePrivateFile(file_, root.dump());
}

const PendingSubmission* PendingSubmissions::Find(std::string_view request_id) const {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const PendingSubmission& p) { return p.request_id == request_id; });
    return found == entries_.end() ? nullptr : &*found;
}

bool PendingSubmissions::Add(PendingSubmission pending) {
    if (Find(pending.request_id) || entries_.size() >= kMostPending) return false;
    entries_.push_back(std::move(pending));
    if (Save()) return true;
    entries_.pop_back();
    return false;
}

bool PendingSubmissions::Accept(std::string_view request_id, const std::string& ticket, const std::string& receipt,
                                int64_t submitted_at) {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const PendingSubmission& p) { return p.request_id == request_id; });
    if (found == entries_.end()) return false;
    found->ticket = ticket;
    found->receipt = receipt;
    found->submitted_at = submitted_at;
    return Save();
}

bool PendingSubmissions::Remove(std::string_view request_id) {
    const size_t removed = std::erase_if(entries_, [&](const PendingSubmission& p) { return p.request_id == request_id; });
    return removed > 0 && Save();
}

#ifdef _WIN32
SubmissionLock::SubmissionLock(const fs::path& user_dir) {
    const fs::path path = user_dir / kSubmissionLockFile;
    std::error_code ec;
    fs::create_directories(user_dir, ec);
    if (fs::is_symlink(fs::symlink_status(path, ec))) return;
    // Not shared and deleted on close: a second holder in any process is refused, and a crash leaves nothing behind.
    const HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                                      FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (handle != INVALID_HANDLE_VALUE) handle_ = handle;
}

SubmissionLock::~SubmissionLock() {
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
}
#else
SubmissionLock::SubmissionLock(const fs::path& user_dir) {
    const fs::path path = user_dir / kSubmissionLockFile;
    std::error_code ec;
    fs::create_directories(user_dir, ec);
    // As the AppImage journal: the holder unlinks the file before unlocking, so a lock counts only while the path names it.
    for (int attempt = 0; attempt < 8; ++attempt) {
        const int descriptor = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (descriptor < 0) return;
        if (flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
            close(descriptor);
            return;
        }
        struct stat locked {}, named {};
        if (fstat(descriptor, &locked) == 0 && lstat(path.c_str(), &named) == 0 && locked.st_dev == named.st_dev &&
            locked.st_ino == named.st_ino) {
            handle_ = reinterpret_cast<void*>(intptr_t(descriptor) + 1);
            path_ = path;
            return;
        }
        close(descriptor);
    }
}

SubmissionLock::~SubmissionLock() {
    if (!handle_) return;
    unlink(path_.c_str());
    close(int(reinterpret_cast<intptr_t>(handle_) - 1));
}
#endif

} // namespace cfb
