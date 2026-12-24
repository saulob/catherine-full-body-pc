#include "exit_game_art.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "artwork_text.h"
#include "no_clothes_models.h"
#include "overlay_modules.h"
#include "prompt_archive.h"
#include "prompt_texture.h"
#include "title_screen_art.h"

namespace cfb::exit_game {
namespace {

constexpr uint32_t kAtlasWidth = 1024, kAtlasHeight = 4096;
constexpr size_t kMaxEntry = 16u << 20;
constexpr size_t kLimit = 256;
// Alpha above which a pixel belongs to a letter.
constexpr uint8_t kInk = 8;

constexpr Entry kEntries[] = {
    {"field/bg/f091_001.GMD", 0, 10436800, 0x983adf56},
    {"field/bg/F_f091_001.GMD", 'F', 10436800, 0xc6d54370},
    {"field/bg/G_f091_001.GMD", 'G', 10436800, 0x84f4137d},
    {"field/bg/I_f091_001.GMD", 'I', 10436800, 0x90540057},
    {"field/bg/S_f091_001.GMD", 'S', 10436800, 0x1778d093},
};

template <typename T>
std::optional<T> Fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return std::nullopt;
}

uint32_t Be32(std::span<const uint8_t> data, size_t at) {
    return uint32_t(data[at]) << 24 | uint32_t(data[at + 1]) << 16 | uint32_t(data[at + 2]) << 8 | data[at + 3];
}

uint32_t Be16(std::span<const uint8_t> data, size_t at) {
    return uint32_t(data[at]) << 8 | data[at + 1];
}

// Where the BC3 surface of titlemenu.dds starts in the model's texture table: GFS0, then a chunk (type 0x000100FC) of a
// count and, for each texture, its name, two flag bytes, its size, the DDS and four bytes.
std::optional<size_t> AtlasSurface(std::span<const uint8_t> gmd, std::string* error) {
    const auto bad = [&](const char* why) { return Fail<size_t>(error, why); };
    constexpr size_t kChunk = 0x10, kBody = 0x20;
    if (gmd.size() < kBody + 4 || std::memcmp(gmd.data(), "GFS0", 4) != 0 || Be32(gmd, 4) != 0x01105100 ||
        Be32(gmd, kChunk + 4) != 0x000100fc)
        return bad("not the title scene model");
    const uint32_t length = Be32(gmd, kChunk + 8);
    if (length < kBody - kChunk + 4 || length > gmd.size() - kChunk) return bad("the texture table is out of range");
    const size_t end = kChunk + length;
    size_t at = kBody;
    const uint32_t count = Be32(gmd, at);
    at += 4;
    for (uint32_t i = 0; i < count && i < kLimit; ++i) {
        if (end - at < 2) return bad("the texture table is truncated");
        const size_t name_size = Be16(gmd, at);
        at += 2;
        if (name_size > end - at || end - at - name_size < 6) return bad("the texture table is truncated");
        const std::string_view name(reinterpret_cast<const char*>(gmd.data() + at), name_size);
        at += name_size + 2;
        const size_t size = Be32(gmd, at);
        at += 4;
        if (size > end - at) return bad("a texture is out of range");
        if (name == "titlemenu.dds") {
            const std::optional<prompts::DdsInfo> info = prompts::ReadDds(gmd.subspan(at, size), error);
            if (!info) return std::nullopt;
            const size_t surface = size_t(kAtlasWidth) * kAtlasHeight;
            if (info->width != kAtlasWidth || info->height != kAtlasHeight || std::memcmp(info->fourcc, "DXT5", 4) != 0 ||
                info->mips > 1 || size != info->data_offset + surface)
                return bad("the menu atlas is not the 1024 x 4096 DXT5 texture");
            return at + info->data_offset;
        }
        at += size;
        if (end - at < 4) return bad("the texture table is truncated");
        at += 4;
    }
    return bad("no menu atlas in the model");
}

std::vector<uint8_t> DecodeAtlas(std::span<const uint8_t> surface) {
    std::vector<uint8_t> rgba(size_t(kAtlasWidth) * kAtlasHeight * 4);
    const uint32_t blocks_wide = kAtlasWidth / 4;
    for (uint32_t by = 0; by < kAtlasHeight / 4; ++by) {
        for (uint32_t bx = 0; bx < blocks_wide; ++bx) {
            uint8_t pixels[64];
            prompts::DecodeBc3Block(surface.data() + (size_t(by) * blocks_wide + bx) * 16, pixels);
            for (uint32_t py = 0; py < 4; ++py) {
                std::memcpy(&rgba[(size_t(by * 4 + py) * kAtlasWidth + bx * 4) * 4], pixels + py * 16, 16);
            }
        }
    }
    return rgba;
}

struct Pixels {
    int x0 = 0, y0 = 0, w = 0, h = 0; // in atlas pixels
    std::vector<uint8_t> rgba;        // w * h; only the piece's own pixels are set
    uint8_t Alpha(int x, int y) const { return rgba[(size_t(y) * w + x) * 4 + 3]; }
};

struct Erase {
    int x0, y0, x1, y1; // inclusive
};

// The letter that holds the seed pixel: every connected pixel (eight neighbours) of alpha above kInk, except inside the
// erased rectangles, which cut a letter from one it touches.
std::optional<Pixels> Letter(const std::vector<uint8_t>& atlas, int seed_x, int seed_y, std::span<const Erase> erase) {
    const int width = int(kAtlasWidth);
    const int top = std::max(seed_y - 200, 0), bottom = std::min(seed_y + 200, int(kAtlasHeight));
    const auto ink = [&](int x, int y) {
        if (x < 0 || x >= width || y < top || y >= bottom || atlas[(size_t(y) * width + x) * 4 + 3] <= kInk) return false;
        for (const Erase& e : erase)
            if (x >= e.x0 && x <= e.x1 && y >= e.y0 && y <= e.y1) return false;
        return true;
    };
    if (!ink(seed_x, seed_y)) return std::nullopt;
    std::vector<uint8_t> seen(size_t(width) * (bottom - top));
    std::vector<std::pair<int, int>> stack{{seed_x, seed_y}}, found;
    seen[size_t(seed_y - top) * width + seed_x] = 1;
    while (!stack.empty()) {
        const auto [x, y] = stack.back();
        stack.pop_back();
        found.emplace_back(x, y);
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = x + dx, ny = y + dy;
                if (!ink(nx, ny) || seen[size_t(ny - top) * width + nx]) continue;
                seen[size_t(ny - top) * width + nx] = 1;
                stack.emplace_back(nx, ny);
            }
        }
    }
    Pixels letter;
    int x1 = 0, y1 = 0;
    letter.x0 = width;
    letter.y0 = int(kAtlasHeight);
    for (const auto& [x, y] : found) {
        letter.x0 = std::min(letter.x0, x);
        letter.y0 = std::min(letter.y0, y);
        x1 = std::max(x1, x);
        y1 = std::max(y1, y);
    }
    letter.w = x1 - letter.x0 + 1;
    letter.h = y1 - letter.y0 + 1;
    letter.rgba.assign(size_t(letter.w) * letter.h * 4, 0);
    for (const auto& [x, y] : found) {
        std::memcpy(&letter.rgba[(size_t(y - letter.y0) * letter.w + (x - letter.x0)) * 4],
                    &atlas[(size_t(y) * width + x) * 4], 4);
    }
    return letter;
}

// Letters kept in the places they have in their own word.
Pixels Join(const std::vector<Pixels>& parts) {
    Pixels unit;
    int x1 = 0, y1 = 0;
    unit.x0 = parts.front().x0;
    unit.y0 = parts.front().y0;
    for (const Pixels& p : parts) {
        unit.x0 = std::min(unit.x0, p.x0);
        unit.y0 = std::min(unit.y0, p.y0);
        x1 = std::max(x1, p.x0 + p.w - 1);
        y1 = std::max(y1, p.y0 + p.h - 1);
    }
    unit.w = x1 - unit.x0 + 1;
    unit.h = y1 - unit.y0 + 1;
    unit.rgba.assign(size_t(unit.w) * unit.h * 4, 0);
    for (const Pixels& p : parts) {
        for (int y = 0; y < p.h; ++y) {
            for (int x = 0; x < p.w; ++x) {
                if (p.Alpha(x, y) <= kInk) continue;
                std::memcpy(&unit.rgba[(size_t(p.y0 - unit.y0 + y) * unit.w + (p.x0 - unit.x0 + x)) * 4],
                            &p.rgba[(size_t(y) * p.w + x) * 4], 4);
            }
        }
    }
    return unit;
}

struct Seed {
    int x, y;
    std::vector<Erase> erase;
};

// One unit of the label: the letters of the English atlas that form it, the source row of its baseline (a letter's lowest
// pixel less how far that letter hangs below the baseline in the game's own words) and the gap to the ink before it.
struct Unit {
    std::vector<Seed> letters;
    int baseline;
    int gap;
};

// E from "Easy", x and i from "Remix", t from "Safety" (cut from the y it touches), Game from "New Game".
const std::vector<Unit>& Units() {
    static const std::vector<Unit> units = {
        {{{78, 1584, {}}}, 1631, 4},
        {{{285, 1451, {}}}, 1480, 8},
        {{{242, 1458, {}}, {282, 1410, {}}}, 1479, 6},
        {{{248, 4000, {{297, 3950, 300, 3970}}}}, 4030, 10},
        {{{335, 991, {}}, {470, 994, {}}}, 1032, 30},
    };
    return units;
}

// Where the baseline goes in the slot (absolute atlas row) and the first letter's left edge: the other labels' own.
constexpr int kBaseline = 883, kLeft = 12;
constexpr int kNoInk = -1000000;

// A stretch of a menu word: the pixels of the atlas rows y0 to y1 (x below kWordColumns) whose sheared column falls in
// [from, to). The column is x less 0.6 of the pixel's height above `base`, which is the slant of the lettering, so a
// cut follows the strokes. Cuts that follow a word's own letters keep its joins; `gap` moves the piece off the previous.
enum class Diacritic : uint8_t { kNone = 0, kTilde = 1, kCedilla = 2 };

struct Piece {
    char language;
    int y0, y1, base, from, to, gap;
    Diacritic diacritic = Diacritic::kNone;
    int slant = 60; // hundredths of a pixel per row: the handwriting's, or the headers' italic
};

#define ROW_PIECE(lang, row, c0, c1, gap) \
    {(lang), (row) * 150 + 5, std::min((row) * 150 + 146, 4095), (row) * 150 + 128, (c0), (c1), (gap), Diacritic::kNone}
#define ROW_PIECE_D(lang, row, c0, c1, gap, dia) \
    {(lang), (row) * 150 + 5, std::min((row) * 150 + 146, 4095), (row) * 150 + 128, (c0), (c1), (gap), (dia)}

constexpr int kWordColumns = 780;
constexpr size_t kMinFragment = 60;

constexpr Piece kFrench[] = {
    {'F', 1221, 1348, 1325, 298, 423, 0},   // qu, Classique
    {'F', 1221, 1348, 1325, 248, 298, 4},   // i, Classique
    {'F', 3470, 3594, 3553, 568, 616, 4},   // tt, Button
    {'F', 1054, 1195, 1170, 226, 302, 0},   // er, Charger
    {'F', 1518, 1642, 1627, 190, 300, 30},  // le, Facile
    {'S', 606, 748, 718, 85, 118, 30},      // j, Ajustes (the French atlas has no j)
    {'F', 899, 1040, 1014, 290, 343, 0},    // e, Nouvelle
    {'F', 1054, 1195, 1170, 302, 377, -25}, // u, une
};
constexpr Piece kItalian[] = {
    {0, 1518, 1644, 1629, 2, 96, 0},        // E, Easy (the Italian atlas has no capital E)
    {'I', 1221, 1342, 1326, 192, 228, 0},   // s, Classica
    {'I', 1518, 1642, 1627, 102, 190, 0},   // ci, Facile
    {'I', 3318, 3435, 3426, 374, 900, 35},  // d, Download
    {'I', 3318, 3435, 3426, 333, 374, 0},   // a, Download
    {'I', 1669, 1789, 1776, 333, 371, 0},   // l, Normale
    {'I', 2421, 2547, 2528, 205, 260, 35},  // g, Rango Babel
    {'I', 1518, 1642, 1627, 128, 190, 0},   // i, Facile
    {'I', 2421, 2547, 2528, 260, 335, 0},   // o, Rango Babel
    {'I', 2267, 2388, 2377, 160, 233, 0},   // co, Record
};
constexpr Piece kGerman[] = {
    {'G', 1068, 1193, 1175, 1, 293, 0},     // Spiel, Spiel laden
    {'G', 2421, 2547, 2528, 173, 305, 35},  // be, Babel-Rang
    {'G', 3470, 3575, 3557, 73, 110, 0},    // e, Beliebige Taste drücken
    {'G', 19, 144, 125, 237, 322, 0},       // n, Golden Playhouse
    {'G', 19, 144, 125, 158, 322, 0},       // den, Golden Playhouse
};
constexpr Piece kSpanish[] = {
    {'S', 3915, 4041, 4027, 1, 75, 0},      // S, Seguridad
    {'S', 911, 1034, 1026, 267, 327, 0},    // a, Partida nueva
    {'S', 1669, 1789, 1775, 334, 900, 0},   // l, Normal
    {'S', 911, 1034, 1026, 185, 215, 0},    // i, Partida nueva
    {'S', 911, 1034, 1026, 108, 162, 0},    // r, Partida nueva
    {'S', 2421, 2547, 2528, 284, 390, 30},  // de, Rango de Babel
    {'S', 1669, 1789, 1775, 334, 900, 0},   // l, Normal
    {'S', 606, 748, 718, 85, 118, 30},      // j, Ajustes
    {'S', 911, 1034, 1026, 402, 513, 0},    // ue, Partida nueva
    {'S', 2867, 2996, 2981, 645, 900, 0},   // go, Partida con amigo
};
constexpr Piece kPortuguese[] = {
    ROW_PIECE('S', 26, 0, 75, 0),    // S
    ROW_PIECE('S', 6, 267, 327, 0),  // a
    ROW_PIECE('S', 8, 229, 257, 0),  // i
    ROW_PIECE('S', 6, 108, 162, 0),  // r
    ROW_PIECE('I', 22, 374, 446, 26),// d
    ROW_PIECE('I', 16, 260, 335, 0), // o
    ROW_PIECE('S', 4, 85, 118, 26),  // j
    ROW_PIECE('I', 16, 260, 335, 0), // o
    ROW_PIECE('S', 19, 645, 730, 0), // go
};

// Full Portuguese titlemenu.dds row recipes (all 27 rows of field/bg/f091_001.GMD).
constexpr Piece kPtTeatroDourado[] = {
    ROW_PIECE('G', 23, 280, 342, 0),  // T
    ROW_PIECE('F', 6, 290, 343, 0),   // e
    ROW_PIECE('S', 6, 267, 327, 0),   // a
    ROW_PIECE(0, 26, 225, 275, 0),    // t
    ROW_PIECE('S', 6, 108, 162, 0),   // r
    ROW_PIECE('I', 16, 260, 335, 0),  // o
    ROW_PIECE(0, 22, 0, 90, 28),      // D
    ROW_PIECE('I', 16, 260, 335, 0),  // o
    ROW_PIECE('S', 26, 170, 285, 0),  // ur
    ROW_PIECE(0, 22, 325, 437, 4),    // ad (without the o it joins in Download)
    ROW_PIECE('I', 16, 260, 335, 0),  // o
};
constexpr Piece kPtColiseu[] = {
    ROW_PIECE(0, 2, 1, 178, 0),       // Col
    ROW_PIECE('S', 8, 229, 257, 0),   // i
    ROW_PIECE('S', 8, 192, 228, 0),   // s
    ROW_PIECE('F', 6, 290, 343, 0),   // e
    ROW_PIECE('S', 4, 114, 179, 0),   // u
};
constexpr Piece kPtConfiguracoes[] = {
    ROW_PIECE(0, 4, 1, 344, 0),       // Config
    ROW_PIECE('S', 26, 170, 285, 0),  // ur
    ROW_PIECE('S', 6, 267, 327, 0),   // a
    ROW_PIECE_D(0, 8, 294, 347, 0, Diacritic::kCedilla), // ç
    ROW_PIECE_D('I', 16, 260, 335, 0, Diacritic::kTilde),// õ
    ROW_PIECE('F', 6, 290, 343, 0),   // e
    ROW_PIECE('S', 8, 192, 228, 0),   // s
};
constexpr Piece kPtNovoJogo[] = {
    ROW_PIECE(0, 6, 0, 78, 0),        // N
    ROW_PIECE('I', 16, 260, 335, 0),  // o
    ROW_PIECE('S', 6, 505, 550, 0),   // v
    ROW_PIECE('I', 16, 260, 335, 0),  // o
    ROW_PIECE('S', 4, 85, 118, 26),   // j
    ROW_PIECE('I', 16, 260, 335, 0),  // o
    ROW_PIECE('S', 19, 645, 730, 0),  // go
};
constexpr Piece kPtCarregarJogo[] = {
    ROW_PIECE('S', 7, 1, 168, 0),     // Car
    ROW_PIECE('S', 6, 108, 162, 0),   // r
    ROW_PIECE('F', 6, 290, 343, 0),   // e
    ROW_PIECE('I', 16, 205, 260, 0),  // g
    ROW_PIECE('S', 6, 267, 327, 0),   // a
    ROW_PIECE('S', 6, 108, 162, 0),   // r
    ROW_PIECE('S', 4, 85, 118, 26),   // j
    ROW_PIECE('I', 16, 260, 335, 0),  // o
    ROW_PIECE('S', 19, 645, 730, 0),  // go
};
constexpr Piece kPtClassico[] = {
    ROW_PIECE('S', 8, 1, 228, 0),     // Clás
    ROW_PIECE('S', 8, 192, 228, 0),   // s
    ROW_PIECE('S', 8, 229, 347, 0),   // ico
};
constexpr Piece kPtSolo[] = {
    ROW_PIECE('S', 26, 0, 75, 0),     // S
    ROW_PIECE('I', 16, 260, 335, 0),  // o
    ROW_PIECE('S', 11, 334, 380, 0),  // l
    ROW_PIECE('I', 16, 260, 335, 0),  // o
};
constexpr Piece kPtDupla[] = {
    ROW_PIECE(0, 22, 0, 90, 0),       // D
    ROW_PIECE('S', 4, 114, 179, 0),   // u
    ROW_PIECE(0, 21, 74, 145, 0),     // p
    ROW_PIECE('S', 11, 334, 380, 0),  // l
    ROW_PIECE('S', 6, 267, 327, 0),   // a
};
constexpr Piece kPtRecordes[] = {
    ROW_PIECE(0, 15, 0, 354, 0),      // Record
    ROW_PIECE('F', 6, 290, 343, 0),   // e
    ROW_PIECE('S', 8, 192, 228, 0),   // s
};
constexpr Piece kPtRankingBabel[] = {
    ROW_PIECE(0, 16, 374, 673, 0),    // Rank
    ROW_PIECE(0, 13, 105, 245, 0),    // ing
    ROW_PIECE('I', 22, 374, 446, 28), // d
    ROW_PIECE('F', 6, 290, 343, 0),   // e
    ROW_PIECE(0, 1, 12, 349, 28),     // Babel
};
constexpr Piece kPtPartidaRanqueada[] = {
    ROW_PIECE('S', 18, 0, 304, 0),    // Partida
    ROW_PIECE('S', 6, 108, 162, 26), // r
    ROW_PIECE('S', 6, 267, 327, 0),   // a
    ROW_PIECE(0, 0, 254, 316, 0),     // n
    ROW_PIECE('F', 8, 298, 423, 0),   // qu
    ROW_PIECE('F', 6, 290, 343, 0),   // e
    ROW_PIECE(0, 22, 325, 437, -10),  // ad (without the o it joins in Download)
    ROW_PIECE('S', 6, 267, 327, 0),   // a
};
constexpr Piece kPtPartidaComAmigo[] = {
    ROW_PIECE('S', 18, 0, 304, 0),    // Partida
    ROW_PIECE(0, 8, 294, 347, 26),    // c
    ROW_PIECE('I', 16, 260, 335, 0),  // o
    ROW_PIECE(0, 2, 433, 543, 0),     // m
    ROW_PIECE('S', 19, 493, 725, 26), // amigo
};
constexpr Piece kPtRankingArena[] = {
    ROW_PIECE(0, 16, 374, 673, 0),    // Rank
    ROW_PIECE(0, 13, 105, 245, 0),    // ing
    ROW_PIECE('I', 22, 374, 446, 28), // d
    ROW_PIECE('S', 6, 267, 327, 0),   // a
    ROW_PIECE('S', 3, 6, 280, 28),    // Arena
};
constexpr Piece kPtArenaOnline[] = {
    ROW_PIECE('S', 3, 6, 280, 0),     // Arena
    ROW_PIECE(0, 3, -30, 298, 28),    // Online
};
constexpr Piece kPtEnviar[] = {
    ROW_PIECE(0, 10, 3, 96, 0),       // E
    ROW_PIECE(0, 0, 254, 316, 0),     // n
    ROW_PIECE('S', 6, 505, 550, 0),   // v
    ROW_PIECE('S', 8, 229, 257, 0),   // i
    ROW_PIECE('S', 6, 267, 327, 0),   // a
    ROW_PIECE('S', 6, 108, 162, 0),   // r
};
constexpr Piece kPtBaixar[] = {
    ROW_PIECE(0, 1, 12, 102, 0),      // B
    ROW_PIECE('S', 6, 267, 327, 0),   // a
    ROW_PIECE('S', 8, 229, 257, 0),   // i
    ROW_PIECE(0, 9, 250, 297, 0),     // x
    ROW_PIECE('S', 6, 267, 327, 0),   // a
    ROW_PIECE('S', 6, 108, 162, 0),   // r
};
constexpr Piece kPtPressAnyButton[] = {
    ROW_PIECE(0, 23, 0, 263, 0),      // Press
    ROW_PIECE('S', 8, 229, 257, 0),   // i
    ROW_PIECE('S', 19, 365, 466, 0),  // on
    ROW_PIECE('F', 6, 290, 343, 0),   // e
    ROW_PIECE('F', 8, 298, 423, 26),  // qu
    ROW_PIECE(0, 11, 269, 371, 0),    // al
    ROW_PIECE('F', 8, 298, 423, 0),   // qu
    ROW_PIECE('F', 7, 226, 302, 0),   // er
    ROW_PIECE(0, 1, 166, 224, 26),    // b
    ROW_PIECE('I', 16, 260, 335, 0),  // o
    ROW_PIECE(0, 26, 225, 275, 0),    // t
    ROW_PIECE_D('S', 6, 267, 327, 0, Diacritic::kTilde), // ã
    ROW_PIECE('I', 16, 260, 335, 0),  // o
};
constexpr Piece kPtSeguro[] = {
    ROW_PIECE('S', 26, 0, 285, 0),    // Segur
    ROW_PIECE('I', 16, 260, 335, 0),  // o
};

std::span<const Piece> Recipe(char language) {
    switch (language) {
    case 'F': return kFrench;
    case 'I': return kItalian;
    case 'G': return kGerman;
    case 'S': return kSpanish;
    case 'P': return kPortuguese;
    default: return {};
    }
}

struct Canvas {
    static constexpr int kWidth = 1600, kHeight = 420, kBaseline = 240;
    std::vector<uint8_t> rgba = std::vector<uint8_t>(size_t(kWidth) * kHeight * 4);
};

void DrawBrushDot(Canvas& canvas, double fx, double fy, double radius, int& min_x, int& max_x, int& min_y, int& max_y) {
    const int x0 = std::max(0, int(std::floor(fx - radius - 1)));
    const int x1 = std::min(Canvas::kWidth - 1, int(std::ceil(fx + radius + 1)));
    const int y0 = std::max(0, int(std::floor(fy - radius - 1)));
    const int y1 = std::min(Canvas::kHeight - 1, int(std::ceil(fy + radius + 1)));
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const double dist = std::hypot(double(x) - fx, double(y) - fy);
            if (dist >= radius + 1.0) continue;
            const uint8_t a = uint8_t(std::clamp(std::lround((radius + 1.0 - dist) * 255.0), 0l, 255l));
            uint8_t* p = &canvas.rgba[(size_t(y) * Canvas::kWidth + x) * 4];
            if (a > p[3]) {
                p[0] = p[1] = p[2] = 255;
                p[3] = a;
            }
            if (a > kInk) {
                min_x = std::min(min_x, x);
                max_x = std::max(max_x, x);
                min_y = std::min(min_y, y);
                max_y = std::max(max_y, y);
            }
        }
    }
}

void DrawDiacritic(Canvas& canvas, Diacritic dia, int cx, int top_y, int& min_x, int& max_x, int& min_y, int& max_y) {
    constexpr double kPi = 3.14159265358979323846;
    if (dia == Diacritic::kTilde) {
        for (int t = 0; t <= 48; ++t) {
            const double u = double(t) / 48.0;
            const double fx = double(cx) - 22.0 + u * 44.0;
            const double fy = double(top_y) - 12.0 - std::sin(u * 2.0 * kPi) * 6.0 - u * 4.0;
            DrawBrushDot(canvas, fx, fy, 4.0, min_x, max_x, min_y, max_y);
        }
    } else if (dia == Diacritic::kCedilla) {
        const double pts[4][2] = {{double(cx) + 2, Canvas::kBaseline - 2}, {double(cx) - 4, Canvas::kBaseline + 8},
                                  {double(cx) + 4, Canvas::kBaseline + 13}, {double(cx) - 8, Canvas::kBaseline + 20}};
        for (int seg = 0; seg < 3; ++seg) {
            for (int t = 0; t <= 16; ++t) {
                const double u = double(t) / 16.0;
                const double fx = pts[seg][0] + (pts[seg + 1][0] - pts[seg][0]) * u;
                const double fy = pts[seg][1] + (pts[seg + 1][1] - pts[seg][1]) * u;
                DrawBrushDot(canvas, fx, fy, 3.5, min_x, max_x, min_y, max_y);
            }
        }
    }
}

// The piece's pixels, without the fragments of neighbouring letters its cut leaves (kMinFragment pixels and fewer).
struct Stretch {
    int x0 = 0, y0 = 0, w = 0, h = 0, last_column = 0;
    std::vector<uint8_t> rgba;
};

int ShearedColumn(int x, int y, int base, int slant) {
    return (100 * x - slant * (base - y)) / 100;
}

// How many pixels the letter (or joined letters) holding the pixel has in the piece's rows of its atlas.
size_t SourceSize(const Atlas& atlas, const Piece& piece, int seed_x, int seed_y) {
    const int rows = piece.y1 - piece.y0 + 1;
    std::vector<uint8_t> seen(size_t(rows) * kWordColumns);
    std::vector<std::pair<int, int>> stack{{seed_x, seed_y}};
    seen[size_t(seed_y - piece.y0) * kWordColumns + seed_x] = 1;
    size_t size = 0;
    while (!stack.empty()) {
        const auto [x, y] = stack.back();
        stack.pop_back();
        ++size;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = x + dx, ny = y + dy;
                if (nx < 0 || ny < piece.y0 || nx >= kWordColumns || ny > piece.y1) continue;
                uint8_t& mark = seen[size_t(ny - piece.y0) * kWordColumns + nx];
                if (mark || atlas[(size_t(ny) * kAtlasWidth + nx) * 4 + 3] <= kInk) continue;
                mark = 1;
                stack.emplace_back(nx, ny);
            }
        }
    }
    return size;
}

// With `neighbours` set, a part the cut leaves at its edge that is mostly a letter outside the cut, and smaller than the
// piece's main letter and than kMaxNeighbourPart, is taken out too: the tail of a y under a t, the end of a c by an i.
constexpr size_t kMaxNeighbourPart = 480;
std::optional<Stretch> CutPiece(const Atlas& atlas, const Piece& piece, bool neighbours = false) {
    Stretch s;
    int x1 = 0, y1 = 0, last = kNoInk;
    s.x0 = kWordColumns;
    s.y0 = int(kAtlasHeight);
    std::vector<std::pair<int, int>> pixels;
    for (int y = piece.y0; y <= piece.y1; ++y) {
        for (int x = 0; x < kWordColumns; ++x) {
            if (atlas[(size_t(y) * kAtlasWidth + x) * 4 + 3] <= kInk) continue;
            const int column = ShearedColumn(x, y, piece.base, piece.slant);
            if (column < piece.from || column >= piece.to) continue;
            pixels.emplace_back(x, y);
            last = std::max(last, column);
            s.x0 = std::min(s.x0, x);
            s.y0 = std::min(s.y0, y);
            x1 = std::max(x1, x);
            y1 = std::max(y1, y);
        }
    }
    if (pixels.empty()) return std::nullopt;
    s.w = x1 - s.x0 + 1;
    s.h = y1 - s.y0 + 1;
    s.last_column = last;
    s.rgba.assign(size_t(s.w) * s.h * 4, 0);
    for (const auto& [x, y] : pixels)
        std::memcpy(&s.rgba[(size_t(y - s.y0) * s.w + (x - s.x0)) * 4], &atlas[(size_t(y) * kAtlasWidth + x) * 4], 4);

    std::vector<int> component(size_t(s.w) * s.h, 0);
    std::vector<std::pair<int, int>> stack;
    std::vector<std::vector<std::pair<int, int>>> parts;
    for (const auto& [px, py] : pixels) {
        const size_t start = size_t(py - s.y0) * s.w + (px - s.x0);
        if (component[start]) continue;
        component[start] = int(parts.size()) + 1;
        std::vector<std::pair<int, int>>& members = parts.emplace_back();
        stack.assign(1, {px - s.x0, py - s.y0});
        while (!stack.empty()) {
            const auto [x, y] = stack.back();
            stack.pop_back();
            members.emplace_back(x, y);
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= s.w || ny >= s.h) continue;
                    const size_t at = size_t(ny) * s.w + nx;
                    if (component[at] || s.rgba[at * 4 + 3] <= kInk) continue;
                    component[at] = int(parts.size());
                    stack.emplace_back(nx, ny);
                }
            }
        }
    }
    size_t largest = 0;
    for (const auto& members : parts) largest = std::max(largest, members.size());
    for (const auto& members : parts) {
        bool drop = members.size() <= kMinFragment;
        if (!drop && neighbours && members.size() * 4 < largest * 3 && members.size() <= kMaxNeighbourPart) {
            bool edge = false;
            for (const auto& [x, y] : members) {
                const int column = ShearedColumn(x + s.x0, y + s.y0, piece.base, piece.slant);
                edge = edge || column <= piece.from || column >= piece.to - 1;
            }
            drop = edge && SourceSize(atlas, piece, members[0].first + s.x0, members[0].second + s.y0) > members.size() * 2;
        }
        if (drop)
            for (const auto& [x, y] : members) std::memset(&s.rgba[(size_t(y) * s.w + x) * 4], 0, 4);
    }
    return s;
}

// Big-endian fields of a model chunk; any read past its end makes the whole read fail.
struct Reader {
    std::span<const uint8_t> data;
    size_t at = 0;
    bool ok = true;

    bool Need(size_t n) {
        if (ok && n > data.size() - at) ok = false;
        return ok;
    }
    uint32_t U32() {
        if (!Need(4)) return 0;
        at += 4;
        return Be32(data, at - 4);
    }
    uint32_t U16() {
        if (!Need(2)) return 0;
        at += 2;
        return Be16(data, at - 2);
    }
    uint8_t U8() { return Need(1) ? data[at++] : 0; }
    void Skip(size_t n) {
        if (Need(n)) at += n;
    }
    // A name: its length, its bytes and their hash.
    std::string_view Name() {
        const size_t n = U16();
        if (!Need(n + 4)) return {};
        const std::string_view name(reinterpret_cast<const char*>(data.data() + at), n);
        at += n + 4;
        return name;
    }
};

float BeFloat(std::span<const uint8_t> data, size_t at) {
    const uint32_t bits = Be32(data, at);
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
}

// A chunk of the model after GFS0's header: its version, type, length (with its 16-byte header) and a word.
std::span<const uint8_t> Chunk(std::span<const uint8_t> gmd, uint32_t type) {
    for (size_t at = 0x10; gmd.size() >= at && gmd.size() - at >= 16;) {
        const uint32_t kind = Be32(gmd, at + 4), length = Be32(gmd, at + 8);
        if (kind == 0 || length < 16 || length > gmd.size() - at) break;
        if (kind == type) return gmd.subspan(at + 16, length - 16);
        at += length;
    }
    return {};
}

// The materials whose diffuse map is the menu atlas. A material is its name, flags, 0x66 bytes of colours and settings, a
// texture map (a name and 72 bytes) for each of flag bits 20 (diffuse) to 28 and, with flag bit 16, its attributes.
std::optional<std::vector<std::string>> AtlasMaterials(std::span<const uint8_t> chunk, std::string* error) {
    Reader r{chunk};
    std::vector<std::string> found;
    const uint32_t count = r.U32();
    for (uint32_t i = 0; i < count && i < 4096 && r.ok; ++i) {
        const std::string_view name = r.Name();
        const uint32_t flags = r.U32();
        r.Skip(0x66);
        for (int bit = 20; bit <= 28; ++bit) {
            if (!(flags & (1u << bit))) continue;
            const std::string_view texture = r.Name();
            r.Skip(72);
            if (bit == 20 && texture == "titlemenu.dds") found.emplace_back(name);
        }
        if (!(flags & (1u << 16))) continue;
        const uint32_t attributes = r.U32();
        for (uint32_t k = 0; k < attributes && k < 64 && r.ok; ++k) {
            const uint32_t type = r.U32() & 0xffff;
            if (type == 1) r.Skip(52);
            else if (type == 8) r.Skip(64);
            else r.ok = false;
        }
    }
    if (!r.ok || count >= 4096 || r.at != chunk.size()) return Fail<std::vector<std::string>>(error, "the model's materials are not the title scene's");
    return found;
}

// The node tree of the scene chunk, keeping the meshes drawn with the menu atlas.
struct SceneReader {
    Reader r;
    const std::vector<std::string>& materials;
    std::vector<MenuFace> faces;

    // A mesh: flags (triangles 4, material 2, bounding box 8 and sphere 0x10; 0x80000000 adds a word after the vertex
    // count), vertex layout, triangle count, index size, vertex count, vertices, 16-bit indices, material and bounds.
    bool Mesh(std::string_view node) {
        const uint32_t flags = r.U32(), layout = r.U32();
        if ((flags & ~0x8000001eu) || (flags & 6) != 6) return false;
        // Position and normal, then a colour (0x40), then the first (0x100) or second (0x200) texture coordinates.
        uint32_t stride = 0, uv = 0;
        switch (layout) {
        case 0x112: stride = 32, uv = 24; break;
        case 0x152: stride = 36, uv = 28; break;
        case 0x252: stride = 36; break;
        default: return false;
        }
        const uint32_t triangles = r.U32(), index_size = r.U16(), vertices = r.U32();
        if (index_size != 1) return false;
        if (flags & 0x80000000u) r.Skip(4);
        const size_t vertex_at = r.at;
        r.Skip(size_t(vertices) * stride);
        const size_t index_at = r.at;
        r.Skip(size_t(triangles) * 6);
        const std::string_view material = r.Name();
        r.Skip((flags & 8 ? 24 : 0) + (flags & 0x10 ? 16 : 0));
        if (!r.ok) return false;
        if (!uv || std::find(materials.begin(), materials.end(), material) == materials.end()) return true;
        MenuFace face{std::string(node), std::string(material), {}};
        face.corners.reserve(size_t(triangles) * 6);
        for (size_t k = 0; k < size_t(triangles) * 3; ++k) {
            const uint32_t index = Be16(r.data, index_at + k * 2);
            if (index >= vertices) return false;
            const size_t at = vertex_at + size_t(index) * stride + uv;
            face.corners.push_back(BeFloat(r.data, at) * float(kAtlasWidth));
            face.corners.push_back(BeFloat(r.data, at + 4) * float(kAtlasHeight));
        }
        faces.push_back(std::move(face));
        return true;
    }

    // A node: name, translation, rotation, scale, its meshes, its properties, a float and its children.
    bool Node(int depth) {
        const std::string_view name = r.Name();
        r.Skip(40);
        const uint32_t attachments = r.U32();
        if (depth > 64 || attachments > 64) return false;
        for (uint32_t k = 0; k < attachments; ++k)
            if (r.U32() != 4 || !Mesh(name)) return false;
        if (r.U8()) {
            const uint32_t properties = r.U32();
            for (uint32_t k = 0; k < properties && k < 256 && r.ok; ++k) {
                const uint32_t type = r.U32();
                r.Name();
                const uint32_t size = r.U32();
                // A text value is stored without the terminating zero its size counts.
                r.Skip(type == 4 && size ? size - 1 : size);
            }
        }
        r.Skip(4);
        const uint32_t children = r.U32();
        for (uint32_t k = 0; k < children && k < 4096 && r.ok; ++k)
            if (!Node(depth + 1)) return false;
        return r.ok && children < 4096;
    }
};

bool Covers(const float* c, float x, float y) {
    const auto side = [&](int a, int b) {
        return (c[2 * b] - c[2 * a]) * (y - c[2 * a + 1]) - (c[2 * b + 1] - c[2 * a + 1]) * (x - c[2 * a]);
    };
    const float d0 = side(0, 1), d1 = side(1, 2), d2 = side(2, 0);
    return (d0 >= 0 && d1 >= 0 && d2 >= 0) || (d0 <= 0 && d1 <= 0 && d2 <= 0);
}

// Marks the atlas pixels from row y0 (rows of kAtlasWidth) whose centres the face's triangles cover.
void Cover(const MenuFace& face, int y0, int rows, std::vector<uint8_t>& mask) {
    for (size_t t = 0; t + 6 <= face.corners.size(); t += 6) {
        const float* c = &face.corners[t];
        if (std::abs((c[2] - c[0]) * (c[5] - c[1]) - (c[3] - c[1]) * (c[4] - c[0])) < 1e-6f) continue;
        const int left = std::max(0, int(std::floor(std::min({c[0], c[2], c[4]}))));
        const int right = std::min(int(kAtlasWidth) - 1, int(std::ceil(std::max({c[0], c[2], c[4]}))));
        const int top = std::max(y0, int(std::floor(std::min({c[1], c[3], c[5]}))));
        const int bottom = std::min(y0 + rows - 1, int(std::ceil(std::max({c[1], c[3], c[5]}))));
        for (int y = top; y <= bottom; ++y)
            for (int x = left; x <= right; ++x)
                if (Covers(c, float(x) + 0.5f, float(y) + 0.5f)) mask[size_t(y - y0) * kAtlasWidth + x] = 1;
    }
}

} // namespace

std::span<const Entry> Entries() {
    return kEntries;
}

const Entry* EntryOfLanguage(char language) {
    if (language == 'P') return &kEntries[0];
    for (const Entry& entry : kEntries)
        if (entry.language == language) return &entry;
    return nullptr;
}

std::optional<Label> ComposeLabel(std::span<const uint8_t> english_entry, std::string* error) {
    const Entry& english = kEntries[0];
    if (english_entry.size() != english.size || prompts::Crc32(english_entry) != english.crc)
        return Fail<Label>(error, "the English title scene model is not the supported game's");
    const std::optional<size_t> surface = AtlasSurface(english_entry, error);
    if (!surface) return std::nullopt;
    const std::vector<uint8_t> atlas = DecodeAtlas(english_entry.subspan(*surface, size_t(kAtlasWidth) * kAtlasHeight));

    Label label;
    label.rect = kSlot;
    label.rgba.assign(size_t(kSlot.w) * kSlot.h * 4, 0);
    std::vector<int> right(kSlot.h, kNoInk);
    bool first = true;
    for (const Unit& source : Units()) {
        std::vector<Pixels> parts;
        for (const Seed& seed : source.letters) {
            std::optional<Pixels> letter = Letter(atlas, seed.x, seed.y, seed.erase);
            if (!letter) return Fail<Label>(error, "a letter of the English menu atlas is not where it was found");
            parts.push_back(std::move(*letter));
        }
        const Pixels unit = Join(parts);
        // The unit's baseline on the slot's canvas: its source rows move so that the baseline row is kBaseline.
        const int top = kBaseline - source.baseline + unit.y0 - int(kSlot.y);
        std::vector<int> left_edge(unit.h, kNoInk);
        for (int y = 0; y < unit.h; ++y) {
            for (int x = 0; x < unit.w; ++x) {
                if (unit.Alpha(x, y) > kInk) {
                    left_edge[y] = x;
                    break;
                }
            }
        }
        int left = 0;
        if (first) {
            int least = unit.w;
            for (int y = 0; y < unit.h; ++y)
                if (left_edge[y] != kNoInk) least = std::min(least, left_edge[y]);
            left = kLeft - least;
            first = false;
        } else {
            left = kNoInk;
            for (int y = 0; y < unit.h; ++y) {
                const int row = top + y;
                if (row < 0 || row >= int(kSlot.h) || left_edge[y] == kNoInk || right[row] == kNoInk) continue;
                left = std::max(left, right[row] + source.gap - left_edge[y]);
            }
            if (left == kNoInk) return Fail<Label>(error, "the letters of the label share no row");
        }
        for (int y = 0; y < unit.h; ++y) {
            const int row = top + y;
            if (row < 0 || row >= int(kSlot.h)) continue;
            for (int x = 0; x < unit.w; ++x) {
                const int column = left + x;
                const uint8_t* pixel = &unit.rgba[(size_t(y) * unit.w + x) * 4];
                if (!pixel[3] || column < 0 || column >= int(kSlot.w)) continue;
                uint8_t* target = &label.rgba[(size_t(row) * kSlot.w + column) * 4];
                if (pixel[3] >= target[3]) std::memcpy(target, pixel, 4);
                if (pixel[3] > kInk) right[row] = std::max(right[row], column);
            }
        }
    }
    int ink = 0;
    for (size_t i = 3; i < label.rgba.size(); i += 4) ink += label.rgba[i] > kInk;
    if (ink == 0) return Fail<Label>(error, "the label is empty");
    return label;
}

std::optional<Atlas> DecodeMenuAtlas(std::span<const uint8_t> entry, std::string* error) {
    const std::optional<size_t> surface = AtlasSurface(entry, error);
    if (!surface) return std::nullopt;
    return DecodeAtlas(entry.subspan(*surface, size_t(kAtlasWidth) * kAtlasHeight));
}

std::span<const char> LocalizedSources(char language) {
    static constexpr char french[] = {'F', 'S'}, italian[] = {'I', 0}, german[] = {'G'}, spanish[] = {'S'},
                          portuguese[] = {0, 'S', 'I', 'F', 'G'};
    switch (language) {
    case 'F': return french;
    case 'I': return italian;
    case 'G': return german;
    case 'S': return spanish;
    case 'P': return portuguese;
    default: return {};
    }
}

std::optional<std::vector<MenuFace>> MenuFaces(std::span<const uint8_t> gmd, std::string* error) {
    if (gmd.size() < 0x10 || std::memcmp(gmd.data(), "GFS0", 4) != 0 || Be32(gmd, 4) != 0x01105100)
        return Fail<std::vector<MenuFace>>(error, "not the title scene model");
    const std::optional<std::vector<std::string>> materials = AtlasMaterials(Chunk(gmd, 0x000100fb), error);
    if (!materials) return std::nullopt;
    SceneReader scene{{Chunk(gmd, 0x00010003)}, *materials, {}};
    // Bounding box (1) and sphere (2); a skinned scene (4) is not the title's.
    const uint32_t flags = scene.r.U32();
    scene.r.Skip((flags & 1 ? 24 : 0) + (flags & 2 ? 16 : 0));
    if ((flags & ~3u) || !scene.Node(0) || scene.r.at != scene.r.data.size() || scene.faces.empty())
        return Fail<std::vector<MenuFace>>(error, "the model's scene is not the title scene's");
    return std::move(scene.faces);
}

std::optional<Box> VisibleBox(std::span<const MenuFace> faces, int row, int margin) {
    const int top = row * kRowHeight, bottom = std::min(top + kRowHeight, int(kAtlasHeight));
    if (row < 0 || top >= bottom || margin < 0) return std::nullopt;
    const int y0 = std::max(0, top - margin - 1), rows = std::min(int(kAtlasHeight), bottom + margin + 1) - y0;
    const int width = int(kAtlasWidth), middle = (top + bottom) / 2;
    const size_t size = size_t(rows) * width;
    std::vector<uint8_t> own(size), other(size), face_mask(size);
    int shown = 0;
    for (const MenuFace& face : faces) {
        bool shows = false, near = false;
        for (size_t t = 0; t + 6 <= face.corners.size(); t += 6) {
            const float* c = &face.corners[t];
            shows = shows || Covers(c, float(kLeft) + 0.5f, float(middle) + 0.5f);
            near = near || (std::max({c[1], c[3], c[5]}) >= float(y0) && std::min({c[1], c[3], c[5]}) <= float(y0 + rows));
        }
        if (!near) continue;
        std::fill(face_mask.begin(), face_mask.end(), uint8_t(0));
        Cover(face, y0, rows, face_mask);
        shown += shows;
        for (size_t i = 0; i < size; ++i) {
            if (shows) own[i] += face_mask[i];
            else other[i] |= face_mask[i];
        }
    }
    if (!shown) return std::nullopt;
    // Seen: in the row's band, on every face that shows it and on no other; then `margin` pixels in from every edge.
    std::vector<uint8_t> seen(size), across(size);
    for (int y = std::max(top, y0); y < bottom; ++y)
        for (int x = 0; x < width; ++x) {
            const size_t i = size_t(y - y0) * width + x;
            seen[i] = own[i] == shown && !other[i];
        }
    for (int y = 0; y < rows; ++y)
        for (int x = margin; x < width - margin; ++x) {
            bool all = true;
            for (int k = -margin; k <= margin && all; ++k) all = seen[size_t(y) * width + x + k];
            across[size_t(y) * width + x] = all;
        }
    const auto clear = [&](int x, int y) {
        if (y - margin < y0 || y + margin >= y0 + rows || x < 0 || x >= width) return false;
        for (int k = -margin; k <= margin; ++k)
            if (!across[size_t(y + k - y0) * width + x]) return false;
        return true;
    };
    if (!clear(kLeft, middle)) return std::nullopt;
    Box box{0, middle, width - 1, middle};
    while (clear(kLeft, box.y0 - 1)) --box.y0;
    while (clear(kLeft, box.y1 + 1)) ++box.y1;
    for (int y = box.y0; y <= box.y1; ++y) {
        int lo = kLeft, hi = kLeft;
        while (clear(lo - 1, y)) --lo;
        while (clear(hi + 1, y)) ++hi;
        box.x0 = std::max(box.x0, lo);
        box.x1 = std::min(box.x1, hi);
    }
    return box;
}

namespace {

constexpr int kOrigin = 64, kEdge = 2, kRightMargin = 16, kHome = kBaseline - int(kSlot.y);
// Pixels kept between a Portuguese label and the edges of what its key shows: bilinear sampling reaches one pixel out.
constexpr int kVisibleMargin = 3;

// Ink of a canvas, the canvas's kBaseline row being the lettering's baseline.
struct Ink {
    int min_x = Canvas::kWidth, max_x = -1, min_y = Canvas::kHeight, max_y = -1;
    void Add(int x, int y) {
        min_x = std::min(min_x, x);
        max_x = std::max(max_x, x);
        min_y = std::min(min_y, y);
        max_y = std::max(max_y, y);
    }
};

// The canvas's ink in a label of `target`'s size (`fit` and `home` in its pixels): its left edge at fit.x0 and its
// baseline at `home`, scaled down uniformly only as far as `fit` needs and moved up or down only to stay inside it.
Label Render(const Canvas& canvas, const Ink& ink, Rect target_rect, Box fit, int home) {
    const int min_x = ink.min_x, max_x = ink.max_x, min_y = ink.min_y, max_y = ink.max_y;
    const int ascent = Canvas::kBaseline - min_y, descent = max_y - Canvas::kBaseline + 1, width = max_x - min_x + 1;
    const double scale =
        std::min({1.0, double(fit.y1 + 1 - fit.y0) / (ascent + descent), double(fit.x1 + 1 - fit.x0) / width});
    const double base = std::max(fit.y0 + ascent * scale, std::min<double>(home, fit.y1 + 1 - descent * scale));

    Label label;
    label.rect = target_rect;
    label.rgba.assign(size_t(target_rect.w) * target_rect.h * 4, 0);
    for (int y = 0; y < int(target_rect.h); ++y) {
        const double y_from = (y - base) / scale + Canvas::kBaseline, y_to = (y + 1 - base) / scale + Canvas::kBaseline;
        for (int x = 0; x < int(target_rect.w); ++x) {
            const double x_from = (x - fit.x0) / scale + min_x, x_to = (x + 1 - fit.x0) / scale + min_x;
            if (x_to <= min_x || x_from >= max_x + 1 || y_to <= min_y || y_from >= max_y + 1) continue;
            double weight = 0, alpha = 0, color[3] = {0, 0, 0};
            for (int sy = std::max(int(std::floor(y_from)), min_y); sy < std::min(int(std::ceil(y_to)), max_y + 1); ++sy) {
                const double wy = std::min<double>(sy + 1, y_to) - std::max<double>(sy, y_from);
                for (int sx = std::max(int(std::floor(x_from)), min_x); sx < std::min(int(std::ceil(x_to)), max_x + 1); ++sx) {
                    const double w = wy * (std::min<double>(sx + 1, x_to) - std::max<double>(sx, x_from));
                    const uint8_t* pixel = &canvas.rgba[(size_t(sy) * Canvas::kWidth + sx) * 4];
                    weight += w;
                    alpha += w * pixel[3];
                    for (int c = 0; c < 3; ++c) color[c] += w * pixel[3] * pixel[c];
                }
            }
            if (alpha <= 0) continue;
            uint8_t* out = &label.rgba[(size_t(y) * target_rect.w + x) * 4];
            for (int c = 0; c < 3; ++c) out[c] = uint8_t(std::lround(color[c] / alpha));
            out[3] = uint8_t(std::lround(alpha / weight));
        }
    }
    return label;
}

// The sixth label's slot: the left edge at kLeft, two rows of room above and below, kRightMargin on the right.
constexpr Box kSlotFit = {kLeft, kEdge, int(kSlot.w) - kRightMargin - 1, int(kSlot.h) - kEdge - 1};

std::optional<Label> ComposeFromPieces(std::span<const Piece> recipe, const AtlasOf& atlas_of, Rect target_rect, Box fit,
                                       int home, bool neighbours, std::string* error) {
    if (recipe.empty()) return Fail<Label>(error, "empty label recipe");
    const auto canvas = std::make_unique<Canvas>();
    int cursor = kOrigin;
    int min_x = Canvas::kWidth, max_x = -1, min_y = Canvas::kHeight, max_y = -1;
    for (const Piece& piece : recipe) {
        const Atlas* atlas = atlas_of(piece.language);
        if (!atlas || atlas->size() != size_t(kAtlasWidth) * kAtlasHeight * 4)
            return Fail<Label>(error, "a menu atlas the label is cut from is missing");
        const std::optional<Stretch> stretch = CutPiece(*atlas, piece, neighbours);
        if (!stretch) return Fail<Label>(error, "a letter of the menu atlas is not where it was found");
        cursor += piece.gap;
        const int left = cursor + stretch->x0 - piece.from, top = Canvas::kBaseline + stretch->y0 - piece.base;
        if (left < 0 || top < 0 || left + stretch->w > Canvas::kWidth || top + stretch->h > Canvas::kHeight)
            return Fail<Label>(error, "the label does not fit its canvas");
        int p_min_x = Canvas::kWidth, p_max_x = -1, p_min_y = Canvas::kHeight;
        for (int y = 0; y < stretch->h; ++y) {
            for (int x = 0; x < stretch->w; ++x) {
                const uint8_t* pixel = &stretch->rgba[(size_t(y) * stretch->w + x) * 4];
                if (!pixel[3]) continue;
                uint8_t* target = &canvas->rgba[(size_t(top + y) * Canvas::kWidth + left + x) * 4];
                if (pixel[3] >= target[3]) std::memcpy(target, pixel, 4);
                if (pixel[3] > kInk) {
                    min_x = std::min(min_x, left + x);
                    max_x = std::max(max_x, left + x);
                    min_y = std::min(min_y, top + y);
                    max_y = std::max(max_y, top + y);
                    p_min_x = std::min(p_min_x, left + x);
                    p_max_x = std::max(p_max_x, left + x);
                    p_min_y = std::min(p_min_y, top + y);
                }
            }
        }
        if (piece.diacritic != Diacritic::kNone && p_max_x >= p_min_x) {
            const int cx = (p_min_x + p_max_x) / 2 + (piece.diacritic == Diacritic::kTilde ? 8 : -4);
            DrawDiacritic(*canvas, piece.diacritic, cx, p_min_y, min_x, max_x, min_y, max_y);
        }
        cursor += std::min(piece.to, stretch->last_column + 1) - piece.from;
    }
    if (max_x < 0) return Fail<Label>(error, "the label is empty");
    return Render(*canvas, {min_x, max_x, min_y, max_y}, target_rect, fit, home);
}

// A stretch of an italic header row (rows 24 and 25): the pixels whose slanted column is in [from, to), then `gap`.
struct HeaderPiece {
    char language;
    uint32_t row;
    int from, to, gap;
};
constexpr int kHeaderSlant = 22, kHeaderBase = 70;
constexpr HeaderPiece kPtPuzzleType[] = {{'S', 24, 0, 207, 0}, {'I', 24, 132, 335, 0}};
constexpr HeaderPiece kPtDifficulty[] = {{'S', 25, 0, 173, 1}, {'S', 24, 133, 167, 1}, {'S', 25, 191, 257, 1},
                                         {'S', 24, 167, 200, 0}};

int RowTop(int row) { return (row * kRowHeight + 3) & ~3; }

// A label lettered in its own row's place: the header pieces, or a whole row of another language's atlas (no pieces),
// on a canvas whose baseline is the row's `base`, so that it renders where it was when it fits.
std::optional<Label> ComposeInPlace(int row, int base, std::span<const HeaderPiece> pieces, const Atlas* whole,
                                    const AtlasOf& atlas_of, Rect target_rect, Box fit, std::string* error) {
    const auto canvas = std::make_unique<Canvas>();
    Ink ink;
    const auto put = [&](int x, int y, const uint8_t* pixel) {
        const int cx = x + kOrigin, cy = y - base + Canvas::kBaseline;
        if (!pixel[3] || cx < 0 || cy < 0 || cx >= Canvas::kWidth || cy >= Canvas::kHeight) return;
        uint8_t* target = &canvas->rgba[(size_t(cy) * Canvas::kWidth + cx) * 4];
        if (pixel[3] >= target[3]) std::memcpy(target, pixel, 4);
        if (pixel[3] > kInk) ink.Add(cx, cy);
    };
    if (whole) {
        for (int y = 0; y < int(target_rect.h); ++y)
            for (int x = 0; x < kWordColumns; ++x) put(x, y, &(*whole)[(size_t(int(target_rect.y) + y) * kAtlasWidth + x) * 4]);
    }
    int cursor = 0;
    for (const HeaderPiece& piece : pieces) {
        const Atlas* atlas = atlas_of(piece.language);
        if (!atlas || atlas->size() != size_t(kAtlasWidth) * kAtlasHeight * 4)
            return Fail<Label>(error, "a menu atlas the header is cut from is missing");
        const int top = RowTop(int(piece.row));
        const Piece cut{piece.language, top, top + int(kSlot.h) - 1, top + kHeaderBase, piece.from, piece.to, 0,
                        Diacritic::kNone, kHeaderSlant};
        const std::optional<Stretch> stretch = CutPiece(*atlas, cut, true);
        if (!stretch) return Fail<Label>(error, "a letter of the menu atlas is not where it was found");
        for (int y = 0; y < stretch->h; ++y) {
            for (int x = 0; x < stretch->w; ++x) {
                const int tx = stretch->x0 + x - piece.from + cursor, ty = stretch->y0 + y - top;
                if (tx < 0 || ty < 0 || tx >= int(kSlot.w) || ty >= int(kSlot.h)) continue;
                put(tx, ty + RowTop(row) - int(target_rect.y), &stretch->rgba[(size_t(y) * stretch->w + x) * 4]);
            }
        }
        cursor += piece.to - piece.from + piece.gap;
    }
    if (ink.max_x < 0) return Fail<Label>(error, "the label is empty");
    fit.x0 = std::max(fit.x0, ink.min_x - kOrigin);
    return Render(*canvas, ink, target_rect, fit, base);
}

bool PaintPortugueseTitleMenu(Bytes& entry, const AtlasOf& atlas_of, std::string* error) {
    const std::optional<size_t> offset = AtlasSurface(entry, error);
    if (!offset) return false;
    const std::span<uint8_t> surface = std::span<uint8_t>(entry).subspan(*offset, size_t(kAtlasWidth) * kAtlasHeight);
    const std::optional<std::vector<MenuFace>> faces = MenuFaces(entry, error);
    if (!faces) return false;
    Atlas atlas = DecodeAtlas(surface);
    const Atlas before = atlas;
    const Atlas* es = atlas_of('S');
    if (!es || es->size() != atlas.size()) return Fail<bool>(error, "Spanish menu atlas missing").has_value();

    // Each label is drawn over its whole band, which clears what the row held, and kept where its key shows it whole.
    // Nothing shows the "Press any Button" row; its label keeps its band's middle.
    const auto band = [](int row) -> Rect {
        const int top = row * kRowHeight;
        return {0, uint32_t(top), kAtlasWidth, uint32_t(std::min(kRowHeight, int(kAtlasHeight) - top))};
    };
    const auto fit = [&](int row) -> Box {
        const int top = row * kRowHeight;
        const Box seen = VisibleBox(*faces, row, kVisibleMargin).value_or(Box{0, top + 8, int(kSlot.w) - 1, top + kRowHeight - 9});
        return {std::max(kLeft, seen.x0), seen.y0 - top, std::min(seen.x1, int(kSlot.w) - kRightMargin - 1), seen.y1 - top};
    };
    const auto set = [&](const std::optional<Label>& label) {
        if (!label) return false;
        const Rect& r = label->rect;
        for (uint32_t y = 0; y < r.h; ++y)
            std::memcpy(&atlas[(size_t(r.y + y) * kAtlasWidth + r.x) * 4], &label->rgba[size_t(y) * r.w * 4], size_t(r.w) * 4);
        return true;
    };

    // Native Spanish rows: Fácil (10), Difícil (12), Partida casual (18).
    for (const int row : {10, 12, 18})
        if (!set(ComposeInPlace(row, RowTop(row) - row * kRowHeight + kHome, {}, es, atlas_of, band(row), fit(row), error)))
            return false;
    // The italic headers: "Tipo de " (Spanish) + "enigma" (Italian), since no menu atlas has the q, b, r or ç of
    // "quebra-cabeça" in this lettering; "Dificul" + "d" + "ad" + "e" (Spanish).
    for (const auto& [row, pieces] : {std::pair<int, std::span<const HeaderPiece>>{24, kPtPuzzleType},
                                      std::pair<int, std::span<const HeaderPiece>>{25, kPtDifficulty}}) {
        if (!set(ComposeInPlace(row, RowTop(row) - row * kRowHeight + kHeaderBase, pieces, nullptr, atlas_of, band(row),
                                fit(row), error)))
            return false;
    }
    struct RowJob {
        int row;
        std::span<const Piece> recipe;
    };
    const RowJob jobs[] = {
        {0, kPtTeatroDourado},   {2, kPtColiseu},          {3, kPtArenaOnline},      {4, kPtConfiguracoes},
        {5, kPortuguese},        {6, kPtNovoJogo},         {7, kPtCarregarJogo},     {8, kPtClassico},
        {13, kPtSolo},           {14, kPtDupla},           {15, kPtRecordes},
        {16, kPtRankingBabel},   {17, kPtPartidaRanqueada},{19, kPtPartidaComAmigo},
        {20, kPtRankingArena},   {21, kPtEnviar},          {22, kPtBaixar},
        {23, kPtPressAnyButton}, {26, kPtSeguro},
    };
    for (const RowJob& job : jobs) {
        const int home = RowTop(job.row) - job.row * kRowHeight + kHome;
        if (!set(ComposeFromPieces(job.recipe, atlas_of, band(job.row), fit(job.row), home, true, error))) return false;
    }

    // Only the blocks whose pixels changed are encoded again.
    const uint32_t blocks_wide = kAtlasWidth / 4;
    for (uint32_t by = 0; by < kAtlasHeight / 4; ++by) {
        for (uint32_t bx = 0; bx < blocks_wide; ++bx) {
            uint8_t pixels[64];
            bool changed = false;
            for (uint32_t py = 0; py < 4; ++py) {
                const size_t at = (size_t(by * 4 + py) * kAtlasWidth + bx * 4) * 4;
                std::memcpy(pixels + py * 16, &atlas[at], 16);
                changed = changed || std::memcmp(&atlas[at], &before[at], 16) != 0;
            }
            if (changed) prompts::EncodeBc3Block(pixels, surface.data() + (size_t(by) * blocks_wide + bx) * 16);
        }
    }
    return true;
}

} // namespace

std::optional<Bytes> PaintPortugueseMenu(Bytes entry, const AtlasOf& atlas_of, std::string* error) {
    if (!PaintPortugueseTitleMenu(entry, atlas_of, error)) return std::nullopt;
    return entry;
}

std::optional<Label> ComposeLocalizedLabel(char language, const AtlasOf& atlas_of, std::string* error) {
    const std::span<const Piece> recipe = Recipe(language);
    if (recipe.empty()) return Fail<Label>(error, "no localized label for this text language");
    // The other languages' labels stay as they were made.
    return ComposeFromPieces(recipe, atlas_of, kSlot, kSlotFit, kHome, language == 'P', error);
}

std::optional<Bytes> PaintLabel(Bytes entry, const Label& label, std::string* error) {
    const std::optional<size_t> offset = AtlasSurface(entry, error);
    if (!offset) return std::nullopt;
    const std::span<uint8_t> surface = std::span<uint8_t>(entry).subspan(*offset, size_t(kAtlasWidth) * kAtlasHeight);
    const Rect& r = label.rect;
    if (label.rgba.size() != size_t(r.w) * r.h * 4 || r.x % 4 || r.y % 4 || r.w % 4 || r.h % 4)
        return Fail<Bytes>(error, "the label does not fit whole blocks");
    const uint32_t blocks_wide = kAtlasWidth / 4;
    for (uint32_t by = r.y / 4; by < (r.y + r.h) / 4; ++by) {
        for (uint32_t bx = r.x / 4; bx < (r.x + r.w) / 4; ++bx) {
            uint8_t pixels[64];
            prompts::DecodeBc3Block(surface.data() + (size_t(by) * blocks_wide + bx) * 16, pixels);
            for (int i = 3; i < 64; i += 4)
                if (pixels[i]) return Fail<Bytes>(error, "the sixth label's slot is not empty in this menu atlas");
        }
    }
    if (!prompts::ReplaceBc3Region(surface, kAtlasWidth, kAtlasHeight, r.x, r.y, r.w, r.h, label.rgba))
        return Fail<Bytes>(error, "the label is outside the menu atlas");
    return entry;
}

std::optional<prompts::Installation> BuildInstallation(const std::filesystem::path& app0, char language,
                                                       std::string* error, bool with_no_clothes,
                                                       bool* no_clothes_installed, bool with_label,
                                                       std::vector<std::string>* applied) {
    if (no_clothes_installed) *no_clothes_installed = false;
    if (applied) applied->clear();
    const Entry* entry = EntryOfLanguage(language);
    if (!entry) return Fail<prompts::Installation>(error, "no title scene model for this text language");
    if (!with_label && language != 'P') return Fail<prompts::Installation>(error, "nothing to install");
    prompts::CpkArchive archive;
    std::string why;
    const auto read = [&](const Entry& wanted, std::string* failed) -> std::optional<Bytes> {
        const prompts::CpkEntry* found = archive.Find(wanted.path);
        if (!found) return Fail<Bytes>(failed, std::string("no ") + wanted.path);
        std::optional<Bytes> data = archive.Read(*found, kMaxEntry, failed);
        if (data && (data->size() != wanted.size || prompts::Crc32(*data) != wanted.crc))
            return Fail<Bytes>(failed, std::string(wanted.path) + " is not the supported game's");
        return data;
    };
    if (!archive.Open(app0 / "data" / "Model.cpk", &why)) return Fail<prompts::Installation>(error, "Model.cpk: " + why);

    // The title scene model and the menu atlases its paint comes from, shared by the modules that paint it.
    std::optional<Bytes> original;
    std::vector<std::pair<char, Atlas>> atlases;
    const auto atlas_lookup = [&](char source) -> const Atlas* {
        for (const auto& [letter, atlas] : atlases)
            if (letter == source) return &atlas;
        return nullptr;
    };
    const auto load_menu = [&](std::string* failed) {
        if (original) return true;
        std::optional<Bytes> model = read(*entry, failed);
        if (!model) return false;
        std::vector<std::pair<char, Atlas>> decoded;
        if (language != 0) {
            for (const char source : LocalizedSources(language)) {
                const Entry* wanted = EntryOfLanguage(source);
                const bool reuse_original = (source == language) || (language == 'P' && source == 0);
                std::optional<Bytes> data = reuse_original ? model : read(*wanted, failed);
                if (!data) return false;
                std::optional<Atlas> atlas = DecodeMenuAtlas(*data, failed);
                if (!atlas) return false;
                decoded.emplace_back(source, std::move(*atlas));
            }
        }
        atlases = std::move(decoded);
        original = std::move(model);
        return true;
    };

    std::vector<prompts::OverlayModule> modules;
    if (with_label) {
        modules.push_back({kLabelModule, [&](prompts::EntryStage& stage, std::string* failed) {
            if (!load_menu(failed)) return false;
            const std::optional<Label> label = language == 0 ? ComposeLabel(*original, failed)
                                                             : ComposeLocalizedLabel(language, atlas_lookup, failed);
            if (!label) return false;
            std::optional<Bytes> painted = PaintLabel(*original, *label, failed);
            if (!painted) return false;
            stage.Put(entry->path, std::move(*painted));
            return true;
        }});
    }
    if (language == 'P') {
        modules.push_back({"pt-BR menu", [&](prompts::EntryStage& stage, std::string* failed) {
            if (!load_menu(failed)) return false;
            const Bytes* labelled = stage.Read(entry->path);
            Bytes painted = labelled ? *labelled : *original;
            if (!PaintPortugueseTitleMenu(painted, atlas_lookup, failed)) return false;
            stage.Put(entry->path, std::move(painted));
            return true;
        }});
        modules.push_back({"pt-BR title screen", [&](prompts::EntryStage& stage, std::string* failed) {
            std::vector<std::pair<char, title_screen::Texture>> textures;
            std::optional<Bytes> english;
            for (const title_screen::Entry& wanted : title_screen::Entries()) {
                std::optional<Bytes> data = read({wanted.path, wanted.language, wanted.size, wanted.crc}, failed);
                if (!data) return false;
                std::optional<title_screen::Texture> texture = title_screen::DecodeTexture(*data, failed);
                if (!texture) return false;
                textures.emplace_back(wanted.language, std::move(*texture));
                if (wanted.language == 0) english = std::move(data);
            }
            const std::optional<title_screen::Texture> composed = title_screen::ComposePortuguese(
                [&](char source) -> const title_screen::Texture* {
                    for (const auto& [letter, texture] : textures)
                        if (letter == source) return &texture;
                    return nullptr;
                },
                failed);
            if (!composed) return false;
            std::optional<Bytes> title = title_screen::Paint(std::move(*english), *composed, failed);
            if (!title) return false;
            stage.Put(title_screen::Entries().front().path, std::move(*title));
            return true;
        }});
        // The pt-BR artwork recipes for Model.cpk's other entries go in the same overlay.
        const auto targets = artwork::Targets(artwork::PtBrPlan());
        if (const auto it = targets.find(artwork::kModelArchive); it != targets.end()) {
            for (const std::string& path : it->second) {
                modules.push_back({"pt-BR artwork " + path, [&archive, path](prompts::EntryStage& stage,
                                                                             std::string* failed) {
                    const prompts::CpkEntry* found = archive.Find(path);
                    if (!found) {
                        *failed = "no " + path;
                        return false;
                    }
                    std::optional<Bytes> data = archive.Read(*found, kMaxEntry, failed);
                    if (!data) return false;
                    if (!artwork::ApplyPtBr(archive, artwork::kModelArchive, path, *data)) {
                        *failed = "no artwork recipe applied";
                        return false;
                    }
                    stage.Put(path, std::move(*data));
                    return true;
                }});
            }
        }
    }
    prompts::Composition composition = prompts::ComposeModules(archive, modules);
    for (const prompts::ModuleFailure& failure : composition.failed)
        std::printf("Model.cpk overlay: %s unavailable (%s)\n", failure.module.c_str(), failure.error.c_str());

    prompts::Replacements required, models;
    for (const auto& [path, data] : composition.entries) required.emplace_back(path, &data);
    std::deque<Bytes> art;
    if (with_no_clothes && composition.Applied(kLabelModule)) {
        std::string model_error;
        const auto unavailable = [](const char* why) {
            std::printf("No Clothes: character models unavailable (%s)\n", why);
        };
        try {
            std::vector<no_clothes::Replacement> built;
            if (!no_clothes::BuildModelEntries(app0, archive, built, &model_error)) unavailable(model_error.c_str());
            else
                for (auto& [path, bytes] : built) models.emplace_back(std::move(path), &art.emplace_back(std::move(bytes)));
        } catch (const std::exception& thrown) {
            models.clear();
            unavailable(thrown.what());
        }
    }
    if (required.empty() && models.empty()) {
        return Fail<prompts::Installation>(
            error, composition.failed.empty() ? "nothing to install" : composition.failed.front().error);
    }
    std::string dropped;
    std::optional<prompts::ArchiveOverlay> overlay = prompts::OverlayKeeping(archive, required, models, &dropped, &why);
    if (!overlay) return Fail<prompts::Installation>(error, "Model.cpk: " + why);
    if (!dropped.empty()) {
        std::printf("No Clothes: character models unavailable (%s)\n", dropped.c_str());
        models.clear();
    }
    if (no_clothes_installed) *no_clothes_installed = !models.empty();
    prompts::Installation installation;
    installation.entries = required.size() + models.size();
    for (const prompts::Replacements* list : {&required, &models})
        for (const auto& [path, data] : *list) installation.bytes += data->size();
    installation.archives.push_back({"/app0/data/Model.cpk", std::move(*overlay)});
    if (applied) *applied = std::move(composition.applied);
    return installation;
}

} // namespace cfb::exit_game
