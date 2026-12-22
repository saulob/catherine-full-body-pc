// Rows of the Display, Graphics and Controls pages that need nothing but the settings, kept apart from the launcher
// window so the headless tests draw the same rows.
#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "controller_assignment.h"
#include "install_source.h"
#include "trg/launcher.h"

namespace cfb {

// Presentation, then FSR 1 upscaling and RCAS sharpening with its strength (disabled while sharpening is off).
void PresentationRows(trg::Ui& ui);

// SMAA and forced texture filtering.
void GraphicsRows(trg::Ui& ui);

// The title readouts and the frame counter, Enable DLC Content, then Allow overlay programs where the game can run as
// its own process.
void GameplayRows(trg::Ui& ui, bool separate_process_available);

// "None connected..." or the connected controllers' names, in order.
std::string ControllersText(const std::vector<std::string>& names);

// The connected controllers, Controller prompts, Nintendo Controls, the optional gamecontrollerdb.txt with a button that
// opens the folder that holds it, Keyboard Player, then Controller Assignment with one row per connected model and the
// reset of these options.
void ControllerRows(trg::Ui& ui, const std::vector<DetectedController>& controllers,
                    const std::function<void()>& open_mapping_folder);

struct PadBindingRequest {
    int begin = -1;       // the PS4 button whose binding was clicked
    bool cancel = false;  // the waiting row was clicked again
};

// Controller defaults, one binding row per PS4 button (`capturing` shows the waiting prompt), then the default layout.
PadBindingRequest ControllerBindingRows(trg::Ui& ui, int capturing);

// The two parts around a UTF-8 middle dot (U+00B7), as in the Play page's "Ready to play" title.
std::string JoinWithDot(std::string_view left, std::string_view right);

struct PlayPageView {
    bool ready = false;
    std::string title, detail;
    std::string update_note;  // an update package of the installed build that is not installed yet
    std::string failure_title, failure_text;
    bool failure_logged = false;          // the failed install wrote its diagnostics to the log
    std::vector<std::string> crash_lines;  // the previous session's crash notice, title first
    std::string files_help;
    trg::Task* install = nullptr;
};

struct PlayPageActions {
    std::function<void(InstallSource)> install;
    std::function<void()> open_logs, report_build, report_crash;
};

// The game files' status, notices of a failed install or a crashed session, Install or Reinstall with the source to
// install from, Show this launcher.
void PlayRows(trg::Ui& ui, const PlayPageView& view, const PlayPageActions& actions);

struct AboutPageView {
    std::string description;
    std::filesystem::path game_folder;   // empty: not installed
    std::filesystem::path user_folder;
    std::filesystem::path saves_folder;  // empty: nothing saved yet
    std::vector<std::pair<std::string, std::string>> facts;
    std::string libraries, repository, repository_url;
};

struct AboutPageActions {
    std::function<void(const std::filesystem::path&)> open_folder;
    std::function<void()> show_settings_file, reset_settings, open_logs;
};

void AboutRows(trg::Ui& ui, const AboutPageView& view, const AboutPageActions& actions);

} // namespace cfb
