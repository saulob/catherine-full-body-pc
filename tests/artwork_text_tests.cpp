// Headless tests of the Brazilian Portuguese (pt-BR) baked-text artwork (launcher/artwork_text.*): the embedded recipes
// parse and, with CFB_GAME_ROOT set, every recipe's resource is rebuilt in the real pt-BR installation and checked from
// the overlay's patch bytes: dimensions, format, mip levels and sprite tables kept, blocks outside the labels untouched,
// no new ink outside a sprite rectangle at any level, the lettering changed. CFB_LOCALIZATION_PREVIEW_DIR receives PNGs
// of every edited texture (all levels) and of each label before and after. CFB_ARTWORK_RECIPES (a folder of recipe
// files) paints from those instead of the embedded ones, without the installation, to try recipes out.
#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <zlib.h>

#include "artwork_text.h"
#include "controller_prompts.h"
#include "exit_game_art.h"
#include "game_translation.h"
#include "prompt_archive.h"
#include "title_screen_art.h"
#include "utf8.h"

namespace {

using cfb::artwork::Image;
using cfb::artwork::Rect;
using cfb::prompts::Bytes;

int failures = 0;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

void WritePng(const std::filesystem::path& path, const Image& image) {
    std::vector<uint8_t> raw;
    for (int y = 0; y < image.h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), image.rgba.begin() + std::ptrdiff_t(size_t(y) * image.w * 4),
                   image.rgba.begin() + std::ptrdiff_t(size_t(y + 1) * image.w * 4));
    }
    uLongf packed_size = compressBound(uLong(raw.size()));
    std::vector<uint8_t> packed(packed_size);
    compress2(packed.data(), &packed_size, raw.data(), uLong(raw.size()), 6);
    packed.resize(packed_size);
    std::ofstream out(path, std::ios::binary);
    const auto be32 = [&](uint32_t v) {
        const char b[4] = {char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
        out.write(b, 4);
    };
    const auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        be32(uint32_t(data.size()));
        std::vector<uint8_t> typed(type, type + 4);
        typed.insert(typed.end(), data.begin(), data.end());
        out.write(reinterpret_cast<const char*>(typed.data()), std::streamsize(typed.size()));
        be32(uint32_t(crc32(0, typed.data(), uInt(typed.size()))));
    };
    out.write("\x89PNG\r\n\x1a\n", 8);
    const uint32_t w = uint32_t(image.w), h = uint32_t(image.h);
    chunk("IHDR", {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w), uint8_t(h >> 24), uint8_t(h >> 16),
                   uint8_t(h >> 8), uint8_t(h), 8, 6, 0, 0, 0});
    chunk("IDAT", packed);
    chunk("IEND", {});
}

const uint8_t* Px(const Image& image, int x, int y) { return &image.rgba[(size_t(y) * image.w + x) * 4]; }

// The texture over a dark green, as the previews show it.
Image Flatten(const Image& image, int x0, int y0, int w, int h) {
    Image out{w, h, std::vector<uint8_t>(size_t(w) * h * 4)};
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = Px(image, x0 + x, y0 + y);
            uint8_t* t = &out.rgba[(size_t(y) * w + x) * 4];
            const uint8_t bg[3] = {40, 90, 40};
            for (int c = 0; c < 3; ++c) t[c] = uint8_t((p[c] * p[3] + bg[c] * (255 - p[3])) / 255);
            t[3] = 255;
        }
    }
    return out;
}

Rect AtLevel(const Rect& r, uint32_t level) {
    const int x0 = r.x >> level, y0 = r.y >> level;
    const int x1 = (r.x + r.w + (1 << level) - 1) >> level, y1 = (r.y + r.h + (1 << level) - 1) >> level;
    return {x0, y0, x1 - x0, y1 - y0};
}

bool Inside(const std::vector<Rect>& rects, int x, int y) {
    for (const Rect& r : rects)
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return true;
    return false;
}

// The byte offset of sprite `id`'s entry in an SPR0 sprite table.
std::optional<size_t> SpriteEntry(const Bytes& spd, int id) {
    if (spd.size() < 0x20 || std::memcmp(spd.data(), "SPR0", 4) != 0) return std::nullopt;
    const size_t count = size_t(spd[0x16] | spd[0x17] << 8);
    uint32_t table = 0;
    std::memcpy(&table, &spd[0x1C], 4);
    for (size_t i = 0; i < count && table + (i + 1) * 0xA0 <= spd.size(); ++i) {
        int32_t v = 0;
        std::memcpy(&v, &spd[table + i * 0xA0], 4);
        if (v == id) return table + i * 0xA0;
    }
    return std::nullopt;
}

std::string Safe(std::string s) {
    for (char& c : s)
        if (c == '/' || c == '|' || c == '\\' || c == ':') c = '_';
    return s;
}

// ---- What the game shows of a texture ----

// A rectangle at a mip level, grown by one texel there (the halving blurs ink by up to one texel).
Rect Loose(const Rect& r, uint32_t level) {
    const Rect l = AtLevel(r, level);
    return level == 0 ? l : Rect{l.x - 1, l.y - 1, l.w + 2, l.h + 2};
}

// A pause-menu entry's lettering (`band` of Pause_Menu.dds, texture 2 of puzzle/pausemenu/pause.GMD) and the part of it
// the game shows: the UV box of the entry's quad (Retry_GFD u -0.017..0.374 v 0.138..0.281, config_GFD the narrower of
// its two quads, ...), less the rows the neighbouring entries' quads show too. The menu has no Help quad: that lettering
// must only stay out of the drawn quads. The selected entry is the same quad moved and scaled, so this holds for both
// states.
struct PauseEntry {
    const char* what;
    Rect band, shown;
};
constexpr PauseEntry kPauseEntries[] = {
    {"Retry", {14, 145, 580, 143}, {0, 141, 383, 139}},        {"Return to game", {14, 288, 900, 144}, {0, 287, 971, 139}},
    {"Stage Select", {14, 432, 900, 144}, {0, 426, 975, 133}}, {"Config", {14, 576, 620, 144}, {7, 567, 408, 133}},
    {"Help", {636, 576, 282, 144}, {448, 559, 576, 141}},      {"Return to title", {14, 720, 900, 144}, {0, 703, 971, 140}},
    {"Return to Bar", {14, 864, 900, 140}, {0, 856, 971, 140}},
};

// title/cname.dds: a character's name is the 1024x256 slot of its row and column, drawn on a quad 300 units wide (eboot
// 0x177140, constants 300 x 75 at 0x6229f0); the selection arrows are sprites 8 and 9 of title/s_select01sp2.spd drawn
// 75 units square at x -130 and +130 in the same plane (0x177770, constants at 0x622a38). The columns of a slot between
// the arrows' inner ink, from the sprites' own pixels.
std::optional<std::pair<double, double>> ArrowRoom(const Bytes& setting_apk) {
    std::string why;
    const std::optional<Bytes> spd = cfb::artwork::Payload(setting_apk, "title/s_select01sp2.spd", &why);
    if (!spd) return std::nullopt;
    const std::optional<Rect> left = cfb::artwork::SpriteRect(*spd, 8), right = cfb::artwork::SpriteRect(*spd, 9);
    const std::optional<cfb::artwork::TextureInfo> info = cfb::artwork::FindTexture(*spd, 1, &why);
    if (!left || !right || !info) return std::nullopt;
    const Image t = cfb::artwork::DecodeLevel(*spd, *info, 0);
    const auto ink_columns = [&](const Rect& r) {
        int lo = r.w, hi = -1;
        for (int y = r.y; y < r.y + r.h; ++y)
            for (int x = r.x; x < r.x + r.w; ++x)
                if (Px(t, x, y)[3] > 32) {
                    lo = std::min(lo, x - r.x);
                    hi = std::max(hi, x - r.x);
                }
        return std::pair<int, int>{lo, hi};
    };
    const double texels_per_unit = 1024.0 / 300.0, half = 75.0 / 2;
    const auto [l_lo, l_hi] = ink_columns(*left);
    const auto [r_lo, r_hi] = ink_columns(*right);
    if (l_hi < 0 || r_hi < 0) return std::nullopt;
    const double inner_left = -130 - half + (l_hi + 1) * 75.0 / left->w;
    const double inner_right = 130 - half + r_lo * 75.0 / right->w;
    return std::pair<double, double>{512 + inner_left * texels_per_unit, 512 + inner_right * texels_per_unit};
}

// Lettering the game would cut or show over another entry: ink (alpha above 64) of a band outside what is shown of it, at
// every level. `changed`: only the ink that differs from the original (the lettering the recipes set).
size_t InkOutside(const Image& before, const Image& after, uint32_t level, const Rect& band, const Rect& shown, bool changed) {
    const Rect b = AtLevel(band, level), s = Loose(shown, level);
    size_t n = 0;
    for (int y = std::max(b.y, 0); y < std::min(b.y + b.h, after.h); ++y)
        for (int x = std::max(b.x, 0); x < std::min(b.x + b.w, after.w); ++x) {
            const uint8_t* p = Px(after, x, y);
            if (p[3] <= 64 || (changed && std::memcmp(p, Px(before, x, y), 4) == 0)) continue;
            n += !(x >= s.x && x < s.x + s.w && y >= s.y && y < s.y + s.h);
        }
    return n;
}

void CheckDrawnAreas(const cfb::artwork::Recipe& recipe, const Bytes& original_entry, const Bytes& before, const Bytes& after) {
    std::string why;
    const auto levels = [&](uint32_t texture, const auto& check) {
        const auto a = cfb::artwork::FindTexture(before, texture, &why), b = cfb::artwork::FindTexture(after, texture, &why);
        CHECK(a && b);
        if (!a || !b) return;
        for (uint32_t level = 0; level < a->levels; ++level)
            check(level, cfb::artwork::DecodeLevel(before, *a, level), cfb::artwork::DecodeLevel(after, *b, level));
    };
    // A label's own visible area holds all its new ink (the ink of its rectangle that no other label's rectangle holds).
    for (const auto& label : recipe.labels) {
        if (!label.visible) continue;
        levels(label.texture, [&](uint32_t level, const Image& o, Image n) {
            for (const auto& other : recipe.labels) {
                if (&other == &label || other.texture != label.texture) continue;
                const Rect r = AtLevel(other.place.value_or(other.rect), level);
                for (int y = std::max(r.y, 0); y < std::min(r.y + r.h, n.h); ++y)
                    for (int x = std::max(r.x, 0); x < std::min(r.x + r.w, n.w); ++x) n.rgba[(size_t(y) * n.w + x) * 4 + 3] = 0;
            }
            const size_t outside = InkOutside(o, n, level, label.place.value_or(label.rect), *label.visible, true);
            CHECK(outside == 0);
            if (outside) std::printf("  %s mip %u: %zu new ink pixels outside the visible area\n", label.text.c_str(), level, outside);
        });
    }
    if (recipe.member == "puzzle/pausemenu/pause.GMD") {
        levels(2, [&](uint32_t level, const Image& o, const Image& n) {
            for (const PauseEntry& e : kPauseEntries) {
                const size_t outside = InkOutside(o, n, level, e.band, e.shown, true);
                CHECK(outside == 0);
                if (outside) std::printf("  pause menu %s mip %u: %zu ink pixels the game cuts or shows in another entry\n", e.what, level, outside);
            }
        });
    }
    if (recipe.member == "title/cname.dds") {
        const std::optional<std::pair<double, double>> room = ArrowRoom(original_entry);
        CHECK(room && room->first > 100 && room->second < 924);
        if (!room) return;
        // Every name, the translated ones and the rest, at least this far from the arrows' ink.
        constexpr int kClearance = 8;
        levels(1, [&](uint32_t level, const Image& o, const Image& n) {
            for (int column = 0; column < 2; ++column)
                for (int row = 0; row < 8; ++row) {
                    const Rect slot{column * 1024, row * 256, 1024, 256};
                    const int lo = int(std::ceil(room->first)) + kClearance, hi = int(std::floor(room->second)) - kClearance;
                    const size_t outside = InkOutside(o, n, level, slot, {slot.x + lo, slot.y, hi - lo, slot.h}, false);
                    CHECK(outside == 0);
                    if (outside)
                        std::printf("  character name slot %d,%d mip %u: %zu ink pixels over or next to the arrows (room %.1f-%.1f)\n",
                                    column, row, level, outside, room->first, room->second);
                }
        });
    }
}

// Checks the produced entry of a recipe against the original, from their bytes.
void CheckRecipe(const cfb::artwork::Recipe& recipe, const Bytes& original, const Bytes& produced) {
    std::string why;
    const std::optional<Bytes> before = cfb::artwork::Payload(original, recipe.member, &why);
    const std::optional<Bytes> after = cfb::artwork::Payload(produced, recipe.member, &why);
    CHECK(before && after);
    if (!before || !after) return;
    CHECK(before->size() == after->size());
    if (before->size() != after->size()) return;
    CheckDrawnAreas(recipe, original, *before, *after);
    const char* preview_env = std::getenv("CFB_LOCALIZATION_PREVIEW_DIR");
    const std::filesystem::path preview = preview_env ? preview_env : "";
    if (!preview.empty()) std::filesystem::create_directories(preview);
    const std::string stem = Safe(recipe.entry + (recipe.member.empty() ? "" : "|" + recipe.member));

    std::set<uint32_t> textures;
    for (const auto& label : recipe.labels) textures.insert(label.texture);
    std::vector<std::pair<size_t, size_t>> pixel_ranges;
    for (const uint32_t id : textures) {
        const std::optional<cfb::artwork::TextureInfo> a = cfb::artwork::FindTexture(*before, id, &why);
        const std::optional<cfb::artwork::TextureInfo> b = cfb::artwork::FindTexture(*after, id, &why);
        CHECK(a && b);
        if (!a || !b) continue;
        CHECK(a->width == b->width && a->height == b->height && a->levels == b->levels && a->format == b->format &&
              a->dds_offset == b->dds_offset && a->data_offset == b->data_offset);
        pixel_ranges.emplace_back(a->data_offset, a->dds_offset + a->dds_size);
        std::vector<Rect> rects;
        bool english_free = true;
        for (const auto& label : recipe.labels) {
            if (label.texture != id) continue;
            rects.push_back(label.place.value_or(label.rect));
            for (const Rect& c : label.clear_rects) rects.push_back(c);
        }
        for (uint32_t level = 0; level < a->levels; ++level) {
            const Image old_level = cfb::artwork::DecodeLevel(*before, *a, level);
            const Image new_level = cfb::artwork::DecodeLevel(*after, *b, level);
            std::vector<Rect> at_level, blocks;
            for (const Rect& r : rects) {
                const Rect l = AtLevel(r, level);
                at_level.push_back(l);
                const int bx = l.x / 4 * 4, by = l.y / 4 * 4;
                blocks.push_back({bx, by, (l.x + l.w + 3) / 4 * 4 - bx, (l.y + l.h + 3) / 4 * 4 - by});
            }
            size_t outside_changed = 0, new_ink_outside = 0;
            for (int y = 0; y < new_level.h; ++y) {
                for (int x = 0; x < new_level.w; ++x) {
                    const uint8_t* o = Px(old_level, x, y);
                    const uint8_t* n = Px(new_level, x, y);
                    if (!Inside(blocks, x, y)) outside_changed += std::memcmp(o, n, 4) != 0;
                    else if (!Inside(at_level, x, y)) new_ink_outside += n[3] > o[3] + 32;
                }
            }
            CHECK(outside_changed == 0);
            CHECK(new_ink_outside == 0);
            if (outside_changed || new_ink_outside)
                std::printf("  %s t%u mip %u: %zu pixels changed outside the labels' blocks, %zu new ink outside\n",
                            stem.c_str(), id, level, outside_changed, new_ink_outside);
            if (!preview.empty())
                WritePng(preview / (stem + "_t" + std::to_string(id) + "_mip" + std::to_string(level) + ".png"),
                         Flatten(new_level, 0, 0, new_level.w, new_level.h));
            if (level != 0) continue;
            for (const auto& label : recipe.labels) {
                if (label.texture != id) continue;
                const Rect r = label.place.value_or(label.rect);
                // The lettering replaced: the cleared rectangles, or the whole sprite.
                const std::vector<Rect> replaced = label.clear_rects.empty() ? std::vector<Rect>{r} : label.clear_rects;
                size_t old_ink = 0, new_ink = 0, both = 0, differ = 0;
                // Lettering set on an opaque ground (clear "shade") is the pixels away from the ground's colour.
                const auto inked = [&](const uint8_t* p) {
                    if (p[3] <= 64) return false;
                    // Light lettering taken off an opaque ground: the pixels at least as light as the glow's floor.
                    if (label.clear == "darkest" && label.glow && label.glow->floor >= 0)
                        return p[0] * 3 + p[1] * 6 + p[2] >= label.glow->floor * 10;
                    if (label.clear != "shade" || !label.glow) return true;
                    const std::array<uint8_t, 3> ground = label.glow->ground.value_or(label.glow->shade);
                    int distance = 0;
                    for (int c = 0; c < 3; ++c) distance += std::abs(p[c] - ground[size_t(c)]);
                    return distance > 96;
                };
                for (const Rect& q : replaced) {
                    for (int y = q.y; y < q.y + q.h; ++y) {
                        for (int x = q.x; x < q.x + q.w; ++x) {
                            const bool o = inked(Px(old_level, x, y)), n = inked(Px(new_level, x, y));
                            old_ink += o;
                            new_ink += n;
                            both += o && n;
                            differ += std::memcmp(Px(old_level, x, y), Px(new_level, x, y), 4) != 0;
                        }
                    }
                }
                const double overlap = double(both) / double(std::max<size_t>(old_ink + new_ink - both, 1));
                const bool reuses_english = std::any_of(label.pieces.begin(), label.pieces.end(),
                                                        [](const auto& p) { return p.lang == 'E'; }) ||
                                            std::any_of(label.patches.begin(), label.patches.end(),
                                                        [](const auto& p) { return !p.fill && p.donor.empty() && p.lang == 'E'; });
                std::printf("  %s %s: ink %zu -> %zu, overlap with the English lettering %.2f\n", stem.c_str(),
                            label.text.c_str(), old_ink, new_ink, overlap);
                CHECK(new_ink > 0);
                size_t area = 0;
                for (const Rect& q : replaced) area += size_t(q.w) * q.h;
                CHECK(differ * 100 >= area || overlap < 0.97);
                // Lettering from the other languages shares letters with the English at most (PAUSA over PAUSE).
                if (!reuses_english) english_free = english_free && overlap < 0.93;
                if (!preview.empty()) {
                    Image sheet{r.w, r.h * 2 + 4, std::vector<uint8_t>(size_t(r.w) * (r.h * 2 + 4) * 4, 0)};
                    const Image top = Flatten(old_level, r.x, r.y, r.w, r.h), bottom = Flatten(new_level, r.x, r.y, r.w, r.h);
                    std::copy(top.rgba.begin(), top.rgba.end(), sheet.rgba.begin());
                    std::copy(bottom.rgba.begin(), bottom.rgba.end(),
                              sheet.rgba.begin() + std::ptrdiff_t(size_t(r.w) * (r.h + 4) * 4));
                    WritePng(preview / (stem + "_label_" + std::to_string(label.sprite) + "_" + Safe(label.text) + ".png"), sheet);
                }
            }
        }
        CHECK(english_free);
    }
    // A moved sprite's rectangle and size are its place.
    for (const auto& label : recipe.labels) {
        if (!label.place) continue;
        const std::optional<size_t> entry = SpriteEntry(*after, label.sprite);
        const std::optional<Rect> moved = cfb::artwork::SpriteRect(*after, label.sprite);
        CHECK(entry && moved && moved->x == label.place->x && moved->y == label.place->y && moved->w == label.place->w &&
              moved->h == label.place->h);
        if (!entry) continue;
        CHECK(std::memcmp(&(*after)[*entry + 0x28], &(*after)[*entry + 0x38], 8) == 0);
        pixel_ranges.emplace_back(*entry + 0x20, *entry + 0x30);
        pixel_ranges.emplace_back(*entry + 0x38, *entry + 0x40);
    }
    // An offset label's sprite and twins: the quad offset moved by the offset, the rest of the entry the original's.
    for (const auto& label : recipe.labels) {
        if (!label.offset) continue;
        std::vector<int> ids = label.twins;
        ids.push_back(label.sprite);
        for (const int id : ids) {
            const std::optional<size_t> a = SpriteEntry(*before, id), b = SpriteEntry(*after, id);
            CHECK(a && b && a == b);
            if (!a || !b || a != b) continue;
            int32_t o[2], n[2];
            std::memcpy(o, &(*before)[*a + 0x30], 8);
            std::memcpy(n, &(*after)[*b + 0x30], 8);
            CHECK(n[0] - o[0] == label.offset->first && n[1] - o[1] == label.offset->second);
            CHECK(std::memcmp(&(*before)[*a + 0x20], &(*after)[*b + 0x20], 16) == 0);
            pixel_ranges.emplace_back(*b + 0x30, *b + 0x38);
        }
    }
    // Only the texture pixels change: headers, sprite tables (but a moved sprite's) and UVs are the original bytes.
    size_t outside_pixels = 0;
    for (size_t i = 0; i < before->size(); ++i) {
        const bool pixel = std::any_of(pixel_ranges.begin(), pixel_ranges.end(),
                                       [&](const auto& range) { return i >= range.first && i < range.second; });
        if (!pixel && (*before)[i] != (*after)[i]) ++outside_pixels;
    }
    CHECK(outside_pixels == 0);
}

void TestEmbeddedPlan() {
    const cfb::artwork::Plan& plan = cfb::artwork::PtBrPlan();
    CHECK(plan.errors.empty());
    for (const std::string& e : plan.errors) std::printf("  recipe error: %s\n", e.c_str());
    CHECK(!plan.recipes.empty());
    for (const auto& recipe : plan.recipes) {
        std::set<char> languages;
        for (const auto& s : recipe.sources) languages.insert(s.lang);
        // Resources the European releases left in English have the English source alone.
        CHECK(languages == std::set<char>({'E', 'F', 'G', 'I', 'S'}) || languages == std::set<char>({'E'}));
        for (const auto& label : recipe.labels) {
            CHECK(!label.text.empty() && (!label.pieces.empty() || !label.patches.empty()) && label.rect.w > 0 && label.rect.h > 0);
            // Compact player indicators are the digits alone.
            for (const char* banned : {"J1", "J2", "1J", "2J", "1P", "2P", "P1", "P2"})
                CHECK(label.text.find(banned) == std::string::npos);
        }
    }
    const auto targets = cfb::artwork::Targets(plan);
    // Model.cpk's recipes join the title scene's overlay (exit_game_art) and never repaint its piano menu or title.
    if (const auto it = targets.find(cfb::artwork::kModelArchive); it != targets.end()) {
        for (const std::string& entry : it->second) {
            for (const cfb::exit_game::Entry& e : cfb::exit_game::Entries()) CHECK(entry != e.path);
            for (const auto& e : cfb::title_screen::Entries()) CHECK(entry != e.path);
        }
    }
}

cfb::artwork::Plan PlanFromFolder(const std::filesystem::path& folder) {
    std::vector<std::string> names, bodies;
    for (const auto& item : std::filesystem::directory_iterator(folder)) {
        if (item.path().extension() != ".json") continue;
        std::ifstream in(item.path(), std::ios::binary);
        names.push_back(item.path().filename().string());
        bodies.emplace_back(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::vector<cfb::EmbeddedFile> files;
    for (size_t i = 0; i < names.size(); ++i)
        files.push_back({names[i].c_str(), reinterpret_cast<const uint8_t*>(bodies[i].data()), bodies[i].size()});
    return cfb::artwork::ParsePlan(files);
}

const cfb::prompts::FilePatch* PatchOf(const cfb::prompts::Installation& installation, const std::string& archive,
                                       const std::string& entry) {
    for (const auto& a : installation.archives) {
        if (a.guest != "/app0/" + archive) continue;
        for (const auto& p : a.overlay.patches)
            if (p.label.size() == entry.size() &&
                std::equal(p.label.begin(), p.label.end(), entry.begin(),
                           [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); }))
                return &p;
    }
    return nullptr;
}

std::optional<Bytes> ReadOriginal(const std::filesystem::path& app0, const std::string& archive, const std::string& entry) {
    cfb::prompts::CpkArchive cpk;
    std::string why;
    if (!cpk.Open(app0 / archive, &why)) return std::nullopt;
    const cfb::prompts::CpkEntry* found = cpk.Find(entry);
    if (!found) return std::nullopt;
    return cpk.Read(*found, 64u << 20, &why);
}

// ---- Button captions and glyphs in both prompt styles ----

// The words the game sets beside a button glyph (button help bars, action prompts, the movie pause, the result and pause
// menus' button rows, the bar's menu) by recipe file and Portuguese label: each is in the plan and set in both pt-BR
// installations. MENU beside OPTIONS/START is the Portuguese word as well; the button names themselves stay.
struct Caption {
    const char* recipe;
    const char* text;
};
constexpr Caption kControllerCaptions[] = {
    {"cellphone_keitai01sp2.json", "Escolher"},       {"cellphone_keitai01sp2.json", "Voltar"},
    {"cellphone_keitai01sp2.json", "Responder"},      {"cellphone_keitai01sp2.json", "Entrar"},
    {"cellphone_keitai01sp2.json", "Fechar"},         {"cellphone_keitai01sp2.json", "Imagem"},
    {"cellphone_keitai01sp2.json", "Apagar"},         {"cellphone_keitai01sp2.json", "Enviar"},
    {"cellphone_keitai01sp2.json", "Confirmar"},      {"cellphone_keitai01sp2.json", "Mudar voz"},
    {"cellphone_keitai01sp2.json", "Trocar"},         {"cellphone_keitai01sp2.json", "Tentar novamente"},
    {"cellphone_keitai01sp2.json", "Desafiar de novo"}, {"cellphone_keitai01sp2.json", "Salvar/Carregar"},
    {"saveload_01sp2.json", "Confirmar"},             {"saveload_01sp2.json", "Voltar"},
    {"event_skiphelp02sp2.json", "Pausa"},            {"event_skiphelp02sp2.json", "Pular Capítulo"},
    {"event_skiphelp02sp2.json", "Legendas"},         {"event_skiphelp02sp2.json", "SIM"},
    {"event_skiphelp02sp2.json", "NÃO"},              {"cath_main01sp2.json", "Sentar"},
    {"cath_main01sp2.json", "Olhar"},                 {"cath_main01sp2.json", "Falar"},
    {"cath_main01sp2.json", "Entrar"},                {"cath_main01sp2.json", "Jogar"},
    {"cath_main01sp2.json", "Usar"},                  {"cath_main01sp2.json", "Lavar o rosto"},
    {"cath_main01sp2.json", "Sair"},                  {"cath_main01sp2.json", "Puxar"},
    {"cath_main01sp2.json", "Ver"},                   {"cath_main01sp2.json", "Óculos"},
    {"cath_main01sp2.json", "Voz"},                   {"cath_main01sp2.json", "Tocar"},
    {"cath_main01sp2.json", "Parar"},                 {"cath_main01sp2.json", "Aperte"},
    {"cath_main02sp2.json", "Fechar menu"},           {"cath_main02sp2.json", "Ajuda"},
    {"cath_main02sp2.json", "Voltar ao título"},      {"cath_main02sp2.json", "Config."},
    {"cath_main02sp2.json", "Sim"},                   {"cath_main02sp2.json", "Não"},
    {"pzl_2d01sp2.json", "DESFAZER"},                 {"pzl_2d01sp2.json", "Agarrar"},
    {"babel_pzl_2d01sp2.json", "Agarrar"},            {"pzl_2d03sp2.json", "Começar"},
    {"pzl_2d03sp2.json", "Parar"},                    {"pzl_2d03sp2.json", "Aperte"},
    {"GoodEscape_02sp2.json", "Pressione"},           {"RAPUNZEL_01sp2.json", "JOGAR"},
    {"RAPUNZEL_01sp2.json", "TÍTULO"},                {"RAPUNZEL_01sp2.json", "SAIR"},
    {"RAPUNZEL_bg_ps3sp2.json", "AJUDA"},             {"RAPUNZEL_bg_ps3sp2.json", "DESFAZER"},
    {"RAPUNZEL_bg_ps3sp2.json", "VER FASE"},          {"netrecord_01sp2.json", "SELEÇÃO DE FASE"},
    {"netrecord_01sp2.json", "SELECIONAR RANKING"},   {"pause.json", "Pular"},
    {"pause.json", "Sim"},                            {"pause.json", "Não"},
    {"tuto_image054.json", "DESFAZER"},
};

bool IsRecipe(const cfb::artwork::Recipe& recipe, const char* file) {
    return std::filesystem::path(recipe.name).filename().string() == file;
}

// A region of a texture of an entry (`member` an APK or PAC member, `texture` 0 for a DDS), decoded.
std::optional<Image> RegionPixels(const Bytes& entry, const std::string& member, uint32_t texture, const Rect& r) {
    std::string why;
    const std::optional<Bytes> payload = cfb::artwork::Payload(entry, member, &why);
    if (!payload) return std::nullopt;
    const std::optional<cfb::artwork::TextureInfo> info = cfb::artwork::FindTexture(*payload, texture, &why);
    if (!info || r.x + r.w > int(info->width) || r.y + r.h > int(info->height)) return std::nullopt;
    const Image full = cfb::artwork::DecodeLevel(*payload, *info, 0);
    Image out{r.w, r.h, std::vector<uint8_t>(size_t(r.w) * r.h * 4)};
    for (int y = 0; y < r.h; ++y)
        std::memcpy(&out.rgba[size_t(y) * r.w * 4], Px(full, r.x, r.y + y), size_t(r.w) * 4);
    return out;
}

// The Xbox set's button art in the pt-BR installations: with the Xbox prompts every region the English game reads is the
// Xbox set's own (the Portuguese lettering set around it), without them the PlayStation original.
void CheckPromptGlyphs(const std::filesystem::path& app0, const cfb::prompts::Pack& pack,
                       const cfb::prompts::Installation& playstation, const cfb::prompts::Installation& xbox) {
    std::string why;
    size_t regions = 0;
    const char* preview_env = std::getenv("CFB_LOCALIZATION_PREVIEW_DIR");
    const std::filesystem::path preview = preview_env ? preview_env : "";
    if (!preview.empty()) std::filesystem::create_directories(preview);
    for (const cfb::prompts::Target& target : pack.targets) {
        if (cfb::prompts::EntryLanguage(target.entry) != 0 || target.regions.empty()) continue;
        const std::optional<Bytes> original = ReadOriginal(app0, target.archive, target.entry);
        CHECK(original.has_value());
        if (!original) continue;
        const std::optional<Bytes> alone = cfb::prompts::ApplyTarget(pack, target, *original, &why);
        const cfb::prompts::FilePatch* x = PatchOf(xbox, target.archive, target.entry);
        const cfb::prompts::FilePatch* p = PatchOf(playstation, target.archive, target.entry);
        CHECK(alone && x);
        if (!alone || !x) continue;
        for (const cfb::prompts::RegionEdit& e : target.regions) {
            const Rect r{int(e.x), int(e.y), int(e.w), int(e.h)};
            const std::optional<Image> before = RegionPixels(*original, e.member, e.texture, r);
            const std::optional<Image> drawn = RegionPixels(*alone, e.member, e.texture, r);
            const std::optional<Image> with_xbox = RegionPixels(x->data, e.member, e.texture, r);
            const std::optional<Image> without = p ? RegionPixels(p->data, e.member, e.texture, r) : before;
            CHECK(before && drawn && with_xbox && without);
            if (!before || !drawn || !with_xbox || !without) continue;
            ++regions;
            if (!preview.empty()) { // the glyph and the words beside it: English, pt-BR, pt-BR with the Xbox prompts
                std::string error;
                const std::optional<Bytes> payload = cfb::artwork::Payload(*original, e.member, &error);
                const std::optional<cfb::artwork::TextureInfo> info =
                    payload ? cfb::artwork::FindTexture(*payload, e.texture, &error) : std::nullopt;
                if (info) {
                    const int x0 = std::max(0, r.x - 160), y0 = std::max(0, r.y - 12);
                    const Rect c{x0, y0, std::min(int(info->width), r.x + r.w + 260) - x0, std::min(int(info->height), r.y + r.h + 12) - y0};
                    Image sheet{c.w, c.h * 3 + 8, std::vector<uint8_t>(size_t(c.w) * (c.h * 3 + 8) * 4, 0)};
                    int row = 0;
                    for (const Bytes* entry : {&*original, p ? &p->data : &*original, &x->data}) {
                        if (const std::optional<Image> part = RegionPixels(*entry, e.member, e.texture, c)) {
                            const Image flat = Flatten(*part, 0, 0, c.w, c.h);
                            std::copy(flat.rgba.begin(), flat.rgba.end(), sheet.rgba.begin() + std::ptrdiff_t(size_t(c.w) * row * 4));
                        }
                        row += c.h + 4;
                    }
                    WritePng(preview / (Safe(target.entry + "|" + e.member) + "_prompt_" + std::to_string(r.x) + "_" +
                                        std::to_string(r.y) + ".png"), sheet);
                }
            }
            const bool xbox_kept = with_xbox->rgba == drawn->rgba, playstation_kept = without->rgba == before->rgba;
            CHECK(xbox_kept && playstation_kept && drawn->rgba != before->rgba);
            if (!xbox_kept || !playstation_kept) {
                std::string where;
                for (const auto& [got, want] : {std::pair{&*with_xbox, &*drawn}, std::pair{&*without, &*before}})
                    for (int y = 0; y < r.h; ++y)
                        for (int x = 0; x < r.w; ++x)
                            if (std::memcmp(Px(*got, x, y), Px(*want, x, y), 4) != 0 && where.size() < 200)
                                where += " " + std::to_string(r.x + x) + "," + std::to_string(r.y + y);
                std::printf("  %s|%s t%u (%d,%d %dx%d): Xbox art %s, PlayStation art %s; at%s\n", target.entry.c_str(),
                            e.member.c_str(), e.texture, r.x, r.y, r.w, r.h, xbox_kept ? "kept" : "changed",
                            playstation_kept ? "kept" : "changed", where.c_str());
            }
        }
    }
    CHECK(regions >= 100);
    std::printf("  %zu Xbox button regions checked in both pt-BR installations\n", regions);
}

size_t CountText(const Bytes& data, std::u16string_view text) {
    std::vector<uint8_t> needle;
    for (const char16_t c : text) {
        needle.push_back(uint8_t(c & 0xFF));
        needle.push_back(uint8_t(c >> 8));
    }
    size_t n = 0;
    for (auto it = std::search(data.begin(), data.end(), needle.begin(), needle.end()); it != data.end();
         it = std::search(it + 1, data.end(), needle.begin(), needle.end()))
        ++n;
    return n;
}

// The Portuguese messages the Xbox set renames buttons in (in English): PlayStation names without the Xbox prompts, the
// Xbox ones with them.
void CheckMessageButtonNames(const cfb::prompts::Installation& playstation, const cfb::prompts::Installation& xbox) {
    struct Names {
        const char* archive;
        const char* entry;
        std::vector<std::u16string_view> playstation, xbox;
    };
    const Names messages[] = {
        {"data/Puzzle.cpk", "puzzle/script/p01_01.bf", {u"botão X", u"botão L1", u"botão R1"}, {u"botão A", u"botão LB", u"botão RB"}},
        {"data/keyfree.cpk", "kflounge/message/lgmsg.bmd",
         {u"botão triângulo", u"botão quadrado", u"botão círculo", u"botão OPTIONS", u"botão □", u"botão START", u"pressionar START"},
         {u"botão Y", u"botão B", u"botão Menu", u"pressionar Menu"}},
        {"data/Base.cpk", "makaimura/makaimura.bmd", {u"Aperte X"}, {u"Aperte A"}},
    };
    for (const Names& m : messages) {
        const cfb::prompts::FilePatch* p = PatchOf(playstation, m.archive, m.entry);
        const cfb::prompts::FilePatch* x = PatchOf(xbox, m.archive, m.entry);
        CHECK(p && x);
        if (!p || !x) continue;
        for (const std::u16string_view name : m.playstation) {
            const bool ok = CountText(p->data, name) > 0 && CountText(x->data, name) == 0;
            CHECK(ok);
            if (!ok) std::printf("  %s: a PlayStation name is %s\n", m.entry, CountText(x->data, name) ? "left with the Xbox prompts" : "missing");
        }
        for (const std::u16string_view name : m.xbox) {
            const bool ok = CountText(x->data, name) > 0;
            CHECK(ok);
            if (!ok) std::printf("  %s: an Xbox name is missing with the Xbox prompts\n", m.entry);
        }
    }
}

void TestRealGame(const std::filesystem::path& app0) {
    if (const char* folder = std::getenv("CFB_ARTWORK_RECIPES")) {
        const cfb::artwork::Plan plan = PlanFromFolder(folder);
        CHECK(plan.errors.empty());
        for (const std::string& e : plan.errors) std::printf("  recipe error: %s\n", e.c_str());
        for (const auto& recipe : plan.recipes) {
            cfb::prompts::CpkArchive cpk;
            std::string why;
            CHECK(cpk.Open(app0 / recipe.archive, &why));
            std::optional<Bytes> original = ReadOriginal(app0, recipe.archive, recipe.entry);
            CHECK(original.has_value());
            if (!original) continue;
            Bytes produced = *original;
            std::vector<std::string> log;
            const bool painted = cfb::artwork::Apply(plan, cpk, recipe.archive, recipe.entry, produced, &log);
            for (const std::string& line : log) std::printf("%s\n", line.c_str());
            CHECK(painted);
            if (painted) CheckRecipe(recipe, *original, produced);
        }
        return;
    }
    const cfb::localization::TranslationCatalog catalog =
        cfb::localization::ParseCatalog(cfb::localization::EmbeddedPtBrSheets());
    std::string why;
    const std::optional<cfb::localization::TranslationInstallation> built =
        cfb::localization::BuildPtBrInstallation(catalog, app0, nullptr, &why);
    CHECK(built.has_value());
    if (!built) {
        std::printf("  pt-BR installation: %s\n", why.c_str());
        return;
    }
    const std::optional<cfb::prompts::Pack> pack = cfb::prompts::ParsePack(cfb::prompts::EmbeddedXboxPack(), &why);
    std::optional<cfb::localization::TranslationInstallation> merged;
    if (pack) merged = cfb::localization::BuildPtBrInstallation(catalog, app0, &*pack, &why);
    CHECK(merged.has_value());
    // Model.cpk's recipes are painted into the title scene's overlay, with the piano menu and the title screen.
    const std::optional<cfb::prompts::Installation> title_scene = cfb::exit_game::BuildInstallation(app0, 'P', &why);
    CHECK(title_scene.has_value());
    if (pack && merged) {
        CheckPromptGlyphs(app0, *pack, built->installation, merged->installation);
        CheckMessageButtonNames(built->installation, merged->installation);
    }
    // Per caption: labels found, and each set (not the English) in both installations, the same with either prompts.
    std::vector<std::pair<size_t, size_t>> captions(std::size(kControllerCaptions));
    for (const auto& recipe : cfb::artwork::PtBrPlan().recipes) {
        const bool model = recipe.archive == cfb::artwork::kModelArchive;
        const cfb::prompts::FilePatch* patch =
            model ? (title_scene ? PatchOf(*title_scene, recipe.archive, recipe.entry) : nullptr)
                  : PatchOf(built->installation, recipe.archive, recipe.entry);
        const std::optional<Bytes> original = ReadOriginal(app0, recipe.archive, recipe.entry);
        CHECK(patch && original);
        if (!patch || !original) continue;
        CheckRecipe(recipe, *original, patch->data);
        if (model) {
            CHECK(PatchOf(built->installation, recipe.archive, recipe.entry) == nullptr);
            continue;
        }
        // With the Xbox prompts merged in the same overlay the labels are the same.
        const cfb::prompts::FilePatch* xbox = merged ? PatchOf(merged->installation, recipe.archive, recipe.entry) : nullptr;
        CHECK(xbox != nullptr);
        if (!xbox) continue;
        const std::optional<Bytes> a = cfb::artwork::Payload(patch->data, recipe.member, &why);
        const std::optional<Bytes> b = cfb::artwork::Payload(xbox->data, recipe.member, &why);
        const std::optional<Bytes> e = cfb::artwork::Payload(*original, recipe.member, &why);
        CHECK(a && b && e);
        if (!a || !b || !e) continue;
        for (const auto& label : recipe.labels) {
            const auto ta = cfb::artwork::FindTexture(*a, label.texture, &why), tb = cfb::artwork::FindTexture(*b, label.texture, &why);
            const auto te = cfb::artwork::FindTexture(*e, label.texture, &why);
            CHECK(ta && tb && te);
            if (!ta || !tb || !te) continue;
            const Image ia = cfb::artwork::DecodeLevel(*a, *ta, 0), ib = cfb::artwork::DecodeLevel(*b, *tb, 0);
            const Image ie = cfb::artwork::DecodeLevel(*e, *te, 0);
            // The lettering's area: its cleared rectangles, or the whole sprite.
            size_t differ = 0, english = 0;
            for (const Rect& q : label.clear_rects.empty() ? std::vector<Rect>{label.place.value_or(label.rect)} : label.clear_rects)
                for (int y = q.y; y < q.y + q.h; ++y)
                    for (int x = q.x; x < q.x + q.w; ++x) {
                        differ += std::memcmp(Px(ia, x, y), Px(ib, x, y), 4) != 0;
                        english += std::memcmp(Px(ia, x, y), Px(ie, x, y), 4) != 0;
                    }
            CHECK(differ == 0);
            if (differ) std::printf("  %s %s: %zu pixels differ with the Xbox prompts\n", recipe.entry.c_str(), label.text.c_str(), differ);
            for (size_t i = 0; i < std::size(kControllerCaptions); ++i)
                if (IsRecipe(recipe, kControllerCaptions[i].recipe) && label.text == kControllerCaptions[i].text) {
                    ++captions[i].first;
                    captions[i].second += differ == 0 && english > 0;
                }
        }
    }
    for (size_t i = 0; i < std::size(kControllerCaptions); ++i) {
        const auto [labels, set] = captions[i];
        CHECK(labels > 0 && set == labels);
        if (labels == 0 || set != labels)
            std::printf("  caption %s %s: %zu labels, %zu set in both prompt styles\n", kControllerCaptions[i].recipe,
                        kControllerCaptions[i].text, labels, set);
    }
    std::printf("  %zu button captions checked with both prompt styles\n", std::size(kControllerCaptions));
}

// ---- Glyphs drawn from strokes ----

std::optional<cfb::artwork::Plan> GlyphPlan(const std::string& glyph) {
    const std::string body = R"({"archive": "data/Puzzle.cpk", "entry": "a.spd", "sources": {"E": {"entry": "a.spd", "size": 1, "crc": "0"}},
        "labels": [{"text": "x", "rect": [0, 0, 64, 64], "pieces": [{"glyph": )" + glyph + "}]}]}";
    const cfb::EmbeddedFile file{"glyph.json", reinterpret_cast<const uint8_t*>(body.data()), body.size()};
    cfb::artwork::Plan plan = cfb::artwork::ParsePlan(std::span<const cfb::EmbeddedFile>(&file, 1));
    if (!plan.errors.empty()) return std::nullopt;
    return plan;
}

// Ink rows and columns of a canvas, and the ink count of one row.
struct InkBox {
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
};

InkBox InkOf(const Image& image, int threshold) {
    InkBox b;
    for (int y = 0; y < image.h; ++y)
        for (int x = 0; x < image.w; ++x)
            if (Px(image, x, y)[3] > threshold) {
                b.x0 = std::min(b.x0, x);
                b.y0 = std::min(b.y0, y);
                b.x1 = std::max(b.x1, x);
                b.y1 = std::max(b.y1, y);
            }
    return b;
}

int RowInk(const Image& image, int y, int threshold) {
    int n = 0;
    for (int x = 0; x < image.w; ++x) n += Px(image, x, y)[3] > threshold;
    return n;
}

void TestGlyphRecipes() {
    CHECK(GlyphPlan(R"({"strokes": [{"path": [[0, 0], [0, -40]], "width": 8}]})").has_value());
    CHECK(GlyphPlan(R"({"strokes": [{"arc": [0, -20, 12, 20, 0, 360], "width": [6]}], "rough": 8, "slant": 30})").has_value());
    CHECK(GlyphPlan(R"({"strokes": [{"path": [[0, 0], [10, -40]]}], "along": [[5, 5], [5, 30]], "half": 4})").has_value());
    // A stroke needs two points and a width (or a source stroke's half width); an arc six numbers.
    CHECK(!GlyphPlan(R"({"strokes": [{"path": [[0, 0]], "width": 8}]})"));
    CHECK(!GlyphPlan(R"({"strokes": [{"path": [[0, 0], [0, -40]]}]})"));
    CHECK(!GlyphPlan(R"({"strokes": [{"arc": [0, 0, 5, 5, 0], "width": 4}]})"));
    CHECK(!GlyphPlan(R"({"strokes": [{"path": [[0, 0], [0, -40]], "width": [4, 5, 6]}]})"));
    CHECK(!GlyphPlan(R"({"strokes": []})"));
    // A piece parted by a clip polygon and toned.
    const auto clipped = GlyphPlan(R"({"strokes": [{"path": [[0, 0], [0, -40]], "width": 8}]}, "clip": [[0, 0], [9, 0], [9, 9]], "tone": [800, 20])");
    CHECK(clipped && clipped->recipes[0].labels[0].pieces[0].clip.size() == 3 && clipped->recipes[0].labels[0].pieces[0].tone &&
          clipped->recipes[0].labels[0].pieces[0].tone->first == 800);
    CHECK(!GlyphPlan(R"({"strokes": [{"path": [[0, 0], [0, -40]], "width": 8}]}, "clip": [[0, 0], [9, 0]])"));
    const std::optional<cfb::artwork::Plan> plan = GlyphPlan(R"({"strokes": [{"path": [[0, 0], [0.5, -40]], "width": 8}], "color": [9, 8, 7]})");
    CHECK(plan && plan->recipes.size() == 1 && plan->recipes[0].labels[0].pieces[0].glyph &&
          plan->recipes[0].labels[0].pieces[0].glyph->strokes[0].path[1].first == 0.5);
}

// A drawn glyph stays inside the cell its strokes describe and its strokes keep their width.
void TestDrawnGlyph() {
    const Image blank{4, 4, std::vector<uint8_t>(64, 0)};
    cfb::artwork::Piece::Glyph stem;
    stem.strokes.push_back({{{10, 0}, {10, -40}}, {8}, {}, 0});
    stem.color = std::array<uint8_t, 3>{200, 30, 40};
    std::pair<int, int> origin;
    const Image a = cfb::artwork::DrawGlyph(stem, 0, blank, {255, 255, 255}, &origin);
    const InkBox box = InkOf(a, 127);
    CHECK(box.x0 - origin.first >= 10 - 5 && box.x1 - origin.first <= 10 + 5);
    CHECK(box.y0 - origin.second >= -45 && box.y1 - origin.second <= 5);
    const int width = RowInk(a, origin.second - 20, 127);
    CHECK(width >= 7 && width <= 9);
    CHECK(Px(a, origin.first + 10, origin.second - 20)[0] == 200 && Px(a, origin.first + 10, origin.second - 20)[3] == 255);
    // Rough edges stay within the roughness of the width.
    stem.rough = 15;
    const Image rough = cfb::artwork::DrawGlyph(stem, 0, blank, {255, 255, 255}, &origin);
    bool differs = false;
    for (int y = -36; y <= -4; ++y) {
        const int w = RowInk(rough, origin.second + y, 127);
        CHECK(w >= width - 4 && w <= width + 4);
        differs = differs || w != width;
    }
    CHECK(differs);
    // A slanted ring: its ink inside the ellipse's cell sheared by the slant.
    cfb::artwork::Piece::Glyph ring;
    ring.slant = 0.25;
    ring.strokes.push_back({{}, {6}, {}, 0});
    for (int i = 0; i <= 72; ++i) {
        const double t = i * 3.14159265358979323846 / 36;
        ring.strokes[0].path.emplace_back(14 * std::cos(t), -20 + 20 * std::sin(t));
    }
    const Image o = cfb::artwork::DrawGlyph(ring, 0, blank, {255, 255, 255}, &origin);
    const InkBox ob = InkOf(o, 127);
    CHECK(ob.y0 - origin.second >= -44 && ob.y1 - origin.second <= 4);
    CHECK(ob.x0 - origin.first >= -18 && ob.x1 - origin.first <= 18 + 10 + 1);
    CHECK(Px(o, origin.first + 5, origin.second - 20)[3] == 0); // the counter stays open
}

// A transplanted stroke carries its source stroke's pixels, width and colours, bent along its path.
void TestTransplantedGlyph() {
    Image source{40, 60, std::vector<uint8_t>(40 * 60 * 4, 0)};
    for (int y = 5; y < 55; ++y)
        for (int x = 17; x < 23; ++x) { // a vertical stroke six pixels wide, red to blue down its length
            uint8_t* p = &source.rgba[(size_t(y) * 40 + x) * 4];
            p[0] = uint8_t(250 - y * 4);
            p[1] = 20;
            p[2] = uint8_t(y * 4);
            p[3] = 255;
        }
    cfb::artwork::Piece::Glyph bar;
    bar.strokes.push_back({{{0, -10}, {60, -10}}, {6}, {{19.5, 10}, {19.5, 50}}, 3});
    std::pair<int, int> origin;
    const Image a = cfb::artwork::DrawGlyph(bar, 0, source, {255, 255, 255}, &origin);
    for (const int x : {5, 30, 55}) {
        int n = 0;
        for (int y = 0; y < a.h; ++y) n += Px(a, origin.first + x, y)[3] > 127;
        CHECK(n >= 5 && n <= 7);
    }
    const uint8_t* start = Px(a, origin.first + 2, origin.second - 10);
    const uint8_t* end = Px(a, origin.first + 58, origin.second - 10);
    CHECK(start[3] > 200 && end[3] > 200 && start[0] > end[0] && start[2] < end[2] && start[1] == 20);
    // Twice as wide: the source stroke scaled across.
    bar.strokes[0].width = {12};
    const Image b = cfb::artwork::DrawGlyph(bar, 0, source, {255, 255, 255}, &origin);
    int n = 0;
    for (int y = 0; y < b.h; ++y) n += Px(b, origin.first + 30, y)[3] > 127;
    CHECK(n >= 11 && n <= 13);
}

// ---- Patches ----

std::optional<cfb::artwork::Plan> PatchPlan(const std::string& patches, const std::string& pieces = "") {
    const std::string body = R"({"archive": "data/Base.cpk", "entry": "a.apk", "sources": {"E": {"entry": "a.apk", "size": 1, "crc": "0"}},
        "labels": [{"text": "x", "rect": [0, 0, 64, 64], "clear": "none", "patches": )" + patches + pieces + "}]}";
    const cfb::EmbeddedFile file{"patch.json", reinterpret_cast<const uint8_t*>(body.data()), body.size()};
    cfb::artwork::Plan plan = cfb::artwork::ParsePlan(std::span<const cfb::EmbeddedFile>(&file, 1));
    if (!plan.errors.empty()) return std::nullopt;
    return plan;
}

Image Ground(int w, int h, uint8_t alpha) {
    Image image{w, h, std::vector<uint8_t>(size_t(w) * h * 4, 255)};
    for (size_t i = 3; i < image.rgba.size(); i += 4) image.rgba[i] = alpha;
    return image;
}

void TestPatches() {
    const auto plan = PatchPlan(R"([{"points": [[1, 1], [9, 1], [9, 9]], "grow": 2.5, "feather": 0.7, "fill": [255, 255, 255, 155],
        "blend": "max"}, {"points": [[1, 1], [9, 1], [9, 9]], "center": [100, 50], "scale": 1102, "shift": [1, -2], "blend": "min"}])");
    CHECK(plan && plan->recipes[0].labels[0].pieces.empty() && plan->recipes[0].labels[0].patches.size() == 2);
    if (plan) {
        const cfb::artwork::Patch& p = plan->recipes[0].labels[0].patches[1];
        CHECK(!p.fill && p.scale == 1102 && p.center.first == 100 && p.shift.second == -2 && p.blend == "min");
        CHECK(plan->recipes[0].labels[0].patches[0].grow == 2.5 && plan->recipes[0].labels[0].patches[0].fill->at(3) == 155);
    }
    CHECK(!PatchPlan(R"([])"));                                                             // no letters, no patches
    CHECK(!PatchPlan(R"([{"points": [[1, 1], [9, 1]]}])"));                                 // not a polygon
    CHECK(!PatchPlan(R"([{"points": [[1, 1], [9, 1], [9, 9]], "blend": "over"}])"));         // unknown blend
    CHECK(!PatchPlan(R"([{"points": [[1, 1], [9, 1], [9, 9]], "scale": 20}])"));             // out of range
    CHECK(!PatchPlan(R"([{"points": [[1, 1], [9, 1], [9, 9]], "donor": "nobody"}])"));        // no such donor
    const auto toned = PatchPlan(R"([{"points": [[1, 1], [9, 1], [9, 9]], "tone": [1100, 900, 1000, 5, -3, 0], "flip": "y"}])");
    CHECK(toned && toned->recipes[0].labels[0].patches[0].tone && toned->recipes[0].labels[0].patches[0].tone->at(4) == -3 &&
          toned->recipes[0].labels[0].patches[0].flip_y && !toned->recipes[0].labels[0].patches[0].flip_x);
    CHECK(!PatchPlan(R"([{"points": [[1, 1], [9, 1], [9, 9]], "tone": [1000, 0]}])"));       // a tone is six numbers

    // A fill: the polygon painted, its edge one pixel wide, nothing outside the clip or beyond the edge.
    cfb::artwork::Patch square;
    square.points = {{10, 10}, {30, 10}, {30, 30}, {10, 30}};
    square.fill = std::array<uint8_t, 4>{255, 255, 255, 155};
    square.feather = 0.7;
    Image a = Ground(40, 40, 0);
    cfb::artwork::PaintPatch(a, square, nullptr, {0, 0, 25, 40});
    CHECK(Px(a, 15, 15)[3] == 155 && Px(a, 24, 28)[3] == 155 && Px(a, 25, 15)[3] == 0 && Px(a, 8, 15)[3] == 0);
    CHECK(Px(a, 15, 31)[3] == 0 && Px(a, 15, 8)[3] == 0 && Px(a, 15, 30)[3] > 0 && Px(a, 15, 30)[3] < 155);
    // Grown, its corners round: within the grow along an edge, not at the corner's diagonal beyond it.
    square.grow = 4;
    Image b = Ground(40, 40, 0);
    cfb::artwork::PaintPatch(b, square, nullptr, {0, 0, 40, 40});
    CHECK(Px(b, 20, 32)[3] == 155 && Px(b, 32, 20)[3] == 155 && Px(b, 33, 33)[3] == 0 && Px(b, 20, 35)[3] == 0);
    // max keeps what is more opaque; min what is less.
    square.grow = 0;
    Image c = Ground(40, 40, 200);
    cfb::artwork::PaintPatch(c, square, nullptr, {0, 0, 40, 40});
    square.blend = "max";
    Image d = Ground(40, 40, 200);
    cfb::artwork::PaintPatch(d, square, nullptr, {0, 0, 40, 40});
    square.blend = "min";
    Image e = Ground(40, 40, 100);
    cfb::artwork::PaintPatch(e, square, nullptr, {0, 0, 40, 40});
    CHECK(Px(c, 20, 20)[3] == 155 && Px(d, 20, 20)[3] == 200 && Px(e, 20, 20)[3] == 100);
    // A copy, scaled about a point and moved: the source's dot lands where the mapping sends it.
    Image source = Ground(64, 64, 0);
    for (int y = 20; y < 24; ++y)
        for (int x = 20; x < 24; ++x) source.rgba[(size_t(y) * 64 + x) * 4 + 3] = 255;
    cfb::artwork::Patch copy;
    copy.points = {{0, 0}, {64, 0}, {64, 64}, {0, 64}};
    copy.center = {22, 22};
    copy.scale = 2000;
    copy.shift = {10, 5};
    Image f = Ground(64, 64, 90);
    cfb::artwork::PaintPatch(f, copy, &source, {0, 0, 64, 64});
    CHECK(Px(f, 32, 27)[3] == 255 && Px(f, 29, 24)[3] == 255 && Px(f, 34, 29)[3] == 255);
    CHECK(Px(f, 23, 18)[3] == 0 && Px(f, 40, 35)[3] == 0 && Px(f, 5, 5)[3] == 0);
}

} // namespace

std::optional<cfb::artwork::Plan> LabelPlan(const std::string& fields) {
    const std::string body = R"({"archive": "data/Puzzle.cpk", "entry": "a.spd", "sources": {"E": {"entry": "a.spd", "size": 1, "crc": "0"}},
        "labels": [{"text": "x", "rect": [0, 0, 64, 64], )" + fields + R"(, "pieces": [{"box": [0, 0, 64, 64]}]}]})";
    const cfb::EmbeddedFile file{"label.json", reinterpret_cast<const uint8_t*>(body.data()), body.size()};
    cfb::artwork::Plan plan = cfb::artwork::ParsePlan(std::span<const cfb::EmbeddedFile>(&file, 1));
    if (!plan.errors.empty()) return std::nullopt;
    return plan;
}

void TestSpriteOffsets() {
    const std::optional<cfb::artwork::Plan> plan = LabelPlan(R"("sprite": 3, "offset": [-12, 4], "twins": [13])");
    CHECK(plan && plan->recipes.size() == 1);
    if (plan && plan->recipes.size() == 1) {
        const auto& label = plan->recipes[0].labels.at(0);
        CHECK(label.offset && label.offset->first == -12 && label.offset->second == 4 && label.twins == std::vector<int>{13});
    }
    CHECK(!LabelPlan(R"("offset": [1, 0])"));                            // a plain DDS has no sprite
    CHECK(!LabelPlan(R"("sprite": 3, "twins": [13])"));                  // twins without an offset
    CHECK(!LabelPlan(R"("sprite": 3, "offset": [1, 0], "twins": [3])")); // a sprite is not its own twin
    CHECK(!LabelPlan(R"("sprite": 3, "offset": [900, 0])"));
}

void TestVisibleArea() {
    const std::optional<cfb::artwork::Plan> plan = LabelPlan(R"("visible": [4, 2, 40, 60])");
    CHECK(plan && plan->recipes.size() == 1 && plan->recipes[0].labels.at(0).visible &&
          plan->recipes[0].labels[0].visible->x == 4 && plan->recipes[0].labels[0].visible->w == 40);
    CHECK(!LabelPlan(R"("visible": [40, 0, 40, 64])")); // beyond the rectangle
    CHECK(!LabelPlan(R"("visible": [0, 0, 0, 64])"));
}

int main() {
    TestSpriteOffsets();
    TestVisibleArea();
    TestPatches();
    TestGlyphRecipes();
    TestDrawnGlyph();
    TestTransplantedGlyph();
    TestEmbeddedPlan();
    if (const char* root = std::getenv("CFB_GAME_ROOT"); root && *root) {
        const std::filesystem::path app0 = cfb::PathFromUtf8(root);
        if (std::filesystem::exists(app0 / "data" / "Base.cpk")) TestRealGame(app0);
        else std::printf("CFB_GAME_ROOT has no data/Base.cpk; real-game checks skipped\n");
    } else {
        std::printf("CFB_GAME_ROOT not set; real-game checks skipped\n");
    }
    if (failures) {
        std::printf("%d artwork check(s) failed\n", failures);
        return 1;
    }
    std::printf("artwork text tests passed\n");
    return 0;
}
