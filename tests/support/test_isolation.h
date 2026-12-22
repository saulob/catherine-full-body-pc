#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace isolation {

inline constexpr int kBlockedExitCode = 78;

inline std::string NormalizeForPrefixCompare(const std::filesystem::path& path) {
  const std::u8string u8 = path.lexically_normal().generic_u8string();
  std::string text(u8.begin(), u8.end());
  while (text.size() > 1 && text.back() == '/') {
    text.pop_back();
  }
#if defined(_WIN32)
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
  return text;
}

inline bool IsSameOrChildPath(const std::filesystem::path& candidate, const std::filesystem::path& parent) {
  if (candidate.empty() || parent.empty()) {
    return false;
  }
  const std::string child = NormalizeForPrefixCompare(candidate);
  const std::string root = NormalizeForPrefixCompare(parent);
  if (child == root) {
    return true;
  }
  return child.size() > root.size() && child.compare(0, root.size(), root) == 0 &&
         (root.back() == '/' || child[root.size()] == '/');
}

inline bool HasForbiddenSegment(const std::filesystem::path& path) {
  for (const auto& part : path) {
    const std::string name = NormalizeForPrefixCompare(part);
    if (name == "." || name == ".." || name == ".git" || name == ".claude") {
      return true;
    }
  }
  return false;
}

inline bool IsLinkOrReparse(const std::filesystem::path& path) {
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(path, ec);
  if (ec || std::filesystem::is_symlink(status)) {
    return true;
  }
#if defined(_WIN32)
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return true;
  }
#endif
  return false;
}

// Compares text only: nothing is opened at a refused place. The profile folder itself and its ancestors count too.
inline bool IsSystemDirectory(const std::filesystem::path& candidate) {
  std::vector<std::filesystem::path> trees;
  std::filesystem::path profile;
#if defined(_WIN32)
  wchar_t windows[MAX_PATH];
  const UINT length = GetSystemWindowsDirectoryW(windows, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return true;
  }
  const std::filesystem::path system(windows);
  const auto drive = system.root_path();
  trees = {system, drive / L"Program Files", drive / L"Program Files (x86)", drive / L"ProgramData"};
  for (const wchar_t* name : {L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432", L"ProgramData"}) {
    if (const wchar_t* value = _wgetenv(name)) {
      trees.emplace_back(value);
    }
  }
  if (const wchar_t* value = _wgetenv(L"USERPROFILE")) {
    profile = value;
  }
#else
  if (IsSameOrChildPath(candidate, "/var") && !IsSameOrChildPath(candidate, "/var/tmp") &&
      !IsSameOrChildPath(candidate, "/var/lib/ubuntu-build/tmp")) {
    return true;
  }
  trees = {"/bin", "/boot", "/dev", "/etc", "/lib", "/lib32", "/lib64", "/libx32",
           "/opt", "/proc", "/sbin", "/sys", "/usr"};
  if (const char* value = std::getenv("HOME")) {
    profile = value;
  }
#endif
  for (const auto& tree : trees) {
    if (IsSameOrChildPath(candidate, tree)) {
      return true;
    }
  }
  return !profile.empty() && IsSameOrChildPath(profile, candidate);
}

// A usable test root is absolute, outside the system folders, the repository and its ancestors, and not a link.
inline bool ValidateIsolatedTestRoot(const std::filesystem::path& candidate, const std::filesystem::path& repo_root,
                                     std::filesystem::path* canonical_out = nullptr) {
  if (candidate.empty() || !candidate.is_absolute() || HasForbiddenSegment(candidate) ||
      candidate == candidate.root_path() || repo_root.empty() || IsSystemDirectory(candidate)) {
    return false;
  }
  if (IsSameOrChildPath(candidate, repo_root) || IsSameOrChildPath(repo_root, candidate)) {
    return false;
  }
  std::error_code ec;
  if (!std::filesystem::is_directory(candidate, ec) || ec) {
    return false;
  }
  if (std::filesystem::exists(candidate / ".git", ec) || std::filesystem::exists(candidate / ".claude", ec)) {
    return false;
  }
  const auto canonical = std::filesystem::canonical(candidate, ec);
  if (ec || canonical.empty() || canonical == canonical.root_path() || HasForbiddenSegment(canonical) ||
      IsSystemDirectory(canonical)) {
    return false;
  }
  const auto canonical_repo = std::filesystem::weakly_canonical(repo_root, ec);
  if (ec || IsSameOrChildPath(canonical, canonical_repo) || IsSameOrChildPath(canonical_repo, canonical)) {
    return false;
  }
  if (canonical_out) {
    *canonical_out = canonical;
  }
  return true;
}

// A unique directory under the system temporary folder, removed only after it is proven to still be the directory
// that was created and to hold no link.
class IsolatedTempDir {
 public:
  IsolatedTempDir(std::string_view tag, std::filesystem::path repo_root, const std::filesystem::path& base = {})
      : repo_root_(std::move(repo_root)) {
    std::error_code ec;
    const auto parent = base.empty() ? std::filesystem::temp_directory_path(ec) : base;
    const std::filesystem::path prefix(tag);
    if (ec || prefix.empty() || prefix.has_root_path() || prefix.has_parent_path() || HasForbiddenSegment(prefix) ||
        !ValidateIsolatedTestRoot(parent, repo_root_, &parent_)) {
      return;
    }
    static std::atomic<unsigned> counter{0};
#if defined(_WIN32)
    const unsigned long pid = GetCurrentProcessId();
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    const auto tick = static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count());
    char suffix[80];
    std::snprintf(suffix, sizeof(suffix), "-%lu-%u-%llx", pid, counter.fetch_add(1), tick);
    const auto candidate = parent_ / (std::string(tag) + suffix);
    if (!std::filesystem::create_directory(candidate, ec) || ec) {
      return;
    }
    std::filesystem::path canonical;
    if (ValidateIsolatedTestRoot(candidate, repo_root_, &canonical) &&
        NormalizeForPrefixCompare(canonical) == NormalizeForPrefixCompare(candidate)) {
      root_ = canonical;
    } else {
      std::filesystem::remove(candidate, ec);
    }
  }

  IsolatedTempDir(const IsolatedTempDir&) = delete;
  IsolatedTempDir& operator=(const IsolatedTempDir&) = delete;

  ~IsolatedTempDir() { Cleanup(); }

  bool ok() const { return !root_.empty(); }
  const std::filesystem::path& path() const { return root_; }

  bool Cleanup() {
    if (!ok()) {
      return false;
    }
    std::filesystem::path canonical;
    if (!ValidateIsolatedTestRoot(root_, repo_root_, &canonical) ||
        NormalizeForPrefixCompare(canonical) != NormalizeForPrefixCompare(root_) ||
        NormalizeForPrefixCompare(canonical.parent_path()) != NormalizeForPrefixCompare(parent_)) {
      return false;
    }
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(canonical, ec), end; !ec && it != end; it.increment(ec)) {
      if (IsLinkOrReparse(it->path())) {
        return false;
      }
    }
    if (ec) {
      return false;
    }
    std::filesystem::remove_all(canonical, ec);
    if (ec) {
      return false;
    }
    root_.clear();
    return true;
  }

 private:
  std::filesystem::path repo_root_;
  std::filesystem::path parent_;
  std::filesystem::path root_;
};

// The temporary folder of this process and of every process it starts, until the scope ends.
class ScopedTemporaryFolder {
 public:
  explicit ScopedTemporaryFolder(const std::filesystem::path& folder) {
    for (const char* name : kNames) {
      old_.push_back(Read(name));
      Set(name, folder);
    }
  }
  ~ScopedTemporaryFolder() {
    for (size_t i = 0; i < old_.size(); ++i) {
      Set(kNames[i], old_[i]);
    }
  }
  ScopedTemporaryFolder(const ScopedTemporaryFolder&) = delete;
  ScopedTemporaryFolder& operator=(const ScopedTemporaryFolder&) = delete;

 private:
  static constexpr const char* kNames[] = {"TMP", "TEMP", "TMPDIR"};

#if defined(_WIN32)
  static std::optional<std::filesystem::path> Read(const char* name) {
    const std::wstring wide(name, name + std::char_traits<char>::length(name));
    std::wstring value(32768, L'\0');
    const DWORD length = GetEnvironmentVariableW(wide.c_str(), value.data(), DWORD(value.size()));
    if (length == 0 || length >= value.size()) {
      return std::nullopt;
    }
    value.resize(length);
    return std::filesystem::path(value);
  }
  static void Set(const char* name, const std::optional<std::filesystem::path>& value) {
    const std::wstring wide(name, name + std::char_traits<char>::length(name));
    SetEnvironmentVariableW(wide.c_str(), value ? value->c_str() : nullptr);
  }
#else
  static std::optional<std::filesystem::path> Read(const char* name) {
    const char* value = std::getenv(name);
    return value ? std::optional<std::filesystem::path>(value) : std::nullopt;
  }
  static void Set(const char* name, const std::optional<std::filesystem::path>& value) {
    if (value) {
      setenv(name, value->c_str(), 1);
    } else {
      unsetenv(name);
    }
  }
#endif

  std::vector<std::optional<std::filesystem::path>> old_;
};

// A test program's own temporary folder. Without one the program stops: it never works in the system folder itself.
class TestTemporaryRoot {
 public:
  TestTemporaryRoot(std::string_view tag, const std::filesystem::path& repo_root) : dir_(tag, repo_root) {
    if (dir_.ok()) {
      redirect_.emplace(dir_.path());
      std::error_code ec;
      const auto seen = std::filesystem::temp_directory_path(ec);
      if (!ec && NormalizeForPrefixCompare(std::filesystem::weakly_canonical(seen, ec)) ==
                     NormalizeForPrefixCompare(dir_.path())) {
        return;
      }
    }
    std::printf("BLOCKED: no isolated temporary folder for these tests\n");
    redirect_.reset();
    dir_.Cleanup();
    std::exit(kBlockedExitCode);
  }

  const std::filesystem::path& path() const { return dir_.path(); }

  // A child process that has just finished may still hold its program file for a moment.
  bool Cleanup() {
    redirect_.reset();
    for (int attempt = 0; attempt < 50; ++attempt) {
      if (dir_.Cleanup()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
  }

 private:
  IsolatedTempDir dir_;
  std::optional<ScopedTemporaryFolder> redirect_;
};

}  // namespace isolation
