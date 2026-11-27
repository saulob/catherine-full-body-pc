#include "pad_capture.h"

#include <algorithm>

#include <SDL3/SDL.h>

namespace cfb {
namespace {

uint8_t TriggerValue(SDL_Gamepad* gamepad, SDL_GamepadAxis axis) {
    return static_cast<uint8_t>(std::clamp(SDL_GetGamepadAxis(gamepad, axis) >> 7, 0, 255));
}

} // namespace

int FirstPressedSource(const PadSample& sample) {
    for (int button = 0; button < SDL_GAMEPAD_BUTTON_COUNT; ++button) {
        if (((sample.buttons >> button) & 1u) && cfb_pad_source_bindable(button)) {
            return button;
        }
    }
    if (sample.left_trigger >= 128) {
        return CFB_PAD_SOURCE_LEFT_TRIGGER;
    }
    if (sample.right_trigger >= 128) {
        return CFB_PAD_SOURCE_RIGHT_TRIGGER;
    }
    return CFB_PAD_SOURCE_NONE;
}

bool PadCapture::Begin(CfbPadAction action, size_t controllers) {
    if (controllers == 0) {
        return false;
    }
    action_ = action;
    armed_ = false;
    candidate_ = CFB_PAD_SOURCE_NONE;
    stable_ = 0;
    return true;
}

void PadCapture::Cancel() {
    action_.reset();
    armed_ = false;
    candidate_ = CFB_PAD_SOURCE_NONE;
    stable_ = 0;
}

PadCaptureResult PadCapture::Update(std::span<const PadSample> controllers, bool escape) {
    using Kind = PadCaptureResult::Kind;
    if (!action_) {
        return {};
    }
    if (escape) {
        Cancel();
        return {Kind::kCancelled, CFB_PAD_SOURCE_NONE};
    }
    if (controllers.empty()) {
        Cancel();
        return {Kind::kNoController, CFB_PAD_SOURCE_NONE};
    }
    int pressed = CFB_PAD_SOURCE_NONE;
    for (const PadSample& controller : controllers) {
        pressed = FirstPressedSource(controller);
        if (pressed != CFB_PAD_SOURCE_NONE) {
            break;
        }
    }
    if (pressed == CFB_PAD_SOURCE_NONE) {
        armed_ = true;
        candidate_ = CFB_PAD_SOURCE_NONE;
        stable_ = 0;
        return {};
    }
    if (!armed_) {
        return {};
    }
    stable_ = pressed == candidate_ ? stable_ + 1 : 1;
    candidate_ = pressed;
    if (stable_ < kPadCaptureStableUpdates) {
        return {};
    }
    Cancel();
    return {Kind::kAssigned, pressed};
}

size_t ControllerReader::Connected() {
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
        return 0;
    }
    int count = 0;
    SDL_free(SDL_GetGamepads(&count));
    return static_cast<size_t>(count);
}

std::vector<PadSample> ControllerReader::Read() {
    for (auto it = open_.begin(); it != open_.end();) {
        if (SDL_GamepadConnected(*it)) {
            ++it;
        } else {
            SDL_CloseGamepad(*it);
            it = open_.erase(it);
        }
    }
    int count = 0;
    SDL_JoystickID* ids = SDL_WasInit(SDL_INIT_GAMEPAD) ? SDL_GetGamepads(&count) : nullptr;
    for (int i = 0; ids && i < count; ++i) {
        SDL_Gamepad* gamepad = SDL_OpenGamepad(ids[i]);
        if (!gamepad) {
            continue;
        }
        if (std::find(open_.begin(), open_.end(), gamepad) == open_.end()) {
            open_.push_back(gamepad);
        } else {
            SDL_CloseGamepad(gamepad);
        }
    }
    SDL_free(ids);
    std::vector<PadSample> samples;
    for (SDL_Gamepad* gamepad : open_) {
        PadSample sample;
        for (int button = 0; button < SDL_GAMEPAD_BUTTON_COUNT; ++button) {
            if (SDL_GetGamepadButton(gamepad, static_cast<SDL_GamepadButton>(button))) {
                sample.buttons |= 1u << button;
            }
        }
        sample.left_trigger = TriggerValue(gamepad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
        sample.right_trigger = TriggerValue(gamepad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        samples.push_back(sample);
    }
    return samples;
}

void ControllerReader::Close() {
    for (SDL_Gamepad* gamepad : open_) {
        SDL_CloseGamepad(gamepad);
    }
    open_.clear();
}

} // namespace cfb
