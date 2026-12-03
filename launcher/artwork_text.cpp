#include "artwork_text.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <tuple>
#include <utility>

#include "net/json.h"
#include "prompt_texture.h"

namespace cfb {
extern const EmbeddedFile kPtBrArtworkFiles[];
} // namespace cfb

namespace cfb::artwork {
namespace {

constexpr size_t kMaxEntry = 64u << 20;
constexpr char kLanguages[] = {'E', 'F', 'G', 'I', 'S'};

template <typename T>
std::optional<T> Fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return std::nullopt;
}

uint32_t Le32(std::span<const uint8_t> d, size_t at) {
    return uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 | uint32_t(d[at + 3]) << 24;
}

bool IsApk(std::span<const uint8_t> d) { return d.size() >= 16 && Le32(d, 0) == 0x20000; }

// The members of an APK or, otherwise, of an Atlus PAC.
std::optional<std::vector<prompts::Member>> MembersOf(std::span<const uint8_t> d, std::string* error) {
    return IsApk(d) ? prompts::ApkMembers(d, error) : prompts::PacMembers(d, error);
}

bool IEquals(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

uint8_t* At(Image& image, int x, int y) { return &image.rgba[(size_t(y) * image.w + x) * 4]; }
const uint8_t* At(const Image& image, int x, int y) { return &image.rgba[(size_t(y) * image.w + x) * 4]; }

Image Blank(int w, int h) { return {w, h, std::vector<uint8_t>(size_t(w) * h * 4, 0)}; }

int Luminance(const uint8_t* p) { return p[0] * 3 + p[1] * 6 + p[2]; }

// ---- Texture formats ----

enum class Format { kBc1, kBc2, kBc3, kRaw32 };

struct Dds {
    Format format = Format::kBc3;
    uint32_t masks[4] = {}; // R, G, B, A of a 32-bit surface
};

Dds DdsOf(std::span<const uint8_t> payload, const TextureInfo& t) {
    Dds dds;
    dds.format = t.format == "DXT1"   ? Format::kBc1
                 : t.format == "DXT3" ? Format::kBc2
                 : t.format == "DXT5" ? Format::kBc3
                                      : Format::kRaw32;
    for (int i = 0; i < 4; ++i) dds.masks[i] = Le32(payload, t.dds_offset + 92 + size_t(i) * 4);
    return dds;
}

uint32_t LevelDim(uint32_t size, uint32_t level) { return std::max(size >> level, 1u); }

size_t LevelBytes(Format format, uint32_t w, uint32_t h) {
    if (format == Format::kRaw32) return size_t(w) * h * 4;
    return size_t((w + 3) / 4) * ((h + 3) / 4) * (format == Format::kBc1 ? 8 : 16);
}

size_t LevelOffset(Format format, const TextureInfo& t, uint32_t level) {
    size_t at = t.data_offset;
    for (uint32_t k = 0; k < level; ++k) at += LevelBytes(format, LevelDim(t.width, k), LevelDim(t.height, k));
    return at;
}

uint8_t FromMask(uint32_t v, uint32_t mask) {
    if (!mask) return 255;
    const int shift = std::countr_zero(mask);
    const uint32_t max = mask >> shift;
    return uint8_t(((v & mask) >> shift) * 255 / max);
}

uint32_t ToMask(uint8_t v, uint32_t mask) {
    if (!mask) return 0;
    const int shift = std::countr_zero(mask);
    const uint32_t max = mask >> shift;
    return ((uint32_t(v) * max + 127) / 255) << shift;
}

void Unpack565(uint16_t c, int rgb[3]) {
    const int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    rgb[0] = (r << 3) | (r >> 2);
    rgb[1] = (g << 2) | (g >> 4);
    rgb[2] = (b << 3) | (b >> 2);
}

void DecodeBc1Block(const uint8_t* block, uint8_t rgba[64]) {
    const uint16_t c0 = uint16_t(block[0] | block[1] << 8), c1 = uint16_t(block[2] | block[3] << 8);
    int colors[4][4];
    Unpack565(c0, colors[0]);
    Unpack565(c1, colors[1]);
    colors[0][3] = colors[1][3] = colors[2][3] = 255;
    for (int k = 0; k < 3; ++k) {
        if (c0 > c1) {
            colors[2][k] = (2 * colors[0][k] + colors[1][k]) / 3;
            colors[3][k] = (colors[0][k] + 2 * colors[1][k]) / 3;
        } else {
            colors[2][k] = (colors[0][k] + colors[1][k]) / 2;
            colors[3][k] = 0;
        }
    }
    colors[3][3] = c0 > c1 ? 255 : 0;
    uint32_t bits;
    std::memcpy(&bits, block + 4, 4);
    for (int i = 0; i < 16; ++i)
        for (int k = 0; k < 4; ++k) rgba[i * 4 + k] = uint8_t(colors[(bits >> (2 * i)) & 3][k]);
}

// The colour half of a BC3 encoding is a four-colour BC1 block; a block with transparent pixels takes the three-colour
// mode, its endpoints swapped and its indices refitted.
void EncodeBc1Block(const uint8_t rgba[64], uint8_t* out) {
    uint8_t opaque[64], bc3[16];
    bool transparent = false;
    for (int i = 0; i < 16; ++i) {
        std::memcpy(opaque + i * 4, rgba + i * 4, 4);
        if (rgba[i * 4 + 3] < 128) {
            transparent = true;
            opaque[i * 4 + 3] = 0;
        } else {
            opaque[i * 4 + 3] = 255;
        }
    }
    prompts::EncodeBc3Block(opaque, bc3);
    if (!transparent) {
        std::memcpy(out, bc3 + 8, 8);
        return;
    }
    uint16_t c0 = uint16_t(bc3[8] | bc3[9] << 8), c1 = uint16_t(bc3[10] | bc3[11] << 8);
    if (c0 > c1) std::swap(c0, c1);
    int palette[3][3];
    Unpack565(c0, palette[0]);
    Unpack565(c1, palette[1]);
    for (int k = 0; k < 3; ++k) palette[2][k] = (palette[0][k] + palette[1][k]) / 2;
    uint32_t bits = 0;
    for (int i = 0; i < 16; ++i) {
        int best = 3;
        if (rgba[i * 4 + 3] >= 128) {
            long best_error = LONG_MAX;
            for (int k = 0; k < 3; ++k) {
                long e = 0;
                for (int c = 0; c < 3; ++c) e += long(rgba[i * 4 + c] - palette[k][c]) * (rgba[i * 4 + c] - palette[k][c]);
                if (e < best_error) {
                    best_error = e;
                    best = k;
                }
            }
        }
        bits |= uint32_t(best) << (2 * i);
    }
    out[0] = uint8_t(c0);
    out[1] = uint8_t(c0 >> 8);
    out[2] = uint8_t(c1);
    out[3] = uint8_t(c1 >> 8);
    std::memcpy(out + 4, &bits, 4);
}

// BC2 (DXT3): four bits of alpha per pixel, then a four-colour BC1 block (the colour half of a BC3 block).
void DecodeBc2Block(const uint8_t* block, uint8_t rgba[64]) {
    uint8_t bc3[16] = {255, 255};
    std::memcpy(bc3 + 8, block + 8, 8);
    prompts::DecodeBc3Block(bc3, rgba);
    for (int i = 0; i < 16; ++i) rgba[i * 4 + 3] = uint8_t(((block[i / 2] >> (4 * (i % 2))) & 15) * 17);
}

void EncodeBc2Block(const uint8_t rgba[64], uint8_t* out) {
    uint8_t bc3[16];
    prompts::EncodeBc3Block(rgba, bc3);
    std::memcpy(out + 8, bc3 + 8, 8);
    for (int i = 0; i < 8; ++i)
        out[i] = uint8_t((rgba[i * 8 + 3] * 15 + 127) / 255 | ((rgba[i * 8 + 7] * 15 + 127) / 255) << 4);
}

Image DecodeSurface(std::span<const uint8_t> payload, const Dds& dds, size_t at, uint32_t w, uint32_t h) {
    Image image = Blank(int(w), int(h));
    if (dds.format == Format::kRaw32) {
        for (uint32_t i = 0; i < w * h; ++i) {
            const uint32_t v = Le32(payload, at + size_t(i) * 4);
            for (int c = 0; c < 4; ++c) image.rgba[size_t(i) * 4 + c] = FromMask(v, dds.masks[c]);
        }
        return image;
    }
    const size_t block_bytes = dds.format == Format::kBc1 ? 8 : 16;
    const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            uint8_t pixels[64];
            const uint8_t* block = payload.data() + at + (size_t(by) * bw + bx) * block_bytes;
            if (dds.format == Format::kBc1) DecodeBc1Block(block, pixels);
            else if (dds.format == Format::kBc2) DecodeBc2Block(block, pixels);
            else prompts::DecodeBc3Block(block, pixels);
            for (uint32_t py = 0; py < 4 && by * 4 + py < h; ++py)
                for (uint32_t px = 0; px < 4 && bx * 4 + px < w; ++px)
                    std::memcpy(At(image, int(bx * 4 + px), int(by * 4 + py)), pixels + (py * 4 + px) * 4, 4);
        }
    }
    return image;
}

bool Touches(const std::vector<Rect>& regions, int x, int y, int w, int h) {
    for (const Rect& r : regions)
        if (x < r.x + r.w && r.x < x + w && y < r.y + r.h && r.y < y + h) return true;
    return false;
}

// Writes the pixels of `after` that differ from `before` back into the surface: only the blocks (or, uncompressed, the
// pixels) inside `regions` that changed are encoded again.
void EncodeChanged(std::span<uint8_t> payload, const Dds& dds, size_t at, const Image& before, const Image& after,
                   const std::vector<Rect>& regions) {
    const int w = after.w, h = after.h;
    if (dds.format == Format::kRaw32) {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (!Touches(regions, x, y, 1, 1) || std::memcmp(At(before, x, y), At(after, x, y), 4) == 0) continue;
                uint32_t v = 0;
                for (int c = 0; c < 4; ++c) v |= ToMask(At(after, x, y)[c], dds.masks[c]);
                for (int b = 0; b < 4; ++b) payload[at + (size_t(y) * w + x) * 4 + b] = uint8_t(v >> (8 * b));
            }
        }
        return;
    }
    const size_t block_bytes = dds.format == Format::kBc1 ? 8 : 16;
    const int bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            if (!Touches(regions, bx * 4, by * 4, 4, 4)) continue;
            uint8_t pixels[64];
            bool changed = false;
            for (int py = 0; py < 4; ++py) {
                for (int px = 0; px < 4; ++px) {
                    const int x = std::min(bx * 4 + px, w - 1), y = std::min(by * 4 + py, h - 1);
                    changed = changed || std::memcmp(At(before, x, y), At(after, x, y), 4) != 0;
                    std::memcpy(pixels + (py * 4 + px) * 4, At(after, x, y), 4);
                }
            }
            if (!changed) continue;
            uint8_t* block = payload.data() + at + (size_t(by) * bw + bx) * block_bytes;
            if (dds.format == Format::kBc1) EncodeBc1Block(pixels, block);
            else if (dds.format == Format::kBc2) EncodeBc2Block(pixels, block);
            else prompts::EncodeBc3Block(pixels, block);
        }
    }
}

// ---- Containers ----

std::optional<std::pair<size_t, size_t>> SpriteTable(std::span<const uint8_t> spd) {
    if (spd.size() < 0x20 || std::memcmp(spd.data(), "SPR0", 4) != 0) return std::nullopt;
    const size_t count = size_t(spd[0x16] | spd[0x17] << 8), table = Le32(spd, 0x1C);
    if (table > spd.size() || count * 0xA0 > spd.size() - table) return std::nullopt;
    return std::pair<size_t, size_t>(table, count);
}

// Sprite `id`'s rectangle (at 0x20) and drawn size (at 0x38) set to `to`.
bool MoveSprite(std::span<uint8_t> spd, int id, const Rect& to) {
    const std::optional<std::pair<size_t, size_t>> table = SpriteTable(spd);
    if (!table) return false;
    for (size_t i = 0; i < table->second; ++i) {
        const size_t e = table->first + i * 0xA0;
        if (int(Le32(spd, e)) != id) continue;
        if (Le32(spd, e + 0x28) != Le32(spd, e + 0x38) || Le32(spd, e + 0x2C) != Le32(spd, e + 0x3C)) return false;
        const uint32_t values[] = {uint32_t(to.x), uint32_t(to.y), uint32_t(to.w), uint32_t(to.h)};
        for (size_t k = 0; k < 4; ++k)
            for (size_t b = 0; b < 4; ++b) spd[e + 0x20 + k * 4 + b] = uint8_t(values[k] >> (8 * b));
        for (size_t k = 0; k < 2; ++k)
            for (size_t b = 0; b < 4; ++b) spd[e + 0x38 + k * 4 + b] = uint8_t(values[2 + k] >> (8 * b));
        return true;
    }
    return false;
}

// (dx, dy) added to sprite `id`'s quad offset (signed, at 0x30) when its rectangle is `rect`.
bool OffsetSprite(std::span<uint8_t> spd, int id, const Rect& rect, std::pair<int, int> by) {
    const std::optional<std::pair<size_t, size_t>> table = SpriteTable(spd);
    if (!table) return false;
    for (size_t i = 0; i < table->second; ++i) {
        const size_t e = table->first + i * 0xA0;
        if (int(Le32(spd, e)) != id) continue;
        if (int(Le32(spd, e + 0x20)) != rect.x || int(Le32(spd, e + 0x24)) != rect.y || int(Le32(spd, e + 0x28)) != rect.w ||
            int(Le32(spd, e + 0x2C)) != rect.h)
            return false;
        const uint32_t values[] = {uint32_t(int(Le32(spd, e + 0x30)) + by.first), uint32_t(int(Le32(spd, e + 0x34)) + by.second)};
        for (size_t k = 0; k < 2; ++k)
            for (size_t b = 0; b < 4; ++b) spd[e + 0x30 + k * 4 + b] = uint8_t(values[k] >> (8 * b));
        return true;
    }
    return false;
}

uint32_t Be32(std::span<const uint8_t> d, size_t at) {
    return uint32_t(d[at]) << 24 | uint32_t(d[at + 1]) << 16 | uint32_t(d[at + 2]) << 8 | uint32_t(d[at + 3]);
}

// The DDS of texture `id` (from 1) of a GFS0 model: its first chunk (type 0x000100FC) holds a count and, for each
// texture, its name, two flag bytes, its size, the DDS and four bytes.
std::optional<std::pair<size_t, size_t>> GmdTexture(std::span<const uint8_t> gmd, uint32_t id, std::string* error) {
    using Found = std::pair<size_t, size_t>;
    constexpr size_t kChunk = 0x10, kBody = 0x20;
    if (gmd.size() < kBody + 4 || Be32(gmd, kChunk + 4) != 0x000100fc) return Fail<Found>(error, "the model has no textures");
    const size_t length = Be32(gmd, kChunk + 8);
    if (length < kBody - kChunk + 4 || length > gmd.size() - kChunk) return Fail<Found>(error, "the model's textures are out of range");
    const size_t end = kChunk + length;
    size_t at = kBody + 4;
    const uint32_t count = Be32(gmd, kBody);
    for (uint32_t i = 1; i <= count && end - at >= 2; ++i) {
        const size_t name = size_t(gmd[at]) << 8 | gmd[at + 1];
        at += 2;
        if (name > end - at || end - at - name < 6) break;
        at += name + 2;
        const size_t size = Be32(gmd, at);
        at += 4;
        if (size > end - at) break;
        if (i == id) return Found(at, size);
        at += size;
        if (end - at < 4) break;
        at += 4;
    }
    return Fail<Found>(error, "no texture " + std::to_string(id) + " in the model");
}

// ---- Recipes ----

std::optional<Rect> ParseRect(const net::Json& j) {
    if (!j.is_array() || j.size() != 4) return std::nullopt;
    const auto& v = j.items();
    return Rect{int(v[0].as_int()), int(v[1].as_int()), int(v[2].as_int()), int(v[3].as_int())};
}

std::optional<std::pair<int, int>> ParsePair(const net::Json& j) {
    if (!j.is_array() || j.size() != 2) return std::nullopt;
    return std::pair<int, int>(int(j.items()[0].as_int()), int(j.items()[1].as_int()));
}

double Number(const net::Json& j, double fallback = 0) {
    return j.is_number() ? std::strtod(j.dump().c_str(), nullptr) : fallback;
}

std::optional<std::vector<std::pair<double, double>>> ParsePoints(const net::Json& j) {
    std::vector<std::pair<double, double>> out;
    for (const net::Json& p : j.items()) {
        if (!p.is_array() || p.size() != 2 || !p.items()[0].is_number() || !p.items()[1].is_number()) return std::nullopt;
        const double x = Number(p.items()[0]), y = Number(p.items()[1]);
        if (std::abs(x) > 4096 || std::abs(y) > 4096) return std::nullopt;
        out.emplace_back(x, y);
    }
    if (out.size() > 512) return std::nullopt;
    return out;
}

std::optional<Piece::Glyph> ParseGlyph(const net::Json& j, std::string* error) {
    Piece::Glyph g;
    const std::optional<std::vector<std::pair<double, double>>> along = ParsePoints(j["along"]);
    if (!along) return Fail<Piece::Glyph>(error, "glyph: bad along");
    const double half = Number(j["half"]);
    for (const net::Json& sj : j["strokes"].items()) {
        Piece::Glyph::Stroke s;
        if (const net::Json& arc = sj["arc"]; arc.is_array()) {
            // [cx, cy, rx, ry, from, to]: degrees, 0 to the right, clockwise (y down)
            if (arc.size() != 6) return Fail<Piece::Glyph>(error, "glyph: an arc needs six numbers");
            double v[6];
            for (size_t i = 0; i < 6; ++i) v[i] = Number(arc.items()[i]);
            const int n = std::clamp(int(std::ceil(std::abs(v[5] - v[4]) / 5)), 4, 144);
            for (int i = 0; i <= n; ++i) {
                const double a = (v[4] + (v[5] - v[4]) * i / n) * 3.14159265358979323846 / 180;
                s.path.emplace_back(v[0] + v[2] * std::cos(a), v[1] + v[3] * std::sin(a));
            }
        } else {
            const std::optional<std::vector<std::pair<double, double>>> path = ParsePoints(sj["path"]);
            if (!path) return Fail<Piece::Glyph>(error, "glyph: bad path");
            s.path = *path;
        }
        if (const net::Json& w = sj["width"]; w.is_array()) {
            for (const net::Json& v : w.items()) s.width.push_back(Number(v));
            if (s.width.size() != 1 && s.width.size() != s.path.size()) return Fail<Piece::Glyph>(error, "glyph: one width per point");
        } else if (w.is_number()) {
            s.width.push_back(Number(w));
        }
        const std::optional<std::vector<std::pair<double, double>>> own = ParsePoints(sj["along"]);
        if (!own) return Fail<Piece::Glyph>(error, "glyph: bad along");
        s.along = own->empty() ? *along : *own;
        s.half = Number(sj["half"], half);
        if (s.width.empty() && s.half > 0) s.width.push_back(2 * s.half);
        if (s.path.size() < 2 || s.width.empty() || (!s.along.empty() && (s.along.size() < 2 || s.half <= 0)))
            return Fail<Piece::Glyph>(error, "glyph: a stroke needs a path, a width and, along a source stroke, its half width");
        for (const double w : s.width)
            if (w <= 0 || w > 256) return Fail<Piece::Glyph>(error, "glyph: stroke width out of range");
        g.strokes.push_back(std::move(s));
    }
    if (g.strokes.empty() || g.strokes.size() > 64) return Fail<Piece::Glyph>(error, "glyph: no strokes");
    if (j["color"].is_array() && j["color"].size() == 3)
        g.color = std::array<uint8_t, 3>{uint8_t(j["color"].items()[0].as_int()), uint8_t(j["color"].items()[1].as_int()),
                                         uint8_t(j["color"].items()[2].as_int())};
    g.rough = int(std::clamp<int64_t>(j["rough"].as_int(), 0, 100));
    g.seed = int(j["seed"].as_int(1));
    g.slant = double(j["slant"].as_int()) / 100.0;
    return g;
}

std::optional<Piece> ParsePiece(const net::Json& j, std::string* error) {
    Piece p;
    const std::string& lang = j["lang"].as_string();
    p.lang = lang.empty() ? 'E' : lang[0];
    if (std::find(std::begin(kLanguages), std::end(kLanguages), p.lang) == std::end(kLanguages))
        return Fail<Piece>(error, "unknown language " + lang);
    p.box = ParseRect(j["box"]);
    p.rows = ParsePair(j["rows"]);
    if (j["base"].is_number()) p.base = int(j["base"].as_int());
    if (const auto cols = ParsePair(j["cols"])) {
        p.from = cols->first;
        p.to = cols->second;
    }
    p.gap = int(j["gap"].as_int());
    p.dx = int(j["dx"].as_int());
    p.dy = int(j["dy"].as_int());
    p.scale = int(j["scale"].as_int(1000));
    for (const net::Json& e : j["erase"].items())
        if (const auto r = ParseRect(e)) p.erase.push_back(*r);
    p.on = int(j["on"].as_int(-1));
    if (const auto at = ParsePair(j["at"])) {
        p.at_from = at->first;
        p.at_to = at->second;
    }
    p.below = j["below"].as_bool();
    p.whole = j["whole"].as_bool();
    p.draw = j["draw"].as_string();
    p.size = int(j["size"].as_int());
    p.stroke = int(j["stroke"].as_int());
    p.donor = j["donor"].as_string();
    for (const net::Json& k : j["keep"].items())
        if (const auto point = ParsePair(k)) p.keep.push_back(*point);
    const std::string& flip = j["flip"].as_string();
    p.flip_x = flip.find('x') != std::string::npos;
    p.flip_y = flip.find('y') != std::string::npos;
    p.rotate = int(j["rotate"].as_int());
    p.shift = ParsePair(j["shift"]);
    if (j["tint"].is_array() && j["tint"].size() == 3)
        p.tint = std::array<uint8_t, 3>{uint8_t(j["tint"].items()[0].as_int()), uint8_t(j["tint"].items()[1].as_int()),
                                        uint8_t(j["tint"].items()[2].as_int())};
    if (j["clip"].is_array()) {
        const std::optional<std::vector<std::pair<double, double>>> clip = ParsePoints(j["clip"]);
        if (!clip || clip->size() < 3) return Fail<Piece>(error, "a piece's clip needs a polygon");
        p.clip = *clip;
    }
    p.tone = ParsePair(j["tone"]);
    if (p.tone && (p.tone->first < 0 || p.tone->first > 4000 || std::abs(p.tone->second) > 255))
        return Fail<Piece>(error, "piece tone out of range");
    if (j["glyph"].is_object()) {
        std::optional<Piece::Glyph> glyph = ParseGlyph(j["glyph"], error);
        if (!glyph) return std::nullopt;
        p.glyph = std::move(*glyph);
    }
    if (p.scale < 100 || p.scale > 4000) return Fail<Piece>(error, "piece scale out of range");
    if (!p.draw.empty() && (p.on < 0 || p.size <= 0 || p.stroke <= 0)) return Fail<Piece>(error, "a drawn mark needs on, size and stroke");
    return p;
}

std::optional<Patch> ParsePatch(const net::Json& j, std::string* error) {
    Patch p;
    const std::optional<std::vector<std::pair<double, double>>> points = ParsePoints(j["points"]);
    if (!points || points->size() < 3) return Fail<Patch>(error, "a patch needs a polygon");
    p.points = *points;
    p.grow = Number(j["grow"]);
    p.feather = Number(j["feather"], 0.5);
    if (j["fill"].is_array() && j["fill"].size() == 4) {
        std::array<uint8_t, 4> fill{};
        for (size_t c = 0; c < 4; ++c) fill[c] = uint8_t(std::clamp<int64_t>(j["fill"].items()[c].as_int(), 0, 255));
        p.fill = fill;
    }
    const std::string& lang = j["lang"].as_string();
    p.lang = lang.empty() ? 'E' : lang[0];
    if (std::find(std::begin(kLanguages), std::end(kLanguages), p.lang) == std::end(kLanguages))
        return Fail<Patch>(error, "unknown language " + lang);
    p.donor = j["donor"].as_string();
    const auto pair = [&](const net::Json& v, std::pair<double, double>& out) {
        if (v.is_array() && v.size() == 2) out = {Number(v.items()[0]), Number(v.items()[1])};
    };
    pair(j["center"], p.center);
    pair(j["shift"], p.shift);
    p.scale = int(j["scale"].as_int(1000));
    if (j["blend"].is_string()) p.blend = j["blend"].as_string();
    if (const net::Json& t = j["tone"]; t.is_array()) {
        if (t.size() != 6) return Fail<Patch>(error, "a patch's tone needs six numbers");
        std::array<int, 6> tone{};
        for (size_t c = 0; c < 6; ++c) tone[c] = int(std::clamp<int64_t>(t.items()[c].as_int(), c < 3 ? 0 : -255, c < 3 ? 4000 : 255));
        p.tone = tone;
    }
    const std::string& flip = j["flip"].as_string();
    p.flip_x = flip.find('x') != std::string::npos;
    p.flip_y = flip.find('y') != std::string::npos;
    if (p.blend != "replace" && p.blend != "max" && p.blend != "min") return Fail<Patch>(error, "unknown patch blend");
    if (p.scale < 100 || p.scale > 4000 || p.grow < 0 || p.grow > 64 || p.feather < 0.05 || p.feather > 32)
        return Fail<Patch>(error, "patch out of range");
    return p;
}

std::optional<Label> ParseLabel(const net::Json& j, std::string* error) {
    Label l;
    l.text = j["text"].as_string();
    l.texture = uint32_t(j["texture"].as_int(1));
    l.sprite = int(j["sprite"].as_int());
    const std::optional<Rect> rect = ParseRect(j["rect"]);
    if (!rect || rect->w <= 0 || rect->h <= 0) return Fail<Label>(error, l.text + ": no rect");
    l.rect = *rect;
    l.place = ParseRect(j["place"]);
    if (l.place && (l.sprite <= 0 || l.place->w <= 0 || l.place->h <= 0)) return Fail<Label>(error, l.text + ": bad place");
    l.visible = ParseRect(j["visible"]);
    if (l.visible && (l.visible->w <= 0 || l.visible->h <= 0 || l.visible->x < l.rect.x || l.visible->y < l.rect.y ||
                      l.visible->x + l.visible->w > l.rect.x + l.rect.w || l.visible->y + l.visible->h > l.rect.y + l.rect.h))
        return Fail<Label>(error, l.text + ": the visible area is not inside the rectangle");
    l.offset = ParsePair(j["offset"]);
    for (const net::Json& t : j["twins"].items()) l.twins.push_back(int(t.as_int()));
    if ((l.offset || !l.twins.empty()) &&
        (!l.offset || l.sprite <= 0 || std::abs(l.offset->first) > 512 || std::abs(l.offset->second) > 512 ||
         std::any_of(l.twins.begin(), l.twins.end(), [&](int t) { return t <= 0 || t == l.sprite; })))
        return Fail<Label>(error, l.text + ": bad offset");
    if (j["clear"].is_string()) l.clear = j["clear"].as_string();
    if (l.clear != "rect" && l.clear != "median" && l.clear != "letters" && l.clear != "none" && l.clear != "shade" &&
        l.clear != "fill" && l.clear != "union" && l.clear != "darkest" && l.clear != "inpaint" && l.clear != "heal")
        return Fail<Label>(error, l.text + ": unknown clear");
    l.heal = ParsePair(j["heal"]);
    if ((l.clear == "heal") != l.heal.has_value()) return Fail<Label>(error, l.text + ": heal needs clear heal");
    if (j["fill"].is_array() && j["fill"].size() == 4)
        for (int c = 0; c < 4; ++c) l.fill[c] = uint8_t(j["fill"].items()[size_t(c)].as_int());
    for (const net::Json& e : j["clear_rects"].items())
        if (const auto r = ParseRect(e)) l.clear_rects.push_back(*r);
    for (const net::Json& e : j["fill_rects"].items())
        if (const auto r = ParseRect(e)) l.fill_rects.push_back(*r);
    l.slant = double(j["slant"].as_int()) / 100.0;
    l.rise = double(j["rise"].as_int()) / 100.0;
    l.anchor = ParsePair(j["anchor"]);
    if (j["align"].is_string()) l.align = j["align"].as_string();
    l.margin = int(j["margin"].as_int(2));
    l.ink = int(j["ink"].as_int(24));
    l.min_fragment = int(j["min_fragment"].as_int(40));
    l.max_scale = int(j["max_scale"].as_int(1000));
    l.halo = int(j["halo"].as_int(3));
    l.knockout = j["knockout"].as_bool();
    l.shadow = ParsePair(j["shadow"]);
    if (const net::Json& g = j["glow"]; g.is_object()) {
        Label::Glow glow;
        const auto color = [](const net::Json& c, std::array<uint8_t, 3>& out) {
            if (c.is_array() && c.size() == 3)
                for (size_t i = 0; i < 3; ++i) out[i] = uint8_t(std::clamp<int64_t>(c.items()[i].as_int(), 0, 255));
        };
        color(g["fill"], glow.fill);
        color(g["shade"], glow.shade);
        glow.sigma = double(g["sigma"].as_int(50)) / 10.0;
        glow.gain = int(g["gain"].as_int(490));
        glow.cap = int(g["cap"].as_int(255));
        glow.full = int(g["full"].as_int(255));
        glow.floor = int(g["floor"].as_int(-1));
        glow.own = g["own"].as_bool();
        if (g["ground"].is_array()) color(g["ground"], glow.ground.emplace());
        if (const auto offset = ParsePair(g["offset"])) std::tie(glow.dx, glow.dy) = *offset;
        glow.sigma_x = double(g["sigma_x"].as_int()) / 10.0;
        glow.tones = double(g["tones"].as_int()) / 10.0;
        glow.chroma = g["chroma"].as_bool();
        if (glow.sigma <= 0 || glow.sigma > 20 || glow.full <= 0 || glow.full > 255 || glow.sigma_x < 0 || glow.sigma_x > 40 ||
            glow.tones < 0 || glow.tones > 40)
            return Fail<Label>(error, l.text + ": glow out of range");
        l.glow = glow;
    }
    for (const net::Json& pj : j["pieces"].items()) {
        std::optional<Piece> p = ParsePiece(pj, error);
        if (!p) return Fail<Label>(error, l.text + ": " + *error);
        if (p->on >= int(l.pieces.size())) return Fail<Label>(error, l.text + ": a mark is on a later piece");
        l.pieces.push_back(std::move(*p));
    }
    for (const net::Json& pj : j["patches"].items()) {
        std::optional<Patch> p = ParsePatch(pj, error);
        if (!p) return Fail<Label>(error, l.text + ": " + *error);
        l.patches.push_back(std::move(*p));
    }
    if (l.pieces.empty() ? l.patches.empty() : l.pieces.front().on >= 0) return Fail<Label>(error, l.text + ": no letters");
    return l;
}

std::optional<Recipe> ParseRecipe(const EmbeddedFile& file, std::string* error) {
    const std::optional<net::Json> root =
        net::Json::parse(std::string_view(reinterpret_cast<const char*>(file.data), file.size));
    if (!root || !root->is_object()) return Fail<Recipe>(error, "invalid JSON");
    Recipe r;
    r.name = file.name;
    r.archive = (*root)["archive"].as_string();
    r.entry = (*root)["entry"].as_string();
    r.member = (*root)["member"].as_string();
    for (const auto& [lang, s] : (*root)["sources"].members()) {
        Source source;
        source.lang = lang.empty() ? '?' : lang[0];
        source.entry = s["entry"].as_string();
        source.member = s["member"].as_string();
        source.size = uint32_t(s["size"].as_int());
        source.crc = uint32_t(std::strtoul(s["crc"].as_string().c_str(), nullptr, 16));
        r.sources.push_back(std::move(source));
    }
    const bool has_english = std::any_of(r.sources.begin(), r.sources.end(),
                                         [&](const Source& s) { return s.lang == 'E' && IEquals(s.entry, r.entry); });
    if (r.archive.empty() || r.entry.empty() || !has_english) return Fail<Recipe>(error, "no archive, entry or English source");
    for (const auto& [name, d] : (*root)["donors"].members()) {
        Donor donor;
        donor.name = name;
        donor.entry = d["entry"].as_string();
        donor.member = d["member"].as_string();
        donor.texture = uint32_t(d["texture"].as_int(1));
        donor.size = uint32_t(d["size"].as_int());
        donor.crc = uint32_t(std::strtoul(d["crc"].as_string().c_str(), nullptr, 16));
        if (donor.entry.empty()) return Fail<Recipe>(error, "donor " + name + " has no entry");
        r.donors.push_back(std::move(donor));
    }
    for (const net::Json& lj : (*root)["labels"].items()) {
        std::optional<Label> l = ParseLabel(lj, error);
        if (!l) return std::nullopt;
        for (const Piece& p : l->pieces)
            if (!p.donor.empty() && std::none_of(r.donors.begin(), r.donors.end(), [&](const Donor& d) { return d.name == p.donor; }))
                return Fail<Recipe>(error, l->text + ": no donor " + p.donor);
        for (const Patch& p : l->patches)
            if (!p.donor.empty() && std::none_of(r.donors.begin(), r.donors.end(), [&](const Donor& d) { return d.name == p.donor; }))
                return Fail<Recipe>(error, l->text + ": no donor " + p.donor);
        r.labels.push_back(std::move(*l));
    }
    if (r.labels.empty()) return Fail<Recipe>(error, "no labels");
    return r;
}

// ---- Composition ----

struct Cut {
    Image image;
    int x0 = 0, y0 = 0; // source position of the image's corner
    double scale = 1;
    int base = 0;                            // source baseline row
    std::vector<std::pair<int, int>> strong; // source pixels of the letters, for diacritics
    double shear_base = 0;
};

double Column(double slant, double shear_base, int x, int y) { return x + slant * (y - shear_base); }

// Area-averaged, alpha-weighted resampling by `scale`.
Image Resample(const Image& src, double scale) {
    const int w = std::max(1, int(std::ceil(src.w * scale))), h = std::max(1, int(std::ceil(src.h * scale)));
    Image out = Blank(w, h);
    for (int y = 0; y < h; ++y) {
        const double y_from = y / scale, y_to = (y + 1) / scale;
        for (int x = 0; x < w; ++x) {
            const double x_from = x / scale, x_to = (x + 1) / scale;
            double weight = 0, alpha = 0, color[3] = {0, 0, 0};
            for (int sy = int(std::floor(y_from)); sy < std::min(int(std::ceil(y_to)), src.h); ++sy) {
                const double wy = std::min<double>(sy + 1, y_to) - std::max<double>(sy, y_from);
                for (int sx = int(std::floor(x_from)); sx < std::min(int(std::ceil(x_to)), src.w); ++sx) {
                    const double wgt = wy * (std::min<double>(sx + 1, x_to) - std::max<double>(sx, x_from));
                    const uint8_t* p = At(src, sx, sy);
                    weight += wgt;
                    alpha += wgt * p[3];
                    for (int c = 0; c < 3; ++c) color[c] += wgt * p[3] * p[c];
                }
            }
            if (alpha <= 0 || weight <= 0) continue;
            uint8_t* t = At(out, x, y);
            for (int c = 0; c < 3; ++c) t[c] = uint8_t(std::lround(color[c] / alpha));
            t[3] = uint8_t(std::clamp(std::lround(alpha * scale * scale), 0l, 255l));
        }
    }
    return out;
}

std::optional<Cut> CutPiece(const Image& src, const Label& label, const Piece& piece, std::string* error) {
    Rect box = piece.box.value_or(label.rect);
    const double shear_base = box.y + box.h;
    if (piece.rows) {
        const int top = std::max(box.y, piece.rows->first), bottom = std::min(box.y + box.h, piece.rows->second);
        box.y = top;
        box.h = bottom - top;
    }
    box.w = std::min(box.w, src.w - box.x);
    box.h = std::min(box.h, src.h - box.y);
    if (box.x < 0 || box.y < 0 || box.w <= 0 || box.h <= 0) return Fail<Cut>(error, "a piece's box is outside the texture");
    const auto inside = [&](int x, int y) {
        for (const Rect& e : piece.erase)
            if (x >= e.x && x < e.x + e.w && y >= e.y && y < e.y + e.h) return false;
        if (!piece.clip.empty()) {
            const double px = x + 0.5, py = y + 0.5;
            bool in = false;
            for (size_t i = 0, k = piece.clip.size() - 1; i < piece.clip.size(); k = i++) {
                const auto [ax, ay] = piece.clip[k];
                const auto [bx, by] = piece.clip[i];
                if ((ay > py) != (by > py) && px < ax + (py - ay) * (bx - ax) / (by - ay)) in = !in;
            }
            if (!in) return false;
        }
        const double c = Column(label.slant, shear_base, x, y);
        return c >= piece.from && c < piece.to;
    };
    const auto index = [&](int x, int y) { return size_t(y - box.y) * box.w + (x - box.x); };
    std::vector<uint8_t> state(size_t(box.w) * box.h, 0); // 1 strong, 2 kept, 3 faint kept
    for (int y = box.y; y < box.y + box.h; ++y)
        for (int x = box.x; x < box.x + box.w; ++x)
            if (At(src, x, y)[3] > label.ink && inside(x, y)) state[index(x, y)] = 1;
    // Small pieces left at a cut or the box's edge are slivers of the neighbouring letters; specks are dropped anywhere.
    std::vector<std::pair<int, int>> stack, members;
    for (int y = box.y; y < box.y + box.h; ++y) {
        for (int x = box.x; x < box.x + box.w; ++x) {
            if (state[index(x, y)] != 1) continue;
            members.clear();
            stack.assign(1, {x, y});
            state[index(x, y)] = 2;
            bool at_edge = false;
            while (!stack.empty()) {
                const auto [px, py] = stack.back();
                stack.pop_back();
                members.emplace_back(px, py);
                const double c = Column(label.slant, shear_base, px, py);
                at_edge = at_edge || c < piece.from + 1.5 || c >= piece.to - 1.5 || px == box.x || py == box.y ||
                          px == box.x + box.w - 1 || py == box.y + box.h - 1;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = px + dx, ny = py + dy;
                        if (nx < box.x || ny < box.y || nx >= box.x + box.w || ny >= box.y + box.h) continue;
                        if (state[index(nx, ny)] != 1) continue;
                        state[index(nx, ny)] = 2;
                        stack.emplace_back(nx, ny);
                    }
                }
            }
            const bool kept = piece.keep.empty() || std::any_of(members.begin(), members.end(), [&](const auto& m) {
                                  return std::any_of(piece.keep.begin(), piece.keep.end(), [&](const auto& k) {
                                      return std::abs(m.first - k.first) <= 2 && std::abs(m.second - k.second) <= 2;
                                  });
                              });
            if (!kept || (piece.whole && at_edge) ||
                members.size() < size_t(at_edge ? label.min_fragment : label.min_fragment / 3))
                for (const auto& [mx, my] : members) state[index(mx, my)] = 0;
        }
    }
    Cut cut;
    for (int y = box.y; y < box.y + box.h; ++y)
        for (int x = box.x; x < box.x + box.w; ++x)
            if (state[index(x, y)] == 2) cut.strong.emplace_back(x, y);
    if (cut.strong.empty()) return Fail<Cut>(error, "a piece holds no letter where it was found");
    // The soft edge of the kept letters, out to `halo` pixels.
    for (int ring = 0; ring < label.halo; ++ring) {
        std::vector<size_t> grow;
        for (int y = box.y; y < box.y + box.h; ++y) {
            for (int x = box.x; x < box.x + box.w; ++x) {
                const uint8_t alpha = At(src, x, y)[3];
                if (state[index(x, y)] != 0 || alpha == 0 || alpha > label.ink || !inside(x, y)) continue;
                bool next_to = false;
                for (int dy = -1; dy <= 1 && !next_to; ++dy)
                    for (int dx = -1; dx <= 1 && !next_to; ++dx) {
                        const int nx = x + dx, ny = y + dy;
                        next_to = nx >= box.x && ny >= box.y && nx < box.x + box.w && ny < box.y + box.h &&
                                  (state[index(nx, ny)] == 2 || state[index(nx, ny)] == 3);
                    }
                if (next_to) grow.push_back(index(x, y));
            }
        }
        for (const size_t i : grow) state[i] = 3;
    }
    int x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN, lowest = INT_MIN;
    for (int y = box.y; y < box.y + box.h; ++y)
        for (int x = box.x; x < box.x + box.w; ++x)
            if (state[index(x, y)] >= 2) {
                x0 = std::min(x0, x);
                y0 = std::min(y0, y);
                x1 = std::max(x1, x);
                y1 = std::max(y1, y);
            }
    for (const auto& p : cut.strong) lowest = std::max(lowest, p.second);
    cut.x0 = x0;
    cut.y0 = y0;
    cut.base = piece.base.value_or(lowest);
    cut.shear_base = shear_base;
    cut.image = Blank(x1 - x0 + 1, y1 - y0 + 1);
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
            if (state[index(x, y)] >= 2) std::memcpy(At(cut.image, x - x0, y - y0), At(src, x, y), 4);
    if (piece.flip_x || piece.flip_y) {
        Image turned = Blank(cut.image.w, cut.image.h);
        for (int y = 0; y < turned.h; ++y)
            for (int x = 0; x < turned.w; ++x)
                std::memcpy(At(turned, piece.flip_x ? turned.w - 1 - x : x, piece.flip_y ? turned.h - 1 - y : y), At(cut.image, x, y), 4);
        cut.image = std::move(turned);
        lowest = INT_MIN;
        for (auto& [sx, sy] : cut.strong) {
            if (piece.flip_x) sx = x0 + x1 - sx;
            if (piece.flip_y) sy = y0 + y1 - sy;
            lowest = std::max(lowest, sy);
        }
        cut.base = piece.base.value_or(lowest);
    }
    if (piece.tint)
        for (size_t i = 0; i < cut.image.rgba.size(); i += 4) std::memcpy(&cut.image.rgba[i], piece.tint->data(), 3);
    if (piece.tone)
        for (size_t i = 0; i < cut.image.rgba.size(); ++i)
            if (i % 4 != 3)
                cut.image.rgba[i] = uint8_t(std::clamp<long>(std::lround(cut.image.rgba[i] * piece.tone->first / 1000.0) + piece.tone->second, 0, 255));
    if (piece.rotate != 0) {
        const double angle = piece.rotate / 10.0 * 3.14159265358979323846 / 180, c = std::cos(angle), s = std::sin(angle);
        const double px = (cut.image.w - 1) / 2.0, py = cut.base - cut.y0; // the pivot, in the image
        double lo_x = 1e9, lo_y = 1e9, hi_x = -1e9, hi_y = -1e9;
        const double w = cut.image.w - 1.0, h = cut.image.h - 1.0;
        const std::pair<double, double> corners[] = {{0, 0}, {w, 0}, {0, h}, {w, h}};
        for (const auto& [cx, cy] : corners) {
            const double rx = c * (cx - px) - s * (cy - py), ry = s * (cx - px) + c * (cy - py);
            lo_x = std::min(lo_x, rx);
            lo_y = std::min(lo_y, ry);
            hi_x = std::max(hi_x, rx);
            hi_y = std::max(hi_y, ry);
        }
        const int ox = int(std::floor(lo_x)), oy = int(std::floor(lo_y));
        Image turned = Blank(int(std::ceil(hi_x)) - ox + 2, int(std::ceil(hi_y)) - oy + 2);
        for (int y = 0; y < turned.h; ++y) {
            for (int x = 0; x < turned.w; ++x) {
                const double rx = x + ox, ry = y + oy, sx = c * rx + s * ry + px, sy = -s * rx + c * ry + py;
                const int fx = int(std::floor(sx)), fy = int(std::floor(sy));
                double alpha = 0, color[3] = {0, 0, 0};
                for (int k = 0; k < 4; ++k) {
                    const int qx = fx + k % 2, qy = fy + k / 2;
                    if (qx < 0 || qy < 0 || qx >= cut.image.w || qy >= cut.image.h) continue;
                    const double wgt = (k % 2 ? sx - fx : 1 - (sx - fx)) * (k / 2 ? sy - fy : 1 - (sy - fy));
                    const uint8_t* q = At(cut.image, qx, qy);
                    alpha += wgt * q[3];
                    for (int ch = 0; ch < 3; ++ch) color[ch] += wgt * q[3] * q[ch];
                }
                if (alpha <= 0) continue;
                uint8_t* t = At(turned, x, y);
                for (int ch = 0; ch < 3; ++ch) t[ch] = uint8_t(std::lround(color[ch] / alpha));
                t[3] = uint8_t(std::clamp(std::lround(alpha), 0l, 255l));
            }
        }
        const double pivot_x = cut.x0 + px, pivot_y = cut.base;
        for (auto& [sx, sy] : cut.strong) {
            const double rx = sx - pivot_x, ry = sy - pivot_y;
            sx = int(std::lround(pivot_x + c * rx - s * ry));
            sy = int(std::lround(pivot_y + s * rx + c * ry));
        }
        cut.image = std::move(turned);
        cut.x0 = int(std::lround(pivot_x)) + ox;
        cut.y0 = cut.base + oy;
    }
    if (piece.scale != 1000) {
        cut.scale = piece.scale / 1000.0;
        cut.image = Resample(cut.image, cut.scale);
    }
    return cut;
}

// The lettering's fill and, when it has one, its shadow: the commonest colour of the opaque pixels, and of the visible
// pixels far from it.
struct Colors {
    uint8_t fill[4] = {255, 255, 255, 255}, shade[4] = {0, 0, 0, 0};
};

// An opaque `ground` the letters are set on is not their fill.
Colors SampleColors(const Image& image, const uint8_t* ground = nullptr) {
    std::array<int, 4096> counts{};
    const auto bucket = [](const uint8_t* p) { return (p[0] >> 4) << 8 | (p[1] >> 4) << 4 | (p[2] >> 4); };
    for (size_t i = 0; i < image.rgba.size(); i += 4)
        if (image.rgba[i + 3] >= 250 && (!ground || std::abs(Luminance(&image.rgba[i]) - Luminance(ground)) >= 300))
            ++counts[size_t(bucket(&image.rgba[i]))];
    const int fill = int(std::max_element(counts.begin(), counts.end()) - counts.begin());
    Colors colors;
    double sum[4] = {}, n = 0, shade[4] = {}, m = 0;
    for (size_t i = 0; i < image.rgba.size(); i += 4) {
        const uint8_t* p = &image.rgba[i];
        if (p[3] >= 250 && bucket(p) == fill) {
            for (int c = 0; c < 3; ++c) sum[c] += p[c];
            ++n;
        }
    }
    for (int c = 0; c < 3; ++c) colors.fill[c] = n > 0 ? uint8_t(std::lround(sum[c] / n)) : 255;
    for (size_t i = 0; i < image.rgba.size(); i += 4) {
        const uint8_t* p = &image.rgba[i];
        if (p[3] < 64 || std::abs(Luminance(p) - Luminance(colors.fill)) < 600) continue;
        for (int c = 0; c < 4; ++c) shade[c] += p[c];
        ++m;
    }
    if (m > 0)
        for (int c = 0; c < 4; ++c) colors.shade[c] = uint8_t(std::lround(shade[c] / m));
    return colors;
}

void Stamp(Image& image, double fx, double fy, double radius, const uint8_t color[4]) {
    for (int y = std::max(0, int(fy - radius - 1)); y <= std::min(image.h - 1, int(fy + radius + 1)); ++y) {
        for (int x = std::max(0, int(fx - radius - 1)); x <= std::min(image.w - 1, int(fx + radius + 1)); ++x) {
            const double coverage = std::clamp(radius + 0.5 - std::hypot(x + 0.5 - fx, y + 0.5 - fy), 0.0, 1.0);
            const uint8_t a = uint8_t(std::lround(coverage * color[3]));
            uint8_t* t = At(image, x, y);
            if (a > t[3]) {
                std::memcpy(t, color, 3);
                t[3] = a;
            }
        }
    }
}

// A diacritic drawn with a round brush along its stroke, `size` wide, in the lettering's colours.
Image DrawMark(const std::string& kind, int size, int stroke, double slant, const Colors& colors,
               const std::optional<std::pair<int, int>>& shadow) {
    std::vector<std::pair<double, double>> path; // unit coordinates, y down, (0, 0) the mark's bottom middle
    constexpr double kPi = 3.14159265358979323846;
    if (kind == "tilde") {
        for (int t = 0; t <= 32; ++t) {
            const double u = t / 32.0;
            path.emplace_back(u - 0.5, -0.2 - std::sin(u * 2 * kPi) * 0.16 - u * 0.06);
        }
    } else if (kind == "acute") {
        path = {{-0.2, 0}, {0.25, -0.55}};
    } else if (kind == "grave") {
        path = {{-0.25, -0.55}, {0.2, 0}};
    } else if (kind == "circumflex") {
        path = {{-0.45, 0}, {0, -0.45}, {0.45, 0}};
    } else if (kind == "ring") { // a letter o standing on (0, 0)
        for (int t = 0; t <= 48; ++t)
            path.emplace_back(0.36 * std::sin(t / 48.0 * 2 * kPi), -0.5 + 0.5 * std::cos(t / 48.0 * 2 * kPi));
    } else { // cedilla, hanging from (0, 0)
        path = {{0.05, 0}, {-0.05, 0.3}, {0.25, 0.45}, {0.15, 0.7}, {-0.25, 0.85}};
    }
    const double radius = stroke / 2.0, pad = radius + 2 + (shadow ? std::max(std::abs(shadow->first), std::abs(shadow->second)) : 0);
    const int w = int(size * 1.6 + 2 * pad), h = int(size * 1.2 + 2 * pad);
    Image image = Blank(w, h);
    const double ox = w / 2.0, oy = kind == "cedilla" ? pad : h - pad;
    const auto trace = [&](double sx, double sy, const uint8_t color[4]) {
        for (size_t i = 0; i + 1 < path.size(); ++i) {
            for (int t = 0; t <= 24; ++t) {
                const double u = t / 24.0, px = path[i].first + (path[i + 1].first - path[i].first) * u,
                             py = path[i].second + (path[i + 1].second - path[i].second) * u;
                Stamp(image, ox + px * size - slant * py * size + sx, oy + py * size + sy, radius, color);
            }
        }
    };
    if (shadow && colors.shade[3]) trace(shadow->first, shadow->second, colors.shade);
    trace(0, 0, colors.fill);
    return image;
}

struct Placed {
    const Cut* cut = nullptr; // null for a drawn mark
    Image drawn;
    int x = 0, y = 0;
    const Image& image() const { return cut ? cut->image : drawn; }
};

struct Bounds {
    int x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;
    bool empty() const { return x1 < x0; }
    void add(int x, int y) {
        x0 = std::min(x0, x);
        y0 = std::min(y0, y);
        x1 = std::max(x1, x);
        y1 = std::max(y1, y);
    }
};

// The canvas bounds of the letter of a placed piece whose source columns are in [from, to).
Bounds LetterOf(const Placed& placed, const Label& label, double from, double to) {
    Bounds b;
    const Cut& cut = *placed.cut;
    for (const auto& [sx, sy] : cut.strong) {
        const double c = Column(label.slant, cut.shear_base, sx, sy);
        if (c < from || c >= to) continue;
        b.add(placed.x + int(std::lround((sx - cut.x0) * cut.scale)), placed.y + int(std::lround((sy - cut.y0) * cut.scale)));
    }
    return b;
}

// Rows of a canvas laid out without bounds: the label's baseline is row 0 at column 0.
constexpr int kRows = 16384, kRowOffset = 8192;

struct Profile {
    std::vector<int> right = std::vector<int>(kRows, INT_MIN);
    int rightmost = INT_MIN;
    void add(const Image& image, int x, int y, int ink) {
        for (int r = 0; r < image.h; ++r) {
            const int row = y + r + kRowOffset;
            if (row < 0 || row >= kRows) continue;
            for (int c = image.w - 1; c >= 0; --c) {
                if (At(image, c, r)[3] <= ink) continue;
                right[size_t(row)] = std::max(right[size_t(row)], x + c);
                rightmost = std::max(rightmost, x + c);
                break;
            }
        }
    }
};

// Where a piece goes after the ink laid out so far: `gap` pixels from it on the rows both have, its baseline on the
// label's (rising `rise` per pixel).
std::pair<int, int> Kern(const Profile& profile, const Image& image, int base_row, const Label& label, const Piece& piece) {
    std::vector<int> left(size_t(image.h), INT_MIN);
    int leftmost = INT_MAX;
    for (int r = 0; r < image.h; ++r)
        for (int c = 0; c < image.w; ++c)
            if (At(image, c, r)[3] > label.ink) {
                left[size_t(r)] = c;
                leftmost = std::min(leftmost, c);
                break;
            }
    const auto row_of = [&](int x) { return int(std::lround(-label.rise * x)) + piece.dy - base_row; };
    int x = profile.rightmost + 1 + piece.gap - (leftmost == INT_MAX ? 0 : leftmost);
    for (int iteration = 0; iteration < 6; ++iteration) {
        const int y = row_of(x);
        int best = INT_MIN;
        for (int r = 0; r < image.h; ++r) {
            const int row = y + r + kRowOffset;
            if (left[size_t(r)] == INT_MIN || row < 0 || row >= kRows || profile.right[size_t(row)] == INT_MIN) continue;
            best = std::max(best, profile.right[size_t(row)] + 1 + piece.gap - left[size_t(r)]);
        }
        if (best == INT_MIN) best = profile.rightmost + 1 + piece.gap - (leftmost == INT_MAX ? 0 : leftmost);
        if (best == x) break;
        x = best;
    }
    return {x + piece.dx, row_of(x)};
}

void Put(uint8_t* target, const uint8_t* pixel) {
    if (pixel[3] > target[3] || (pixel[3] == target[3] && pixel[3] && Luminance(pixel) > Luminance(target)))
        std::memcpy(target, pixel, 4);
}

// ---- Glyphs drawn from strokes ----

struct Spine {
    std::vector<std::pair<double, double>> p;
    std::vector<double> s; // arc length at each point
    double length() const { return s.back(); }
};

Spine SpineOf(const std::vector<std::pair<double, double>>& points) {
    Spine spine{points, {0}};
    for (size_t i = 1; i < points.size(); ++i)
        spine.s.push_back(spine.s.back() + std::hypot(points[i].first - points[i - 1].first, points[i].second - points[i - 1].second));
    return spine;
}

// The point at arc length t (past the ends, on the end segments' lines) and the unit normal there.
void PointAt(const Spine& spine, double t, double& x, double& y, double& nx, double& ny) {
    size_t i = 0;
    while (i + 2 < spine.p.size() && t > spine.s[i + 1]) ++i;
    const auto& [ax, ay] = spine.p[i];
    const auto& [bx, by] = spine.p[i + 1];
    const double len = std::max(spine.s[i + 1] - spine.s[i], 1e-9), tx = (bx - ax) / len, ty = (by - ay) / len;
    x = ax + tx * (t - spine.s[i]);
    y = ay + ty * (t - spine.s[i]);
    nx = -ty;
    ny = tx;
}

struct Nearest {
    double s = 0, side = 0, distance = 1e9; // arc length (beyond the ends on the end segments), signed and true distance
};

Nearest NearestOn(const Spine& spine, double px, double py) {
    Nearest best;
    const size_t last = spine.p.size() - 2;
    for (size_t i = 0; i <= last; ++i) {
        const auto& [ax, ay] = spine.p[i];
        const auto& [bx, by] = spine.p[i + 1];
        const double len = std::max(spine.s[i + 1] - spine.s[i], 1e-9), tx = (bx - ax) / len, ty = (by - ay) / len;
        const double along = (px - ax) * tx + (py - ay) * ty, across = -(px - ax) * ty + (py - ay) * tx;
        const double clamped = std::clamp(along, 0.0, len);
        const double distance = std::hypot(px - ax - tx * clamped, py - ay - ty * clamped);
        if (distance >= best.distance) continue;
        best.distance = distance;
        const bool open = (i == 0 && along < 0) || (i == last && along > len);
        best.s = spine.s[i] + (open ? along : clamped);
        best.side = open || clamped == along ? across : (across < 0 ? -distance : distance);
    }
    return best;
}

double WidthAt(const Piece::Glyph::Stroke& stroke, const Spine& spine, double s) {
    if (stroke.width.size() == 1) return stroke.width[0];
    if (s <= 0) return stroke.width.front();
    for (size_t i = 0; i + 1 < spine.s.size(); ++i)
        if (s <= spine.s[i + 1]) {
            const double u = (s - spine.s[i]) / std::max(spine.s[i + 1] - spine.s[i], 1e-9);
            return stroke.width[i] + (stroke.width[i + 1] - stroke.width[i]) * u;
        }
    return stroke.width.back();
}

double Hash(int seed, int a, int b, int c) {
    uint32_t h = uint32_t(seed) * 0x9E3779B1u ^ uint32_t(a) * 0x85EBCA77u ^ uint32_t(b) * 0xC2B2AE3Du ^ uint32_t(c) * 0x27D4EB2Fu;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return (h & 0xFFFFFF) / double(0xFFFFFF) * 2 - 1;
}

// Smooth noise in [-1, 1] along a stroke's edge, a knot every 4 pixels.
double EdgeNoise(int seed, int stroke, int side, double s) {
    const double k = std::floor(s / 4), u = s / 4 - k, w = u * u * (3 - 2 * u);
    return Hash(seed, stroke, side, int(k)) * (1 - w) + Hash(seed, stroke, side, int(k) + 1) * w;
}

void Sample(const Image& src, double x, double y, double out[4]) {
    const int fx = int(std::floor(x)), fy = int(std::floor(y));
    const double ux = x - fx, uy = y - fy;
    double alpha = 0, color[3] = {0, 0, 0};
    for (int k = 0; k < 4; ++k) {
        const int qx = fx + k % 2, qy = fy + k / 2;
        if (qx < 0 || qy < 0 || qx >= src.w || qy >= src.h) continue;
        const double w = (k % 2 ? ux : 1 - ux) * (k / 2 ? uy : 1 - uy);
        const uint8_t* q = At(src, qx, qy);
        alpha += w * q[3];
        for (int c = 0; c < 3; ++c) color[c] += w * q[3] * q[c];
    }
    for (int c = 0; c < 3; ++c) out[c] = alpha > 0 ? color[c] / alpha : 0;
    out[3] = alpha;
}

Image DrawStrokes(const Piece::Glyph& glyph, int base, const Image& source, const std::array<uint8_t, 3>& fallback,
                  std::pair<int, int>* origin) {
    std::vector<Spine> spines;
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    for (const Piece::Glyph::Stroke& stroke : glyph.strokes) {
        std::vector<std::pair<double, double>> path = stroke.path;
        for (auto& [x, y] : path) x += glyph.slant * (base - y);
        spines.push_back(SpineOf(path));
        double reach = *std::max_element(stroke.width.begin(), stroke.width.end()) / 2 + 3 + glyph.rough / 10.0;
        if (!stroke.along.empty()) reach = std::max(reach, (stroke.half + 3) * reach / stroke.half);
        for (const auto& [x, y] : path) {
            x0 = std::min(x0, x - reach);
            y0 = std::min(y0, y - reach);
            x1 = std::max(x1, x + reach);
            y1 = std::max(y1, y + reach);
        }
    }
    const int ox = int(std::floor(x0)) - 1, oy = int(std::floor(y0)) - 1;
    Image canvas = Blank(std::min(int(std::ceil(x1)) - ox + 2, 2048), std::min(int(std::ceil(y1)) - oy + 2, 2048));
    if (origin) *origin = {-ox, -oy};
    const std::array<uint8_t, 3> color = glyph.color.value_or(fallback);
    for (size_t k = 0; k < glyph.strokes.size(); ++k) {
        const Piece::Glyph::Stroke& stroke = glyph.strokes[k];
        const Spine& spine = spines[k];
        const bool transplant = !stroke.along.empty();
        const Spine from = transplant ? SpineOf(stroke.along) : Spine{};
        const double stretch = transplant ? from.length() / std::max(spine.length(), 1e-9) : 1;
        double reach = *std::max_element(stroke.width.begin(), stroke.width.end()) / 2 + 3 + glyph.rough / 10.0;
        if (transplant) reach = std::max(reach, (stroke.half + 3) * reach / stroke.half);
        int lo_x = canvas.w, lo_y = canvas.h, hi_x = 0, hi_y = 0;
        for (const auto& [sx, sy] : spine.p) {
            lo_x = std::min(lo_x, std::max(0, int(std::floor(sx - reach)) - ox));
            lo_y = std::min(lo_y, std::max(0, int(std::floor(sy - reach)) - oy));
            hi_x = std::max(hi_x, std::min(canvas.w, int(std::ceil(sx + reach)) - ox + 1));
            hi_y = std::max(hi_y, std::min(canvas.h, int(std::ceil(sy + reach)) - oy + 1));
        }
        for (int y = lo_y; y < hi_y; ++y) {
            for (int x = lo_x; x < hi_x; ++x) {
                const double px = x + ox, py = y + oy;
                const Nearest n = NearestOn(spine, px, py);
                const double half = WidthAt(stroke, spine, n.s) / 2;
                double pixel[4] = {double(color[0]), double(color[1]), double(color[2]), 0};
                if (transplant) {
                    const double across = stroke.half / half;
                    if (n.distance > half + 3 / across) continue;
                    const double s = n.s < 0 ? n.s * across
                                   : n.s > spine.length() ? from.length() + (n.s - spine.length()) * across
                                                          : n.s * stretch;
                    double sx, sy, nx, ny;
                    PointAt(from, s, sx, sy, nx, ny);
                    Sample(source, sx + nx * n.side * across, sy + ny * n.side * across, pixel);
                } else {
                    const double edge = half + glyph.rough / 10.0 * EdgeNoise(glyph.seed, int(k), n.side < 0, n.s);
                    pixel[3] = std::clamp(edge + 0.5 - n.distance, 0.0, 1.0) * 255;
                }
                if (pixel[3] < 0.5) continue;
                uint8_t value[4];
                for (int c = 0; c < 4; ++c) value[c] = uint8_t(std::lround(std::clamp(pixel[c], 0.0, 255.0)));
                Put(At(canvas, x, y), value);
            }
        }
    }
    return canvas;
}

std::array<uint8_t, 3> LetteringFill(const Image& source, const Rect& r) {
    const int x0 = std::clamp(r.x, 0, source.w), y0 = std::clamp(r.y, 0, source.h);
    Image crop = Blank(std::clamp(r.x + r.w, x0, source.w) - x0, std::clamp(r.y + r.h, y0, source.h) - y0);
    for (int y = 0; y < crop.h; ++y) std::memcpy(At(crop, 0, y), At(source, x0, y0 + y), size_t(crop.w) * 4);
    const Colors colors = SampleColors(crop);
    return {colors.fill[0], colors.fill[1], colors.fill[2]};
}

// The fill of a glowing lettering, as its coverage in the fill colour.
// The holes of a ground as white ink of the ground's missing alpha.
Image HolesOf(const Image& src) {
    Image out = Blank(src.w, src.h);
    for (size_t i = 0; i < src.rgba.size(); i += 4) {
        std::memset(&out.rgba[i], 255, 3);
        out.rgba[i + 3] = uint8_t(255 - src.rgba[i + 3]);
    }
    return out;
}

Image FillOf(const Image& src, const Label::Glow& glow) {
    Image out = Blank(src.w, src.h);
    const int lf = Luminance(glow.fill.data()), ls = glow.floor >= 0 ? glow.floor * 10 : Luminance(glow.shade.data());
    const int low = glow.floor >= 0 ? std::min(glow.floor, 254) : 64;
    for (size_t i = 0; i < src.rgba.size(); i += 4) {
        const uint8_t* p = &src.rgba[i];
        const int top = std::max({p[0], p[1], p[2]}), saturation = top ? (top - std::min({p[0], p[1], p[2]})) * 255 / top : 0;
        const double share = glow.chroma ? std::clamp(double(saturation - low) / (255 - low), 0.0, 1.0)
                           : lf == ls    ? 1.0
                                         : std::clamp(double(Luminance(p) - ls) / (lf - ls), 0.0, 1.0);
        out.rgba[i + 3] = uint8_t(std::lround(std::min(255.0, src.rgba[i + 3] * share * 255.0 / glow.full)));
        if (out.rgba[i + 3]) std::memcpy(&out.rgba[i], glow.own ? &src.rgba[i] : glow.fill.data(), 3);
    }
    return out;
}

// The set fill of a glowing label (coverage) turned into the lettering: the fill at its own alpha over the shadow made
// from it, the shadow knocked out under the fill.
// A plane (w by h) blurred by a Gaussian of sigma `sx` across and `sy` down.
std::vector<double> Blur(const std::vector<double>& plane, int w, int h, double sx, double sy) {
    const auto kernel = [](double sigma) {
        const int radius = int(std::ceil(sigma * 3));
        std::vector<double> k(size_t(2 * radius + 1));
        double total = 0;
        for (int i = -radius; i <= radius; ++i) total += k[size_t(i + radius)] = std::exp(-i * i / (2 * sigma * sigma));
        for (double& v : k) v /= total;
        return k;
    };
    const std::vector<double> kx = kernel(sx), ky = kernel(sy);
    const int rx = int(kx.size() / 2), ry = int(ky.size() / 2);
    std::vector<double> across(plane.size(), 0), out(plane.size(), 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int k = std::max(-rx, -x); k <= std::min(rx, w - 1 - x); ++k)
                across[size_t(y) * w + x] += kx[size_t(k + rx)] * plane[size_t(y) * w + x + k];
    for (int y = 0; y < h; ++y)
        for (int k = std::max(-ry, -y); k <= std::min(ry, h - 1 - y); ++k)
            for (int x = 0; x < w; ++x) out[size_t(y) * w + x] += ky[size_t(k + ry)] * across[size_t(y + k) * w + x];
    return out;
}

void AddGlow(Image& image, const Label::Glow& glow, const Image& original) {
    const int w = image.w, h = image.h;
    std::vector<double> coverage(size_t(w) * h);
    for (size_t i = 0; i < coverage.size(); ++i) coverage[i] = image.rgba[i * 4 + 3] / 255.0;
    const std::vector<double> blur = Blur(coverage, w, h, glow.sigma_x > 0 ? glow.sigma_x : glow.sigma, glow.sigma);
    // The original's glow colours around each pixel (weight, then the weighted channels).
    std::vector<std::vector<double>> tones;
    if (glow.tones > 0 && original.w == w && original.h == h) {
        tones.assign(4, std::vector<double>(coverage.size(), 0));
        for (size_t i = 0; i < coverage.size(); ++i) {
            const uint8_t* p = &original.rgba[i * 4];
            if (glow.floor >= 0 && Luminance(p) >= glow.floor * 10) continue;
            tones[0][i] = p[3] / 255.0;
            for (int c = 0; c < 3; ++c) tones[size_t(c) + 1][i] = tones[0][i] * p[c];
        }
        for (auto& plane : tones) plane = Blur(plane, w, h, glow.tones, glow.tones);
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int sx = x - glow.dx, sy = y - glow.dy;
            const double shade = sx >= 0 && sy >= 0 && sx < w && sy < h ? std::min<double>(glow.cap, glow.gain * blur[size_t(sy) * w + sx]) : 0;
            uint8_t* p = At(image, x, y);
            const double cover = p[3] / 255.0, fill = cover * glow.full, alpha = fill + (1 - cover) * shade;
            if (alpha < 0.5) {
                std::memset(p, 0, 4);
                continue;
            }
            double tone[3] = {double(glow.shade[0]), double(glow.shade[1]), double(glow.shade[2])};
            if (const size_t i = size_t(y) * w + x; !tones.empty() && tones[0][i] > 1e-3)
                for (int c = 0; c < 3; ++c) tone[c] = tones[size_t(c) + 1][i] / tones[0][i];
            for (int c = 0; c < 3; ++c) p[c] = uint8_t(std::lround(std::clamp((fill * p[c] + (1 - cover) * shade * tone[c]) / alpha, 0.0, 255.0)));
            p[3] = uint8_t(std::lround(std::min(alpha, 255.0)));
        }
    }
}

struct Composed {
    Image canvas;
    int origin_x = 0, origin_y = 0; // canvas pixel of layout (0, 0)
    int first_x = 0;                // layout column of the first piece's corner
};

using SourceOf = std::function<const Image*(const Piece& piece)>;

std::optional<Composed> Compose(const Label& label, const SourceOf& source_of, std::vector<Cut>& cuts, std::string* error) {
    cuts.reserve(label.pieces.size());
    std::vector<Placed> placed;
    Profile profile;
    std::map<const Image*, Image> fills;
    for (const Piece& piece : label.pieces) {
        const Image* source = source_of(piece);
        if (!source) return Fail<Composed>(error, "no " + (piece.donor.empty() ? std::string(1, piece.lang) : piece.donor) + " texture");
        if (label.glow && (!label.glow->own || label.glow->floor >= 0 || label.glow->chroma)) {
            auto it = fills.find(source);
            if (it == fills.end()) it = fills.emplace(source, FillOf(*source, *label.glow)).first;
            source = &it->second;
        } else if (label.knockout) {
            auto it = fills.find(source);
            if (it == fills.end()) it = fills.emplace(source, HolesOf(*source)).first;
            source = &it->second;
        }
        // A drawn glyph is cut from its own canvas, the piece's coordinates moved onto it.
        Image glyph_canvas;
        Piece glyph_piece;
        const Piece* cut_piece = &piece;
        if (piece.glyph) {
            std::pair<int, int> origin;
            glyph_canvas = DrawStrokes(*piece.glyph, piece.base.value_or(0), *source, LetteringFill(*source, label.rect), &origin);
            glyph_piece = piece;
            glyph_piece.box = Rect{0, 0, glyph_canvas.w, glyph_canvas.h};
            glyph_piece.rows.reset();
            glyph_piece.from = -1e9;
            glyph_piece.to = 1e9;
            if (piece.base) glyph_piece.base = *piece.base + origin.second;
            for (Rect& e : glyph_piece.erase) {
                e.x += origin.first;
                e.y += origin.second;
            }
            for (auto& [kx, ky] : glyph_piece.keep) {
                kx += origin.first;
                ky += origin.second;
            }
            for (auto& [cx, cy] : glyph_piece.clip) {
                cx += origin.first;
                cy += origin.second;
            }
            source = &glyph_canvas;
            cut_piece = &glyph_piece;
        }
        Placed p;
        if (piece.on >= 0) {
            const Placed& host = placed[size_t(piece.on)];
            if (!host.cut) return Fail<Composed>(error, "a mark is on a mark");
            const Bounds letter = LetterOf(host, label, piece.at_from, piece.at_to);
            if (letter.empty()) return Fail<Composed>(error, "a mark's letter is empty");
            if (piece.draw.empty()) {
                std::optional<Cut> cut = CutPiece(*source, label, *cut_piece, error);
                if (!cut) return std::nullopt;
                cuts.push_back(std::move(*cut));
                p.cut = &cuts.back();
            } else {
                p.drawn = DrawMark(piece.draw, piece.size, piece.stroke, label.slant,
                                   SampleColors(host.cut->image, label.clear == "fill" ? label.fill : nullptr), label.shadow);
            }
            const Image& image = p.image();
            p.x = (letter.x0 + letter.x1 + 1) / 2 - image.w / 2 + piece.dx;
            p.y = piece.below ? letter.y1 + 1 - piece.gap + piece.dy : letter.y0 - piece.gap - image.h + piece.dy;
            if (!piece.draw.empty() && !piece.below) {
                // A drawn mark's image has room for its brush below the stroke.
                Bounds ink;
                for (int y = 0; y < image.h; ++y)
                    for (int x = 0; x < image.w; ++x)
                        if (At(image, x, y)[3] > label.ink) ink.add(x, y);
                if (!ink.empty()) p.y += image.h - 1 - ink.y1;
            } else if (!piece.draw.empty()) {
                Bounds ink;
                for (int y = 0; y < image.h; ++y)
                    for (int x = 0; x < image.w; ++x)
                        if (At(image, x, y)[3] > label.ink) ink.add(x, y);
                if (!ink.empty()) p.y -= ink.y0;
            }
        } else {
            std::optional<Cut> cut = CutPiece(*source, label, *cut_piece, error);
            if (!cut) return std::nullopt;
            cuts.push_back(std::move(*cut));
            p.cut = &cuts.back();
            const int base_row = int(std::lround((p.cut->base - p.cut->y0) * p.cut->scale));
            if (placed.empty()) {
                p.x = piece.dx;
                p.y = piece.dy - base_row;
            } else if (piece.shift) {
                const Cut& first = cuts.front();
                p.x = placed.front().x + int(std::lround((p.cut->x0 - first.x0) * first.scale)) + piece.shift->first;
                p.y = placed.front().y + int(std::lround((p.cut->y0 - first.y0) * first.scale)) + piece.shift->second;
            } else {
                std::tie(p.x, p.y) = Kern(profile, p.cut->image, base_row, label, piece);
            }
        }
        profile.add(p.image(), p.x, p.y, label.ink);
        placed.push_back(std::move(p));
    }
    Bounds all;
    for (const Placed& p : placed) {
        all.add(p.x, p.y);
        all.add(p.x + p.image().w - 1, p.y + p.image().h - 1);
    }
    Composed out;
    out.canvas = Blank(all.x1 - all.x0 + 1, all.y1 - all.y0 + 1);
    out.origin_x = -all.x0;
    out.origin_y = -all.y0;
    out.first_x = placed.front().x;
    for (const Placed& p : placed) {
        const Image& image = p.image();
        for (int y = 0; y < image.h; ++y)
            for (int x = 0; x < image.w; ++x)
                if (At(image, x, y)[3]) Put(At(out.canvas, p.x + out.origin_x + x, p.y + out.origin_y + y), At(image, x, y));
    }
    return out;
}

// The composed label set in the sprite rectangle: its baseline on the anchor, scaled down to fit inside the margin.
std::optional<Image> Fit(const Label& label, const Composed& composed, const Cut& first, std::string* error) {
    Bounds ink;
    const Image& canvas = composed.canvas;
    for (int y = 0; y < canvas.h; ++y)
        for (int x = 0; x < canvas.w; ++x)
            if (At(canvas, x, y)[3]) ink.add(x, y);
    if (ink.empty()) return Fail<Image>(error, "the label is empty");
    const auto base_at = [&](double cx) { return composed.origin_y - label.rise * (cx - composed.origin_x); };
    double ax = ink.x0, tx = 0, ty = 0;
    if (label.anchor) {
        ax = label.align == "center" ? (ink.x0 + ink.x1 + 1) / 2.0 : label.align == "right" ? ink.x1 + 1 : ink.x0;
        tx = label.anchor->first;
        ty = label.anchor->second;
    } else {
        // The first piece keeps the place it has in its own texture.
        ax = composed.origin_x + composed.first_x;
        tx = first.x0;
        ty = first.base;
    }
    const double ay = base_at(ax);
    const Rect& r = label.rect;
    const Rect& v = label.visible.value_or(r);
    const double room_w = v.w - 2.0 * label.margin, room_h = v.h - 2.0 * label.margin;
    const double scale = std::min({label.max_scale / 1000.0, room_w / (ink.x1 - ink.x0 + 1), room_h / (ink.y1 - ink.y0 + 1)});
    if (scale <= 0.05) return Fail<Image>(error, "the label does not fit its sprite");
    const auto shift = [](double lo, double hi, double min, double max) {
        return lo < min ? min - lo : hi > max ? max - hi : 0.0;
    };
    tx += shift(tx + (ink.x0 - ax) * scale, tx + (ink.x1 + 1 - ax) * scale, v.x + label.margin, v.x + v.w - label.margin);
    ty += shift(ty + (ink.y0 - ay) * scale, ty + (ink.y1 + 1 - ay) * scale, v.y + label.margin, v.y + v.h - label.margin);
    Image out = Blank(r.w, r.h);
    for (int y = 0; y < r.h; ++y) {
        const double y_from = (r.y + y - ty) / scale + ay, y_to = (r.y + y + 1 - ty) / scale + ay;
        if (y_to <= ink.y0 || y_from >= ink.y1 + 1) continue;
        for (int x = 0; x < r.w; ++x) {
            const double x_from = (r.x + x - tx) / scale + ax, x_to = (r.x + x + 1 - tx) / scale + ax;
            if (x_to <= ink.x0 || x_from >= ink.x1 + 1) continue;
            double weight = 0, alpha = 0, color[3] = {0, 0, 0};
            for (int sy = std::max(int(std::floor(y_from)), 0); sy < std::min(int(std::ceil(y_to)), canvas.h); ++sy) {
                const double wy = std::min<double>(sy + 1, y_to) - std::max<double>(sy, y_from);
                for (int sx = std::max(int(std::floor(x_from)), 0); sx < std::min(int(std::ceil(x_to)), canvas.w); ++sx) {
                    const double wgt = wy * (std::min<double>(sx + 1, x_to) - std::max<double>(sx, x_from));
                    const uint8_t* p = At(canvas, sx, sy);
                    weight += wgt;
                    alpha += wgt * p[3];
                    for (int c = 0; c < 3; ++c) color[c] += wgt * p[3] * p[c];
                }
            }
            if (alpha <= 0 || weight <= 0) continue;
            uint8_t* t = At(out, x, y);
            for (int c = 0; c < 3; ++c) t[c] = uint8_t(std::lround(color[c] / alpha));
            t[3] = uint8_t(std::lround(alpha / ((x_to - x_from) * (y_to - y_from))));
        }
    }
    return out;
}

// The letters (connected ink, shadow included) lying wholly inside `r`; ink reaching out of it is another sprite's.
void ClearLetters(Image& target, const Rect& r) {
    const int x0 = std::max(r.x - 1, 0), y0 = std::max(r.y - 1, 0);
    const int x1 = std::min(r.x + r.w + 1, target.w), y1 = std::min(r.y + r.h + 1, target.h);
    std::vector<uint8_t> seen(size_t(x1 - x0) * (y1 - y0), 0);
    std::vector<std::pair<int, int>> stack, members;
    for (int y = r.y; y < r.y + r.h && y < y1; ++y) {
        for (int x = r.x; x < r.x + r.w && x < x1; ++x) {
            if (seen[size_t(y - y0) * (x1 - x0) + (x - x0)] || !At(target, x, y)[3]) continue;
            members.clear();
            stack.assign(1, {x, y});
            seen[size_t(y - y0) * (x1 - x0) + (x - x0)] = 1;
            bool escapes = false;
            while (!stack.empty()) {
                const auto [px, py] = stack.back();
                stack.pop_back();
                members.emplace_back(px, py);
                escapes = escapes || px < r.x || py < r.y || px >= r.x + r.w || py >= r.y + r.h;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = px + dx, ny = py + dy;
                        if (nx < x0 || ny < y0 || nx >= x1 || ny >= y1) continue;
                        uint8_t& s = seen[size_t(ny - y0) * (x1 - x0) + (nx - x0)];
                        if (s || !At(target, nx, ny)[3]) continue;
                        s = 1;
                        stack.emplace_back(nx, ny);
                    }
                }
            }
            if (!escapes)
                for (const auto& [mx, my] : members) std::memset(At(target, mx, my), 0, 4);
        }
    }
}

// `r` filled from the pixels around it: the four edges blended across (a Coons patch), then smoothed.
void Inpaint(Image& target, const Rect& r) {
    const int x0 = std::max(r.x, 1), y0 = std::max(r.y, 1);
    const int x1 = std::min(r.x + r.w, target.w - 1), y1 = std::min(r.y + r.h, target.h - 1);
    if (x1 <= x0 || y1 <= y0) return;
    const int w = x1 - x0, h = y1 - y0;
    const auto edge = [&](int x, int y, int c) { return double(At(target, x, y)[c]); };
    std::vector<double> plane(size_t(w) * h);
    for (int c = 0; c < 4; ++c) {
        for (int y = 0; y < h; ++y) {
            const double v = (y + 1.0) / (h + 1);
            for (int x = 0; x < w; ++x) {
                const double u = (x + 1.0) / (w + 1);
                const double top = edge(x0 + x, y0 - 1, c), bottom = edge(x0 + x, y1, c);
                const double left = edge(x0 - 1, y0 + y, c), right = edge(x1, y0 + y, c);
                const double corners = (1 - u) * (1 - v) * edge(x0 - 1, y0 - 1, c) + u * (1 - v) * edge(x1, y0 - 1, c) +
                                       (1 - u) * v * edge(x0 - 1, y1, c) + u * v * edge(x1, y1, c);
                plane[size_t(y) * w + x] = (1 - v) * top + v * bottom + (1 - u) * left + u * right - corners;
            }
        }
        for (int pass = 0; pass < std::min(2 * std::max(w, h), 400); ++pass)
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const auto at = [&](int px, int py) {
                        return px < 0 ? edge(x0 - 1, y0 + py, c) : px >= w ? edge(x1, y0 + py, c)
                             : py < 0 ? edge(x0 + px, y0 - 1, c) : py >= h ? edge(x0 + px, y1, c) : plane[size_t(py) * w + px];
                    };
                    plane[size_t(y) * w + x] = (at(x - 1, y) + at(x + 1, y) + at(x, y - 1) + at(x, y + 1)) / 4;
                }
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) At(target, x0 + x, y0 + y)[c] = uint8_t(std::clamp(std::lround(plane[size_t(y) * w + x]), 0l, 255l));
    }
}

// The dark translucent pixels of `r` (and those next to them) refilled from the other translucent pixels, the opaque ones
// neither used nor changed: the average of the neighbours, repeated until it settles.
void Heal(Image& target, const Rect& r, int luminance, int alpha) {
    const int x0 = std::max(r.x, 0), y0 = std::max(r.y, 0), x1 = std::min(r.x + r.w, target.w), y1 = std::min(r.y + r.h, target.h);
    if (x1 <= x0 || y1 <= y0) return;
    const int w = x1 - x0 + 2, h = y1 - y0 + 2; // with a one-pixel border read from the texture
    enum : uint8_t { kKnown, kUnknown, kBlocked };
    std::vector<uint8_t> state(size_t(w) * h, kBlocked);
    std::vector<double> plane(size_t(w) * h * 4, 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const int tx = x0 - 1 + x, ty = y0 - 1 + y;
            if (tx < 0 || ty < 0 || tx >= target.w || ty >= target.h) continue;
            const uint8_t* p = At(target, tx, ty);
            if (p[3] >= alpha) continue;
            const bool inside = x > 0 && y > 0 && x < w - 1 && y < h - 1;
            const int top = std::max({p[0], p[1], p[2]}), saturation = top ? (top - std::min({p[0], p[1], p[2]})) * 255 / top : 0;
            const bool lettering = luminance < 0 ? saturation > -luminance : Luminance(p) < luminance * 10;
            state[size_t(y) * w + x] = inside && lettering ? kUnknown : kKnown;
            for (int c = 0; c < 4; ++c) plane[(size_t(y) * w + x) * 4 + c] = p[c];
        }
    std::vector<uint8_t> grown = state;
    for (int y = 1; y < h - 1; ++y)
        for (int x = 1; x < w - 1; ++x)
            if (state[size_t(y) * w + x] == kKnown)
                for (int k = 0; k < 4; ++k) {
                    const int nx = x + (k == 0) - (k == 1), ny = y + (k == 2) - (k == 3);
                    if (state[size_t(ny) * w + nx] == kUnknown) grown[size_t(y) * w + x] = kUnknown;
                }
    state = std::move(grown);
    std::vector<uint8_t> set(state.size(), 0);
    for (size_t i = 0; i < state.size(); ++i) set[i] = state[i] == kKnown;
    for (int pass = 0; pass < 2 * (w + h) + 200; ++pass) {
        bool all = true;
        for (int y = 1; y < h - 1; ++y)
            for (int x = 1; x < w - 1; ++x) {
                const size_t i = size_t(y) * w + x;
                if (state[i] != kUnknown) continue;
                double sum[4] = {0, 0, 0, 0};
                int n = 0;
                for (int k = 0; k < 4; ++k) {
                    const size_t j = size_t(y + (k == 2) - (k == 3)) * w + (x + (k == 0) - (k == 1));
                    if (!set[j]) continue;
                    for (int c = 0; c < 4; ++c) sum[c] += plane[j * 4 + c];
                    ++n;
                }
                if (!n) {
                    all = false;
                    continue;
                }
                for (int c = 0; c < 4; ++c) plane[i * 4 + c] = sum[c] / n;
                set[i] = 1;
            }
        if (all && pass > w + h) break;
    }
    for (int y = 1; y < h - 1; ++y)
        for (int x = 1; x < w - 1; ++x) {
            const size_t i = size_t(y) * w + x;
            if (state[i] != kUnknown || !set[i]) continue;
            uint8_t* t = At(target, x0 - 1 + x, y0 - 1 + y);
            for (int c = 0; c < 4; ++c) t[c] = uint8_t(std::clamp(std::lround(plane[i * 4 + c]), 0l, 255l));
        }
}

void Clear(Image& target, const Label& label, const std::vector<const Image*>& variants) {
    const std::vector<Rect> rects = label.clear_rects.empty() ? std::vector<Rect>{label.rect} : label.clear_rects;
    if (label.clear == "heal") {
        for (const Rect& r : rects) Heal(target, r, label.heal->first, label.heal->second);
        return;
    }
    if (label.clear == "letters") {
        for (const Rect& r : rects) ClearLetters(target, r);
        return;
    }
    if (label.clear == "inpaint") {
        for (const Rect& r : rects) Inpaint(target, r);
        return;
    }
    for (const Rect& r : rects) {
        for (int y = std::max(r.y, 0); y < std::min(r.y + r.h, target.h); ++y) {
            for (int x = std::max(r.x, 0); x < std::min(r.x + r.w, target.w); ++x) {
                uint8_t* t = At(target, x, y);
                if (label.clear == "shade" && label.glow) { // the opaque ground the lettering is set on
                    std::memcpy(t, label.glow->ground.value_or(label.glow->shade).data(), 3);
                    t[3] = 255;
                    continue;
                }
                if (label.clear == "fill") {
                    std::memcpy(t, label.fill, 4);
                    continue;
                }
                if (label.clear == "union") { // each pixel from the variant most opaque there: holes they all share stay
                    for (const Image* v : variants)
                        if (At(*v, x, y)[3] >= t[3]) std::memcpy(t, At(*v, x, y), 4);
                    continue;
                }
                if (label.clear == "darkest") { // light lettering on an opaque ground they place differently
                    for (const Image* v : variants)
                        if (Luminance(At(*v, x, y)) < Luminance(t)) std::memcpy(t, At(*v, x, y), 4);
                    continue;
                }
                if (label.clear == "rect" || variants.size() < 3) {
                    std::memset(t, 0, 4);
                    continue;
                }
                for (int c = 0; c < 4; ++c) {
                    uint8_t values[8];
                    size_t n = 0;
                    for (const Image* v : variants) values[n++] = At(*v, x, y)[c];
                    std::nth_element(values, values + n / 2, values + n);
                    t[c] = values[n / 2];
                }
            }
        }
    }
}

// The set holes of a knockout label cut out of the ground.
void Punch(Image& target, const Image& label, const Rect& r) {
    for (int y = 0; y < r.h; ++y)
        for (int x = 0; x < r.w; ++x)
            if (const uint8_t a = At(label, x, y)[3]) {
                uint8_t* t = At(target, r.x + x, r.y + y);
                t[3] = uint8_t((t[3] * (255 - a) + 127) / 255);
            }
}

void Over(Image& target, const Image& label, const Rect& r) {
    for (int y = 0; y < r.h; ++y) {
        for (int x = 0; x < r.w; ++x) {
            const uint8_t* s = At(label, x, y);
            if (!s[3]) continue;
            uint8_t* t = At(target, r.x + x, r.y + y);
            const double sa = s[3] / 255.0, ta = t[3] / 255.0, oa = sa + ta * (1 - sa);
            for (int c = 0; c < 3; ++c) t[c] = uint8_t(std::lround((s[c] * sa + t[c] * ta * (1 - sa)) / oa));
            t[3] = uint8_t(std::lround(oa * 255));
        }
    }
}

// A level halved from the one above it, inside `regions` only.
void HalveInto(const Image& above, Image& level, const std::vector<Rect>& regions) {
    for (const Rect& r : regions) {
        for (int y = std::max(r.y, 0); y < std::min(r.y + r.h, level.h); ++y) {
            for (int x = std::max(r.x, 0); x < std::min(r.x + r.w, level.w); ++x) {
                double alpha = 0, color[3] = {0, 0, 0};
                int n = 0;
                for (int k = 0; k < 4; ++k) {
                    const int sx = std::min(x * 2 + k % 2, above.w - 1), sy = std::min(y * 2 + k / 2, above.h - 1);
                    const uint8_t* p = At(above, sx, sy);
                    alpha += p[3];
                    for (int c = 0; c < 3; ++c) color[c] += double(p[c]) * p[3];
                    ++n;
                }
                uint8_t* t = At(level, x, y);
                for (int c = 0; c < 3; ++c) t[c] = alpha > 0 ? uint8_t(std::lround(color[c] / alpha)) : 0;
                t[3] = uint8_t(std::lround(alpha / n));
            }
        }
    }
}

std::vector<Rect> Shrink(const std::vector<Rect>& regions, uint32_t level) {
    std::vector<Rect> out;
    for (const Rect& r : regions) {
        const int x0 = r.x >> level, y0 = r.y >> level;
        const int x1 = (r.x + r.w + (1 << level) - 1) >> level, y1 = (r.y + r.h + (1 << level) - 1) >> level;
        out.push_back({x0, y0, x1 - x0, y1 - y0});
    }
    return out;
}

struct Variant {
    char lang;
    Bytes payload;
};

std::optional<Bytes> ReadEntry(const prompts::CpkArchive& cpk, const Source& source, std::string* error) {
    const prompts::CpkEntry* found = cpk.Find(source.entry);
    if (!found) return Fail<Bytes>(error, "no " + source.entry);
    std::optional<Bytes> data = cpk.Read(*found, kMaxEntry, error);
    if (!data) return std::nullopt;
    if (data->size() != source.size || prompts::Crc32(*data) != source.crc)
        return Fail<Bytes>(error, source.entry + " is not the supported game's");
    return data;
}

struct TextureWork {
    uint32_t id = 0;
    TextureInfo info;
    Image original, edited;
    std::vector<Rect> regions;
};

std::optional<Bytes> PaintRecipe(const Recipe& recipe, const prompts::CpkArchive& cpk, const Bytes& current,
                                 std::string* error) {
    std::vector<Variant> variants;
    std::optional<Bytes> english_original;
    for (const Source& source : recipe.sources) {
        std::optional<Bytes> data = ReadEntry(cpk, source, error);
        if (!data) return std::nullopt;
        std::optional<Bytes> payload = Payload(*data, source.member.empty() ? recipe.member : source.member, error);
        if (!payload) return std::nullopt;
        if (source.lang == 'E') english_original = *payload;
        variants.push_back({source.lang, std::move(*payload)});
    }
    if (!english_original) return Fail<Bytes>(error, "no English source");
    std::optional<Bytes> payload = Payload(current, recipe.member, error);
    if (!payload) return std::nullopt;

    std::vector<TextureWork> works;
    std::map<std::pair<char, uint32_t>, Image> decoded;
    const auto variant_texture = [&](char lang, uint32_t id) -> const Image* {
        const auto key = std::make_pair(lang, id);
        if (const auto it = decoded.find(key); it != decoded.end()) return &it->second;
        for (const Variant& v : variants) {
            if (v.lang != lang) continue;
            const std::optional<TextureInfo> info = FindTexture(v.payload, id, nullptr);
            if (!info) return nullptr;
            return &decoded.emplace(key, DecodeLevel(v.payload, *info, 0)).first->second;
        }
        return nullptr;
    };
    std::map<std::string, Image> donors;
    for (const Donor& donor : recipe.donors) {
        std::optional<Bytes> data = ReadEntry(cpk, {'E', donor.entry, donor.member, donor.size, donor.crc}, error);
        if (!data) return std::nullopt;
        std::optional<Bytes> donated = Payload(*data, donor.member, error);
        if (!donated) return std::nullopt;
        const std::optional<TextureInfo> info = FindTexture(*donated, donor.texture, error);
        if (!info) return Fail<Bytes>(error, "donor " + donor.name + ": " + *error);
        donors.emplace(donor.name, DecodeLevel(*donated, *info, 0));
    }
    for (const Label& recipe_label : recipe.labels) {
        if (recipe_label.sprite > 0) {
            const Rect& want = recipe_label.rect;
            const std::optional<Rect> rect = SpriteRect(*english_original, recipe_label.sprite);
            if (!rect || rect->x != want.x || rect->y != want.y || rect->w != want.w || rect->h != want.h)
                return Fail<Bytes>(error, recipe_label.text + ": sprite " + std::to_string(recipe_label.sprite) + " is not where the recipe has it");
        }
        Label label = recipe_label;
        if (label.offset) {
            if (!OffsetSprite(*payload, label.sprite, label.rect, *label.offset))
                return Fail<Bytes>(error, label.text + ": the sprite cannot be offset");
            for (const int twin : label.twins)
                if (!OffsetSprite(*payload, twin, label.rect, *label.offset))
                    return Fail<Bytes>(error, label.text + ": sprite " + std::to_string(twin) + " is not its twin");
        }
        if (label.place) {
            if (!MoveSprite(*payload, label.sprite, *label.place)) return Fail<Bytes>(error, label.text + ": the sprite cannot move");
            label.rect = *label.place;
        }
        auto work = std::find_if(works.begin(), works.end(), [&](const TextureWork& w) { return w.id == label.texture; });
        if (work == works.end()) {
            std::optional<TextureInfo> info = FindTexture(*payload, label.texture, error);
            if (!info) return std::nullopt;
            TextureWork w;
            w.id = label.texture;
            w.info = *info;
            w.original = DecodeLevel(*payload, *info, 0);
            w.edited = w.original;
            work = works.insert(works.end(), std::move(w));
        }
        const Rect& r = label.rect;
        if (r.x < 0 || r.y < 0 || r.x + r.w > work->edited.w || r.y + r.h > work->edited.h)
            return Fail<Bytes>(error, label.text + ": the rectangle is outside the texture");
        // A knockout over a union ground: a variant's holes are where the ground is and it is not (not its outside).
        std::vector<uint8_t> ground;
        std::map<const Image*, Image> grounded;
        if (label.knockout && label.clear == "union") {
            ground.assign(size_t(work->edited.w) * work->edited.h, 0);
            for (const char lang : kLanguages)
                if (const Image* v = variant_texture(lang, label.texture); v && v->w == work->edited.w && v->h == work->edited.h)
                    for (size_t i = 0; i < ground.size(); ++i) ground[i] = std::max(ground[i], v->rgba[i * 4 + 3]);
        }
        const auto paint_patches = [&] {
            for (const Patch& p : label.patches) {
                const Image* s = nullptr;
                if (p.donor.empty()) s = variant_texture(p.lang, label.texture);
                else if (const auto it = donors.find(p.donor); it != donors.end()) s = &it->second;
                PaintPatch(work->edited, p, s, r);
            }
        };
        if (label.pieces.empty()) { // patches alone
            if (label.clear != "none") return Fail<Bytes>(error, label.text + ": patches alone clear nothing");
            paint_patches();
            work->regions.push_back(r);
            for (const Rect& c : label.clear_rects) work->regions.push_back(c);
            continue;
        }
        std::vector<Cut> cuts;
        const std::optional<Composed> composed =
            Compose(label, [&](const Piece& piece) -> const Image* {
                const Image* s = nullptr;
                if (piece.donor.empty()) {
                    s = variant_texture(piece.lang, label.texture);
                } else if (const auto it = donors.find(piece.donor); it != donors.end()) {
                    s = &it->second;
                }
                if (!s || ground.empty() || s->w != work->edited.w || s->h != work->edited.h) return s;
                auto it = grounded.find(s);
                if (it == grounded.end()) {
                    Image g = *s; // Compose takes the holes as 255 - alpha
                    for (size_t i = 0; i < ground.size(); ++i)
                        g.rgba[i * 4 + 3] = uint8_t(255 - std::max(0, ground[i] - s->rgba[i * 4 + 3]));
                    it = grounded.emplace(s, std::move(g)).first;
                }
                return &it->second;
            }, cuts, error);
        if (!composed) return Fail<Bytes>(error, label.text + ": " + *error);
        std::optional<Image> fitted = Fit(label, *composed, cuts.front(), error);
        if (!fitted) return Fail<Bytes>(error, label.text + ": " + *error);
        if (label.glow) {
            Image english; // the English sprite, for the glow's tones
            if (label.glow->tones > 0) {
                const Rect& e = recipe_label.rect;
                english = Blank(e.w, e.h);
                for (int y = 0; y < e.h; ++y) std::memcpy(At(english, 0, y), At(work->original, e.x, e.y + y), size_t(e.w) * 4);
            }
            AddGlow(*fitted, *label.glow, english);
        }
        std::vector<const Image*> sources;
        for (const char lang : kLanguages)
            if (const Image* v = variant_texture(lang, label.texture); v && v->w == work->edited.w && v->h == work->edited.h)
                sources.push_back(v);
        const Image before = label.heal ? work->edited : Image{};
        if (label.clear != "none") Clear(work->edited, label, sources);
        for (const Rect& f : label.fill_rects)
            for (int y = std::max(f.y, r.y); y < std::min(f.y + f.h, r.y + r.h); ++y)
                for (int x = std::max(f.x, r.x); x < std::min(f.x + f.w, r.x + r.w); ++x) std::memcpy(At(work->edited, x, y), label.fill, 4);
        paint_patches();
        if (label.knockout) Punch(work->edited, *fitted, r);
        else Over(work->edited, *fitted, r);
        if (label.heal) // the paint over the lettering stays over it
            for (int y = r.y; y < r.y + r.h; ++y)
                for (int x = r.x; x < r.x + r.w; ++x)
                    if (At(before, x, y)[3] >= label.heal->second) std::memcpy(At(work->edited, x, y), At(before, x, y), 4);
        work->regions.push_back(r);
        for (const Rect& c : label.clear_rects) work->regions.push_back(c);
    }

    for (TextureWork& work : works) {
        const Dds dds = DdsOf(*payload, work.info);
        EncodeChanged(*payload, dds, LevelOffset(dds.format, work.info, 0), work.original, work.edited, work.regions);
        Image above = std::move(work.edited);
        for (uint32_t level = 1; level < work.info.levels; ++level) {
            const std::vector<Rect> regions = Shrink(work.regions, level);
            const Image before = DecodeLevel(*payload, work.info, level);
            Image after = before;
            HalveInto(above, after, regions);
            EncodeChanged(*payload, dds, LevelOffset(dds.format, work.info, level), before, after, regions);
            above = std::move(after);
        }
    }
    if (recipe.member.empty()) return payload;
    const std::optional<std::vector<prompts::Member>> members = MembersOf(current, error);
    if (!members) return std::nullopt;
    const prompts::Member* member = prompts::FindMember(*members, recipe.member);
    if (!member) return Fail<Bytes>(error, "no " + recipe.member);
    if (!IsApk(current)) { // a PAC member, rewritten in place
        if (payload->size() != member->size) return Fail<Bytes>(error, recipe.member + " changed size");
        Bytes out = current;
        std::copy(payload->begin(), payload->end(), out.begin() + std::ptrdiff_t(member->offset));
        return out;
    }
    const bool compressed = prompts::IsZzz1(std::span<const uint8_t>(current).subspan(member->offset, member->size));
    return prompts::ApkReplace(current, recipe.member, compressed ? prompts::Zzz1Compress(*payload) : *payload, error);
}

} // namespace

std::span<const EmbeddedFile> EmbeddedPtBrArtwork() {
    size_t count = 0;
    while (kPtBrArtworkFiles[count].name != nullptr) ++count;
    return {kPtBrArtworkFiles, count};
}

Plan ParsePlan(std::span<const EmbeddedFile> files) {
    Plan plan;
    for (const EmbeddedFile& file : files) {
        std::string why;
        std::optional<Recipe> recipe = ParseRecipe(file, &why);
        if (recipe) plan.recipes.push_back(std::move(*recipe));
        else plan.errors.push_back(std::string(file.name) + ": " + why);
    }
    return plan;
}

const Plan& PtBrPlan() {
    static const Plan plan = [] {
        Plan parsed = ParsePlan(EmbeddedPtBrArtwork());
        for (const std::string& e : parsed.errors) std::printf("Localization: pt-BR artwork recipe %s\n", e.c_str());
        return parsed;
    }();
    return plan;
}

bool ApplyPtBr(const prompts::CpkArchive& cpk, std::string_view archive, std::string_view entry, Bytes& data) {
    std::vector<std::string> log;
    const bool changed = Apply(PtBrPlan(), cpk, archive, entry, data, &log);
    for (const std::string& line : log) std::printf("%s\n", line.c_str());
    return changed;
}

std::map<std::string, std::set<std::string>> Targets(const Plan& plan) {
    std::map<std::string, std::set<std::string>> targets;
    for (const Recipe& r : plan.recipes) targets[r.archive].insert(r.entry);
    return targets;
}

bool Apply(const Plan& plan, const prompts::CpkArchive& cpk, std::string_view archive, std::string_view entry, Bytes& data,
           std::vector<std::string>* log) {
    bool changed = false;
    for (const Recipe& recipe : plan.recipes) {
        if (!IEquals(recipe.archive, archive) || !IEquals(recipe.entry, entry)) continue;
        std::string why;
        const std::string name = recipe.archive + "/" + recipe.entry + (recipe.member.empty() ? "" : "|" + recipe.member);
        std::optional<Bytes> painted = PaintRecipe(recipe, cpk, data, &why);
        if (!painted) {
            if (log) log->push_back("Localization: pt-BR artwork " + name + " skipped (" + why + ")");
            continue;
        }
        data = std::move(*painted);
        changed = true;
        if (log) {
            std::string line = "Localization: pt-BR artwork " + name + ": " + std::to_string(recipe.labels.size()) + " labels (";
            for (size_t i = 0; i < recipe.labels.size(); ++i) line += (i ? ", " : "") + recipe.labels[i].text;
            log->push_back(line + ")");
        }
    }
    return changed;
}

std::optional<Bytes> Payload(std::span<const uint8_t> entry, const std::string& member, std::string* error) {
    if (member.empty()) return Bytes(entry.begin(), entry.end());
    const std::optional<std::vector<prompts::Member>> members = MembersOf(entry, error);
    if (!members) return std::nullopt;
    const prompts::Member* found = prompts::FindMember(*members, member);
    if (!found) return Fail<Bytes>(error, "no " + member + " in the archive");
    const std::span<const uint8_t> stored = entry.subspan(found->offset, found->size);
    if (prompts::IsZzz1(stored)) return prompts::Zzz1Decompress(stored, kMaxEntry, error);
    return Bytes(stored.begin(), stored.end());
}

std::optional<TextureInfo> FindTexture(std::span<const uint8_t> payload, uint32_t id, std::string* error) {
    size_t at = 0, size = payload.size();
    if (payload.size() >= 4 && std::memcmp(payload.data(), "SPR0", 4) == 0) {
        const std::optional<std::pair<size_t, size_t>> found = prompts::SpdTexture(payload, id, error);
        if (!found) return std::nullopt;
        std::tie(at, size) = *found;
    } else if (payload.size() >= 4 && std::memcmp(payload.data(), "GFS0", 4) == 0) {
        const std::optional<std::pair<size_t, size_t>> found = GmdTexture(payload, id, error);
        if (!found) return std::nullopt;
        std::tie(at, size) = *found;
    }
    const std::span<const uint8_t> dds = payload.subspan(at, size);
    const std::optional<prompts::DdsInfo> info = prompts::ReadDds(dds, error);
    if (!info) return std::nullopt;
    TextureInfo t;
    t.width = info->width;
    t.height = info->height;
    t.levels = std::max<uint32_t>(info->mips, 1);
    t.dds_offset = at;
    t.dds_size = size;
    t.data_offset = at + 128;
    const uint32_t flags = Le32(dds, 80), bits = Le32(dds, 88);
    Format format = Format::kBc3;
    if (std::memcmp(info->fourcc, "DXT3", 4) == 0) {
        t.format = "DXT3";
        format = Format::kBc2;
    } else if (std::memcmp(info->fourcc, "DXT5", 4) == 0) {
        t.format = "DXT5";
    } else if (std::memcmp(info->fourcc, "DXT1", 4) == 0) {
        t.format = "DXT1";
        format = Format::kBc1;
    } else if (!(flags & 0x4) && (flags & 0x40) && bits == 32) {
        t.format = "RGBA8";
        format = Format::kRaw32;
    } else {
        return Fail<TextureInfo>(error, "unsupported texture format");
    }
    if (t.levels > 16 || LevelOffset(format, t, t.levels) > at + size)
        return Fail<TextureInfo>(error, "the texture's levels are out of range");
    return t;
}

Image DecodeLevel(std::span<const uint8_t> payload, const TextureInfo& texture, uint32_t level) {
    const Dds dds = DdsOf(payload, texture);
    return DecodeSurface(payload, dds, LevelOffset(dds.format, texture, level), LevelDim(texture.width, level),
                         LevelDim(texture.height, level));
}

Image DrawGlyph(const Piece::Glyph& glyph, int base, const Image& source, const std::array<uint8_t, 3>& fallback,
                std::pair<int, int>* origin) {
    return DrawStrokes(glyph, base, source, fallback, origin);
}

void PaintPatch(Image& target, const Patch& patch, const Image* source, const Rect& clip) {
    if (patch.points.size() < 3 || (!patch.fill && !source)) return;
    double lo_x = 1e9, lo_y = 1e9, hi_x = -1e9, hi_y = -1e9;
    for (const auto& [px, py] : patch.points) {
        lo_x = std::min(lo_x, px);
        lo_y = std::min(lo_y, py);
        hi_x = std::max(hi_x, px);
        hi_y = std::max(hi_y, py);
    }
    const double reach = patch.grow + patch.feather + 1, scale = patch.scale / 1000.0;
    const int x0 = std::max({int(std::floor(lo_x - reach)), clip.x, 0}), y0 = std::max({int(std::floor(lo_y - reach)), clip.y, 0});
    const int x1 = std::min({int(std::ceil(hi_x + reach)), clip.x + clip.w, target.w});
    const int y1 = std::min({int(std::ceil(hi_y + reach)), clip.y + clip.h, target.h});
    const size_t n = patch.points.size();
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const double px = x + 0.5, py = y + 0.5;
            double d = 1e18;
            bool inside = false;
            for (size_t i = 0, j = n - 1; i < n; j = i++) {
                const auto [ax, ay] = patch.points[j];
                const auto [bx, by] = patch.points[i];
                const double ex = bx - ax, ey = by - ay, len = ex * ex + ey * ey;
                const double t = len > 0 ? std::clamp(((px - ax) * ex + (py - ay) * ey) / len, 0.0, 1.0) : 0.0;
                d = std::min(d, std::hypot(px - ax - t * ex, py - ay - t * ey));
                if ((ay > py) != (by > py) && px < ax + (py - ay) * ex / ey) inside = !inside;
            }
            const double w = std::clamp((patch.grow + patch.feather - (inside ? -d : d)) / (2 * patch.feather), 0.0, 1.0);
            if (w <= 0) continue;
            double s[4];
            if (patch.fill) {
                for (int c = 0; c < 4; ++c) s[c] = (*patch.fill)[size_t(c)];
            } else {
                double qx = patch.center.first + (px - patch.center.first - patch.shift.first) / scale;
                double qy = patch.center.second + (py - patch.center.second - patch.shift.second) / scale;
                if (patch.flip_x) qx = 2 * patch.center.first - qx;
                if (patch.flip_y) qy = 2 * patch.center.second - qy;
                Sample(*source, qx - 0.5, qy - 0.5, s);
                if (patch.tone)
                    for (int c = 0; c < 3; ++c) s[c] = std::clamp(s[c] * (*patch.tone)[size_t(c)] / 1000.0 + (*patch.tone)[size_t(c) + 3], 0.0, 255.0);
            }
            uint8_t* t = At(target, x, y);
            if ((patch.blend == "max" && s[3] < t[3]) || (patch.blend == "min" && s[3] > t[3]))
                for (int c = 0; c < 4; ++c) s[c] = t[c];
            const double a = t[3] * (1 - w) + s[3] * w;
            if (a > 0)
                for (int c = 0; c < 3; ++c) t[c] = uint8_t(std::clamp(std::lround((t[c] * t[3] * (1 - w) + s[c] * s[3] * w) / a), 0l, 255l));
            t[3] = uint8_t(std::clamp(std::lround(a), 0l, 255l));
        }
    }
}

std::optional<Rect> SpriteRect(std::span<const uint8_t> payload, int id) {
    const std::optional<std::pair<size_t, size_t>> table = SpriteTable(payload);
    if (!table) return std::nullopt;
    for (size_t i = 0; i < table->second; ++i) {
        const size_t e = table->first + i * 0xA0;
        if (int(Le32(payload, e)) != id) continue;
        return Rect{int(Le32(payload, e + 0x20)), int(Le32(payload, e + 0x24)), int(Le32(payload, e + 0x28)),
                    int(Le32(payload, e + 0x2C))};
    }
    return std::nullopt;
}

} // namespace cfb::artwork
