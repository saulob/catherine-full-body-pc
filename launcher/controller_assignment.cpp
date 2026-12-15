#include "controller_assignment.h"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>

#include "cfb_keyboard_player.h"
#include "cfb_pad_assign.h"
#include "localization/ui_text.h"
#include "settings.h"
#include "trg/launcher.h"
#include "trg/settings.h"

namespace cfb {
namespace {

constexpr char kHelp[] =
    "Chooses the player each connected controller plays. Auto keeps the automatic order. Controllers that Steam Input, "
    "DS4Windows or ViGEm add are listed like any other; set one to Disabled to leave it out. An assignment covers every "
    "controller of the same model, is kept while the controller is unplugged and applies at the next game start. The "
    "game has two players. Keyboard Player set to Player 2 keeps the second player for the keyboard unless a controller is "
    "assigned to it.";
constexpr char kConflictHelp[] =
    "Two controllers ask for the same player: the first one detected gets it, and the other takes a free player.";
constexpr char kIdenticalHelp[] = "identical controllers: Disabled covers all of them, a player goes to the first detected.";
constexpr char kAbsentHelp[] = "saved for controllers that are not connected.";

CfbPadRequests Saved(const trg::SettingsStore& settings) {
    CfbPadRequests saved;
    cfb_pad_assign_parse(settings.Get(kControllerAssignmentsKey, "").c_str(), &saved);
    return saved;
}

void Store(trg::SettingsStore& settings, const CfbPadRequests& requests) {
    char text[CFB_PAD_ASSIGN_MAX * 32];
    cfb_pad_assign_format(&requests, text, sizeof(text));
    settings.Set(kControllerAssignmentsKey, text);
}

std::string ModelText(const DetectedController& controller) {
    char ids[16];
    std::snprintf(ids, sizeof(ids), "%04x:%04x", controller.vendor & 0xffffu, controller.product & 0xffffu);
    std::string text = ids;
    if (!controller.type.empty()) {
        text += "  " + controller.type;
    }
    if (controller.virtual_device) {
        text += "  " + std::string(Tr("virtual device"));
    }
    if (controller.count > 1) {
        text += "  x" + std::to_string(controller.count) + "  " + Tr(kIdenticalHelp);
    }
    return text;
}

// Device names come from the driver and can be long; a label never widens the row.
std::string FitLabel(std::string text) {
    const float room = ImGui::GetContentRegionAvail().x * 0.46f - 2.0f * ImGui::GetStyle().CellPadding.x -
                       16.0f * ImGui::GetFontSize() / 15.0f;
    const auto fits = [&](const std::string& candidate) { return ImGui::CalcTextSize(candidate.c_str()).x <= room; };
    if (!fits(text)) {
        while (!text.empty()) {
            do {
                text.pop_back();
            } while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xc0u) == 0x80u);
            if (fits(text + "...")) {
                break;
            }
        }
        text += "...";
    }
    return text;
}

} // namespace

std::string GamepadTypeLabel(int sdl_gamepad_type) {
    switch (sdl_gamepad_type) {
    case SDL_GAMEPAD_TYPE_XBOX360: return "Xbox 360";
    case SDL_GAMEPAD_TYPE_XBOXONE: return "Xbox One";
    case SDL_GAMEPAD_TYPE_PS3: return "PlayStation 3";
    case SDL_GAMEPAD_TYPE_PS4: return "PlayStation 4";
    case SDL_GAMEPAD_TYPE_PS5: return "PlayStation 5";
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: return "Nintendo Switch Pro";
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return "Nintendo Joy-Con";
    default: return std::string();
    }
}

std::vector<DetectedController> GroupControllers(const std::vector<DetectedController>& found) {
    std::vector<DetectedController> grouped;
    for (const DetectedController& controller : found) {
        const auto same = std::find_if(grouped.begin(), grouped.end(),
                                       [&](const DetectedController& other) { return other.key == controller.key; });
        if (same == grouped.end()) {
            grouped.push_back(controller);
            grouped.back().count = std::max(controller.count, 1);
        } else {
            same->count += std::max(controller.count, 1);
        }
    }
    return grouped;
}

bool ApplyAssignment(trg::SettingsStore& settings, uint64_t key, int request) {
    CfbPadRequests saved = Saved(settings);
    if (!cfb_pad_assign_set(&saved, key, request)) {
        return false;
    }
    Store(settings, saved);
    return true;
}

size_t ForgetAbsentAssignments(trg::SettingsStore& settings, const std::vector<DetectedController>& detected) {
    CfbPadRequests saved = Saved(settings);
    size_t forgotten = 0;
    for (const CfbPadRequest& entry : std::vector<CfbPadRequest>(saved.entries, saved.entries + saved.count)) {
        const bool present = std::any_of(detected.begin(), detected.end(),
                                         [&](const DetectedController& controller) { return controller.key == entry.key; });
        if (!present && cfb_pad_assign_set(&saved, entry.key, CFB_PAD_REQUEST_AUTO)) {
            ++forgotten;
        }
    }
    if (forgotten > 0) {
        Store(settings, saved);
    }
    return forgotten;
}

std::vector<int> OfferedRequests() {
    std::vector<int> requests{CFB_PAD_REQUEST_AUTO};
    for (int player = 1; player <= CFB_LOCAL_PLAYERS; ++player) {
        requests.push_back(player);
    }
    requests.push_back(CFB_PAD_REQUEST_DISABLED);
    return requests;
}

void DrawControllerAssignments(trg::Ui& ui, const std::vector<DetectedController>& detected) {
    trg::SettingsStore& settings = ui.settings();
    const CfbPadRequests saved = Saved(settings);
    const std::vector<int> offered = OfferedRequests();
    ui.Help(kHelp);
    if (detected.empty()) {
        ui.Info("Detected controllers", "None. Connect a controller to assign it a player.");
    }
    int asking[5] = {};
    for (size_t i = 0; i < detected.size(); ++i) {
        const DetectedController& controller = detected[i];
        const int request = cfb_pad_assign_lookup(&saved, controller.key);
        if (request > 0 && request < 5) {
            ++asking[request];
        }
        int same_name = 0;
        for (size_t j = 0; j < i; ++j) {
            same_name += detected[j].name == controller.name;
        }
        const std::string label =
            FitLabel(controller.name) + (same_name ? " (" + std::to_string(same_name + 1) + ")" : std::string());
        ui.Row(Verbatim(label), Verbatim(ModelText(controller)));
        char key_text[17];
        cfb_pad_assign_key_text(controller.key, key_text);
        ImGui::PushID(key_text);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##assignment", Tr(cfb_pad_request_label(request)))) {
            for (const int option : offered) {
                const bool selected = option == request;
                if (ImGui::Selectable(Tr(cfb_pad_request_label(option)), selected) && !selected &&
                    !ApplyAssignment(settings, controller.key, option)) {
                    ui.SetStatus("The list of saved assignments is full. Forget the ones that are not connected first.");
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopID();
    }
    if (std::any_of(std::begin(asking), std::end(asking), [](int players) { return players > 1; })) {
        ui.Help(kConflictHelp);
    }
    size_t absent = 0;
    for (size_t i = 0; i < saved.count; ++i) {
        absent += std::none_of(detected.begin(), detected.end(),
                               [&](const DetectedController& c) { return c.key == saved.entries[i].key; });
    }
    if (absent > 0) {
        const std::string help = std::to_string(absent) + " " + Tr(kAbsentHelp);
        if (ui.ConfirmRow("Saved assignments", Verbatim(help), "Forget",
                          "Forget the assignments of controllers that are not connected?", "Forget")) {
            ForgetAbsentAssignments(settings, detected);
            ui.SetStatus("Forgot the assignments of controllers that are not connected.");
        }
    }
}

} // namespace cfb
