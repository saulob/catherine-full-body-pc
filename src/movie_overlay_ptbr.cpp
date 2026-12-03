#include "movie_overlay_ptbr.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include "prompt_archive.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "imstb_truetype.h"
#pragma clang diagnostic pop

namespace cfb::movie_overlay {
namespace {

enum Style : uint16_t {
    Center = 1,
    Right = 2,
    Italic = 4,
    Shadow = 8,
    Bold = 16,
    Flat = 32,   // the whole rectangle becomes the panel colour
    Plate = 64,  // erased from the background seen in earlier frames where it is known
    Keep = 128,  // erase only
    Steady = 256, // English only where keyed in the last frames too (static HUD over a moving scene)
    Sample = 512, // Portuguese as bright as the English is now (dimmed and highlighted states)
    Top = 1024,   // lines from the top instead of centred
    Upright = 2048,  // the font's italic slant undone
    Gradient = 4096, // text colour from the text colour at the top to the panel colour at the bottom
    Outline = 8192,  // dark outline
    Dim = 16384,     // lettering that dims with its light (neon flicker, fades): keyed relative to the quad's levels
    Condensed = 32768, // glyphs narrowed to 80% (the English's condensed face), so they can stand taller
};

struct Item {
    uint16_t first, last;  // display frames, inclusive
    int16_t x, y, w, h;    // at `first` (tracked: in the track's plane); the Portuguese is laid out inside
    int16_t dy;            // 1/1000 px per frame
    uint8_t lo, hi;        // luma range of the English
    uint8_t cu, cv, ctol;  // and its chroma (ctol 0: any)
    uint8_t grow;          // mask growth in px (anti-aliasing, shadows)
    uint8_t ty, tu, tv;    // Portuguese colour
    uint8_t fy, fu, fv;    // panel (Flat), shadow or gradient end colour
    uint8_t px;            // font pixel height (shrunk to fit)
    uint16_t style;
    uint16_t ref;          // English pixels when fully shown (tracked: at the plane's scale); 0: always shown
    int16_t track;         // -1: the rectangle only scrolls by dy
    uint8_t lead;          // line pitch in px; 0: the font's
    uint8_t bright;        // luma from which a pixel is English whatever its chroma; 0: none
    const char* text;
};

// A plane moving through the picture: the picture corners of its rectangle (top-left, top-right, bottom-right,
// bottom-left, 1/8 px) at key frames, linear in between; the picture outside `clip` is never touched.
struct Key {
    uint16_t frame;
    int32_t q[8]; // a plane seen up close reaches far past the picture
};

struct Track {
    int16_t x, y, w, h;
    int16_t clip[4]; // x0, y0, x1, y1; all 0: the whole picture
    uint16_t first_key, key_count;
};

struct MovieRow {
    MovieInfo info;
    const Item* items;
    const Track* tracks;
    const Key* keys;
};

#include "movie_overlay_ptbr_data.inc"

constexpr size_t kHeadBytes = 1u << 20;

// ---------------------------------------------------------------------------------------------------------------
// Font

struct Font {
    std::mutex mutex;
    std::vector<uint8_t> ttf;
    stbtt_fontinfo info{};
    float italic = 0.0f; // tan of the font's own slant
    bool ready = false, tried = false;
};
Font& TheFont() {
    static Font font;
    return font;
}

std::vector<uint32_t> CodePoints(std::string_view text) {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < text.size();) {
        const uint8_t c = uint8_t(text[i]);
        uint32_t cp = c;
        size_t n = 1;
        if (c >= 0xF0) cp = c & 7, n = 4;
        else if (c >= 0xE0) cp = c & 15, n = 3;
        else if (c >= 0xC0) cp = c & 31, n = 2;
        for (size_t k = 1; k < n && i + k < text.size(); ++k) cp = cp << 6 | (uint8_t(text[i + k]) & 63);
        out.push_back(cp);
        i += n;
    }
    return out;
}

struct Layout {
    std::vector<std::vector<uint32_t>> lines;
    float scale = 0, line_height = 0, ascent = 0;
};

float Width(const stbtt_fontinfo& info, float scale, const std::vector<uint32_t>& cps) {
    float w = 0;
    for (size_t i = 0; i < cps.size(); ++i) {
        int advance = 0, bearing = 0;
        stbtt_GetCodepointHMetrics(&info, int(cps[i]), &advance, &bearing);
        w += advance * scale;
        if (i + 1 < cps.size()) w += scale * stbtt_GetCodepointKernAdvance(&info, int(cps[i]), int(cps[i + 1]));
    }
    return w;
}

// Greedy word wrap of each paragraph at `width`; false when a single word is wider.
bool Wrap(const stbtt_fontinfo& info, float scale, const std::vector<uint32_t>& cps, float width,
          std::vector<std::vector<uint32_t>>& lines) {
    lines.clear();
    std::vector<uint32_t> paragraph;
    auto flush = [&]() {
        std::vector<uint32_t> line, word;
        auto place = [&]() -> bool {
            if (word.empty()) return true;
            std::vector<uint32_t> joined = line;
            if (!joined.empty()) joined.push_back(' ');
            joined.insert(joined.end(), word.begin(), word.end());
            if (Width(info, scale, joined) <= width) {
                line = std::move(joined);
            } else {
                if (line.empty() || Width(info, scale, word) > width) return false;
                lines.push_back(line);
                line = word;
            }
            word.clear();
            return true;
        };
        for (uint32_t cp : paragraph) {
            if (cp == ' ') {
                if (!place()) return false;
            } else {
                word.push_back(cp);
            }
        }
        if (!place()) return false;
        lines.push_back(line);
        paragraph.clear();
        return true;
    };
    for (uint32_t cp : cps) {
        if (cp == '\n') {
            if (!flush()) return false;
        } else {
            paragraph.push_back(cp);
        }
    }
    return flush();
}

struct Canvas {
    std::vector<uint8_t> text, outline; // w * h coverage, 0..255
    int top = 0, bottom = 0;            // rows holding text
    int ink[4] = {0, 0, 0, 0};          // x0, y0, x1, y1 (exclusive) of any coverage, outline included
};

// Max of each pixel's neighbourhood, rx across and ry down.
void Dilate(std::vector<uint8_t>& cov, int w, int h, int rx, int ry) {
    std::vector<uint8_t> tmp(cov.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint8_t m = 0;
            for (int k = std::max(0, x - rx); k <= std::min(w - 1, x + rx); ++k) m = std::max(m, cov[size_t(y) * w + k]);
            tmp[size_t(y) * w + x] = m;
        }
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint8_t m = 0;
            for (int k = std::max(0, y - ry); k <= std::min(h - 1, y + ry); ++k) m = std::max(m, tmp[size_t(k) * w + x]);
            cov[size_t(y) * w + x] = m;
        }
}

// The Portuguese coverage for the item's w x h box; empty without a font.
Canvas RenderText(const Item& item) {
    Font& font = TheFont();
    Canvas canvas;
    if (!font.ready || !item.text || !*item.text) return canvas;
    const stbtt_fontinfo& info = font.info;
    const std::vector<uint32_t> cps = CodePoints(item.text);
    const float slant = item.style & Upright ? -font.italic : item.style & Italic ? 0.2f : 0.0f;
    const float lean = std::fabs(slant);
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &gap);
    for (uint32_t cp : cps) { // accented capitals reach above the font's ascent
        int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
        if (stbtt_GetCodepointBox(&info, int(cp), &bx0, &by0, &bx1, &by1)) ascent = std::max(ascent, by1);
    }
    Layout layout;
    const int min_px = std::max(6, item.px * 4 / 10);
    const float bold = item.style & Bold ? 2.0f * std::max(1.0f, float(item.px) / 28.0f) : 0.0f;
    const float narrow = item.style & Condensed ? 0.8f : 1.0f;
    for (int px = item.px; px >= min_px; --px) {
        const float scale = stbtt_ScaleForPixelHeight(&info, float(px));
        const float line_height = item.lead ? float(item.lead) * float(px) / float(item.px)
                                            : float(ascent - descent) * scale;
        const float width = float(item.w) - 2.0f - lean * float(ascent) * scale - bold;
        if (!Wrap(info, scale * narrow, cps, width, layout.lines)) continue;
        layout.scale = scale;
        layout.line_height = line_height;
        layout.ascent = float(ascent) * scale;
        const float total = float(layout.lines.size() - 1) * line_height + float(ascent - descent) * scale;
        if (total <= float(item.h) + 1.0f || px == min_px) break;
    }
    if (layout.scale == 0) { // a word wider than the box even at the smallest size: unwrapped, clipped
        layout.scale = stbtt_ScaleForPixelHeight(&info, float(min_px));
        layout.line_height = item.lead ? float(item.lead) * float(min_px) / float(item.px)
                                       : float(ascent - descent) * layout.scale;
        layout.ascent = float(ascent) * layout.scale;
        layout.lines.assign(1, {});
        for (uint32_t cp : cps) {
            if (cp == '\n') layout.lines.emplace_back();
            else layout.lines.back().push_back(cp);
        }
    }
    std::vector<uint8_t>& cov = canvas.text;
    cov.assign(size_t(item.w) * item.h, 0);
    const float total = float(layout.lines.size() - 1) * layout.line_height + layout.ascent -
                        float(descent) * layout.scale;
    float baseline = (item.style & Top ? 1.0f : (float(item.h) - total) / 2.0f) + layout.ascent;
    std::vector<uint8_t> glyph;
    for (const auto& line : layout.lines) {
        const float line_width = Width(info, layout.scale * narrow, line) + bold;
        float pen = 1.0f + (slant < 0 ? lean * layout.ascent : 0.0f);
        if (item.style & Center) pen = (float(item.w) - line_width) / 2.0f + (slant < 0 ? lean : -lean) * layout.ascent / 2.0f;
        else if (item.style & Right) pen = float(item.w) - 1.0f - line_width - (slant > 0 ? lean * layout.ascent : 0.0f);
        for (size_t i = 0; i < line.size(); ++i) {
            const int cp = int(line[i]);
            int advance = 0, bearing = 0;
            stbtt_GetCodepointHMetrics(&info, cp, &advance, &bearing);
            int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            const float shift = pen - std::floor(pen);
            stbtt_GetCodepointBitmapBoxSubpixel(&info, cp, layout.scale * narrow, layout.scale, shift, 0, &x0, &y0, &x1,
                                                &y1);
            const int gw = x1 - x0, gh = y1 - y0;
            if (gw > 0 && gh > 0) {
                glyph.assign(size_t(gw) * gh, 0);
                stbtt_MakeCodepointBitmapSubpixel(&info, glyph.data(), gw, gh, gw, layout.scale * narrow, layout.scale,
                                                  shift, 0, cp);
                const int ox = int(std::floor(pen)) + x0, oy = int(std::lround(baseline)) + y0;
                for (int gy = 0; gy < gh; ++gy) {
                    const int ty = oy + gy;
                    if (ty < 0 || ty >= item.h) continue;
                    // Shear about the baseline with sub-pixel weights.
                    const float offset = slant * (float(-y0 - gy) - 0.5f);
                    const int whole = int(std::floor(offset));
                    const int frac = int((offset - float(whole)) * 256.0f);
                    for (int gx = -1; gx < gw; ++gx) {
                        const int a = gx >= 0 ? glyph[size_t(gy) * gw + gx] : 0;
                        const int b = gx + 1 < gw ? glyph[size_t(gy) * gw + gx + 1] : 0;
                        const int v = (b * (256 - frac) + a * frac) >> 8;
                        const int tx = ox + gx + 1 + whole;
                        if (!v || tx < 0 || tx >= item.w) continue;
                        uint8_t& c = cov[size_t(ty) * item.w + tx];
                        c = uint8_t(std::max<int>(c, v));
                    }
                }
            }
            pen += float(advance) * layout.scale * narrow;
            if (i + 1 < line.size())
                pen += layout.scale * narrow * stbtt_GetCodepointKernAdvance(&info, cp, int(line[i + 1]));
        }
        baseline += layout.line_height;
    }
    if (item.style & Bold) {
        const int rx = std::max(1, int(std::lround(bold / 2.0f)));
        if (rx == 1) {
            for (int y = 0; y < item.h; ++y)
                for (int x = item.w - 1; x > 0; --x) {
                    uint8_t& c = cov[size_t(y) * item.w + x];
                    c = std::max(c, cov[size_t(y) * item.w + x - 1]);
                }
        } else {
            Dilate(cov, item.w, item.h, rx, rx / 3);
        }
    }
    canvas.top = item.h;
    canvas.bottom = 0;
    for (int y = 0; y < item.h; ++y)
        for (int x = 0; x < item.w; ++x)
            if (cov[size_t(y) * item.w + x] > 64) {
                canvas.top = std::min(canvas.top, y);
                canvas.bottom = std::max(canvas.bottom, y);
                break;
            }
    if (item.style & Outline) {
        canvas.outline = cov;
        const int r = std::max(1, item.px / 40);
        Dilate(canvas.outline, item.w, item.h, r, r);
    }
    const std::vector<uint8_t>& outer = canvas.outline.empty() ? cov : canvas.outline;
    int ink[4] = {item.w, item.h, 0, 0};
    for (int y = 0; y < item.h; ++y)
        for (int x = 0; x < item.w; ++x)
            if (outer[size_t(y) * item.w + x]) {
                ink[0] = std::min(ink[0], x), ink[1] = std::min(ink[1], y);
                ink[2] = std::max(ink[2], x + 1), ink[3] = std::max(ink[3], y + 1);
            }
    std::copy(ink, ink + 4, canvas.ink);
    return canvas;
}

// ---------------------------------------------------------------------------------------------------------------
// Geometry

// Maps the unit square onto the quad (corner order top-left, top-right, bottom-right, bottom-left); row-major 3x3.
void SquareToQuad(const double q[8], double m[9]) {
    const double x0 = q[0], y0 = q[1], x1 = q[2], y1 = q[3], x2 = q[4], y2 = q[5], x3 = q[6], y3 = q[7];
    const double sx = x0 - x1 + x2 - x3, sy = y0 - y1 + y2 - y3;
    double g = 0, h = 0;
    if (std::fabs(sx) > 1e-9 || std::fabs(sy) > 1e-9) {
        const double dx1 = x1 - x2, dx2 = x3 - x2, dy1 = y1 - y2, dy2 = y3 - y2;
        const double den = dx1 * dy2 - dx2 * dy1;
        if (std::fabs(den) > 1e-12) {
            g = (sx * dy2 - dx2 * sy) / den;
            h = (dx1 * sy - sx * dy1) / den;
        }
    }
    m[0] = x1 - x0 + g * x1;
    m[1] = x3 - x0 + h * x3;
    m[2] = x0;
    m[3] = y1 - y0 + g * y1;
    m[4] = y3 - y0 + h * y3;
    m[5] = y0;
    m[6] = g;
    m[7] = h;
    m[8] = 1;
}

void Multiply(const double a[9], const double b[9], double out[9]) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) out[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
}

bool Invert(const double m[9], double out[9]) {
    const double det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) +
                       m[2] * (m[3] * m[7] - m[4] * m[6]);
    if (std::fabs(det) < 1e-12) return false;
    const double k = 1.0 / det;
    out[0] = (m[4] * m[8] - m[5] * m[7]) * k;
    out[1] = (m[2] * m[7] - m[1] * m[8]) * k;
    out[2] = (m[1] * m[5] - m[2] * m[4]) * k;
    out[3] = (m[5] * m[6] - m[3] * m[8]) * k;
    out[4] = (m[0] * m[8] - m[2] * m[6]) * k;
    out[5] = (m[2] * m[3] - m[0] * m[5]) * k;
    out[6] = (m[3] * m[7] - m[4] * m[6]) * k;
    out[7] = (m[1] * m[6] - m[0] * m[7]) * k;
    out[8] = (m[0] * m[4] - m[1] * m[3]) * k;
    return true;
}

struct Geometry {
    Rect rect;              // picture pixels the item may change (unclipped by the picture, clipped by the track)
    bool warped = false;
    double to_canvas[9]{};  // picture -> the item's w x h box
    float quad[8]{};
    double area = 0;        // of the quad, in picture pixels
    double visible = 1;     // share of the quad's bounding box inside the track's clip
};

// Where `item` is at `frame`; false when it is not shown.
bool Locate(const MovieRow& movie, const Item& item, uint32_t frame, Geometry* g) {
    if (frame < item.first || frame > item.last) return false;
    if (item.track < 0) {
        const long long moved = (long long)(frame - item.first) * item.dy;
        const int dy = int(moved >= 0 ? (moved + 500) / 1000 : -((-moved + 500) / 1000));
        g->rect = {item.x, item.y + dy, item.w, item.h};
        return true;
    }
    const Track& track = movie.tracks[item.track];
    const Key* keys = movie.keys + track.first_key;
    const size_t n = track.key_count;
    if (!n || frame < keys[0].frame || frame > keys[n - 1].frame) return false;
    size_t k = 0;
    while (k + 1 < n && keys[k + 1].frame <= frame) ++k;
    double q[8];
    if (k + 1 < n && keys[k].frame != frame) {
        const double t = double(frame - keys[k].frame) / double(keys[k + 1].frame - keys[k].frame);
        for (int i = 0; i < 8; ++i) q[i] = (keys[k].q[i] + (keys[k + 1].q[i] - keys[k].q[i]) * t) / 8.0;
    } else {
        for (int i = 0; i < 8; ++i) q[i] = keys[k].q[i] / 8.0;
    }
    // canvas -> plane -> unit square -> picture
    double square[9], canvas_to_unit[9] = {1.0 / track.w, 0, double(item.x - track.x) / track.w,
                                           0, 1.0 / track.h, double(item.y - track.y) / track.h,
                                           0, 0, 1}, to_picture[9];
    SquareToQuad(q, square);
    Multiply(square, canvas_to_unit, to_picture);
    if (!Invert(to_picture, g->to_canvas)) return false;
    const double cx[4] = {0, double(item.w), double(item.w), 0}, cy[4] = {0, 0, double(item.h), double(item.h)};
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    for (int i = 0; i < 4; ++i) {
        const double wz = to_picture[6] * cx[i] + to_picture[7] * cy[i] + to_picture[8];
        if (wz <= 1e-9) return false;
        const double px = (to_picture[0] * cx[i] + to_picture[1] * cy[i] + to_picture[2]) / wz;
        const double py = (to_picture[3] * cx[i] + to_picture[4] * cy[i] + to_picture[5]) / wz;
        g->quad[i * 2] = float(px);
        g->quad[i * 2 + 1] = float(py);
        x0 = std::min(x0, px), y0 = std::min(y0, py), x1 = std::max(x1, px), y1 = std::max(y1, py);
    }
    double area = 0;
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) % 4;
        area += double(g->quad[i * 2]) * g->quad[j * 2 + 1] - double(g->quad[j * 2]) * g->quad[i * 2 + 1];
    }
    g->area = std::fabs(area) / 2;
    Rect r{int(std::floor(x0)) - 1, int(std::floor(y0)) - 1, 0, 0};
    r.w = int(std::ceil(x1)) + 1 - r.x;
    r.h = int(std::ceil(y1)) + 1 - r.y;
    const int full = r.w * r.h;
    if (track.clip[2] > track.clip[0]) {
        const int cx0 = std::max(r.x, int(track.clip[0])), cy0 = std::max(r.y, int(track.clip[1]));
        const int cx1 = std::min(r.x + r.w, int(track.clip[2])), cy1 = std::min(r.y + r.h, int(track.clip[3]));
        if (cx1 <= cx0 || cy1 <= cy0) return false;
        r = {cx0, cy0, cx1 - cx0, cy1 - cy0};
    }
    g->visible = full > 0 ? double(r.w * r.h) / full : 0;
    g->rect = r;
    g->warped = true;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Erasing

bool KeyedFrom(const Item& item, int lo, uint8_t l, uint8_t u, uint8_t v) {
    if (l < lo || l > item.hi) return false;
    if (item.bright && l >= item.bright) return true;
    return !item.ctol || std::abs(int(u) - item.cu) + std::abs(int(v) - item.cv) <= item.ctol;
}

bool Keyed(const Item& item, uint8_t l, uint8_t u, uint8_t v) { return KeyedFrom(item, item.lo, l, u, v); }

// Dim items whose English keys below 70% of `ref`: the luma from which a pixel is English this frame. The quad's
// background is its darkest fifth, the lettering the luma of its ref/2-th brightest pixel in the key's hue; the key
// drops to a third of the way between them. Lettering whose brightest tenth is still well lit is only partly hidden
// (something passes in front), not dimmed, and lettering too faint to tell from its background is left to the usual
// key: both return the item's own `lo`.
constexpr int kDimContrast = 10;
int DimKeyLuma(const Item& item, const int all[256], const int hue[256], int pixels, int ref) {
    int peak = 255;
    for (int seen = 0; peak > 0 && (seen += hue[peak]) * 10 < ref;) --peak;
    if (peak * 2 >= item.lo + 255) return item.lo;
    int bg = 0;
    for (int seen = 0; bg < 255 && (seen += all[bg]) * 5 < pixels;) ++bg;
    int level = 255;
    for (int seen = 0; level > 0 && (seen += hue[level]) * 2 < ref;) --level;
    if (level - bg < kDimContrast) return item.lo;
    return std::min<int>(item.lo, bg + (level - bg) * 35 / 100);
}

// Fills the unknown samples of a w x h window (channels interleaved) by blending the linear interpolations between the
// nearest known samples along the row and along the column, the shorter gap weighing more; samples around the window
// are known.
void InpaintWindow(uint8_t* base, size_t stride, int channels, int x0, int y0, int w, int h, int limit_w, int limit_h,
                   std::vector<uint8_t>& unknown);

// Works on the bounding box of the unknown samples only.
void Inpaint(uint8_t* base, size_t stride, int channels, int x0, int y0, int w, int h, int limit_w, int limit_h,
             std::vector<uint8_t>& unknown) {
    int bx0 = w, by0 = h, bx1 = -1, by1 = -1;
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = &unknown[size_t(y) * w];
        const void* any = std::memchr(row, 1, size_t(w));
        if (!any) continue;
        int first = int(static_cast<const uint8_t*>(any) - row), last = w - 1;
        while (!row[last]) --last;
        bx0 = std::min(bx0, first), bx1 = std::max(bx1, last), by0 = std::min(by0, y), by1 = std::max(by1, y);
    }
    if (bx1 < 0) return;
    if (bx0 == 0 && by0 == 0 && bx1 == w - 1 && by1 == h - 1) {
        InpaintWindow(base, stride, channels, x0, y0, w, h, limit_w, limit_h, unknown);
        return;
    }
    const int sw = bx1 - bx0 + 1, sh = by1 - by0 + 1;
    std::vector<uint8_t> sub(size_t(sw) * sh);
    for (int y = 0; y < sh; ++y) std::memcpy(&sub[size_t(y) * sw], &unknown[size_t(by0 + y) * w + bx0], size_t(sw));
    InpaintWindow(base, stride, channels, x0 + bx0, y0 + by0, sw, sh, limit_w, limit_h, sub);
    for (int y = 0; y < sh; ++y) std::memcpy(&unknown[size_t(by0 + y) * w + bx0], &sub[size_t(y) * sw], size_t(sw));
}

void InpaintWindow(uint8_t* base, size_t stride, int channels, int x0, int y0, int w, int h, int limit_w, int limit_h,
                   std::vector<uint8_t>& unknown) {
    auto at =[&](int x, int y) { return base + size_t(y0 + y) * stride + size_t(x0 + x) * channels; };
    auto known = [&](int x, int y) {
        const int ax = x0 + x, ay = y0 + y;
        if (ax < 0 || ay < 0 || ax >= limit_w || ay >= limit_h) return false;
        return x < 0 || y < 0 || x >= w || y >= h || !unknown[size_t(y) * w + x];
    };
    const size_t n = size_t(w) * h;
    std::vector<uint8_t> value(n * 2 * channels, 0);
    std::vector<uint16_t> gap(n * 2, 0);
    for (int pass = 0; pass < 2; ++pass) {
        const int lines = pass ? w : h, span = pass ? h : w;
        for (int line = 0; line < lines; ++line) {
            auto cell = [&](int i) { return pass ? std::pair{line, i} : std::pair{i, line}; };
            for (int i = 0; i < span;) {
                auto [cx, cy] = cell(i);
                if (!unknown[size_t(cy) * w + cx]) {
                    ++i;
                    continue;
                }
                const int a = i;
                while (i < span) {
                    auto [ux, uy] = cell(i);
                    if (!unknown[size_t(uy) * w + ux]) break;
                    ++i;
                }
                auto [lx, ly] = cell(a - 1);
                auto [rx, ry] = cell(i);
                const bool has_l = known(lx, ly), has_r = known(rx, ry);
                if (!has_l && !has_r) continue;
                const uint8_t* l = has_l ? at(lx, ly) : at(rx, ry);
                const uint8_t* r = has_r ? at(rx, ry) : l;
                const int len = i - a + 1;
                for (int k = a; k < i; ++k) {
                    auto [kx, ky] = cell(k);
                    const size_t slot = (size_t(ky) * w + kx) * 2 + pass;
                    gap[slot] = uint16_t(len);
                    for (int c = 0; c < channels; ++c)
                        value[slot * channels + c] = uint8_t(l[c] + (r[c] - l[c]) * (k - a + 1) / len);
                }
            }
        }
    }
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t k = size_t(y) * w + x;
            if (!unknown[k]) continue;
            const int gh = gap[k * 2], gv = gap[k * 2 + 1];
            if (!gh && !gv) continue;
            uint8_t* p = at(x, y);
            for (int c = 0; c < channels; ++c) {
                const int vh = value[(k * 2) * channels + c], vv = value[(k * 2 + 1) * channels + c];
                p[c] = uint8_t(!gv ? vh : !gh ? vv : (vh * gv + vv * gh) / (gh + gv));
            }
            unknown[k] = 0;
        }
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------

size_t MovieCount() { return std::size(kMovies); }
const MovieInfo& Movie(size_t index) { return kMovies[index].info; }

std::string_view ItemText(size_t movie, size_t item) {
    const char* text = kMovies[movie].items[item].text;
    return text ? text : "";
}

Rect ItemRect(size_t movie, size_t index, uint32_t frame) {
    Geometry g;
    return Locate(kMovies[movie], kMovies[movie].items[index], frame, &g) ? g.rect : Rect{};
}

bool ItemQuad(size_t movie, size_t index, uint32_t frame, float quad[8]) {
    Geometry g;
    if (!Locate(kMovies[movie], kMovies[movie].items[index], frame, &g) || !g.warped) return false;
    std::copy(g.quad, g.quad + 8, quad);
    return true;
}

bool ItemKeyed(size_t movie, size_t item, uint8_t luma, uint8_t u, uint8_t v) {
    return Keyed(kMovies[movie].items[item], luma, u, v);
}

bool ItemSteady(size_t movie, size_t item) { return kMovies[movie].items[item].style & (Steady | Flat); }

int MovieOf(std::string_view guest) {
    std::string path(guest);
    for (char& c : path) c = c == '\\' ? '/' : char(std::tolower(uint8_t(c)));
    for (size_t i = 0; i < std::size(kMovies); ++i) {
        const std::string_view name = kMovies[i].info.name;
        if (path.size() < name.size() || path.compare(path.size() - name.size(), name.size(), name)) continue;
        if (path.size() == name.size() || path[path.size() - name.size() - 1] == '/') return int(i);
    }
    return -1;
}

uint32_t HeadCrc(const std::filesystem::path& file, uint64_t* size) {
    *size = 0;
    std::error_code ec;
    const uintmax_t length = std::filesystem::file_size(file, ec);
    if (ec) return 0;
    std::ifstream in(file, std::ios::binary);
    std::vector<uint8_t> head(size_t(std::min<uintmax_t>(length, kHeadBytes)));
    if (!in.read(reinterpret_cast<char*>(head.data()), std::streamsize(head.size()))) return 0;
    *size = length;
    return cfb::prompts::Crc32(head);
}

bool Verify(size_t movie, const std::filesystem::path& file) {
    uint64_t size = 0;
    const uint32_t crc = HeadCrc(file, &size);
    return size == kMovies[movie].info.size && crc == kMovies[movie].info.head_crc;
}

bool LoadFont(const std::filesystem::path& app0) {
    Font& font = TheFont();
    std::lock_guard lock(font.mutex);
    if (font.tried) return font.ready;
    font.tried = true;
    cfb::prompts::CpkArchive base;
    std::string why;
    if (!base.Open(app0 / "data" / "Base.cpk", &why)) return false;
    const cfb::prompts::CpkEntry* entry = base.Find("font/Catherine.ttf");
    if (!entry) return false;
    auto bytes = base.Read(*entry, 8u << 20, &why);
    if (!bytes) return false;
    font.ttf = std::move(*bytes);
    const int start = stbtt_GetFontOffsetForIndex(font.ttf.data(), 0);
    font.ready = stbtt_InitFont(&font.info, font.ttf.data(), start) != 0;
    if (font.ready) {
        const stbtt_uint32 post = stbtt__find_table(font.ttf.data(), stbtt_uint32(start), "post");
        if (post && post + 8 <= font.ttf.size())
            font.italic = float(std::tan(-double(ttLONG(font.ttf.data() + post + 4)) / 65536.0 * 3.14159265358979 / 180.0));
    }
    return font.ready;
}

bool FontReady() {
    Font& font = TheFont();
    std::lock_guard lock(font.mutex);
    return font.ready;
}

// The Portuguese of every item, rendered once per movie (when its file opens, off the decoding path).
struct Texts {
    std::mutex mutex;
    std::vector<std::vector<Canvas>> canvases; // per movie; empty until prepared
};
Texts& TheTexts() {
    static Texts texts;
    return texts;
}

const std::vector<Canvas>& Prepared(size_t movie) {
    Texts& t = TheTexts();
    std::lock_guard lock(t.mutex);
    if (t.canvases.size() != MovieCount()) t.canvases.resize(MovieCount());
    std::vector<Canvas>& out = t.canvases[movie];
    if (out.empty() && FontReady()) {
        out.reserve(kMovies[movie].info.item_count);
        for (size_t i = 0; i < kMovies[movie].info.item_count; ++i) out.push_back(RenderText(kMovies[movie].items[i]));
    }
    return out;
}

void PrepareText(size_t movie) { Prepared(movie); }

struct Painter::State {
    size_t movie = 0;
    const std::vector<Canvas>* text = nullptr;
    uint32_t plate_w = 0, plate_h = 0;
    std::vector<uint8_t> plate_luma, plate_chroma;
    std::vector<uint32_t> plate_seen; // per luma pixel: frame + 1 when last seen as background
    std::vector<std::vector<uint8_t>> history; // per Steady item, w * h
    std::vector<uint8_t> mask, unknown, feed, grown, chroma_unknown;
    std::vector<float> canvas_xy; // warped items: per pixel of the rectangle, its canvas position
    std::vector<int> runs, span;
};

Painter::Painter(size_t movie) : state_(std::make_unique<State>()) {
    state_->movie = movie;
    state_->history.resize(kMovies[movie].info.item_count);
}

Painter::~Painter() = default;

void Painter::Paint(uint32_t frame, const Picture& pic, std::vector<ItemReport>* report) {
    State& s = *state_;
    const MovieRow& movie = kMovies[s.movie];
    const int W = int(pic.width), H = int(pic.height);
    const size_t stride = pic.pitch;
    constexpr uint32_t kPlateAge = 900;
    for (size_t index = 0; index < movie.info.item_count; ++index) {
        const Item& item = movie.items[index];
        Geometry geo;
        if (!Locate(movie, item, frame, &geo)) continue;
        const Rect full = geo.rect;
        const int x0 = std::max(0, full.x), y0 = std::max(0, full.y);
        const int x1 = std::min(W, full.x + full.w), y1 = std::min(H, full.y + full.h);
        if (x1 - x0 < 2 || y1 - y0 < 2) continue;
        const int w = x1 - x0, h = y1 - y0;
        ItemReport line;
        line.item = index;
        line.rect = {x0, y0, w, h};

        // Warped items: each pixel's position in the item's box, and whether it is inside it.
        // Per row, the columns the quad (grown a little) covers; the rest of the rectangle is never looked at.
        s.span.assign(size_t(h) * 2, 0);
        for (int y = 0; y < h; ++y) s.span[size_t(y) * 2 + 1] = w;
        if (geo.warped) {
            const float* q = geo.quad;
            const float margin = 3.0f + item.grow;
            for (int y = 0; y < h; ++y) {
                float lo = 1e9f, hi = -1e9f;
                for (const float yc : {float(y0 + y) - margin, float(y0 + y) + 1.0f + margin}) {
                    for (int i = 0; i < 4; ++i) {
                        const float ax = q[i * 2], ay = q[i * 2 + 1], bx = q[(i + 1) % 4 * 2], by = q[(i + 1) % 4 * 2 + 1];
                        if ((yc < std::min(ay, by)) || (yc > std::max(ay, by))) continue;
                        const float x = ay == by ? std::min(ax, bx) : ax + (bx - ax) * (yc - ay) / (by - ay);
                        lo = std::min(lo, ay == by ? std::min(ax, bx) : x), hi = std::max(hi, ay == by ? std::max(ax, bx) : x);
                    }
                }
                for (int i = 0; i < 4; ++i) // corners inside the band
                    if (q[i * 2 + 1] >= float(y0 + y) - margin && q[i * 2 + 1] <= float(y0 + y) + 1.0f + margin)
                        lo = std::min(lo, q[i * 2]), hi = std::max(hi, q[i * 2]);
                const int a = hi < lo ? w : std::clamp(int(std::floor(lo - margin)) - x0, 0, w);
                const int b = hi < lo ? w : std::clamp(int(std::ceil(hi + margin)) - x0 + 1, 0, w);
                s.span[size_t(y) * 2] = a;
                s.span[size_t(y) * 2 + 1] = std::max(a, b);
            }
            s.canvas_xy.assign(size_t(w) * h * 2, -1e6f);
            const double* m = geo.to_canvas;
            for (int y = 0; y < h; ++y)
                for (int x = s.span[size_t(y) * 2]; x < s.span[size_t(y) * 2 + 1]; ++x) {
                    const double fx = x0 + x + 0.5, fy = y0 + y + 0.5;
                    const double wz = m[6] * fx + m[7] * fy + m[8];
                    float* out = &s.canvas_xy[(size_t(y) * w + x) * 2];
                    out[0] = float((m[0] * fx + m[1] * fy + m[2]) / wz);
                    out[1] = float((m[3] * fx + m[4] * fy + m[5]) / wz);
                }
        }
        auto inside = [&](int x, int y) { // relative to x0, y0
            if (!geo.warped) return true;
            const float* c = &s.canvas_xy[(size_t(y) * w + x) * 2];
            return c[0] >= -1.0f && c[1] >= -1.0f && c[0] <= item.w + 1.0f && c[1] <= item.h + 1.0f;
        };

        if (item.style & Plate && !geo.warped) {
            if (s.plate_w != pic.width || s.plate_h != pic.height) {
                s.plate_w = pic.width;
                s.plate_h = pic.height;
                s.plate_luma.assign(size_t(W) * H, 0);
                s.plate_chroma.assign(size_t(W) * (H / 2), 0);
                s.plate_seen.assign(size_t(W) * H, 0);
            }
            // The rows the heading is about to cover, and its own background, as seen now.
            const int fy0 = std::max(0, y0 - 48), fy1 = std::min(H, y1 + 8), fw = w, fh = fy1 - fy0, g = item.grow;
            // Text (bright or keyed) grown by `grow` with two separable passes; the rest is background.
            s.feed.assign(size_t(fw) * fh, 0);
            for (int y = 0; y < fh; ++y)
                for (int x = 0; x < fw; ++x) {
                    const int ax = x0 + x, ay = fy0 + y;
                    const uint8_t l = pic.luma[size_t(ay) * stride + ax];
                    const uint8_t* uv = pic.chroma + size_t(ay / 2) * stride + size_t(ax / 2) * 2;
                    s.feed[size_t(y) * fw + x] = l >= item.fy || Keyed(item, l, uv[0], uv[1]);
                }
            s.grown.assign(size_t(fw) * fh, 0);
            for (int y = 0; y < fh; ++y) {
                const uint8_t* in = &s.feed[size_t(y) * fw];
                int run = 0;
                for (int x = 0; x < fw + g; ++x) {
                    if (x < fw) run += in[x];
                    if (x - 2 * g - 1 >= 0) run -= in[x - 2 * g - 1];
                    if (x - g >= 0 && x - g < fw) s.grown[size_t(y) * fw + x - g] = run > 0;
                }
            }
            for (int x = 0; x < fw; ++x) {
                int run = 0;
                for (int y = 0; y < fh + g; ++y) {
                    if (y < fh) run += s.grown[size_t(y) * fw + x] & 1;
                    if (y - 2 * g - 1 >= 0) run -= s.grown[size_t(y - 2 * g - 1) * fw + x] & 1;
                    if (y - g >= 0 && y - g < fh) s.grown[size_t(y - g) * fw + x] |= uint8_t(run > 0) << 1;
                }
            }
            for (int y = fy0; y < fy1; ++y)
                for (int x = x0; x < x1; ++x) {
                    if (s.grown[size_t(y - fy0) * fw + x - x0] & 2) continue;
                    const uint8_t l = pic.luma[size_t(y) * stride + x];
                    const uint8_t* uv = pic.chroma + size_t(y / 2) * stride + size_t(x / 2) * 2;
                    s.plate_luma[size_t(y) * W + x] = l;
                    s.plate_chroma[size_t(y / 2) * W + (x & ~1)] = uv[0];
                    s.plate_chroma[size_t(y / 2) * W + (x & ~1) + 1] = uv[1];
                    s.plate_seen[size_t(y) * W + x] = frame + 1;
                }
        }

        s.mask.assign(size_t(w) * h, 0);
        std::vector<uint8_t>* history = nullptr;
        if (item.style & Steady) { // tracked Steady items keep a fixed quad
            history = &s.history[index];
            if (history->size() != size_t(w) * h) history->assign(size_t(w) * h, 0);
        }
        int histogram[256] = {};
        const bool dim = item.style & Dim; // Steady items too: a fade dims a fixed HUD as well
        int all[256] = {}, hue[256] = {}, pixels = 0;
        for (int y = 0; y < h; ++y)
            for (int x = s.span[size_t(y) * 2]; x < s.span[size_t(y) * 2 + 1]; ++x) {
                const int ax = x0 + x, ay = y0 + y;
                const uint8_t l = pic.luma[size_t(ay) * stride + ax];
                const uint8_t* uv = pic.chroma + size_t(ay / 2) * stride + size_t(ax / 2) * 2;
                const bool in = inside(x, y);
                if (dim && in) {
                    ++all[l];
                    ++pixels;
                    hue[l] += KeyedFrom(item, 0, l, uv[0], uv[1]);
                }
                bool on = in && Keyed(item, l, uv[0], uv[1]);
                if (history) {
                    uint8_t& hits = (*history)[size_t(y) * w + x];
                    hits = on ? uint8_t(std::min(255, hits + 64)) : uint8_t(hits / 2);
                    on = on && (hits >= 192 || frame < item.first + 6u); // no English while the history fills
                }
                if (on) {
                    s.mask[size_t(y) * w + x] = 1;
                    ++histogram[l];
                    ++line.english;
                }
            }
        int ref = 0;
        if (item.ref && geo.warped) // only the part of the quad inside the picture can show English
            ref = std::max(1, int(double(item.ref) * geo.area * geo.visible * (double(w) * h) /
                                  (double(full.w) * full.h * item.w * item.h)));
        else if (item.ref)
            ref = std::max(1, int(item.ref) * h / item.h);
        if (dim && ref && line.english * 10 < ref * 7) {
            const int lo = DimKeyLuma(item, all, hue, pixels, ref);
            if (lo < item.lo) {
                line.english = 0;
                std::fill(std::begin(histogram), std::end(histogram), 0);
                std::fill(s.mask.begin(), s.mask.end(), uint8_t(0));
                for (int y = 0; y < h; ++y)
                    for (int x = s.span[size_t(y) * 2]; x < s.span[size_t(y) * 2 + 1]; ++x) {
                        const int ax = x0 + x, ay = y0 + y;
                        const uint8_t l = pic.luma[size_t(ay) * stride + ax];
                        const uint8_t* uv = pic.chroma + size_t(ay / 2) * stride + size_t(ax / 2) * 2;
                        if (!KeyedFrom(item, lo, l, uv[0], uv[1]) || !inside(x, y)) continue;
                        s.mask[size_t(y) * w + x] = 1;
                        ++histogram[l];
                        ++line.english;
                    }
            }
        }
        uint8_t text_luma = item.ty;
        if (item.style & Sample && line.english) { // the strongest tenth of the English: its lightest, or darkest
            int seen = 0, at = 255;
            if (item.ty >= 128) {
                while (at > 0 && (seen += histogram[at]) * 10 < line.english) --at;
            } else {
                at = 0;
                while (at < 255 && (seen += histogram[at]) * 10 < line.english) ++at;
            }
            text_luma = uint8_t(at);
        }
        uint8_t text_u = item.tu, text_v = item.tv;
        float clip_u0 = -1e9f, clip_u1 = 1e9f;
        if (dim && geo.warped && line.english) {
            // The Portuguese takes the hue of the English's strongest part (unlit neon is tinted, lit neon white), and
            // only the stretch of the box where English is still seen: the rest is hidden behind something passing in
            // front or outside the picture, and the Portuguese hides the same way.
            std::vector<int>& along = s.runs;
            along.assign(size_t(item.w) + 1, 0);
            long long su = 0, sv = 0, strong = 0;
            for (int y = 0; y < h; ++y)
                for (int x = s.span[size_t(y) * 2]; x < s.span[size_t(y) * 2 + 1]; ++x) {
                    if (!s.mask[size_t(y) * w + x]) continue;
                    const int ax = x0 + x, ay = y0 + y;
                    ++along[size_t(std::clamp(int(s.canvas_xy[(size_t(y) * w + x) * 2]), 0, int(item.w)))];
                    if (pic.luma[size_t(ay) * stride + ax] < text_luma) continue;
                    const uint8_t* uv = pic.chroma + size_t(ay / 2) * stride + size_t(ax / 2) * 2;
                    su += uv[0], sv += uv[1], ++strong;
                }
            if (strong) text_u = uint8_t(su / strong), text_v = uint8_t(sv / strong);
            int u0 = 0, u1 = item.w;
            for (int seen = 0; u0 < item.w && (seen += along[size_t(u0)]) * 100 < line.english;) ++u0;
            for (int seen = 0; u1 > 0 && (seen += along[size_t(u1)]) * 100 < line.english;) --u1;
            const int pad = item.h / 3;
            if ((u1 - u0) * 10 < item.w * 9 && ref) {
                clip_u0 = float(u0 - pad), clip_u1 = float(u1 + pad);
                const int seen = std::min<int>(item.w, u1 + pad) - std::max(0, u0 - pad);
                ref = std::max(1, int((long long)ref * std::max(1, seen) / item.w));
            }
        }
        if (ref && line.english * 8 < ref) {
            if (report) report->push_back(line);
            continue;
        }
        line.alpha = ref ? std::min(256, line.english * 256 * 10 / (ref * 7)) : 256;

        if (item.style & Flat) {
            for (int y = y0; y < y1; ++y) std::memset(pic.luma + size_t(y) * stride + x0, item.fy, size_t(w));
            for (int cy = (y0 + 1) / 2; cy < y1 / 2; ++cy)
                for (int cx = (x0 + 1) / 2; cx < x1 / 2; ++cx) {
                    uint8_t* uv = pic.chroma + size_t(cy) * stride + size_t(cx) * 2;
                    uv[0] = item.fu;
                    uv[1] = item.fv;
                }
            line.erased = w * h;
        } else {
            // Grow the mask, then take each pixel from the background plate or from its neighbours.
            // The mask grown by `grow` (a square), with two separable running windows.
            const int g = item.grow;
            s.grown.assign(size_t(w) * h, 0);
            for (int y = 0; y < h; ++y) {
                const uint8_t* in = &s.mask[size_t(y) * w];
                uint8_t* out = &s.grown[size_t(y) * w];
                int run = 0;
                for (int x = 0; x < w + g; ++x) {
                    if (x < w) run += in[x];
                    if (x - 2 * g - 1 >= 0) run -= in[x - 2 * g - 1];
                    if (x - g >= 0 && x - g < w) out[x - g] = run > 0;
                }
            }
            s.unknown.assign(size_t(w) * h, 0);
            std::vector<int>& runs = s.runs;
            runs.assign(size_t(w), 0);
            for (int y = 0; y < h + g; ++y) {
                if (y < h)
                    for (int x = 0; x < w; ++x) runs[x] += s.grown[size_t(y) * w + x];
                if (y - 2 * g - 1 >= 0)
                    for (int x = 0; x < w; ++x) runs[x] -= s.grown[size_t(y - 2 * g - 1) * w + x];
                if (y - g >= 0 && y - g < h)
                    for (int x = 0; x < w; ++x) s.unknown[size_t(y - g) * w + x] = runs[x] > 0;
            }
            s.chroma_unknown.assign(size_t(w / 2 + 1) * (h / 2 + 1), 0);
            std::vector<uint8_t>& chroma_unknown = s.chroma_unknown;
            const int cx0 = (x0 + 1) / 2, cy0 = (y0 + 1) / 2, cx1 = x1 / 2, cy1 = y1 / 2;
            const int cw = cx1 - cx0, ch = cy1 - cy0;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    if (!s.unknown[size_t(y) * w + x]) continue;
                    ++line.erased;
                    const int cx = (x0 + x) / 2 - cx0, cy = (y0 + y) / 2 - cy0;
                    if (cx >= 0 && cy >= 0 && cx < cw && cy < ch) chroma_unknown[size_t(cy) * cw + cx] = 1;
                }
            if (item.style & Plate && !geo.warped) {
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) {
                        const size_t at = size_t(y0 + y) * W + x0 + x;
                        if (!s.unknown[size_t(y) * w + x] || !s.plate_seen[at] || frame + 1 - s.plate_seen[at] > kPlateAge)
                            continue;
                        pic.luma[size_t(y0 + y) * stride + x0 + x] = s.plate_luma[at];
                        s.unknown[size_t(y) * w + x] = 0;
                    }
                for (int cy = 0; cy < ch; ++cy)
                    for (int cx = 0; cx < cw; ++cx) {
                        const int lx = (cx0 + cx) * 2, ly = (cy0 + cy) * 2;
                        const size_t at = size_t(ly) * W + lx;
                        if (!chroma_unknown[size_t(cy) * cw + cx] || !s.plate_seen[at] || frame + 1 - s.plate_seen[at] > kPlateAge)
                            continue;
                        uint8_t* uv = pic.chroma + size_t(cy0 + cy) * stride + size_t(cx0 + cx) * 2;
                        uv[0] = s.plate_chroma[size_t(cy0 + cy) * W + lx];
                        uv[1] = s.plate_chroma[size_t(cy0 + cy) * W + lx + 1];
                        chroma_unknown[size_t(cy) * cw + cx] = 0;
                    }
            }
            Inpaint(pic.luma, stride, 1, x0, y0, w, h, W, H, s.unknown);
            if (cw > 0 && ch > 0) {
                chroma_unknown.resize(size_t(cw) * ch);
                Inpaint(pic.chroma, stride, 2, cx0, cy0, cw, ch, W / 2, H / 2, chroma_unknown);
            }
        }

        if (!(item.style & Keep)) {
            if (!s.text || s.text->size() != movie.info.item_count) {
                s.text = &Prepared(s.movie);
                if (s.text->size() != movie.info.item_count) s.text = nullptr;
            }
            static const Canvas kNone;
            const Canvas& canvas = s.text ? (*s.text)[index] : kNone;
            if (!canvas.text.empty()) {
                const int ox = full.x, oy = full.y;
                // Coverage of a plane (text or outline) under picture pixel (ax, ay).
                auto sample = [&](const std::vector<uint8_t>& plane, int ax, int ay) -> int {
                    if (!geo.warped) {
                        const int tx = ax - ox, ty = ay - oy;
                        if (tx < 0 || ty < 0 || tx >= item.w || ty >= item.h) return 0;
                        return plane[size_t(ty) * item.w + tx];
                    }
                    const int rx = ax - x0, ry = ay - y0;
                    if (rx < 0 || ry < 0 || rx >= w || ry >= h) return 0;
                    const float* c = &s.canvas_xy[(size_t(ry) * w + rx) * 2];
                    const float u = c[0] - 0.5f, v = c[1] - 0.5f;
                    if (u <= -1.0f || v <= -1.0f || u >= float(item.w) || v >= float(item.h)) return 0;
                    if (u < clip_u0 || u > clip_u1) return 0;
                    const int iu = int(std::floor(u)), iv = int(std::floor(v));
                    const float fu = u - float(iu), fv = v - float(iv);
                    auto at = [&](int px, int py) -> float {
                        return px < 0 || py < 0 || px >= item.w || py >= item.h ? 0.0f : float(plane[size_t(py) * item.w + px]);
                    };
                    const float top = at(iu, iv) + (at(iu + 1, iv) - at(iu, iv)) * fu;
                    const float bottom = at(iu, iv + 1) + (at(iu + 1, iv + 1) - at(iu, iv + 1)) * fu;
                    return int(top + (bottom - top) * fv + 0.5f);
                };
                auto coverage = [&](int ax, int ay) { return sample(canvas.text, ax, ay); };
                auto canvas_row = [&](int ax, int ay) -> float {
                    if (!geo.warped) return float(ay - oy);
                    const int rx = std::clamp(ax - x0, 0, w - 1), ry = std::clamp(ay - y0, 0, h - 1);
                    return s.canvas_xy[(size_t(ry) * w + rx) * 2 + 1];
                };
                // Text colour at a picture pixel (gradient from the top to the bottom of the text).
                const float span = float(std::max(1, canvas.bottom - canvas.top));
                const int sample_scale = item.style & Sample ? int(text_luma) * 256 / std::max(1, int(item.ty)) : 256;
                auto colour = [&](int ax, int ay, int channel) -> int {
                    const int top = channel == 0 ? (item.style & Sample ? text_luma : item.ty) : channel == 1 ? text_u : text_v;
                    if (!(item.style & Gradient)) return top;
                    int bottom = channel == 0 ? item.fy : channel == 1 ? item.fu : item.fv;
                    if (channel == 0) bottom = std::min(255, bottom * sample_scale / 256);
                    const float t = std::clamp((canvas_row(ax, ay) - float(canvas.top)) / span, 0.0f, 1.0f);
                    return int(float(top) + float(bottom - top) * t);
                };
                const int shadow = item.style & Shadow ? std::max(1, item.px / 14) : 0;
                const uint8_t shadow_luma = item.style & Flat ? 16 : item.fy;
                const bool outline = !canvas.outline.empty();
                const int outline_luma = std::max(16, int(text_luma) / 5);
                // Only the picture under the canvas's ink (and its shadow) can change.
                int dx0 = x0, dy0 = y0, dx1 = x1, dy1 = y1;
                {
                    const double ink[4] = {canvas.ink[0] - 2.0, canvas.ink[1] - 2.0, canvas.ink[2] + 2.0 + shadow,
                                           canvas.ink[3] + 2.0 + shadow};
                    double to_picture[9];
                    if (!geo.warped) {
                        dx0 = std::max(x0, ox + int(ink[0])), dy0 = std::max(y0, oy + int(ink[1]));
                        dx1 = std::min(x1, ox + int(ink[2])), dy1 = std::min(y1, oy + int(ink[3]));
                    } else if (Invert(geo.to_canvas, to_picture)) {
                        double px0 = 1e9, py0 = 1e9, px1 = -1e9, py1 = -1e9;
                        for (int i = 0; i < 4; ++i) {
                            const double u = ink[i == 1 || i == 2 ? 2 : 0], v = ink[i >= 2 ? 3 : 1];
                            const double wz = to_picture[6] * u + to_picture[7] * v + to_picture[8];
                            const double px = (to_picture[0] * u + to_picture[1] * v + to_picture[2]) / wz;
                            const double py = (to_picture[3] * u + to_picture[4] * v + to_picture[5]) / wz;
                            px0 = std::min(px0, px), py0 = std::min(py0, py), px1 = std::max(px1, px), py1 = std::max(py1, py);
                        }
                        dx0 = std::max(x0, int(std::floor(px0)) - 1), dy0 = std::max(y0, int(std::floor(py0)) - 1);
                        dx1 = std::min(x1, int(std::ceil(px1)) + 2), dy1 = std::min(y1, int(std::ceil(py1)) + 2);
                    }
                }
                auto row_from = [&](int ay) { return x0 + s.span[size_t(std::clamp(ay - y0, 0, h - 1)) * 2]; };
                auto row_to = [&](int ay) { return x0 + s.span[size_t(std::clamp(ay - y0, 0, h - 1)) * 2 + 1]; };
                for (int y = dy0; y < dy1; ++y)
                    for (int x = std::max(dx0, row_from(y)); x < std::min(dx1, row_to(y)); ++x) {
                        uint8_t& l = pic.luma[size_t(y) * stride + x];
                        if (shadow) {
                            const int a = coverage(x - shadow, y - shadow) * line.alpha * 6 / 10 / 256;
                            l = uint8_t(l + (int(shadow_luma) - l) * a / 255);
                        }
                        if (outline) {
                            const int a = sample(canvas.outline, x, y) * line.alpha / 256;
                            l = uint8_t(l + (outline_luma - l) * a / 255);
                        }
                        const int a = coverage(x, y) * line.alpha / 256;
                        if (a) l = uint8_t(l + (colour(x, y, 0) - l) * a / 255);
                    }
                for (int cy = std::max((y0 + 1) / 2, dy0 / 2); cy < std::min(y1 / 2, (dy1 + 1) / 2); ++cy)
                    for (int cx = std::max({(x0 + 1) / 2, dx0 / 2, std::min(row_from(2 * cy), row_from(2 * cy + 1)) / 2});
                         cx < std::min({x1 / 2, (dx1 + 1) / 2, (std::max(row_to(2 * cy), row_to(2 * cy + 1)) + 1) / 2}); ++cx) {
                        const int c = (coverage(2 * cx, 2 * cy) + coverage(2 * cx + 1, 2 * cy) +
                                       coverage(2 * cx, 2 * cy + 1) + coverage(2 * cx + 1, 2 * cy + 1)) / 4;
                        int sh = 0;
                        if (shadow) {
                            sh = (coverage(2 * cx - shadow, 2 * cy - shadow) + coverage(2 * cx + 1 - shadow, 2 * cy + 1 - shadow)) / 2;
                            sh = sh * line.alpha * 6 / 10 / 256;
                        }
                        if (outline) sh = std::max(sh, sample(canvas.outline, 2 * cx, 2 * cy) * line.alpha / 256 / 2);
                        const int a = c * line.alpha / 256;
                        if (!a && !sh) continue;
                        uint8_t* uv = pic.chroma + size_t(cy) * stride + size_t(cx) * 2;
                        if (sh) {
                            uv[0] = uint8_t(uv[0] + (128 - uv[0]) * sh / 255);
                            uv[1] = uint8_t(uv[1] + (128 - uv[1]) * sh / 255);
                        }
                        if (!a) continue;
                        uv[0] = uint8_t(uv[0] + (colour(2 * cx, 2 * cy, 1) - uv[0]) * a / 255);
                        uv[1] = uint8_t(uv[1] + (colour(2 * cx, 2 * cy, 2) - uv[1]) * a / 255);
                    }
            }
        }
        if (report) report->push_back(line);
    }
}

} // namespace cfb::movie_overlay

// -------------------------------------------------------------------------------------------------------------------
// The game's movie: the last covered file it opened, verified once, bound to the decoder that starts after it.

namespace {

using namespace cfb::movie_overlay;

struct Binding {
    int movie = -1;
    uint32_t generation = 0, count = 0;
    int64_t first_pts = 0, last_pts = 0, step = 0;
    std::unique_ptr<Painter> painter;
};

struct Overlay {
    std::mutex mutex;
    bool enabled = false;
    std::filesystem::path app0;
    int armed = -1;
    uint32_t generation = 0;
    std::vector<int> verified; // per movie: 0 unknown, 1 verified, -1 refused
    std::unordered_map<const void*, Binding> decoders;
};

Overlay& TheOverlay() {
    static Overlay overlay;
    return overlay;
}

} // namespace

extern "C" int cfb_movie_overlay_ptbr_configure(const char* app0) {
    Overlay& o = TheOverlay();
    std::lock_guard lock(o.mutex);
    o.enabled = app0 && *app0;
    o.app0 = app0 ? std::filesystem::path(app0) : std::filesystem::path();
    o.verified.assign(MovieCount(), 0);
    return o.enabled ? int(MovieCount()) : 0;
}

extern "C" void cfb_movie_overlay_ptbr_opened(const char* guest, const char* host) {
    Overlay& o = TheOverlay();
    if (!guest) return;
    const int movie = MovieOf(guest);
    const std::string_view path(guest);
    const bool is_movie = path.size() > 4 && (path.substr(path.size() - 4) == ".usm" || path.substr(path.size() - 4) == ".USM");
    if (!is_movie) return;
    std::lock_guard lock(o.mutex);
    if (!o.enabled) return;
    ++o.generation;
    o.armed = -1;
    if (movie < 0 || !host) return;
    int& state = o.verified[size_t(movie)];
    if (!state) {
        state = Verify(size_t(movie), std::filesystem::path(host)) ? 1 : -1;
        if (state > 0 && !LoadFont(o.app0)) state = -1;
        if (state > 0) PrepareText(size_t(movie));
        if (state > 0)
            std::printf("Localization: pt-BR picture text for %s (%zu rectangles)\n", Movie(size_t(movie)).name,
                        Movie(size_t(movie)).item_count);
        else
            std::printf("Localization: pt-BR picture text for %s skipped (%s)\n", Movie(size_t(movie)).name,
                        FontReady() ? "the file differs from the one the table was made for" : "no font/Catherine.ttf");
    }
    if (state > 0) o.armed = movie;
}

extern "C" void cfb_movie_overlay_ptbr_frame(const void* decoder, uint8_t* luma, uint8_t* chroma, uint32_t pitch,
                                             uint32_t width, uint32_t height, int64_t pts) {
    Overlay& o = TheOverlay();
    std::lock_guard lock(o.mutex);
    if (!o.enabled) return;
    if (!luma) {
        o.decoders.erase(decoder);
        return;
    }
    auto found = o.decoders.find(decoder);
    const bool restarted = found != o.decoders.end() && pts >= 0 && found->second.count && pts < found->second.last_pts;
    if (found == o.decoders.end() || (restarted && found->second.generation != o.generation)) {
        Binding binding;
        binding.movie = o.armed;
        binding.generation = o.generation;
        if (binding.movie >= 0) binding.painter = std::make_unique<Painter>(size_t(binding.movie));
        found = o.decoders.insert_or_assign(decoder, std::move(binding)).first;
    }
    Binding& b = found->second;
    if (b.movie < 0) return;
    const MovieInfo& info = Movie(size_t(b.movie));
    if (width != info.width || height != info.height) return;
    uint32_t frame = b.count;
    if (!b.count) {
        b.first_pts = pts;
    } else if (pts >= 0 && b.first_pts >= 0) {
        if (pts < b.first_pts) { // looped
            b.first_pts = pts;
            b.count = 0;
            frame = 0;
        } else {
            if (!b.step && pts > b.last_pts) b.step = pts - b.last_pts;
            if (b.step) frame = uint32_t((pts - b.first_pts + b.step / 2) / b.step);
        }
    }
    b.last_pts = pts;
    ++b.count;
    b.painter->Paint(frame, Picture{luma, chroma, pitch, width, height});
}
