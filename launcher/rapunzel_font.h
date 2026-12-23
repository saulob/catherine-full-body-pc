// The Rapunzel arcade font with the Portuguese (Brazil) accented letters (src/rapunzel_font_ptbr.h): each letter is made
// at start from the base letter in the player's own font/rapunzel_font02.dds plus a mark drawn in the font's blocky
// style; no game art is stored.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "prompt_archive.h"

namespace cfb::rapunzel_font {

inline constexpr const char* kArchive = "data/Base.cpk";
inline constexpr const char* kEntry = "font/rapunzel_font02.dds";
inline constexpr const char* kTextEntry = "gameSequence/rapunzel.pac";
inline constexpr uint32_t kWidth = 512, kHeight = 256;

// The sheet's alpha, kWidth x kHeight, one byte per pixel; nothing when the file is not the 512 x 256 DXT5 sheet.
std::optional<std::vector<uint8_t>> DecodeAlpha(std::span<const uint8_t> dds, std::string* error);

// The sheet with the accented letters in their cells: same size, format and header; every other block unchanged.
std::optional<prompts::Bytes> Paint(std::span<const uint8_t> dds, std::string* error);

// Paint() of the sheet read from the player's data/Base.cpk.
std::optional<prompts::Bytes> BuildPtBr(const prompts::CpkArchive& base, std::string* error);

// UTF-8 text with the added letters as their base letters, for a sheet without them: the game crashes on a code unit
// that has no glyph.
std::string BaseLetters(std::string_view text);

} // namespace cfb::rapunzel_font
