#include "game_process.h"

#include <cstdio>

#ifdef _WIN32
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
#include <cstring>
#include <fstream>
#include <iterator>
#include <unistd.h>
#endif

#include "cfb_launcher.h"
#include "utf8.h"

namespace cfb {
namespace {

bool ChoosesLauncher(const std::string& argument) {
    return argument == "--launcher" || argument == "--cfb-skip-launcher" || argument == kGameProcessArgument;
}

#ifdef _WIN32
std::wstring Wide(const std::string& text) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(length > 0 ? length : 0), L'\0');
    if (length > 0) {
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), wide.data(), length);
    }
    return wide;
}

// CommandLineToArgvW's rules: backslashes are literal unless they precede a quote.
std::wstring Quote(const std::wstring& argument) {
    if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return argument;
    }
    std::wstring quoted = L"\"";
    size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        quoted.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        backslashes = 0;
        quoted += c;
    }
    quoted.append(backslashes * 2, L'\\');
    quoted += L'"';
    return quoted;
}

PROCESS_INFORMATION g_game{};
#endif

} // namespace

bool SeparateGameProcessWanted(bool overlays_allowed, bool available) { return available && overlays_allowed; }

std::vector<std::string> GameProcessArguments(const std::vector<std::string>& launcher_arguments,
                                              const std::string& log_file) {
    std::vector<std::string> arguments;
    for (size_t i = 0; i < launcher_arguments.size(); ++i) {
        if (launcher_arguments[i] == "--log" || launcher_arguments[i] == "--launcher-renderer") {
            ++i;
        } else if (!ChoosesLauncher(launcher_arguments[i])) {
            arguments.push_back(launcher_arguments[i]);
        }
    }
    arguments.emplace_back(kGameProcessArgument);
    if (!log_file.empty()) {
        arguments.emplace_back("--log");
        arguments.push_back(log_file);
    }
    return arguments;
}

#ifdef _WIN32
std::filesystem::path CurrentExecutablePath() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    path.resize(length < path.size() ? length : 0);
    return std::filesystem::path(path);
}

std::vector<std::string> CurrentProcessArguments() {
    std::vector<std::string> arguments;
    int count = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &count);
    for (int i = 1; argv && i < count; ++i) {
        arguments.push_back(Utf8(std::filesystem::path(argv[i])));
    }
    if (argv) LocalFree(argv);
    return arguments;
}

std::wstring WindowsCommandLine(const std::filesystem::path& executable, const std::vector<std::string>& arguments) {
    std::wstring command_line = Quote(executable.wstring());
    for (const std::string& argument : arguments) {
        command_line += L' ';
        command_line += Quote(Wide(argument));
    }
    return command_line;
}

bool CreateGameProcess(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                       std::string& error) {
    if (g_game.hProcess) {
        error = "The game process was already created.";
        return false;
    }
    if (executable.empty()) {
        error = "The program's own path is unknown.";
        return false;
    }
    std::wstring command_line = WindowsCommandLine(executable, arguments);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command_line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                        nullptr, &startup, &process)) {
        error = "Windows could not start it (error " + std::to_string(GetLastError()) + ").";
        return false;
    }
    g_game = process;
    std::printf("Launcher: game process %lu created\n", process.dwProcessId);
    return true;
}
#else
namespace {

std::vector<std::string> g_game_command;

} // namespace

std::filesystem::path CurrentExecutablePath() {
    std::error_code ec;
    const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path() : self;
}

std::vector<std::string> CurrentProcessArguments() {
    std::ifstream in("/proc/self/cmdline", std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<std::string> arguments;
    size_t start = 0;
    for (size_t i = 0; i < data.size(); ++i) {
        if (data[i] == '\0') {
            if (start != 0) {
                arguments.emplace_back(data, start, i - start);
            }
            start = i + 1;
        }
    }
    return arguments;
}

bool CreateGameProcess(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                       std::string& error) {
    if (!g_game_command.empty()) {
        error = "The game process was already created.";
        return false;
    }
    if (executable.empty()) {
        error = "The program's own path is unknown.";
        return false;
    }
    if (access(executable.c_str(), X_OK) != 0) {
        error = "The program cannot be started again (" + std::string(std::strerror(errno)) + ").";
        return false;
    }
    g_game_command.push_back(executable.string());
    g_game_command.insert(g_game_command.end(), arguments.begin(), arguments.end());
    std::printf("Launcher: game process prepared; it replaces the launcher's process image\n");
    return true;
}
#endif

} // namespace cfb

extern "C" int cfb_resume_game_process(void) {
#ifdef _WIN32
    using cfb::g_game;
    if (!g_game.hProcess) {
        return 0;
    }
    const bool resumed = ResumeThread(g_game.hThread) != static_cast<DWORD>(-1);
    if (!resumed) {
        TerminateProcess(g_game.hProcess, 1);
    }
    CloseHandle(g_game.hThread);
    CloseHandle(g_game.hProcess);
    g_game = {};
    return resumed ? 1 : 0;
#else
    std::vector<std::string>& command = cfb::g_game_command;
    if (command.empty()) {
        return 0;
    }
    std::vector<char*> argv;
    for (std::string& argument : command) {
        argv.push_back(argument.data());
    }
    argv.push_back(nullptr);
    std::fflush(nullptr);
    execv(argv[0], argv.data());
    std::fprintf(stderr, "Launcher: the game process could not start (%s)\n", std::strerror(errno));
    command.clear();
    return 0;
#endif
}
