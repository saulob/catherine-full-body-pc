// The launcher's palette (0xRRGGBB): neutral charcoal surfaces and white and cool gray text, with Catherine's pink kept
// for selection, actions and highlights. The accent fill itself is src/cfb_accent.h, shared with the game's overlay.
#pragma once

namespace cfb::palette {

// Hover and pressed fills keep white text at 4.5:1 or more.
inline constexpr int kAccentHot = 0xD6307E;
inline constexpr int kActionPressed = 0xA81F5D;
inline constexpr int kActionEdge = 0x5C0F37;
// Logical pixels of the edge around the selected page, PLAY and accent buttons.
inline constexpr float kActionEdgeWidth = 1.5f;
// Pink text on the neutral surfaces: status lines, headlines, version and author.
inline constexpr int kActionLink = 0xF59AC6;
inline constexpr int kOnAction = 0xFFFFFF;

inline constexpr int kBackground = 0x0C0D11;
inline constexpr int kPanel = 0x14151A;
inline constexpr int kFrame = 0x22242B;
inline constexpr int kFrameHot = 0x2D3039;
inline constexpr int kFrameActive = 0x393C47;
inline constexpr int kPopup = 0x1A1B21;
inline constexpr int kRowBorder = 0x262830;
inline constexpr int kPanelBorder = 0x353844;
inline constexpr int kText = 0xF2F3F5;
inline constexpr int kDim = 0xB9BEC8;
// Dear ImGui's default (0.6) leaves disabled help text below 4.5:1 on the panels.
inline constexpr float kDisabledAlpha = 0.75f;

// Warnings stay red-orange so they are never mistaken for the pink accent.
inline constexpr int kWarning = 0x782E1A;
inline constexpr int kWarningDot = 0xFF8A4D;

inline constexpr int kHeaderEdge = 0x0A0A0E;
inline constexpr int kHeaderGlow = 0x4C1233;
inline constexpr int kHeaderMid = 0x1C0E19;
inline constexpr int kHeaderBottom = 0x08080B;

} // namespace cfb::palette
