// pt-BR movie picture text. Without the game: name matching, the head CRC and erasing on synthetic pictures. With the
// prepared game (CFB_GAME_ROOT): every covered movie verified by size and CRC, decoded chunk by chunk by the port's
// Videodec2 decoder and painted through the runtime observers, with every pixel outside the table rectangles unchanged
// and the English inside them replaced, frame by frame, with none left at an item's place just outside its frames; the
// credits' flickering and fading lettering is followed at every brightness. `--preview DIR` writes before/after PNGs,
// `--dump DIR` every item's before/after pixels as raw records; `--movie NAME` limits the movies.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <zlib.h>

#include "cfb_video_observer.h"
#include "core/libraries/videodec/videodec2_impl.h"
#include "movie_overlay_ptbr.h"

namespace {

namespace fs = std::filesystem;
namespace mo = cfb::movie_overlay;
using namespace Libraries::Videodec2;

int g_failures = 0, g_checks = 0;
void Check(bool ok, const char* what, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL line %d: %s\n", line, what);
    }
}
#define CHECK(c) Check((c), #c, __LINE__)

void Put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(uint8_t(v >> s));
}

void Chunk(std::vector<uint8_t>& png, const char* type, const std::vector<uint8_t>& data) {
    Put32(png, uint32_t(data.size()));
    const size_t start = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    Put32(png, uint32_t(crc32(0, png.data() + start, uInt(png.size() - start))));
}

bool WritePng(const fs::path& file, int w, int h, const std::vector<uint8_t>& rgb) {
    std::vector<uint8_t> raw;
    raw.reserve(size_t(w * 3 + 1) * h);
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgb.begin() + std::ptrdiff_t(size_t(y) * w * 3), rgb.begin() + std::ptrdiff_t(size_t(y + 1) * w * 3));
    }
    uLongf packed_size = compressBound(uLong(raw.size()));
    std::vector<uint8_t> packed(packed_size);
    if (compress2(packed.data(), &packed_size, raw.data(), uLong(raw.size()), 6) != Z_OK) return false;
    packed.resize(packed_size);
    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 13, 10, 26, 10}, ihdr;
    Put32(ihdr, uint32_t(w));
    Put32(ihdr, uint32_t(h));
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
    Chunk(png, "IHDR", ihdr);
    Chunk(png, "IDAT", packed);
    Chunk(png, "IEND", {});
    std::ofstream out(file, std::ios::binary);
    return bool(out.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size())));
}

// BT.709 limited range, the way the game's movie shader shows it closely enough for a preview.
void ToRgb(const mo::Picture& p, int x0, int y0, int w, int h, std::vector<uint8_t>& rgb, int out_w, int ox, int oy) {
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const double l = 1.164 * (p.luma[size_t(y0 + y) * p.pitch + x0 + x] - 16);
            const uint8_t* uv = p.chroma + size_t((y0 + y) / 2) * p.pitch + size_t((x0 + x) / 2) * 2;
            const double u = uv[0] - 128.0, v = uv[1] - 128.0;
            const double c[3] = {l + 1.793 * v, l - 0.213 * u - 0.533 * v, l + 2.112 * u};
            uint8_t* out = &rgb[(size_t(oy + y) * out_w + ox + x) * 3];
            for (int k = 0; k < 3; ++k) out[k] = uint8_t(std::clamp(c[k], 0.0, 255.0));
        }
}

void TestNames() {
    CHECK(mo::MovieCount() > 0);
    for (size_t i = 0; i < mo::MovieCount(); ++i) {
        const std::string name = mo::Movie(i).name;
        CHECK(mo::MovieOf("/app0/data/" + name) == int(i));
        std::string upper = "/APP0/DATA/" + name;
        for (char& c : upper) c = char(std::toupper(uint8_t(c)));
        CHECK(mo::MovieOf(upper) == int(i));
        CHECK(mo::MovieOf("/app0/data/x" + name) == -1);
        CHECK(mo::Movie(i).item_count > 0);
        for (size_t k = 0; k < mo::Movie(i).item_count; ++k) {
            const mo::Rect r = mo::ItemRect(i, k, 0xFFFF);
            CHECK(!r.w);
        }
    }
    CHECK(mo::MovieOf("/app0/data/movie/mov001.usm") == -1);
    CHECK(mo::MovieOf("") == -1);
}

void TestHeadCrc() {
    const fs::path file = fs::temp_directory_path() / "cfb_movie_overlay_crc.bin";
    std::vector<uint8_t> bytes((1u << 20) + 77);
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t(i * 31 + 7);
    {
        std::ofstream out(file, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    }
    uint64_t size = 0;
    const uint32_t crc = mo::HeadCrc(file, &size);
    CHECK(size == bytes.size());
    CHECK(crc == uint32_t(crc32(0, bytes.data(), 1u << 20)));
    CHECK(!mo::Verify(0, file));
    fs::remove(file);
    CHECK(mo::HeadCrc(file, &size) == 0 && size == 0);
}

bool InQuad(const float q[8], float x, float y) {
    int sign = 0;
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) % 4;
        const float cross = (q[j * 2] - q[i * 2]) * (y - q[i * 2 + 1]) - (q[j * 2 + 1] - q[i * 2 + 1]) * (x - q[i * 2]);
        const int s = cross > 0 ? 1 : cross < 0 ? -1 : 0;
        if (s && sign && s != sign) return false;
        if (s) sign = s;
    }
    return true;
}

// Every item on a synthetic picture: the English-looking pixels inside its rectangle change, nothing outside does.
void TestSynthetic() {
    for (size_t m = 0; m < mo::MovieCount(); ++m) {
        const mo::MovieInfo& info = mo::Movie(m);
        for (size_t k = 0; k < info.item_count; ++k) {
            uint32_t frame = 0;
            for (; frame < 20000; ++frame) { // the first frame the rectangle is wholly in the picture
                const mo::Rect at = mo::ItemRect(m, k, frame);
                if (at.w && at.y >= 0 && at.y + at.h <= int(info.height)) break;
            }
            const mo::Rect r = mo::ItemRect(m, k, frame);
            CHECK(r.w > 0);
            if (!r.w) continue;
            const uint32_t pitch = (info.width + 63) & ~63u, height = (info.height + 15) & ~15u;
            std::vector<uint8_t> buffer(size_t(pitch) * height * 3 / 2);
            // A dark textured background, or a light one for items whose English is dark.
            int base = 20;
            for (int b : {20, 200, 233})
                if (!mo::ItemKeyed(m, k, uint8_t(b), 128, 128) && !mo::ItemKeyed(m, k, uint8_t(b + 22), 128, 128)) {
                    base = b;
                    break;
                }
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < pitch; ++x) buffer[size_t(y) * pitch + x] = uint8_t(base + (x + y) % 23);
            std::fill(buffer.begin() + std::ptrdiff_t(size_t(pitch) * height), buffer.end(), uint8_t(128));
            mo::Picture pic{buffer.data(), buffer.data() + size_t(pitch) * height, pitch, info.width, info.height};
            // A bar of "English" in the middle third of the rectangle, in a colour the item keys.
            uint8_t ey = 0, eu = 128, ev = 128;
            bool found = false;
            for (int l = 255; l >= 0 && !found; l -= 5)
                for (int u = 0; u < 256 && !found; u += 4)
                    for (int v = 0; v < 256 && !found; v += 4)
                        if (mo::ItemKeyed(m, k, uint8_t(l), uint8_t(u), uint8_t(v)) &&
                            !mo::ItemKeyed(m, k, uint8_t(base), 128, 128) && !mo::ItemKeyed(m, k, uint8_t(base + 22), 128, 128))
                            ey = uint8_t(l), eu = uint8_t(u), ev = uint8_t(v), found = true;
            CHECK(found);
            if (!found) std::printf("  %s item %zu: no colour keyed\n", info.name, k);
            // A fine checker of two keyed lumas: the Portuguese, drawn as bright as the brightest English, can only
            // match half of it, so an untouched bar and a replaced one tell apart.
            const uint8_t ey2 = ey >= 5 && mo::ItemKeyed(m, k, uint8_t(ey - 5), eu, ev) ? uint8_t(ey - 5) : ey;
            const int bx0 = std::max(0, r.x + r.w / 3), bx1 = std::min(int(info.width), r.x + 2 * r.w / 3);
            const int by0 = std::max(0, r.y + r.h / 3), by1 = std::min(int(info.height), r.y + 2 * r.h / 3);
            // Tracked items key only inside their text quad: the bar is drawn there only (a bar running past a thin
            // slanted quad would refill the erased part with its own colour).
            float quad[8];
            const bool tracked = mo::ItemQuad(m, k, frame, quad);
            for (int y = by0; y < by1; ++y)
                for (int x = bx0; x < bx1; ++x) {
                    if (tracked && !InQuad(quad, float(x) + 0.5f, float(y) + 0.5f)) continue;
                    pic.luma[size_t(y) * pitch + x] = (x + y) & 1 ? ey : ey2;
                    pic.chroma[size_t(y / 2) * pitch + size_t(x / 2) * 2] = eu;
                    pic.chroma[size_t(y / 2) * pitch + size_t(x / 2) * 2 + 1] = ev;
                }
            const std::vector<uint8_t> before = buffer;
            mo::Painter painter(m);
            std::vector<mo::ItemReport> report;
            for (int repeat = 0; repeat < 4; ++repeat) { // Steady items need a few frames
                buffer = before;
                report.clear();
                painter.Paint(frame, pic, &report);
            }
            // Every item shown at this frame may paint inside its own rectangle.
            std::vector<mo::Rect> shown;
            for (size_t j = 0; j < info.item_count; ++j)
                if (const mo::Rect o = mo::ItemRect(m, j, frame); o.w) shown.push_back(o);
            auto covered = [&](int x, int y) {
                for (const mo::Rect& o : shown)
                    if (x >= o.x && x < o.x + o.w && y >= o.y && y < o.y + o.h) return true;
                return false;
            };
            size_t outside = 0, inside_changed = 0, bar = 0;
            for (uint32_t y = 0; y < info.height; ++y)
                for (uint32_t x = 0; x < info.width; ++x) {
                    const bool in = int(x) >= r.x && int(x) < r.x + r.w && int(y) >= r.y && int(y) < r.y + r.h;
                    const bool changed = buffer[size_t(y) * pitch + x] != before[size_t(y) * pitch + x];
                    if (changed && !covered(int(x), int(y))) ++outside;
                    const bool in_bar = in && int(x) >= bx0 && int(x) < bx1 && int(y) >= by0 && int(y) < by1 &&
                                        (!tracked || InQuad(quad, float(x) + 0.5f, float(y) + 0.5f));
                    bar += in_bar;
                    if (in_bar && changed) ++inside_changed;
                }
            for (uint32_t cy = 0; cy < info.height / 2; ++cy)
                for (uint32_t cx = 0; cx < info.width; ++cx) {
                    const size_t at = size_t(pitch) * height + size_t(cy) * pitch + cx;
                    if (buffer[at] != before[at] && !covered(int(cx / 2) * 2, int(cy) * 2)) ++outside;
                }
            CHECK(outside == 0);
            CHECK(bar > 0 && inside_changed > bar / 2);
            if (outside || inside_changed <= bar / 2) {
                std::printf("  %s item %zu: %zu outside, %zu of %zu inside (frame %u)\n", info.name, k, outside,
                            inside_changed, bar, frame);
                for (const mo::ItemReport& line : report)
                    if (line.item == k)
                        std::printf("    rect %d,%d %dx%d english %d erased %d alpha %d\n", line.rect.x, line.rect.y,
                                    line.rect.w, line.rect.h, line.english, line.erased, line.alpha);
            }
        }
    }
}

// Tracked items: wherever shown, the text box is a convex, non-degenerate quad, its rectangle lies within the quad's
// bounds and meets the picture.
void TestQuads() {
    size_t tracked = 0;
    for (size_t m = 0; m < mo::MovieCount(); ++m) {
        const mo::MovieInfo& info = mo::Movie(m);
        for (size_t k = 0; k < info.item_count; ++k) {
            size_t bad = 0, shown = 0;
            for (uint32_t frame = 0; frame < 20000; ++frame) {
                float q[8];
                if (!mo::ItemQuad(m, k, frame, q)) continue;
                ++shown;
                const mo::Rect r = mo::ItemRect(m, k, frame);
                float x0 = q[0], y0 = q[1], x1 = q[0], y1 = q[1];
                double area = 0;
                int sign = 0;
                bool convex = true;
                for (int i = 0; i < 4; ++i) {
                    x0 = std::min(x0, q[i * 2]), x1 = std::max(x1, q[i * 2]);
                    y0 = std::min(y0, q[i * 2 + 1]), y1 = std::max(y1, q[i * 2 + 1]);
                    const int j = (i + 1) % 4, l = (i + 2) % 4;
                    area += double(q[i * 2]) * q[j * 2 + 1] - double(q[j * 2]) * q[i * 2 + 1];
                    const double cross = double(q[j * 2] - q[i * 2]) * (q[l * 2 + 1] - q[j * 2 + 1]) -
                                         double(q[j * 2 + 1] - q[i * 2 + 1]) * (q[l * 2] - q[j * 2]);
                    const int s = cross > 0 ? 1 : cross < 0 ? -1 : 0;
                    if (s && sign && s != sign) convex = false;
                    if (s) sign = s;
                }
                const bool inside = r.w > 0 && r.h > 0 && r.x >= int(x0) - 2 && r.y >= int(y0) - 2 &&
                                    r.x + r.w <= int(x1) + 3 && r.y + r.h <= int(y1) + 3;
                const bool meets = r.x < int(info.width) && r.y < int(info.height) && r.x + r.w > 0 && r.y + r.h > 0;
                if (!convex || std::abs(area) < 4.0 || !inside || !meets) ++bad;
            }
            if (shown) ++tracked;
            CHECK(bad == 0);
            if (bad) std::printf("  %s item %zu: %zu of %zu quads out of bounds\n", info.name, k, bad, shown);
        }
    }
    CHECK(tracked > 0);
}

// ---------------------------------------------------------------------------------------------------------------

struct UsmChunk {
    size_t offset, size;
    uint32_t time;
};

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

std::vector<UsmChunk> VideoChunks(const std::vector<uint8_t>& file) {
    std::vector<UsmChunk> out;
    for (size_t at = 0; at + 0x20 <= file.size();) {
        const uint32_t size = Be32(&file[at + 4]);
        if (at + 8 + size > file.size()) break;
        const uint8_t offset = file[at + 9];
        const uint32_t padding = uint32_t(file[at + 10]) << 8 | file[at + 11];
        if (!std::memcmp(&file[at], "@SFV", 4) && file[at + 12] == 0 && (file[at + 15] & 3) == 0 && size > offset + padding)
            out.push_back({at + 8 + offset, size - offset - padding, Be32(&file[at + 16])});
        at += 8 + size;
    }
    return out;
}

struct Run {
    size_t movie = 0;
    uint32_t frame = 0;
    std::vector<uint8_t> before;
    fs::path preview;
    std::map<size_t, std::vector<uint32_t>> preview_frames; // item -> frames to write
    std::vector<uint32_t> full_frames;                      // whole pictures to write
    std::vector<size_t> item_frames, item_keyed, item_replaced;
    // Frame by frame: per item, (frame, English pixels keyed, of them replaced) while shown. Untracked items also keep
    // the English keyed at their first and last rectangle: in the frames just outside theirs, and how often each pixel
    // there is keyed while shown (the English itself is, passing scenery is not).
    std::vector<std::vector<std::array<size_t, 3>>> trace;
    struct Near {
        uint32_t frame;
        int side;
        std::vector<uint8_t> keyed, luma;
    };
    std::vector<std::vector<Near>> near;
    std::vector<std::array<std::vector<uint32_t>, 2>> luma_sum; // over its frames at its first and last rectangle
    std::vector<std::array<std::vector<uint16_t>, 2>> lit;
    std::vector<std::array<int, 2>> lit_count;
    std::vector<uint32_t> item_first, item_last;
    size_t outside_changed = 0, frames = 0;
    double total_us = 0, max_us = 0;
    uint32_t max_frame = 0;
    std::vector<double> times;
    // --dump: per item, the before/after pixels of its box for every frame from 12 before to 12 after its frames
    std::vector<mo::Rect> dump_box;
    std::vector<std::pair<uint32_t, uint32_t>> dump_span;
    std::vector<std::unique_ptr<std::ofstream>> dump_file;
};
Run* g_run = nullptr;

// One record: frame, box x y w h, quad shown (0/1) and its 8 floats, then luma before/after (w*h each) and the
// interleaved chroma before/after ((w/2)*(h/2)*2 each); the box is even-aligned.
void Dump(Run& run, uint32_t frame, const uint8_t* before, const uint8_t* luma, uint32_t pitch, size_t aligned) {
    for (size_t k = 0; k < run.dump_file.size(); ++k) {
        if (!run.dump_file[k] || frame + 12 < run.dump_span[k].first || frame > run.dump_span[k].second + 12) continue;
        const mo::Rect b = run.dump_box[k];
        float quad[8] = {};
        const int32_t head[6] = {int32_t(frame), b.x, b.y, b.w, b.h, mo::ItemQuad(run.movie, k, frame, quad) ? 1 : 0};
        std::ofstream& out = *run.dump_file[k];
        out.write(reinterpret_cast<const char*>(head), sizeof(head));
        out.write(reinterpret_cast<const char*>(quad), sizeof(quad));
        for (const uint8_t* plane : {before, luma})
            for (int y = 0; y < b.h; ++y)
                out.write(reinterpret_cast<const char*>(plane + size_t(b.y + y) * pitch + b.x), b.w);
        for (const uint8_t* plane : {before, luma})
            for (int y = 0; y < b.h / 2; ++y)
                out.write(reinterpret_cast<const char*>(plane + size_t(pitch) * aligned + size_t(b.y / 2 + y) * pitch + b.x),
                          b.w);
    }
}

std::vector<uint8_t> LumaRect(const mo::Rect& r, const uint8_t* luma, uint32_t pitch, uint32_t width, uint32_t height) {
    std::vector<uint8_t> out(size_t(r.w) * r.h, 0);
    for (int y = std::max(0, r.y); y < std::min(int(height), r.y + r.h); ++y)
        for (int x = std::max(0, r.x); x < std::min(int(width), r.x + r.w); ++x)
            out[size_t(y - r.y) * r.w + (x - r.x)] = luma[size_t(y) * pitch + x];
    return out;
}

// The item's key over rectangle `r` of a picture (1 where English-looking), row by row.
std::vector<uint8_t> KeyedMask(size_t movie, size_t k, const mo::Rect& r, const uint8_t* luma, uint32_t pitch,
                               size_t aligned, uint32_t width, uint32_t height) {
    std::vector<uint8_t> mask(size_t(r.w) * r.h, 0);
    for (int y = std::max(0, r.y); y < std::min(int(height), r.y + r.h); ++y)
        for (int x = std::max(0, r.x); x < std::min(int(width), r.x + r.w); ++x) {
            const uint8_t* uv = luma + size_t(pitch) * aligned + size_t(y / 2) * pitch + size_t(x / 2) * 2;
            mask[size_t(y - r.y) * r.w + (x - r.x)] = mo::ItemKeyed(movie, k, luma[size_t(y) * pitch + x], uv[0], uv[1]);
        }
    return mask;
}

void Observer(const void* decoder, uint8_t* luma, uint8_t* chroma, uint32_t pitch, uint32_t width, uint32_t height,
              int64_t pts) {
    if (!luma) {
        cfb_movie_overlay_ptbr_frame(decoder, luma, chroma, pitch, width, height, pts);
        return;
    }
    Run& run = *g_run;
    const size_t aligned = (height + 15) & ~15u;
    const size_t bytes = size_t(pitch) * aligned * 3 / 2;
    run.before.assign(luma, luma + bytes);
    const auto start = std::chrono::steady_clock::now();
    cfb_movie_overlay_ptbr_frame(decoder, luma, chroma, pitch, width, height, pts);
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    run.total_us += us;
    run.times.push_back(us);
    if (us > run.max_us) run.max_us = us, run.max_frame = run.frame;
    ++run.frames;

    const mo::MovieInfo& info = mo::Movie(run.movie);
    const uint32_t frame = run.frame++;
    std::vector<mo::Rect> rects;
    for (size_t k = 0; k < info.item_count; ++k) rects.push_back(mo::ItemRect(run.movie, k, frame));
    const uint8_t* before = run.before.data();
    auto inside = [&](int x, int y, int pad) {
        for (const mo::Rect& r : rects)
            if (r.w && x >= r.x - pad && x < r.x + r.w + pad && y >= r.y - pad && y < r.y + r.h + pad) return true;
        return false;
    };
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
            if (luma[size_t(y) * pitch + x] != before[size_t(y) * pitch + x] && !inside(int(x), int(y), 0)) ++run.outside_changed;
    for (uint32_t cy = 0; cy < height / 2; ++cy)
        for (uint32_t cx = 0; cx < width; ++cx)
            if (chroma[size_t(cy) * pitch + cx] != before[size_t(pitch) * aligned + size_t(cy) * pitch + cx] &&
                !inside(int(cx / 2 * 2), int(cy * 2), 0))
                ++run.outside_changed;
    for (size_t k = 0; k < info.item_count; ++k) {
        const mo::Rect& r = rects[k];
        if (!r.w) continue;
        size_t keyed = 0, replaced = 0, changed = 0;
        float quad[8];
        const bool tracked = mo::ItemQuad(run.movie, k, frame, quad);
        for (int y = std::max(0, r.y); y < std::min(int(height), r.y + r.h); ++y)
            for (int x = std::max(0, r.x); x < std::min(int(width), r.x + r.w); ++x) {
                const size_t at = size_t(y) * pitch + x;
                const uint8_t* uv = before + size_t(pitch) * aligned + size_t(y / 2) * pitch + size_t(x / 2) * 2;
                const bool now_changed = luma[at] != before[at];
                changed += now_changed;
                if (tracked && !InQuad(quad, float(x) + 0.5f, float(y) + 0.5f)) continue;
                if (!mo::ItemKeyed(run.movie, k, before[at], uv[0], uv[1])) continue;
                ++keyed;
                replaced += now_changed;
            }
        run.trace[k].push_back({frame, keyed, replaced});
        for (int side = 0; side < 2 && !tracked; ++side) {
            const mo::Rect e = mo::ItemRect(run.movie, k, side ? run.item_last[k] : run.item_first[k]);
            if (e.x != r.x || e.y != r.y || e.w != r.w || e.h != r.h) continue;
            const std::vector<uint8_t> seen = LumaRect(r, before, pitch, width, height);
            std::vector<uint32_t>& sum = run.luma_sum[k][side];
            sum.resize(seen.size(), 0);
            for (size_t i = 0; i < seen.size(); ++i) sum[i] += seen[i];
            const std::vector<uint8_t> mask = KeyedMask(run.movie, k, r, before, pitch, aligned, width, height);
            std::vector<uint16_t>& votes = run.lit[k][side];
            votes.resize(mask.size(), 0);
            for (size_t i = 0; i < mask.size(); ++i) votes[i] = uint16_t(votes[i] + mask[i]);
            ++run.lit_count[k][side];
        }
        if (changed) {
            ++run.item_frames[k];
            run.item_keyed[k] += keyed;
            run.item_replaced[k] += replaced;
        }
    }
    for (size_t k = 0; k < info.item_count; ++k) {
        const uint32_t first = run.item_first[k], last = run.item_last[k];
        const bool early = frame < first && (frame + 3 >= first || frame + 10 == first);
        const bool late = frame > last && (frame <= last + 3 || frame == last + 10);
        float quad[8];
        if ((!early && !late) || mo::ItemQuad(run.movie, k, early ? first : last, quad)) continue;
        const mo::Rect r = mo::ItemRect(run.movie, k, early ? first : last);
        bool taken = false; // the next text in the same place is another item's
        for (size_t j = 0; j < info.item_count && !taken; ++j) {
            const mo::Rect& o = rects[j];
            const int ow = std::min(r.x + r.w, o.x + o.w) - std::max(r.x, o.x);
            const int oh = std::min(r.y + r.h, o.y + o.h) - std::max(r.y, o.y);
            taken = j != k && o.w && ow > 0 && oh > 0 && ow * oh * 2 >= r.w * r.h;
        }
        const int seen_w = std::min(int(width), r.x + r.w) - std::max(0, r.x);
        const int seen_h = std::min(int(height), r.y + r.h) - std::max(0, r.y);
        if (taken || seen_w <= 0 || seen_h <= 0 || seen_w * seen_h * 2 < r.w * r.h) continue; // its place mostly out
        run.near[k].push_back({frame, late ? 1 : 0, KeyedMask(run.movie, k, r, before, pitch, aligned, width, height),
                               LumaRect(r, before, pitch, width, height)});
    }
    if (!run.dump_file.empty()) Dump(run, frame, before, luma, pitch, aligned);
    if (!run.preview.empty() && std::find(run.full_frames.begin(), run.full_frames.end(), frame) != run.full_frames.end()) {
        const int w = int(width), h = int(height);
        std::vector<uint8_t> rgb(size_t(w) * (2 * h + 4) * 3, 255);
        ToRgb(mo::Picture{run.before.data(), run.before.data() + size_t(pitch) * aligned, pitch, width, height}, 0, 0, w,
              h, rgb, w, 0, 0);
        ToRgb(mo::Picture{luma, chroma, pitch, width, height}, 0, 0, w, h, rgb, w, 0, h + 4);
        std::string stem = info.name;
        std::replace(stem.begin(), stem.end(), '/', '_');
        char name[96];
        std::snprintf(name, sizeof(name), "%s_full_f%05u.png", stem.substr(0, stem.size() - 4).c_str(), frame);
        CHECK(WritePng(run.preview / name, w, 2 * h + 4, rgb));
    }
    if (!run.preview.empty() && run.full_frames.empty()) {
        for (const auto& [k, frames] : run.preview_frames) {
            if (std::find(frames.begin(), frames.end(), frame) == frames.end()) continue;
            const mo::Rect r = rects[k];
            const int mx = std::max(24, r.w / 4), my = std::max(24, r.h);
            const int x0 = std::max(0, r.x - mx), y0 = std::max(0, r.y - my);
            const int x1 = std::min(int(width), r.x + r.w + mx), y1 = std::min(int(height), r.y + r.h + my);
            const int w = x1 - x0, h = y1 - y0;
            std::vector<uint8_t> rgb(size_t(w) * (2 * h + 4) * 3, 255);
            mo::Picture was{run.before.data(), run.before.data() + size_t(pitch) * aligned, pitch, width, height};
            mo::Picture now{luma, chroma, pitch, width, height};
            ToRgb(was, x0, y0, w, h, rgb, w, 0, 0);
            ToRgb(now, x0, y0, w, h, rgb, w, 0, h + 4);
            std::string stem = info.name;
            std::replace(stem.begin(), stem.end(), '/', '_');
            stem = stem.substr(0, stem.size() - 4);
            char name[96];
            std::snprintf(name, sizeof(name), "%s_item%02zu_f%05u.png", stem.c_str(), k, frame);
            CHECK(WritePng(run.preview / name, w, 2 * h + 4, rgb));
        }
    }
}

// Feeds every video chunk of a movie to the port's Videodec2 decoder; the frame observer sees each picture.
void Decode(std::vector<uint8_t>& bytes, const std::vector<UsmChunk>& chunks, const mo::MovieInfo& info) {
    OrbisVideodec2DecoderConfigInfo config{};
    config.this_size = sizeof(config);
    config.codec_type = OrbisVideodec2CodecType::Avc;
    OrbisVideodec2DecoderMemoryInfo memory{};
    memory.this_size = sizeof(memory);
    {
        VdecDecoder decoder(config, memory);
        CHECK(decoder.IsOpen());
        const uint32_t pitch = (info.width + 63) & ~63u, aligned = (info.height + 15) & ~15u;
        std::vector<uint8_t> frame(size_t(pitch) * aligned * 3 / 2 + 0x100);
        auto output = [&](bool flush, const UsmChunk* chunk) {
            OrbisVideodec2FrameBuffer buffer{};
            buffer.this_size = sizeof(buffer);
            buffer.frame_buffer = frame.data();
            buffer.frame_buffer_size = frame.size();
            OrbisVideodec2OutputInfo out{};
            out.this_size = sizeof(out);
            if (flush) return decoder.Flush(buffer, out) == 0 && out.is_valid;
            OrbisVideodec2InputData input{};
            input.this_size = sizeof(input);
            input.au_data = &bytes[chunk->offset];
            input.au_size = chunk->size;
            input.pts_data = chunk->time;
            input.dts_data = chunk->time;
            CHECK(decoder.Decode(input, buffer, out) == 0);
            return out.is_valid;
        };
        for (const UsmChunk& chunk : chunks) output(false, &chunk);
        for (int i = 0; i < 64 && output(true, nullptr); ++i) {
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Flicker and fades. The opening credits' lettering is neon or light that flickers, dims, fades and flashes. For every
// tracked item over light lettering, the English is learnt from the movie itself: the cells of the item's box (a fixed grid
// carried through its quad) keyed in at least half of its fully lit frames. Then, painting through the runtime
// observers, in every frame the Portuguese covers the English must not be left showing at any brightness (its visible
// cells must change), and in the frames just before and after, the English must not show at the item's place.

constexpr int kCellsX = 512, kCellsY = 128;
constexpr int kNear = 3; // frames checked on each side of an item's frames

void QuadPoint(const float q[8], double u, double v, int* x, int* y) {
    const double x0 = q[0], y0 = q[1], x1 = q[2], y1 = q[3], x2 = q[4], y2 = q[5], x3 = q[6], y3 = q[7];
    const double sx = x0 - x1 + x2 - x3, sy = y0 - y1 + y2 - y3;
    double g = 0, h = 0;
    const double dx1 = x1 - x2, dx2 = x3 - x2, dy1 = y1 - y2, dy2 = y3 - y2, den = dx1 * dy2 - dx2 * dy1;
    if ((std::abs(sx) > 1e-9 || std::abs(sy) > 1e-9) && std::abs(den) > 1e-12) {
        g = (sx * dy2 - dx2 * sy) / den;
        h = (dx1 * sy - sx * dy1) / den;
    }
    const double w = g * u + h * v + 1;
    *x = int(std::floor(((x1 - x0 + g * x1) * u + (x3 - x0 + h * x3) * v + x0) / w));
    *y = int(std::floor(((y1 - y0 + g * y1) * u + (y3 - y0 + h * y3) * v + y0) / w));
}

struct Temporal {
    size_t movie = 0;
    uint32_t frame = 0;
    bool paint = false;
    std::vector<size_t> items;
    std::vector<uint32_t> first, last;
    std::vector<std::array<float, 8>> quad_first, quad_last;
    std::vector<std::map<uint32_t, std::pair<int, std::vector<uint64_t>>>> lit; // item -> frame -> keyed cells
    std::vector<std::vector<uint8_t>> english;                                   // item -> cells
    std::vector<int64_t> pts[2];
    std::vector<uint8_t> before;
    // per item: frames checked, frames with English left, frames with English shown just outside, worst share
    std::vector<size_t> checked, left, outside;
    std::vector<double> worst;
    std::vector<uint32_t> worst_frame;
};
Temporal* g_temporal = nullptr;

// English cells of item `i` seen in the picture through `quad`: visible (clearly lighter than the box's darkest
// fifth), and of those the ones the painter left unchanged; the same for the box's other cells, so that something
// light passing in front of the lettering (left alone, rightly) is not taken for English left showing.
struct Seen {
    int cells = 0, visible = 0, unchanged = 0, others = 0, others_light = 0, others_unchanged = 0;
    bool EnglishLeft() const {
        return unchanged * 10 > visible * 3 &&
               double(unchanged) / cells > 2.0 * others_unchanged / std::max(1, others) + 0.1;
    }
};
Seen Look(const Temporal& t, size_t i, const float quad[8], const uint8_t* before, const uint8_t* after, uint32_t pitch,
          uint32_t width, uint32_t height) {
    Seen s;
    std::vector<int> at;
    at.reserve(size_t(kCellsX) * kCellsY);
    int histogram[256] = {};
    for (int cy = 0; cy < kCellsY; ++cy)
        for (int cx = 0; cx < kCellsX; ++cx) {
            int x = 0, y = 0;
            QuadPoint(quad, (cx + 0.5) / kCellsX, (cy + 0.5) / kCellsY, &x, &y);
            const bool in = x >= 0 && y >= 0 && x < int(width) && y < int(height);
            at.push_back(in ? y * int(pitch) + x : -1);
            if (in) ++histogram[before[size_t(y) * pitch + x]];
        }
    int total = 0;
    for (int v : histogram) total += v;
    if (!total) return s;
    int dark = 0;
    for (int seen = 0; dark < 255 && (seen += histogram[dark]) * 5 < total;) ++dark;
    for (size_t c = 0; c < at.size(); ++c) {
        if (at[c] < 0) continue;
        const bool light = before[size_t(at[c])] >= dark + 24;
        const bool kept = light && after && after[size_t(at[c])] == before[size_t(at[c])];
        if (!t.english[i][c]) {
            ++s.others;
            s.others_light += light;
            s.others_unchanged += kept;
            continue;
        }
        ++s.cells;
        if (!light) continue;
        ++s.visible;
        s.unchanged += kept;
    }
    return s;
}

void TemporalObserver(const void* decoder, uint8_t* luma, uint8_t* chroma, uint32_t pitch, uint32_t width,
                      uint32_t height, int64_t pts) {
    if (!luma) {
        cfb_movie_overlay_ptbr_frame(decoder, luma, chroma, pitch, width, height, pts);
        return;
    }
    Temporal& t = *g_temporal;
    const uint32_t frame = t.frame++;
    t.pts[t.paint].push_back(pts);
    if (!t.paint) {
        for (size_t i = 0; i < t.items.size(); ++i) {
            float q[8];
            if (!mo::ItemQuad(t.movie, t.items[i], frame, q)) continue;
            std::vector<uint64_t> bits(size_t(kCellsX) * kCellsY / 64, 0);
            int count = 0;
            for (int cy = 0; cy < kCellsY; ++cy)
                for (int cx = 0; cx < kCellsX; ++cx) {
                    int x = 0, y = 0;
                    QuadPoint(q, (cx + 0.5) / kCellsX, (cy + 0.5) / kCellsY, &x, &y);
                    if (x < 0 || y < 0 || x >= int(width) || y >= int(height)) continue;
                    const uint8_t* uv = chroma + size_t(y / 2) * pitch + size_t(x / 2) * 2;
                    if (!mo::ItemKeyed(t.movie, t.items[i], luma[size_t(y) * pitch + x], uv[0], uv[1])) continue;
                    const size_t c = size_t(cy) * kCellsX + cx;
                    bits[c / 64] |= uint64_t(1) << (c % 64);
                    ++count;
                }
            t.lit[i][frame] = {count, std::move(bits)};
        }
        return;
    }
    const size_t aligned = (height + 15) & ~15u;
    t.before.assign(luma, luma + size_t(pitch) * aligned);
    cfb_movie_overlay_ptbr_frame(decoder, luma, chroma, pitch, width, height, pts);
    for (size_t i = 0; i < t.items.size(); ++i) {
        float q[8];
        if (mo::ItemQuad(t.movie, t.items[i], frame, q)) {
            const Seen s = Look(t, i, q, t.before.data(), luma, pitch, width, height);
            if (s.visible * 5 < s.cells) continue; // the lettering is off or hidden
            ++t.checked[i];
            const double share = double(s.unchanged) / s.visible;
            if (share > t.worst[i]) t.worst[i] = share, t.worst_frame[i] = frame;
            if (s.EnglishLeft()) {
                ++t.left[i];
                std::printf("  %s item %zu: English left showing at frame %u (%d of %d lit cells unchanged)\n",
                            mo::Movie(t.movie).name, t.items[i], frame, s.unchanged, s.visible);
            }
            continue;
        }
        const bool before_first = frame < t.first[i] && frame + kNear >= t.first[i];
        const bool after_last = frame > t.last[i] && frame <= t.last[i] + kNear;
        if (!before_first && !after_last) continue;
        const Seen s = Look(t, i, (before_first ? t.quad_first : t.quad_last)[i].data(), t.before.data(), nullptr, pitch,
                            width, height);
        const double english = s.cells ? double(s.visible) / s.cells : 0, others = s.others ? double(s.others_light) / s.others : 1;
        if (english >= 0.5 && others * 2 < english) {
            ++t.outside[i];
            std::printf("  %s item %zu: English shown at frame %u, outside frames %u-%u\n", mo::Movie(t.movie).name,
                        t.items[i], frame, t.first[i], t.last[i]);
        }
    }
}

void TestFlicker(const fs::path& app0, size_t m) {
    const mo::MovieInfo& info = mo::Movie(m);
    if (std::string_view(info.name) != "movie/mov000.usm" && std::string_view(info.name) != "movie/mov037.usm") return;
    Temporal t;
    t.movie = m;
    for (size_t k = 0; k < info.item_count; ++k) {
        // Tracked light lettering (the credits' headings), not the fixed HUD.
        if (mo::ItemSteady(m, k) || !mo::ItemKeyed(m, k, 255, 128, 128)) continue;
        uint32_t first = 0;
        while (first < 20000 && !mo::ItemRect(m, k, first).w) ++first;
        uint32_t last = first;
        while (mo::ItemRect(m, k, last + 1).w) ++last;
        std::array<float, 8> qa{}, qb{};
        if (!mo::ItemQuad(m, k, first, qa.data()) || !mo::ItemQuad(m, k, last, qb.data())) continue;
        t.items.push_back(k);
        t.first.push_back(first);
        t.last.push_back(last);
        t.quad_first.push_back(qa);
        t.quad_last.push_back(qb);
    }
    if (t.items.empty()) return;
    const fs::path file = app0 / "data" / info.name;
    std::error_code ec;
    if (!fs::exists(file, ec)) return;
    std::ifstream in(file, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::vector<UsmChunk> chunks = VideoChunks(bytes);
    const size_t n = t.items.size();
    t.lit.resize(n);
    t.english.assign(n, std::vector<uint8_t>(size_t(kCellsX) * kCellsY, 0));
    t.checked.assign(n, 0);
    t.left.assign(n, 0);
    t.outside.assign(n, 0);
    t.worst.assign(n, 0.0);
    t.worst_frame.assign(n, 0);
    g_temporal = &t;
    cfb_videodec_set_frame_observer(TemporalObserver);
    Decode(bytes, chunks, info); // the English, as the movie shows it
    for (size_t i = 0; i < n; ++i) {
        int most = 0;
        for (const auto& [frame, cells] : t.lit[i]) most = std::max(most, cells.first);
        std::vector<int> votes(size_t(kCellsX) * kCellsY, 0);
        int lit_frames = 0;
        for (const auto& [frame, cells] : t.lit[i]) {
            if (cells.first * 20 < most * 17) continue;
            ++lit_frames;
            for (size_t c = 0; c < votes.size(); ++c) votes[c] += int(cells.second[c / 64] >> (c % 64) & 1);
        }
        for (size_t c = 0; c < votes.size(); ++c) t.english[i][c] = lit_frames && votes[c] * 2 >= lit_frames;
        t.lit[i].clear();
    }
    t.frame = 0;
    t.paint = true;
    cfb_movie_overlay_ptbr_opened(("/app0/data/" + std::string(info.name)).c_str(), file.string().c_str());
    Decode(bytes, chunks, info); // painted
    cfb_videodec_set_frame_observer(nullptr);
    g_temporal = nullptr;
    // The overlay changes pixels only: the same pictures, in the same order, with the same timestamps.
    CHECK(t.pts[0] == t.pts[1]);
    CHECK(t.pts[1].size() + 2 >= chunks.size());
    CHECK(std::is_sorted(t.pts[1].begin(), t.pts[1].end()));
    for (size_t i = 0; i < n; ++i) {
        std::printf("  %s item %zu (frames %u-%u): English lettering in %zu frames, left showing in %zu (worst %.0f%% "
                    "at frame %u), shown just outside in %zu  %s\n",
                    info.name, t.items[i], t.first[i], t.last[i], t.checked[i], t.left[i], 100.0 * t.worst[i],
                    t.worst_frame[i], t.outside[i], std::string(mo::ItemText(m, t.items[i])).c_str());
        CHECK(t.checked[i] > 0);
        CHECK(t.left[i] == 0);
        CHECK(t.outside[i] == 0);
    }
}

void TestMovie(const fs::path& app0, size_t m, const fs::path& preview, const std::vector<uint32_t>& full_frames,
               const fs::path& dump) {
    const mo::MovieInfo& info = mo::Movie(m);
    const fs::path file = app0 / "data" / info.name;
    std::error_code ec;
    if (!fs::exists(file, ec)) return;
    const auto verify_start = std::chrono::steady_clock::now();
    CHECK(mo::Verify(m, file));
    const double verify_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - verify_start).count();
    std::ifstream in(file, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::vector<UsmChunk> chunks = VideoChunks(bytes);
    CHECK(!chunks.empty());

    Run run;
    run.movie = m;
    run.preview = preview;
    run.full_frames = full_frames;
    run.item_frames.assign(info.item_count, 0);
    run.item_keyed.assign(info.item_count, 0);
    run.item_replaced.assign(info.item_count, 0);
    run.trace.assign(info.item_count, {});
    run.near.assign(info.item_count, {});
    run.lit.assign(info.item_count, {});
    run.luma_sum.assign(info.item_count, {});
    run.lit_count.assign(info.item_count, {0, 0});
    for (size_t k = 0; k < info.item_count; ++k) {
        uint32_t first = 0;
        while (first < 20000 && !mo::ItemRect(m, k, first).w) ++first;
        uint32_t last = first;
        while (mo::ItemRect(m, k, last + 1).w) ++last;
        run.preview_frames[k] = {first + (last - first) / 2, first + (last - first) / 5};
        run.item_first.push_back(first);
        run.item_last.push_back(last);
        if (dump.empty()) continue;
        int x0 = int(info.width), y0 = int(info.height), x1 = 0, y1 = 0;
        for (uint32_t f = first; f <= last; ++f) {
            const mo::Rect r = mo::ItemRect(m, k, f);
            x0 = std::min(x0, r.x), y0 = std::min(y0, r.y), x1 = std::max(x1, r.x + r.w), y1 = std::max(y1, r.y + r.h);
        }
        x0 = std::max(0, x0 - 16) & ~1, y0 = std::max(0, y0 - 16) & ~1;
        x1 = std::min(int(info.width), x1 + 16) & ~1, y1 = std::min(int(info.height), y1 + 16) & ~1;
        std::string stem = info.name;
        std::replace(stem.begin(), stem.end(), '/', '_');
        char name[96];
        std::snprintf(name, sizeof(name), "%s_item%02zu.bin", stem.substr(0, stem.size() - 4).c_str(), k);
        run.dump_box.push_back({x0, y0, x1 - x0, y1 - y0});
        run.dump_span.push_back({first, last});
        run.dump_file.push_back(std::make_unique<std::ofstream>(dump / name, std::ios::binary));
    }
    g_run = &run;
    const auto open_start = std::chrono::steady_clock::now();
    cfb_movie_overlay_ptbr_opened(("/app0/data/" + std::string(info.name)).c_str(), file.string().c_str());
    std::printf("%s: file open (verify, text rendering) %.1f ms\n", info.name,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - open_start).count());

    Decode(bytes, chunks, info);
    g_run = nullptr;

    std::printf("%s: %zu frames, open check %.1f ms, picture text %.0f us per frame on average, %.0f us at most (frame %u)\n",
                info.name, run.frames, verify_ms, run.frames ? run.total_us / double(run.frames) : 0.0, run.max_us,
                run.max_frame);
    if (!run.times.empty()) {
        std::sort(run.times.begin(), run.times.end());
        std::printf("  frame cost percentiles: 50%% %.0f us, 99%% %.0f us, 99.9%% %.0f us\n", run.times[run.times.size() / 2],
                    run.times[run.times.size() * 99 / 100], run.times[run.times.size() * 999 / 1000]);
    }
    CHECK(run.frames + 2 >= chunks.size());
    CHECK(run.outside_changed == 0);
    if (run.outside_changed) std::printf("  %zu pixels changed outside the rectangles\n", run.outside_changed);
    for (size_t k = 0; k < info.item_count; ++k) {
        const double fraction = run.item_keyed[k] ? double(run.item_replaced[k]) / double(run.item_keyed[k]) : 0.0;
        std::printf("  item %2zu: painted in %4zu frames, English pixels replaced %5.1f%%  %.*s\n", k, run.item_frames[k],
                    100.0 * fraction, 48, std::string(mo::ItemText(m, k)).c_str());
        CHECK(run.item_frames[k] > 0);
        if (!mo::ItemSteady(m, k)) CHECK(fraction >= 0.9);
        // No frame of the item's own with its English as clearly there as usual but left in place, and none just
        // outside them with its English at its place.
        std::vector<size_t> counts;
        for (const auto& [frame, keyed, replaced] : run.trace[k]) counts.push_back(keyed);
        std::sort(counts.begin(), counts.end());
        const size_t usual = counts.empty() ? 0 : counts[counts.size() / 2], floor = std::max<size_t>(usual / 4, 40);
        std::vector<uint32_t> left, near;
        for (const auto& [frame, keyed, replaced] : run.trace[k])
            if (keyed >= floor && replaced * 2 < keyed) left.push_back(uint32_t(frame));
        // Most of the English's own pixels keyed again at its place. Its own: keyed in at least half of its frames there,
        // but not ten frames away from them (scenery that keys like it, a light background under the text).
        for (const Run::Near& n : run.near[k]) {
            const uint32_t edge = n.side ? run.item_last[k] : run.item_first[k];
            if (n.frame + 10 == edge || n.frame == edge + 10) continue;
            const std::vector<uint16_t>& votes = run.lit[k][size_t(n.side)];
            std::vector<uint8_t> lit(votes.size());
            for (size_t i = 0; i < votes.size(); ++i) lit[i] = votes[i] * 2 >= run.lit_count[k][size_t(n.side)];
            const Run::Near* far_frame = nullptr;
            for (const Run::Near& f : run.near[k])
                if (f.side == n.side && (f.frame + 10 == edge || f.frame == edge + 10)) far_frame = &f;
            const std::vector<uint8_t>* far = far_frame ? &far_frame->keyed : nullptr;
            // The change from ten frames away must look like the English's own (a fade, not a light scene moving).
            const std::vector<uint32_t>& sum = run.luma_sum[k][size_t(n.side)];
            const double shown = std::max(1, run.lit_count[k][size_t(n.side)]);
            double sn = 0, ss = 0, nn = 0;
            if (far_frame && sum.size() == n.luma.size())
                for (size_t i = 0; i < n.luma.size(); ++i) {
                    const double a = sum[i] / shown - far_frame->luma[i], b = double(n.luma[i]) - far_frame->luma[i];
                    sn += a * b, ss += a * a, nn += b * b;
                }
            const bool alike = !far_frame || (ss > 0 && nn > 0 && sn / std::sqrt(ss * nn) >= 0.5);
            size_t own = 0, both = 0, rest = 0, rest_keyed = 0;
            for (size_t i = 0; i < lit.size() && i < n.keyed.size(); ++i) {
                if (!lit[i]) {
                    ++rest;
                    rest_keyed += n.keyed[i];
                } else if (!far || i >= far->size() || !(*far)[i]) {
                    ++own;
                    both += n.keyed[i];
                }
            }
            // ...and keyed there much more than around it (a light scene keys both alike).
            if (own >= 40 && both * 2 >= own && double(rest_keyed) / std::max<size_t>(rest, 1) * 2 < double(both) / own &&
                alike)
                near.push_back(n.frame);
        }
        if (!left.empty() || !near.empty()) {
            std::printf("    English left in %zu frames, at its place just outside in %zu:", left.size(), near.size());
            for (size_t i = 0; i < left.size() && i < 12; ++i) std::printf(" %u", left[i]);
            if (!near.empty()) std::printf(" | outside");
            for (uint32_t f : near) std::printf(" %u", f);
            std::printf("\n");
        }
        if (!mo::ItemSteady(m, k)) CHECK(left.empty() && near.empty());
    }
}

} // namespace

int main(int argc, char** argv) {
    fs::path preview, dump; // --dump DIR: raw before/after boxes of every item (offline frame-by-frame review)
    std::string only;
    std::vector<uint32_t> full_frames; // --full 10,20,30: whole before/after pictures of those frames instead
    for (int i = 1; i + 1 < argc; ++i) {
        if (!std::strcmp(argv[i], "--preview")) {
            preview = argv[++i];
        } else if (!std::strcmp(argv[i], "--dump")) {
            dump = argv[++i];
        } else if (!std::strcmp(argv[i], "--movie")) {
            only = argv[++i];
        } else if (!std::strcmp(argv[i], "--full")) {
            for (const char* p = argv[++i]; *p;) {
                char* end = nullptr;
                full_frames.push_back(uint32_t(std::strtoul(p, &end, 10)));
                p = *end ? end + 1 : end;
            }
        }
    }
    TestNames();
    TestHeadCrc();
    TestQuads();
    const char* root = std::getenv("CFB_GAME_ROOT");
    const fs::path app0 = root ? fs::path(root) : fs::path();
    if (!app0.empty() && fs::exists(app0 / "data" / "Base.cpk")) {
        const auto start = std::chrono::steady_clock::now();
        CHECK(mo::LoadFont(app0));
        std::printf("font/Catherine.ttf from Base.cpk: %.1f ms\n",
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    TestSynthetic();
    if (!app0.empty()) {
        if (!preview.empty()) fs::create_directories(preview);
        if (!dump.empty()) fs::create_directories(dump);
        CHECK(cfb_movie_overlay_ptbr_configure(app0.string().c_str()) == int(mo::MovieCount()));
        cfb_videodec_set_frame_observer(Observer);
        for (size_t m = 0; m < mo::MovieCount(); ++m)
            if (only.empty() || std::string(mo::Movie(m).name).find(only) != std::string::npos)
                TestMovie(app0, m, preview, full_frames, dump);
        cfb_videodec_set_frame_observer(nullptr);
        for (size_t m = 0; m < mo::MovieCount(); ++m)
            if (only.empty() || std::string(mo::Movie(m).name).find(only) != std::string::npos) TestFlicker(app0, m);
    } else {
        std::printf("CFB_GAME_ROOT not set: the real movies were not checked\n");
    }
    std::printf("%s (%d checks, %d failures)\n", g_failures ? "FAILED" : "OK", g_checks, g_failures);
    return g_failures != 0;
}
