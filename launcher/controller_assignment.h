// The Controller Assignment rows of the launcher's Controls page: which player each connected controller model plays.
// Saved as controller_assignments (src/cfb_pad_assign.h); the game applies it at the next start.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace trg {
class SettingsStore;
class Ui;
} // namespace trg

namespace cfb {

struct DetectedController {
    uint64_t key = 0; // cfb_pad_assign_key_from_guid: the same for every controller of one model
    std::string name;
    unsigned vendor = 0;
    unsigned product = 0;
    std::string type;           // "Xbox One", "Nintendo Switch Pro"...; empty when SDL does not say
    bool virtual_device = false; // a software device: Steam Input, DS4Windows, ViGEm
    int count = 1;
};

// One entry per model, in detection order, with how many controllers of it are connected.
std::vector<DetectedController> GroupControllers(const std::vector<DetectedController>& found);

// The name of an SDL_GamepadType for the row, "" for a plain one.
std::string GamepadTypeLabel(int sdl_gamepad_type);

// The saved list with `key` set to `request` (src/cfb_pad_assign.h); false, and nothing changed, when the list is full.
bool ApplyAssignment(trg::SettingsStore& settings, uint64_t key, int request);

// Drops the saved assignments of the models that are not in `detected`; returns how many.
size_t ForgetAbsentAssignments(trg::SettingsStore& settings, const std::vector<DetectedController>& detected);

// The requests the page offers: the players the game uses, then Disabled.
std::vector<int> OfferedRequests();

void DrawControllerAssignments(trg::Ui& ui, const std::vector<DetectedController>& detected);

} // namespace cfb
