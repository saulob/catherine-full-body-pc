// BC3 (DXT5) blocks of the game's linear (untiled) DDS textures, decoded and re-encoded where the prompts change them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace cfb::prompts {

// 16 RGBA pixels, row by row, to and from one 16-byte block.
void DecodeBc3Block(const uint8_t* block, uint8_t rgba[64]);
void EncodeBc3Block(const uint8_t rgba[64], uint8_t* block);

std::vector<uint8_t> DecodeBc3Region(std::span<const uint8_t> surface, uint32_t width, uint32_t height, uint32_t x,
                                     uint32_t y, uint32_t w, uint32_t h);

// Replaces the pixels of the rectangle (x, y, w, h) of a BC3 surface of `width` x `height` with `rgba` (w * h pixels,
// straight alpha). Only the blocks the rectangle touches are re-encoded; their other pixels are kept. False when the
// rectangle or the surface does not fit.
bool ReplaceBc3Region(std::span<uint8_t> surface, uint32_t width, uint32_t height, uint32_t x, uint32_t y, uint32_t w,
                      uint32_t h, std::span<const uint8_t> rgba);

} // namespace cfb::prompts
