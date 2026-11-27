// Waiting for a controller button on the Controls page: which button or trigger the player presses next.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "cfb_pad_bindings.h"

struct SDL_Gamepad;

namespace cfb {

// One sample of a gamepad: a bit per pressed SDL_GamepadButton and the trigger values (0..255).
struct PadSample {
    uint32_t buttons = 0;
    uint8_t left_trigger = 0, right_trigger = 0;
};

// The bindable button held in a sample, else a trigger pulled about halfway, else CFB_PAD_SOURCE_NONE.
int FirstPressedSource(const PadSample& sample);

struct PadCaptureResult {
    enum class Kind { kWaiting, kAssigned, kCancelled, kNoController };
    Kind kind = Kind::kWaiting;
    int source = CFB_PAD_SOURCE_NONE;
};

// A source must be the one held for this many updates in a row, so a one-frame glitch assigns nothing.
inline constexpr int kPadCaptureStableUpdates = 2;

class PadCapture {
public:
    // False when no controller is connected: nothing starts and the binding stays as it is.
    bool Begin(CfbPadAction action, size_t controllers);
    void Cancel();
    bool active() const { return action_.has_value(); }
    CfbPadAction action() const { return *action_; }

    // One frame of the controllers' state. A button held when the capture began (the one that opened the row) is
    // ignored until everything has been released. No controller left ends the capture.
    PadCaptureResult Update(std::span<const PadSample> controllers, bool escape);

private:
    std::optional<CfbPadAction> action_;
    bool armed_ = false;
    int candidate_ = CFB_PAD_SOURCE_NONE;
    int stable_ = 0;
};

// The controllers SDL reports, opened for the time a binding waits; new ones are picked up on every read.
class ControllerReader {
public:
    ControllerReader() = default;
    ControllerReader(const ControllerReader&) = delete;
    ControllerReader& operator=(const ControllerReader&) = delete;
    ~ControllerReader() { Close(); }
    static size_t Connected();
    std::vector<PadSample> Read();
    void Close();

private:
    std::vector<SDL_Gamepad*> open_;
};

} // namespace cfb
