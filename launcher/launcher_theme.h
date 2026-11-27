// The launcher's palette (0xRRGGBB): Catherine's pink on a dark plum night. The accent itself is src/cfb_accent.h,
// shared with the game's frame counter and dialogs.
#pragma once

namespace cfb::palette {

inline constexpr int kAccentHot = 0xE74791;
inline constexpr int kActionPressed = 0xA81F5D;
inline constexpr int kActionEdge = 0x5C0F37;
// Logical pixels of the edge around the selected page, PLAY and accent buttons.
inline constexpr float kActionEdgeWidth = 1.5f;
inline constexpr int kActionLink = 0xF59AC6;
inline constexpr int kOnAction = 0xFFFFFF;

inline constexpr int kBackground = 0x0E0A12;
inline constexpr int kPanel = 0x161019;
inline constexpr int kFrame = 0x251A2B;
inline constexpr int kFrameHot = 0x33233B;
inline constexpr int kFrameActive = 0x43284C;
inline constexpr int kPopup = 0x1D1423;
inline constexpr int kRowBorder = 0x33243A;
inline constexpr int kPanelBorder = 0x46304F;
inline constexpr int kText = 0xF5E9F1;
inline constexpr int kDim = 0xB7A0B3;

// Warnings stay red-orange so they are never mistaken for the pink accent.
inline constexpr int kWarning = 0x782E1A;
inline constexpr int kWarningDot = 0xFF8A4D;

inline constexpr int kHeaderEdge = 0x0A060D;
inline constexpr int kHeaderGlow = 0x4C1233;
inline constexpr int kHeaderMid = 0x2A0D20;
inline constexpr int kHeaderBottom = 0x07040A;

} // namespace cfb::palette
