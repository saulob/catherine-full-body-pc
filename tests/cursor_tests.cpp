// Cursor visibility tests: the last-device state machine, the controller activity edges against the runtime's own
// stick and trigger conversion, and how window.cpp drives them. No window, no SDL.
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "cfb_cursor.h"
#include "cfb_pad_axes.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ++g_failures;                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
        }                                                                                                      \
    } while (0)

using CfbCursor::ControllerState;

constexpr std::uint32_t Bit(int button) {
    return 1u << button;
}

constexpr std::uint32_t kCross = Bit(0);
constexpr std::uint32_t kCircle = Bit(1);
constexpr std::uint32_t kDpadUp = Bit(2);

int TriggerAt(int units) {
    return units * 128;
}

bool Apply(CfbCursor::State& state, bool gameplay = true, bool focused = true, bool overlay = false) {
    state.Update(gameplay, focused, overlay);
    return state.Visible();
}

std::string ReadSource(const char* path) {
    std::ifstream file(std::string(CFB_SOURCE_DIR) + "/" + path, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

int Count(const std::string& text, const std::string& needle) {
    int count = 0;
    for (std::size_t pos = 0; (pos = text.find(needle, pos)) != std::string::npos; pos += needle.size()) {
        ++count;
    }
    return count;
}

void TestInitialVisible() {
    CfbCursor::State state;
    CHECK(state.Visible());
    CHECK(state.LastDevice() == CfbCursor::Device::Mouse);
    CHECK(!state.Update(true, true, false).has_value());
    CHECK(state.Visible());
}

void TestMouseActivityShows() {
    CfbCursor::State state;
    state.KeyboardActivity();
    CHECK(!Apply(state));

    state.MouseMoved();
    CHECK(Apply(state));
    state.KeyboardActivity();
    CHECK(!Apply(state));

    state.MouseButtonPressed();
    CHECK(Apply(state));
    state.KeyboardActivity();
    CHECK(!Apply(state));

    state.MouseWheelMoved();
    CHECK(Apply(state));
}

void TestKeyboardActivityHides() {
    CfbCursor::State state;
    CHECK(Apply(state));
    state.KeyboardActivity();
    CHECK(!Apply(state));
}

void TestKeyRepeatAndHostShortcuts() {
    CHECK(CfbCursor::IsGameplayKey(false, false));
    CHECK(!CfbCursor::IsGameplayKey(true, false));
    CHECK(!CfbCursor::IsGameplayKey(false, true));
    CHECK(!CfbCursor::IsGameplayKey(true, true));

    CfbCursor::State state;
    state.KeyboardActivity();
    CHECK(!Apply(state));
    state.KeyboardActivity();
    CHECK(!Apply(state));
    state.MouseMoved();
    CHECK(Apply(state));
}

void TestControllerButtonHides() {
    CfbCursor::State state;
    CfbCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.buttons = kCross;
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));

    CHECK(!filter.Update(pad));
    state.MouseMoved();
    CHECK(Apply(state));
    CHECK(!filter.Update(pad));
    CHECK(Apply(state));

    pad.buttons |= kCircle;
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));

    pad.buttons = 0;
    CHECK(!filter.Update(pad));
    pad.buttons = kDpadUp;
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));
}

void TestStickCrossing() {
    CfbCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.left_x = CfbCursor::kStickDeadzone - 1;
    CHECK(!filter.Update(pad));
    pad.left_x = CfbCursor::kStickDeadzone;
    CHECK(filter.Update(pad));

    pad.left_x = 0;
    CHECK(!filter.Update(pad));
    pad.left_x = -CfbCursor::kStickDeadzone;
    CHECK(filter.Update(pad));

    pad.left_x = 0;
    CHECK(!filter.Update(pad));
    pad.right_y = CfbCursor::kStickDeadzone;
    CHECK(filter.Update(pad));
}

void TestHeldStickDoesNotOverrideMouse() {
    CfbCursor::State state;
    CfbCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.left_x = CfbCursor::kStickDeadzone;
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));

    state.MouseMoved();
    CHECK(Apply(state));
    CHECK(!filter.Update(pad));
    CHECK(Apply(state));

    pad.left_x = 0;
    CHECK(!filter.Update(pad));
    pad.left_x = CfbCursor::kStickDeadzone;
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));
}

void TestTriggerCrossing() {
    CfbCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.left_trigger = TriggerAt(CfbCursor::kTriggerThreshold) + 127;
    CHECK(!filter.Update(pad));
    pad.left_trigger = TriggerAt(CfbCursor::kTriggerThreshold + 1);
    CHECK(filter.Update(pad));

    pad.left_trigger = 0;
    CHECK(!filter.Update(pad));
    pad.right_trigger = TriggerAt(CfbCursor::kTriggerThreshold + 1);
    CHECK(filter.Update(pad));
}

void TestHeldTriggerDoesNotOverrideMouse() {
    CfbCursor::State state;
    CfbCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.left_trigger = TriggerAt(CfbCursor::kTriggerThreshold + 1);
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));

    state.MouseMoved();
    CHECK(Apply(state));
    CHECK(!filter.Update(pad));
    CHECK(Apply(state));

    pad.left_trigger = TriggerAt(CfbCursor::kTriggerThreshold);
    CHECK(!filter.Update(pad));
    pad.left_trigger = TriggerAt(CfbCursor::kTriggerThreshold + 1);
    CHECK(filter.Update(pad));
    state.ControllerActivity();
    CHECK(!Apply(state));
}

void TestOverlayForcesVisible() {
    CfbCursor::State state;
    state.ControllerActivity();
    CHECK(!Apply(state));
    CHECK(Apply(state, true, true, true));
    CHECK(Apply(state, true, true, true));
    CHECK(!Apply(state, true, true, false));
    CHECK(state.LastDevice() == CfbCursor::Device::Controller);
}

void TestUiInputKeepsLastDevice() {
    CfbCursor::State state;
    state.ControllerActivity();
    CHECK(!Apply(state));
    CHECK(Apply(state, true, true, true));

    state.MouseMoved();
    state.MouseButtonPressed();
    state.KeyboardActivity();
    CHECK(Apply(state, true, true, true));
    CHECK(!Apply(state, true, true, false));
    CHECK(state.LastDevice() == CfbCursor::Device::Controller);

    CfbCursor::State keyboard;
    keyboard.KeyboardActivity();
    CHECK(!Apply(keyboard));
    CHECK(Apply(keyboard, true, true, true));
    keyboard.MouseMoved();
    CHECK(Apply(keyboard, true, true, true));
    keyboard.ControllerActivity();
    CHECK(Apply(keyboard, true, true, true));
    CHECK(!Apply(keyboard, true, true, false));
    CHECK(keyboard.LastDevice() == CfbCursor::Device::Keyboard);
}

void TestFocus() {
    CfbCursor::State state;
    state.ControllerActivity();
    CHECK(!Apply(state));
    CHECK(Apply(state, true, false, false));
    CHECK(!Apply(state, true, true, false));

    CHECK(Apply(state, true, false, true));
    CHECK(Apply(state, true, true, true));
    CHECK(!Apply(state, true, true, false));
}

void TestWindowedAndBorderless() {
    // Both modes share the same path.
    CfbCursor::State windowed;
    windowed.ControllerActivity();
    CHECK(!Apply(windowed));
    windowed.MouseMoved();
    CHECK(Apply(windowed));

    CfbCursor::State borderless;
    borderless.ControllerActivity();
    CHECK(!Apply(borderless));
    borderless.MouseMoved();
    CHECK(Apply(borderless));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(!window.empty());
    CHECK(!Contains(window, "SDL_WINDOW_FULLSCREEN"));
}

void TestLauncherUnaffected() {
    CfbCursor::State state;
    state.KeyboardActivity();
    CHECK(Apply(state, false, true, false));
    state.ControllerActivity();
    CHECK(Apply(state, false, true, false));
    CHECK(state.LastDevice() == CfbCursor::Device::Mouse);

    const std::string launcher = ReadSource("launcher/host.cpp");
    CHECK(!launcher.empty());
    CHECK(!Contains(launcher, "CfbCursor"));
}

void TestControllersIndependent() {
    CfbCursor::ControllerActivityFilter first;
    CfbCursor::ControllerActivityFilter second;
    ControllerState a;
    ControllerState b;
    a.buttons = kCross;
    CHECK(first.Update(a));
    CHECK(!first.Update(a));

    b.buttons = kCircle;
    CHECK(second.Update(b));
    CHECK(!second.Update(b));

    a.buttons |= kCircle;
    CHECK(first.Update(a));
    CHECK(!second.Update(b));
}

void TestNoTimeout() {
    CfbCursor::State state;
    state.MouseMoved();
    for (int i = 0; i < 10000; ++i) {
        state.Update(true, true, false);
    }
    CHECK(state.Visible());

    state.KeyboardActivity();
    CHECK(!Apply(state));
    for (int i = 0; i < 10000; ++i) {
        state.Update(true, true, false);
    }
    CHECK(!state.Visible());

    const std::string header = ReadSource("gpu/shim/cfb_cursor.h");
    CHECK(!header.empty());
    CHECK(!Contains(header, "chrono"));
    CHECK(!Contains(header, "kHideDelay"));
    CHECK(!Contains(header, "last_motion"));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(!window.empty());
    CHECK(!Contains(window, "kHideDelay"));
    CHECK(!Contains(window, "last_motion"));
}

// The cursor reacts to exactly the trigger values the runtime turns into an L2/R2 press.
void TestTriggerMatchesGame() {
    CHECK(CfbCursor::kTriggerThreshold == CFB_TRIGGER_PRESS);
    int mismatches = 0;
    for (int raw = 0; raw <= 32767; ++raw) {
        CfbCursor::ControllerActivityFilter left, right;
        ControllerState pad;
        pad.left_trigger = raw;
        const bool game_pressed = cfb_trigger_axis(static_cast<std::int16_t>(raw)) > CFB_TRIGGER_PRESS;
        mismatches += left.Update(pad) != game_pressed;
        pad.left_trigger = 0;
        pad.right_trigger = raw;
        mismatches += right.Update(pad) != game_pressed;
    }
    CHECK(mismatches == 0);
}

// A stick the game reads as centred never hides the cursor, so drift the game ignores cannot either.
void TestStickDriftTheGameIgnores() {
    CHECK(CfbCursor::kStickDeadzone > static_cast<int>(CFB_STICK_DEADZONE * 32767.0f));
    int centred_but_active = 0;
    for (int raw = -32768; raw <= 32767; ++raw) {
        CfbCursor::ControllerActivityFilter filter;
        ControllerState pad;
        pad.left_x = raw;
        if (cfb_stick_axis(static_cast<std::int16_t>(raw)) == 128 && filter.Update(pad)) ++centred_but_active;
    }
    CHECK(centred_but_active == 0);

    CfbCursor::State state;
    state.MouseMoved();
    CfbCursor::ControllerActivityFilter filter;
    ControllerState pad;
    std::uint32_t seed = 12345;
    int starts = 0;
    for (int i = 0; i < 10000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const int jitter = static_cast<int>(seed >> 24) % 64;
        pad.left_x = CfbCursor::kStickDeadzone - 1 - jitter;
        pad.left_y = -(CfbCursor::kStickDeadzone - 1) + jitter;
        pad.right_x = (i & 1) ? jitter : -jitter;
        pad.right_y = 1500;
        pad.left_trigger = TriggerAt(CfbCursor::kTriggerThreshold) + 127 - jitter;
        pad.right_trigger = jitter;
        if (filter.Update(pad)) {
            ++starts;
            state.ControllerActivity();
        }
        CHECK(Apply(state));
    }
    CHECK(starts == 0);
}

// Cursor thresholds only read the pad; the guest's stick and trigger values come from the runtime alone.
void TestCursorThresholdsLeaveGuestInputAlone() {
    CHECK(cfb_stick_axis(0) == 128);
    CHECK(cfb_stick_axis(32767) == 255 && cfb_stick_axis(-32768) == 0);
    CHECK(cfb_stick_axis(static_cast<std::int16_t>(CFB_STICK_DEADZONE * 32767.0f)) == 128);
    CHECK(cfb_stick_axis(5000) > 128 && 5000 < CfbCursor::kStickDeadzone);
    CHECK(cfb_trigger_axis(32767) == 255 && cfb_trigger_axis(0) == 0 && cfb_trigger_axis(-1) == 0);

    const std::string pad = ReadSource("src/runtime_pad.c");
    CHECK(!pad.empty());
    CHECK(!Contains(pad, "cfb_cursor.h") && !Contains(pad, "CfbCursor"));
    CHECK(Count(pad, "cfb_stick_axis(SDL_GetGamepadAxis(") == 4 && Count(pad, "cfb_trigger_axis(SDL_GetGamepadAxis(") == 2);
    CHECK(Contains(pad, "if (d->l2>CFB_TRIGGER_PRESS) d->buttons|=BTN_L2;"));
    CHECK(Contains(pad, "if (d->r2>CFB_TRIGGER_PRESS) d->buttons|=BTN_R2;"));
    const std::string header = ReadSource("gpu/shim/cfb_cursor.h");
    CHECK(!Contains(header, "cfb_pad_axes.h") && !Contains(header, "CFB_"));
}

void TestDiagonalsAndDirectionChanges() {
    CfbCursor::ControllerActivityFilter filter;
    ControllerState pad;
    pad.left_x = 6000;
    pad.left_y = -6000;
    CHECK(!filter.Update(pad));
    pad.left_x = CfbCursor::kStickDeadzone;
    CHECK(filter.Update(pad));
    pad.left_x = -CfbCursor::kStickDeadzone;
    CHECK(!filter.Update(pad));
    pad.left_x = 32767;
    CHECK(!filter.Update(pad));

    pad.left_x = 0;
    pad.left_y = 0;
    CHECK(!filter.Update(pad));
    pad.left_x = -20000;
    pad.left_y = 20000;
    CHECK(filter.Update(pad));
    pad.left_x = 20000;
    pad.left_y = -20000;
    CHECK(!filter.Update(pad));
}

// SDL_ShowCursor and SDL_HideCursor run only for a real change: Update reports each transition exactly once.
void TestNoRedundantVisibilityChanges() {
    CfbCursor::State state;
    bool shown = true;
    int changes = 0;
    const auto frame = [&](bool focused, bool overlay) {
        if (const auto visible = state.Update(true, focused, overlay)) {
            CHECK(*visible != shown);
            shown = *visible;
            ++changes;
        }
        CHECK(shown == state.Visible());
    };
    state.ControllerActivity();
    state.ControllerActivity();
    frame(true, false);
    for (int i = 0; i < 5; ++i) frame(true, false);
    state.KeyboardActivity();
    frame(true, false);
    state.MouseMoved();
    state.MouseMoved();
    frame(true, false);
    state.MouseWheelMoved();
    frame(true, false);
    frame(false, false);
    state.ControllerActivity();
    frame(false, false);
    frame(true, false);
    CHECK(changes == 3 && !shown);
}

void TestRepeatedOverlayTransitions() {
    CfbCursor::State controller;
    controller.ControllerActivity();
    CHECK(!Apply(controller));
    CHECK(!controller.Update(true, true, false).has_value());

    CfbCursor::State mouse;
    mouse.MouseMoved();
    CHECK(!mouse.Update(true, true, true).has_value());
    CHECK(!mouse.Update(true, true, false).has_value());
    CHECK(mouse.Visible() && mouse.LastDevice() == CfbCursor::Device::Mouse);

    CfbCursor::State keyboard;
    keyboard.KeyboardActivity();
    CHECK(!Apply(keyboard));
    int changes = 0;
    for (int i = 0; i < 50; ++i) {
        changes += keyboard.Update(true, true, true).has_value();
        CHECK(keyboard.Visible());
        changes += keyboard.Update(true, true, true).has_value();
        changes += keyboard.Update(true, true, false).has_value();
        CHECK(!keyboard.Visible());
    }
    CHECK(changes == 100);
    CHECK(keyboard.LastDevice() == CfbCursor::Device::Keyboard);

    // Overlay open while focus goes and comes back: closing it still restores the device from before.
    CfbCursor::State focus;
    focus.ControllerActivity();
    CHECK(!Apply(focus));
    CHECK(Apply(focus, true, true, true));
    CHECK(Apply(focus, true, false, true));
    CHECK(Apply(focus, true, true, true));
    CHECK(!Apply(focus, true, true, false));
}

// Minimized or behind another window the cursor is the system's; restored, the last device decides again.
void TestMinimizeAndRestore() {
    CHECK(CfbCursor::HasGameplayFocus(true, false));
    CHECK(!CfbCursor::HasGameplayFocus(true, true));
    CHECK(!CfbCursor::HasGameplayFocus(false, true));
    CHECK(!CfbCursor::HasGameplayFocus(false, false));

    CfbCursor::State state;
    state.KeyboardActivity();
    CHECK(!Apply(state));
    CHECK(Apply(state, true, CfbCursor::HasGameplayFocus(true, true), false));
    CHECK(Apply(state, true, CfbCursor::HasGameplayFocus(false, true), false));
    CHECK(!Apply(state, true, CfbCursor::HasGameplayFocus(true, false), false));
    CHECK(state.LastDevice() == CfbCursor::Device::Keyboard);

    state.MouseMoved();
    CHECK(Apply(state, true, CfbCursor::HasGameplayFocus(true, true), false));
    CHECK(Apply(state, true, CfbCursor::HasGameplayFocus(true, false), false));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(Contains(window, "CfbCursor::HasGameplayFocus((flags & SDL_WINDOW_INPUT_FOCUS) != 0, (flags & SDL_WINDOW_MINIMIZED) != 0)"));
}

// Window-relative motion from a moving or resizing window (F11, focus) is not mouse activity.
void TestPointerMotionFilter() {
    CfbCursor::PointerMotionFilter filter;
    CHECK(!filter.Moved(100, 200));
    CHECK(!filter.Moved(100, 200));
    CHECK(filter.Moved(101, 200));
    CHECK(filter.Moved(101, 199.5f));
    for (int i = 0; i < 1000; ++i) CHECK(!filter.Moved(101, 199.5f));

    CfbCursor::State state;
    state.KeyboardActivity();
    CHECK(!Apply(state));
    for (int i = 0; i < 20; ++i) {
        // Borderless and back with the pointer still: synthetic motion keeps the keyboard's hidden cursor.
        if (filter.Moved(101, 199.5f)) state.MouseMoved();
        CHECK(!Apply(state));
    }
    if (filter.Moved(140, 210)) state.MouseMoved();
    CHECK(Apply(state));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(Contains(window, "if (pointer_motion.Moved(desktop_x, desktop_y) && !ui) {"));
    CHECK(Count(window, "pointer_motion.Moved(") == 2);
    const std::size_t seed = window.find("pointer_motion.Moved(pointer_x, pointer_y);");
    CHECK(seed != std::string::npos && seed < window.find("WindowSDL::ApplyDisplayMode"));
}

// Connection and enumeration alone change nothing; a reconnected controller starts with nothing held.
void TestControllerConnectionAlone() {
    CfbCursor::State state;
    state.MouseMoved();
    CfbCursor::ControllerActivityFilter fresh;
    CHECK(!fresh.Update(ControllerState{}));
    CHECK(Apply(state));

    ControllerState pad;
    pad.buttons = kCross;
    {
        CfbCursor::ControllerActivityFilter before;
        CHECK(before.Update(pad));
        CHECK(!before.Update(pad));
    }
    CfbCursor::ControllerActivityFilter after;
    CHECK(after.Update(pad));
    CHECK(!after.Update(pad));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(Contains(window, "case SDL_EVENT_GAMEPAD_ADDED:\n    case SDL_EVENT_GAMEPAD_REMOVED:\n        pad_activity.erase(event.gdevice.which);\n        return false;"));
}

void TestHeldControllersAndMouse() {
    CfbCursor::State state;
    CfbCursor::ControllerActivityFilter first, second;
    ControllerState a, b;
    a.buttons = kCross;
    b.right_trigger = TriggerAt(CfbCursor::kTriggerThreshold + 10);
    b.right_x = -CfbCursor::kStickDeadzone;
    CHECK(first.Update(a));
    CHECK(second.Update(b));
    state.ControllerActivity();
    CHECK(!Apply(state));

    state.MouseMoved();
    CHECK(Apply(state));
    for (int i = 0; i < 100; ++i) {
        CHECK(!first.Update(a));
        CHECK(!second.Update(b));
    }
    CHECK(Apply(state));
    b.buttons = kDpadUp;
    CHECK(second.Update(b));
    state.ControllerActivity();
    CHECK(!Apply(state));
}

// How window.cpp feeds the state machine: one Show/Hide pair, only on a change, the cursor shown again when the
// window goes; input the overlay takes, repeats and host shortcuts never change the last device.
void TestWindowIntegration() {
    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(!window.empty());
    CHECK(Count(window, "SDL_HideCursor()") == 1 && Count(window, "SDL_ShowCursor()") == 2);
    const std::size_t update = window.find("if (const auto visible = cursor.Update(true, focused, CfbOverlay::CapturesInput())) {");
    CHECK(update != std::string::npos && window.find("SDL_HideCursor()") > update && window.find("SDL_ShowCursor()", update) > update);
    CHECK(Contains(window, "WindowSDL::~WindowSDL() {\n    SDL_ShowCursor();"));

    const std::size_t overlay = window.find("if (CfbOverlay::HandleEvent(event)) {");
    CHECK(overlay != std::string::npos);
    for (const char* change : {"cursor.ControllerActivity()", "cursor.MouseMoved()", "cursor.MouseButtonPressed()",
                               "cursor.MouseWheelMoved()", "cursor.KeyboardActivity()"}) {
        CHECK(window.find(change) > overlay && Count(window, change) == 1);
    }
    CHECK(Contains(window, "if (controller_activity && !ui) {"));
    CHECK(Contains(window, "CfbCursor::IsGameplayKey(event.key.repeat, host_shortcut) && !ui"));
    CHECK(Count(window, "UpdateCursor();") == 1);
}

void TestNoSecondGamepadPath() {
    const std::string header = ReadSource("gpu/shim/cfb_cursor.h");
    CHECK(!header.empty());
    CHECK(!Contains(header, "SDL_"));

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(!window.empty());
    CHECK(!Contains(window, "SDL_GetGamepads"));
    CHECK(!Contains(window, "SDL_OpenGamepad"));
    CHECK(Count(window, "SDL_InitSubSystem") == 1);
    CHECK(Count(window, "SDL_INIT_GAMEPAD") == 1);
}

} // namespace

int main() {
    TestInitialVisible();
    TestMouseActivityShows();
    TestKeyboardActivityHides();
    TestKeyRepeatAndHostShortcuts();
    TestControllerButtonHides();
    TestStickCrossing();
    TestHeldStickDoesNotOverrideMouse();
    TestTriggerCrossing();
    TestHeldTriggerDoesNotOverrideMouse();
    TestTriggerMatchesGame();
    TestStickDriftTheGameIgnores();
    TestCursorThresholdsLeaveGuestInputAlone();
    TestDiagonalsAndDirectionChanges();
    TestNoRedundantVisibilityChanges();
    TestRepeatedOverlayTransitions();
    TestMinimizeAndRestore();
    TestPointerMotionFilter();
    TestControllerConnectionAlone();
    TestHeldControllersAndMouse();
    TestWindowIntegration();
    TestOverlayForcesVisible();
    TestUiInputKeepsLastDevice();
    TestFocus();
    TestWindowedAndBorderless();
    TestLauncherUnaffected();
    TestControllersIndependent();
    TestNoTimeout();
    TestNoSecondGamepadPath();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
