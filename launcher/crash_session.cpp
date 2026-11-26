#include "crash_session.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>

#include "crash_dump.h"
#include "crypto.h"
#include "utf8.h"

namespace cfb {
namespace fs = std::filesystem;
namespace {

constexpr std::string_view kLogPrefix = "catherine_full_body_";
constexpr std::string_view kLogSuffix = ".log";
constexpr std::string_view kDumpSuffix = ".dmp";
constexpr size_t kFewestLogDigits = 3, kMostLogDigits = 10;
constexpr char kMinidumpSignature[] = {'M', 'D', 'M', 'P'};
// MINIDUMP_HEADER (32 bytes) and MINIDUMP_DIRECTORY entries (12 bytes) of dbghelp's format.
constexpr size_t kMinidumpHeaderBytes = 32, kMinidumpEntryBytes = 12;
constexpr uint32_t kMinidumpVersion = 0xA793;
constexpr uint32_t kMostMinidumpStreams = 1024;
constexpr uint32_t kCommentStreamA = 10;
constexpr uint32_t kMostCommentBytes = 2048;

uint32_t LittleEndian32(const char* bytes) {
    const auto* b = reinterpret_cast<const unsigned char*>(bytes);
    return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
}

int64_t UnixSeconds(fs::file_time_type time) {
    const auto system = std::chrono::file_clock::to_sys(time);
    return std::chrono::duration_cast<std::chrono::seconds>(system.time_since_epoch()).count();
}

bool WithinPairing(fs::file_time_type a, fs::file_time_type b) {
    const auto apart = a > b ? a - b : b - a;
    return apart <= std::chrono::seconds(kDumpPairingSeconds);
}

struct MinidumpFacts {
    int64_t written = 0;
    std::string comment;
};

// The header and stream directory: a minidump cut short, or still being written, has streams past its end.
DumpProblem ReadMinidump(const fs::path& file, uintmax_t size, MinidumpFacts& facts) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return DumpProblem::kUnreadable;
    char header[kMinidumpHeaderBytes];
    if (!in.read(header, sizeof(header)) || !std::equal(std::begin(kMinidumpSignature), std::end(kMinidumpSignature), header) ||
        (LittleEndian32(header + 4) & 0xFFFF) != kMinidumpVersion) {
        return DumpProblem::kNotADump;
    }
    const uint32_t streams = LittleEndian32(header + 8), directory = LittleEndian32(header + 12);
    facts.written = LittleEndian32(header + 20);
    if (streams == 0 || streams > kMostMinidumpStreams) return DumpProblem::kNotADump;
    if (uintmax_t(directory) + uintmax_t(streams) * kMinidumpEntryBytes > size) return DumpProblem::kIncomplete;
    std::string entries(size_t(streams) * kMinidumpEntryBytes, '\0');
    in.seekg(std::streamoff(directory));
    if (!in.read(entries.data(), std::streamsize(entries.size()))) return DumpProblem::kIncomplete;
    uint32_t comment_rva = 0, comment_size = 0;
    for (size_t at = 0; at < entries.size(); at += kMinidumpEntryBytes) {
        const uint32_t type = LittleEndian32(entries.data() + at), data_size = LittleEndian32(entries.data() + at + 4),
                       rva = LittleEndian32(entries.data() + at + 8);
        if (data_size && uintmax_t(rva) + data_size > size) return DumpProblem::kIncomplete;
        if (type == kCommentStreamA && !comment_size) {
            comment_rva = rva;
            comment_size = std::min(data_size, kMostCommentBytes);
        }
    }
    if (comment_size) {
        facts.comment.assign(comment_size, '\0');
        in.seekg(std::streamoff(comment_rva));
        if (!in.read(facts.comment.data(), std::streamsize(comment_size))) return DumpProblem::kIncomplete;
        facts.comment.resize(facts.comment.find('\0') == std::string::npos ? comment_size : facts.comment.find('\0'));
    }
    return DumpProblem::kNone;
}

DumpProblem CheckDumpContent(const fs::path& file, uintmax_t& size, MinidumpFacts& facts) {
    std::error_code ec;
    size = fs::file_size(file, ec);
    if (ec) return DumpProblem::kUnreadable;
    if (size == 0) return DumpProblem::kEmpty;
    if (size > kMostDumpBytes) return DumpProblem::kTooLarge;
    if (size < kFewestDumpBytes) return DumpProblem::kNotADump;
    return ReadMinidump(file, size, facts);
}

// The crash handler's comment: "... process <pid>, exception ... on thread ..., log <log name>".
bool NamesExecution(std::string_view comment, uint64_t process_id, std::string_view log_name) {
    constexpr std::string_view kPrefix = CFB_CRASH_DUMP_COMMENT_PREFIX, kLogMark = CFB_CRASH_DUMP_LOG_MARK;
    if (!comment.starts_with(kPrefix)) return false;
    const std::string_view rest = comment.substr(kPrefix.size());
    uint64_t process = 0;
    const auto [end, error] = std::from_chars(rest.data(), rest.data() + rest.size(), process);
    if (error != std::errc{} || end == rest.data() || *end != ',') return false;
    const size_t mark = comment.rfind(kLogMark);
    return process == process_id && mark != std::string_view::npos && comment.substr(mark + kLogMark.size()) == log_name;
}

// A dump that exists for this log, whether or not it can be attached.
bool BelongsToTheLog(DumpProblem problem) {
    return problem == DumpProblem::kNone || problem == DumpProblem::kNotAFile || problem == DumpProblem::kUnreadable ||
           problem == DumpProblem::kEmpty || problem == DumpProblem::kTooLarge || problem == DumpProblem::kNotADump ||
           problem == DumpProblem::kIncomplete;
}

std::string ReadPart(std::ifstream& in, uintmax_t offset, size_t size) {
    std::string text(size, '\0');
    in.clear();
    in.seekg(std::streamoff(offset));
    in.read(text.data(), std::streamsize(size));
    text.resize(size_t(std::max<std::streamsize>(in.gcount(), 0)));
    return text;
}

std::optional<SessionLog> SessionLogAt(const fs::path& path) {
    const std::string name = Utf8(path.filename());
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    if (ec || !IsSessionLogName(name) || !fs::is_regular_file(status)) return std::nullopt;
    SessionLog log;
    log.path = path;
    log.name = name;
    log.written = fs::last_write_time(path, ec);
    if (ec) return std::nullopt;
    log.bytes = fs::file_size(path, ec);
    if (ec) return std::nullopt;
    return log;
}

std::optional<fs::path> NewestNumberedLog(const fs::path& folder, const fs::path& running_log) {
    std::optional<fs::path> newest;
    unsigned newest_number = 0;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::optional<unsigned> number = SessionLogNumber(Utf8(it->path().filename()));
        std::error_code entry;
        if (!number || it->is_symlink(entry) || !it->is_regular_file(entry)) continue;
        if (!running_log.empty() && fs::equivalent(it->path(), running_log, entry)) continue;
        if (!newest || *number > newest_number) {
            newest = it->path();
            newest_number = *number;
        }
    }
    return newest;
}

} // namespace

const char* DumpProblemText(DumpProblem problem) {
    switch (problem) {
    case DumpProblem::kNone: return "can be attached";
    case DumpProblem::kMissing: return "no minidump";
    case DumpProblem::kNotThisLog: return "belongs to another log";
    case DumpProblem::kNotAFile: return "not a regular file";
    case DumpProblem::kUnreadable: return "cannot be read";
    case DumpProblem::kEmpty: return "empty";
    case DumpProblem::kTooLarge: return "too large";
    case DumpProblem::kNotADump: return "not a minidump";
    case DumpProblem::kIncomplete: return "incomplete";
    case DumpProblem::kStale: return "written at another time";
    case DumpProblem::kOtherExecution: return "written by another execution";
    case DumpProblem::kChanged: return "changed since it was checked";
    }
    return "unknown";
}

bool IsSessionLogName(std::string_view name) { return SessionLogNumber(name).has_value(); }

std::optional<unsigned> SessionLogNumber(std::string_view name) {
    if (!name.starts_with(kLogPrefix) || !name.ends_with(kLogSuffix)) return std::nullopt;
    name.remove_prefix(kLogPrefix.size());
    name.remove_suffix(kLogSuffix.size());
    if (name.size() < kFewestLogDigits || name.size() > kMostLogDigits ||
        !std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return std::nullopt;
    }
    unsigned number = 0;
    const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), number);
    if (error != std::errc{} || end != name.data() + name.size()) return std::nullopt;
    return number;
}

std::string SessionLogName(unsigned number) {
    char name[64];
    std::snprintf(name, sizeof(name), "catherine_full_body_%03u.log", number);
    return name;
}

std::vector<std::string> DumpNamesOf(std::string_view log_name) {
    if (!IsSessionLogName(log_name)) return {};
    const std::string stem(log_name.substr(0, log_name.size() - kLogSuffix.size()));
    std::vector<std::string> names{stem + std::string(kDumpSuffix)};
    for (int attempt = 2; attempt < CFB_CRASH_DUMP_ATTEMPTS; ++attempt) {
        names.push_back(stem + "_" + std::to_string(attempt) + std::string(kDumpSuffix));
    }
    return names;
}

DumpProblem CheckCrashDump(const SessionLog& log, std::optional<uint64_t> process_id, const fs::path& dump) {
    const std::vector<std::string> names = DumpNamesOf(log.name);
    if (std::find(names.begin(), names.end(), Utf8(dump.filename())) == names.end()) return DumpProblem::kNotThisLog;
    if (dump.lexically_normal().parent_path() != log.path.lexically_normal().parent_path()) return DumpProblem::kNotThisLog;
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(dump, ec);
    if (ec || !fs::exists(status)) return DumpProblem::kMissing;
    if (!fs::is_regular_file(status)) return DumpProblem::kNotAFile;
    const fs::file_time_type written = fs::last_write_time(dump, ec);
    if (ec) return DumpProblem::kUnreadable;
    if (!WithinPairing(written, log.written)) return DumpProblem::kStale;
    uintmax_t size = 0;
    MinidumpFacts facts;
    if (const DumpProblem problem = CheckDumpContent(dump, size, facts); problem != DumpProblem::kNone) return problem;
    const int64_t apart = facts.written - UnixSeconds(log.written);
    if (apart > kDumpPairingSeconds || apart < -kDumpPairingSeconds) return DumpProblem::kStale;
    if (!process_id || !NamesExecution(facts.comment, *process_id, log.name)) return DumpProblem::kOtherExecution;
    return DumpProblem::kNone;
}

DumpProblem RecheckCrashDump(const CrashDump& dump) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(dump.path, ec);
    if (ec || !fs::exists(status)) return DumpProblem::kMissing;
    if (!fs::is_regular_file(status)) return DumpProblem::kNotAFile;
    const fs::file_time_type written = fs::last_write_time(dump.path, ec);
    if (ec) return DumpProblem::kUnreadable;
    uintmax_t size = 0;
    MinidumpFacts facts;
    const DumpProblem problem = CheckDumpContent(dump.path, size, facts);
    if (problem != DumpProblem::kNone) return problem;
    return size == dump.bytes && written == dump.written ? DumpProblem::kNone : DumpProblem::kChanged;
}

std::optional<std::string> ReadSessionText(const fs::path& log) {
    std::ifstream in(log, std::ios::binary);
    std::error_code ec;
    const uintmax_t size = fs::file_size(log, ec);
    if (!in || ec) return std::nullopt;
    if (size <= kSessionHeadBytes + kSessionTailBytes) return ReadPart(in, 0, size_t(size));
    return ReadPart(in, 0, kSessionHeadBytes) + "\n" + ReadPart(in, size - kSessionTailBytes, kSessionTailBytes);
}

PreviousSession ReadPreviousSession(const SessionLog& log) {
    PreviousSession session;
    session.log = log;
    const std::optional<std::string> text = ReadSessionText(log.path);
    session.log.readable = text.has_value();
    session.diagnostics = ClassifySessionLog(text ? *text : std::string());
    for (const std::string& name : DumpNamesOf(log.name)) {
        const fs::path path = log.path.parent_path() / name;
        const DumpProblem problem = CheckCrashDump(log, session.diagnostics.process_id, path);
        if (!BelongsToTheLog(problem)) continue;
        std::error_code ec;
        CrashDump dump{path, name, fs::file_size(path, ec), fs::last_write_time(path, ec)};
        const bool usable = problem == DumpProblem::kNone, kept_usable = session.dump_problem == DumpProblem::kNone;
        if (session.dump && (kept_usable > usable || (kept_usable == usable && session.dump->written >= dump.written))) continue;
        session.dump = std::move(dump);
        session.dump_problem = problem;
    }
    return session;
}

std::optional<PreviousSession> FindPreviousSession(const fs::path& folder, const fs::path& running_log) {
    std::optional<fs::path> previous;
    const std::optional<unsigned> running = SessionLogNumber(Utf8(running_log.filename()));
    if (running) {
        if (*running > 1) previous = folder / SessionLogName(*running - 1);
    } else {
        previous = NewestNumberedLog(folder, running_log);
    }
    if (!previous) return std::nullopt;
    const std::optional<SessionLog> log = SessionLogAt(*previous);
    if (!log) return std::nullopt;
    return ReadPreviousSession(*log);
}

std::string SizeText(uintmax_t bytes) {
    char text[32];
    if (bytes < 1024) std::snprintf(text, sizeof(text), "%llu bytes", static_cast<unsigned long long>(bytes));
    else if (bytes < 1024 * 1024) std::snprintf(text, sizeof(text), "%llu KB", static_cast<unsigned long long>((bytes + 512) / 1024));
    else std::snprintf(text, sizeof(text), "%.1f MB", double(bytes) / (1024.0 * 1024.0));
    return text;
}

std::string DumpLabel(const CrashDump& dump) { return dump.name + " (" + SizeText(dump.bytes) + ")"; }

std::vector<std::string> CrashNoticeLines(const PreviousSession& session) {
    if (!session.Crashed()) return {};
    const SessionDiagnostics& d = session.diagnostics;
    std::vector<std::string> lines{std::string("Crash detected: ") + TerminationText(d.termination), "Session log: " + session.log.name};
    const auto add = [&](const char* label, const std::string& value) {
        if (!value.empty()) lines.push_back(std::string(label) + value);
    };
    add("Reason: ", d.reason);
    add("Exit code: ", d.exit_code ? std::to_string(*d.exit_code) : std::string());
    add("Last startup stage: ", d.last_stage);
    if (!d.vulkan_operation.empty()) {
        std::string vulkan = d.vulkan_operation;
        if (d.vulkan_result) vulkan += ", result " + std::to_string(*d.vulkan_result);
        if (d.scheduler_tick) vulkan += ", tick " + std::to_string(*d.scheduler_tick);
        add("Vulkan: ", vulkan);
    }
    add("GPU: ", d.gpu_device);
    add("Driver: ", d.gpu_driver);
    add("", d.device_fault);
    add("Exception: ", d.exception);
    add("Faulting module: ", d.faulting_module);
    if (session.CanAttachDump()) {
        lines.push_back("Minidump: " + DumpLabel(*session.dump) + ", attached to a bug report only if you choose");
    } else if (session.dump) {
        lines.push_back("Minidump: " + session.dump->name + " cannot be attached (" + DumpProblemText(session.dump_problem) + ")");
    }
    return lines;
}

CrashReportDraft PrepareCrashReport(const PreviousSession& session, bool attach_minidump) {
    CrashReportDraft draft;
    draft.log_name = session.log.name;
    draft.facts = SessionFacts(session.diagnostics);
    draft.facts.insert(draft.facts.begin(), {"log_file", session.log.name});
    draft.attachment_requested = attach_minidump;
    draft.attachment_problem = DumpProblem::kNone;
    if (!attach_minidump) return draft;
    if (!session.CanAttachDump()) {
        draft.attachment_problem = session.dump ? session.dump_problem : DumpProblem::kMissing;
        return draft;
    }
    const CrashDump& dump = *session.dump;
    if (const DumpProblem problem = RecheckCrashDump(dump); problem != DumpProblem::kNone) {
        draft.attachment_problem = problem;
        return draft;
    }
    crypto::Sha256Stream hash;
    std::ifstream in(dump.path, std::ios::binary);
    std::string chunk(kDumpChunkBytes, '\0');
    uintmax_t read = 0;
    while (in && read < dump.bytes) {
        in.read(chunk.data(), std::streamsize(chunk.size()));
        const size_t got = size_t(std::max<std::streamsize>(in.gcount(), 0));
        if (!got || !hash.Update(chunk.data(), got)) break;
        read += got;
    }
    uint8_t digest[32];
    if (read != dump.bytes || !hash.Finish(digest)) {
        draft.attachment_problem = DumpProblem::kUnreadable;
        return draft;
    }
    if (const DumpProblem problem = RecheckCrashDump(dump); problem != DumpProblem::kNone) {
        draft.attachment_problem = problem;
        return draft;
    }
    std::string hex;
    for (const uint8_t byte : digest) {
        constexpr char kDigits[] = "0123456789abcdef";
        hex += kDigits[byte >> 4];
        hex += kDigits[byte & 15];
    }
    const size_t chunks = size_t((dump.bytes + kDumpChunkBytes - 1) / kDumpChunkBytes);
    draft.attachment = CrashAttachment{dump.path, dump.name, dump.bytes, dump.written, hex, chunks};
    draft.facts.emplace_back("dump_file", dump.name);
    draft.facts.emplace_back("dump_bytes", std::to_string(dump.bytes));
    draft.facts.emplace_back("dump_sha256", hex);
    return draft;
}

std::optional<std::string> ReadDumpChunk(const CrashAttachment& attachment, size_t index) {
    if (index >= attachment.chunks) return std::nullopt;
    if (RecheckCrashDump(CrashDump{attachment.path, attachment.name, attachment.bytes, attachment.written}) != DumpProblem::kNone) {
        return std::nullopt;
    }
    std::ifstream in(attachment.path, std::ios::binary);
    if (!in) return std::nullopt;
    const uintmax_t offset = uintmax_t(index) * kDumpChunkBytes;
    const size_t size = size_t(std::min<uintmax_t>(kDumpChunkBytes, attachment.bytes - offset));
    std::string bytes = ReadPart(in, offset, size);
    if (bytes.size() != size) return std::nullopt;
    return bytes;
}

} // namespace cfb
