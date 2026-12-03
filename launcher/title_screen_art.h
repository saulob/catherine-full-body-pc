// The title screen's "Press Any Button" and copyright line: pressanybutton.dds (1024 x 128, DXT5) of the title scene
// object field/obj/m091_008.GMD in data/Model.cpk, one per text language. The Portuguese (Brazil) texture is composed
// at start from the letters of the player's own English, Spanish, French and Italian textures; no game art is stored.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "controller_prompts.h"

namespace cfb::title_screen {

inline constexpr uint32_t kWidth = 1024, kHeight = 128;

struct Entry {
    const char* path;
    char language; // EntryLanguage letter, 0 for English
    uint32_t size;
    uint32_t crc;
};
std::span<const Entry> Entries();
const Entry* EntryOfLanguage(char language);

// RGBA, straight alpha, kWidth x kHeight.
using Texture = std::vector<uint8_t>;
// A mip level of the texture (0 is the full size, 1024 x 128; each level halves it).
std::optional<Texture> DecodeTexture(std::span<const uint8_t> gmd, std::string* error, uint32_t level = 0);
// The mip levels the model's texture has.
uint32_t MipLevels(std::span<const uint8_t> gmd);
// A level's pixels halved in each direction.
Texture Halve(const Texture& source, uint32_t width, uint32_t height);

// "Pressione qualquer botão" and "©ATLUS. ©SEGA. Todos os direitos reservados." from the textures `of` returns.
using TextureOf = std::function<const Texture*(char language)>;
std::optional<Texture> ComposePortuguese(const TextureOf& of, std::string* error);

// The English model with its texture replaced by `texture`.
std::optional<prompts::Bytes> Paint(prompts::Bytes english_gmd, const Texture& texture, std::string* error);

} // namespace cfb::title_screen
