// Diagnostics for a Catherine: Full Body build the port does not support: the selection is identified as the game,
// refused, and what is needed to start supporting it is written to the log. Strictly read-only: nothing is installed,
// patched, extracted or executed, and no result makes a build supported.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "game_profile.h"
#include "pkg_extract.h"

namespace cfb {

inline constexpr char kDiagnosticsBegin[] = "========== UNSUPPORTED BUILD DIAGNOSTICS BEGIN ==========";
inline constexpr char kDiagnosticsEnd[] = "========== UNSUPPORTED BUILD DIAGNOSTICS END ==========";
inline constexpr int kDiagnosticsFormat = 1;

inline constexpr uint64_t kMaxDiagnosticSfo = 1ull << 20;
inline constexpr uint64_t kMaxDiagnosticExecutable = 128ull << 20;
inline constexpr uint64_t kMaxDiagnosticModule = 64ull << 20;
inline constexpr uint64_t kMaxDiagnosticImage = 256ull << 20;
inline constexpr uint64_t kMaxHashedExecutable = 512ull << 20;
inline constexpr uint64_t kMaxHashedFile = 32ull << 20;
inline constexpr uint64_t kHashBudget = 768ull << 20;
inline constexpr size_t kMaxInventoryFiles = 20000;
inline constexpr size_t kMaxInventoryDepth = 32;
inline constexpr size_t kMaxProbedArchives = 16;
inline constexpr size_t kMaxListedSites = 12;
inline constexpr size_t kMaxListedImports = 40;
inline constexpr size_t kMaxListedPackageEntries = 32;
inline constexpr size_t kMaxReportLines = 600;
inline constexpr size_t kMaxSummaryLines = 120;
inline constexpr size_t kMaxReportLineBytes = 480;

struct SourceEntry {
    std::string path; // relative, '/' separated, validated
    uint64_t size = 0;
};

// What the player selected, read-only: an extracted game folder or a package whose files were loaded.
class GameSource {
public:
    virtual ~GameSource() = default;
    virtual const char* Kind() const = 0;
    virtual const std::vector<SourceEntry>& Files() const = 0;
    // Why the file list may be incomplete: limits reached, links skipped, unreadable contents.
    virtual const std::vector<std::string>& Notes() const = 0;
    virtual bool ReadRange(const std::string& path, uint64_t offset, uint64_t length, std::vector<uint8_t>& out) const = 0;
    // Why none of its files can be read (a package whose file system is encrypted for a console); empty otherwise.
    virtual std::string Unreadable() const { return {}; }
    // Container facts readable without its files: a package's header CONTENT_ID and metadata entries.
    virtual std::string HeaderContentId() const { return {}; }
    virtual std::vector<std::string> Container() const { return {}; }
    const SourceEntry* Find(const std::string& path) const;
};

std::unique_ptr<GameSource> OpenFolderSource(const std::filesystem::path& folder);
// `package` must outlive the source. `contents` is the result of its LoadFiles: without it only metadata is known.
std::unique_ptr<GameSource> OpenPackageSource(Package& package, const PackageResult& contents);

// Called with the bytes processed so far; false cancels.
using DiagnosticProgress = std::function<bool(uint64_t done, uint64_t total)>;

enum class GameIdentity { kUnrelated, kIncomplete, kConfirmed };

struct UnsupportedBuildReport {
    GameIdentity identity = GameIdentity::kUnrelated;
    std::vector<std::string> evidence; // why it was classified so
    std::vector<std::string> lines;    // the delimited log block; empty unless the selection may be the game
    bool cancelled = false;
    bool partial = false;              // the files could not be read: identity and package metadata only
    bool Reported() const { return !lines.empty(); }
};

// Classifies the selection and, when it may be Catherine: Full Body, analyzes it. `sfo` is its param.sfo, empty when
// it has none. Nothing is written.
UnsupportedBuildReport DiagnoseUnsupportedBuild(const GameSource& source, const std::string& sfo,
                                                std::span<const GameBuild> builds = SupportedBuilds(),
                                                const DiagnosticProgress& progress = {});

// The complete SHA-256 of the source's eboot.bin: nothing when it is absent, unreadable, larger than
// kMaxHashedExecutable or the read was cancelled.
std::optional<std::string> ExecutableSha256(const GameSource& source, const DiagnosticProgress& progress = {});

// One analysis per source at a time: a second claim on the same path is refused while the first is held.
class AnalysisClaim {
public:
    explicit AnalysisClaim(const std::filesystem::path& source);
    ~AnalysisClaim();
    AnalysisClaim(const AnalysisClaim&) = delete;
    AnalysisClaim& operator=(const AnalysisClaim&) = delete;
    bool held() const { return held_; }

private:
    std::string key_;
    bool held_ = false;
};

// Diagnostics reached this session's log: it is kept when the session ends normally, whatever Detailed logging says.
void KeepSessionLog();
bool SessionLogKept();

} // namespace cfb
