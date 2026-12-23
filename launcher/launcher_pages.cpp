#include "launcher_pages.h"

#include <cfloat>
#include <optional>

#include <imgui.h>

#include "cfb_frame_rate.h"
#include "cfb_keyboard_player.h"
#include "game_process.h"
#include "localization/ui_text.h"
#include "options.h"
#include "render_resolution.h"
#include "settings.h"

namespace cfb {
namespace {

#ifdef _WIN32
constexpr char kShowLauncherHelp[] = "Off starts the game directly. Hold Shift while starting to bring it back.";
#else
constexpr char kShowLauncherHelp[] =
    "Off starts the game directly. Hold Shift while starting, or start the program with --launcher, to bring it back.";
#endif
constexpr char kPresentationHelp[] =
    "How the game's 16:9 picture fills a window or display of another shape. Letterbox keeps its shape with black "
    "bars; Stretch fills the window.";
constexpr char kUpscaleHelp[] =
    "Enlarges the game's picture to a bigger window with AMD FidelityFX Super Resolution 1. It has no effect when the "
    "window is the size of the game's picture (Graphics, Render resolution) or smaller.";
constexpr char kSharpenHelp[] =
    "Sharpens the final picture (AMD RCAS). It applies when the window is the game's size, or together with FSR 1 in a "
    "bigger window.";
constexpr char kRenderResolutionHelp[] =
    "The size the game draws its picture at; its menus and text keep their layout at every size. Above Native looks "
    "sharper and needs a faster graphics card and more video memory, below it is lighter. Sizes other than Native are "
    "experimental. Applies at the next game start.";
constexpr char kAntiAliasingHelp[] = "SMAA smooths jagged edges on the finished picture, at a small cost in performance.";
constexpr char kAnisotropyHelp[] = "Sharper textures on floors and walls seen at an angle. Game keeps the game's own filtering.";
constexpr char kFrameCounterHelp[] =
    "Shows the game's frame rate and frame time in a corner of the game: the frames the game itself rendered. When "
    "the window shows a different number a second, that rate follows: (60 presented).";
constexpr char kFpsInTitleHelp[] =
    "Shows the game's frame rate in the window title: Catherine: Full Body | FPS: 30.00. When the window shows a "
    "different number of presents a second, it follows in brackets: FPS: 120.00 (presented 60.00)";
constexpr char kResolutionInTitleHelp[] =
    "Shows the size the game draws its picture at (Graphics, Render resolution) in the window title: "
    "Catherine: Full Body | 1920x1080";
constexpr char kTextLanguageHelp[] =
    "Language of the game's menus, messages and subtitles. Applies at the next game start.";
constexpr char kSkipIntroHelp[] =
    "Skips the ATLUS and CRI logos and the opening movie when the game starts; the title screen follows. Story "
    "movies and the title screen's demo movie play as usual. Applies at the next game start.";
constexpr char kRemoveCutsceneBordersHelp[] =
    "Removes cinematic black bars from supported cutscenes while preserving the original aspect ratio. Pre-rendered "
    "movies with bars in the video itself keep them. Applies at the next game start.";
constexpr char kEnableDlcHelp[] =
    "Enable all additional characters, alternate voices and bonus content already included in the game files. "
    "Requires a game restart.";
constexpr char kTrophyNotificationsHelp[] =
    "On PS4 the system shows trophies, not the game; this PC version shows its own short notice in a corner when one is "
    "earned. It never pauses the game or takes its input. Off hides the notice; trophies are still earned and saved.";
constexpr char kNoClothesHelp[] =
    "Hides the clothes of the main characters and shows their bodies, using the game's own body models and a plain skin "
    "surface where the clothes are painted on the body. Off during Online Play; a model already on screen changes the "
    "next time the game loads it.";
constexpr char kAllowOverlayProgramsHelp[] =
    "For programs that draw over games (recording, chat, store and performance overlays). On, PLAY starts the game as a "
    "separate program from this launcher, so they can attach to it cleanly. Off starts the game the usual way.";
constexpr char kControllerPromptsHelp[] =
    "The button art and button names the game shows. Automatic shows PlayStation buttons for a DualShock or DualSense "
    "controller and Xbox buttons for any other controller, or when none is connected. Only the pictures and words "
    "change, never the bindings. Applies at the next game start.";
constexpr char kNintendoControlsHelp[] =
    "Swaps the positions of the confirm and cancel buttons and of the two other face buttons, so the game's Cross, "
    "Circle, Square and Triangle sit where a Nintendo controller's B, A, Y and X labels are. It follows the button "
    "positions, not the controller's brand, so it also applies to Steam Input's Xbox virtual controller. Your own "
    "bindings and CFB_PAD_MAP still apply on top. Applies at the next game start.";
constexpr char kKeyboardPlayerHelp[] =
    "The player the keyboard controls. Player 1 shares the first player with the first controller. Player 2 keeps "
    "the second player for the keyboard. Disabled turns the keyboard off as a game control; the launcher, text entry and "
    "hotkeys still work. Applies at the next game start.";
constexpr char kMappingHelp[] =
    "A controller that does nothing needs a line in the optional gamecontrollerdb.txt beside cfb.ini. The log names its "
    "GUID (joystick without a gamepad mapping). Read when the game starts.";
constexpr char kBindingsHelp[] =
    "Click a PS4 button, then press the controller button for it. Esc cancels. A controller button can press more than "
    "one PS4 button; L2 and R2 always follow their triggers too. CFB_PAD_MAP, when set, overrides these.";
constexpr char kLayoutHelp[] =
    "The PS4 button each Xbox input presses before any change. PlayStation controllers press their own buttons.";

} // namespace

void PresentationRows(trg::Ui& ui) {
    ui.Choice("Presentation", kPresentationHelp, kPresentationKey, "letterbox",
              {{"letterbox", "Letterbox"}, {"stretch", "Stretch"}}, 2);
    ui.Heading("Scaling and sharpening");
    ui.Toggle("Upscaling", kUpscaleHelp, kUpscaleKey, false, "Off", "FSR 1");
    ui.Toggle("Sharpening", kSharpenHelp, kSharpenKey, false, "Off", "On");
    ImGui::BeginDisabled(!ui.settings().GetBool(kSharpenKey, false));
    ui.SliderInt("Sharpening strength", "How strong the sharpening is.", kSharpenStrengthKey, kDefaultSharpenStrength, 0,
                 100, "%d%%", 5);
    ImGui::EndDisabled();
    ui.EndRows();
}

void GraphicsRows(trg::Ui& ui) {
    std::vector<trg::Option> resolutions;
    for (const CfbResolution& resolution : cfb_resolutions) {
        resolutions.push_back({resolution.key, resolution.name});
    }
    ui.Combo("Render resolution", kRenderResolutionHelp, kRenderResolutionKey, kNativeResolution, resolutions);
    ui.Toggle("Anti-aliasing", kAntiAliasingHelp, kAntiAliasingKey, false, "Off", "SMAA");
    ui.Combo("Texture filtering", kAnisotropyHelp, kAnisotropyKey, "0",
             {{"0", "Game"}, {"2", "2x"}, {"4", "4x"}, {"8", "8x"}, {"16", "16x"}});
    ui.EndRows();
}

void GameplayRows(trg::Ui& ui, bool separate_process_available) {
    // An unavailable choice is listed only while an older settings file still holds it, so it shows by name.
    const std::string current_rate = ui.settings().Get(kFrameRateKey, frame_rate::kDefault.id);
    std::vector<trg::Option> frame_rates;
    for (const frame_rate::Choice& choice : frame_rate::kChoices) {
        if (choice.available || current_rate == choice.id) frame_rates.push_back({choice.id, choice.label});
    }
    ui.Combo("Frame rate", frame_rate::kHelp, kFrameRateKey, frame_rate::kDefault.id, frame_rates);
    std::vector<trg::Option> languages;
    for (const TextLanguage& language : kTextLanguages) {
        languages.push_back({std::string(language.key), std::string(language.label)});
    }
    ui.Combo("Text Language", kTextLanguageHelp, kTextLanguageKey, kDefaultTextLanguage, languages);
    ui.Toggle("Frame rate in title", kFpsInTitleHelp, kFpsInTitleKey, false, "Off", "On");
    ui.Toggle("Render resolution in title", kResolutionInTitleHelp, kResolutionInTitleKey, false, "Off", "On");
    ui.Toggle("Frame counter", kFrameCounterHelp, kFrameCounterKey, false, "Hidden", "Shown");
    ui.Toggle("Skip Intro", kSkipIntroHelp, kSkipIntroKey, false, "Off", "On");
    ui.Toggle("Remove Cutscene Borders", kRemoveCutsceneBordersHelp, kRemoveCutsceneBordersKey, false, "Off", "On");
    ui.Toggle("Enable DLC Content", kEnableDlcHelp, kEnableDlcContentKey, false, "Off", "On");
    ui.Toggle("Trophy notifications", kTrophyNotificationsHelp, kTrophyNotificationsKey, true, "Off", "On");
    if (separate_process_available) {
        ui.Toggle("Allow overlay programs", kAllowOverlayProgramsHelp, kAllowOverlayProgramsKey, false, "Off", "On");
    }
    ui.Heading("Clothes");
    ui.Toggle("No Clothes", kNoClothesHelp, kNoClothesKey, false, "Off", "On");
    ui.EndRows();
}

std::string ControllersText(const std::vector<std::string>& names) {
    std::string text;
    for (const std::string& name : names) {
        text += (text.empty() ? "" : ", ") + (name.empty() ? std::string("Controller") : name);
    }
    return text.empty() ? "None connected. Xbox and PlayStation controllers work without setup." : text;
}

void ControllerRows(trg::Ui& ui, const std::vector<DetectedController>& controllers,
                    const std::function<void()>& open_mapping_folder) {
    std::vector<std::string> names;
    for (const DetectedController& controller : controllers) {
        names.push_back(controller.name);
    }
    const std::string connected = ControllersText(names);
    ui.Info("Controller", connected.c_str());
    ui.Combo("Controller prompts", kControllerPromptsHelp, kControllerPromptsKey, "auto",
             {{"auto", "Automatic (Recommended)"}, {"xbox", "Xbox"}, {"playstation", "PlayStation"}});
    ui.Toggle("Nintendo Controls", kNintendoControlsHelp, kNintendoControlsKey, false, "Off", "On");
    if (ui.ButtonRow("Controller mappings", kMappingHelp, "Open user folder") && open_mapping_folder) {
        open_mapping_folder();
    }
    std::vector<trg::Option> players;
    for (int player = 0; player < CFB_KEYBOARD_PLAYER_COUNT; ++player) {
        players.push_back({cfb_keyboard_player_name(player), cfb_keyboard_player_label(player)});
    }
    ui.Choice("Keyboard Player", kKeyboardPlayerHelp, kKeyboardPlayerKey, cfb_keyboard_player_name(CFB_KEYBOARD_PLAYER_1),
              players);
    if (ui.Section("Controller Assignment", true)) {
        DrawControllerAssignments(ui, GroupControllers(controllers));
        ui.EndRows();
    }
    if (ui.ConfirmRow("Controller options", "Puts Nintendo Controls, Keyboard Player and the controller assignments back to "
                      "their defaults.", "Reset to defaults", "Put these controller options back to their defaults?", "Reset")) {
        ResetControllerOptions(ui.settings());
        ui.SetStatus("Controller options reset to defaults.");
    }
}

PadBindingRequest ControllerBindingRows(trg::Ui& ui, int capturing) {
    PadBindingRequest request;
    if (ui.ConfirmRow("Controller defaults", "Puts every controller binding back to the standard layout.",
                      "Reset to defaults", "Put every controller button back to its default?", "Reset")) {
        ResetPads(ui.settings());
        ui.SetStatus("Controller bindings reset to defaults.");
    }
    if (ui.Section("Controller bindings", true)) {
        ui.Help(kBindingsHelp);
        const CfbPadBindings bindings = SavedPadBindings(ui.settings());
        for (int action = 0; action < CFB_PAD_COUNT; ++action) {
            ui.Row(cfb_pad_actions[action].label, nullptr);
            ImGui::PushID(cfb_pad_actions[action].ini_key);
            if (action == capturing) {
                if (ui.AccentButton("Press a controller button...  (Esc cancels)")) {
                    request.cancel = true;
                }
            } else if (ImGui::Button(Verbatim(PadBindingLabel(bindings, static_cast<CfbPadAction>(action))),
                                     ImVec2(-FLT_MIN, 0))) {
                request.begin = action;
            }
            ImGui::PopID();
        }
        ui.EndRows();
    }
    if (ui.Section("Default controller layout", false)) {
        ui.Help(kLayoutHelp);
        for (const PadLayoutRow& row : DefaultPadLayout()) {
            ui.Info(row.controller.c_str(), row.ps4.c_str());
        }
        ui.EndRows();
    }
    return request;
}

namespace {

void Run(const std::function<void()>& action) {
    if (action) action();
}

// Drawn right after the Install/Reinstall button: a click on it offers the two sources.
std::optional<InstallSource> InstallSourceMenu(bool open) {
    constexpr char kPopup[] = "install_source";
    const ImVec2 button_min = ImGui::GetItemRectMin(), button_max = ImGui::GetItemRectMax();
    if (open) ImGui::OpenPopup(kPopup);
    ImGui::SetNextWindowPos(ImVec2(button_min.x, button_max.y + 4.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(button_max.x - button_min.x, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    if (!ImGui::BeginPopup(kPopup)) return std::nullopt;
    std::optional<InstallSource> chosen;
    for (const InstallSource source : {InstallSource::kPackage, InstallSource::kFolder}) {
        if (ImGui::Selectable(InstallSourceLabel(source))) chosen = source;
        if (source == InstallSource::kPackage) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndPopup();
    return chosen;
}

} // namespace

std::string JoinWithDot(std::string_view left, std::string_view right) {
    return std::string(left) + " \xC2\xB7 " + std::string(right);
}

void PlayRows(trg::Ui& ui, const PlayPageView& view, const PlayPageActions& actions) {
    ui.StatusCard(view.ready ? trg::Status::kReady : trg::Status::kAttention, view.title.c_str(), view.detail.c_str());
    if (!view.update_note.empty()) {
        ui.Info("Update available", view.update_note.c_str());
    }
    if (!view.failure_title.empty()) {
        ui.Spacer(4);
        ImGui::PushStyleColor(ImGuiCol_Text, ui.theme().warn_dot);
        ImGui::TextUnformatted(Tr(view.failure_title.c_str()));
        ImGui::PopStyleColor();
        ui.Help(view.failure_text.c_str());
        ui.Spacer(4);
        if (view.failure_logged &&
            ui.ButtonRow("Diagnostics", "The log holds the technical details of this version.", "Open logs folder")) {
            Run(actions.open_logs);
        }
        if (view.failure_logged &&
            ui.ButtonRow("Report this build", "Opens Bug Report with this session's diagnostics selected. Nothing is sent "
                         "until you press Send report.", "Open Bug Report")) {
            Run(actions.report_build);
        }
    }
    if (!view.crash_lines.empty()) {
        std::string detail;
        for (size_t i = 1; i < view.crash_lines.size(); ++i) {
            detail += view.crash_lines[i] + (i + 1 < view.crash_lines.size() ? "\n" : "");
        }
        ui.Spacer(4);
        ui.StatusCard(trg::Status::kAttention, view.crash_lines.front().c_str(), detail.c_str());
        if (ui.ButtonRow("Crash files", "The previous session's log and minidump stay in the logs folder.", "Open logs folder")) {
            Run(actions.open_logs);
        }
        if (ui.ButtonRow("Report this crash", "Opens Bug Report with this session's log selected.", "Open Bug Report")) {
            Run(actions.report_crash);
        }
    }
    ui.Row("Game files", view.files_help.c_str());
    if (!view.install || !ui.TaskProgress(*view.install)) {
        const bool clicked = view.ready ? ImGui::Button(Tr("Reinstall game..."), ImVec2(-FLT_MIN, 0))
                                        : ui.AccentButton("Install game...");
        if (const std::optional<InstallSource> source = InstallSourceMenu(clicked); source && actions.install) {
            actions.install(*source);
        }
    }
    ui.Toggle("Show this launcher", kShowLauncherHelp, kShowLauncherKey, true, "Off", "On");
    ui.EndRows();
}

void AboutRows(trg::Ui& ui, const AboutPageView& view, const AboutPageActions& actions) {
    ui.SponsorCard(
        "This open source PC port is maintained and developed in my free time. If you enjoy the project and would "
        "like to support its continued development, you can sponsor my work on GitHub.",
        "Support is completely optional and helps support ongoing improvements and future projects.");
    ui.Paragraph(view.description.c_str());
    ui.Spacer(4);
    const auto folder_row = [&](const char* label, const char* help, const char* button, const std::filesystem::path& path) {
        if (ui.ButtonRow(label, help, button) && actions.open_folder) {
            actions.open_folder(path);
        }
    };
    if (!view.game_folder.empty()) {
        folder_row("Game files", "Where the prepared game is read from.", "Open game folder", view.game_folder);
    }
    folder_row("Saves and settings", "Settings, saves and caches.", "Open user folder", view.user_folder);
    if (!view.saves_folder.empty()) {
        folder_row("Save data", "The game's saves, one folder per user and game.", "Open save folder", view.saves_folder);
    }
    if (ui.ButtonRow("Settings file", "Launcher choices stored as plain text.", "Show settings file")) {
        Run(actions.show_settings_file);
    }
    if (ui.ConfirmRow("Reset settings", "Put the launcher and display settings back to their defaults.",
                      "Reset all settings", "Put every setting back to its default?", "Reset")) {
        Run(actions.reset_settings);
    }
    ui.Heading("Diagnostics");
    ui.Toggle("Detailed logging", "Keeps logs for normal sessions. Crash diagnostics are always preserved.",
              kDetailedLoggingKey, true);
    if (ui.ButtonRow("Logs folder", "Open the folder containing session and crash logs", "Open logs folder")) {
        Run(actions.open_logs);
    }
    ui.InfoGrid(view.facts);
    ui.Info("Libraries", view.libraries.c_str());
    ui.Link(view.repository.c_str(), view.repository_url);
}

} // namespace cfb
