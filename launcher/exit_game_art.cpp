#include "exit_game_art.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "prompt_archive.h"
#include "prompt_texture.h"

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
struct Piece {
    char language;
    int y0, y1, base, from, to, gap;
};

constexpr int kWordColumns = 780;
constexpr int kShearTenths = 6;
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

std::span<const Piece> Recipe(char language) {
    switch (language) {
    case 'F': return kFrench;
    case 'I': return kItalian;
    case 'G': return kGerman;
    case 'S': return kSpanish;
    default: return {};
    }
}

struct Canvas {
    static constexpr int kWidth = 1400, kHeight = 420, kBaseline = 240;
    std::vector<uint8_t> rgba = std::vector<uint8_t>(size_t(kWidth) * kHeight * 4);
};

// The piece's pixels, without the fragments of neighbouring letters its cut leaves (kMinFragment pixels and fewer).
struct Stretch {
    int x0 = 0, y0 = 0, w = 0, h = 0, last_column = 0;
    std::vector<uint8_t> rgba;
};

int ShearedColumn(int x, int y, int base) {
    return (10 * x - kShearTenths * (base - y)) / 10;
}

std::optional<Stretch> CutPiece(const Atlas& atlas, const Piece& piece) {
    Stretch s;
    int x1 = 0, y1 = 0, last = kNoInk;
    s.x0 = kWordColumns;
    s.y0 = int(kAtlasHeight);
    std::vector<std::pair<int, int>> pixels;
    for (int y = piece.y0; y <= piece.y1; ++y) {
        for (int x = 0; x < kWordColumns; ++x) {
            if (atlas[(size_t(y) * kAtlasWidth + x) * 4 + 3] <= kInk) continue;
            const int column = ShearedColumn(x, y, piece.base);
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
    std::vector<std::pair<int, int>> stack, members;
    int next = 0;
    for (const auto& [px, py] : pixels) {
        const size_t start = size_t(py - s.y0) * s.w + (px - s.x0);
        if (component[start]) continue;
        component[start] = ++next;
        members.clear();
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
                    component[at] = next;
                    stack.emplace_back(nx, ny);
                }
            }
        }
        if (members.size() <= kMinFragment)
            for (const auto& [x, y] : members) std::memset(&s.rgba[(size_t(y) * s.w + x) * 4], 0, 4);
    }
    return s;
}

} // namespace

std::span<const Entry> Entries() {
    return kEntries;
}

const Entry* EntryOfLanguage(char language) {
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
    static constexpr char french[] = {'F', 'S'}, italian[] = {'I', 0}, german[] = {'G'}, spanish[] = {'S'};
    switch (language) {
    case 'F': return french;
    case 'I': return italian;
    case 'G': return german;
    case 'S': return spanish;
    default: return {};
    }
}

std::optional<Label> ComposeLocalizedLabel(char language, const AtlasOf& atlas_of, std::string* error) {
    const std::span<const Piece> recipe = Recipe(language);
    if (recipe.empty()) return Fail<Label>(error, "no localized label for this text language");
    constexpr int kOrigin = 64;
    const auto canvas = std::make_unique<Canvas>();
    int cursor = kOrigin;
    int min_x = Canvas::kWidth, max_x = -1, min_y = Canvas::kHeight, max_y = -1;
    for (const Piece& piece : recipe) {
        const Atlas* atlas = atlas_of(piece.language);
        if (!atlas || atlas->size() != size_t(kAtlasWidth) * kAtlasHeight * 4)
            return Fail<Label>(error, "a menu atlas the label is cut from is missing");
        const std::optional<Stretch> stretch = CutPiece(*atlas, piece);
        if (!stretch) return Fail<Label>(error, "a letter of the menu atlas is not where it was found");
        cursor += piece.gap;
        const int left = cursor + stretch->x0 - piece.from, top = Canvas::kBaseline + stretch->y0 - piece.base;
        if (left < 0 || top < 0 || left + stretch->w > Canvas::kWidth || top + stretch->h > Canvas::kHeight)
            return Fail<Label>(error, "the label does not fit its canvas");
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
                }
            }
        }
        cursor += std::min(piece.to, stretch->last_column + 1) - piece.from;
    }
    if (max_x < 0) return Fail<Label>(error, "the label is empty");

    // The label keeps the other labels' baseline and size. A longer text or a descender that would leave the slot's
    // rows (free in every language) first moves the label up, then scales it down in proportion.
    constexpr int kEdge = 2, kRightMargin = 16, kHome = kBaseline - int(kSlot.y);
    const int ascent = Canvas::kBaseline - min_y, descent = max_y - Canvas::kBaseline + 1, width = max_x - min_x + 1;
    const double scale = std::min({1.0, double(int(kSlot.h) - 2 * kEdge) / (ascent + descent),
                                   double(int(kSlot.w) - kLeft - kRightMargin) / width});
    const double base = std::max(kEdge + ascent * scale, std::min<double>(kHome, int(kSlot.h) - kEdge - descent * scale));

    Label label;
    label.rect = kSlot;
    label.rgba.assign(size_t(kSlot.w) * kSlot.h * 4, 0);
    for (int y = 0; y < int(kSlot.h); ++y) {
        const double y_from = (y - base) / scale + Canvas::kBaseline, y_to = (y + 1 - base) / scale + Canvas::kBaseline;
        for (int x = 0; x < int(kSlot.w); ++x) {
            const double x_from = (x - kLeft) / scale + min_x, x_to = (x + 1 - kLeft) / scale + min_x;
            if (x_to <= min_x || x_from >= max_x + 1 || y_to <= min_y || y_from >= max_y + 1) continue;
            double weight = 0, alpha = 0, color[3] = {0, 0, 0};
            for (int sy = std::max(int(std::floor(y_from)), min_y); sy < std::min(int(std::ceil(y_to)), max_y + 1); ++sy) {
                const double wy = std::min<double>(sy + 1, y_to) - std::max<double>(sy, y_from);
                for (int sx = std::max(int(std::floor(x_from)), min_x); sx < std::min(int(std::ceil(x_to)), max_x + 1); ++sx) {
                    const double w = wy * (std::min<double>(sx + 1, x_to) - std::max<double>(sx, x_from));
                    const uint8_t* pixel = &canvas->rgba[(size_t(sy) * Canvas::kWidth + sx) * 4];
                    weight += w;
                    alpha += w * pixel[3];
                    for (int c = 0; c < 3; ++c) color[c] += w * pixel[3] * pixel[c];
                }
            }
            if (alpha <= 0) continue;
            uint8_t* out = &label.rgba[(size_t(y) * kSlot.w + x) * 4];
            for (int c = 0; c < 3; ++c) out[c] = uint8_t(std::lround(color[c] / alpha));
            out[3] = uint8_t(std::lround(alpha / weight));
        }
    }
    return label;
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
                                                       std::string* error) {
    const Entry* entry = EntryOfLanguage(language);
    if (!entry) return Fail<prompts::Installation>(error, "no title scene model for this text language");
    prompts::CpkArchive archive;
    std::string why;
    const auto read = [&](const Entry& wanted) -> std::optional<Bytes> {
        const prompts::CpkEntry* found = archive.Find(wanted.path);
        if (!found) return Fail<Bytes>(&why, std::string("no ") + wanted.path);
        std::optional<Bytes> data = archive.Read(*found, kMaxEntry, &why);
        if (data && (data->size() != wanted.size || prompts::Crc32(*data) != wanted.crc))
            return Fail<Bytes>(&why, std::string(wanted.path) + " is not the supported game's");
        return data;
    };
    if (!archive.Open(app0 / "data" / "Model.cpk", &why)) return Fail<prompts::Installation>(error, "Model.cpk: " + why);
    std::optional<Bytes> original = read(*entry);
    if (!original) return Fail<prompts::Installation>(error, "Model.cpk: " + why);
    std::optional<Label> label;
    if (entry == &kEntries[0]) {
        label = ComposeLabel(*original, &why);
    } else {
        std::vector<std::pair<char, Atlas>> atlases;
        for (const char source : LocalizedSources(language)) {
            const Entry* wanted = EntryOfLanguage(source);
            std::optional<Bytes> data = source == language ? original : read(*wanted);
            if (!data) return Fail<prompts::Installation>(error, "Model.cpk: " + why);
            std::optional<Atlas> atlas = DecodeMenuAtlas(*data, &why);
            if (!atlas) return Fail<prompts::Installation>(error, std::string(wanted->path) + ": " + why);
            atlases.emplace_back(source, std::move(*atlas));
        }
        label = ComposeLocalizedLabel(
            language,
            [&](char source) -> const Atlas* {
                for (const auto& [letter, atlas] : atlases)
                    if (letter == source) return &atlas;
                return nullptr;
            },
            &why);
    }
    if (!label) return Fail<prompts::Installation>(error, why);
    std::optional<Bytes> painted = PaintLabel(std::move(*original), *label, &why);
    if (!painted) return Fail<prompts::Installation>(error, std::string(entry->path) + ": " + why);
    const std::pair<std::string, const Bytes*> replaced[] = {{entry->path, &*painted}};
    std::optional<prompts::ArchiveOverlay> overlay = archive.Overlay(replaced, &why);
    if (!overlay) return Fail<prompts::Installation>(error, "Model.cpk: " + why);
    prompts::Installation installation;
    installation.entries = 1;
    installation.bytes = painted->size();
    installation.archives.push_back({"/app0/data/Model.cpk", std::move(*overlay)});
    return installation;
}

} // namespace cfb::exit_game
