// SPDX-License-Identifier: GPL-2.0-or-later
// Swapchain decisions that need no Vulkan device (tests/present_tests.cpp).
#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>

namespace CfbPresent {

/// A swapchain acquire or present result as the frame sees it. OutOfDate also covers a lost surface on acquire.
enum class SwapResult { Success, Suboptimal, OutOfDate, Failure };

struct SwapStep {
    bool usable;   ///< acquire: the image can be drawn and presented; present: the image was queued for display
    bool recreate; ///< the swapchain is to be recreated before the next acquire
};

/// Values of VkResult.
inline constexpr int kVkSuccess = 0;
inline constexpr int kVkErrorUnknown = -13;
inline constexpr int kVkErrorDeviceLost = -4;
inline constexpr int kVkErrorSurfaceLost = -1000000000;
inline constexpr int kVkSuboptimal = 1000001003;
inline constexpr int kVkErrorOutOfDate = -1000001004;

inline SwapResult ClassifyAcquire(int vk_result) {
    switch (vk_result) {
    case kVkSuccess:
        return SwapResult::Success;
    case kVkSuboptimal:
        return SwapResult::Suboptimal;
    case kVkErrorOutOfDate:
    case kVkErrorSurfaceLost:
    case kVkErrorUnknown:
        return SwapResult::OutOfDate;
    default:
        return SwapResult::Failure;
    }
}

inline SwapResult ClassifyPresent(int vk_result) {
    switch (vk_result) {
    case kVkSuccess:
        return SwapResult::Success;
    case kVkSuboptimal:
        return SwapResult::Suboptimal;
    case kVkErrorOutOfDate:
        return SwapResult::OutOfDate;
    default:
        return SwapResult::Failure;
    }
}

/// Suboptimal is a success code: the acquired image is drawn and presented, and it asks for one recreation. A
/// replacement that is suboptimal again is kept until a clean frame, and suboptimal recreations stay kOptionalSpacing
/// presents apart, or a compositor that always reports it would get a new swapchain every frame. A required
/// recreation (out of date, resize, VSync, HDR, restore) is never held back.
class SwapchainHealth {
public:
    static constexpr std::uint32_t kOptionalSpacing = 240;

    SwapStep Acquire(SwapResult result) {
        clean_acquire = result == SwapResult::Success;
        return Step(result);
    }

    SwapStep Present(SwapResult result) {
        presents_since_optional = std::min(presents_since_optional + 1, kOptionalSpacing);
        if (result == SwapResult::Success && clean_acquire) {
            replaced_suboptimal = false;
        }
        return Step(result);
    }

    void Recreated() {
        const bool optional = recreate && suboptimal_only;
        replaced_suboptimal = optional;
        presents_since_optional = optional ? 0 : kOptionalSpacing;
        recreate = false;
        suboptimal_only = false;
        clean_acquire = false;
    }

    void RequestRecreation() {
        recreate = true;
        suboptimal_only = false;
    }

    bool NeedsRecreation() const {
        return recreate;
    }

private:
    SwapStep Step(SwapResult result) {
        switch (result) {
        case SwapResult::Success:
            return {true, recreate};
        case SwapResult::Suboptimal:
            if (!replaced_suboptimal && !recreate && presents_since_optional >= kOptionalSpacing) {
                recreate = true;
                suboptimal_only = true;
            }
            return {true, recreate};
        case SwapResult::OutOfDate:
            RequestRecreation();
            return {false, true};
        case SwapResult::Failure:
            break;
        }
        return {false, recreate};
    }

    bool recreate = false;
    bool suboptimal_only = false;     ///< only a suboptimal result asked for the pending recreation
    bool replaced_suboptimal = false; ///< this swapchain replaced a suboptimal one and stays even if suboptimal
    bool clean_acquire = false;
    std::uint32_t presents_since_optional = kOptionalSpacing;
};

struct Extent {
    std::uint32_t width;
    std::uint32_t height;

    bool HasArea() const {
        return width > 0 && height > 0;
    }
};

/// The swapchain size for a surface. Windows reports 0x0 for a minimized window while SDL keeps the last pixel size;
/// a surface sized by the swapchain (current width UINT32_MAX, Wayland) takes the window size within its limits.
inline Extent SwapchainExtent(Extent current, Extent min, Extent max, Extent window) {
    if (current.width != UINT32_MAX) {
        return current;
    }
    return {std::clamp(window.width, min.width, std::max(min.width, max.width)),
            std::clamp(window.height, min.height, std::max(min.height, max.height))};
}

struct WindowVisibility {
    bool minimized = false;
    bool hidden = false;

    std::uint8_t Pack() const {
        return std::uint8_t((minimized ? 1 : 0) | (hidden ? 2 : 0));
    }

    static WindowVisibility Unpack(std::uint8_t bits) {
        return {(bits & 1) != 0, (bits & 2) != 0};
    }
};

/// Whether the swap thread may acquire and present a frame now, and whether the swapchain is replaced first.
class PresentGate {
public:
    struct Step {
        bool present;
        bool recreate;
    };

    Step Update(WindowVisibility visibility, int window_width, int window_height, Extent swapchain_size,
                bool recreation_pending) {
        if (visibility.minimized || visibility.hidden || window_width <= 0 || window_height <= 0) {
            suspended = true;
            return {false, false};
        }
        // Some drivers keep answering success with the pre-minimize extent: replace it once on resume.
        const bool resumed = std::exchange(suspended, false);
        const bool resized =
            std::uint32_t(window_width) != swapchain_size.width || std::uint32_t(window_height) != swapchain_size.height;
        return {true, resumed || resized || recreation_pending};
    }

    bool Suspended() const {
        return suspended;
    }

private:
    bool suspended = false;
};

enum class FrameStart { Acquired, Suspended, Skipped };

/// The swap thread's steps before drawing a frame: VSync, the gate, a pending or required recreation, the acquire, and
/// one recreation and retry when the acquire finds the swapchain out of date.
template <typename Chain>
FrameStart StartFrame(PresentGate& gate, Chain& chain, WindowVisibility visibility, int width, int height) {
    chain.UpdateVsync();
    const PresentGate::Step step =
        gate.Update(visibility, width, height, {chain.GetWidth(), chain.GetHeight()}, chain.NeedsRecreation());
    if (!step.present || (step.recreate && !chain.Recreate(std::uint32_t(width), std::uint32_t(height)))) {
        return FrameStart::Suspended;
    }
    if (chain.AcquireNextImage()) {
        return FrameStart::Acquired;
    }
    return chain.Recreate(std::uint32_t(width), std::uint32_t(height)) && chain.AcquireNextImage()
               ? FrameStart::Acquired
               : FrameStart::Skipped;
}

} // namespace CfbPresent
