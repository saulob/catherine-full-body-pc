#include "report_history.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>
#include <utility>

#include "report_json.h"
#include "utf8.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace cfb {
namespace fs = std::filesystem;
namespace {

constexpr int kHistoryVersion = 1;
constexpr size_t kPreviewCharacters = 60;
constexpr int kDamagedNames = 9;

constexpr std::string_view kStatuses[][2] = {
    {"new", "New"},
    {"investigating", "Investigating"},
    {kAwaitingPlayerTest, "Awaiting player test"},
    {"fixed", "Fixed"},
    {"cannot_reproduce", "Cannot reproduce"},
    {"duplicate", "Duplicate"},
    {"not_a_bug", "Not a bug"},
    {"closed", "Closed"},
};

constexpr std::string_view kCrashStates[] = {"none", "pending", "uploaded", "failed", "unavailable"};

bool IsTicket(std::string_view text) {
    constexpr std::string_view kAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    return text.size() == 10 && text.starts_with("CFB-") &&
           std::all_of(text.begin() + 4, text.end(), [&](char c) { return kAlphabet.find(c) != std::string_view::npos; });
}

bool IsReceipt(std::string_view text) {
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string KnownFeedback(std::string_view feedback) {
    return feedback == kTestFixed || feedback == kTestNotFixed ? std::string(feedback) : std::string();
}

CrashUploadState CrashStateOf(std::string_view key) {
    for (size_t i = 0; i < std::size(kCrashStates); ++i) {
        if (kCrashStates[i] == key) return CrashUploadState(i);
    }
    return CrashUploadState::kNone;
}

Json EntryJson(const TrackedReport& report) {
    Json entry = Json::Object();
    entry.set("ticket", report.ticket);
    entry.set("receipt", report.receipt);
    entry.set("submitted_at", report.submitted_at);
    entry.set("description", report.description);
    entry.set("log_file", report.log_file);
    entry.set("launcher_version", report.launcher_version);
    entry.set("game_build", report.game_build);
    entry.set("title_id", report.title_id);
    entry.set("operating_system", report.operating_system);
    entry.set("status", report.status);
    entry.set("status_updated_at", report.status_updated_at);
    entry.set("fixed_version", report.fixed_version);
    entry.set("player_message", report.player_message);
    entry.set("message_revision", report.message_revision);
    entry.set("message_seen_revision", report.message_seen_revision);
    entry.set("test_feedback", report.test_feedback);
    entry.set("test_feedback_revision", report.test_feedback_revision);
    entry.set("test_feedback_at", report.test_feedback_at);
    entry.set("test_launcher_version", report.test_launcher_version);
    entry.set("test_game_build", report.test_game_build);
    entry.set("unseen", report.unseen);
    entry.set("unavailable", report.unavailable);
    entry.set("crash_upload", CrashUploadStateKey(report.crash));
    entry.set("crash_file", report.crash_file);
    entry.set("crash_bytes", int64_t(report.crash_bytes));
    entry.set("crash_sha256", report.crash_sha256);
    return entry;
}

// Missing members read their defaults, so an older file stays readable.
TrackedReport EntryOf(const Json& entry) {
    TrackedReport report;
    report.ticket = entry["ticket"].as_string();
    report.receipt = entry["receipt"].as_string();
    report.submitted_at = entry["submitted_at"].as_int();
    report.description = entry["description"].as_string();
    report.log_file = entry["log_file"].as_string();
    report.launcher_version = entry["launcher_version"].as_string();
    report.game_build = entry["game_build"].as_string();
    report.title_id = entry["title_id"].as_string();
    report.operating_system = entry["operating_system"].as_string();
    report.status = entry["status"].as_string();
    report.status_updated_at = entry["status_updated_at"].as_int();
    report.fixed_version = report.status == "fixed" ? entry["fixed_version"].as_string() : std::string();
    report.player_message = entry["player_message"].as_string();
    report.message_revision = entry["message_revision"].as_int();
    report.message_seen_revision = entry["message_seen_revision"].as_int();
    report.test_feedback = KnownFeedback(entry["test_feedback"].as_string());
    if (!report.test_feedback.empty()) {
        report.test_feedback_revision = entry["test_feedback_revision"].as_int();
        report.test_feedback_at = entry["test_feedback_at"].as_int();
        report.test_launcher_version = entry["test_launcher_version"].as_string();
        report.test_game_build = entry["test_game_build"].as_string();
    }
    report.unseen = entry["unseen"].as_bool();
    report.unavailable = entry["unavailable"].as_bool();
    report.crash = CrashStateOf(entry["crash_upload"].as_string());
    report.crash_file = entry["crash_file"].as_string();
    report.crash_bytes = uint64_t(std::max<int64_t>(0, entry["crash_bytes"].as_int()));
    report.crash_sha256 = entry["crash_sha256"].as_string();
    return report;
}

void NewestFirst(std::vector<TrackedReport>& reports) {
    std::stable_sort(reports.begin(), reports.end(),
                     [](const TrackedReport& a, const TrackedReport& b) { return a.submitted_at > b.submitted_at; });
    if (reports.size() > kMostTrackedReports) reports.resize(kMostTrackedReports);
}

#ifdef _WIN32
// Only the signed-in user may open it: the receipts in it are proof of ownership. Volumes without ACLs keep defaults.
void RestrictToUser(const fs::path& file) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> buffer(size);
    const bool have = size > 0 && GetTokenInformation(token, TokenUser, buffer.data(), size, &size);
    CloseHandle(token);
    if (!have) return;
    EXPLICIT_ACCESS_W access{};
    access.grfAccessPermissions = GENERIC_ALL;
    access.grfAccessMode = SET_ACCESS;
    access.grfInheritance = NO_INHERITANCE;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = static_cast<LPWSTR>(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid);
    PACL acl = nullptr;
    if (SetEntriesInAclW(1, &access, nullptr, &acl) != ERROR_SUCCESS) return;
    std::wstring path = file.wstring();
    SetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
                          nullptr, acl, nullptr);
    LocalFree(acl);
}
#else
void RestrictToUser(const fs::path& file) {
    std::error_code ec;
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write, ec);
}

// Owner-only from creation, never through a link, and on disk before the rename makes it the file.
bool WriteOwnerOnly(const fs::path& file, const std::string& text) {
    const int descriptor = open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor < 0) return false;
    size_t written = 0;
    while (written < text.size()) {
        const ssize_t count = write(descriptor, text.data() + written, text.size() - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        written += size_t(count);
    }
    const bool ok = written == text.size() && fsync(descriptor) == 0;
    return close(descriptor) == 0 && ok;
}
#endif

} // namespace

bool Occupied(const fs::path& path) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    return ec ? ec != std::errc::no_such_file_or_directory : fs::exists(status);
}

// The first unused name: an earlier damaged file is someone's only copy of their reports.
bool SetAsideDamaged(const fs::path& file) {
    for (int n = 1; n <= kDamagedNames; ++n) {
        fs::path damaged = file;
        damaged += n == 1 ? std::string(".damaged") : ".damaged-" + std::to_string(n);
        if (Occupied(damaged)) continue;
        std::error_code ec;
        fs::rename(file, damaged, ec);
        if (ec) break;
        std::printf("Bug report: %s was damaged and kept as %s; it starts empty\n", Utf8(file.filename()).c_str(),
                    Utf8(damaged.filename()).c_str());
        return true;
    }
    std::printf("Bug report: %s is damaged and could not be set aside; it is left as it is\n", Utf8(file.filename()).c_str());
    return false;
}

std::optional<std::string> ReadPrivateFile(const fs::path& file, size_t most_bytes) {
    std::error_code ec;
    const uintmax_t size = fs::file_size(file, ec);
    if (ec) return std::nullopt;
    if (size > most_bytes) return std::string();
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) return std::nullopt;
    return text;
}

bool WritePrivateFile(const fs::path& file, const std::string& text) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    fs::path temporary = file;
    temporary += ".new";
    if (fs::is_symlink(fs::symlink_status(temporary, ec))) return false;
    fs::remove(temporary, ec);
#ifdef _WIN32
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << text;
        out.flush();
        if (!out) {
            out.close();
            fs::remove(temporary, ec);
            return false;
        }
    }
#else
    if (!WriteOwnerOnly(temporary, text)) {
        fs::remove(temporary, ec);
        return false;
    }
#endif
    RestrictToUser(temporary);
    fs::rename(temporary, file, ec);
    if (!ec) return true;
    std::error_code ignored;
    fs::remove(temporary, ignored);
    return false;
}

PlayerTest PlayerTestOf(const TrackedReport& report) {
    if (report.status != kAwaitingPlayerTest) return PlayerTest::kNone;
    if (report.test_feedback_revision != report.status_updated_at) return PlayerTest::kAwaitingAnswer;
    if (report.test_feedback == kTestFixed) return PlayerTest::kConfirmedFixed;
    return report.test_feedback == kTestNotFixed ? PlayerTest::kStillHappening : PlayerTest::kAwaitingAnswer;
}

const char* ReportStatusText(std::string_view status) {
    const auto found = std::find_if(std::begin(kStatuses), std::end(kStatuses), [&](const auto& pair) { return pair[0] == status; });
    return found == std::end(kStatuses) ? nullptr : (*found)[1].data();
}

std::string ReportStatusLine(const TrackedReport& report) {
    if (report.status == "fixed" && !report.fixed_version.empty()) return "Fixed in version " + report.fixed_version;
    const char* text = ReportStatusText(report.status);
    return text ? text : report.status;
}

std::string ReportPreview(std::string_view description) {
    size_t bytes = 0, characters = 0;
    while (bytes < description.size() && characters < kPreviewCharacters) {
        ++bytes;
        while (bytes < description.size() && (static_cast<unsigned char>(description[bytes]) & 0xC0) == 0x80) ++bytes;
        ++characters;
    }
    std::string line(description.substr(0, bytes));
    std::replace(line.begin(), line.end(), '\n', ' ');
    std::replace(line.begin(), line.end(), '\t', ' ');
    return bytes < description.size() ? line + "..." : line;
}

const char* CrashUploadStateKey(CrashUploadState state) { return kCrashStates[size_t(state)].data(); }

void ReportHistory::Load() {
    reports_.clear();
    read_only_ = false;
    if (!Occupied(file_)) return;
    const std::optional<std::string> text = ReadPrivateFile(file_);
    if (!text) {
        read_only_ = true;
        std::printf("Bug report: %s could not be read; My reports will not be saved this session\n", Utf8(file_.filename()).c_str());
        return;
    }
    const std::optional<Json> root = Json::parse(*text);
    if (!root || !root->is_object() || !(*root)["reports"].is_array()) {
        read_only_ = !SetAsideDamaged(file_);
        return;
    }
    for (const Json& entry : (*root)["reports"].items()) {
        TrackedReport report = EntryOf(entry);
        if (IsTicket(report.ticket) && IsReceipt(report.receipt) && !report.status.empty() && !Find(report.ticket)) {
            reports_.push_back(std::move(report));
        }
    }
    NewestFirst(reports_);
}

bool ReportHistory::Save() const {
    if (read_only_) return false;
    Json list = Json::Array();
    for (const TrackedReport& report : reports_) list.push(EntryJson(report));
    Json root = Json::Object();
    root.set("version", kHistoryVersion);
    root.set("reports", std::move(list));
    return WritePrivateFile(file_, root.dump());
}

const TrackedReport* ReportHistory::Find(std::string_view ticket) const {
    const auto found = std::find_if(reports_.begin(), reports_.end(), [&](const TrackedReport& r) { return r.ticket == ticket; });
    return found == reports_.end() ? nullptr : &*found;
}

TrackedReport* ReportHistory::FindMutable(std::string_view ticket) { return const_cast<TrackedReport*>(Find(ticket)); }

bool ReportHistory::HasUnseen() const {
    return std::any_of(reports_.begin(), reports_.end(), [](const TrackedReport& report) { return report.unseen; });
}

bool ReportHistory::HasUnseenMessage() const {
    return std::any_of(reports_.begin(), reports_.end(), [](const TrackedReport& report) { return report.MessageUnseen(); });
}

std::string ReportHistory::NextUnseen() const {
    const TrackedReport* best = nullptr;
    for (const TrackedReport& report : reports_) {
        if (!report.unseen && !report.MessageUnseen()) continue;
        const bool better = !best || (report.MessageUnseen() && !best->MessageUnseen()) ||
                            (report.MessageUnseen() == best->MessageUnseen() && report.status_updated_at > best->status_updated_at);
        if (better) best = &report;
    }
    return best ? best->ticket : std::string();
}

std::vector<std::string> ReportHistory::Receipts() const {
    std::vector<std::string> receipts;
    for (const TrackedReport& report : reports_) receipts.push_back(report.receipt);
    return receipts;
}

bool ReportHistory::Add(TrackedReport report) {
    Remove(report.ticket);
    reports_.push_back(std::move(report));
    NewestFirst(reports_);
    return Save();
}

bool ReportHistory::Apply(const std::vector<ReportStatus>& statuses, const std::vector<std::string>& asked) {
    bool changed = false;
    for (const ReportStatus& status : statuses) {
        TrackedReport* found = FindMutable(status.ticket);
        if (!found || status.status.empty()) continue;
        if (std::exchange(found->unavailable, false)) changed = true;
        const std::string feedback = KnownFeedback(status.test_feedback);
        if (status.status == kAwaitingPlayerTest && !feedback.empty() &&
            (found->test_feedback != feedback || found->test_feedback_revision != status.updated_at)) {
            found->test_feedback = feedback;
            found->test_feedback_revision = status.updated_at;
            found->test_feedback_at = status.test_feedback_at;
            changed = true;
        }
        const std::string fixed = status.status == "fixed" ? status.fixed_version : std::string();
        if (found->status == status.status && found->status_updated_at == status.updated_at && found->fixed_version == fixed &&
            found->player_message == status.player_message) {
            continue;
        }
        if (found->player_message != status.player_message) {
            found->message_revision = status.player_message.empty() ? 0 : status.updated_at;
            if (status.player_message.empty()) found->message_seen_revision = 0;
        }
        found->status = status.status;
        found->status_updated_at = status.updated_at;
        found->fixed_version = fixed;
        found->player_message = status.player_message;
        found->unseen = true;
        changed = true;
    }
    for (const std::string& ticket : asked) {
        const bool answered = std::any_of(statuses.begin(), statuses.end(), [&](const ReportStatus& s) { return s.ticket == ticket; });
        TrackedReport* found = FindMutable(ticket);
        if (answered || !found || found->unavailable) continue;
        found->unavailable = true;
        changed = true;
    }
    return changed;
}

bool ReportHistory::MarkSeen(std::string_view ticket) {
    TrackedReport* found = FindMutable(ticket);
    if (!found || (!found->unseen && !found->MessageUnseen())) return false;
    found->unseen = false;
    found->message_seen_revision = found->message_revision;
    return true;
}

bool ReportHistory::RecordTestFeedback(std::string_view ticket, int64_t revision, std::string_view result, int64_t answered_at,
                                       std::string_view launcher_version, std::string_view game_build) {
    const std::string feedback = KnownFeedback(result);
    TrackedReport* found = FindMutable(ticket);
    if (feedback.empty() || !found || found->status != kAwaitingPlayerTest || found->status_updated_at != revision) return false;
    found->test_feedback = feedback;
    found->test_feedback_revision = revision;
    found->test_feedback_at = answered_at;
    found->test_launcher_version = std::string(launcher_version);
    found->test_game_build = std::string(game_build);
    return true;
}

bool ReportHistory::SetCrashState(std::string_view ticket, CrashUploadState state) {
    TrackedReport* found = FindMutable(ticket);
    if (!found || found->crash == state) return false;
    found->crash = state;
    return true;
}

bool ReportHistory::Remove(std::string_view ticket) {
    return std::erase_if(reports_, [&](const TrackedReport& r) { return r.ticket == ticket; }) > 0;
}

} // namespace cfb
