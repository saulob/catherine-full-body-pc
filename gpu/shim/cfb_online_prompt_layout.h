// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace CfbOverlay {

struct OnlinePromptAnchor {
    float right;
    float baseline;
};

constexpr OnlinePromptAnchor PlaceOnlinePrompt(float x, float y, float width, float height, bool shortcut) {
    constexpr float kButtonRight = 0.759f, kButtonBaseline = 0.948f;
    constexpr float kStatusRight = 0.695f, kStatusBaseline = 0.935f;
    return {x + width * (shortcut ? kButtonRight : kStatusRight),
            y + height * (shortcut ? kButtonBaseline : kStatusBaseline)};
}

constexpr float OnlinePromptItalicOffset(float baseline, float y) {
    return (baseline - y) * 0.12f;
}

} // namespace CfbOverlay
