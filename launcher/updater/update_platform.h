#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace trg::update {

unsigned long CurrentProcessId();
std::vector<std::string> CurrentProcessArguments();
std::filesystem::path CurrentExecutablePath();

bool HasOriginalAppImage(std::filesystem::path& path);
bool LaunchApplication(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                       const std::filesystem::path& working_directory, std::string& error,
                       bool clear_update_test_environment = false);
bool LaunchUpdateHelper(const std::filesystem::path& helper, const std::filesystem::path& job_file,
                        std::string& error);
bool ApplyAppImageUpdate(const std::filesystem::path& downloaded, const std::filesystem::path& appimage,
                         const std::vector<std::string>& arguments, std::string& error);
// True when an interrupted update was handed to the installation's helper; the launcher must then exit.
bool StartInterruptedInstallRecovery(const std::filesystem::path& install_dir, std::string& error);
bool WaitForProcess(unsigned long pid, int timeout_ms, std::string& error);

#if !defined(_WIN32)
// An AppImage replaced in its own folder, with the previous file kept as a hidden backup and a journal beside it that
// is locked for the whole swap (one update at a time per AppImage).
struct AppImageSwap {
  std::filesystem::path appimage;
  std::string backup_name;
  std::string journal_name;
  int directory_fd = -1;
  int journal_fd = -1;
};

// An ELF file carrying the type 2 AppImage magic ("AI\2" at offset 8).
bool IsAppImageFile(const std::filesystem::path& path);
// The AppImage the updater may replace: the original file (never inside the running mount $APPDIR) in a writable
// folder; `reason` says why not.
bool AppImageReplaceable(const std::filesystem::path& appimage, std::string& reason);
bool SwapAppImage(const std::filesystem::path& downloaded, const std::filesystem::path& appimage, AppImageSwap& swap,
                  std::string& error);
// keep: the update stands and the backup goes; otherwise the backup is put back. Releases the lock either way.
bool FinishAppImageSwap(AppImageSwap& swap, bool keep, std::string& error);
// Completes a swap an earlier run left behind (its journal): the backup is restored only when the AppImage is gone.
bool RecoverAppImageSwap(const std::filesystem::path& appimage, std::string& error);
#endif

}  // namespace trg::update
