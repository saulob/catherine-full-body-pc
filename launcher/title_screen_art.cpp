#include "title_screen_art.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string_view>

#include "prompt_archive.h"
#include "prompt_texture.h"

namespace cfb::title_screen {
namespace {

constexpr Entry kEntries[] = {
    {"field/obj/m091_008.GMD", 0, 186432, 0x36b150f8},
    {"field/obj/S_m091_008.GMD", 'S', 186432, 0x6a06b0be},
    {"field/obj/F_m091_008.GMD", 'F', 186432, 0x7c30063b},
    {"field/obj/I_m091_008.GMD", 'I', 186432, 0x975dda67},
};

// Alpha above which a pixel belongs to a letter.
constexpr uint8_t kInk = 8;
// Components that start this low are the copyright line; the handwriting starts above it.
constexpr int kCopyrightTop = 88;

template <typename T>
std::optional<T> Fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return std::nullopt;
}

size_t LevelBytes(uint32_t width, uint32_t height) { return size_t(std::max(width / 4, 1u)) * std::max(height / 4, 1u) * 16; }

uint32_t Be32(std::span<const uint8_t> d, size_t at) {
    return uint32_t(d[at]) << 24 | uint32_t(d[at + 1]) << 16 | uint32_t(d[at + 2]) << 8 | d[at + 3];
}

struct Surfaces {
    size_t offset = 0; // of the first level
    uint32_t levels = 1;
};

// Where the BC3 surface of pressanybutton.dds starts, and how many mip levels follow it: GFS0, then the texture table
// chunk (type 0x000100FC) of a count and, for each texture, its name, two flag bytes, its size, the DDS and four bytes.
std::optional<Surfaces> Surface(std::span<const uint8_t> gmd, std::string* error) {
    constexpr size_t kChunk = 0x10, kBody = 0x20;
    if (gmd.size() < kBody + 4 || std::memcmp(gmd.data(), "GFS0", 4) != 0 || Be32(gmd, kChunk + 4) != 0x000100fc)
        return Fail<Surfaces>(error, "not the title scene object model");
    const size_t end = kChunk + std::min<size_t>(Be32(gmd, kChunk + 8), gmd.size() - kChunk);
    size_t at = kBody;
    const uint32_t count = Be32(gmd, at);
    at += 4;
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        if (end - at < 2) break;
        const size_t name_size = size_t(gmd[at]) << 8 | gmd[at + 1];
        at += 2;
        if (name_size > end - at || end - at - name_size < 6) break;
        const std::string_view name(reinterpret_cast<const char*>(gmd.data() + at), name_size);
        at += name_size + 2;
        const size_t size = Be32(gmd, at);
        at += 4;
        if (size > end - at) break;
        if (name == "pressanybutton.dds") {
            const std::optional<prompts::DdsInfo> info = prompts::ReadDds(gmd.subspan(at, size), error);
            if (!info) return std::nullopt;
            const uint32_t levels = std::max<uint32_t>(info->mips, 1);
            size_t bytes = 0;
            for (uint32_t k = 0; k < levels; ++k) bytes += LevelBytes(kWidth >> k, kHeight >> k);
            if (info->width != kWidth || info->height != kHeight || std::memcmp(info->fourcc, "DXT5", 4) != 0 ||
                levels > 6 || (kHeight >> (levels - 1)) < 4 || size != info->data_offset + bytes)
                return Fail<Surfaces>(error, "pressanybutton.dds is not the 1024 x 128 DXT5 texture and its mip levels");
            return Surfaces{at + info->data_offset, levels};
        }
        at += size + 4;
    }
    return Fail<Surfaces>(error, "no pressanybutton.dds in the model");
}

struct Pixel {
    int x, y;
};

const uint8_t* At(const Texture& t, int x, int y) { return &t[(size_t(y) * kWidth + x) * 4]; }

// The connected letter (eight neighbours) holding the seed.
std::vector<Pixel> Component(const Texture& t, Pixel seed) {
    std::vector<Pixel> found;
    if (At(t, seed.x, seed.y)[3] <= kInk) return found;
    std::vector<uint8_t> seen(size_t(kWidth) * kHeight);
    std::vector<Pixel> stack{seed};
    seen[size_t(seed.y) * kWidth + seed.x] = 1;
    while (!stack.empty()) {
        const Pixel p = stack.back();
        stack.pop_back();
        found.push_back(p);
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int x = p.x + dx, y = p.y + dy;
                if (x < 0 || y < 0 || x >= int(kWidth) || y >= int(kHeight) || seen[size_t(y) * kWidth + x] ||
                    At(t, x, y)[3] <= kInk)
                    continue;
                seen[size_t(y) * kWidth + x] = 1;
                stack.push_back({x, y});
            }
        }
    }
    return found;
}

// Every component whose top row is the copyright line's.
std::vector<uint8_t> CopyrightMask(const Texture& t) {
    std::vector<uint8_t> mask(size_t(kWidth) * kHeight), seen(mask.size());
    for (int y = 0; y < int(kHeight); ++y) {
        for (int x = 0; x < int(kWidth); ++x) {
            if (seen[size_t(y) * kWidth + x] || At(t, x, y)[3] <= kInk) continue;
            const std::vector<Pixel> c = Component(t, {x, y});
            int top = int(kHeight);
            for (const Pixel& p : c) {
                seen[size_t(p.y) * kWidth + p.x] = 1;
                top = std::min(top, p.y);
            }
            if (top >= kCopyrightTop)
                for (const Pixel& p : c) mask[size_t(p.y) * kWidth + p.x] = 1;
        }
    }
    return mask;
}

// A handwritten unit: the letters holding the seeds, less the pixels of a slanted band (x + slope * (y - base) in
// [from, to)), the part of it left or right of `split` on the same slant, and the room it keeps from the ink before it.
struct Unit {
    char language;
    std::vector<Pixel> seeds;
    int gap;
    bool tilde = false;
    double erase_from = 0, erase_to = 0, split = 0;
    int keep = 0; // -1 left of split, 1 right of it
};

constexpr double kStrokeSlope = 0.47, kStrokeBase = 86;

double Slanted(const Pixel& p) { return p.x + kStrokeSlope * (p.y - kStrokeBase); }

// P r e s s (English) · i (Italian) · o (English "Button") · ne (French "une") · q u a (Italian "qualsiasi") ·
// lq, u and er (Spanish "cualquier", its i taken out) · bot (Spanish "botón") · a (Italian) with a tilde · o (Spanish).
const std::vector<Unit>& Units() {
    static const std::vector<Unit> units = {
        {0, {{112, 1}, {136, 35}, {162, 37}, {224, 38}, {307, 26}}, 0},
        {'I', {{251, 47}, {274, 20}}, 4},
        {0, {{659, 47}}, 4},
        {'F', {{538, 41}}, 4},
        {'I', {{319, 39}, {376, 44}, {403, 37}}, 20},
        {'S', {{351, 22}}, 2},
        {'S', {{518, 29}}, 2, false, 414, 434, 424, -1},
        {'S', {{518, 29}}, 3, false, 414, 434, 424, 1},
        {'S', {{573, 13}}, 20},
        {'I', {{403, 37}}, 3, true},
        {'S', {{665, 47}}, 3},
    };
    return units;
}

struct Canvas {
    static constexpr int kWide = 1400;
    std::vector<uint8_t> rgba = std::vector<uint8_t>(size_t(kWide) * kHeight * 4);
    uint8_t* At(int x, int y) { return &rgba[(size_t(y) * kWide + x) * 4]; }
    void Put(int x, int y, const uint8_t* pixel) {
        if (x < 0 || y < 0 || x >= kWide || y >= int(kHeight)) return;
        uint8_t* target = At(x, y);
        if (pixel[3] >= target[3]) std::memcpy(target, pixel, 4);
    }
};

void DrawTilde(Canvas& canvas, double center_x, int top) {
    constexpr double kPi = 3.14159265358979323846, kRadius = 2.6;
    for (int t = 0; t <= 40; ++t) {
        const double u = t / 40.0, fx = center_x - 11 + u * 22, fy = top - 8 - std::sin(u * 2 * kPi) * 3 - u * 3;
        for (int y = int(fy - kRadius - 1); y <= int(fy + kRadius + 1); ++y) {
            for (int x = int(fx - kRadius - 1); x <= int(fx + kRadius + 1); ++x) {
                const double d = std::hypot(x - fx, y - fy);
                if (d >= kRadius + 1) continue;
                const uint8_t pixel[4] = {255, 255, 255, uint8_t(std::clamp(std::lround((kRadius + 1 - d) * 255), 0l, 255l))};
                canvas.Put(x, y, pixel);
            }
        }
    }
}

// Pieces smaller than this are slivers of a neighbouring stroke.
std::vector<Pixel> WithoutSlivers(std::vector<Pixel> pixels, size_t smallest) {
    std::vector<uint8_t> mask(size_t(kWidth) * kHeight), seen(mask.size());
    for (const Pixel& p : pixels) mask[size_t(p.y) * kWidth + p.x] = 1;
    std::vector<Pixel> kept;
    for (const Pixel& start : pixels) {
        if (seen[size_t(start.y) * kWidth + start.x]) continue;
        std::vector<Pixel> group, stack{start};
        seen[size_t(start.y) * kWidth + start.x] = 1;
        while (!stack.empty()) {
            const Pixel p = stack.back();
            stack.pop_back();
            group.push_back(p);
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int x = p.x + dx, y = p.y + dy;
                    if (x < 0 || y < 0 || x >= int(kWidth) || y >= int(kHeight)) continue;
                    const size_t at = size_t(y) * kWidth + x;
                    if (!mask[at] || seen[at]) continue;
                    seen[at] = 1;
                    stack.push_back({x, y});
                }
        }
        if (group.size() > smallest) kept.insert(kept.end(), group.begin(), group.end());
    }
    return kept;
}

std::optional<Texture> Handwriting(const TextureOf& of, std::string* error) {
    constexpr int kLeft = 11, kFitRight = 725, kBaseline = 88;
    const auto canvas = std::make_unique<Canvas>();
    std::vector<int> right(kHeight, -1000000);
    bool first = true;
    for (const Unit& unit : Units()) {
        const Texture* source = of(unit.language);
        if (!source) return Fail<Texture>(error, "a title texture the text is cut from is missing");
        std::vector<Pixel> pixels;
        for (const Pixel& seed : unit.seeds) {
            const std::vector<Pixel> c = Component(*source, seed);
            if (c.empty()) return Fail<Texture>(error, "a letter of the title texture is not where it was found");
            pixels.insert(pixels.end(), c.begin(), c.end());
        }
        if (unit.keep != 0) {
            std::erase_if(pixels, [&](const Pixel& p) {
                const double s = Slanted(p);
                return (s >= unit.erase_from && s < unit.erase_to && p.y >= 40 && p.y < 92) ||
                       (unit.keep < 0 ? s >= unit.split : s < unit.split);
            });
            pixels = WithoutSlivers(std::move(pixels), 60);
            if (pixels.empty()) return Fail<Texture>(error, "a letter of the title texture is not where it was found");
        }
        std::vector<int> left_edge(kHeight, -1);
        int min_x = int(kWidth), max_x = 0, top = int(kHeight);
        for (const Pixel& p : pixels) {
            if (left_edge[p.y] < 0 || p.x < left_edge[p.y]) left_edge[p.y] = p.x;
            min_x = std::min(min_x, p.x);
            max_x = std::max(max_x, p.x);
            top = std::min(top, p.y);
        }
        int dx = 0;
        if (first) {
            dx = kLeft - min_x;
            first = false;
        } else {
            dx = -1000000;
            for (int y = 0; y < int(kHeight); ++y)
                if (left_edge[y] >= 0 && right[y] > -1000000) dx = std::max(dx, right[y] + unit.gap - left_edge[y]);
            if (dx == -1000000) return Fail<Texture>(error, "the letters of the title text share no row");
        }
        for (const Pixel& p : pixels) {
            const uint8_t* pixel = At(*source, p.x, p.y);
            canvas->Put(p.x + dx, p.y, pixel);
            if (pixel[3] > kInk) right[p.y] = std::max(right[p.y], p.x + dx);
        }
        if (unit.tilde) DrawTilde(*canvas, (min_x + max_x) / 2.0 + dx + 6, top);
    }

    int x0 = Canvas::kWide, x1 = -1;
    for (int y = 0; y < int(kHeight); ++y)
        for (int x = 0; x < Canvas::kWide; ++x)
            if (canvas->At(x, y)[3] > kInk) {
                x0 = std::min(x0, x);
                x1 = std::max(x1, x);
            }
    if (x1 < 0) return Fail<Texture>(error, "the title text is empty");
    // The line keeps the original's left edge and baseline and, when longer, shrinks to end where it ended.
    const double scale = std::min(1.0, double(kFitRight - kLeft) / (x1 - x0 + 1));
    Texture out(size_t(kWidth) * kHeight * 4);
    for (int y = 0; y < int(kHeight); ++y) {
        const double y_from = (y - kBaseline) / scale + kBaseline, y_to = (y + 1 - kBaseline) / scale + kBaseline;
        for (int x = 0; x < int(kWidth); ++x) {
            const double x_from = (x - kLeft) / scale + x0, x_to = (x + 1 - kLeft) / scale + x0;
            if (x_to <= x0 || x_from >= x1 + 1) continue;
            double weight = 0, alpha = 0, color[3] = {0, 0, 0};
            for (int sy = std::max(int(std::floor(y_from)), 0); sy < std::min(int(std::ceil(y_to)), int(kHeight)); ++sy) {
                const double wy = std::min<double>(sy + 1, y_to) - std::max<double>(sy, y_from);
                for (int sx = std::max(int(std::floor(x_from)), 0); sx < std::min(int(std::ceil(x_to)), Canvas::kWide); ++sx) {
                    const double w = wy * (std::min<double>(sx + 1, x_to) - std::max<double>(sx, x_from));
                    const uint8_t* pixel = canvas->At(sx, sy);
                    weight += w;
                    alpha += w * pixel[3];
                    for (int c = 0; c < 3; ++c) color[c] += w * pixel[3] * pixel[c];
                }
            }
            if (alpha <= 0) continue;
            uint8_t* target = &out[(size_t(y) * kWidth + x) * 4];
            for (int c = 0; c < 3; ++c) target[c] = uint8_t(std::lround(color[c] / alpha));
            target[3] = uint8_t(std::lround(alpha / weight));
        }
    }
    return out;
}

// A stretch of the copyright line: the pixels whose italic column (x + 0.21 * (y - 121)) is in [from, to), then `gap`
// pixels of room. "©ATLUS. ©SEGA. Todos " and "os" (from "los"), "reservados." are Spanish; "dir" and "it" are Italian
// ("diritti"), "e" and "os" Spanish ("derechos").
struct Stretch {
    char language;
    int from, to, gap;
};
constexpr Stretch kCopyright[] = {{'S', 445, 721, 5}, {'S', 731, 755, 8}, {'I', 788, 828, 1}, {'S', 781, 792, 1},
                                  {'I', 830, 846, 0}, {'S', 842, 869, 5}, {'S', 875, 1012, 0}};
constexpr double kItalic = 0.21, kItalicBase = 121;
// Where the original lines end.
constexpr int kCopyrightRight = 1011;

std::optional<Texture> Copyright(const TextureOf& of, std::string* error) {
    struct Placed {
        int x, y;
        const uint8_t* pixel;
    };
    std::vector<Placed> placed;
    std::vector<std::pair<char, std::vector<uint8_t>>> masks;
    int cursor = 0;
    for (const Stretch& stretch : kCopyright) {
        const Texture* source = of(stretch.language);
        if (!source) return Fail<Texture>(error, "a title texture the copyright line is cut from is missing");
        auto mask = std::find_if(masks.begin(), masks.end(), [&](const auto& m) { return m.first == stretch.language; });
        if (mask == masks.end()) mask = masks.insert(masks.end(), {stretch.language, CopyrightMask(*source)});
        for (int y = kCopyrightTop; y < int(kHeight); ++y) {
            for (int x = 0; x < int(kWidth); ++x) {
                const double column = x + kItalic * (y - kItalicBase);
                if (!mask->second[size_t(y) * kWidth + x] || column < stretch.from || column >= stretch.to) continue;
                placed.push_back({x - stretch.from + cursor, y, At(*source, x, y)});
            }
        }
        cursor += stretch.to - stretch.from + stretch.gap;
    }
    int right = -1;
    for (const Placed& p : placed)
        if (p.pixel[3] > kInk) right = std::max(right, p.x);
    if (right < 0) return Fail<Texture>(error, "the copyright line is empty");
    Texture out(size_t(kWidth) * kHeight * 4);
    for (const Placed& p : placed) {
        const int x = p.x + kCopyrightRight - right;
        if (x < 0 || x >= int(kWidth)) return Fail<Texture>(error, "the copyright line does not fit");
        uint8_t* target = &out[(size_t(p.y) * kWidth + x) * 4];
        if (p.pixel[3] >= target[3]) std::memcpy(target, p.pixel, 4);
    }
    std::vector<Pixel> ink;
    for (int y = 0; y < int(kHeight); ++y)
        for (int x = 0; x < int(kWidth); ++x)
            if (out[(size_t(y) * kWidth + x) * 4 + 3] > kInk) ink.push_back({x, y});
    const std::vector<Pixel> kept = WithoutSlivers(ink, 11);
    std::vector<uint8_t> keep(size_t(kWidth) * kHeight);
    for (const Pixel& p : kept) keep[size_t(p.y) * kWidth + p.x] = 1;
    for (size_t i = 0; i < keep.size(); ++i)
        if (!keep[i] && out[i * 4 + 3] > kInk) std::memset(&out[i * 4], 0, 4);
    return out;
}

} // namespace

std::span<const Entry> Entries() { return kEntries; }

const Entry* EntryOfLanguage(char language) {
    for (const Entry& entry : kEntries)
        if (entry.language == language) return &entry;
    return nullptr;
}

uint32_t MipLevels(std::span<const uint8_t> gmd) {
    const std::optional<Surfaces> surface = Surface(gmd, nullptr);
    return surface ? surface->levels : 0;
}

std::optional<Texture> DecodeTexture(std::span<const uint8_t> gmd, std::string* error, uint32_t level) {
    const std::optional<Surfaces> surface = Surface(gmd, error);
    if (!surface) return std::nullopt;
    if (level >= surface->levels) return Fail<Texture>(error, "the texture has no such mip level");
    size_t offset = surface->offset;
    for (uint32_t k = 0; k < level; ++k) offset += LevelBytes(kWidth >> k, kHeight >> k);
    const uint32_t width = kWidth >> level, height = kHeight >> level;
    Texture rgba(size_t(width) * height * 4);
    for (uint32_t by = 0; by < height / 4; ++by) {
        for (uint32_t bx = 0; bx < width / 4; ++bx) {
            uint8_t pixels[64];
            prompts::DecodeBc3Block(gmd.data() + offset + (size_t(by) * (width / 4) + bx) * 16, pixels);
            for (uint32_t py = 0; py < 4; ++py)
                std::memcpy(&rgba[(size_t(by * 4 + py) * width + bx * 4) * 4], pixels + py * 16, 16);
        }
    }
    return rgba;
}

Texture Halve(const Texture& source, uint32_t width, uint32_t height) {
    Texture half(size_t(width / 2) * (height / 2) * 4);
    for (uint32_t y = 0; y < height / 2; ++y) {
        for (uint32_t x = 0; x < width / 2; ++x) {
            double color[3] = {0, 0, 0}, alpha = 0;
            for (uint32_t k = 0; k < 4; ++k) {
                const uint8_t* p = &source[(size_t(y * 2 + k / 2) * width + x * 2 + k % 2) * 4];
                alpha += p[3];
                for (int c = 0; c < 3; ++c) color[c] += double(p[c]) * p[3];
            }
            uint8_t* out = &half[(size_t(y) * (width / 2) + x) * 4];
            for (int c = 0; c < 3; ++c) out[c] = alpha > 0 ? uint8_t(std::lround(color[c] / alpha)) : 255;
            out[3] = uint8_t(std::lround(alpha / 4));
        }
    }
    return half;
}

std::optional<Texture> ComposePortuguese(const TextureOf& of, std::string* error) {
    std::optional<Texture> out = Handwriting(of, error);
    if (!out) return std::nullopt;
    const std::optional<Texture> copyright = Copyright(of, error);
    if (!copyright) return std::nullopt;
    for (size_t i = 0; i < out->size(); i += 4)
        if ((*copyright)[i + 3] > (*out)[i + 3]) std::memcpy(&(*out)[i], &(*copyright)[i], 4);
    return out;
}

std::optional<prompts::Bytes> Paint(prompts::Bytes english_gmd, const Texture& texture, std::string* error) {
    const Entry& english = kEntries[0];
    if (english_gmd.size() != english.size || prompts::Crc32(english_gmd) != english.crc)
        return Fail<prompts::Bytes>(error, "the English title scene object is not the supported game's");
    const std::optional<Surfaces> surface = Surface(english_gmd, error);
    if (!surface) return std::nullopt;
    if (texture.size() != size_t(kWidth) * kHeight * 4) return Fail<prompts::Bytes>(error, "the title texture has the wrong size");
    // The title prompt is drawn smaller than its texture, so the game samples the lower mip levels: all are replaced.
    Texture level = texture;
    size_t offset = surface->offset;
    for (uint32_t k = 0; k < surface->levels; ++k) {
        const uint32_t width = kWidth >> k, height = kHeight >> k;
        const std::span<uint8_t> bc3 = std::span<uint8_t>(english_gmd).subspan(offset, LevelBytes(width, height));
        if (!prompts::ReplaceBc3Region(bc3, width, height, 0, 0, width, height, level))
            return Fail<prompts::Bytes>(error, "the title texture could not be encoded");
        offset += LevelBytes(width, height);
        if (k + 1 < surface->levels) level = Halve(level, width, height);
    }
    return english_gmd;
}

} // namespace cfb::title_screen
