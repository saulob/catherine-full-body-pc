#include "build_diagnostics.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <system_error>

#include "boot_image.h"
#include "cfb_boot_format.h"
#include "cfb_launcher.h"
#include "cpk_info.h"
#include "crypto.h"
#include "game_files.h"
#include "utf8.h"

namespace cfb {
namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

constexpr uint64_t kReadChunk = 4ull << 20;
constexpr uint64_t kArchiveMetadataBudget = 64ull << 20;
constexpr size_t kMaxListedOther = 24;
constexpr size_t kMaxListedFolders = 24;
constexpr size_t kMaxTopFolders = 6;
constexpr size_t kMaxNeeded = 64;
constexpr size_t kMaxLibraries = 12;
constexpr uint32_t kPtLoad = 1, kPtSceRelro = 0x61000010, kPtGnuEhFrame = 0x6474e550;

// Catherine: Full Body's own content, as the supported build's archive tables list it (docs/GAME_INVENTORY.md).
struct ArchiveMarker {
    const char* archive;
    const char* folder;
    const char* extension; // nullptr: any
    size_t minimum;
    bool decisive;
    const char* what;
};
constexpr ArchiveMarker kArchiveMarkers[] = {
    {"puzzle.cpk", "puzzle", ".pbd", 64, true, "puzzle/*.pbd puzzle stage files"},
    {"keyfree.cpk", "keyfree", nullptr, 8, false, "keyfree/ floor files"},
};
// Atlus GFD engine assets (models, scenes, animations): shared with other Atlus games, so supporting evidence only.
constexpr const char* kEngineExtensions[] = {".gmd", ".gfs", ".gap"};
constexpr char kJapaneseTitle[] = "\xE3\x82\xAD\xE3\x83\xA3\xE3\x82\xB5\xE3\x83\xAA\xE3\x83\xB3"; // katakana "Catherine"

std::string Lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return out;
}

std::string Hex(uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

std::string Shown(const std::string& value) {
    return value.empty() ? "(missing)" : LogSafe(value);
}

std::string DigestHex(const uint8_t (&digest)[32]) {
    static const char digits[] = "0123456789abcdef";
    std::string hex;
    for (const uint8_t byte : digest) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    return hex;
}

bool IsReparsePoint(const fs::path& path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(path, ec));
#endif
}

bool SafeRelative(std::string_view path) {
    if (path.empty() || path.size() > 512) {
        return false;
    }
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = std::min(path.find('/', start), path.size());
        const std::string_view part = path.substr(start, slash - start);
        if (part.empty() || part == "." || part == ".." ||
            std::any_of(part.begin(), part.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == '\\' || c == ':'; })) {
            return false;
        }
        start = slash + 1;
    }
    return true;
}

class FolderSource final : public GameSource {
public:
    explicit FolderSource(fs::path root) : root_(std::move(root)) { Scan(); }

    const char* Kind() const override { return "extracted directory"; }
    const std::vector<SourceEntry>& Files() const override { return files_; }
    const std::vector<std::string>& Notes() const override { return notes_; }

    bool ReadRange(const std::string& path, uint64_t offset, uint64_t length, Bytes& out) const override {
        out.clear();
        const SourceEntry* entry = Find(path);
        if (!entry || offset > entry->size || length > entry->size - offset) {
            return false;
        }
        fs::path file = root_;
        for (const fs::path& part : PathFromUtf8(path)) {
            file /= part;
            if (IsReparsePoint(file)) {
                return false;
            }
        }
        std::error_code ec;
        if (!fs::is_regular_file(file, ec) || fs::file_size(file, ec) < offset + length || ec) {
            return false;
        }
        std::ifstream in(file, std::ios::binary);
        out.resize(size_t(length));
        if (!in || !in.seekg(std::streamoff(offset)) ||
            !in.read(reinterpret_cast<char*>(out.data()), std::streamsize(length))) {
            out.clear();
            return false;
        }
        return true;
    }

private:
    void Scan() {
        if (IsReparsePoint(root_)) {
            notes_.push_back("the selected folder is a link or junction; it was not read");
            return;
        }
        size_t links = 0, unsafe = 0;
        bool deep = false, truncated = false;
        std::error_code ec;
        fs::recursive_directory_iterator it(root_, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            std::error_code item;
            if (IsReparsePoint(it->path())) {
                ++links;
                it.disable_recursion_pending();
                continue;
            }
            if (it.depth() + 1 >= int(kMaxInventoryDepth) && it->is_directory(item)) {
                deep = true;
                it.disable_recursion_pending();
            }
            if (!it->is_regular_file(item) || item) {
                continue;
            }
            if (files_.size() >= kMaxInventoryFiles) {
                truncated = true;
                break;
            }
            std::string relative = Utf8(it->path().lexically_relative(root_));
            std::replace(relative.begin(), relative.end(), '\\', '/');
            if (!SafeRelative(relative)) {
                ++unsafe;
                continue;
            }
            const uint64_t size = it->file_size(item);
            if (!item) {
                files_.push_back({std::move(relative), size});
            }
        }
        if (ec) {
            notes_.push_back("listing stopped: " + LogSafe(ec.message()));
        }
        if (links) {
            notes_.push_back(std::to_string(links) + " links, junctions or reparse points skipped");
        }
        if (unsafe) {
            notes_.push_back(std::to_string(unsafe) + " files with unsafe names skipped");
        }
        if (deep) {
            notes_.push_back("folders deeper than " + std::to_string(kMaxInventoryDepth) + " levels not listed");
        }
        if (truncated) {
            notes_.push_back("inventory stopped at the " + std::to_string(kMaxInventoryFiles) + "-file limit");
        }
        std::sort(files_.begin(), files_.end(), [](const SourceEntry& a, const SourceEntry& b) { return a.path < b.path; });
    }

    fs::path root_;
    std::vector<SourceEntry> files_;
    std::vector<std::string> notes_;
};

class PackageSource final : public GameSource {
public:
    PackageSource(Package& package, const PackageResult& contents) : package_(package) {
        const std::vector<PackageEntryInfo> entries = package.Entries();
        container_.push_back("PKG file: " + std::to_string(package.file_size()) + " bytes, header CONTENT_ID " +
                             (package.content_id().empty() ? std::string("(missing)") : LogSafe(package.content_id())));
        container_.push_back("PKG entry table: " + std::to_string(entries.size()) + " entries");
        for (size_t i = 0; i < entries.size() && i < kMaxListedPackageEntries; ++i) {
            container_.push_back("PKG entry " + LogSafe(entries[i].name, 64) + ": " + std::to_string(entries[i].size) +
                                 " bytes, " + (entries[i].encrypted ? "encrypted" : "plain"));
        }
        if (entries.size() > kMaxListedPackageEntries) {
            container_.push_back("PKG entries: " + std::to_string(entries.size() - kMaxListedPackageEntries) + " more not listed");
        }
        if (!contents.ok()) {
            unreadable_ = LogSafe(contents.detail, 200);
            notes_.push_back("package contents unreadable: " + unreadable_);
            return;
        }
        for (const PackageFile& file : package.Files()) {
            if (files_.size() >= kMaxInventoryFiles) {
                notes_.push_back("inventory stopped at the " + std::to_string(kMaxInventoryFiles) + "-file limit");
                break;
            }
            files_.push_back({file.path, file.size});
        }
        std::sort(files_.begin(), files_.end(), [](const SourceEntry& a, const SourceEntry& b) { return a.path < b.path; });
    }

    const char* Kind() const override { return "PKG"; }
    const std::vector<SourceEntry>& Files() const override { return files_; }
    const std::vector<std::string>& Notes() const override { return notes_; }

    bool ReadRange(const std::string& path, uint64_t offset, uint64_t length, Bytes& out) const override {
        out.clear();
        return Find(path) && package_.ReadFileRange(path, offset, length, out).ok() && out.size() == length;
    }

    std::string Unreadable() const override { return unreadable_; }
    std::string HeaderContentId() const override { return package_.content_id(); }
    std::vector<std::string> Container() const override { return container_; }

private:
    Package& package_;
    std::vector<SourceEntry> files_;
    std::vector<std::string> notes_, container_;
    std::string unreadable_;
};

struct Work {
    const DiagnosticProgress& progress;
    uint64_t done = 0, total = 0, hashed = 0, archive_bytes = 0;
    bool cancelled = false;

    bool Step(uint64_t bytes) {
        done += bytes;
        if (!cancelled && progress && !progress(done, std::max(total, done))) {
            cancelled = true;
        }
        return !cancelled;
    }
};

enum class ReadStatus { kOk, kAbsent, kTooLarge, kFailed, kCancelled };

const char* ReadStatusText(ReadStatus status) {
    switch (status) {
    case ReadStatus::kOk: return "read";
    case ReadStatus::kAbsent: return "absent";
    case ReadStatus::kTooLarge: return "above the analysis size limit";
    case ReadStatus::kFailed: return "unreadable";
    case ReadStatus::kCancelled: return "cancelled";
    }
    return "unknown";
}

ReadStatus ReadWhole(const GameSource& source, const std::string& path, uint64_t limit, Bytes& out, Work& work) {
    out.clear();
    const SourceEntry* entry = source.Find(path);
    if (!entry) {
        return ReadStatus::kAbsent;
    }
    if (entry->size > limit) {
        return ReadStatus::kTooLarge;
    }
    out.reserve(size_t(entry->size));
    Bytes chunk;
    for (uint64_t at = 0; at < entry->size; at += chunk.size()) {
        const uint64_t length = std::min(kReadChunk, entry->size - at);
        if (!source.ReadRange(path, at, length, chunk)) {
            out.clear();
            return ReadStatus::kFailed;
        }
        out.insert(out.end(), chunk.begin(), chunk.end());
        if (!work.Step(length)) {
            out.clear();
            return ReadStatus::kCancelled;
        }
    }
    return ReadStatus::kOk;
}

ReadStatus HashWhole(const GameSource& source, const std::string& path, uint64_t limit, std::string& hex, Work& work) {
    hex.clear();
    const SourceEntry* entry = source.Find(path);
    if (!entry) {
        return ReadStatus::kAbsent;
    }
    if (entry->size > limit) {
        return ReadStatus::kTooLarge;
    }
    crypto::Sha256Stream stream;
    Bytes chunk;
    for (uint64_t at = 0; at < entry->size; at += chunk.size()) {
        const uint64_t length = std::min(kReadChunk, entry->size - at);
        if (!source.ReadRange(path, at, length, chunk) || !stream.Update(chunk.data(), chunk.size())) {
            return ReadStatus::kFailed;
        }
        if (!work.Step(length)) {
            return ReadStatus::kCancelled;
        }
    }
    uint8_t digest[32];
    if (!stream.Finish(digest)) {
        return ReadStatus::kFailed;
    }
    hex = DigestHex(digest);
    work.hashed += entry->size;
    return ReadStatus::kOk;
}

std::string Sha256Of(const Bytes& data) {
    uint8_t digest[32];
    return crypto::Sha256(data.data(), data.size(), digest) ? DigestHex(digest) : std::string();
}

struct ContentId {
    bool well_formed = false;
    std::string prefix, title_id, label;
};

// XXNNNN-AAAANNNNN_NN-LABEL (36 characters).
ContentId ParseContentId(const std::string& id) {
    ContentId parsed;
    const auto all = [&](size_t from, size_t to, auto test) {
        return std::all_of(id.begin() + std::ptrdiff_t(from), id.begin() + std::ptrdiff_t(to),
                           [&](char c) { return test(static_cast<unsigned char>(c)); });
    };
    parsed.well_formed = id.size() == 36 && all(0, 2, ::isupper) && all(2, 6, ::isdigit) && id[6] == '-' &&
                         all(7, 11, ::isupper) && all(11, 16, ::isdigit) && id[16] == '_' && all(17, 19, ::isdigit) &&
                         id[19] == '-' && all(20, 36, [](unsigned char c) { return std::isupper(c) || std::isdigit(c); });
    if (parsed.well_formed) {
        parsed.prefix = id.substr(0, 2);
        parsed.title_id = id.substr(7, 9);
        parsed.label = id.substr(20);
    }
    return parsed;
}

std::string RegionOf(const ContentId& id) {
    static const std::pair<const char*, const char*> kPrefixes[] = {
        {"UP", "USA"}, {"EP", "Europe"}, {"JP", "Japan"}, {"HP", "Asia"}, {"KP", "Korea"}, {"IP", "internal"}};
    if (!id.well_formed) {
        return "not inferred: CONTENT_ID is not in the PS4 format";
    }
    for (const auto& [prefix, region] : kPrefixes) {
        if (id.prefix == prefix) {
            return region;
        }
    }
    return "not inferred: unknown prefix " + id.prefix;
}

struct ArchiveSummary {
    std::string path;
    uint64_t size = 0;
    CpkInfo info;
    std::vector<std::pair<std::string, size_t>> folders; // most entries first
    std::vector<size_t> markers;                         // kArchiveMarkers order
    size_t engine_assets = 0;
    bool probed = false;
};

std::string FileName(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool IsArchive(const std::string& path) {
    const std::string lower = Lower(path);
    return lower.ends_with(".cpk") && std::count(lower.begin(), lower.end(), '/') <= 1;
}

ArchiveSummary ProbeArchive(const GameSource& source, const SourceEntry& file, Work& work) {
    ArchiveSummary summary;
    summary.path = file.path;
    summary.size = file.size;
    summary.markers.assign(std::size(kArchiveMarkers), 0);
    if (work.archive_bytes >= kArchiveMetadataBudget) {
        summary.info.error = "not read: the archive metadata budget is spent";
        return summary;
    }
    summary.probed = true;
    summary.info = ReadCpkInfo(file.size, [&](uint64_t offset, uint64_t length, Bytes& out) {
        if (work.archive_bytes + length > kArchiveMetadataBudget) {
            return false;
        }
        work.archive_bytes += length;
        return source.ReadRange(file.path, offset, length, out) && work.Step(length);
    });
    const std::string name = Lower(FileName(file.path));
    std::map<std::string, size_t> folders;
    for (const CpkEntryInfo& entry : summary.info.entries) {
        const std::string dir = Lower(entry.dir), file_name = Lower(entry.name);
        const std::string top = dir.substr(0, dir.find('/'));
        ++folders[LogSafe(top.empty() ? "(root)" : top, 40)];
        for (size_t m = 0; m < std::size(kArchiveMarkers); ++m) {
            const ArchiveMarker& marker = kArchiveMarkers[m];
            if (name == marker.archive && top == marker.folder &&
                (!marker.extension || file_name.ends_with(marker.extension))) {
                ++summary.markers[m];
            }
        }
        for (const char* extension : kEngineExtensions) {
            summary.engine_assets += file_name.ends_with(extension) ? 1 : 0;
        }
    }
    summary.folders.assign(folders.begin(), folders.end());
    std::stable_sort(summary.folders.begin(), summary.folders.end(),
                     [](const auto& a, const auto& b) { return a.second > b.second; });
    return summary;
}

struct Classification {
    std::string title, title_id, content_id, app_ver, version, category;
    ContentId content;
    bool sfo_valid = false, title_names = false, content_names = false, known_title = false;
    bool named_archives = false, decisive_archive = false, update_executable = false, game_layout = false;
    bool foreign_archives = false;
    size_t named_archive_count = 0;
    std::vector<ArchiveSummary> archives;
    std::vector<std::string> evidence, missing, conflicts;
    GameIdentity level = GameIdentity::kUnrelated;

    bool Metadata() const { return title_names || content_names || known_title; }
    bool Structure() const { return named_archives || decisive_archive || update_executable; }
    bool Update() const { return category == "gp"; }
};

// The game's archive names: every supported build's data files.
std::set<std::string> CatherineArchives(std::span<const GameBuild> builds) {
    std::set<std::string> names;
    for (const GameBuild& build : builds) {
        for (const char* file : build.data_files) {
            names.insert(Lower(file));
        }
    }
    return names;
}

bool TitleNamesGame(const std::string& sfo) {
    for (const SfoField& field : SfoFields(sfo)) {
        if (!field.key.starts_with("TITLE") || field.key == "TITLE_ID") {
            continue;
        }
        const std::string value = SfoString(sfo, field.key.c_str());
        if (Lower(value).find("catherine") != std::string::npos || value.find(kJapaneseTitle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

Classification Classify(const GameSource& source, const std::string& sfo, std::span<const GameBuild> builds, Work& work) {
    Classification c;
    c.sfo_valid = sfo.size() >= 20 && sfo.compare(0, 4, std::string("\0PSF", 4)) == 0;
    c.title = SfoString(sfo, "TITLE");
    c.title_id = SfoString(sfo, "TITLE_ID");
    c.content_id = SfoString(sfo, "CONTENT_ID");
    c.app_ver = SfoString(sfo, "APP_VER");
    c.version = SfoString(sfo, "VERSION");
    c.category = SfoString(sfo, "CATEGORY");
    c.content = ParseContentId(c.content_id);
    if (!c.sfo_valid) {
        c.missing.push_back(sfo.empty() ? "param.sfo is absent or unreadable" : "param.sfo is not a PSF file");
    }
    for (const auto& [key, value] : {std::pair<const char*, const std::string*>{"TITLE", &c.title}, {"TITLE_ID", &c.title_id},
                                     {"CONTENT_ID", &c.content_id}, {"APP_VER", &c.app_ver}, {"VERSION", &c.version},
                                     {"CATEGORY", &c.category}}) {
        if (c.sfo_valid && value->empty()) {
            c.missing.push_back(std::string(key) + " is missing from param.sfo");
        }
    }

    c.known_title = std::any_of(builds.begin(), builds.end(), [&](const GameBuild& b) { return c.title_id == b.title_id; });
    c.title_names = TitleNamesGame(sfo);
    c.content_names = c.content.well_formed && c.content.label.find("CATHERINE") != std::string::npos;
    if (c.known_title) {
        c.evidence.push_back("TITLE_ID " + c.title_id + " is a supported Catherine: Full Body title");
    }
    if (c.title_names) {
        c.evidence.push_back("TITLE names Catherine");
    }
    if (c.content_names) {
        c.evidence.push_back("CONTENT_ID label " + c.content.label + " names CATHERINE");
    }
    if (!c.Metadata()) {
        c.missing.push_back("param.sfo does not name Catherine: Full Body");
    }
    if (c.content.well_formed && !c.title_id.empty() && c.content.title_id != c.title_id) {
        c.conflicts.push_back("CONTENT_ID names " + c.content.title_id + " but TITLE_ID is " + LogSafe(c.title_id));
    } else if (!c.content_id.empty() && !c.content.well_formed) {
        c.conflicts.push_back("CONTENT_ID is not in the PS4 format");
    }
    if (!c.category.empty() && c.category != "gd" && c.category != "gp") {
        c.conflicts.push_back("CATEGORY " + LogSafe(c.category) + " is neither a game (gd) nor a game patch (gp)");
    }
    if (const std::string header = source.HeaderContentId(); !header.empty() && header != c.content_id) {
        c.conflicts.push_back("the PKG header's CONTENT_ID " + LogSafe(header, 48) + " is not param.sfo's");
    }
    if (const std::string unreadable = source.Unreadable(); !unreadable.empty()) {
        // Without the files only the metadata speaks: two independent names of the game, nothing contradicting.
        const int names = int(c.known_title) + int(c.title_names) + int(c.content_names);
        c.missing.push_back("the package's files cannot be read (" + unreadable + "): no archive or executable evidence");
        c.level = c.sfo_valid && c.conflicts.empty() && names >= 2 ? GameIdentity::kIncomplete : GameIdentity::kUnrelated;
        if (names < 2) {
            c.missing.push_back("metadata alone names the game " + std::to_string(names) + " time(s); two are needed");
        }
        return c;
    }

    const std::set<std::string> names = CatherineArchives(builds);
    std::set<std::string> present;
    for (const SourceEntry& file : source.Files()) {
        present.insert(file.path);
        if (names.contains(Lower(file.path))) {
            ++c.named_archive_count;
        }
    }
    c.named_archives = c.named_archive_count > 0;
    if (c.named_archives) {
        c.evidence.push_back(std::to_string(c.named_archive_count) + " of the game's " + std::to_string(names.size()) +
                             " data archives are present by name");
    }
    c.update_executable = c.Update() && present.contains("eboot.bin");
    if (c.update_executable) {
        c.evidence.push_back("an update (CATEGORY gp) that carries eboot.bin");
    }
    c.game_layout = present.contains("eboot.bin") && present.contains("sce_module/libc.prx") &&
                    present.contains("sce_module/libSceFios2.prx");
    if (c.game_layout) {
        c.evidence.push_back("eboot.bin with the game's bundled modules libc.prx and libSceFios2.prx");
    }

    std::vector<const SourceEntry*> archives;
    for (const SourceEntry& file : source.Files()) {
        if (IsArchive(file.path)) {
            archives.push_back(&file);
        }
    }
    std::stable_partition(archives.begin(), archives.end(), [&](const SourceEntry* f) { return names.contains(Lower(f->path)); });
    bool any_valid = false;
    for (const SourceEntry* file : archives) {
        if (c.archives.size() >= kMaxProbedArchives || work.cancelled) {
            break;
        }
        c.archives.push_back(ProbeArchive(source, *file, work));
        const ArchiveSummary& archive = c.archives.back();
        any_valid = any_valid || archive.info.ok();
        for (size_t m = 0; m < std::size(kArchiveMarkers); ++m) {
            const ArchiveMarker& marker = kArchiveMarkers[m];
            if (archive.markers[m] >= marker.minimum) {
                c.evidence.push_back(LogSafe(archive.path) + " holds " + std::to_string(archive.markers[m]) + " " + marker.what);
                c.decisive_archive = c.decisive_archive || marker.decisive;
            }
        }
    }
    c.foreign_archives = !archives.empty() && !c.named_archives && !c.decisive_archive && any_valid;
    if (c.foreign_archives) {
        c.conflicts.push_back("the archives present are not the game's and hold none of its content");
    }
    if (!c.Structure()) {
        c.missing.push_back("none of the game's own archives or content, and no update executable");
    }

    const bool complete = c.sfo_valid && !c.title_id.empty() && !c.content_id.empty() && !c.app_ver.empty() &&
                          !c.version.empty() && !c.category.empty();
    if (c.foreign_archives && !c.decisive_archive) {
        c.level = GameIdentity::kUnrelated;
    } else if (complete && c.conflicts.empty() && c.Metadata() && c.Structure()) {
        c.level = GameIdentity::kConfirmed;
    } else if (c.decisive_archive || (c.Metadata() && (c.Structure() || c.game_layout))) {
        c.level = GameIdentity::kIncomplete;
    }
    return c;
}

class Report {
public:
    __attribute__((format(printf, 2, 3))) void Add(const char* format, ...) {
        va_list args;
        va_start(args, format);
        char text[kMaxReportLineBytes + 1];
        std::vsnprintf(text, sizeof(text), format, args);
        va_end(args);
        Line(text);
    }
    void Line(std::string text) {
        if (text.size() > kMaxReportLineBytes) {
            text.resize(kMaxReportLineBytes - 3);
            text += "...";
        }
        lines_.push_back(std::move(text));
        sections_.push_back(section_);
    }
    void Section(const char* name) {
        section_ = name;
        Line(std::string("[") + name + "]");
    }
    const std::vector<std::string>& lines() const { return lines_; }
    const std::vector<std::string>& sections() const { return sections_; }

private:
    std::vector<std::string> lines_, sections_;
    std::string section_;
};

const char* PermissionName(uint32_t flags) {
    static const char* const names[8] = {"---", "--x", "-w-", "-wx", "r--", "r-x", "rw-", "rwx"};
    return names[flags & 7];
}

std::string SegmentTypeName(uint32_t type) {
    switch (type) {
    case 1: return "LOAD";
    case 2: return "DYNAMIC";
    case 3: return "INTERP";
    case 4: return "NOTE";
    case 7: return "TLS";
    case 0x61000000: return "SCE_DYNLIBDATA";
    case 0x61000001: return "SCE_PROCPARAM";
    case 0x61000002: return "SCE_MODULEPARAM";
    case 0x61000010: return "SCE_RELRO";
    case 0x6474e550: return "GNU_EH_FRAME";
    case 0x6fffff00: return "SCE_COMMENT";
    case 0x6fffff01: return "SCE_LIBVERSION";
    }
    return Hex(type);
}

std::string SitesText(const std::vector<uint64_t>& sites, const std::function<std::string(uint64_t)>& describe) {
    std::string text = sites.size() > kMaxListedSites ? "(" + std::to_string(sites.size() - kMaxListedSites) + " more not listed) " : "";
    for (size_t i = 0; i < sites.size() && i < kMaxListedSites; ++i) {
        text += (i ? ", " : "") + describe(sites[i]);
    }
    return sites.empty() ? "none" : text;
}

std::string LibraryCounts(const std::vector<std::pair<std::string, uint64_t>>& counts) {
    std::string text;
    for (size_t i = 0; i < counts.size() && i < kMaxLibraries; ++i) {
        text += (i ? ", " : "") + LogSafe(counts[i].first, 48) + " " + std::to_string(counts[i].second);
    }
    if (counts.size() > kMaxLibraries) {
        text += ", ... " + std::to_string(counts.size() - kMaxLibraries) + " more libraries";
    }
    return text.empty() ? "none" : text;
}

std::string SupportedLabels(std::span<const GameBuild> builds) {
    std::string text;
    for (const GameBuild& build : builds) {
        text += (text.empty() ? "" : ", ") + std::string(build.label);
    }
    return text.empty() ? "no supported build" : text;
}

struct Executable {
    ReadStatus read = ReadStatus::kAbsent;
    uint64_t size = 0;
    Bytes bytes;
    std::string sha256;
    ReadStatus hash = ReadStatus::kAbsent;
};

void DescribeLayout(Report& out, const std::string& name, const ExecutableLayout& layout) {
    if (layout.self) {
        out.Add("  %s SELF: version %u, mode %u, endian %u, attributes 0x%02x, key type 0x%x, header 0x%x, meta 0x%x, "
                "file size %s, %u SELF segments, flags 0x%x",
                name.c_str(), layout.self_version, layout.self_mode, layout.self_endian, layout.self_attributes,
                layout.key_type, layout.header_size, layout.meta_size, Hex(layout.self_file_size).c_str(),
                layout.self_segment_count, layout.self_flags);
    }
    if (layout.elf) {
        out.Add("  %s ELF: at file offset %s, class %u (%s), data %u (%s), type 0x%x, machine %u (x86-64), entry %s, "
                "%u program headers at %s",
                name.c_str(), Hex(layout.elf_offset).c_str(), layout.elf_class, layout.elf_class == 2 ? "64-bit" : "other",
                layout.elf_data, layout.elf_data == 1 ? "little-endian" : "other", layout.elf_type, layout.machine,
                Hex(layout.entry).c_str(), layout.phnum, Hex(layout.phoff).c_str());
    }
    size_t executable = 0, writable = 0, readable = 0;
    for (size_t i = 0; i < layout.segments.size(); ++i) {
        const ProgramSegmentInfo& p = layout.segments[i];
        executable += p.type == kPtLoad && (p.flags & 1) ? 1 : 0;
        writable += (p.type == kPtLoad || p.type == kPtSceRelro) && (p.flags & 2) ? 1 : 0;
        readable += (p.type == kPtLoad || p.type == kPtSceRelro) && (p.flags & 4) ? 1 : 0;
        out.Add("  %s ph[%zu]: %s %s offset %s vaddr %s filesz %s memsz %s align %s", name.c_str(), i,
                SegmentTypeName(p.type).c_str(), PermissionName(p.flags), Hex(p.offset).c_str(), Hex(p.vaddr).c_str(),
                Hex(p.filesz).c_str(), Hex(p.memsz).c_str(), Hex(p.align).c_str());
    }
    for (size_t i = 0; i < layout.self_segments.size() && i < 64; ++i) {
        const SelfSegmentInfo& s = layout.self_segments[i];
        std::string kind = (s.flags & 0x800) ? "carries ph[" + std::to_string((s.flags >> 20) & 4095) + "]" : "no ELF data";
        kind += (s.flags & 2) ? ", encrypted" : "";
        kind += (s.flags & 8) ? ", compressed" : "";
        out.Add("  %s SELF segment[%zu]: flags %s (%s) offset %s size %s memory %s", name.c_str(), i, Hex(s.flags).c_str(),
                kind.c_str(), Hex(s.offset).c_str(), Hex(s.size).c_str(), Hex(s.memory).c_str());
    }
    if (!layout.segments.empty()) {
        out.Add("  %s load segments: %zu executable, %zu readable, %zu writable", name.c_str(), executable, readable, writable);
    }
    if (layout.sdk_version) {
        out.Add("  %s SDK version (procparam): %s", name.c_str(), Hex(*layout.sdk_version).c_str());
    }
    if (layout.parsed()) {
        std::string needed;
        for (size_t i = 0; i < layout.needed.size() && i < kMaxNeeded; ++i) {
            needed += (i ? ", " : "") + LogSafe(layout.needed[i], 48);
        }
        out.Add("  %s dynamic data: %zu symbols, %zu relocations, %zu needed modules", name.c_str(), layout.symbols,
                layout.relocations, layout.needed.size());
        if (!needed.empty()) {
            out.Line("  " + name + " needed: " + needed);
        }
        out.Add("  %s parse: accepted by the boot image builder's SELF/ELF reader", name.c_str());
    } else {
        out.Line("  " + name + " parse: REJECTED: " + LogSafe(layout.error));
    }
}

// The file-backed and zero-filled ranges of a module's load segments in the image.
void DescribeRanges(Report& out, const std::string& name, const ExecutableLayout& layout, uint64_t base) {
    for (const ProgramSegmentInfo& p : layout.segments) {
        if (p.type != kPtLoad && p.type != kPtSceRelro) {
            continue;
        }
        const uint64_t start = base + p.vaddr;
        if (p.filesz) {
            const std::optional<uint64_t> file = FileOffsetOf(layout, p.vaddr);
            if (file) {
                out.Add("  %s rva %s..%s %s: file-backed, SELF offset %s..%s (file = rva - %s + %s)", name.c_str(),
                        Hex(start).c_str(), Hex(start + p.filesz).c_str(), PermissionName(p.flags), Hex(*file).c_str(),
                        Hex(*file + p.filesz).c_str(), Hex(start).c_str(), Hex(*file).c_str());
            } else {
                out.Add("  %s rva %s..%s %s: no SELF segment carries this data", name.c_str(), Hex(start).c_str(),
                        Hex(start + p.filesz).c_str(), PermissionName(p.flags));
            }
        }
        if (p.memsz > p.filesz) {
            out.Add("  %s rva %s..%s %s: zero-filled, no file offset", name.c_str(), Hex(start + p.filesz).c_str(),
                    Hex(start + p.memsz).c_str(), PermissionName(p.flags));
        }
    }
}

enum class FeatureState { kMapped, kPartial, kMissing, kAmbiguous, kNotEvaluated };
enum class Verdict { kAccepted, kRejected, kNotEvaluated };

struct Outcome {
    std::vector<std::pair<std::string, FeatureState>> features;
    std::vector<std::pair<std::string, Verdict>> locators;
    std::vector<std::string> requirements;
};

const char* FeatureStateName(FeatureState state) {
    switch (state) {
    case FeatureState::kMapped: return "fully mapped";
    case FeatureState::kPartial: return "partially mapped";
    case FeatureState::kMissing: return "missing sites";
    case FeatureState::kAmbiguous: return "ambiguous sites";
    case FeatureState::kNotEvaluated: return "not evaluated";
    }
    return "unknown";
}

const char* VerdictName(Verdict verdict) {
    switch (verdict) {
    case Verdict::kAccepted: return "ACCEPTED";
    case Verdict::kRejected: return "REJECTED";
    case Verdict::kNotEvaluated: return "NOT EVALUATED";
    }
    return "unknown";
}

std::string ModuleAbsence(const Classification& cls, const std::string& name) {
    return name + (cls.Update() ? " is not in this update; it belongs to the base package" : " is not in the source");
}

void DescribeFeatures(Report& out, const Classification& cls, const BootImageInspection& image, bool eboot_present,
                      std::span<const GameBuild> builds, Outcome& outcome) {
    const std::string scope = "works today in: " + SupportedLabels(builds);
    out.Section("FEATURE SCANS");
    out.Line("  Build-specific support is the fingerprint table and, for Render resolution, Skip Intro, Remove Cutscene "
             "Borders, Exit Game, the original Frame timing, the Authored timing of the frame rates above 30 FPS and the Engine probe the hang reports read, verified image "
             "offsets per build (PRODUCTION LOCATORS); the work below is what the boot image builder, the loader and the "
             "runtime do to any executable.");

    // Image address @ SELF file offset of the module that owns it ("zero-filled" when no file data backs it).
    const auto describe_site = [&](uint64_t site) {
        uint64_t base = 0;
        const ExecutableLayout* layout = &image.eboot;
        std::string owner;
        for (size_t i = 0; i < image.linked.size(); ++i) {
            if (image.linked[i].linked && site >= image.linked[i].base && site - image.linked[i].base < image.linked[i].size) {
                base = image.linked[i].base;
                layout = &image.modules[i].second;
                owner = " " + image.linked[i].file;
            }
        }
        const std::optional<uint64_t> file = FileOffsetOf(*layout, site - base);
        return Hex(site) + " @ " + (file ? Hex(*file) : std::string("zero-filled")) + owner;
    };

    out.Line("  fs:[0] TLS load rewrite (launcher/boot_image.cpp, FindFsLoads; " + scope + ")");
    out.Line("    expected sites: no fixed count; every mov rax, fs:[0] in an executable segment is rewritten to gs:[0]");
    out.Line("    sites are listed as image address @ SELF file offset");
    size_t evaluated = 0, total = 0;
    for (const FsLoadScan& scan : image.fs_loads) {
        ++evaluated;
        total += scan.sites.size();
        out.Line("    " + scan.module + ": " + std::to_string(scan.sites.size()) + " sites: " + SitesText(scan.sites, describe_site));
    }
    for (const auto& [name, layout] : image.modules) {
        const bool linked = std::any_of(image.fs_loads.begin(), image.fs_loads.end(),
                                        [&](const FsLoadScan& s) { return name.ends_with(s.module); });
        if (!linked) {
            out.Line("    " + name + ": not evaluated: " +
                     (layout.error == "absent" ? ModuleAbsence(cls, name) : "it did not link"));
        }
    }
    const size_t scannable = 1 + image.modules.size();
    FeatureState fs_state = evaluated == 0 ? FeatureState::kNotEvaluated
                            : evaluated < scannable ? FeatureState::kPartial
                                                    : FeatureState::kMapped;
    out.Add("    actual sites: %zu in %zu of %zu modules; unique matches %zu, ambiguous 0 (each match is its own site): %s",
            total, evaluated, scannable, total, FeatureStateName(fs_state));
    if (evaluated == 0) {
        out.Line(std::string("    reason: ") + (eboot_present ? "the executable did not map" : "eboot.bin is not in the source"));
    }
    outcome.features.emplace_back("fs:[0] TLS load rewrite", fs_state);

    out.Line("  Guest TCB load redirect (src/loader.c patch_tcb_loads, Windows; " + scope + ")");
    FeatureState tcb_state = FeatureState::kNotEvaluated;
    if (image.tcb_evaluated) {
        const bool all = std::all_of(image.linked.begin(), image.linked.end(), [](const LinkedModuleInfo& m) { return m.linked; });
        tcb_state = all ? FeatureState::kMapped : FeatureState::kPartial;
        out.Line("    gs:[0] TCB loads already in the code: " + std::to_string(image.tcb_loads.size()) + ": " +
                 SitesText(image.tcb_loads, describe_site));
        out.Add("    expected sites: no fixed count; the loader would redirect %zu (%zu existing + %zu rewritten from fs:[0])%s: %s",
                image.tcb_loads.size() + total, image.tcb_loads.size(), total, all ? "" : " in the modules that linked",
                FeatureStateName(tcb_state));
    } else {
        out.Line(std::string("    not evaluated: ") + (eboot_present ? "the executable did not map" : "eboot.bin is not in the source"));
    }
    outcome.features.emplace_back("Guest TCB load redirect", tcb_state);

    out.Line("  Red-zone stub rewriter (src/runtime_redzone.c, Windows; " + scope + ")");
    std::string eh;
    const auto has_eh = [](const ExecutableLayout& layout) {
        return std::any_of(layout.segments.begin(), layout.segments.end(),
                           [](const ProgramSegmentInfo& p) { return p.type == kPtGnuEhFrame; });
    };
    eh += std::string("eboot.bin ") + (has_eh(image.eboot) ? "yes" : "no");
    for (const auto& [name, layout] : image.modules) {
        eh += ", " + name + " " + (layout.parsed() ? (has_eh(layout) ? "yes" : "no") : "unknown");
    }
    out.Line("    not evaluated: it decodes every guest function inside the game process at load time; its input, the "
             ".eh_frame_hdr segment, is present in: " + eh);
    outcome.features.emplace_back("Red-zone stub rewriter", FeatureState::kNotEvaluated);
}

void DescribeLocators(Report& out, const Classification& cls, const BootImageInspection& image, const Executable& eboot,
                      std::span<const GameBuild> builds, Outcome& outcome) {
    const std::string scope = "works today in: " + SupportedLabels(builds);
    out.Section("PRODUCTION LOCATORS");
    out.Line("  The boot image builder's own code ran on an in-memory copy; nothing was patched, written or executed, and an "
             "accepted locator does not enable anything.");

    {
        std::vector<std::pair<std::string, std::string>> checks; // name, failure ("" when passed)
        bool absent = eboot.read == ReadStatus::kAbsent;
        checks.emplace_back("eboot.bin parsed", eboot.read != ReadStatus::kOk ? std::string("eboot.bin ") + ReadStatusText(eboot.read)
                                                 : image.eboot.error);
        checks.emplace_back("eboot.bin mapped", image.eboot_mapped ? "" : image.map_error.empty() ? "not mapped" : image.map_error);
        for (size_t i = 0; i < image.modules.size(); ++i) {
            const std::string& name = image.modules[i].first;
            std::string failure = i < image.linked.size() ? image.linked[i].error : "not linked: the executable did not map";
            if (image.modules[i].second.error == "absent") {
                absent = true;
                failure = ModuleAbsence(cls, name);
            }
            checks.emplace_back(name + " linked", failure);
        }
        checks.emplace_back("boot image layout accepted (TLS, procparam, import names, loader limits)", image.layout_error);
        size_t passed = 0;
        std::string first;
        for (const auto& [name, failure] : checks) {
            passed += failure.empty() ? 1 : 0;
            if (!failure.empty() && first.empty()) {
                first = name + ": " + failure;
            }
        }
        const Verdict verdict = passed == checks.size() ? Verdict::kAccepted : absent ? Verdict::kNotEvaluated : Verdict::kRejected;
        out.Add("  Boot image mapping (ImageBuilder::MapEboot, LinkModule, BindImports; %s): %s, %zu of %zu checks", scope.c_str(),
                VerdictName(verdict), passed, checks.size());
        for (const auto& [name, failure] : checks) {
            out.Line("    [" + std::string(failure.empty() ? "pass" : "FAIL") + "] " + name +
                     (failure.empty() ? "" : ": " + LogSafe(failure, 200)));
        }
        if (verdict != Verdict::kAccepted) {
            out.Line("    reason: " + LogSafe(first, 240));
            outcome.requirements.push_back("boot image builder: " + LogSafe(first, 200));
        }
        outcome.locators.emplace_back("Boot image mapping", verdict);
    }

    {
        const InitEnvLocation& env = image.init_env;
        std::vector<std::pair<std::string, bool>> checks = {
            {"libc.prx parsed", env.evaluated},
            {"_init_env defined exactly once", env.matches == 1},
            {"inside an executable load segment", env.in_code},
            {"body is a bare RET", env.is_ret},
        };
        size_t passed = 0;
        for (const auto& check : checks) {
            passed += check.second ? 1 : 0;
        }
        const bool libc_absent = !env.evaluated && std::any_of(image.modules.begin(), image.modules.end(), [](const auto& m) {
            return m.first.ends_with("libc.prx") && m.second.error == "absent";
        });
        const Verdict verdict = passed == checks.size() ? Verdict::kAccepted
                                : libc_absent           ? Verdict::kNotEvaluated
                                                        : Verdict::kRejected;
        out.Add("  libc _init_env contract (LocateInitEnv; %s): %s, %zu of %zu checks", scope.c_str(), VerdictName(verdict),
                passed, checks.size());
        for (const auto& [name, ok] : checks) {
            out.Line("    [" + std::string(ok ? "pass" : "FAIL") + "] " + name);
        }
        if (env.found) {
            uint64_t base = 0;
            for (const LinkedModuleInfo& module : image.linked) {
                base = module.file == "libc.prx" && module.linked ? module.base : base;
            }
            out.Line("    discovered: libc.prx " + Hex(env.address) + " size " + std::to_string(env.size) +
                     (base ? ", image " + Hex(base + env.address) : ", not linked") + ", " + std::to_string(env.matches) +
                     " definitions");
        }
        if (verdict == Verdict::kNotEvaluated) {
            out.Line("    reason: " + ModuleAbsence(cls, "sce_module/libc.prx"));
        } else if (verdict == Verdict::kRejected) {
            const std::string reason = !env.failure.empty()        ? LogSafe(env.failure, 200)
                                       : !env.evaluated            ? std::string("libc.prx cannot be read")
                                       : !env.found                ? std::string("_init_env is not exported by libc.prx")
                                       : env.matches > 1           ? std::string("_init_env is defined more than once")
                                       : !env.in_code              ? std::string("_init_env lies outside the code")
                                                                   : std::string("_init_env is not a bare RET");
            out.Line("    reason: " + reason);
            outcome.requirements.push_back("runtime: " + reason + "; the runtime's _init_env stand-in needs review");
        }
        outcome.locators.emplace_back("libc _init_env contract", verdict);
        outcome.features.emplace_back("libc _init_env contract",
                                      verdict == Verdict::kAccepted       ? FeatureState::kMapped
                                      : verdict == Verdict::kNotEvaluated ? FeatureState::kNotEvaluated
                                      : env.matches > 1                   ? FeatureState::kAmbiguous
                                      : !env.found                        ? FeatureState::kMissing
                                                                          : FeatureState::kPartial);
    }
    for (const char* feature : {"Render resolution", "Skip Intro", "Remove Cutscene Borders", "Frame timing", "Authored timing",
                                "Engine probe", "Exit Game"}) {
        const std::string_view name = feature;
        size_t total = 0, unique = 0, missing = 0;
        for (const PatchLocatorScan& scan : image.patch_locators) {
            if (scan.feature != feature) {
                continue;
            }
            ++total;
            unique += scan.matches == 1 ? 1 : 0;
            missing += scan.matches == 0 ? 1 : 0;
        }
        const Verdict verdict = !total ? Verdict::kNotEvaluated : unique == total ? Verdict::kAccepted : Verdict::kRejected;
        out.Add("  %s patterns (src/%s; %s): %s, %zu of %zu found once", feature,
                name == "Skip Intro"        ? "skip_intro.c"
                : name == "Remove Cutscene Borders" ? "cutscene_borders.c"
                : name == "Frame timing"    ? "frame_timing.c"
                : name == "Engine probe"    ? "engine_probe.c"
                : name == "Authored timing" ? "game_timing.c"
                : name == "Exit Game"       ? "exit_game.c"
                                            : "render_resolution.c",
                scope.c_str(), VerdictName(verdict), unique, total);
        for (const PatchLocatorScan& scan : image.patch_locators) {
            if (scan.feature == feature) {
                out.Line("    [" + std::string(scan.matches == 1 ? "pass" : "FAIL") + "] " + scan.name + ": " +
                         (scan.matches == 0   ? std::string("not found")
                          : scan.matches == 1 ? "once, at " + Hex(scan.first)
                                              : std::string("more than once")));
            }
        }
        if (!total) {
            out.Line("    reason: the executable did not map");
        } else if (verdict == Verdict::kRejected) {
            out.Line(std::string("    reason: ") +
                     (name == "Frame timing" ? "the game's original 30 FPS timing is unverified for this build; the "
                                               "presentation still follows its own flip rate; "
                      : name == "Engine probe" ? "hang reports show thread stacks only, without the engine's state; "
                      : name == "Authored timing" ? "frame rates above 30 FPS stay off and the game runs at 30 FPS; "
                      : name == "Exit Game" ? "the main menu keeps its five rows; "
                      : name == "Remove Cutscene Borders" ? "cutscenes keep their black bars; "
                                             : "the feature stays off for a build whose verified offsets are not in "
                                               "the table; ") +
                     std::to_string(missing) + " missing, " + std::to_string(total - unique - missing) + " ambiguous");
        }
        outcome.locators.emplace_back(std::string(feature) + " patterns", verdict);
        outcome.features.emplace_back(feature, verdict == Verdict::kAccepted       ? FeatureState::kMapped
                                               : verdict == Verdict::kNotEvaluated ? FeatureState::kNotEvaluated
                                               : missing == total                  ? FeatureState::kMissing
                                               : missing                           ? FeatureState::kPartial
                                                                                   : FeatureState::kAmbiguous);
    }

    const Verdict mapping = outcome.locators.front().second;
    outcome.features.emplace_back("Boot image mapping", mapping == Verdict::kAccepted       ? FeatureState::kMapped
                                                        : mapping == Verdict::kNotEvaluated ? FeatureState::kNotEvaluated
                                                        : image.eboot_mapped                ? FeatureState::kPartial
                                                                                            : FeatureState::kMissing);
}

constexpr char kFeatureImports[] = "Runtime import coverage";
constexpr size_t kMaxSummaryList = 16;

std::mutex g_claims_mutex;
std::set<std::string> g_claims;
std::atomic<bool> g_keep_log{false};
std::atomic<CfbImportProvider> g_import_provider{nullptr};
std::atomic<CfbImportSymbol> g_import_symbol{nullptr};

struct Context {
    Context(const GameSource& s, const std::string& f, std::span<const GameBuild> b, Work& w)
        : source(s), sfo(f), builds(b), work(w), cls(Classify(s, f, b, w)) {}

    const GameSource& source;
    const std::string& sfo;
    std::span<const GameBuild> builds;
    Work& work;
    Classification cls;
    std::string stage = "identity and archive metadata";
    std::vector<std::string> limits, missing_base, requirements;
    std::vector<const GameBuild*> same_title;
    bool version_known = false;
    std::string classification, imports_summary;
    std::vector<std::string> compatibility;
    Executable eboot;
    BootImageInspection image;
    Outcome outcome;
};

void DescribeSource(Report& out, Context& c) {
    const std::vector<SourceEntry>& files = c.source.Files();
    uint64_t total = 0;
    for (const SourceEntry& file : files) {
        total += file.size;
    }
    out.Section("SOURCE");
    out.Add("  type: %s", c.source.Kind());
    out.Add("  files: %zu, %llu bytes in all", files.size(), static_cast<unsigned long long>(total));
    for (const std::string& line : c.source.Container()) {
        out.Line("  " + line);
    }
    for (const std::string& note : c.source.Notes()) {
        out.Line("  limitation: " + note);
        c.limits.push_back(note);
    }
    if (const std::string unreadable = c.source.Unreadable(); !unreadable.empty()) {
        out.Line("  the package's file system cannot be read (" + unreadable + "): only its header, entry table and "
                 "param.sfo were read; nothing was decrypted");
    } else if (std::string_view(c.source.Kind()) == "PKG") {
        out.Line("  the package was read in place: its file table and the files below, never extracted");
    }
}

void DescribeIdentity(Report& out, const Context& c) {
    const Classification& cls = c.cls;
    out.Section("IDENTITY");
    out.Line("  TITLE: " + Shown(cls.title));
    out.Line("  TITLE_ID: " + Shown(cls.title_id));
    out.Line("  CONTENT_ID: " + Shown(cls.content_id));
    out.Line("  region (from CONTENT_ID): " + RegionOf(cls.content));
    out.Line("  APP_VER: " + Shown(cls.app_ver));
    out.Line("  VERSION: " + Shown(cls.version));
    out.Line("  CATEGORY: " + Shown(cls.category));
    std::string others;
    size_t count = 0;
    for (const SfoField& field : SfoFields(c.sfo)) {
        if (field.key == "TITLE" || field.key == "TITLE_ID" || field.key == "CONTENT_ID" || field.key == "APP_VER" ||
            field.key == "VERSION" || field.key == "CATEGORY") {
            continue;
        }
        if (count++ < 40) {
            others += (others.empty() ? "" : ", ") + field.key + "=" + LogSafe(field.value, 64);
        }
    }
    out.Line("  other param.sfo fields: " + (others.empty() ? std::string("(none)") : others));
    for (const std::string& line : cls.evidence) {
        out.Line("  evidence: " + line);
    }
    for (const std::string& line : cls.missing) {
        out.Line("  missing evidence: " + line);
    }
    for (const std::string& line : cls.conflicts) {
        out.Line("  conflicting evidence: " + line);
    }
}

std::string ExecutableUnavailable(const Context& c) {
    const std::string unreadable = c.source.Unreadable();
    return unreadable.empty() ? std::string("eboot.bin ") + ReadStatusText(c.eboot.hash)
                              : "the package's file system cannot be read: " + unreadable;
}

// What the executable's fingerprint and the metadata say about each compatibility of the selection.
void DescribeCompatibility(Report& out, Context& c, const GameBuild* executable) {
    const Classification& cls = c.cls;
    std::string category;
    if (!cls.sfo_valid || !cls.content.well_formed || !cls.conflicts.empty()) {
        category = "invalid package metadata";
    } else if (executable && cls.content_id == executable->content_id &&
               cls.app_ver == FinishedLayer(*executable).app_ver && cls.version == FinishedLayer(*executable).sfo_version) {
        category = std::string(executable->backport ? "compatible backport " : "supported regional build ") + executable->label;
    } else if (executable) {
        category = std::string("supported executable with alternate packaging (the executable of ") + executable->label + ")";
    } else if (cls.Update()) {
        category = "unsupported game update";
    } else {
        category = "unknown executable";
    }
    const std::string family = executable ? ExecutableFamily(*executable) : "";
    c.compatibility = {
        "compatibility: " + category,
        "executable family: " + (executable ? family : "none: the executable matches no verified fingerprint"),
        "code patches: " + (executable ? "the verified sites of " + family
                                       : std::string("not verified for this executable (see PRODUCTION LOCATORS)")),
        std::string("assets: ") + (executable && executable->asset_family ? executable->asset_family : "not established"),
        std::string("trophies: ") + (executable && executable->np_comm_id ? executable->np_comm_id : "not established"),
        std::string("built-in DLC content: ") +
            (executable && HasBuiltinAddons(*executable) ? "verified" : "not verified for this build"),
    };
    for (const std::string& line : c.compatibility) {
        out.Line("  " + line);
    }
}

void Compare(Report& out, Context& c) {
    const Classification& cls = c.cls;
    out.Section("SUPPORTED BUILD COMPARISON");
    for (const GameBuild& build : c.builds) {
        if (cls.title_id != build.title_id) {
            continue;
        }
        c.same_title.push_back(&build);
        for (const PackageLayer& layer : build.layers) {
            c.version_known = c.version_known || (cls.app_ver == layer.app_ver && cls.version == layer.sfo_version &&
                                                  cls.Update() == layer.update);
        }
        const PackageLayer& finished = FinishedLayer(build);
        out.Add("  known build sharing this TITLE_ID: %s (CONTENT_ID %s, APP_VER %s, VERSION %s, CATEGORY %s, eboot SHA-256 %s)",
                build.label, build.content_id, finished.app_ver, finished.sfo_version, finished.update ? "gp" : "gd",
                build.eboot_sha256);
    }
    if (c.same_title.empty()) {
        out.Line("  known builds sharing this TITLE_ID: none; supported builds: " + SupportedLabels(c.builds));
    }
    const std::string& sha = c.eboot.sha256;
    const GameBuild* fingerprint_build = nullptr;
    for (const GameBuild& build : c.builds) {
        fingerprint_build = !sha.empty() && sha == build.eboot_sha256 ? &build : fingerprint_build;
    }
    out.Line(std::string("  TITLE_ID: ") + (cls.known_title ? "known" : "unknown"));
    out.Line(std::string("  version (APP_VER, VERSION, CATEGORY): ") + (c.version_known ? "known" : "unknown"));
    out.Line("  executable SHA-256: " + (sha.empty() ? "not available (" + ExecutableUnavailable(c) + ")" : sha + " (complete)"));
    for (const GameBuild* build : c.same_title) {
        out.Line("  expected SHA-256 for " + std::string(build->label) + ": " + build->eboot_sha256 + ": " +
                 (sha.empty() ? "cannot compare" : sha == build->eboot_sha256 ? "match" : "differs"));
    }
    if (fingerprint_build) {
        out.Line("  the executable is the one of " + std::string(fingerprint_build->label) + "; the metadata is not");
    }
    if (cls.known_title && c.version_known) {
        const bool same = fingerprint_build && cls.content_id == fingerprint_build->content_id;
        c.classification = sha.empty()        ? "known TITLE_ID and version; the executable cannot be compared"
                           : same              ? "the supported build " + std::string(fingerprint_build->label)
                           : fingerprint_build ? "known TITLE_ID, version and executable with metadata that differs"
                                               : "unsupported executable revision of a known TITLE_ID and version";
    } else if (cls.known_title) {
        c.classification = "unsupported version of a known TITLE_ID";
    } else if (cls.level == GameIdentity::kConfirmed) {
        c.classification = "potentially unsupported region or edition (" + RegionOf(cls.content) + ")";
    } else {
        c.classification = "candidate with incomplete identity";
    }
    out.Line("  classification: " + c.classification);
    DescribeCompatibility(out, c, fingerprint_build);
}

std::set<std::string> ExpectedFiles(const Context& c) {
    std::set<std::string> wanted(std::begin(kSharedGameFiles), std::end(kSharedGameFiles));
    for (const std::string& name : CatherineArchives(c.builds)) {
        for (const SourceEntry& file : c.source.Files()) {
            if (Lower(file.path) == name) {
                wanted.insert(file.path);
            }
        }
    }
    for (const GameBuild* build : c.same_title) {
        wanted.insert(build->extra_files.begin(), build->extra_files.end());
        wanted.insert(build->data_files.begin(), build->data_files.end());
    }
    if (c.same_title.empty()) {
        for (const GameBuild& build : c.builds) {
            wanted.insert(build.data_files.begin(), build.data_files.end());
        }
    }
    return wanted;
}

void DescribeArchives(Report& out, Context& c) {
    for (const ArchiveSummary& archive : c.cls.archives) {
        std::string line = "  archive " + LogSafe(archive.path) + ": " + std::to_string(archive.size) + " bytes, ";
        if (!archive.info.ok()) {
            line += archive.probed ? "NOT a readable CPK: " + LogSafe(archive.info.error) : LogSafe(archive.info.error);
            out.Line(line);
            continue;
        }
        const auto number = [](const std::optional<uint64_t>& value) { return value ? std::to_string(*value) : std::string("-"); };
        line += "CRI CPK version " + number(archive.info.version) + " revision " + number(archive.info.revision) +
                ", tool " + Shown(archive.info.tool_version) + ", header " +
                (archive.info.header_encrypted ? "obfuscated" : "plain") + ", TOC " +
                (archive.info.toc_encrypted ? "obfuscated" : "plain") + ", " + std::to_string(archive.info.entries.size()) +
                " TOC entries (header Files " + number(archive.info.files) + "), align " + number(archive.info.align) +
                ", ITOC " + (archive.info.itoc_offset && *archive.info.itoc_offset ? "yes" : "no");
        out.Line(line);
        std::string folders;
        for (size_t i = 0; i < archive.folders.size() && i < kMaxTopFolders; ++i) {
            folders += (i ? ", " : "") + archive.folders[i].first + " " + std::to_string(archive.folders[i].second);
        }
        out.Line("    top folders: " + (folders.empty() ? std::string("none") : folders) + "; GFD engine assets: " +
                 std::to_string(archive.engine_assets));
        for (size_t m = 0; m < std::size(kArchiveMarkers); ++m) {
            if (archive.markers[m]) {
                out.Add("    identity entries: %zu %s (at least %zu expected)", archive.markers[m], kArchiveMarkers[m].what,
                        kArchiveMarkers[m].minimum);
            }
        }
    }
    if (c.cls.archives.size() >= kMaxProbedArchives) {
        c.limits.push_back("only the first " + std::to_string(kMaxProbedArchives) + " archives were read");
    }
}

void DescribePackageContent(Report& out, Context& c) {
    const Classification& cls = c.cls;
    out.Section("PACKAGE CONTENT");
    out.Line(std::string("  package: ") + (cls.Update()           ? "update (CATEGORY gp)"
                                           : cls.category == "gd" ? "base game (CATEGORY gd)"
                                                                  : "unknown CATEGORY"));
    const std::set<std::string> wanted = ExpectedFiles(c);
    if (const std::string unreadable = c.source.Unreadable(); !unreadable.empty()) {
        for (const std::string& name : wanted) {
            out.Line("  " + LogSafe(name) + ": NOT READABLE: inside the package's file system (" + unreadable + ")");
        }
        return;
    }
    for (const std::string& name : wanted) {
        const SourceEntry* entry = c.source.Find(name);
        if (!entry) {
            out.Line("  " + LogSafe(name) + ": absent: " +
                     (cls.Update() ? "may belong to the base package" : "required by a base package"));
            if (!cls.Update()) {
                c.missing_base.push_back(LogSafe(name));
            }
            continue;
        }
        std::string line = "  " + LogSafe(name) + ": " + std::to_string(entry->size) + " bytes";
        if (entry->size == 0) {
            line += ", present but EMPTY";
        } else if (name == "eboot.bin") {
            line += c.eboot.sha256.empty() ? ", SHA-256 not available" : ", SHA-256 " + c.eboot.sha256;
        } else if (entry->size > kMaxHashedFile) {
            line += ", not hashed: above the " + std::to_string(kMaxHashedFile >> 20) + " MiB per-file hash limit";
        } else if (c.work.hashed + entry->size > kHashBudget) {
            line += ", not hashed: the hash budget is spent";
            c.limits.push_back("hash budget of " + std::to_string(kHashBudget >> 20) + " MiB spent");
        } else {
            std::string hex;
            const ReadStatus status = HashWhole(c.source, name, kMaxHashedFile, hex, c.work);
            line += status == ReadStatus::kOk ? ", SHA-256 " + hex : std::string(", ") + ReadStatusText(status);
        }
        out.Line(line);
        if (c.work.cancelled) {
            return;
        }
    }
    DescribeArchives(out, c);
    size_t listed = 0, unlisted = 0;
    std::map<std::string, size_t> folders;
    for (const SourceEntry& file : c.source.Files()) {
        const size_t slash = file.path.find('/');
        if (slash != std::string::npos) {
            ++folders[file.path.substr(0, slash)];
        } else if (!wanted.contains(file.path)) {
            if (listed++ < kMaxListedOther) {
                out.Line("  other root file " + LogSafe(file.path, 80) + ": " + std::to_string(file.size) + " bytes");
            } else {
                ++unlisted;
            }
        }
    }
    if (unlisted) {
        out.Add("  ... %zu other root files not listed", unlisted);
    }
    size_t folder_count = 0;
    for (const auto& [folder, count] : folders) {
        if (folder_count++ < kMaxListedFolders) {
            out.Line("  folder " + LogSafe(folder, 80) + "/: " + std::to_string(count) + " files");
        }
    }
    if (folders.size() > kMaxListedFolders) {
        out.Add("  ... %zu other folders not listed", folders.size() - kMaxListedFolders);
    }
    if (cls.Update()) {
        out.Line("  this update was analyzed alone: it was not combined with an installed base game");
    }
}

void ReadExecutables(Context& c) {
    c.stage = "executable and modules";
    Executable& eboot = c.eboot;
    if (const SourceEntry* entry = c.source.Find("eboot.bin")) {
        eboot.size = entry->size;
    }
    eboot.read = ReadWhole(c.source, "eboot.bin", kMaxDiagnosticExecutable, eboot.bytes, c.work);
    if (eboot.read == ReadStatus::kOk) {
        eboot.sha256 = Sha256Of(eboot.bytes);
        eboot.hash = eboot.sha256.empty() ? ReadStatus::kFailed : ReadStatus::kOk;
        c.work.hashed += eboot.size;
    } else if (eboot.read == ReadStatus::kTooLarge) {
        c.limits.push_back("eboot.bin is " + std::to_string(eboot.size) + " bytes, above the " +
                           std::to_string(kMaxDiagnosticExecutable >> 20) + " MiB analysis limit: not parsed");
        eboot.hash = HashWhole(c.source, "eboot.bin", kMaxHashedExecutable, eboot.sha256, c.work);
        if (eboot.hash == ReadStatus::kTooLarge) {
            c.limits.push_back("eboot.bin is above the " + std::to_string(kMaxHashedExecutable >> 20) +
                               " MiB hash limit: no fingerprint");
        }
    } else {
        eboot.hash = eboot.read;
    }
    std::vector<std::optional<Bytes>> module_bytes;
    std::vector<ReadStatus> status;
    for (const char* name : kBundledModules) {
        Bytes bytes;
        status.push_back(ReadWhole(c.source, std::string("sce_module/") + name, kMaxDiagnosticModule, bytes, c.work));
        module_bytes.push_back(status.back() == ReadStatus::kOk ? std::optional<Bytes>(std::move(bytes)) : std::nullopt);
        if (status.back() == ReadStatus::kTooLarge) {
            c.limits.push_back(std::string(name) + " is above the " + std::to_string(kMaxDiagnosticModule >> 20) +
                               " MiB module limit: not parsed");
        }
    }
    if (c.work.cancelled) {
        return;
    }
    c.image = InspectBootImage(eboot.read == ReadStatus::kOk ? eboot.bytes : Bytes{}, module_bytes, kMaxDiagnosticImage);
    if (eboot.read != ReadStatus::kOk) {
        c.image.eboot.error = std::string("eboot.bin ") + ReadStatusText(eboot.read);
        c.image.map_error = c.image.eboot.error;
    }
    for (size_t i = 0; i < c.image.modules.size(); ++i) {
        if (status[i] != ReadStatus::kOk && status[i] != ReadStatus::kAbsent) {
            c.image.modules[i].second.error = ReadStatusText(status[i]);
        }
    }
    if (c.image.map_error.find("MiB limit") != std::string::npos) {
        c.limits.push_back("mapped image above the " + std::to_string(kMaxDiagnosticImage >> 20) + " MiB analysis limit");
    }
}

void DescribeExecutable(Report& out, const Context& c) {
    out.Section("EXECUTABLE");
    const Executable& eboot = c.eboot;
    if (eboot.read == ReadStatus::kAbsent) {
        out.Line(c.cls.Update() ? "  eboot.bin: absent; an update without an executable keeps the base game's"
                                : "  eboot.bin: ABSENT from a base package");
        return;
    }
    out.Add("  eboot.bin: %llu bytes, %s", static_cast<unsigned long long>(eboot.size), ReadStatusText(eboot.read));
    out.Line("  eboot.bin SHA-256: " + (eboot.sha256.empty() ? std::string("not available") : eboot.sha256 + " (complete)"));
    DescribeLayout(out, "eboot.bin", c.image.eboot);
}

void DescribeModules(Report& out, const Context& c) {
    const BootImageInspection& image = c.image;
    out.Section("MODULES");
    for (size_t i = 0; i < image.modules.size(); ++i) {
        const auto& [name, layout] = image.modules[i];
        const SourceEntry* entry = c.source.Find(name);
        if (!entry) {
            out.Line("  " + name + ": absent: " +
                     (c.cls.Update() ? std::string("may belong to the base package") : std::string("required by a base package")));
            continue;
        }
        out.Line("  " + name + ": " + std::to_string(entry->size) + " bytes, " +
                 (layout.error == "absent" || layout.file_size ? "read" : LogSafe(layout.error)) +
                 (layout.sha256.empty() ? "" : ", SHA-256 " + layout.sha256 + " (complete)") + ", SELF " +
                 (layout.self ? "valid" : "INVALID") + ", ELF " + (layout.elf ? "valid" : "INVALID"));
        DescribeLayout(out, name, layout);
        if (i < image.linked.size()) {
            const LinkedModuleInfo& linked = image.linked[i];
            out.Line("  " + name + " production mapping: " +
                     (linked.linked ? "base " + Hex(linked.base) + ", size " + Hex(linked.size) + ", " +
                                          std::to_string(linked.exports) + " exports, " +
                                          std::to_string(linked.tls_relocations) + " TLS relocations"
                                    : "NOT MAPPED: " + LogSafe(linked.error, 200)));
        }
    }
}

void DescribeMapping(Report& out, const Context& c) {
    const BootImageInspection& image = c.image;
    out.Section("IMAGE MAPPING");
    out.Line("  rules: the boot image builder's; the eboot at image offset 0 (an image offset is its RVA), each bundled "
             "module after it at the next 64 KiB boundary, in the order libc.prx, libSceFios2.prx");
    if (image.eboot_mapped) {
        out.Add("  eboot.bin: mapped, %s bytes", Hex(image.eboot_image_size).c_str());
        DescribeRanges(out, "eboot.bin", image.eboot, 0);
    } else {
        out.Line("  eboot.bin: NOT MAPPED: " + LogSafe(image.map_error, 240));
    }
    for (size_t i = 0; i < image.linked.size(); ++i) {
        if (image.linked[i].linked) {
            DescribeRanges(out, image.modules[i].first, image.modules[i].second, image.linked[i].base);
        }
    }
    if (image.eboot_mapped) {
        out.Add("  total image: %s bytes (analysis limit %llu MiB), %zu segments (the loader accepts up to %d), %zu relocations",
                Hex(image.image_size).c_str(), static_cast<unsigned long long>(image.image_limit >> 20), image.segments.size(),
                CFB_BOOT_MAX_SEGMENTS, image.relocations);
    }
    if (image.imports_bound) {
        out.Add("  imports: %zu, %zu bound to the bundled modules, %zu left to the host runtime", image.imports,
                image.bindings, image.unresolved);
        out.Line("  imports by library: " + LibraryCounts(image.imports_by_library));
        out.Line("  left to the host runtime by library: " + LibraryCounts(image.unresolved_by_library));
    } else {
        out.Line("  imports: not bound: the image did not link completely");
    }
    out.Line("  boot image checks: " + (image.layout_error.empty() ? std::string("passed") : LogSafe(image.layout_error, 240)));
}

std::string ImportIdentity(const ImportInfo& import, const char* symbol, bool registry) {
    return LogSafe(import.library, 48) + " v" + std::to_string(import.library_version) + ", module " +
           LogSafe(import.module, 48) + " v" + std::to_string(import.module_version) + ", NID " + LogSafe(import.nid, 24) +
           ", " + (import.data ? "data" : "function") + ", " +
           (symbol ? "symbol " + LogSafe(symbol, 64) : std::string("symbol unknown")) +
           (!registry ? "" : symbol ? ", imported by the supported build" : ", NEW");
}

// The loader's own import check (src/loader.c --check-imports): bound to a bundled module, else the runtime's lookup.
void DescribeImports(Report& out, Context& c) {
    const BootImageInspection& image = c.image;
    const CfbImportProvider provider = g_import_provider.load();
    const CfbImportSymbol symbol = g_import_symbol.load();
    out.Section("RUNTIME IMPORTS");
    if (!image.imports_bound) {
        out.Line("  NOT EVALUATED: the image did not link completely, so its imports were not bound");
        c.imports_summary = "not evaluated: the image did not link completely";
        c.outcome.features.emplace_back(kFeatureImports, FeatureState::kNotEvaluated);
        return;
    }
    out.Line(provider ? "  registry: the runtime's runtime_import_provider and the video core's registered symbols, used "
                        "as lookups only (no runtime, service or guest code was started)"
                      : "  registry: NOT AVAILABLE in this process (the loader provides it); host coverage not evaluated");
    out.Line("  the registry records which host function answers an import, not whether it is complete: it marks no "
             "stubs, so a registered function is counted as implemented");
    size_t bound = 0, host = 0, video = 0, known = 0;
    std::vector<std::pair<const ImportInfo*, const char*>> unresolved;
    for (const ImportInfo& import : image.import_list) {
        const char* name = symbol ? symbol(import.name.c_str()) : nullptr;
        known += name ? 1 : 0;
        if (import.bound) {
            ++bound;
        } else if (!provider) {
            unresolved.emplace_back(&import, name);
        } else {
            switch (provider(import.name.c_str(), import.data ? 1 : 0)) {
            case CFB_IMPORT_HOST: ++host; break;
            case CFB_IMPORT_VIDEO_CORE: ++video; break;
            default: unresolved.emplace_back(&import, name);
            }
        }
    }
    const size_t total = image.import_list.size();
    const size_t fresh_missing = size_t(std::count_if(unresolved.begin(), unresolved.end(), [](const auto& u) { return !u.second; }));
    if (provider) {
        out.Add("  imports: %zu total; %zu bound to the bundled modules; %zu implemented by the host runtime; %zu registered "
                "by the video core; %zu NOT IMPLEMENTED",
                total, bound, host, video, unresolved.size());
    } else {
        out.Add("  imports: %zu total; %zu bound to the bundled modules; %zu left to the host runtime, not evaluated", total,
                bound, unresolved.size());
    }
    if (symbol) {
        out.Add("  compared with the supported build's imports (src/import_names.inc): %zu shared, %zu new (%zu of them %s)",
                known, total - known, fresh_missing, provider ? "not implemented" : "left to the host runtime");
    } else {
        out.Line("  compared with the supported build's imports: not evaluated (the registry is not available)");
    }
    const InitEnvLocation& env = image.init_env;
    if (!(env.found && env.in_code && env.is_ret)) {
        out.Line("  native libc: OFF: libc's _init_env is not a bare RET, so the loader would start the runtime without "
                 "native libc and no import would resolve");
    }
    out.Line("  the loader binds an import nothing provides to a trap that stops the game only when it is called: imports "
             "the supported build shares may be ones it never calls");
    out.Line(std::string("  ") + (provider ? "not implemented by the host runtime" : "left to the host runtime") +
             " (library, module, NID, kind, symbol):");
    for (size_t i = 0; i < unresolved.size() && i < kMaxListedImports; ++i) {
        out.Line("    " + ImportIdentity(*unresolved[i].first, unresolved[i].second, symbol != nullptr));
    }
    if (unresolved.empty()) {
        out.Line("    none");
    } else if (unresolved.size() > kMaxListedImports) {
        out.Add("    ... %zu more not listed", unresolved.size() - kMaxListedImports);
    }

    if (!provider) {
        c.imports_summary = std::to_string(total) + " total, " + std::to_string(bound) + " bound to the bundled modules, " +
                            std::to_string(unresolved.size()) + " left to the host runtime: coverage not evaluated";
        c.outcome.features.emplace_back(kFeatureImports, FeatureState::kNotEvaluated);
        c.requirements.push_back("check the host runtime's coverage of the " + std::to_string(unresolved.size()) +
                                 " imports left to it (the runtime's registry was not available)");
        return;
    }
    c.imports_summary = std::to_string(total) + " total, " + std::to_string(bound) + " bound to the bundled modules, " +
                        std::to_string(host) + " host runtime, " + std::to_string(video) + " video core, " +
                        std::to_string(unresolved.size()) + " NOT IMPLEMENTED (" + std::to_string(fresh_missing) +
                        " new to this build)";
    c.outcome.features.emplace_back(kFeatureImports, unresolved.empty() ? FeatureState::kMapped : FeatureState::kPartial);
    if (!unresolved.empty()) {
        std::string names;
        for (size_t i = 0; i < unresolved.size() && i < 8; ++i) {
            names += (i ? ", " : "") + (unresolved[i].second ? LogSafe(unresolved[i].second, 48) : unresolved[i].first->name);
        }
        c.requirements.push_back("the host runtime lacks " + std::to_string(unresolved.size()) + " imports: " + names +
                                 (unresolved.size() > 8 ? ", ..." : ""));
    }
}

// The sections that need the package's files, when only its metadata could be read.
void DescribeUnreadable(Report& out, Context& c) {
    const std::string reason = "NOT EVALUATED: the package's file system cannot be read (" + c.source.Unreadable() + ")";
    out.Section("EXECUTABLE");
    out.Line("  eboot.bin: " + reason + "; no fingerprint, SELF or ELF layout");
    out.Section("MODULES");
    for (const char* name : kBundledModules) {
        out.Line(std::string("  sce_module/") + name + ": " + reason);
    }
    out.Section("IMAGE MAPPING");
    out.Line("  " + reason);
    out.Section("RUNTIME IMPORTS");
    out.Line("  " + reason);
    out.Section("FEATURE SCANS");
    out.Section("PRODUCTION LOCATORS");
    for (const char* feature : {kFeatureImports, "fs:[0] TLS load rewrite", "Guest TCB load redirect", "Red-zone stub rewriter",
                                "libc _init_env contract", "Render resolution", "Skip Intro", "Remove Cutscene Borders",
                                "Frame timing", "Authored timing", "Engine probe", "Exit Game", "Boot image mapping"}) {
        c.outcome.features.emplace_back(feature, FeatureState::kNotEvaluated);
    }
    for (const char* locator : {"Boot image mapping", "libc _init_env contract", "Render resolution patterns",
                                "Skip Intro patterns", "Remove Cutscene Borders patterns", "Frame timing patterns",
                                "Authored timing patterns", "Engine probe patterns", "Exit Game patterns"}) {
        c.outcome.locators.emplace_back(locator, Verdict::kNotEvaluated);
        out.Line(std::string("  ") + locator + ": NOT EVALUATED, 0 checks: needs eboot.bin and the bundled modules");
    }
    c.imports_summary = "not evaluated: the package's files cannot be read";
    c.requirements.push_back("the files of this build: a fake (decrypted) PKG or the extracted folder, to read eboot.bin, "
                             "the bundled modules and the archives");
}

std::vector<std::string> Bounded(std::vector<std::string> list, const char* what) {
    if (list.size() > kMaxSummaryList) {
        const size_t more = list.size() - (kMaxSummaryList - 1);
        list.resize(kMaxSummaryList - 1);
        list.push_back(std::string("... ") + std::to_string(more) + " more " + what + " not listed");
    }
    return list;
}

std::vector<std::string> Summary(const Context& c, const std::string& output_limit, const std::string& cancelled) {
    const Classification& cls = c.cls;
    Report summary;
    summary.Section("SUMMARY");
    if (!cancelled.empty()) {
        summary.Line("  ANALYSIS CANCELLED during " + cancelled + ": the sections above are incomplete");
    }
    summary.Line(std::string("  identity: ") + (!cancelled.empty() && cls.level == GameIdentity::kUnrelated
                                                     ? "not established: the analysis was cancelled"
                                                 : cls.level == GameIdentity::kConfirmed ? "confirmed Catherine: Full Body"
                                                 : c.source.Unreadable().empty()          ? "incomplete: a candidate, not confirmed"
                                                     : "incomplete: a candidate from metadata alone, not confirmed"));
    if (!c.classification.empty()) {
        summary.Line("  classification: " + c.classification);
    }
    for (const std::string& line : c.compatibility) {
        summary.Line("  " + line);
    }
    summary.Line(std::string("  package: ") + (cls.Update() ? "update" : cls.category == "gd" ? "base" : "unknown") + ", " +
                 c.source.Kind() + (c.source.Unreadable().empty() ? "" : ", file system NOT READABLE"));
    summary.Line(std::string("  TITLE_ID: ") + (cls.known_title ? "known" : "unknown") + "; version: " +
                 (c.version_known ? "known" : "unknown"));
    std::string expected;
    for (const GameBuild* build : c.same_title) {
        expected += (expected.empty() ? "" : ", ") + std::string(build->eboot_sha256) + " (" + build->label + ")";
    }
    summary.Line("  executable fingerprint: expected " + (expected.empty() ? std::string("none for this TITLE_ID") : expected) +
                 "; actual " + (c.eboot.sha256.empty() ? "not available (" + ExecutableUnavailable(c) + ")" : c.eboot.sha256));
    const BootImageInspection& image = c.image;
    size_t mapped = 0, missing = 0, invalid = 0;
    for (size_t i = 0; i < image.modules.size(); ++i) {
        const bool linked = i < image.linked.size() && image.linked[i].linked;
        mapped += linked ? 1 : 0;
        missing += image.modules[i].second.error == "absent" ? 1 : 0;
        invalid += !linked && image.modules[i].second.error != "absent" ? 1 : 0;
    }
    if (image.modules.empty()) {
        summary.Line("  executable mapping: not evaluated");
        summary.Line("  modules: not evaluated");
    } else {
        summary.Line(std::string("  executable mapping: ") +
                     (image.eboot_mapped ? "mapped" : "NOT MAPPED: " + LogSafe(image.map_error, 160)));
        summary.Add("  modules: %zu mapped, %zu missing, %zu invalid or not mapped", mapped, missing, invalid);
    }
    summary.Line("  runtime imports: " + (c.imports_summary.empty() ? std::string("not evaluated") : c.imports_summary));
    size_t counts[5] = {};
    std::vector<std::string> not_evaluated;
    for (const auto& [name, state] : c.outcome.features) {
        ++counts[size_t(state)];
        if (state == FeatureState::kNotEvaluated) {
            not_evaluated.push_back(name);
        }
    }
    summary.Add("  features: %zu fully mapped, %zu partially mapped, %zu with missing sites, %zu with ambiguous sites, "
                "%zu not evaluated",
                counts[0], counts[1], counts[2], counts[3], counts[4]);
    for (const auto& [name, state] : c.outcome.features) {
        summary.Line("    " + name + ": " + FeatureStateName(state));
    }
    size_t verdicts[3] = {};
    for (const auto& [name, verdict] : c.outcome.locators) {
        ++verdicts[size_t(verdict)];
    }
    summary.Add("  production locators: %zu accepted, %zu rejected, %zu not evaluated", verdicts[0], verdicts[1], verdicts[2]);
    std::string unavailable;
    for (const std::string& name : not_evaluated) {
        unavailable += (unavailable.empty() ? "" : ", ") + name;
    }
    summary.Line("  unavailable checks: " + (unavailable.empty() ? std::string("none") : unavailable));
    if (!c.source.Unreadable().empty()) {
        summary.Line("  missing information: eboot.bin and its SHA-256, the SELF/ELF layout and image mapping, the bundled "
                     "modules, the runtime imports and the game archives");
    }
    std::vector<std::string> limits = c.limits;
    if (!output_limit.empty()) {
        limits.push_back(output_limit);
    }
    if (limits.empty()) {
        summary.Line("  analysis limits reached: none");
    }
    for (const std::string& limit : Bounded(limits, "limits")) {
        summary.Line("  analysis limit reached: " + limit);
    }
    std::vector<std::string> requirements;
    if (cls.level != GameIdentity::kConfirmed) {
        for (const std::string& line : cls.missing) {
            requirements.push_back("establish the identity: " + line);
        }
        for (const std::string& line : cls.conflicts) {
            requirements.push_back("resolve: " + line);
        }
    }
    for (const std::string& name : c.missing_base) {
        requirements.push_back(name + " is missing from this base package");
    }
    if (cls.Update()) {
        requirements.push_back("the base build this update applies to must be identified and supported first");
    }
    requirements.push_back("a GameBuild entry in launcher/game_profile.cpp and scripts/game_profiles.py: TITLE_ID " +
                           Shown(cls.title_id) + ", CONTENT_ID " + Shown(cls.content_id) + ", APP_VER " + Shown(cls.app_ver) +
                           ", VERSION " + Shown(cls.version) + ", CATEGORY " + Shown(cls.category) + ", eboot SHA-256 " +
                           (c.eboot.sha256.empty() ? std::string("(not available)") : c.eboot.sha256));
    requirements.insert(requirements.end(), c.requirements.begin(), c.requirements.end());
    requirements.insert(requirements.end(), c.outcome.requirements.begin(), c.outcome.requirements.end());
    requirements.push_back("not checked here: a test run of the game on this build");
    summary.Line("  remaining requirements for support:");
    for (const std::string& line : Bounded(requirements, "requirements")) {
        summary.Line("    - " + line);
    }
    summary.Line("  This report does not show that the build can be supported, and no feature or build was enabled.");
    std::vector<std::string> lines = summary.lines();
    if (lines.size() > kMaxSummaryLines) {
        const std::string last = lines.back();
        const size_t omitted = lines.size() - (kMaxSummaryLines - 1);
        lines.resize(kMaxSummaryLines - 2);
        lines.push_back("  ... " + std::to_string(omitted) + " summary lines omitted");
        lines.push_back(last);
    }
    return lines;
}

// The summary and the end delimiter always fit: detail lines give way, by section, with their counts.
std::vector<std::string> Assemble(const Report& body, const Context& c, const std::string& cancelled) {
    std::vector<std::string> tail = Summary(c, {}, cancelled);
    const size_t room = kMaxReportLines - 3 - (tail.size() + 1);
    const std::vector<std::string>& detail = body.lines();
    std::vector<std::string> lines{kDiagnosticsBegin, "format " + std::to_string(kDiagnosticsFormat) +
                                                          "; read-only: nothing was installed, extracted, patched or executed"};
    if (detail.size() <= room) {
        lines.insert(lines.end(), detail.begin(), detail.end());
    } else {
        const size_t keep = room - 1;
        std::vector<std::pair<std::string, size_t>> omitted;
        for (size_t i = keep; i < detail.size(); ++i) {
            const std::string& section = body.sections()[i];
            if (omitted.empty() || omitted.back().first != section) {
                omitted.emplace_back(section, 0);
            }
            ++omitted.back().second;
        }
        std::string where;
        for (const auto& [section, count] : omitted) {
            where += (where.empty() ? "" : ", ") + ("[" + section + "] ") + std::to_string(count);
        }
        lines.insert(lines.end(), detail.begin(), detail.begin() + std::ptrdiff_t(keep));
        const std::string count = std::to_string(detail.size() - keep);
        std::string notice = "... " + count + " detail lines omitted (" + where + "): the report's line limit was reached";
        if (notice.size() > kMaxReportLineBytes) {
            notice = "... " + count + " detail lines omitted: the report's line limit was reached";
        }
        lines.push_back(notice);
        tail = Summary(c, "report output: " + count + " detail lines omitted to keep the report within " +
                              std::to_string(kMaxReportLines) + " lines",
                       cancelled);
    }
    lines.insert(lines.end(), tail.begin(), tail.end());
    lines.emplace_back(kDiagnosticsEnd);
    return lines;
}

UnsupportedBuildReport Finish(UnsupportedBuildReport report, const Report& body, const Context& c) {
    report.cancelled = c.work.cancelled;
    report.lines = Assemble(body, c, c.work.cancelled ? c.stage : std::string());
    return report;
}

} // namespace

const SourceEntry* GameSource::Find(const std::string& path) const {
    const std::vector<SourceEntry>& files = Files();
    const auto it = std::lower_bound(files.begin(), files.end(), path,
                                     [](const SourceEntry& entry, const std::string& wanted) { return entry.path < wanted; });
    return it != files.end() && it->path == path ? &*it : nullptr;
}

std::unique_ptr<GameSource> OpenFolderSource(const fs::path& folder) {
    return std::make_unique<FolderSource>(folder);
}

std::unique_ptr<GameSource> OpenPackageSource(Package& package, const PackageResult& contents) {
    return std::make_unique<PackageSource>(package, contents);
}

std::optional<std::string> ExecutableSha256(const GameSource& source, const DiagnosticProgress& progress) {
    Work work{progress};
    if (const SourceEntry* entry = source.Find("eboot.bin")) {
        work.total = entry->size;
    }
    std::string hex;
    return HashWhole(source, "eboot.bin", kMaxHashedExecutable, hex, work) == ReadStatus::kOk ? std::optional(hex)
                                                                                                 : std::nullopt;
}

AnalysisClaim::AnalysisClaim(const fs::path& source) {
    std::error_code ec;
    fs::path canonical = fs::weakly_canonical(fs::absolute(source, ec), ec);
    key_ = Lower(Utf8((ec ? source : canonical).lexically_normal()));
    const std::lock_guard<std::mutex> lock(g_claims_mutex);
    held_ = g_claims.insert(key_).second;
}

AnalysisClaim::~AnalysisClaim() {
    if (held_) {
        const std::lock_guard<std::mutex> lock(g_claims_mutex);
        g_claims.erase(key_);
    }
}

void KeepSessionLog() {
    g_keep_log = true;
}

bool SessionLogKept() {
    return g_keep_log;
}

UnsupportedBuildReport DiagnoseUnsupportedBuild(const GameSource& source, const std::string& sfo,
                                                std::span<const GameBuild> builds, const DiagnosticProgress& progress) {
    UnsupportedBuildReport report;
    Work work{progress};
    for (const char* name : {"eboot.bin", "sce_module/libc.prx", "sce_module/libSceFios2.prx"}) {
        if (const SourceEntry* entry = source.Find(name)) {
            work.total += std::min(entry->size, kMaxDiagnosticExecutable);
        }
    }
    Context c(source, sfo, builds, work);
    report.identity = c.cls.level;
    report.evidence = c.cls.evidence;
    for (const std::string& line : c.cls.conflicts) {
        report.evidence.push_back("conflict: " + line);
    }
    for (const std::string& line : c.cls.missing) {
        report.evidence.push_back("missing: " + line);
    }
    Report out;
    if (!work.cancelled && c.cls.level == GameIdentity::kUnrelated) {
        return report;
    }
    DescribeSource(out, c);
    DescribeIdentity(out, c);
    if (work.cancelled) {
        return Finish(report, out, c);
    }
    if (!source.Unreadable().empty()) {
        report.partial = true;
        Compare(out, c);
        DescribePackageContent(out, c);
        DescribeUnreadable(out, c);
        return Finish(report, out, c);
    }
    ReadExecutables(c);
    if (work.cancelled) {
        return Finish(report, out, c);
    }
    Compare(out, c);
    c.stage = "file fingerprints";
    DescribePackageContent(out, c);
    if (work.cancelled) {
        return Finish(report, out, c);
    }
    DescribeExecutable(out, c);
    DescribeModules(out, c);
    DescribeMapping(out, c);
    DescribeImports(out, c);
    DescribeFeatures(out, c.cls, c.image, c.eboot.read != ReadStatus::kAbsent, builds, c.outcome);
    DescribeLocators(out, c.cls, c.image, c.eboot, builds, c.outcome);
    return Finish(report, out, c);
}

} // namespace cfb

extern "C" int cfb_launcher_keep_log(void) {
    return cfb::SessionLogKept() ? 1 : 0;
}

extern "C" void cfb_set_import_registry(CfbImportProvider provider, CfbImportSymbol symbol) {
    cfb::g_import_provider = provider;
    cfb::g_import_symbol = symbol;
}
