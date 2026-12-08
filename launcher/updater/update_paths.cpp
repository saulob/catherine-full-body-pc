#include "updater/update_paths.h"

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace trg::update {
namespace {

std::string Lower(std::string_view text) {
  std::string lower(text);
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  return lower;
}

bool IsReservedDeviceName(std::string_view segment) {
  const size_t dot = segment.find('.');
  const std::string stem = Lower(dot == std::string_view::npos ? segment : segment.substr(0, dot));
  if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") {
    return true;
  }
  if (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '1' && stem[3] <= '9') {
    return true;
  }
  return false;
}

bool SameComponent(const std::filesystem::path& left, const std::filesystem::path& right) {
#if defined(_WIN32)
  std::wstring a = left.native();
  std::wstring b = right.native();
  std::transform(a.begin(), a.end(), a.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
  std::transform(b.begin(), b.end(), b.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
  return a == b;
#else
  return left == right;
#endif
}

// Only links (symbolic links, junctions) count: OneDrive and other cloud folders put reparse points on ordinary
// files and folders.
bool IsLinkReparsePoint([[maybe_unused]] const std::filesystem::path& path) {
#if defined(_WIN32)
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
    return false;
  }
  WIN32_FIND_DATAW data;
  const HANDLE find = FindFirstFileW(path.c_str(), &data);
  if (find == INVALID_HANDLE_VALUE) {
    return true;
  }
  FindClose(find);
  return IsReparseTagNameSurrogate(data.dwReserved0);
#else
  return false;
#endif
}

// remove_all may walk through a junction, so a tree holding a link is left alone.
bool HoldsLink(const std::filesystem::path& folder) {
  std::error_code ec;
  const std::filesystem::file_status status = std::filesystem::symlink_status(folder, ec);
  if (status.type() == std::filesystem::file_type::not_found) {
    return false;
  }
  if (ec || std::filesystem::is_symlink(status) || IsLinkReparsePoint(folder)) {
    return true;
  }
  if (!std::filesystem::is_directory(status)) {
    return false;
  }
  for (std::filesystem::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->is_symlink(ec) || IsLinkReparsePoint(it->path())) {
      return true;
    }
  }
  return static_cast<bool>(ec);
}

// A backup holds the only copy of the files an interrupted update replaced; when in doubt it counts as held.
bool HoldsBackup(const std::filesystem::path& workspace) {
  const std::filesystem::path backup = workspace / "backup";
  std::error_code ec;
  if (std::filesystem::symlink_status(backup, ec).type() == std::filesystem::file_type::not_found) {
    return false;
  }
  const bool empty = std::filesystem::is_empty(backup, ec);
  return ec || !empty;
}

}  // namespace

std::string Utf8Path(const std::filesystem::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

std::filesystem::path PathFromUtf8(std::string_view text) {
  const std::u8string value(reinterpret_cast<const char8_t*>(text.data()), text.size());
  return std::filesystem::path(value);
}

bool NormalizeRelativePath(std::string_view input, std::string& normalized, std::string* reason) {
  normalized.clear();
  if (input.empty()) {
    if (reason) {
      *reason = "empty path";
    }
    return false;
  }
  if (input.front() == '/' || input.front() == '\\') {
    if (reason) {
      *reason = "absolute path";
    }
    return false;
  }
  if (input.size() >= 2 && input[1] == ':') {
    if (reason) {
      *reason = "drive-qualified path";
    }
    return false;
  }

  std::string path(input);
  std::replace(path.begin(), path.end(), '\\', '/');
  while (!path.empty() && path.back() == '/') {
    path.pop_back();
  }
  if (path.empty()) {
    if (reason) {
      *reason = "empty path";
    }
    return false;
  }
  if (path.size() > 1024) {
    if (reason) {
      *reason = "path too long";
    }
    return false;
  }

  size_t start = 0;
  while (start <= path.size()) {
    const size_t slash = path.find('/', start);
    const std::string_view segment =
        slash == std::string::npos ? std::string_view(path).substr(start) : std::string_view(path).substr(start, slash - start);
    if (segment.empty()) {
      if (reason) {
        *reason = "empty path segment";
      }
      return false;
    }
    if (segment == ".") {
      if (slash == std::string::npos) {
        if (reason) {
          *reason = "empty path segment";
        }
        return false;
      }
      start = slash + 1;
      continue;
    }
    if (segment == "..") {
      if (reason) {
        *reason = "path traversal";
      }
      return false;
    }
    if (segment.size() > 255) {
      if (reason) {
        *reason = "path segment too long";
      }
      return false;
    }
    for (const char c : segment) {
      const unsigned char byte = static_cast<unsigned char>(c);
      if (byte < 0x20 || c == ':' || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*') {
        if (reason) {
          *reason = "invalid character in path";
        }
        return false;
      }
    }
    if (segment.back() == '.' || segment.back() == ' ') {
      if (reason) {
        *reason = "invalid path segment ending";
      }
      return false;
    }
    if (IsReservedDeviceName(segment)) {
      if (reason) {
        *reason = "reserved path name";
      }
      return false;
    }
    if (!normalized.empty()) {
      normalized += '/';
    }
    normalized += segment;
    if (slash == std::string::npos) {
      break;
    }
    start = slash + 1;
  }
  return !normalized.empty();
}

bool IsSafeRelativePath(std::string_view path, std::string* reason) {
  std::string normalized;
  return NormalizeRelativePath(path, normalized, reason);
}

bool IsProtectedRelativePath(std::string_view normalized_path) {
  if (normalized_path == kRecompLauncherManifest) {
    return false;
  }
  static constexpr const char* kProtectedNames[] = {
      "game", "user", "logs", "cache", "build", "dist", "prepared", "extracted", "image", "savedata", "saves",
      "trophy", "trophies", "shader", "settings", "profiles", "online-instances", "sce_sys", "sce_module", ".git",
      ".claude"};
  static constexpr const char* kProtectedFiles[] = {
      "cfb.ini", "keys.json", "online_identity.ini", "bug_reports.json", "bug_report_pending.json",
      "gamecontrollerdb.txt", "gpu_probe.pending", "eboot.bin", "param.sfo", "boot.bin", "image.json", "imports.json",
      "trg-updater.log", "trg-updater.job", "bug_report_pending.lock", "trg-updater.pending"};
  // Releases ship programs, DLLs, text and images only: every data, settings and cache format is the player's.
  static constexpr const char* kProtectedExtensions[] = {
      ".pkg", ".sfo", ".self", ".sprx", ".prx", ".elf", ".cpk", ".psarc", ".plt", ".trp", ".sav", ".dat", ".log",
      ".dmp", ".pdb", ".ilk", ".obj", ".debug", ".bin", ".ini", ".json", ".key", ".spv", ".pipeline_cache", ".part",
      ".bak", ".tmp", ".corrupt", ".lock", ".pending", ".zip", ".7z", ".rar", ".tar", ".gz", ".appimage",
      ".cfb-work", ".cfb-old", ".cfb-commit", ".cfb-tmp"};

  const std::string path = Lower(normalized_path);
  size_t start = 0;
  while (start <= path.size()) {
    const size_t slash = path.find('/', start);
    const std::string segment =
        slash == std::string::npos ? path.substr(start) : path.substr(start, slash - start);
    if (segment == kRecompLauncherManifest) {
      return true;
    }
    for (const char* name : kProtectedNames) {
      if (segment == name) {
        return true;
      }
    }
    for (const char* name : kProtectedFiles) {
      const std::string_view file(name);
      // Also the program's own temporary copies, such as online_identity.ini.new123.
      if (segment == file || (segment.starts_with(file) && segment[file.size()] == '.')) {
        return true;
      }
    }
    if (slash == std::string::npos) {
      break;
    }
    start = slash + 1;
  }

  const size_t dot = path.rfind('.');
  const size_t slash = path.rfind('/');
  if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
    const std::string_view extension(path.data() + dot);
    for (const char* protected_extension : kProtectedExtensions) {
      if (extension == protected_extension) {
        return true;
      }
    }
  }
  return false;
}

bool PathIsWithin(const std::filesystem::path& path, const std::filesystem::path& root) {
  std::error_code ec;
  const std::filesystem::path canonical_root = std::filesystem::weakly_canonical(root, ec);
  if (ec || canonical_root.empty()) {
    return false;
  }
  const std::filesystem::path canonical_path = std::filesystem::weakly_canonical(path, ec);
  if (ec || canonical_path.empty()) {
    return false;
  }
  auto root_part = canonical_root.begin();
  auto path_part = canonical_path.begin();
  for (; root_part != canonical_root.end(); ++root_part, ++path_part) {
    if (path_part == canonical_path.end() || !SameComponent(*path_part, *root_part)) {
      return false;
    }
  }
  return true;
}

bool IsRegularFile(const std::filesystem::path& path) {
  std::error_code ec;
  const std::filesystem::file_status status = std::filesystem::symlink_status(path, ec);
  if (ec || status.type() != std::filesystem::file_type::regular) {
    return false;
  }
  return !IsLinkReparsePoint(path);
}

bool HasReparseAncestor(const std::filesystem::path& path, const std::filesystem::path& root) {
  std::error_code ec;
  const std::filesystem::path relative = path.lexically_relative(root);
  if (relative.empty() || *relative.begin() == "..") {
    return true;
  }
  std::filesystem::path current = root;
  const std::filesystem::path parents = relative.parent_path();
  for (const std::filesystem::path& component : parents) {
    current /= component;
    const std::filesystem::file_status status = std::filesystem::symlink_status(current, ec);
    if (status.type() == std::filesystem::file_type::not_found) {
      continue;
    }
    if (ec) {
      return true;
    }
    if (!std::filesystem::exists(status)) {
      continue;
    }
    if (std::filesystem::is_symlink(status) || IsLinkReparsePoint(current)) {
      return true;
    }
  }
  return IsLinkReparsePoint(root);
}

bool MarkUpdateWorkspace(const std::filesystem::path& path) {
  std::ofstream out(path / PathFromUtf8(kWorkspaceOwnerName), std::ios::binary | std::ios::trunc);
  out << kWorkspaceOwner;
  out.close();
  return !out.fail();
}

bool IsUpdateWorkspace(const std::filesystem::path& path) {
  if (!path.is_absolute() || !Utf8Path(path.filename()).starts_with(kWorkspacePrefix) || IsLinkReparsePoint(path)) {
    return false;
  }
  std::error_code ec;
  const std::filesystem::path temporary = std::filesystem::temp_directory_path(ec);
  if (ec || temporary.empty()) {
    return false;
  }
  const std::filesystem::path root = std::filesystem::canonical(temporary, ec);
  if (ec) {
    return false;
  }
  const std::filesystem::path resolved = std::filesystem::canonical(path, ec);
  if (ec || !SameComponent(resolved.parent_path(), root) || !SameComponent(resolved.filename(), path.filename())) {
    return false;
  }
  if (!std::filesystem::is_directory(std::filesystem::symlink_status(path, ec)) || ec) {
    return false;
  }
  const std::filesystem::path owner = path / PathFromUtf8(kWorkspaceOwnerName);
  if (!IsRegularFile(owner)) {
    return false;
  }
  std::ifstream in(owner, std::ios::binary);
  std::string text(kWorkspaceOwner.size() + 1, '\0');
  in.read(text.data(), std::streamsize(text.size()));
  text.resize(size_t(in.gcount()));
  return text == kWorkspaceOwner;
}

bool RemoveUpdateFolder(const std::filesystem::path& path) {
  const std::filesystem::path target = path.lexically_normal();
  std::filesystem::path workspace = target;
  while (workspace.has_relative_path() && !IsUpdateWorkspace(workspace)) {
    workspace = workspace.parent_path();
  }
  if (!workspace.has_relative_path() || !PathIsWithin(target, workspace) ||
      (target != workspace && HasReparseAncestor(target, workspace)) || HoldsLink(target)) {
    return false;
  }
  std::error_code ec;
  if (target == workspace) {
    // The owner file goes last, so a partly removed workspace is still recognised next time.
    std::vector<std::filesystem::path> entries;
    for (std::filesystem::directory_iterator it(workspace, ec), end; !ec && it != end; it.increment(ec)) {
      if (it->path().filename() != PathFromUtf8(kWorkspaceOwnerName)) {
        entries.push_back(it->path());
      }
    }
    for (const std::filesystem::path& entry : entries) {
      if (!ec) {
        std::filesystem::remove_all(entry, ec);
      }
    }
    if (ec) {
      return false;
    }
  }
  std::filesystem::remove_all(target, ec);
  return !ec;
}

void RemoveStaleUpdateWorkspaces(std::filesystem::file_time_type cutoff, const std::atomic<bool>* stop) {
  std::error_code ec;
  const std::filesystem::path root = std::filesystem::temp_directory_path(ec);
  if (ec || root.empty()) {
    return;
  }
  std::vector<std::filesystem::path> stale;
  const auto stopped = [stop] { return stop && stop->load(); };
  for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end && !stopped(); it.increment(ec)) {
    std::error_code entry_error;
    // The listing's cached time can lag behind the folder's own.
    if (IsUpdateWorkspace(it->path()) && !HoldsBackup(it->path()) &&
        std::filesystem::last_write_time(it->path(), entry_error) < cutoff && !entry_error) {
      stale.push_back(it->path());
    }
  }
  for (const std::filesystem::path& workspace : stale) {
    if (stopped()) {
      return;
    }
    RemoveUpdateFolder(workspace);
  }
}

}  // namespace trg::update
