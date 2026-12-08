#include "updater/update_platform.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <fstream>
#include <iterator>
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
#include <shellapi.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

extern char** environ;
#endif

#include "updater/sha256.h"
#include "updater/update_paths.h"

namespace trg::update {

unsigned long CurrentProcessId() {
#if defined(_WIN32)
  return GetCurrentProcessId();
#else
  return static_cast<unsigned long>(getpid());
#endif
}

#if defined(_WIN32)

std::vector<std::string> CurrentProcessArguments() {
  int count = 0;
  wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &count);
  if (!arguments) {
    return {};
  }
  std::vector<std::string> result;
  for (int i = 1; i < count; ++i) {
    const int length = WideCharToMultiByte(CP_UTF8, 0, arguments[i], -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) {
      result.emplace_back();
      continue;
    }
    std::string text(size_t(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, arguments[i], -1, text.data(), length, nullptr, nullptr);
    text.resize(size_t(length - 1));
    result.push_back(std::move(text));
  }
  LocalFree(arguments);
  return result;
}

std::filesystem::path CurrentExecutablePath() {
  std::vector<wchar_t> buffer(1024);
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), DWORD(buffer.size()));
    if (length == 0) {
      return {};
    }
    if (length < buffer.size()) {
      return std::filesystem::path(std::wstring(buffer.data(), length));
    }
    buffer.resize(buffer.size() * 2);
  }
}

bool HasOriginalAppImage(std::filesystem::path&) {
  return false;
}

namespace {

bool IsUpdateTestVariable(const wchar_t* entry) {
  const wchar_t* equals = std::wcschr(entry, L'=');
  if (!equals) {
    return false;
  }
  const int length = static_cast<int>(equals - entry);
  static constexpr const wchar_t* kNames[] = {
      L"CFB_UPDATE_TEST", L"CFB_UPDATE_TEST_CURRENT_VERSION", L"CFB_UPDATE_TEST_RELEASE_JSON",
      L"CFB_UPDATE_TEST_ASSET_SHA256"};
  for (const wchar_t* name : kNames) {
    if (CompareStringOrdinal(entry, length, name, static_cast<int>(std::wcslen(name)), TRUE) == CSTR_EQUAL) {
      return true;
    }
  }
  return false;
}

std::vector<wchar_t> FilteredEnvironment() {
  std::vector<wchar_t> result;
  LPWCH block = GetEnvironmentStringsW();
  if (!block) {
    return result;
  }
  for (const wchar_t* entry = block; *entry; entry += std::wcslen(entry) + 1) {
    if (IsUpdateTestVariable(entry)) {
      continue;
    }
    result.insert(result.end(), entry, entry + std::wcslen(entry) + 1);
  }
  FreeEnvironmentStringsW(block);
  result.push_back(L'\0');
  return result;
}

}  // namespace

bool LaunchApplication(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                       const std::filesystem::path& working_directory, std::string& error,
                       bool clear_update_test_environment) {
  auto quote = [](const std::wstring& argument) {
    if (argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
      return argument;
    }
    std::wstring quoted = L"\"";
    size_t backslashes = 0;
    for (const wchar_t c : argument) {
      if (c == L'\\') {
        ++backslashes;
      } else if (c == L'"') {
        quoted.append(backslashes * 2 + 1, L'\\');
        quoted += L'"';
        backslashes = 0;
      } else {
        quoted.append(backslashes, L'\\');
        backslashes = 0;
        quoted += c;
      }
    }
    quoted.append(backslashes * 2, L'\\');
    quoted += L'"';
    return quoted;
  };

  std::wstring command_line = quote(executable.wstring());
  for (const std::string& argument : arguments) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, argument.c_str(), int(argument.size()), nullptr, 0);
    std::wstring wide(size_t(std::max(length, 0)), L'\0');
    if (length > 0) {
      MultiByteToWideChar(CP_UTF8, 0, argument.c_str(), int(argument.size()), wide.data(), length);
    }
    command_line += L' ';
    command_line += wide.empty() ? L"\"\"" : quote(wide);
  }

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  std::vector<wchar_t> environment;
  DWORD creation_flags = 0;
  LPVOID environment_block = nullptr;
  if (clear_update_test_environment) {
    environment = FilteredEnvironment();
    if (environment.empty()) {
      error = "Could not prepare the program environment.";
      return false;
    }
    environment_block = environment.data();
    creation_flags |= CREATE_UNICODE_ENVIRONMENT;
  }
  if (!CreateProcessW(executable.c_str(), command_line.data(), nullptr, nullptr, FALSE, creation_flags,
                      environment_block, working_directory.c_str(), &startup, &process)) {
    error = "Could not start the program (" + std::to_string(GetLastError()) + ").";
    return false;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return true;
}

bool LaunchUpdateHelper(const std::filesystem::path& helper, const std::filesystem::path& job_file,
                        std::string& error) {
  if (!IsRegularFile(helper) || !IsRegularFile(job_file)) {
    error = "The update helper is missing from this installation.";
    return false;
  }
  return LaunchApplication(helper, {"--job", Utf8Path(job_file)}, job_file.parent_path(), error);
}

bool StartInterruptedInstallRecovery(const std::filesystem::path& install_dir, std::string& error) {
  const std::filesystem::path journal = install_dir / PathFromUtf8(kInstallJournalName);
  if (!IsRegularFile(journal)) {
    return false;
  }
  std::ifstream in(journal, std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (text.find("recovery_failed=1") != std::string::npos) {
    error = "An interrupted update could not be undone. Reinstall the release; player data was not touched.";
    return false;
  }
  const std::filesystem::path helper = install_dir / "trg-updater.exe";
  if (!IsRegularFile(helper)) {
    error = "An interrupted update needs the update helper, which is missing from this installation.";
    return false;
  }
  return LaunchApplication(helper, {"--recover", Utf8Path(install_dir), "--parent", std::to_string(CurrentProcessId())},
                           install_dir, error);
}

bool WaitForProcess(unsigned long pid, int timeout_ms, std::string& error) {
  HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
  if (!process) {
    if (GetLastError() == ERROR_INVALID_PARAMETER) {
      return true;
    }
    error = "The launcher process could not be opened.";
    return false;
  }
  const DWORD result = WaitForSingleObject(process, DWORD(timeout_ms));
  CloseHandle(process);
  if (result == WAIT_OBJECT_0) {
    return true;
  }
  error = result == WAIT_TIMEOUT ? "The launcher did not exit in time." : "Waiting for the launcher failed.";
  return false;
}

bool ApplyAppImageUpdate(const std::filesystem::path&, const std::filesystem::path&,
                         const std::vector<std::string>&, std::string& error) {
  error = "Automatic updates are only available in the Linux AppImage build.";
  return false;
}

#else

std::vector<std::string> CurrentProcessArguments() {
  std::vector<std::string> result;
  FILE* file = std::fopen("/proc/self/cmdline", "rb");
  if (!file) {
    return result;
  }
  std::vector<char> data;
  char buffer[4096];
  for (size_t count; (count = std::fread(buffer, 1, sizeof(buffer), file)) > 0;) {
    data.insert(data.end(), buffer, buffer + count);
  }
  std::fclose(file);
  size_t start = 0;
  bool first = true;
  for (size_t i = 0; i <= data.size(); ++i) {
    if (i == data.size() || data[i] == '\0') {
      if (!first) {
        result.emplace_back(data.data() + start, i - start);
      }
      first = false;
      start = i + 1;
    }
  }
  return result;
}

std::filesystem::path CurrentExecutablePath() {
  std::vector<char> buffer(1024);
  for (;;) {
    const ssize_t length = readlink("/proc/self/exe", buffer.data(), buffer.size());
    if (length <= 0) {
      return {};
    }
    if (size_t(length) < buffer.size()) {
      return std::filesystem::path(std::string(buffer.data(), size_t(length)));
    }
    buffer.resize(buffer.size() * 2);
  }
}

namespace {

namespace fs = std::filesystem;

constexpr std::string_view kSwapInfix = ".trg-update-";
constexpr std::string_view kJournalSuffix = ".trg-update.pending";
constexpr unsigned long long kSpaceMargin = 16ull << 20;

bool IsUpdateTestVariable(std::string_view name) {
  return name == "CFB_UPDATE_TEST" || name == "CFB_UPDATE_TEST_CURRENT_VERSION" ||
         name == "CFB_UPDATE_TEST_RELEASE_JSON" || name == "CFB_UPDATE_TEST_ASSET_SHA256";
}

// The running AppImage's runtime sets these; the restarted AppImage's runtime must set its own.
bool IsAppImageRuntimeVariable(std::string_view name) {
  return name == "APPIMAGE" || name == "APPDIR" || name == "ARGV0" || name == "OWD";
}

fs::path CanonicalOrEmpty(const fs::path& path) {
  std::error_code ec;
  const fs::path canonical = fs::canonical(path, ec);
  return ec ? fs::path() : canonical;
}

bool InsideRunningMount(const fs::path& path) {
  const char* mount = std::getenv("APPDIR");
  if (!mount || !*mount) {
    return false;
  }
  const fs::path root = CanonicalOrEmpty(mount);
  return !root.empty() && PathIsWithin(path, root);
}

class Descriptor {
 public:
  explicit Descriptor(int fd = -1) : fd_(fd) {}
  ~Descriptor() { Reset(); }
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  int get() const { return fd_; }
  int Release() {
    const int fd = fd_;
    fd_ = -1;
    return fd;
  }
  void Reset() {
    if (fd_ >= 0) {
      close(fd_);
    }
    fd_ = -1;
  }

 private:
  int fd_;
};

bool WriteAll(int fd, const char* data, size_t size) {
  while (size > 0) {
    const ssize_t written = write(fd, data, size);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    data += written;
    size -= size_t(written);
  }
  return true;
}

bool CopyDescriptor(int in, int out) {
  std::vector<char> buffer(size_t(1) << 20);
  for (;;) {
    const ssize_t got = read(in, buffer.data(), buffer.size());
    if (got < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    if (got == 0) {
      return true;
    }
    if (!WriteAll(out, buffer.data(), size_t(got))) {
      return false;
    }
  }
}

bool ExistsAt(int directory, const std::string& name) {
  struct stat status {};
  return fstatat(directory, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == 0;
}

// The lock holds only while the locked file is still the one under that name: its last owner may have removed it.
bool LockJournal(int directory, const std::string& name, int journal) {
  struct stat held {}, named {};
  return flock(journal, LOCK_EX | LOCK_NB) == 0 && fstat(journal, &held) == 0 &&
         fstatat(directory, name.c_str(), &named, AT_SYMLINK_NOFOLLOW) == 0 && held.st_dev == named.st_dev &&
         held.st_ino == named.st_ino;
}

void SyncDirectory(int directory) { fsync(directory); }

bool WriteJournal(int fd, const std::string& text) {
  if (ftruncate(fd, 0) != 0 || lseek(fd, 0, SEEK_SET) != 0 || !WriteAll(fd, text.data(), text.size())) {
    return false;
  }
  return fsync(fd) == 0;
}

std::string JournalText(const std::string& appimage, const std::string& temporary, const std::string& backup,
                        const char* state) {
  return "appimage=" + appimage + "\ntemporary=" + temporary + "\nbackup=" + backup + "\nstate=" + state + "\n";
}

std::string JournalValue(const std::string& text, std::string_view key) {
  size_t at = 0;
  while (at < text.size()) {
    const size_t end = std::min(text.find('\n', at), text.size());
    const std::string_view line(text.data() + at, end - at);
    if (line.size() > key.size() && line.substr(0, key.size()) == key && line[key.size()] == '=') {
      return std::string(line.substr(key.size() + 1));
    }
    at = end + 1;
  }
  return {};
}

// A swap's own hidden files: ".<appimage>.trg-update-<n>.<suffix>", nothing that could name another file.
bool IsSwapFileName(const std::string& candidate, const std::string& appimage, std::string_view suffix) {
  const std::string prefix = "." + appimage + std::string(kSwapInfix);
  return candidate.size() > prefix.size() + suffix.size() && candidate.compare(0, prefix.size(), prefix) == 0 &&
         candidate.compare(candidate.size() - suffix.size(), suffix.size(), suffix) == 0 &&
         candidate.find('/') == std::string::npos;
}

std::string JournalName(const std::string& appimage) { return "." + appimage + std::string(kJournalSuffix); }

// The journal is open and locked. Leaves the AppImage as the journal's run left it, or as it was before when the run
// stopped before the AppImage was replaced.
bool RecoverFromJournal(int directory, const std::string& appimage, int journal, std::string& error) {
  std::string text(4096, '\0');
  const ssize_t got = pread(journal, text.data(), text.size(), 0);
  if (got <= 0) {
    return true;
  }
  text.resize(size_t(got));
  const std::string temporary = JournalValue(text, "temporary");
  const std::string backup = JournalValue(text, "backup");
  if (JournalValue(text, "appimage") != appimage || !IsSwapFileName(temporary, appimage, ".tmp") ||
      !IsSwapFileName(backup, appimage, ".backup")) {
    error = "The update journal next to the AppImage is not valid; nothing was changed.";
    return false;
  }
  unlinkat(directory, temporary.c_str(), 0);
  if (!ExistsAt(directory, appimage) && ExistsAt(directory, backup)) {
    if (renameat(directory, backup.c_str(), directory, appimage.c_str()) != 0) {
      error = "The previous AppImage could not be restored from " + backup + ".";
      return false;
    }
  } else {
    unlinkat(directory, backup.c_str(), 0);
  }
  SyncDirectory(directory);
  return true;
}

void CloseSwap(AppImageSwap& swap, bool remove_journal) {
  if (remove_journal && swap.directory_fd >= 0 && !swap.journal_name.empty()) {
    unlinkat(swap.directory_fd, swap.journal_name.c_str(), 0);
    SyncDirectory(swap.directory_fd);
  }
  if (swap.journal_fd >= 0) {
    close(swap.journal_fd);
  }
  if (swap.directory_fd >= 0) {
    close(swap.directory_fd);
  }
  swap.journal_fd = -1;
  swap.directory_fd = -1;
}

bool SpawnProgram(const fs::path& executable, const std::vector<std::string>& arguments,
                  const fs::path& working_directory, bool restart_environment, std::string& error) {
  std::vector<std::string> storage;
  storage.reserve(arguments.size() + 1);
  storage.push_back(Utf8Path(executable));
  storage.insert(storage.end(), arguments.begin(), arguments.end());
  std::vector<char*> argv;
  argv.reserve(storage.size() + 1);
  for (std::string& argument : storage) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);
  std::vector<std::string> environment;
  std::vector<char*> envp;
  char** child_environment = environ;
  if (restart_environment) {
    for (char** entry = environ; entry && *entry; ++entry) {
      const std::string_view text(*entry);
      const std::string_view name = text.substr(0, text.find('='));
      if (!IsUpdateTestVariable(name) && !IsAppImageRuntimeVariable(name)) {
        environment.emplace_back(text);
      }
    }
    envp.reserve(environment.size() + 1);
    for (std::string& entry : environment) {
      envp.push_back(entry.data());
    }
    envp.push_back(nullptr);
    child_environment = envp.data();
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  const std::string directory = Utf8Path(working_directory);
  if (!directory.empty()) {
    posix_spawn_file_actions_addchdir_np(&actions, directory.c_str());
  }
  pid_t pid = 0;
  const int result = posix_spawn(&pid, storage.front().c_str(), &actions, nullptr, argv.data(), child_environment);
  posix_spawn_file_actions_destroy(&actions);
  if (result != 0) {
    error = "Could not start the program (" + std::to_string(result) + ").";
    return false;
  }
  return true;
}

}  // namespace

bool IsAppImageFile(const std::filesystem::path& path) {
  Descriptor file(open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
  if (file.get() < 0) {
    return false;
  }
  unsigned char head[11] = {};
  if (pread(file.get(), head, sizeof(head), 0) != ssize_t(sizeof(head))) {
    return false;
  }
  return head[0] == 0x7f && head[1] == 'E' && head[2] == 'L' && head[3] == 'F' && head[8] == 'A' && head[9] == 'I' &&
         head[10] == 2;
}

bool HasOriginalAppImage(std::filesystem::path& path) {
  const char* value = std::getenv("APPIMAGE");
  if (!value || !*value) {
    return false;
  }
  const fs::path given(value);
  if (!given.is_absolute()) {
    return false;
  }
  // A link the player started it through is followed: the file it names is the one replaced.
  const fs::path candidate = CanonicalOrEmpty(given);
  if (candidate.empty() || !IsRegularFile(candidate) || InsideRunningMount(candidate) || !IsAppImageFile(candidate)) {
    return false;
  }
  path = candidate;
  return true;
}

bool AppImageReplaceable(const std::filesystem::path& appimage, std::string& reason) {
  reason.clear();
  if (!appimage.is_absolute() || CanonicalOrEmpty(appimage) != appimage || !IsRegularFile(appimage)) {
    reason = "The AppImage to update is not a regular file at a resolved path.";
    return false;
  }
  if (InsideRunningMount(appimage)) {
    reason = "The AppImage's own read-only mount cannot be updated.";
    return false;
  }
  struct stat file {}, folder {};
  if (stat(appimage.c_str(), &file) != 0 || stat(appimage.parent_path().c_str(), &folder) != 0) {
    reason = "The AppImage or its folder cannot be read.";
    return false;
  }
  if (file.st_uid != geteuid()) {
    reason = "The AppImage belongs to another user, so it is not updated automatically.";
    return false;
  }
  // Other users could swap names under a shared folder (such as /tmp) between the checks and the replacement.
  if ((folder.st_mode & S_IWOTH) != 0 || folder.st_uid != geteuid()) {
    reason = "The AppImage's folder is shared with other users. Move the AppImage to a folder of your own to update it.";
    return false;
  }
  if (access(appimage.parent_path().c_str(), W_OK | X_OK) != 0) {
    reason = "The AppImage's folder is not writable, so the AppImage cannot be replaced.";
    return false;
  }
  return true;
}

bool SwapAppImage(const std::filesystem::path& downloaded, const std::filesystem::path& appimage, AppImageSwap& swap,
                  std::string& error) {
  error.clear();
  swap = AppImageSwap{};
  if (!AppImageReplaceable(appimage, error)) {
    return false;
  }
  if (!IsRegularFile(downloaded) || !IsAppImageFile(downloaded)) {
    error = "The downloaded update is not an AppImage.";
    return false;
  }
  if (CanonicalOrEmpty(downloaded) == appimage) {
    error = "The update was downloaded over the installed AppImage.";
    return false;
  }
  const std::string name = Utf8Path(appimage.filename());
  Descriptor directory(open(appimage.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  struct stat installed {};
  if (directory.get() < 0 || fstatat(directory.get(), name.c_str(), &installed, AT_SYMLINK_NOFOLLOW) != 0 ||
      !S_ISREG(installed.st_mode)) {
    error = "Cannot open the AppImage's folder.";
    return false;
  }
  const std::string journal_name = JournalName(name);
  Descriptor journal(openat(directory.get(), journal_name.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600));
  if (journal.get() < 0) {
    error = "Cannot write the update journal next to the AppImage.";
    return false;
  }
  if (!LockJournal(directory.get(), journal_name, journal.get())) {
    error = "Another update of this AppImage is already running.";
    return false;
  }
  if (!RecoverFromJournal(directory.get(), name, journal.get(), error)) {
    return false;
  }
  swap.appimage = appimage;
  swap.journal_name = journal_name;
  swap.directory_fd = directory.Release();
  swap.journal_fd = journal.Release();
  const auto fail = [&](const std::string& message, const std::string& temporary, const std::string& backup) {
    if (!temporary.empty()) {
      unlinkat(swap.directory_fd, temporary.c_str(), 0);
    }
    if (!backup.empty()) {
      unlinkat(swap.directory_fd, backup.c_str(), 0);
    }
    CloseSwap(swap, true);
    error = message;
    return false;
  };

  std::error_code ec;
  const std::uintmax_t size = fs::file_size(downloaded, ec);
  struct statvfs space {};
  if (ec || fstatvfs(swap.directory_fd, &space) != 0 ||
      static_cast<unsigned long long>(space.f_bavail) * space.f_frsize < size + kSpaceMargin) {
    return fail("There is not enough free space next to the AppImage for the update.", {}, {});
  }
  std::string temporary, backup;
  for (int attempt = 0; attempt < 100; ++attempt) {
    const std::string stem = "." + name + std::string(kSwapInfix) + std::to_string(CurrentProcessId()) + "-" +
                             std::to_string(attempt);
    if (!ExistsAt(swap.directory_fd, stem + ".tmp") && !ExistsAt(swap.directory_fd, stem + ".backup")) {
      temporary = stem + ".tmp";
      backup = stem + ".backup";
      break;
    }
  }
  if (temporary.empty()) {
    return fail("Cannot find a free temporary name next to the installed AppImage.", {}, {});
  }
  if (!WriteJournal(swap.journal_fd, JournalText(name, temporary, backup, "copy"))) {
    return fail("Cannot write the update journal next to the AppImage.", {}, {});
  }

  {
    Descriptor in(open(downloaded.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    Descriptor out(openat(swap.directory_fd, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                          0700));
    const mode_t mode = (installed.st_mode & 0777) | S_IXUSR;
    if (in.get() < 0 || out.get() < 0 || !CopyDescriptor(in.get(), out.get()) || fchmod(out.get(), mode) != 0 ||
        fsync(out.get()) != 0) {
      return fail("Cannot write the updated AppImage next to the installed one.", temporary, {});
    }
  }
  std::string hash_error;
  const std::string source_hash = Sha256FileHex(downloaded, hash_error);
  const std::string written_hash = Sha256FileHex(appimage.parent_path() / temporary, hash_error);
  if (source_hash.empty() || source_hash != written_hash || !IsAppImageFile(appimage.parent_path() / temporary)) {
    return fail("The updated AppImage could not be verified.", temporary, {});
  }

  if (linkat(swap.directory_fd, name.c_str(), swap.directory_fd, backup.c_str(), 0) != 0) {
    Descriptor in(openat(swap.directory_fd, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    Descriptor out(openat(swap.directory_fd, backup.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                          0700));
    if (in.get() < 0 || out.get() < 0 || !CopyDescriptor(in.get(), out.get()) ||
        fchmod(out.get(), installed.st_mode & 0777) != 0 || fsync(out.get()) != 0) {
      return fail("Cannot back up the installed AppImage.", temporary, backup);
    }
  }
  if (!WriteJournal(swap.journal_fd, JournalText(name, temporary, backup, "backup"))) {
    return fail("Cannot write the update journal next to the AppImage.", temporary, backup);
  }
  if (renameat(swap.directory_fd, temporary.c_str(), swap.directory_fd, name.c_str()) != 0) {
    return fail("Cannot replace the installed AppImage.", temporary, backup);
  }
  SyncDirectory(swap.directory_fd);
  WriteJournal(swap.journal_fd, JournalText(name, temporary, backup, "replaced"));
  swap.backup_name = backup;
  return true;
}

bool FinishAppImageSwap(AppImageSwap& swap, bool keep, std::string& error) {
  error.clear();
  if (swap.directory_fd < 0 || swap.backup_name.empty()) {
    CloseSwap(swap, false);
    error = "No AppImage update is in progress.";
    return false;
  }
  const std::string name = Utf8Path(swap.appimage.filename());
  bool done = true;
  if (keep) {
    unlinkat(swap.directory_fd, swap.backup_name.c_str(), 0);
  } else if (renameat(swap.directory_fd, swap.backup_name.c_str(), swap.directory_fd, name.c_str()) != 0) {
    error = "The previous AppImage could not be restored; it is kept as " + swap.backup_name + ".";
    done = false;
  }
  SyncDirectory(swap.directory_fd);
  // A failed restore keeps the journal, so the next start still knows which hidden files are this update's.
  CloseSwap(swap, done);
  return done;
}

bool RecoverAppImageSwap(const std::filesystem::path& appimage, std::string& error) {
  error.clear();
  const std::string name = Utf8Path(appimage.filename());
  Descriptor directory(open(appimage.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  if (directory.get() < 0) {
    return true;
  }
  const std::string journal_name = JournalName(name);
  Descriptor journal(openat(directory.get(), journal_name.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC));
  if (journal.get() < 0) {
    return errno == ENOENT;
  }
  if (!LockJournal(directory.get(), journal_name, journal.get())) {
    return true;
  }
  if (!RecoverFromJournal(directory.get(), name, journal.get(), error)) {
    return false;
  }
  unlinkat(directory.get(), journal_name.c_str(), 0);
  SyncDirectory(directory.get());
  return true;
}

bool LaunchApplication(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                       const std::filesystem::path& working_directory, std::string& error,
                       bool clear_update_test_environment) {
  return SpawnProgram(executable, arguments, working_directory, clear_update_test_environment, error);
}

bool LaunchUpdateHelper(const std::filesystem::path&, const std::filesystem::path&, std::string& error) {
  error = "The update helper is only used on Windows; the AppImage is replaced by the launcher itself.";
  return false;
}

bool StartInterruptedInstallRecovery(const std::filesystem::path&, std::string& error) {
  std::filesystem::path appimage;
  if (HasOriginalAppImage(appimage)) {
    RecoverAppImageSwap(appimage, error);
  }
  return false;
}

bool WaitForProcess(unsigned long pid, int timeout_ms, std::string& error) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (kill(pid_t(pid), 0) != 0 && errno == ESRCH) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  error = "The launcher did not exit in time.";
  return false;
}

bool ApplyAppImageUpdate(const std::filesystem::path& downloaded, const std::filesystem::path& appimage,
                         const std::vector<std::string>& arguments, std::string& error) {
  AppImageSwap swap;
  if (!SwapAppImage(downloaded, appimage, swap, error)) {
    return false;
  }
  std::string launch_error;
  if (!LaunchApplication(appimage, arguments, appimage.parent_path(), launch_error, true)) {
    std::string restore_error;
    FinishAppImageSwap(swap, false, restore_error);
    error = restore_error.empty() ? launch_error : launch_error + " " + restore_error;
    return false;
  }
  // The new AppImage already runs from the replaced file; a backup that cannot be removed is cleaned at next start.
  std::string finish_error;
  FinishAppImageSwap(swap, true, finish_error);
  return true;
}

#endif

}  // namespace trg::update
