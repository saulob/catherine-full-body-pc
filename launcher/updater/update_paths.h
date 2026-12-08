#pragma once

#include <atomic>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace trg::update {

inline constexpr std::string_view kRecompLauncherManifest = "recomplauncher.json";
// Beside the launcher while an installation is being replaced; its presence means the replacement must be undone.
inline constexpr std::string_view kInstallJournalName = "trg-updater.pending";
// Other launchers delete any "trg-update-*" folder after a day, so this program's workspaces must not match that.
inline constexpr std::string_view kWorkspacePrefix = "catherine-full-body-update-";
inline constexpr std::string_view kWorkspaceOwnerName = "owner.txt";
inline constexpr std::string_view kWorkspaceOwner = "catherine-full-body-pc";

std::string Utf8Path(const std::filesystem::path& path);
std::filesystem::path PathFromUtf8(std::string_view text);

bool NormalizeRelativePath(std::string_view input, std::string& normalized, std::string* reason = nullptr);
bool IsSafeRelativePath(std::string_view path, std::string* reason = nullptr);
bool IsProtectedRelativePath(std::string_view normalized_path);
bool PathIsWithin(const std::filesystem::path& path, const std::filesystem::path& root);
bool IsRegularFile(const std::filesystem::path& path);
bool HasReparseAncestor(const std::filesystem::path& path, const std::filesystem::path& root);

bool MarkUpdateWorkspace(const std::filesystem::path& path);
// A real folder directly inside the temporary folder, named and marked as this program's.
bool IsUpdateWorkspace(const std::filesystem::path& path);
// Removes a workspace or a folder inside one. Anything else, or a tree holding a link, is refused.
bool RemoveUpdateFolder(const std::filesystem::path& path);
// Removes the workspaces untouched since `cutoff`, except those still holding a backup; `stop` ends the scan early.
void RemoveStaleUpdateWorkspaces(std::filesystem::file_time_type cutoff, const std::atomic<bool>* stop = nullptr);

}  // namespace trg::update
