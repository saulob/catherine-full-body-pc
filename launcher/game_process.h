// Windows, with Allow overlay programs on: Play starts the game as a new process of this program, so overlay programs
// attach to a clean game process instead of inheriting what entered the launcher's. Off keeps the game in this process.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace cfb {

inline constexpr char kGameProcessArgument[] = "--cfb-game";

#ifdef _WIN32
inline constexpr bool kSeparateGameProcessAvailable = true;
#else
inline constexpr bool kSeparateGameProcessAvailable = false;
#endif

bool SeparateGameProcessWanted(bool overlays_allowed, bool available = kSeparateGameProcessAvailable);

// launcher_arguments: this process's arguments, without the program. The game process gets them without the ones that
// choose the launcher, its renderer or the log, then --cfb-game and, when log_file is set, --log <log_file> (it
// continues that log).
std::vector<std::string> GameProcessArguments(const std::vector<std::string>& launcher_arguments,
                                              const std::string& log_file);

std::filesystem::path CurrentExecutablePath();
std::vector<std::string> CurrentProcessArguments();

#ifdef _WIN32
std::wstring WindowsCommandLine(const std::filesystem::path& executable, const std::vector<std::string>& arguments);
#endif

// Creates the game process suspended, in this process's folder and environment; cfb_resume_game_process starts it.
// One per launcher process. False, with the reason, when nothing was created.
bool CreateGameProcess(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                       std::string& error);

} // namespace cfb
