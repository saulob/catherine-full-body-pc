#include "incident_report.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <system_error>
#include <thread>

#include "build_diagnostics.h"
#include "crypto.h"
#include "localization/ui_text.h"
#include "net/online_config.h"
#include "session_diagnostics.h"
#include "trg/download.h"
#include "trg/platform.h"
#include "utf8.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace cfb {
namespace fs = std::filesystem;
namespace {

constexpr size_t kLogsLookedAt = 200;
// Larger logs are read as their start and their end: what a report keeps is far smaller.
constexpr uintmax_t kMostReadBytes = 16ull << 20;
constexpr uintmax_t kReadHeadBytes = 2ull << 20;
constexpr uintmax_t kReadTailBytes = 6ull << 20;
constexpr size_t kMarkerRoom = 96;
constexpr int kRepeatPauseMs = 1000;
constexpr int kDumpRetryPauseMs = 500;
constexpr size_t kMostAnswerBytes = 512 * 1024;
constexpr char kIncidentPath[] = "/v1/incident";
constexpr char kServicePath[] = "/v1/service";
constexpr char kDumpPath[] = "/v1/incident/dump";
// "DI", version 2, crash dump bytes: server/online/src/reports/incidents.js DUMP_FRAME.
constexpr unsigned char kDumpFrameHeader[] = {0x44, 0x49, 2, 1};

constexpr std::string_view kGameStartMark = "Launcher: closed, starting the game";
constexpr std::string_view kLauncherClosedMark = "Launcher: closed";
constexpr std::string_view kMetadataOnlyMark = "the package's file system cannot be read";

constexpr char kDescriptionKey[] = "description";
constexpr char kLogTextKey[] = "log_text";

struct FieldName {
    std::string_view key;
    std::string_view label;
};
constexpr FieldName kFieldNames[] = {
    {kDescriptionKey, "Description"},
    {"launcher_version", "Launcher version"},
    {"game_build", "Game build"},
    {"game_version", "Game version"},
    {"title_id", "TITLE_ID"},
    {"operating_system", "Operating system"},
    {"log_file", "Log file"},
    {"log_clipped", "Log shortened to fit"},
    {kLogTextKey, "Log after privacy filtering"},
};

constexpr const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

bool IsTicket(std::string_view text) {
    constexpr std::string_view kAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    return text.size() == 10 && text.starts_with("CFB-") &&
           std::all_of(text.begin() + 4, text.end(), [&](char c) { return kAlphabet.find(c) != std::string_view::npos; });
}

bool IsLowerHex(std::string_view text, size_t size) {
    return text.size() == size && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string Hex(const uint8_t* data, size_t size) {
    constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < size; ++i) {
        out += kDigits[data[i] >> 4];
        out += kDigits[data[i] & 15];
    }
    return out;
}

std::time_t SystemTimeOf(fs::file_time_type written) {
    const auto system = std::chrono::system_clock::now() +
                        std::chrono::duration_cast<std::chrono::system_clock::duration>(written - fs::file_time_type::clock::now());
    return std::chrono::system_clock::to_time_t(system);
}

bool IsRunningLog(const fs::path& file, const fs::path& running_log) {
    std::error_code ec;
    return !running_log.empty() && (file == running_log || fs::equivalent(file, running_log, ec));
}

struct Candidate {
    SessionLog log;
    unsigned number = 0;
    bool running = false;
};

std::vector<Candidate> LogCandidates(const fs::path& folder, const fs::path& running_log) {
    std::vector<Candidate> found;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry;
        const std::string name = Utf8(it->path().filename());
        const std::optional<unsigned> number = SessionLogNumber(name);
        if (!number || it->is_symlink(entry) || !it->is_regular_file(entry)) continue;
        SessionLog log{it->path(), name, fs::last_write_time(it->path(), entry), fs::file_size(it->path(), entry), true};
        const bool running = IsRunningLog(it->path(), running_log);
        if (entry || (log.bytes == 0 && !running)) continue;
        found.push_back({std::move(log), *number, running});
    }
    std::sort(found.begin(), found.end(), [](const Candidate& a, const Candidate& b) {
        if (a.running != b.running) return a.running;
        return a.number > b.number;
    });
    return found;
}

std::string TrimmedDescription(std::string_view text) {
    constexpr std::string_view kSpace = " \t\r\n";
    const size_t first = text.find_first_not_of(kSpace);
    if (first == std::string_view::npos) return {};
    return std::string(text.substr(first, text.find_last_not_of(kSpace) - first + 1));
}

std::string ReadPart(std::ifstream& in, uintmax_t offset, uintmax_t size) {
    std::string text(size_t(size), '\0');
    in.clear();
    in.seekg(std::streamoff(offset));
    in.read(text.data(), std::streamsize(size));
    text.resize(size_t(std::max<std::streamsize>(in.gcount(), 0)));
    return text;
}

// The whole log, or its start and end with a line saying what was not read.
std::optional<std::string> ReadLog(const fs::path& path, bool& shortened) {
    shortened = false;
    std::error_code ec;
    const uintmax_t size = fs::file_size(path, ec);
    std::ifstream in(path, std::ios::binary);
    if (ec || !in) return std::nullopt;
    if (size <= kMostReadBytes) return ReadPart(in, 0, size);
    shortened = true;
    std::string head = ReadPart(in, 0, kReadHeadBytes);
    head.erase(head.rfind('\n') == std::string::npos ? head.size() : head.rfind('\n') + 1);
    std::string tail = ReadPart(in, size - kReadTailBytes, kReadTailBytes);
    const size_t line = tail.find('\n');
    tail.erase(0, line == std::string::npos ? 0 : line + 1);
    const uintmax_t skipped = size - head.size() - tail.size();
    return head + "[... " + std::to_string(skipped) + " bytes of the middle of this log were not read for the report ...]\n" + tail;
}

std::vector<std::string_view> SplitLines(std::string_view text) {
    std::vector<std::string_view> lines;
    size_t start = 0;
    while (start < text.size()) {
        const size_t end = std::min(text.find('\n', start), text.size());
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

std::string OmittedLine(size_t count) {
    return "[... " + std::to_string(count) + (count == 1 ? " line" : " lines") + " left out here to fit the report ...]";
}

class LineBudget {
public:
    LineBudget(const std::vector<std::string_view>& lines, size_t budget) : lines_(lines), keep_(lines.size(), false), left_(budget) {}

    // True when the line was kept: it fits after room for the omission lines.
    bool Keep(size_t index) {
        if (keep_[index]) return true;
        const size_t cost = lines_[index].size() + 1;
        if (cost > left_) return false;
        keep_[index] = true;
        left_ -= cost;
        return true;
    }
    size_t left() const { return left_; }

    std::string Assemble(bool trailing_newline) const {
        std::string out;
        size_t omitted = 0;
        for (size_t i = 0; i <= lines_.size(); ++i) {
            if (i < lines_.size() && !keep_[i]) {
                ++omitted;
                continue;
            }
            if (omitted) out += OmittedLine(omitted) + "\n";
            omitted = 0;
            if (i < lines_.size()) out += std::string(lines_[i]) + "\n";
        }
        if (!trailing_newline && !out.empty()) out.pop_back();
        return out;
    }

private:
    const std::vector<std::string_view>& lines_;
    std::vector<bool> keep_;
    size_t left_;
};

struct Block {
    size_t begin = 0, summary = 0, end = 0;
};

// The last complete unsupported-build diagnostics block.
std::optional<Block> LastDiagnosticsBlock(const std::vector<std::string_view>& lines) {
    for (size_t i = lines.size(); i-- > 0;) {
        if (lines[i] != kDiagnosticsBegin) continue;
        for (size_t j = i + 1; j < lines.size(); ++j) {
            if (lines[j] == kDiagnosticsBegin) break;
            if (lines[j] != kDiagnosticsEnd) continue;
            Block block{i, j, j};
            for (size_t k = i; k < j; ++k) {
                if (lines[k] == "[SUMMARY]") block.summary = k;
            }
            return block;
        }
    }
    return std::nullopt;
}

#ifdef _WIN32
std::string WindowsVersionText() {
    // GetVersionEx answers with the version the manifest declares, not the running one.
    using GetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto get_version = ntdll ? reinterpret_cast<GetVersion>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion"))) : nullptr;
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (!get_version || get_version(&version) != 0) return "Windows";
    constexpr DWORD kFirstWindows11Build = 22000;
    const char* name = version.dwMajorVersion == 10 ? (version.dwBuildNumber >= kFirstWindows11Build ? "Windows 11" : "Windows 10")
                                                    : "Windows";
    return std::string(name) + " (build " + std::to_string(version.dwBuildNumber) + ")";
}
#endif

bool Pause(trg::Task* task, int milliseconds) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (std::chrono::steady_clock::now() < until) {
        if (task && task->cancelled()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return !(task && task->cancelled());
}

// The service may have taken a request that got no answer: sending the same request id again is the safe way to learn.
bool MayHaveArrived(const std::string& code) {
    return code == "unreachable" || code == "timeout" || code == "service_unavailable" || code == "malformed_reply";
}

Json Claim(const std::string& op, const std::string& ticket, const std::string& receipt) {
    Json body = Json::Object();
    body.set("op", op);
    body.set("proto", kReportProtocol);
    body.set("ticket", ticket);
    body.set("receipt", receipt);
    return body;
}

ReportPackage SentReportOf(const Json& report) {
    ReportPackage package;
    for (const FieldName& name : kFieldNames) package.fields.push_back({name.key, name.label, report[name.key].as_string()});
    return package;
}

} // namespace

std::vector<ReportLog> FindReportLogs(const fs::path& folder, const fs::path& running_log, size_t most) {
    std::vector<ReportLog> logs;
    std::vector<Candidate> candidates = LogCandidates(folder, running_log);
    if (candidates.size() > kLogsLookedAt) candidates.resize(kLogsLookedAt);
    bool last_gameplay = false;
    for (const Candidate& candidate : candidates) {
        if (logs.size() == most) break;
        ReportLog log;
        log.session = ReadPreviousSession(candidate.log);
        const std::string text = ReadSessionText(candidate.log.path).value_or(std::string());
        const auto holds = [&](std::string_view mark) { return text.find(mark) != std::string::npos; };
        log.running = candidate.running;
        log.written = SystemTimeOf(candidate.log.written);
        log.started_game = holds(kGameStartMark);
        log.diagnostics = holds(kDiagnosticsBegin);
        log.partial_diagnostics = log.diagnostics && holds(kMetadataOnlyMark);
        const bool closed_in_launcher = holds(kLauncherClosedMark) && !log.started_game;
        if (!log.running && closed_in_launcher && !log.diagnostics && !log.Crashed()) continue;
        if (log.running) {
            log.role = LogRole::kCurrentSession;
        } else if (log.session.diagnostics.reached_guest) {
            log.role = std::exchange(last_gameplay, true) ? LogRole::kGameplay : LogRole::kLastGameplay;
        } else if (!log.started_game) {
            log.role = LogRole::kLauncherOnly;
        }
        logs.push_back(std::move(log));
    }
    return logs;
}

size_t DefaultReportLog(const std::vector<ReportLog>& logs) {
    const auto chosen = std::find_if(logs.begin(), logs.end(), [](const ReportLog& log) {
        return !log.running && (log.Crashed() || log.started_game);
    });
    if (chosen != logs.end()) return size_t(chosen - logs.begin());
    const auto earlier = std::find_if(logs.begin(), logs.end(), [](const ReportLog& log) { return !log.running; });
    return earlier == logs.end() ? 0 : size_t(earlier - logs.begin());
}

std::optional<size_t> DiagnosticsLog(const std::vector<ReportLog>& logs) {
    const auto found = std::find_if(logs.begin(), logs.end(), [](const ReportLog& log) { return log.diagnostics; });
    return found == logs.end() ? std::nullopt : std::optional<size_t>(size_t(found - logs.begin()));
}

bool DefaultAttachCrashReport(const ReportLog& log) { return log.CanAttachDump(); }

const char* LogRoleText(LogRole role) {
    switch (role) {
    case LogRole::kCurrentSession: return "Current session";
    case LogRole::kLastGameplay: return "Last gameplay";
    case LogRole::kGameplay: return "Gameplay session";
    case LogRole::kLauncherOnly: return "Launcher only";
    case LogRole::kNone: break;
    }
    return nullptr;
}

std::string LogDateText(std::time_t written, bool portuguese) {
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &written);
#else
    localtime_r(&written, &local);
#endif
    char text[40];
    if (portuguese) {
        std::snprintf(text, sizeof(text), "%02d/%02d/%04d %02d:%02d", local.tm_mday, local.tm_mon + 1, local.tm_year + 1900,
                      local.tm_hour, local.tm_min);
    } else {
        std::snprintf(text, sizeof(text), "%s %d, %04d %02d:%02d", kMonths[std::clamp(local.tm_mon, 0, 11)], local.tm_mday,
                      local.tm_year + 1900, local.tm_hour, local.tm_min);
    }
    return text;
}

std::string LogDateText(std::time_t written) {
    return LogDateText(written, localization::PortugueseBrazilSelected());
}

size_t BytesOfCharacters(std::string_view text, size_t most) {
    size_t characters = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) continue;
        if (characters == most) return i;
        ++characters;
    }
    return text.size();
}

size_t CountCharacters(std::string_view text) {
    return size_t(std::count_if(text.begin(), text.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

DraftProblem CheckDraft(std::string_view description, bool has_log) {
    if (CountCharacters(TrimmedDescription(description)) < kFewestDescriptionCharacters) return DraftProblem::kDescriptionTooShort;
    return has_log ? DraftProblem::kNone : DraftProblem::kNoLog;
}

std::string OperatingSystemText() {
#ifdef _WIN32
    return WindowsVersionText();
#else
    return "Linux";
#endif
}

const std::string& ReportPackage::Value(std::string_view key) const {
    static const std::string missing;
    const auto found = std::find_if(fields.begin(), fields.end(), [&](const ReportField& field) { return field.key == key; });
    return found == fields.end() ? missing : found->value;
}

std::string FitReportLog(std::string_view scrubbed, size_t budget, bool& clipped) {
    clipped = scrubbed.size() > budget;
    if (!clipped) return std::string(scrubbed);
    const std::vector<std::string_view> lines = SplitLines(scrubbed);
    const bool trailing_newline = scrubbed.ends_with('\n');
    // Room for every omission line there can be: before, inside and after the block, and between start and end.
    LineBudget kept(lines, budget > 4 * kMarkerRoom ? budget - 4 * kMarkerRoom : 0);
    const std::optional<Block> block = LastDiagnosticsBlock(lines);
    size_t head_limit = lines.size(), tail_from = 0;
    if (block) {
        head_limit = block->begin;
        tail_from = block->end + 1;
        size_t whole = 0;
        for (size_t i = block->begin; i <= block->end; ++i) whole += lines[i].size() + 1;
        if (whole <= kept.left()) {
            for (size_t i = block->begin; i <= block->end; ++i) kept.Keep(i);
        } else {
            kept.Keep(block->begin);
            kept.Keep(block->end);
            if (block->begin + 1 < block->summary) kept.Keep(block->begin + 1);
            // The summary, last lines first, so its requirements and end always come through.
            for (size_t i = block->end; i-- > block->summary;) {
                if (!kept.Keep(i)) break;
            }
            for (size_t i = block->begin + 2; i < block->summary; ++i) {
                if (!kept.Keep(i)) break;
            }
        }
    }
    size_t head_bytes = 0;
    for (size_t i = 0; i < head_limit; ++i) {
        head_bytes += lines[i].size() + 1;
        if (head_bytes > kReportLogHeadBytes || !kept.Keep(i)) break;
    }
    for (size_t i = lines.size(); i-- > tail_from;) {
        if (!kept.Keep(i)) break;
    }
    std::string text = kept.Assemble(trailing_newline);
    if (text.size() > budget) {
        const size_t line = text.rfind('\n', budget - 1);
        text.erase(line == std::string::npos ? 0 : line + 1);
    }
    return text;
}

std::optional<Json> OnlineDiagnostics(std::string_view log_text) {
    constexpr std::string_view kMarker = "Online session: ";
    const size_t at = log_text.rfind(kMarker);
    if (at == std::string_view::npos) return std::nullopt;
    std::string_view line = log_text.substr(at + kMarker.size());
    line = line.substr(0, line.find('\n'));
    struct Field {
        std::string_view log, key;
        std::vector<std::string_view> values; // empty: an integer
        int64_t most = 0;
    };
    static const Field kFields[] = {
        {"service", "service", {"off", "connecting", "connected", "unavailable"}},
        {"mode", "mode", {"none", "versus_ranked", "versus_casual", "versus_private", "coop", "local"}},
        {"lobby_state", "lobby_state", {"none", "browsing", "waiting", "ready", "in_match", "finished"}},
        {"role", "role", {"none", "host", "client"}},
        {"protocol", "protocol", {}, 65535},
        {"connect_failure", "connect_failure",
         {"none", "lobby_unreachable", "signaling_timeout", "nat", "relay_unavailable", "incompatible", "full", "other"}},
        {"disconnect_reason", "disconnect_reason", {"none", "leave", "timeout", "peer_left", "lobby_lost", "desync", "error"}},
        {"rtt_ms", "rtt_ms", {}, 60000},
        {"packets_sent", "packets_sent", {}, 1000000000},
        {"packets_received", "packets_received", {}, 1000000000},
        {"packets_lost", "packets_lost", {}, 1000000000},
        {"retransmits", "retransmits", {}, 1000000000},
    };
    Json online = Json::Object();
    size_t from = 0;
    while (from < line.size()) {
        const size_t space = line.find(' ', from);
        const std::string_view token = line.substr(from, space == std::string_view::npos ? std::string_view::npos : space - from);
        from = space == std::string_view::npos ? line.size() : space + 1;
        const size_t equals = token.find('=');
        if (equals == std::string_view::npos) continue;
        const std::string_view name = token.substr(0, equals), value = token.substr(equals + 1);
        for (const Field& field : kFields) {
            if (field.log != name) continue;
            if (field.values.empty()) {
                if (value.empty() || value.size() > 10 || value.find_first_not_of("0123456789") != std::string_view::npos) break;
                online.set(field.key, std::min<int64_t>(std::stoll(std::string(value)), field.most));
            } else if (std::find(field.values.begin(), field.values.end(), value) != field.values.end()) {
                online.set(field.key, std::string(value));
            }
            break;
        }
    }
    if (online.members().empty()) return std::nullopt;
    return online;
}

std::optional<ReportPackage> BuildReportPackage(std::string_view description, const ReportLog& log, const ReportFacts& facts,
                                                const PrivateFacts& private_facts, bool attach_crash_dump, std::string* failure) {
    const auto fail = [&](const char* why) {
        if (failure) *failure = why;
        return std::nullopt;
    };
    bool read_shortened = false;
    const std::optional<std::string> raw = ReadLog(log.path(), read_shortened);
    if (!raw) return fail("The selected log could not be read.");
    const std::string scrubbed = ScrubText(*raw, private_facts);
    bool clipped = false;
    std::string text = FitReportLog(scrubbed, kMostReportLogBytes, clipped);
    if (text.find_first_not_of(" \t\n") == std::string::npos) return fail("The selected log is empty.");

    std::string summary = ScrubText(TrimmedDescription(description), private_facts);
    summary.resize(BytesOfCharacters(summary, kMostDescriptionCharacters));
    summary = TrimmedDescription(summary);
    if (summary.empty()) return fail("Describe the problem first.");

    ReportPackage package;
    package.request_id = NewRequestId();
    if (package.request_id.empty()) return fail("The report could not be prepared.");
    std::string values[] = {std::move(summary), facts.launcher_version, facts.game_build, facts.game_version, facts.title_id,
                            facts.operating_system, log.name(), clipped || read_shortened ? "yes" : "no", std::move(text)};
    for (size_t i = 0; i < std::size(kFieldNames); ++i) package.fields.push_back({kFieldNames[i].key, kFieldNames[i].label, std::move(values[i])});
    package.online = OnlineDiagnostics(scrubbed);
    package.attachment_requested = attach_crash_dump;
    if (attach_crash_dump) {
        const CrashReportDraft draft = PrepareCrashReport(log.session, true);
        package.attachment = draft.attachment;
        package.attachment_problem = draft.attachment ? DumpProblem::kNone : draft.attachment_problem;
    }
    return package;
}

std::string ReportPreviewText(const ReportPackage& package) {
    std::string out;
    for (const ReportField& field : package.fields) {
        const std::string label(field.label);
        if (field.key == kDescriptionKey || field.key == kLogTextKey) {
            out += (out.empty() ? "" : "\n") + label + ":\n" + field.value + "\n";
            if (field.key == kDescriptionKey) out += "\n";
        } else {
            out += label + ": " + (field.value.empty() ? "-" : field.value) + "\n";
        }
    }
    if (package.online) {
        out += "Online:";
        for (const auto& [key, value] : package.online->members())
            out += " " + key + "=" + (value.is_string() ? value.as_string() : std::to_string(value.as_int()));
        out += "\n";
    }
    out += "\nCrash report: ";
    if (package.attachment) {
        out += package.attachment->name + " (" + SizeText(package.attachment->bytes) +
               ") will be attached as a separate file. It is not filtered and may contain fragments of process memory and "
               "personal information.\n";
    } else if (package.attachment_requested) {
        out += std::string("not attached: ") + DumpProblemText(package.attachment_problem) + "\n";
    } else {
        out += "not attached\n";
    }
    return out;
}

std::string SentReportText(const ReadAnswer& answer) {
    std::string text = ReportPreviewText(answer.package);
    text.erase(text.rfind("\nCrash report: "));
    text += "\nCrash report: ";
    text += answer.dump_file.empty() ? "none was announced\n" : answer.dump_file + " (" + SizeText(answer.dump_bytes) + ")\n";
    return text;
}

Json ReportRequestBody(const ReportPackage& package) {
    Json body = Json::Object();
    body.set("op", "incident.file");
    body.set("proto", kReportProtocol);
    body.set("request_id", package.request_id);
    for (const ReportField& field : package.fields) body.set(field.key, field.value);
    if (package.attachment) {
        body.set("dump_file", package.attachment->name);
        body.set("dump_bytes", int64_t(package.attachment->bytes));
        body.set("dump_sha256", package.attachment->sha256);
    }
    if (package.online) body.set("online", *package.online);
    return body;
}

TrackedReport TrackedReportOf(const ReportPackage& package, const std::string& ticket, const std::string& receipt,
                              int64_t submitted_at) {
    TrackedReport report;
    report.ticket = ticket;
    report.receipt = receipt;
    report.submitted_at = submitted_at;
    report.status_updated_at = submitted_at;
    report.description = package.Value(kDescriptionKey);
    report.log_file = package.Value("log_file");
    report.launcher_version = package.Value("launcher_version");
    report.game_build = package.Value("game_build");
    report.title_id = package.Value("title_id");
    report.operating_system = package.Value("operating_system");
    if (package.attachment) {
        report.crash = CrashUploadState::kPending;
        report.crash_file = package.attachment->name;
        report.crash_bytes = package.attachment->bytes;
        report.crash_sha256 = package.attachment->sha256;
    }
    return report;
}

bool ValidReportEndpoint(std::string_view endpoint, bool allow_loopback_http) {
    return net::valid_service_url(endpoint, allow_loopback_http) && !net::obsolete_service_url(endpoint);
}

std::string ConfiguredReportEndpoint() {
    const std::string& endpoint = net::configured_service_url();
    return ValidReportEndpoint(endpoint) ? endpoint : std::string();
}

const char* SendOutcomeTitle(SendOutcome outcome) {
    switch (outcome) {
    case SendOutcome::kSent: return "Report sent successfully";
    case SendOutcome::kRecentLimit: return "Too many reports were sent recently";
    case SendOutcome::kDailyLimit: return "Daily report limit reached";
    case SendOutcome::kRateLimited: return "The report service is busy";
    case SendOutcome::kUnreachable: return "Cannot reach the report service";
    case SendOutcome::kTimeout: return "The report service did not answer in time";
    case SendOutcome::kRefused: return "The report was not accepted";
    case SendOutcome::kServiceError: return "The report service could not take the report";
    case SendOutcome::kUnsupportedProtocol: return "This launcher cannot talk to the report service";
    case SendOutcome::kNotConfigured: return "Online bug reports are not available in this build";
    case SendOutcome::kCancelled: return "Sending was cancelled";
    case SendOutcome::kBusy: return "Another launcher window is sending a report";
    case SendOutcome::kDeleted: return "This report is no longer available";
    }
    return "";
}

const char* SendOutcomeAdvice(SendOutcome outcome) {
    switch (outcome) {
    case SendOutcome::kSent: return "";
    case SendOutcome::kRecentLimit:
    case SendOutcome::kDailyLimit:
    case SendOutcome::kRateLimited: return "Please try again later; your text and log choice are kept.";
    case SendOutcome::kUnreachable:
    case SendOutcome::kTimeout:
        return "Check your connection and press Send report again: the same report is sent, and the service never makes it twice.";
    case SendOutcome::kRefused: return "Change the description or choose another log, then preview and send it again.";
    case SendOutcome::kServiceError: return "This is not your fault. Try again in a few minutes; your text is kept.";
    case SendOutcome::kUnsupportedProtocol: return "Update the launcher, then try again.";
    case SendOutcome::kNotConfigured: return "Nothing was sent. Open the logs folder to share the log another way.";
    case SendOutcome::kCancelled: return "Nothing more was sent. Press Send report to try again.";
    case SendOutcome::kBusy: return "Wait for it to finish, then press Send report again.";
    case SendOutcome::kDeleted: return "The developer removed it. It was not sent again; write a new report if the problem remains.";
    }
    return "";
}

ReportPost HttpReportPost(const std::string& endpoint) {
    return [origin = endpoint](const std::string& url, const std::string& body, const std::string& type, int retries, trg::Task* task) {
        trg::HttpOptions options;
        options.user_agent = "CatherineFullBodyPC-Launcher";
        options.connect_timeout_ms = 10000;
        options.receive_timeout_ms = 20000;
        options.total_timeout_ms = 60000;
        options.max_bytes = kMostAnswerBytes;
        options.max_retries = std::clamp(retries, 0, 3);
        options.retry_delay_ms = 500;
        options.max_retry_delay_ms = 4000;
        options.operation = "bug report";
        options.allow_url = [origin](const std::string& candidate) { return candidate.rfind(origin + "/", 0) == 0; };
        options.log = [](const std::string& line) { std::printf("Bug report: %s\n", line.c_str()); };
        trg::HttpReport report;
        options.report = &report;
        HttpAnswer answer;
        if (type.empty()) {
            options.max_redirects = 0;
            answer.error = trg::HttpGet(url, answer.body, task, options);
        } else {
            answer.error = trg::HttpPost(url, body, type, answer.body, task, options);
        }
        answer.status = report.status;
        answer.timed_out = report.timed_out;
        answer.cancelled = report.cancelled;
        answer.delivered = report.reason != "policy" && report.reason != "unsupported";
        return answer;
    };
}

ReportClient::ReportClient(std::string endpoint, ReportPost post, bool allow_loopback_http)
    : post_(std::move(post)), identity_(std::make_shared<Identity>()) {
    if (post_ && ValidReportEndpoint(endpoint, allow_loopback_http)) endpoint_ = std::move(endpoint);
}

namespace {

ReportClient::Reply ReplyOf(const HttpAnswer& answer) {
    if (answer.cancelled) return {"cancelled", {}};
    if (!answer.delivered) return {"refused_locally", {}};
    if (answer.timed_out) return {"timeout", {}};
    if (answer.status == 429) return {"limit", {}};
    if (answer.status == 413) return {"too_large", {}};
    if (answer.status == 415 || answer.status == 400) return {"bad_request", {}};
    if (answer.status == 404 || answer.status == 405) return {"unsupported_protocol", {}};
    if (answer.status >= 500) return {"service_unavailable", {}};
    if (answer.status != 0 && answer.status != 200) return {"http_error", {}};
    if (!answer.error.empty()) return {"unreachable", {}};
    std::optional<Json> body = Json::parse(answer.body);
    if (!body || !body->is_object() || !(*body)["code"].is_string()) return {"malformed_reply", {}};
    if ((*body)["service"].as_string() != kReportService) return {"wrong_service", {}};
    if ((*body)["proto"].as_int() != kReportProtocol) return {"unsupported_protocol", {}};
    return {(*body)["code"].as_string(), std::move(*body)};
}

bool ForgetsIdentity(const std::string& code) {
    return code == "wrong_service" || code == "unsupported_protocol" || code == "malformed_reply" || code == "refused_locally";
}

} // namespace

// The service is asked who it is, with nothing private, before anything private goes to its origin; the answer holds for
// that exact origin until the service answers like something else. This guards against a wrong address, not a hostile
// server: the trust boundary is HTTPS and the configured endpoint.
std::string ReportClient::Verify(trg::Task* task) const {
    if (!configured()) return "not_configured";
    {
        std::lock_guard<std::mutex> lock(identity_->mutex);
        if (identity_->origin == endpoint_) return "ok";
    }
    const Reply reply = ReplyOf(post_(endpoint_ + kServicePath, std::string(), std::string(), 1, task));
    if (reply.code != "ok") {
        std::printf("Bug report: the report service was not confirmed (%s); nothing was sent\n", reply.code.c_str());
        return reply.code;
    }
    bool online = false;
    for (const Json& feature : reply.body["features"].items()) online = online || feature.as_string() == "online";
    std::lock_guard<std::mutex> lock(identity_->mutex);
    identity_->origin = endpoint_;
    identity_->online = online;
    return "ok";
}

bool ReportClient::takes_online() const {
    std::lock_guard<std::mutex> lock(identity_->mutex);
    return identity_->online;
}

void ReportClient::Forget() const {
    std::lock_guard<std::mutex> lock(identity_->mutex);
    identity_->origin.clear();
}

bool ReportClient::verified() const {
    std::lock_guard<std::mutex> lock(identity_->mutex);
    return configured() && identity_->origin == endpoint_;
}

ReportClient::Reply ReportClient::Call(const Json& request, int retries, trg::Task* task) const {
    if (const std::string verified = Verify(task); verified != "ok") return {verified, {}};
    // A service from before the online diagnostics refuses any field it does not know.
    std::string text = request.dump();
    if (request.has("online") && !takes_online()) {
        Json without = Json::Object();
        for (const auto& [key, value] : request.members())
            if (key != "online") without.set(key, value);
        text = without.dump();
    }
    Reply reply = ReplyOf(post_(endpoint_ + kIncidentPath, text, "application/json", retries, task));
    if (ForgetsIdentity(reply.code)) Forget();
    return reply;
}

ReportClient::Reply ReportClient::Chunk(const std::string& ticket, const std::string& receipt, uint64_t offset, const std::string& data,
                                        trg::Task* task) const {
    if (const std::string verified = Verify(task); verified != "ok") return {verified, {}};
    // The same bytes at the same offset are accepted again, so a chunk is safe to repeat.
    Reply reply = ReplyOf(post_(endpoint_ + kDumpPath, DumpFrame(ticket, receipt, offset, data), "application/octet-stream", 1, task));
    if (ForgetsIdentity(reply.code)) Forget();
    return reply;
}

SendOutcome SendOutcomeOf(const std::string& code) {
    if (code == "ok") return SendOutcome::kSent;
    if (code == "incident_hourly_limit") return SendOutcome::kRecentLimit;
    if (code == "incident_daily_limit") return SendOutcome::kDailyLimit;
    if (code == "limit") return SendOutcome::kRateLimited;
    if (code == "bad_request" || code == "too_large") return SendOutcome::kRefused;
    if (code == "unreachable") return SendOutcome::kUnreachable;
    if (code == "timeout") return SendOutcome::kTimeout;
    if (code == "cancelled") return SendOutcome::kCancelled;
    if (code == "not_configured") return SendOutcome::kNotConfigured;
    if (code == "unsupported_protocol" || code == "unsupported_operation" || code == "refused_locally" || code == "wrong_service") {
        return SendOutcome::kUnsupportedProtocol;
    }
    if (code == "busy") return SendOutcome::kBusy;
    if (code == "report_deleted") return SendOutcome::kDeleted;
    return SendOutcome::kServiceError;
}

SendResult ReportClient::File(const ReportPackage& package, trg::Task* task) const {
    SendResult result = FileBody(ReportRequestBody(package).dump(), task);
    if (result.outcome == SendOutcome::kSent && package.attachment_requested && !package.attachment) result.crash = CrashUpload::kUnavailable;
    return result;
}

SendResult ReportClient::FileBody(const std::string& body, trg::Task* task) const {
    SendResult result;
    const std::optional<Json> parsed = Json::parse(body);
    if (!parsed || (*parsed)["op"].as_string() != "incident.file") {
        result.code = "bad_request";
        result.outcome = SendOutcome::kRefused;
        return result;
    }
    const Json& request = *parsed;
    Reply reply = Call(request, 0, task);
    if (MayHaveArrived(reply.code)) {
        if (Pause(task, kRepeatPauseMs)) {
            std::printf("Bug report: no answer (%s); asking again with the same request\n", reply.code.c_str());
            reply = Call(request, 0, task);
        } else {
            reply = {"cancelled", {}};
        }
    }
    result.code = reply.code;
    result.outcome = SendOutcomeOf(reply.code);
    if (result.outcome != SendOutcome::kSent) {
        std::printf("Bug report: not accepted (%s)\n", reply.code.c_str());
        return result;
    }
    const std::string ticket = reply.body["ticket"].as_string();
    const std::string receipt = reply.body["receipt"].as_string();
    const int64_t submitted_at = reply.body["submitted_at"].as_int();
    if (!IsTicket(ticket) || !IsLowerHex(receipt, 64) || submitted_at <= 0) {
        result.outcome = SendOutcome::kServiceError;
        result.code = "malformed_reply";
        std::printf("Bug report: the answer did not hold a report\n");
        return result;
    }
    result.ticket = ticket;
    result.receipt = receipt;
    result.submitted_at = submitted_at;
    result.repeated = reply.body["replayed"].as_bool();
    std::printf("Bug report: sent as %s%s\n", ticket.c_str(), result.repeated ? " (the service already had this request)" : "");
    if (!request.has("dump_file")) return result;
    const std::string& dump = reply.body["dump"].as_string();
    if (dump == "stored") result.crash = CrashUpload::kUploaded;
    else result.crash = dump == "expected" ? CrashUpload::kFailed : CrashUpload::kUnavailable;
    return result;
}

std::string DumpFrame(const std::string& ticket, const std::string& receipt, uint64_t offset, std::string_view data) {
    std::string frame(reinterpret_cast<const char*>(kDumpFrameHeader), sizeof(kDumpFrameHeader));
    frame += ticket;
    frame += receipt;
    for (int i = 0; i < 8; ++i) frame += char((offset >> (8 * i)) & 0xFF);
    frame += data;
    return frame;
}

namespace {

enum class DumpStep { kDone, kRetry, kStop, kGone };

bool StopsUpload(const std::string& code) {
    return code == "not_found" || code == "no_dump" || code == "conflict" || code == "not_minidump" || code == "bad_chunk" ||
           code == "dump_mismatch" || code == "bad_request" || code == "too_large" || code == "unsupported_protocol" ||
           code == "not_configured" || code == "wrong_service" || code == "refused_locally";
}

} // namespace

CrashUpload ReportClient::UploadDump(const std::string& ticket, const std::string& receipt, const CrashAttachment& dump,
                                     trg::Task* task) const {
    const auto once = [&]() -> DumpStep {
        const Reply begun = Call(Claim("incident.dump", ticket, receipt), 1, task);
        if (begun.code != "ok") return StopsUpload(begun.code) ? DumpStep::kGone : DumpStep::kRetry;
        if (uint64_t(begun.body["bytes"].as_int()) != dump.bytes) return DumpStep::kGone;
        if (begun.body["complete"].as_bool()) return DumpStep::kDone;
        const int64_t stored = begun.body["stored"].as_int();
        if (stored < 0 || uint64_t(stored) > dump.bytes || (uint64_t(stored) % kDumpChunkBytes != 0 && uint64_t(stored) != dump.bytes)) {
            return DumpStep::kStop;
        }
        for (size_t index = size_t(uint64_t(stored) / kDumpChunkBytes); index < dump.chunks; ++index) {
            if (task && task->cancelled()) return DumpStep::kStop;
            const std::optional<std::string> data = ReadDumpChunk(dump, index);
            if (!data) return DumpStep::kGone;
            const uint64_t offset = uint64_t(index) * kDumpChunkBytes;
            const Reply sent = Chunk(ticket, receipt, offset, *data, task);
            if (sent.code != "ok") return StopsUpload(sent.code) ? DumpStep::kGone : DumpStep::kRetry;
            if (uint64_t(sent.body["stored"].as_int()) != offset + data->size() && !sent.body["complete"].as_bool()) return DumpStep::kRetry;
            if (task) task->Progress(int64_t(offset + data->size()), int64_t(dump.bytes));
        }
        const Reply ended = Call(Claim("incident.dump_end", ticket, receipt), 1, task);
        if (ended.code == "ok") return DumpStep::kDone;
        return StopsUpload(ended.code) ? DumpStep::kGone : DumpStep::kRetry;
    };
    for (int attempt = 1; attempt <= kDumpUploadAttempts; ++attempt) {
        if (attempt > 1 && !Pause(task, kDumpRetryPauseMs * attempt)) break;
        const DumpStep step = once();
        if (step == DumpStep::kDone) {
            std::printf("Bug report: crash report %s uploaded for %s\n", dump.name.c_str(), ticket.c_str());
            return CrashUpload::kUploaded;
        }
        if (step == DumpStep::kGone) {
            std::printf("Bug report: crash report %s can no longer be uploaded for %s\n", dump.name.c_str(), ticket.c_str());
            return CrashUpload::kUnavailable;
        }
        if (step == DumpStep::kStop) break;
    }
    std::printf("Bug report: crash report %s was not uploaded for %s\n", dump.name.c_str(), ticket.c_str());
    return CrashUpload::kFailed;
}

std::vector<ReportStatus> ReadReportStatuses(const Json& answer) {
    std::vector<ReportStatus> statuses;
    if (!answer["reports"].is_array()) return statuses;
    for (const Json& entry : answer["reports"].items()) {
        const std::string& feedback = entry["test_feedback"].as_string();
        ReportStatus status{entry["ticket"].as_string(), entry["status"].as_string(), entry["status_updated_at"].as_int(),
                            entry["fixed_version"].as_string(), entry["player_message"].as_string(),
                            feedback == kTestFixed || feedback == kTestNotFixed ? feedback : std::string(),
                            entry["test_feedback_at"].as_int()};
        if (IsTicket(status.ticket) && !status.status.empty()) statuses.push_back(std::move(status));
    }
    return statuses;
}

std::optional<std::vector<ReportStatus>> ReportClient::Statuses(const std::vector<TrackedReport>& reports, trg::Task* task) const {
    Json list = Json::Array();
    for (size_t i = 0; i < std::min(reports.size(), kMostTrackedReports); ++i) {
        Json claim = Json::Object();
        claim.set("ticket", reports[i].ticket);
        claim.set("receipt", reports[i].receipt);
        list.push(std::move(claim));
    }
    Json request = Json::Object();
    request.set("op", "incident.status");
    request.set("proto", kReportProtocol);
    request.set("reports", std::move(list));
    const Reply reply = Call(request, 2, task);
    if (reply.code != "ok" || !reply.body["reports"].is_array()) return std::nullopt;
    return ReadReportStatuses(reply.body);
}

ReadAnswer ReportClient::Read(const TrackedReport& report, trg::Task* task) const {
    const Reply reply = Call(Claim("incident.read", report.ticket, report.receipt), 2, task);
    ReadAnswer answer;
    if (reply.code == "not_found") answer.outcome = ReadOutcome::kNotFound;
    if (reply.code != "ok" || !reply.body["report"].is_object()) return answer;
    answer.outcome = ReadOutcome::kRead;
    answer.package = SentReportOf(reply.body["report"]);
    answer.dump_file = reply.body["report"]["dump_file"].as_string();
    answer.dump_bytes = uint64_t(std::max<int64_t>(0, reply.body["report"]["dump_bytes"].as_int()));
    return answer;
}

FeedbackOutcome FeedbackOutcomeOf(const std::string& code) {
    if (code == "ok") return FeedbackOutcome::kSaved;
    if (code == "stale_request" || code == "already_answered" || code == "not_found") return FeedbackOutcome::kStale;
    if (code == "unreachable" || code == "timeout" || code == "service_unavailable" || code == "cancelled" || code == "busy") {
        return FeedbackOutcome::kUnreachable;
    }
    return FeedbackOutcome::kFailed;
}

FeedbackAnswer ReportClient::Feedback(const TrackedReport& report, std::string_view result, const ReportFacts& facts,
                                      trg::Task* task) const {
    Json request = Claim("incident.feedback", report.ticket, report.receipt);
    request.set("revision", report.status_updated_at);
    request.set("result", std::string(result));
    request.set("launcher_version", facts.launcher_version);
    request.set("game_build", facts.game_build);
    // The first answer to a request is final and the same answer is accepted again: a repeat after a lost answer is safe.
    const Reply reply = Call(request, 2, task);
    FeedbackAnswer answer;
    answer.code = reply.code;
    answer.outcome = FeedbackOutcomeOf(reply.code);
    answer.accepted = reply.body["test_feedback"].as_string();
    answer.answered_at = reply.body["test_feedback_at"].as_int();
    if (answer.outcome == FeedbackOutcome::kSaved && answer.accepted != result) {
        answer.outcome = FeedbackOutcome::kFailed;
        answer.code = "malformed_reply";
    }
    return answer;
}

std::optional<CrashAttachment> ResumeAttachment(const fs::path& logs_dir, const TrackedReport& report) {
    if (report.crash_file.empty() || !IsSessionLogName(report.log_file)) return std::nullopt;
    const fs::path path = logs_dir / PathFromUtf8(report.log_file);
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    if (ec || !fs::is_regular_file(status)) return std::nullopt;
    const SessionLog log{path, report.log_file, fs::last_write_time(path, ec), fs::file_size(path, ec), true};
    if (ec) return std::nullopt;
    const PreviousSession session = ReadPreviousSession(log);
    if (!session.CanAttachDump() || session.dump->name != report.crash_file) return std::nullopt;
    const CrashReportDraft draft = PrepareCrashReport(session, true);
    if (!draft.attachment || draft.attachment->bytes != report.crash_bytes || draft.attachment->sha256 != report.crash_sha256) {
        return std::nullopt;
    }
    return draft.attachment;
}

std::string NewRequestId() {
    uint8_t bytes[16];
    if (!crypto::RandomBytes(bytes, sizeof(bytes))) return {};
    return Hex(bytes, sizeof(bytes));
}

} // namespace cfb
