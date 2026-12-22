#include "no_clothes_models.h"

#include "embedded_file.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cfb {
extern const EmbeddedFile kNoClothesAssetFiles[];
} // namespace cfb

namespace cfb::no_clothes {
namespace {

using prompts::Bytes;

constexpr size_t kMaxEntry = 64u << 20;

bool Fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return false;
}

std::span<const uint8_t> EmbeddedAsset(std::string_view name) {
    for (const EmbeddedFile* file = kNoClothesAssetFiles; file->name; ++file) {
        if (std::string_view(file->name) == name) return {file->data, file->size};
    }
    return {};
}

uint16_t Be16(const uint8_t* p) { return uint16_t(uint16_t(p[0]) << 8 | p[1]); }

uint32_t Be32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

constexpr uint16_t Rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return uint16_t((uint16_t(r >> 3) << 11) | (uint16_t(g >> 2) << 5) | (b >> 3));
}

std::string Lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return out;
}

// Replaces every DXT block of the texture with one colour; 16-bit colour is RGB565 (0xFFFF is white). The header and
// the texture's byte length stay the same, so the GFS chunk needs no rebuilding.
bool FillDds(Bytes& gfs, size_t offset, size_t size, uint16_t color, std::string* error) {
    if (size < 128 || offset > gfs.size() || size > gfs.size() - offset) {
        return Fail(error, "texture data out of range");
    }
    uint8_t* dds = gfs.data() + offset;
    if (std::memcmp(dds, "DDS ", 4) != 0) return Fail(error, "texture is not a DDS file");
    char fourcc[5] = {};
    std::memcpy(fourcc, dds + 84, 4);
    size_t block = 0;
    uint8_t pattern[16] = {};
    if (std::strcmp(fourcc, "DXT1") == 0) {
        block = 8;
        pattern[0] = uint8_t(color);
        pattern[1] = uint8_t(color >> 8);
    } else if (std::strcmp(fourcc, "DXT3") == 0) {
        block = 16;
        std::memset(pattern, 0xFF, 8);
        pattern[8] = uint8_t(color);
        pattern[9] = uint8_t(color >> 8);
    } else if (std::strcmp(fourcc, "DXT5") == 0) {
        block = 16;
        pattern[0] = 0xFF;
        pattern[1] = 0xFF;
        pattern[8] = uint8_t(color);
        pattern[9] = uint8_t(color >> 8);
    } else {
        return Fail(error, std::string("unsupported DDS format ") + fourcc);
    }
    const size_t pixels = size - 128;
    if (pixels == 0 || pixels % block != 0) return Fail(error, "unexpected DDS data size");
    for (size_t at = 0; at < pixels; at += block) std::memcpy(dds + 128 + at, pattern, block);
    return true;
}

// Copies the DXT1 texture and fills every block white, removing the baked toon shadows on the skin.
bool FlattenShadowDds(const Bytes& shadow_dds, Bytes& out, std::string* error) {
    if (shadow_dds.size() < 128 || std::memcmp(shadow_dds.data(), "DDS ", 4) != 0 ||
        std::memcmp(shadow_dds.data() + 84, "DXT1", 4) != 0)
        return Fail(error, "shadow texture is not DXT1");
    const size_t pixels = shadow_dds.size() - 128;
    if (pixels == 0 || pixels % 8 != 0) return Fail(error, "unexpected shadow DDS data size");
    out = shadow_dds;
    uint8_t pattern[8] = {0xFF, 0xFF, 0, 0, 0, 0, 0, 0};
    for (size_t at = 0; at < pixels; at += sizeof(pattern))
        std::memcpy(out.data() + 128 + at, pattern, sizeof(pattern));
    return true;
}

struct GfsChunk {
    size_t offset = 0;
    size_t length = 0;
};

bool ReadGfsChunks(const Bytes& gfs, std::map<uint32_t, GfsChunk>& chunks, std::string* error) {
    if (gfs.size() < 16 || std::memcmp(gfs.data(), "GFS0", 4) != 0) return Fail(error, "not a GFS model");
    size_t at = 16;
    while (at + 16 <= gfs.size()) {
        const uint32_t type = Be32(gfs.data() + at + 4);
        const size_t length = Be32(gfs.data() + at + 8);
        if (type == 0 && length == 0) break;
        if (length < 16 || length > gfs.size() - at) return Fail(error, "GFS chunk out of range");
        if (chunks.find(type) == chunks.end()) chunks.emplace(type, GfsChunk{at, length});
        at += length;
    }
    return true;
}

bool FindTextureData(const Bytes& gfs, const char* texture_name, size_t& offset, size_t& size,
                     std::string* error) {
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto chunk = chunks.find(0x000100FC);
    if (chunk == chunks.end() || chunk->second.length < 20) return Fail(error, "GFS texture chunk missing");
    const size_t end = chunk->second.offset + chunk->second.length;
    size_t pos = chunk->second.offset + 16;
    if (pos > end || end - pos < 4) return Fail(error, "texture table truncated");
    const uint32_t count = Be32(gfs.data() + pos);
    pos += 4;
    if (count > 4096) return Fail(error, "texture table too large");
    for (uint32_t i = 0; i < count; ++i) {
        if (pos > end || end - pos < 2) return Fail(error, "texture entry truncated");
        const size_t name_len = Be16(gfs.data() + pos);
        pos += 2;
        if (name_len > 255 || pos > end || end - pos < name_len + 6) return Fail(error, "texture entry out of range");
        const bool match = std::strlen(texture_name) == name_len &&
                           std::memcmp(gfs.data() + pos, texture_name, name_len) == 0;
        pos += name_len + 2;
        const size_t data_size = Be32(gfs.data() + pos);
        pos += 4;
        if (data_size > end - pos || end - pos - data_size < 4) return Fail(error, "texture data out of range");
        if (match) {
            offset = pos;
            size = data_size;
            return true;
        }
        pos += data_size + 4;
    }
    return Fail(error, std::string("texture ") + texture_name + " not found");
}

bool ExtractTextureDds(const Bytes& gfs, const char* texture_name, Bytes& out, std::string* error) {
    size_t offset = 0, size = 0;
    if (!FindTextureData(gfs, texture_name, offset, size, error)) return false;
    out.assign(gfs.begin() + std::ptrdiff_t(offset), gfs.begin() + std::ptrdiff_t(offset + size));
    return true;
}

struct MeshSpan {
    size_t start = 0;
    size_t end = 0;
    size_t material = 0;
    size_t vertices = 0;
    size_t indices = 0;
    uint32_t vertex_count = 0;
    uint32_t triangle_count = 0;
};

uint32_t Le32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

void PutBeFloat(uint8_t* p, float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    for (int i = 0; i < 4; ++i) p[i] = uint8_t(bits >> (24 - 8 * i));
}

bool FindMeshInPayload(const uint8_t* payload, size_t size, const char* material, MeshSpan& out,
                       std::string* error, uint32_t required_vertices = 0) {
    const size_t name_len = std::strlen(material);
    for (size_t pos = 0; pos + 22 <= size; ++pos) {
        const uint32_t flags = Be32(payload + pos);
        if ((flags & 0x1f) != 0x1f || Be32(payload + pos + 4) != 0x112) continue;
        const uint32_t triangles = Be32(payload + pos + 8);
        if (Be16(payload + pos + 12) != 1 || triangles == 0 || triangles > 40000) continue;
        const uint32_t vertices = Be32(payload + pos + 14);
        if (vertices == 0 || vertices > 20000) continue;
        if (required_vertices && vertices != required_vertices) continue;
        const size_t vertex_start = pos + 22;
        size_t index_pos = vertex_start + size_t(vertices) * 52;
        if (index_pos > size) continue;
        if (flags & 64) {
            if (size - index_pos < 8) continue;
            const uint32_t morph_count = Be32(payload + index_pos + 4);
            if (morph_count > 512) continue;
            size_t at = index_pos + 8;
            bool valid = true;
            for (uint32_t m = 0; m < morph_count; ++m) {
                if (at > size || size - at < 8) {
                    valid = false;
                    break;
                }
                const uint32_t morph_vertices = Be32(payload + at + 4);
                if (morph_vertices > 30000 || size - at - 8 < size_t(morph_vertices) * 12) {
                    valid = false;
                    break;
                }
                at += 8 + size_t(morph_vertices) * 12;
            }
            if (!valid) continue;
            index_pos = at;
        }
        const size_t material_pos = index_pos + size_t(triangles) * 6;
        if (material_pos + 2 > size || Be16(payload + material_pos) != name_len) continue;
        if (material_pos + 2 + name_len > size ||
            std::memcmp(payload + material_pos + 2, material, name_len) != 0)
            continue;
        const size_t end = material_pos + 2 + name_len + 4 + 24 + 16;
        if (end > size) continue;
        out = MeshSpan{pos, end, material_pos, vertex_start, index_pos, vertices, triangles};
        return true;
    }
    return Fail(error, std::string("mesh ") + material + " not found");
}

float BeFloat(const uint8_t* p) {
    const uint32_t bits = Be32(p);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool FillTexture(Bytes& gfs, const char* texture_name, uint16_t color, std::string* error);

uint16_t Le16(const uint8_t* p) { return uint16_t(uint16_t(p[0]) | uint16_t(p[1]) << 8); }

void Expand565(uint16_t color, uint8_t rgb[3]) {
    const uint8_t r = uint8_t((color >> 11) & 0x1F);
    const uint8_t g = uint8_t((color >> 5) & 0x3F);
    const uint8_t b = uint8_t(color & 0x1F);
    rgb[0] = uint8_t((r << 3) | (r >> 2));
    rgb[1] = uint8_t((g << 2) | (g >> 4));
    rgb[2] = uint8_t((b << 3) | (b >> 2));
}

uint16_t Pack565(const uint8_t rgb[3]) {
    return uint16_t((uint16_t(rgb[0] >> 3) << 11) | (uint16_t(rgb[1] >> 2) << 5) | (rgb[2] >> 3));
}

void Dxt1Palette(uint16_t c0, uint16_t c1, uint8_t palette[4][3]) {
    Expand565(c0, palette[0]);
    Expand565(c1, palette[1]);
    if (c0 > c1) {
        for (int i = 0; i < 3; ++i) {
            palette[2][i] = uint8_t((2 * palette[0][i] + palette[1][i] + 1) / 3);
            palette[3][i] = uint8_t((palette[0][i] + 2 * palette[1][i] + 1) / 3);
        }
    } else {
        for (int i = 0; i < 3; ++i) palette[2][i] = uint8_t((palette[0][i] + palette[1][i]) / 2);
        palette[3][0] = palette[3][1] = palette[3][2] = 0;
    }
}

void DecodeDxt1Block(const uint8_t* block, uint8_t pixels[4][4][3]) {
    const uint16_t c0 = Le16(block), c1 = Le16(block + 2);
    uint8_t palette[4][3];
    Dxt1Palette(c0, c1, palette);
    const uint32_t indices = Le32(block + 4);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const int index = int((indices >> (2 * (y * 4 + x))) & 3);
            for (int c = 0; c < 3; ++c) pixels[y][x][c] = palette[index][c];
        }
    }
}

void EncodeDxt1Block(const uint8_t pixels[4][4][3], uint8_t* block) {
    int high = 0, low = 0, high_lum = -1, low_lum = 1 << 30;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const uint8_t* p = pixels[y][x];
            const int lum = 299 * int(p[0]) + 587 * int(p[1]) + 114 * int(p[2]);
            if (lum > high_lum) {
                high_lum = lum;
                high = y * 4 + x;
            }
            if (lum < low_lum) {
                low_lum = lum;
                low = y * 4 + x;
            }
        }
    }
    uint16_t c0 = Pack565(pixels[high / 4][high % 4]);
    uint16_t c1 = Pack565(pixels[low / 4][low % 4]);
    if (c0 < c1) std::swap(c0, c1);
    uint8_t palette[4][3];
    Dxt1Palette(c0, c1, palette);
    const int palette_count = c0 == c1 ? 1 : (c0 > c1 ? 4 : 3);
    uint32_t bits = 0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const uint8_t* p = pixels[y][x];
            int best = 0, best_dist = 1 << 30;
            for (int i = 0; i < palette_count; ++i) {
                const int dr = int(p[0]) - palette[i][0];
                const int dg = int(p[1]) - palette[i][1];
                const int db = int(p[2]) - palette[i][2];
                const int dist = dr * dr + dg * dg + db * db;
                if (dist < best_dist) {
                    best_dist = dist;
                    best = i;
                }
            }
            bits |= uint32_t(best) << (2 * (y * 4 + x));
        }
    }
    block[0] = uint8_t(c0);
    block[1] = uint8_t(c0 >> 8);
    block[2] = uint8_t(c1);
    block[3] = uint8_t(c1 >> 8);
    block[4] = uint8_t(bits);
    block[5] = uint8_t(bits >> 8);
    block[6] = uint8_t(bits >> 16);
    block[7] = uint8_t(bits >> 24);
}

float SmoothStep(float edge0, float edge1, float x) {
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void BlendRgb(float rgb[3], float r, float g, float b, float alpha) {
    if (alpha <= 0.0f) return;
    rgb[0] = rgb[0] * (1.0f - alpha) + r * alpha;
    rgb[1] = rgb[1] * (1.0f - alpha) + g * alpha;
    rgb[2] = rgb[2] * (1.0f - alpha) + b * alpha;
}

float VulvaCenterX(float v) {
    static constexpr float kPoints[][2] = {
        {0.8790f, 0.01244f}, {0.8889f, 0.01186f}, {0.8996f, 0.01101f}, {0.9113f, 0.01002f},
        {0.9214f, 0.00963f}, {0.9319f, 0.00954f}, {0.9414f, 0.00966f}, {0.9589f, 0.01124f},
    };
    const size_t count = sizeof(kPoints) / sizeof(kPoints[0]);
    if (v <= kPoints[0][0]) return kPoints[0][1] * 1024.0f;
    for (size_t i = 1; i < count; ++i) {
        if (v <= kPoints[i][0]) {
            const float t = (v - kPoints[i - 1][0]) / (kPoints[i][0] - kPoints[i - 1][0]);
            return (kPoints[i - 1][1] + (kPoints[i][1] - kPoints[i - 1][1]) * t) * 1024.0f;
        }
    }
    return kPoints[count - 1][1] * 1024.0f;
}

// Coordinates are in a normalized 1024x2048 painting space. The bodies map both sides to the same UVs, so one painted
// areola covers both breasts and a half-profile vulva is mirrored across the body midline.
void PaintSkinDetails(float x, float y, float rgb[3], float nipple_u, float nipple_v, float areola) {
    const float nx = nipple_u * 1024.0f, ny = nipple_v * 2048.0f;
    const float dx = x - nx, dy = y - ny;
    const float r = std::sqrt(dx * dx + dy * dy);
    BlendRgb(rgb, 227.0f, 156.0f, 148.0f, (1.0f - SmoothStep(areola * 0.55f, areola, r)) * 0.66f);
    BlendRgb(rgb, 208.0f, 123.0f, 122.0f, (1.0f - SmoothStep(areola * 0.20f, areola * 0.52f, r)) * 0.60f);
    const float bud_r = std::sqrt(dx * dx + (dy / 1.12f) * (dy / 1.12f));
    BlendRgb(rgb, 181.0f, 84.0f, 98.0f, (1.0f - SmoothStep(areola * 0.18f, areola * 0.34f, bud_r)) * 0.90f);
    BlendRgb(rgb, 158.0f, 67.0f, 84.0f, (1.0f - SmoothStep(areola * 0.06f, areola * 0.16f, bud_r)) * 0.55f);

    const float v = y / 2048.0f;
    const float dxv = x - VulvaCenterX(v);
    const float vv = (v - 0.9450f) / 0.0250f;
    const float taper = std::pow(std::clamp(1.0f - vv * vv, 0.0f, 1.0f), 0.65f);
    if (dxv >= -1.0f && taper > 0.0f) {
        const float w0 = dxv / 52.0f;
        const float mound = std::exp(-(w0 * w0 * 1.5f + vv * vv * 1.4f)) * std::sqrt(taper);
        BlendRgb(rgb, 226.0f, 158.0f, 152.0f, mound * 0.45f);
        const float tsqrt = std::sqrt(std::max(taper, 0.05f));
        const float outer_c = 16.0f * tsqrt;
        const float outer_w = 18.0f * std::sqrt(std::max(taper, 0.10f));
        const float outer = std::exp(-std::pow((dxv - outer_c) / outer_w, 2.0f)) * taper;
        BlendRgb(rgb, 198.0f, 112.0f, 118.0f, outer * 0.55f);
        const float inner_c = 7.0f * tsqrt;
        const float inner_w = 9.0f * std::sqrt(std::max(taper, 0.12f));
        const float inner = std::exp(-std::pow((dxv - inner_c) / inner_w, 2.0f)) * taper;
        BlendRgb(rgb, 168.0f, 88.0f, 102.0f, inner * 0.65f);
        const float core = std::exp(-std::pow((dxv - 2.5f) / 9.0f, 2.0f)) * taper;
        BlendRgb(rgb, 140.0f, 65.0f, 80.0f, core * 0.45f);
        const float crease = std::exp(-std::pow((dxv - 3.2f) / 4.6f, 2.0f)) * std::sqrt(taper);
        BlendRgb(rgb, 108.0f, 42.0f, 58.0f, crease * 0.85f);
    }

    const float vb = (v - 0.9090f) / 0.0500f;
    const float butt_taper = std::clamp(1.0f - vb * vb, 0.0f, 1.0f);
    const float dxb = x - 0.5048f * 1024.0f;
    if (dxb <= 1.0f && butt_taper > 0.0f) {
        const float tb = std::pow(butt_taper, 0.6f);
        const float wb = dxb / -36.0f;
        const float mound = std::exp(-(wb * wb * 1.3f + vb * vb * 1.2f)) * tb;
        BlendRgb(rgb, 196.0f, 132.0f, 120.0f, mound * 0.38f);
        const float core = std::exp(-std::pow((dxb + 2.5f) / 10.0f, 2.0f)) * tb;
        BlendRgb(rgb, 150.0f, 86.0f, 78.0f, core * 0.40f);
        const float crease = std::exp(-std::pow((dxb + 3.0f) / 4.5f, 2.0f)) * tb;
        BlendRgb(rgb, 108.0f, 58.0f, 55.0f, crease * 0.82f);
    }
}

bool OverlapsBox(float u0, float u1, float v0, float v1, const float box[4]) {
    return u1 >= box[0] && u0 <= box[1] && v1 >= box[2] && v0 <= box[3];
}

// Feathers the horizontal texture-atlas border that crosses the neck UVs so the skin color stays continuous.
bool FeatherSkinSeamDxt1(uint8_t* dds, size_t size, std::string* error) {
    if (size < 128 || std::memcmp(dds, "DDS ", 4) != 0 || std::memcmp(dds + 84, "DXT1", 4) != 0)
        return Fail(error, "skin texture is not DXT1");
    const uint32_t width = Le32(dds + 16), height = Le32(dds + 12);
    if (width == 0 || height == 0 || width > 8192 || height > 8192)
        return Fail(error, "skin texture size invalid");
    const uint32_t blocks_w = (width + 3) / 4, blocks_h = (height + 3) / 4;
    const size_t top_bytes = size_t(blocks_w) * blocks_h * 8;
    if (size - 128 < top_bytes) return Fail(error, "skin texture data too small");
    std::vector<uint8_t> pixels(size_t(width) * height * 3);
    uint8_t* base = dds + 128;
    for (uint32_t by = 0; by < blocks_h; ++by) {
        for (uint32_t bx = 0; bx < blocks_w; ++bx) {
            uint8_t p[4][4][3];
            DecodeDxt1Block(base + (size_t(by) * blocks_w + bx) * 8, p);
            for (uint32_t yy = 0; yy < 4; ++yy) {
                const uint32_t py = by * 4 + yy;
                if (py >= height) continue;
                for (uint32_t xx = 0; xx < 4; ++xx) {
                    const uint32_t px = bx * 4 + xx;
                    if (px >= width) continue;
                    for (int c = 0; c < 3; ++c) pixels[(size_t(py) * width + px) * 3 + c] = p[yy][xx][c];
                }
            }
        }
    }
    const int seam = int(0.2318f * float(height) + 0.5f);
    const int band = std::max(3, int(0.012f * float(height) + 0.5f));
    const int y0 = std::max(1, seam - 2 * band), y1 = std::min(int(height) - 2, seam + band);
    if (y1 > y0 + 1) {
        for (uint32_t px = 0; px < width; ++px) {
            uint8_t bottom[3];
            for (int c = 0; c < 3; ++c) bottom[c] = pixels[(size_t(y1) * width + px) * 3 + c];
            for (int py = y0 + 1; py < y1; ++py) {
                const float t = float(py - y0) / float(y1 - y0);
                const float w = SmoothStep(0.0f, 0.55f, t);
                for (int c = 0; c < 3; ++c) {
                    uint8_t& dst = pixels[(size_t(py) * width + px) * 3 + c];
                    dst = uint8_t(float(dst) * (1.0f - w) + float(bottom[c]) * w + 0.5f);
                }
            }
        }
        const uint32_t by0 = uint32_t(y0) / 4, by1 = std::min(blocks_h - 1, uint32_t(y1) / 4);
        for (uint32_t by = by0; by <= by1; ++by) {
            for (uint32_t bx = 0; bx < blocks_w; ++bx) {
                uint8_t p[4][4][3];
                for (uint32_t yy = 0; yy < 4; ++yy) {
                    const uint32_t py = std::min(by * 4 + yy, height - 1);
                    for (uint32_t xx = 0; xx < 4; ++xx) {
                        const uint32_t px = std::min(bx * 4 + xx, width - 1);
                        for (int c = 0; c < 3; ++c) p[yy][xx][c] = pixels[(size_t(py) * width + px) * 3 + c];
                    }
                }
                EncodeDxt1Block(p, base + (size_t(by) * blocks_w + bx) * 8);
            }
        }
    }
    return true;
}

// Paints the nipples, vulva and gluteal cleft into every mip level of a DXT1 skin DDS and optionally applies a tint.
bool PaintSkinDds(uint8_t* dds, size_t size, float nipple_u, float nipple_v, float areola, const float gain[3],
                  std::string* error) {
    if (size < 128) return Fail(error, "skin texture data too small");
    if (std::memcmp(dds, "DDS ", 4) != 0 || std::memcmp(dds + 84, "DXT1", 4) != 0)
        return Fail(error, "skin texture is not DXT1");
    const uint32_t base_width = Le32(dds + 16), base_height = Le32(dds + 12);
    if (base_width == 0 || base_height == 0 || base_width > 8192 || base_height > 8192)
        return Fail(error, "skin texture size invalid");
    if (!FeatherSkinSeamDxt1(dds, size, error)) return false;
    const bool tint = gain && (gain[0] != 1.0f || gain[1] != 1.0f || gain[2] != 1.0f);
    static constexpr float kNippleBox[4] = {0.040f, 0.160f, 0.500f, 0.700f};
    static constexpr float kVulvaBox[4] = {0.000f, 0.100f, 0.900f, 0.995f};
    static constexpr float kButtBox[4] = {0.400f, 0.515f, 0.845f, 0.975f};
    size_t at = 128, left = size - 128;
    for (int level = 0; left > 0 && level < 16; ++level) {
        const uint32_t level_width = std::max(1u, base_width >> level);
        const uint32_t level_height = std::max(1u, base_height >> level);
        const uint32_t blocks_w = (level_width + 3) / 4, blocks_h = (level_height + 3) / 4;
        const size_t blocks = size_t(blocks_w) * blocks_h;
        if (blocks == 0 || blocks > left / 8) return Fail(error, "skin texture mip chain invalid");
        const uint32_t samples = level == 0 ? 1u : (level == 1 ? 2u : 8u);
        for (uint32_t by = 0; by < blocks_h; ++by) {
            for (uint32_t bx = 0; bx < blocks_w; ++bx) {
                uint8_t* block = dds + at;
                const float u0 = float(bx * 4) / float(level_width);
                const float u1 = float(std::min(level_width, bx * 4 + 4)) / float(level_width);
                const float v0 = float(by * 4) / float(level_height);
                const float v1 = float(std::min(level_height, by * 4 + 4)) / float(level_height);
                const bool paint = OverlapsBox(u0, u1, v0, v1, kNippleBox) ||
                                   OverlapsBox(u0, u1, v0, v1, kVulvaBox) || OverlapsBox(u0, u1, v0, v1, kButtBox);
                if (!paint && !tint) {
                    at += 8;
                    left -= 8;
                    continue;
                }
                uint8_t pixels[4][4][3];
                DecodeDxt1Block(block, pixels);
                for (int y = 0; y < 4; ++y) {
                    for (int x = 0; x < 4; ++x) {
                        float base_color[3];
                        for (int c = 0; c < 3; ++c) {
                            const float value = float(pixels[y][x][c]) * (tint ? gain[c] : 1.0f);
                            base_color[c] = std::min(255.0f, value);
                        }
                        if (!paint) {
                            for (int c = 0; c < 3; ++c) pixels[y][x][c] = uint8_t(base_color[c] + 0.5f);
                            continue;
                        }
                        const uint32_t px = std::min<uint32_t>(bx * 4 + uint32_t(x), level_width - 1);
                        const uint32_t py = std::min<uint32_t>(by * 4 + uint32_t(y), level_height - 1);
                        float sum[3] = {0.0f, 0.0f, 0.0f};
                        for (uint32_t sy = 0; sy < samples; ++sy) {
                            for (uint32_t sx = 0; sx < samples; ++sx) {
                                const float u = (float(px) + (float(sx) + 0.5f) / float(samples)) /
                                                float(level_width);
                                const float v = (float(py) + (float(sy) + 0.5f) / float(samples)) /
                                                float(level_height);
                                float sample[3] = {base_color[0], base_color[1], base_color[2]};
                                PaintSkinDetails(u * 1024.0f, v * 2048.0f, sample, nipple_u, nipple_v, areola);
                                for (int c = 0; c < 3; ++c) sum[c] += sample[c];
                            }
                        }
                        const float total = float(samples * samples);
                        for (int c = 0; c < 3; ++c)
                            pixels[y][x][c] = uint8_t(std::clamp(sum[c] / total, 0.0f, 255.0f) + 0.5f);
                    }
                }
                EncodeDxt1Block(pixels, block);
                at += 8;
                left -= 8;
            }
        }
    }
    if (left != 0) return Fail(error, "skin texture mip chain truncated");
    return true;
}

// Rebuilds target DDS blocks for every mip level from the source DDS top mip.
bool ResampleDxt1(uint8_t* target, size_t target_size, const uint8_t* source, size_t source_size,
                  std::string* error) {
    if (target_size < 128 || source_size < 128) return Fail(error, "DDS too small");
    if (std::memcmp(target, "DDS ", 4) != 0 || std::memcmp(source, "DDS ", 4) != 0)
        return Fail(error, "texture is not a DDS file");
    if (std::memcmp(target + 84, "DXT1", 4) != 0 || std::memcmp(source + 84, "DXT1", 4) != 0)
        return Fail(error, "texture is not DXT1");
    const uint32_t target_width = Le32(target + 16), target_height = Le32(target + 12);
    const uint32_t source_width = Le32(source + 16), source_height = Le32(source + 12);
    if (target_width == 0 || target_height == 0 || source_width == 0 || source_height == 0)
        return Fail(error, "DDS dimensions invalid");
    const uint32_t source_blocks_w = (source_width + 3) / 4, source_blocks_h = (source_height + 3) / 4;
    if (source_size < 128 + size_t(source_blocks_w) * source_blocks_h * 8)
        return Fail(error, "source DDS data too small");
    const uint8_t* source_pixels = source + 128;
    uint8_t* target_pixels = target + 128;
    const size_t pixel_bytes = target_size - 128;
    size_t produced = 0;
    for (uint32_t level = 0; produced < pixel_bytes && level < 32; ++level) {
        const uint32_t width = std::max(1u, target_width >> level);
        const uint32_t height = std::max(1u, target_height >> level);
        const uint32_t blocks_w = (width + 3) / 4, blocks_h = (height + 3) / 4;
        for (uint32_t y = 0; y < blocks_h; ++y) {
            const uint32_t sy = std::min(source_blocks_h - 1, uint32_t(uint64_t(y) * source_blocks_h / blocks_h));
            for (uint32_t x = 0; x < blocks_w; ++x) {
                const uint32_t sx =
                    std::min(source_blocks_w - 1, uint32_t(uint64_t(x) * source_blocks_w / blocks_w));
                if (produced + 8 > pixel_bytes) return Fail(error, "skin texture size differs");
                std::memcpy(target_pixels + produced,
                            source_pixels + (size_t(sy) * source_blocks_w + sx) * 8, 8);
                produced += 8;
            }
        }
    }
    if (produced != pixel_bytes) return Fail(error, "skin texture size differs");
    return true;
}

bool GrayscaleDxt1(uint8_t* dds, size_t size, std::string* error) {
    if (size < 128 || std::memcmp(dds, "DDS ", 4) != 0 || std::memcmp(dds + 84, "DXT1", 4) != 0)
        return Fail(error, "texture is not DXT1");
    const uint32_t width = Le32(dds + 16), height = Le32(dds + 12);
    if (width == 0 || height == 0 || width > 8192 || height > 8192)
        return Fail(error, "DXT1 texture size invalid");
    size_t at = 128, left = size - 128;
    for (uint32_t level = 0; left > 0 && level < 32; ++level) {
        const uint32_t w = std::max(1u, width >> level), h = std::max(1u, height >> level);
        const uint32_t blocks_w = (w + 3) / 4, blocks_h = (h + 3) / 4;
        const size_t blocks = size_t(blocks_w) * blocks_h;
        if (blocks == 0 || blocks > left / 8) return Fail(error, "DXT1 mip chain truncated");
        for (size_t b = 0; b < blocks; ++b) {
            uint8_t* block = dds + at + b * 8;
            uint8_t pixels[4][4][3];
            DecodeDxt1Block(block, pixels);
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    const int luma =
                        (299 * int(pixels[y][x][0]) + 587 * int(pixels[y][x][1]) + 114 * int(pixels[y][x][2]) + 500) /
                        1000;
                    pixels[y][x][0] = pixels[y][x][1] = pixels[y][x][2] = uint8_t(luma);
                }
            }
            EncodeDxt1Block(pixels, block);
        }
        at += blocks * 8;
        left -= blocks * 8;
    }
    if (left != 0) return Fail(error, "DXT1 mip chain size differs");
    return true;
}

// Applies a per-channel skin tone curve to every DXT1 mip level of a DDS.
bool GradeDxt1Dds(uint8_t* dds, size_t size, const float scale[3], const float gamma[3], std::string* error) {
    if (size < 128 || std::memcmp(dds, "DDS ", 4) != 0 || std::memcmp(dds + 84, "DXT1", 4) != 0)
        return Fail(error, "texture is not DXT1");
    const uint32_t width = Le32(dds + 16), height = Le32(dds + 12);
    if (width == 0 || height == 0 || width > 8192 || height > 8192)
        return Fail(error, "DXT1 texture size invalid");
    uint8_t lut[3][256];
    for (int c = 0; c < 3; ++c) {
        for (int i = 0; i < 256; ++i) {
            const float normalized = std::pow(float(i) / 255.0f, gamma[c]);
            lut[c][i] = uint8_t(std::clamp(255.0f * scale[c] * normalized, 0.0f, 255.0f) + 0.5f);
        }
    }
    size_t at = 128, left = size - 128;
    for (uint32_t level = 0; left > 0 && level < 32; ++level) {
        const uint32_t w = std::max(1u, width >> level), h = std::max(1u, height >> level);
        const uint32_t blocks_w = (w + 3) / 4, blocks_h = (h + 3) / 4;
        const size_t blocks = size_t(blocks_w) * blocks_h;
        if (blocks == 0 || blocks > left / 8) return Fail(error, "DXT1 mip chain truncated");
        for (size_t b = 0; b < blocks; ++b) {
            uint8_t* block = dds + at + b * 8;
            uint8_t pixels[4][4][3];
            DecodeDxt1Block(block, pixels);
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    for (int c = 0; c < 3; ++c) pixels[y][x][c] = lut[c][pixels[y][x][c]];
                }
            }
            EncodeDxt1Block(pixels, block);
        }
        at += blocks * 8;
        left -= blocks * 8;
    }
    if (left != 0) return Fail(error, "DXT1 mip chain size differs");
    return true;
}

// Applies a per-channel skin tint to every DXT1 mip level of a DDS.
bool TintDxt1Dds(uint8_t* dds, size_t size, const float gain[3], std::string* error) {
    if (size < 128 || std::memcmp(dds, "DDS ", 4) != 0 || std::memcmp(dds + 84, "DXT1", 4) != 0)
        return Fail(error, "texture is not DXT1");
    const uint32_t width = Le32(dds + 16), height = Le32(dds + 12);
    if (width == 0 || height == 0 || width > 8192 || height > 8192)
        return Fail(error, "DXT1 texture size invalid");
    size_t at = 128, left = size - 128;
    for (uint32_t level = 0; left > 0 && level < 32; ++level) {
        const uint32_t w = std::max(1u, width >> level), h = std::max(1u, height >> level);
        const uint32_t blocks_w = (w + 3) / 4, blocks_h = (h + 3) / 4;
        const size_t blocks = size_t(blocks_w) * blocks_h;
        if (blocks == 0 || blocks > left / 8) return Fail(error, "DXT1 mip chain truncated");
        for (size_t b = 0; b < blocks; ++b) {
            uint8_t* block = dds + at + b * 8;
            uint8_t pixels[4][4][3];
            DecodeDxt1Block(block, pixels);
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    for (int c = 0; c < 3; ++c) {
                        pixels[y][x][c] =
                            uint8_t(std::clamp(float(pixels[y][x][c]) * gain[c], 0.0f, 255.0f) + 0.5f);
                    }
                }
            }
            EncodeDxt1Block(pixels, block);
        }
        at += blocks * 8;
        left -= blocks * 8;
    }
    if (left != 0) return Fail(error, "DXT1 mip chain size differs");
    return true;
}

bool CleanVincentBodyTexture(Bytes& dds, std::string* error, std::vector<uint8_t>* out_mask = nullptr,
                             uint32_t* out_width = nullptr, uint32_t* out_height = nullptr) {
    if (dds.size() < 128 || std::memcmp(dds.data(), "DDS ", 4) != 0 || std::memcmp(dds.data() + 84, "DXT1", 4) != 0)
        return Fail(error, "Vincent body texture is not DXT1");
    const uint32_t width = Le32(dds.data() + 16), height = Le32(dds.data() + 12);
    if (width == 0 || height == 0 || width > 4096 || height > 4096)
        return Fail(error, "Vincent body texture size invalid");
    const uint32_t blocks_w = (width + 3) / 4, blocks_h = (height + 3) / 4;
    if (size_t(blocks_w) * blocks_h * 8 > dds.size() - 128)
        return Fail(error, "Vincent body texture data too small");
    std::vector<uint8_t> pixels(size_t(width) * height * 3, 0);
    uint8_t* base = dds.data() + 128;
    for (uint32_t by = 0; by < blocks_h; ++by) {
        for (uint32_t bx = 0; bx < blocks_w; ++bx) {
            uint8_t p[4][4][3];
            DecodeDxt1Block(base + (size_t(by) * blocks_w + bx) * 8, p);
            for (uint32_t yy = 0; yy < 4; ++yy) {
                const uint32_t py = by * 4 + yy;
                if (py >= height) continue;
                for (uint32_t xx = 0; xx < 4; ++xx) {
                    const uint32_t px = bx * 4 + xx;
                    if (px >= width) continue;
                    for (int c = 0; c < 3; ++c) pixels[(size_t(py) * width + px) * 3 + c] = p[yy][xx][c];
                }
            }
        }
    }
    std::vector<uint8_t> mask(size_t(width) * height, 0);
    const uint32_t x0 = width * 28 / 100, x1 = width;
    const uint32_t y0 = height * 45 / 100, y1 = height * 77 / 100;
    for (uint32_t py = y0; py < y1; ++py) {
        uint32_t lo = width, hi = 0;
        for (uint32_t px = x0; px < x1; ++px) {
            const uint8_t* p = pixels.data() + (size_t(py) * width + px) * 3;
            const int r = p[0], g = p[1], b = p[2];
            const bool skin = r > 80 && r - g >= 10 && g - b >= 5;
            if (!skin) {
                mask[size_t(py) * width + px] = 1;
                lo = std::min(lo, px);
                hi = px;
            }
        }
        if (lo < width && hi > lo + 2)
            for (uint32_t px = lo; px <= hi; ++px) mask[size_t(py) * width + px] = 1;
    }
    if (out_mask) *out_mask = mask;
    if (out_width) *out_width = width;
    if (out_height) *out_height = height;
    static constexpr uint8_t kFallback[3] = {188, 155, 124};
    for (uint32_t py = y0; py < y1; ++py) {
        uint32_t px = x0;
        while (px < x1) {
            if (!mask[size_t(py) * width + px]) {
                ++px;
                continue;
            }
            const uint32_t left = px;
            while (px < x1 && mask[size_t(py) * width + px]) ++px;
            const uint32_t right = px;
            const bool has_left = left > 0, has_right = right < width;
            const uint8_t* left_px =
                has_left ? pixels.data() + (size_t(py) * width + size_t(left - 1)) * 3 : kFallback;
            const uint8_t* right_px =
                has_right ? pixels.data() + (size_t(py) * width + size_t(right)) * 3 : kFallback;
            for (uint32_t x = left; x < right; ++x) {
                uint8_t* dst = pixels.data() + (size_t(py) * width + size_t(x)) * 3;
                for (int c = 0; c < 3; ++c) {
                    float value = kFallback[c];
                    if (has_left && has_right) {
                        const float t = float(x - left + 1) / float(right - left + 1);
                        value = float(left_px[c]) * (1.0f - t) + float(right_px[c]) * t;
                    } else if (has_left) {
                        value = left_px[c];
                    } else if (has_right) {
                        value = right_px[c];
                    }
                    dst[c] = uint8_t(std::clamp(value, 0.0f, 255.0f) + 0.5f);
                }
            }
        }
    }
    for (uint32_t by = 0; by < blocks_h; ++by) {
        for (uint32_t bx = 0; bx < blocks_w; ++bx) {
            uint8_t p[4][4][3];
            for (uint32_t yy = 0; yy < 4; ++yy) {
                const uint32_t py = std::min(by * 4 + yy, height - 1);
                for (uint32_t xx = 0; xx < 4; ++xx) {
                    const uint32_t px = std::min(bx * 4 + xx, width - 1);
                    for (int c = 0; c < 3; ++c) p[yy][xx][c] = pixels[(size_t(py) * width + px) * 3 + c];
                }
            }
            EncodeDxt1Block(p, base + (size_t(by) * blocks_w + bx) * 8);
        }
    }
    return true;
}

bool CleanVincentShadowTexture(Bytes& dds, const uint8_t* color_mask, uint32_t color_width, uint32_t color_height,
                               std::string* error) {
    if (dds.size() < 128 || std::memcmp(dds.data(), "DDS ", 4) != 0 || std::memcmp(dds.data() + 84, "DXT1", 4) != 0)
        return Fail(error, "Vincent shadow texture is not DXT1");
    const uint32_t width = Le32(dds.data() + 16), height = Le32(dds.data() + 12);
    if (width == 0 || height == 0 || width > 4096 || height > 4096)
        return Fail(error, "Vincent shadow texture size invalid");
    const uint32_t blocks_w = (width + 3) / 4, blocks_h = (height + 3) / 4;
    if (size_t(blocks_w) * blocks_h * 8 > dds.size() - 128)
        return Fail(error, "Vincent shadow texture data too small");
    std::vector<uint8_t> pixels(size_t(width) * height * 3, 0);
    uint8_t* base = dds.data() + 128;
    for (uint32_t by = 0; by < blocks_h; ++by) {
        for (uint32_t bx = 0; bx < blocks_w; ++bx) {
            uint8_t p[4][4][3];
            DecodeDxt1Block(base + (size_t(by) * blocks_w + bx) * 8, p);
            for (uint32_t yy = 0; yy < 4; ++yy) {
                const uint32_t py = by * 4 + yy;
                if (py >= height) continue;
                for (uint32_t xx = 0; xx < 4; ++xx) {
                    const uint32_t px = bx * 4 + xx;
                    if (px >= width) continue;
                    for (int c = 0; c < 3; ++c) pixels[(size_t(py) * width + px) * 3 + c] = p[yy][xx][c];
                }
            }
        }
    }
    if (color_mask && color_width && color_height) {
        for (uint32_t py = 0; py < height; ++py) {
            const uint32_t cy = std::min(color_height - 1, uint32_t(uint64_t(py) * color_height / height));
            for (uint32_t px = 0; px < width; ++px) {
                const uint32_t cx = std::min(color_width - 1, uint32_t(uint64_t(px) * color_width / width));
                if (!color_mask[size_t(cy) * color_width + cx]) continue;
                for (int c = 0; c < 3; ++c) pixels[(size_t(py) * width + px) * 3 + c] = 255;
            }
        }
    }
    for (uint32_t by = 0; by < blocks_h; ++by) {
        for (uint32_t bx = 0; bx < blocks_w; ++bx) {
            uint8_t p[4][4][3];
            for (uint32_t yy = 0; yy < 4; ++yy) {
                const uint32_t py = std::min(by * 4 + yy, height - 1);
                for (uint32_t xx = 0; xx < 4; ++xx) {
                    const uint32_t px = std::min(bx * 4 + xx, width - 1);
                    for (int c = 0; c < 3; ++c) p[yy][xx][c] = pixels[(size_t(py) * width + px) * 3 + c];
                }
            }
            EncodeDxt1Block(p, base + (size_t(by) * blocks_w + bx) * 8);
        }
    }
    return true;
}

// Replaces the painted stockings, shoes and accessories of the c04 nude body texture with skin, filling each clothing
// run row by row from its adjacent original skin so the thigh/waist seams stay invisible.
bool CleanSourceSkinDds(Bytes& dds, std::string* error) {
    if (dds.size() < 128 || std::memcmp(dds.data(), "DDS ", 4) != 0 ||
        std::memcmp(dds.data() + 84, "DXT1", 4) != 0)
        return Fail(error, "source skin texture is not DXT1");
    const uint32_t width = Le32(dds.data() + 16), height = Le32(dds.data() + 12);
    if (width == 0 || height == 0 || width > 4096 || height > 4096)
        return Fail(error, "source skin texture size invalid");
    const uint32_t blocks_w = (width + 3) / 4, blocks_h = (height + 3) / 4;
    const size_t blocks = size_t(blocks_w) * blocks_h;
    if (blocks == 0 || blocks > (dds.size() - 128) / 8)
        return Fail(error, "source skin texture data too small");
    const size_t count = size_t(width) * height;
    std::vector<uint8_t> pixels(count * 3, 0);
    uint8_t* base = dds.data() + 128;
    for (uint32_t by = 0; by < blocks_h; ++by) {
        for (uint32_t bx = 0; bx < blocks_w; ++bx) {
            uint8_t p[4][4][3];
            DecodeDxt1Block(base + (size_t(by) * blocks_w + bx) * 8, p);
            for (uint32_t yy = 0; yy < 4; ++yy) {
                const uint32_t py = by * 4 + yy;
                if (py >= height) continue;
                for (uint32_t xx = 0; xx < 4; ++xx) {
                    const uint32_t px = bx * 4 + xx;
                    if (px >= width) continue;
                    for (int c = 0; c < 3; ++c) pixels[(size_t(py) * width + px) * 3 + c] = p[yy][xx][c];
                }
            }
        }
    }
    std::vector<uint8_t> mask(count, 0), horizontal(count, 0), dilated(count, 0);
    for (uint32_t py = 0; py < height; ++py) {
        for (uint32_t px = 0; px < width; ++px) {
            const uint8_t* p = pixels.data() + (size_t(py) * width + px) * 3;
            const float r = p[0], g = p[1], bl = p[2];
            const bool skin = r > 135.0f && r >= g - 2.0f && g >= bl - 6.0f && (r - bl) > 14.0f &&
                              (r - g) > 3.0f;
            mask[size_t(py) * width + px] = skin ? 0 : 1;
        }
    }
    const int radius = 12;
    for (uint32_t py = 0; py < height; ++py) {
        const uint8_t* row = mask.data() + size_t(py) * width;
        uint8_t* out = horizontal.data() + size_t(py) * width;
        for (uint32_t px = 0; px < width; ++px) {
            const uint32_t x0 = px > uint32_t(radius) ? px - radius : 0;
            const uint32_t x1 = std::min(width, px + radius + 1);
            bool any = false;
            for (uint32_t q = x0; q < x1 && !any; ++q) any = row[q] != 0;
            out[px] = any ? 1 : 0;
        }
    }
    for (uint32_t px = 0; px < width; ++px) {
        int active = 0;
        for (uint32_t py = 0; py < height; ++py) {
            if (py == 0) {
                for (uint32_t q = 0; q < std::min(height, uint32_t(radius + 1)); ++q)
                    active += horizontal[size_t(q) * width + px] != 0;
            } else {
                if (py + radius < height) active += horizontal[size_t(py + radius) * width + px] != 0;
                if (py > uint32_t(radius)) active -= horizontal[size_t(py - radius - 1) * width + px] != 0;
            }
            dilated[size_t(py) * width + px] = active > 0 ? 1 : 0;
        }
    }
    static constexpr uint8_t kFallback[3] = {231, 207, 180};
    for (uint32_t py = 0; py < height; ++py) {
        int px = 0;
        while (px < int(width)) {
            if (!dilated[size_t(py) * width + px]) {
                ++px;
                continue;
            }
            const int left = px;
            while (px < int(width) && dilated[size_t(py) * width + px]) ++px;
            const int right = px;
            const bool has_left = left > 0, has_right = right < int(width);
            const uint8_t* left_px =
                has_left ? pixels.data() + (size_t(py) * width + size_t(left - 1)) * 3 : kFallback;
            const uint8_t* right_px =
                has_right ? pixels.data() + (size_t(py) * width + size_t(right)) * 3 : kFallback;
            for (int x = left; x < right; ++x) {
                uint8_t* dst = pixels.data() + (size_t(py) * width + size_t(x)) * 3;
                for (int c = 0; c < 3; ++c) {
                    float value = kFallback[c];
                    if (has_left && has_right) {
                        const float t = float(x - left + 1) / float(right - left + 1);
                        value = float(left_px[c]) * (1.0f - t) + float(right_px[c]) * t;
                    } else if (has_left) {
                        value = left_px[c];
                    } else if (has_right) {
                        value = right_px[c];
                    }
                    dst[c] = uint8_t(std::clamp(value, 0.0f, 255.0f) + 0.5f);
                }
            }
        }
    }
    for (uint32_t by = 0; by < blocks_h; ++by) {
        for (uint32_t bx = 0; bx < blocks_w; ++bx) {
            uint8_t p[4][4][3];
            for (uint32_t yy = 0; yy < 4; ++yy) {
                const uint32_t py = std::min(by * 4 + yy, height - 1);
                for (uint32_t xx = 0; xx < 4; ++xx) {
                    const uint32_t px = std::min(bx * 4 + xx, width - 1);
                    for (int c = 0; c < 3; ++c) p[yy][xx][c] = pixels[(size_t(py) * width + px) * 3 + c];
                }
            }
            EncodeDxt1Block(p, base + (size_t(by) * blocks_w + bx) * 8);
        }
    }
    return true;
}

bool MakeFullMipDxt1Dds(const Bytes& source_dds, Bytes& out_dds, std::string* error) {
    if (source_dds.size() < 128 || std::memcmp(source_dds.data(), "DDS ", 4) != 0 ||
        std::memcmp(source_dds.data() + 84, "DXT1", 4) != 0)
        return Fail(error, "source skin texture is not DXT1");
    const uint32_t width = Le32(source_dds.data() + 16), height = Le32(source_dds.data() + 12);
    if (width == 0 || height == 0) return Fail(error, "source skin texture size invalid");
    size_t pixel_bytes = 0;
    uint32_t levels = 0;
    for (uint32_t level = 0; level < 32; ++level) {
        const uint32_t w = std::max(1u, width >> level), h = std::max(1u, height >> level);
        const uint32_t blocks_w = (w + 3) / 4, blocks_h = (h + 3) / 4;
        pixel_bytes += size_t(blocks_w) * blocks_h * 8;
        levels = level + 1;
        if (w == 1 && h == 1) break;
    }
    out_dds.assign(128 + pixel_bytes, 0);
    std::memcpy(out_dds.data(), source_dds.data(), 128);
    out_dds[28] = uint8_t(levels);
    out_dds[29] = uint8_t(levels >> 8);
    out_dds[30] = 0;
    out_dds[31] = 0;
    return ResampleDxt1(out_dds.data(), out_dds.size(), source_dds.data(), source_dds.size(), error);
}

// Skinning bone indices of the nude bodies remapped to the bone order of the title skeletons.
constexpr uint8_t kRinBoneMap[] = {
    13, 2, 0, 25, 15, 16, 1, 3, 24, 3, 17, 47, 4, 5, 54, 3, 18, 19, 19, 19, 56, 55, 57,
    58, 63, 62, 60, 64, 61, 67, 66, 59, 65, 68, 69, 70, 71, 72, 73, 5, 5, 10, 6, 9, 8, 40,
    74, 11, 12, 12, 12, 76, 75, 77, 78, 79, 84, 82, 80, 83, 86, 88, 81, 85, 87, 91, 89, 90,
    93, 92, 18, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0,
    0, 0, 0, 0, 0, 0,
};
constexpr uint8_t kC03ToTitle004Map[] = {
    108, 107, 86, 83, 119, 120, 109, 0, 1, 2, 4, 5, 3, 51, 6, 27, 121, 122, 122, 122,
    7, 8, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 117,
    118, 28, 110, 123, 124, 29, 30, 125, 126, 126, 126, 31, 32, 34, 35, 36, 37, 38, 39, 40,
    41, 42, 43, 44, 45, 46, 47, 48, 49, 50,
};
constexpr uint8_t kC03ToPuzzleMap[] = {
    35, 34, 4, 5, 36, 37, 40, 1, 0, 2, 3, 51, 49, 97, 52, 7, 38, 39, 39, 39,
    53, 54, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 32,
    33, 6, 41, 42, 43, 75, 76, 44, 45, 45, 45, 77, 78, 80, 81, 82, 83, 84, 85, 86,
    87, 88, 89, 90, 91, 92, 93, 94, 95, 96,
};
constexpr uint8_t kC03ToC04SelectMap[] = {
    12, 12, 6, 6, 14, 16, 13, 2, 5, 2, 4, 37, 17, 17, 37, 2, 18, 19, 19, 19,
    39, 38, 41, 42, 48, 45, 44, 50, 46, 53, 52, 47, 51, 57, 58, 55, 54, 49, 56, 17,
    17, 20, 13, 24, 22, 33, 33, 25, 26, 26, 26, 35, 34, 59, 60, 66, 63, 62, 68, 64,
    71, 70, 65, 69, 75, 76, 73, 72, 67, 74,
};
constexpr uint8_t kC03ToC04ErglassMap[] = {
    10, 10, 16, 17, 15, 14, 18, 2, 6, 2, 1, 0, 7, 8, 0, 2, 20, 21, 21, 21,
    3, 3, 4, 25, 24, 29, 27, 28, 30, 36, 34, 26, 33, 39, 35, 32, 37, 31, 38, 8,
    8, 9, 18, 44, 43, 40, 40, 45, 46, 46, 46, 42, 42, 41, 49, 48, 52, 51, 53, 54,
    60, 58, 50, 57, 63, 59, 56, 61, 55, 62,
};
// Skinning bone indices of the nude c03 body remapped to Trisha's two model skeletons.
constexpr uint8_t kC03ToTrisha00Map[] = {
    45, 45, 46, 39, 31, 47, 49, 38, 40, 41, 37, 48, 43, 30, 48, 53, 32, 33, 33, 33,
    61, 62, 60, 64, 65, 76, 80, 79, 77, 84, 83, 78, 82, 88, 89, 85, 86, 81, 87, 30,
    30, 54, 49, 57, 50, 58, 58, 51, 52, 52, 52, 69, 67, 68, 71, 72, 95, 90, 93, 96,
    100, 94, 97, 92, 98, 99, 101, 102, 91, 103,
};
constexpr uint8_t kC03ToTrisha01Map[] = {
    83, 83, 84, 77, 74, 85, 88, 79, 78, 81, 82, 86, 87, 141, 86, 100, 75, 76, 76, 76,
    92, 90, 91, 94, 95, 113, 117, 116, 114, 121, 120, 115, 119, 125, 126, 122, 123, 118, 124, 141,
    141, 101, 88, 102, 97, 103, 103, 98, 99, 99, 99, 107, 105, 106, 109, 110, 131, 127, 136, 132,
    137, 130, 133, 129, 134, 135, 138, 139, 128, 140,
};
constexpr uint8_t kC03ToRinSelectMap[] = {
    66, 56, 54, 78, 68, 69, 55, 57, 77, 57, 70, 100, 58, 27, 107, 57, 71, 72, 72, 72,
    111, 108, 109, 110, 116, 115, 113, 117, 114, 120, 119, 112, 118, 122, 121, 124, 123, 126, 125, 27,
    27, 63, 59, 62, 61, 93, 127, 64, 65, 65, 65, 129, 128, 130, 131, 132, 136, 137, 133, 135,
    139, 140, 134, 138, 141, 142, 143, 144, 145, 146,
};
constexpr uint8_t kC03ToRinPuzzleMap[] = {
    104, 86, 84, 186, 107, 108, 85, 178, 185, 178, 183, 184, 179, 220, 189, 178, 113, 114, 114, 114,
    193, 190, 191, 192, 197, 144, 195, 198, 196, 200, 148, 194, 199, 202, 201, 204, 203, 155, 205, 220,
    220, 181, 93, 97, 96, 182, 206, 102, 103, 103, 103, 208, 207, 209, 210, 161, 213, 164, 162, 212,
    168, 169, 211, 214, 215, 216, 217, 218, 174, 219,
};
// c03 body remapped to Rin's event/story outfit skeletons (palette layouts of c20_00/03, c20_01/10 and c20_02).
constexpr uint8_t kC03ToRinPalette221Map[] = {
    104, 86, 84, 186, 107, 108, 85, 178, 185, 178, 183, 184, 179, 220, 189, 178, 113, 114, 114, 114,
    193, 190, 191, 192, 197, 144, 195, 198, 196, 200, 148, 194, 199, 202, 201, 204, 203, 155, 205, 220,
    220, 181, 93, 97, 96, 182, 206, 102, 103, 103, 103, 208, 207, 209, 210, 161, 213, 164, 162, 212,
    168, 169, 211, 214, 215, 216, 217, 218, 174, 219,
};
constexpr uint8_t kC03ToRinPalette147Map[] = {
    13, 2, 0, 25, 15, 16, 1, 3, 24, 3, 17, 47, 4, 5, 54, 3, 18, 19, 19, 19,
    56, 55, 57, 58, 63, 62, 60, 64, 61, 67, 66, 59, 65, 68, 69, 70, 71, 72, 73, 5,
    5, 10, 6, 9, 8, 40, 74, 11, 12, 12, 12, 76, 75, 77, 78, 79, 84, 82, 80, 83,
    86, 88, 81, 85, 87, 91, 89, 90, 93, 92,
};
constexpr uint8_t kC03ToRinPalette02Map[] = {
    71, 64, 62, 82, 73, 74, 63, 54, 81, 54, 60, 61, 55, 147, 107, 54, 75, 76, 76, 76,
    111, 108, 109, 110, 116, 115, 113, 117, 114, 120, 119, 112, 118, 122, 121, 124, 123, 126, 125, 147,
    147, 58, 65, 68, 67, 59, 127, 69, 70, 70, 70, 129, 128, 130, 131, 132, 137, 135, 133, 136,
    139, 140, 134, 138, 141, 142, 143, 144, 145, 146,
};
// c03 body remapped to the Patch.cpk eroglass Chenille/Rin bodies (their own skeletons, hair and props kept).
constexpr uint8_t kC03ToCatherinePalette40Map[] = {
    69, 38, 36, 35, 70, 79, 34, 97, 95, 98, 103, 124, 102, 101, 125, 96, 71, 73, 73, 73,
    127, 126, 128, 129, 130, 131, 133, 84, 132, 135, 136, 134, 86, 138, 139, 137, 140, 141, 142, 123,
    122, 100, 39, 53, 40, 99, 104, 41, 45, 45, 45, 106, 105, 107, 108, 54, 109, 111, 58, 110,
    114, 115, 112, 113, 117, 118, 116, 119, 120, 121,
};
constexpr uint8_t kC03ToRinPalette40Map[] = {
    172, 95, 90, 87, 149, 173, 96, 89, 88, 89, 146, 145, 114, 115, 152, 89, 150, 151, 151, 151,
    154, 153, 155, 156, 161, 160, 158, 162, 159, 165, 164, 157, 163, 167, 166, 169, 168, 171, 170, 115,
    115, 107, 139, 140, 111, 106, 117, 112, 113, 113, 113, 119, 118, 120, 121, 126, 125, 123, 127, 124,
    130, 129, 122, 128, 132, 131, 134, 133, 136, 135,
};
// The c03 body remapped to the skin palette of Erica's c08_40 body.
constexpr uint8_t kC03ToEricaMap[] = {
    17, 12, 10, 13, 20, 19, 11, 14, 15, 16, 30, 32, 29, 22, 31, 23, 18, 21, 21, 21,
    35, 33, 34, 36, 39, 37, 41, 42, 38, 44, 43, 40, 51, 46, 45, 48, 47, 50, 49, 22,
    22, 52, 24, 26, 27, 54, 53, 25, 28, 28, 28, 57, 55, 56, 59, 60, 58, 64, 62, 61,
    66, 65, 63, 73, 68, 67, 70, 69, 72, 71,
};
// The c03 forearm twist and three toe bones drive rigid parts of the source foot and forearm in the target skeletons.
constexpr uint8_t kC03BodyAnchors[] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
    19, 19, 19, 20, 21, 21, 23, 24, 25, 26, 27, 28, 29, 30,
    31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46,
    47, 50, 50, 50, 51, 52, 52, 54, 55, 56, 57, 58, 59, 60, 61,
    62, 63, 64, 65, 66, 67, 68, 69,
};
// c03_00 keeps its own ForeTwist1 bones and maps the three source toe bones onto Toe0 (17/48), not Toe02.
constexpr uint8_t kC03Story00Anchors[] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
    17, 17, 17, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30,
    31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46,
    47, 48, 48, 48, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61,
    62, 63, 64, 65, 66, 67, 68, 69,
};
constexpr uint8_t kC03Spine2Bone = 7;
constexpr uint8_t kC03LeftMuneBone = 9;
// Shared bind frame of Vincent's story skeletons; suit helper rest offsets differ from the nude source rig.
constexpr uint8_t kC02StoryBindBone = 7;
// Skinning bone indices of the nude c02_40 body remapped to Vincent's title, select and puzzle skeletons.
constexpr uint8_t kC02ToTitleMap[] = {
    0, 0, 0, 0, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23,
    24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41,
    42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59,
    60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77,
};
constexpr uint8_t kC02ToSheepMap[] = {
    0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
    14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
    32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49,
    50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67,
};
constexpr uint8_t kC02ToPuzzleMap[] = {
    0, 0, 0, 0, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26,
    27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44,
    45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62,
    63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80,
};
constexpr uint8_t kC02ToSpecialMap[] = {
    0, 0, 0, 0, 8, 6, 7, 0, 1, 3, 4, 5, 9, 2, 11, 6, 51, 60,
    51, 52, 52, 55, 54, 57, 59, 53, 60, 53, 61, 56, 58, 62, 12, 10, 13, 14,
    15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32,
    33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50,
};
constexpr uint8_t kC02ToSelectMap[] = {
    0, 0, 0, 0, 12, 8, 6, 0, 1, 3, 4, 5, 21, 2, 23, 8, 7, 10,
    7, 9, 9, 16, 14, 13, 15, 11, 10, 11, 20, 18, 17, 19, 24, 22, 25, 26,
    27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44,
    45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62,
};

// Skinning bone indices of the nude c02_40 body remapped to the c09_40, c09_41 and c09_42 skeletons.
constexpr uint8_t kC02ToMutton40Map[] = {
    0, 0, 0, 0, 71, 74, 75, 70, 79, 112, 113, 112, 84, 72, 73, 74, 76, 77, 74, 76,
    82, 85, 86, 114, 118, 74, 77, 78, 80, 115, 116, 117, 81, 87, 89, 88, 90, 89, 92, 91,
    101, 102, 103, 94, 96, 97, 98, 99, 104, 105, 100, 93, 95, 120, 119, 121, 137, 123, 122, 132,
    133, 134, 125, 128, 127, 129, 130, 135, 136, 131, 124, 126, 0, 76, 77, 76, 76, 77, 77, 0,
    0,
};
constexpr uint8_t kC02ToMutton41Map[] = {
    0, 0, 0, 0, 65, 68, 69, 64, 73, 106, 107, 106, 78, 66, 67, 68, 70, 71, 68, 70,
    76, 79, 80, 108, 112, 68, 71, 72, 74, 109, 110, 111, 75, 81, 83, 82, 84, 83, 86, 85,
    95, 96, 97, 88, 90, 91, 92, 93, 98, 99, 94, 87, 89, 114, 113, 115, 131, 117, 116, 126,
    127, 128, 119, 122, 121, 123, 124, 129, 130, 125, 118, 120, 0, 70, 71, 70, 70, 71, 71, 0,
    0,
};
constexpr uint8_t kC02ToMutton42Map[] = {
    0, 0, 0, 0, 26, 20, 21, 25, 42, 50, 51, 50, 45, 37, 38, 20, 22, 23, 20, 22,
    27, 29, 31, 32, 36, 20, 23, 24, 28, 33, 34, 35, 43, 46, 72, 71, 73, 72, 75, 74,
    85, 86, 77, 78, 80, 81, 82, 83, 88, 87, 84, 76, 79, 53, 52, 54, 70, 57, 55, 66,
    67, 59, 56, 62, 61, 63, 64, 68, 69, 65, 58, 60, 0, 22, 23, 22, 22, 23, 23, 0,
    0,
};
// Skinning bone indices of the nude c02/c03 bodies remapped to the c05..c09 and c19 character-select skeletons.
constexpr uint8_t kC02ToJohnnySelectMap[] = {
    0, 0, 0, 0, 9, 6, 6, 3, 4, 2, 0, 2, 62, 5, 66, 6, 50, 53, 6, 50,
    50, 52, 51, 58, 59, 6, 53, 53, 56, 55, 60, 61, 66, 62, 70, 70, 72, 65, 73, 77,
    74, 75, 76, 78, 81, 82, 83, 84, 87, 86, 85, 79, 80, 71, 71, 88, 69, 89, 93, 90,
    91, 92, 94, 97, 98, 99, 100, 103, 102, 101, 95, 96,
};
constexpr uint8_t kC02ToOrlandoSelectMap[] = {
    0, 0, 0, 0, 24, 10, 8, 21, 22, 23, 94, 23, 41, 28, 53, 10, 9, 12, 10, 9,
    11, 14, 6, 5, 7, 10, 12, 18, 20, 16, 15, 17, 54, 42, 43, 46, 62, 44, 63, 64,
    67, 66, 65, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 55, 58, 78, 56, 79, 80, 83,
    82, 81, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93,
};
constexpr uint8_t kC02ToTobySelectMap[] = {
    0, 0, 0, 0, 2, 3, 4, 5, 6, 1, 0, 1, 7, 11, 12, 3, 8, 9, 3, 8,
    15, 16, 14, 22, 23, 3, 9, 18, 19, 17, 24, 25, 21, 20, 27, 26, 29, 28, 30, 31,
    33, 32, 35, 34, 36, 37, 38, 39, 40, 41, 42, 43, 44, 46, 45, 48, 47, 49, 50, 52,
    51, 54, 53, 55, 56, 57, 58, 59, 60, 61, 62, 63,
};
constexpr uint8_t kC02ToJokerSelectMap[] = {
    0, 0, 0, 0, 77, 72, 69, 78, 94, 84, 85, 84, 102, 96, 127, 72, 68, 73, 72, 68,
    67, 87, 86, 88, 89, 72, 73, 75, 90, 91, 92, 93, 127, 102, 104, 33, 35, 103, 39, 36,
    41, 42, 40, 43, 29, 45, 31, 46, 30, 47, 32, 44, 28, 129, 53, 54, 128, 58, 55, 60,
    61, 59, 62, 49, 64, 51, 65, 50, 66, 52, 63, 48,
};
constexpr uint8_t kC02ToJohnnyStoryMap[] = {
    0, 0, 0, 0, 44, 41, 41, 92, 93, 47, 45, 47, 96, 94, 99, 41, 42, 43, 41, 42,
    42, 49, 48, 50, 58, 41, 43, 43, 52, 51, 53, 59, 99, 96, 54, 54, 60, 97, 61, 63,
    64, 65, 62, 66, 69, 70, 71, 72, 75, 74, 73, 67, 68, 56, 56, 76, 100, 77, 79, 80,
    81, 78, 82, 85, 86, 87, 88, 91, 90, 89, 83, 84,
};
constexpr uint8_t kC02ToOrlandoStoryMap[] = {
    0, 0, 0, 0, 27, 26, 28, 29, 30, 24, 25, 24, 56, 61, 82, 26, 32, 34, 26, 32,
    33, 36, 23, 21, 22, 26, 34, 35, 63, 60, 58, 59, 82, 56, 38, 39, 40, 57, 42, 41,
    44, 45, 43, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 64, 65, 66, 83, 68, 67, 70,
    71, 69, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81,
};
constexpr uint8_t kC02ToTobyStoryMap[] = {
    0, 0, 0, 0, 61, 62, 63, 64, 65, 66, 67, 66, 19, 68, 40, 62, 69, 71, 62, 69,
    72, 73, 16, 17, 18, 62, 71, 74, 75, 13, 14, 15, 41, 20, 21, 23, 24, 22, 25, 27,
    29, 28, 26, 30, 32, 33, 34, 35, 36, 37, 38, 39, 31, 44, 43, 45, 42, 46, 48, 50,
    49, 47, 51, 53, 54, 55, 56, 57, 58, 59, 60, 52,
};
constexpr uint8_t kC03ToEricaSelectMap[] = {
    51, 54, 56, 82, 30, 8, 81, 84, 83, 9, 31, 15, 55, 0, 53, 23, 47, 52, 52, 52,
    7, 48, 49, 50, 32, 35, 44, 33, 38, 36, 37, 41, 34, 39, 40, 42, 43, 45, 46, 0,
    0, 58, 78, 22, 57, 29, 80, 74, 79, 79, 79, 21, 75, 76, 77, 59, 62, 71, 60, 65,
    63, 64, 68, 61, 66, 67, 69, 70, 72, 73,
};
constexpr uint8_t kC03ToC08PuzzleMap[] = {
    11, 14, 12, 1, 17, 16, 13, 9, 66, 8, 65, 67, 24, 0, 27, 10, 15, 18, 18, 18,
    28, 25, 26, 29, 31, 30, 34, 35, 32, 37, 36, 33, 44, 39, 38, 41, 40, 43, 42, 0,
    0, 75, 19, 21, 22, 74, 46, 20, 23, 23, 23, 48, 45, 47, 50, 51, 49, 55, 53, 52,
    57, 56, 54, 64, 59, 58, 61, 60, 63, 62,
};
constexpr uint8_t kC02ToMuttonSelectMap[] = {
    0, 0, 0, 0, 3, 5, 12, 0, 4, 1, 14, 1, 21, 9, 22, 5, 23, 27, 5, 23,
    26, 25, 24, 28, 30, 5, 27, 33, 32, 31, 34, 36, 37, 47, 50, 49, 56, 51, 57, 58,
    59, 60, 61, 62, 65, 66, 67, 68, 70, 71, 69, 63, 64, 40, 39, 46, 41, 72, 73, 74,
    75, 76, 77, 85, 80, 86, 81, 84, 83, 82, 78, 79,
};
constexpr uint8_t kC02ToMuttonPuzzleMap[] = {
    4, 4, 4, 4, 7, 9, 16, 4, 8, 5, 18, 5, 25, 13, 26, 9, 27, 31, 9, 27,
    30, 29, 28, 32, 34, 9, 31, 37, 36, 35, 38, 40, 41, 51, 54, 53, 60, 55, 61, 62,
    63, 64, 65, 66, 69, 70, 71, 72, 74, 75, 73, 67, 68, 44, 43, 50, 45, 76, 77, 78,
    79, 80, 81, 89, 84, 90, 85, 88, 87, 86, 82, 83,
};
constexpr uint8_t kC03ToC03Story00Map[] = {
    64, 63, 33, 34, 65, 66, 69, 30, 29, 31, 32, 76, 75, 120, 77, 36, 67, 68, 68, 68,
    78, 79, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 61,
    62, 35, 70, 71, 72, 98, 99, 73, 74, 74, 74, 100, 101, 103, 104, 105, 106, 107, 108, 109,
    110, 111, 112, 113, 114, 115, 116, 117, 118, 119,
};
constexpr uint8_t kC03ToC03Story04Map[] = {
    5, 6, 7, 7, 8, 9, 45, 10, 11, 12, 16, 13, 14, 15, 17, 18, 19, 20, 21, 22,
    25, 24, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 15,
    15, 23, 46, 47, 48, 49, 50, 51, 52, 53, 54, 56, 55, 57, 58, 59, 60, 61, 62, 63,
    64, 65, 66, 67, 68, 69, 70, 71, 72, 73,
};
constexpr uint8_t kC04ToC04Story00Map[] = {
    63, 63, 57, 57, 65, 67, 64, 52, 56, 52, 55, 87, 54, 127, 87, 52, 68, 69, 69, 69,
    89, 88, 91, 92, 98, 95, 94, 100, 96, 103, 102, 97, 101, 107, 108, 105, 104, 99, 106, 127,
    127, 70, 64, 74, 72, 83, 83, 75, 76, 76, 76, 85, 84, 109, 110, 116, 113, 112, 118, 114,
    121, 120, 115, 119, 125, 126, 123, 122, 117, 124,
};
constexpr uint8_t kC04ToC04Story10Map[] = {
    44, 44, 73, 73, 22, 11, 70, 75, 74, 75, 23, 46, 47, 47, 46, 75, 39, 45, 45, 45,
    10, 40, 42, 43, 24, 27, 36, 25, 30, 28, 29, 33, 26, 31, 32, 34, 35, 37, 38, 47,
    47, 49, 70, 19, 48, 72, 72, 65, 71, 71, 71, 18, 66, 68, 69, 50, 53, 62, 51, 56,
    54, 55, 59, 52, 57, 58, 60, 61, 63, 64,
};
constexpr uint8_t kC03ToC08StoryMap[] = {
    11, 14, 12, 1, 17, 16, 13, 9, 67, 8, 66, 68, 24, 0, 28, 10, 15, 18, 18, 18,
    29, 26, 27, 30, 32, 31, 35, 36, 33, 38, 37, 34, 45, 40, 39, 42, 41, 44, 43, 0,
    0, 76, 19, 21, 22, 75, 47, 20, 23, 23, 23, 49, 46, 48, 51, 52, 50, 56, 54, 53,
    58, 57, 55, 65, 60, 59, 62, 61, 64, 63,
};
constexpr uint8_t kC03ToC08WaitressMap[] = {
    51, 54, 56, 82, 30, 8, 81, 84, 83, 9, 31, 15, 55, 0, 53, 23, 47, 52, 52, 52,
    7, 48, 49, 50, 32, 35, 44, 33, 38, 36, 37, 41, 34, 39, 40, 42, 43, 45, 46, 0,
    0, 58, 78, 22, 57, 29, 80, 74, 79, 79, 79, 21, 75, 76, 77, 59, 62, 71, 60, 65,
    63, 64, 68, 61, 66, 67, 69, 70, 72, 73,
};
constexpr uint8_t kC03ToRinEvent02Map[] = {
    72, 65, 63, 83, 74, 75, 64, 55, 82, 55, 61, 62, 56, 148, 108, 55, 76, 77, 77, 77,
    112, 109, 110, 111, 117, 116, 114, 118, 115, 121, 120, 113, 119, 123, 122, 125, 124, 127, 126, 148,
    148, 59, 66, 69, 68, 60, 128, 70, 71, 71, 71, 130, 129, 131, 132, 133, 138, 136, 134, 137,
    140, 141, 135, 139, 142, 143, 144, 145, 146, 147,
};
constexpr uint8_t kC02ToC02StoryMap[] = {
    0, 0, 0, 0, 8, 7, 10, 3, 4, 5, 12, 13, 33, 6, 46, 7, 53, 55, 7, 53,
    59, 58, 15, 14, 16, 7, 55, 62, 61, 18, 17, 19, 49, 36, 34, 37, 39, 35, 65, 66,
    67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 47, 52, 51, 48, 80, 81, 82,
    83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94,
};
constexpr uint8_t kC02ToC02Story21Map[] = {
    0, 0, 0, 0, 5, 4, 7, 0, 1, 2, 9, 10, 30, 3, 43, 4, 50, 52, 4, 50,
    56, 55, 12, 11, 13, 4, 52, 59, 58, 15, 14, 16, 46, 33, 31, 34, 36, 32, 62, 63,
    64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 44, 49, 48, 45, 77, 78, 79,
    80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91,
};
constexpr uint8_t kC02ToC02Story95Map[] = {
    0, 0, 0, 0, 1, 0, 2, 3, 5, 4, 7, 8, 9, 6, 11, 37, 19, 21, 14, 24,
    20, 26, 25, 27, 28, 17, 32, 29, 34, 33, 35, 36, 12, 10, 38, 39, 41, 40, 42, 43,
    44, 45, 47, 46, 48, 49, 50, 51, 52, 53, 55, 54, 56, 57, 58, 60, 59, 61, 62, 63,
    64, 66, 65, 67, 68, 70, 69, 71, 72, 74, 73, 75,
};
// c02_08 and c02_45 swap the hand/elbow helper bones and two right-hand finger bones of the 95-bone rig.
constexpr uint8_t kC02ToC02Story95HandsMap[] = {
    0, 0, 0, 0, 1, 0, 2, 3, 5, 4, 7, 8, 9, 6, 11, 37, 19, 21, 14, 24,
    20, 26, 25, 27, 28, 17, 32, 29, 34, 33, 35, 36, 12, 10, 38, 39, 40, 41, 42, 43,
    44, 45, 47, 46, 48, 49, 50, 51, 52, 53, 55, 54, 56, 57, 58, 59, 60, 61, 62, 63,
    64, 66, 65, 67, 68, 69, 70, 71, 72, 74, 73, 75,
};
constexpr uint8_t kC02ToC05StoryMap[] = {
    0, 0, 0, 0, 50, 47, 47, 44, 45, 43, 0, 43, 103, 46, 107, 47, 91, 94, 47, 91,
    91, 93, 92, 99, 100, 47, 94, 94, 97, 96, 101, 102, 107, 103, 111, 111, 113, 106, 114, 118,
    115, 116, 117, 119, 122, 123, 124, 125, 128, 127, 126, 120, 121, 112, 112, 129, 110, 130, 134, 131,
    132, 133, 135, 138, 139, 140, 141, 144, 143, 142, 136, 137,
};
constexpr uint8_t kC02ToC06StoryMap[] = {
    0, 0, 0, 0, 19, 5, 3, 16, 18, 37, 86, 37, 31, 47, 48, 5, 4, 7, 5, 4,
    6, 9, 1, 0, 2, 5, 7, 13, 15, 11, 10, 12, 49, 32, 33, 36, 54, 34, 55, 56,
    59, 58, 57, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 50, 53, 70, 51, 71, 72, 75,
    74, 73, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85,
};
constexpr uint8_t kC02ToC07StoryMap[] = {
    0, 0, 0, 0, 0, 1, 2, 3, 4, 62, 63, 62, 5, 9, 10, 1, 6, 7, 1, 6,
    13, 14, 12, 20, 21, 1, 7, 16, 17, 15, 22, 23, 19, 18, 25, 24, 27, 26, 28, 29,
    31, 30, 33, 32, 34, 35, 36, 37, 38, 39, 40, 41, 42, 44, 43, 46, 45, 47, 48, 50,
    49, 52, 51, 53, 54, 55, 56, 57, 58, 59, 60, 61,
};
constexpr uint8_t kC02ToC09Story00Map[] = {
    0, 0, 0, 0, 58, 60, 67, 55, 59, 56, 69, 56, 76, 64, 77, 60, 78, 82, 60, 78,
    81, 80, 79, 83, 85, 60, 82, 88, 87, 86, 89, 91, 118, 92, 95, 94, 101, 96, 102, 103,
    104, 105, 106, 107, 111, 112, 113, 114, 116, 117, 115, 108, 109, 122, 119, 126, 120, 128, 127, 130,
    131, 132, 135, 138, 137, 139, 133, 141, 134, 140, 129, 136,
};
constexpr uint8_t kC02ToC09Story01Map[] = {
    0, 0, 0, 0, 65, 70, 77, 64, 69, 66, 67, 66, 85, 74, 86, 70, 87, 91, 70, 87,
    90, 89, 88, 92, 94, 70, 91, 97, 96, 95, 98, 100, 126, 101, 104, 103, 110, 105, 111, 112,
    113, 114, 115, 116, 119, 120, 121, 122, 124, 125, 123, 117, 118, 130, 127, 135, 128, 137, 136, 139,
    140, 141, 144, 147, 146, 148, 142, 150, 143, 149, 138, 145,
};
constexpr uint8_t kC02ToC09Story02Map[] = {
    0, 0, 0, 0, 8, 16, 17, 5, 9, 6, 18, 6, 32, 20, 36, 16, 10, 39, 16, 10,
    12, 11, 38, 40, 42, 16, 39, 45, 44, 43, 46, 48, 67, 33, 35, 34, 51, 49, 52, 53,
    54, 55, 56, 57, 61, 62, 63, 64, 65, 66, 59, 58, 60, 71, 68, 76, 69, 79, 77, 81,
    82, 83, 78, 88, 86, 89, 84, 91, 87, 90, 80, 85,
};

struct VertexTransform {
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float t[3] = {0, 0, 0};
    bool normals = false;
    bool reduce_chest = false;
};

bool BuildCombinedMesh(const uint8_t* source_payload, size_t source_size, const char* const* source_materials,
                       size_t mesh_count, const VertexTransform& transform, const uint8_t* bone_map,
                       size_t bone_map_size, const uint8_t* material_block, size_t material_block_size, Bytes& out,
                       std::string* error) {
    std::vector<MeshSpan> meshes(mesh_count);
    uint64_t total_vertices = 0, total_triangles = 0;
    for (size_t m = 0; m < mesh_count; ++m) {
        if (!FindMeshInPayload(source_payload, source_size, source_materials[m], meshes[m], error)) return false;
        total_vertices += meshes[m].vertex_count;
        total_triangles += meshes[m].triangle_count;
    }
    if (total_vertices == 0 || total_vertices > 0xFFFF || total_triangles == 0 || total_triangles > 0xFFFFFFFFu)
        return Fail(error, "nude body has invalid size");
    const uint32_t total_v = uint32_t(total_vertices), total_t = uint32_t(total_triangles);
    out.clear();
    out.reserve(22 + size_t(total_v) * 52 + size_t(total_t) * 6 + material_block_size);
    const auto append_be32 = [&](uint32_t value) {
        out.push_back(uint8_t(value >> 24));
        out.push_back(uint8_t(value >> 16));
        out.push_back(uint8_t(value >> 8));
        out.push_back(uint8_t(value));
    };
    const auto append_be16 = [&](uint16_t value) {
        out.push_back(uint8_t(value >> 8));
        out.push_back(uint8_t(value));
    };
    append_be32(0x8000001f);
    append_be32(0x112);
    append_be32(total_t);
    append_be16(1);
    append_be32(total_v);
    append_be32(0);
    for (size_t m = 0; m < mesh_count; ++m) {
        const MeshSpan& mesh = meshes[m];
        for (uint32_t i = 0; i < mesh.vertex_count; ++i) {
            const uint8_t* vertex = source_payload + mesh.vertices + size_t(i) * 52;
            float x = BeFloat(vertex), y0 = BeFloat(vertex + 4), z = BeFloat(vertex + 8);
            float y = y0;
            if (transform.reduce_chest) {
                const float fz = SmoothStep(121.0f, 128.0f, z) * (1.0f - SmoothStep(138.0f, 145.0f, z));
                const float fx = 1.0f - SmoothStep(11.0f, 15.0f, std::fabs(x));
                const float front = -y0;
                const float weight = fz * fx * SmoothStep(3.0f, 6.0f, front);
                const float excess = front - 7.5f;
                if (weight > 0.0f && excess > 0.0f) {
                    const float target = 7.5f + excess * 0.45f;
                    y = -target - (front - target) * (1.0f - weight);
                    x *= 1.0f - 0.06f * weight;
                    z = 133.0f + (z - 133.0f) * (1.0f - 0.06f * weight);
                }
            }
            const float tx = transform.m[0] * x + transform.m[1] * y + transform.m[2] * z + transform.t[0];
            const float ty = transform.m[3] * x + transform.m[4] * y + transform.m[5] * z + transform.t[1];
            const float tz = transform.m[6] * x + transform.m[7] * y + transform.m[8] * z + transform.t[2];
            const size_t base = out.size();
            out.resize(base + 52);
            uint8_t* target = out.data() + base;
            PutBeFloat(target, tx);
            PutBeFloat(target + 4, ty);
            PutBeFloat(target + 8, tz);
            if (transform.normals) {
                const float nx = BeFloat(vertex + 12), ny = BeFloat(vertex + 16), nz = BeFloat(vertex + 20);
                float tnx = transform.m[0] * nx + transform.m[1] * ny + transform.m[2] * nz;
                float tny = transform.m[3] * nx + transform.m[4] * ny + transform.m[5] * nz;
                float tnz = transform.m[6] * nx + transform.m[7] * ny + transform.m[8] * nz;
                const float len = std::sqrt(tnx * tnx + tny * tny + tnz * tnz);
                if (len > 1e-8f) {
                    tnx /= len;
                    tny /= len;
                    tnz /= len;
                }
                PutBeFloat(target + 12, tnx);
                PutBeFloat(target + 16, tny);
                PutBeFloat(target + 20, tnz);
                std::memcpy(target + 24, vertex + 24, 8);
            } else {
                std::memcpy(target + 12, vertex + 12, 20);
            }
            std::memcpy(target + 32, vertex + 32, 16);
            for (int k = 0; k < 4; ++k) {
                const uint8_t bone = vertex[48 + k];
                target[48 + k] = bone < bone_map_size ? bone_map[bone] : 0;
            }
        }
    }
    uint16_t vertex_base = 0;
    for (size_t m = 0; m < mesh_count; ++m) {
        const MeshSpan& mesh = meshes[m];
        const uint8_t* indices = source_payload + mesh.indices;
        for (uint32_t t = 0; t < mesh.triangle_count * 3; ++t) {
            const uint16_t value = Be16(indices + size_t(t) * 2);
            append_be16(uint16_t(value + vertex_base));
        }
        vertex_base = uint16_t(vertex_base + mesh.vertex_count);
    }
    out.insert(out.end(), material_block, material_block + material_block_size);
    return true;
}

void RemapFeetToCalf(std::vector<uint8_t>& bone_map, uint8_t left_calf, uint8_t left_first, uint8_t left_last,
                     uint8_t right_calf, uint8_t right_first, uint8_t right_last) {
    const size_t last = std::max({size_t(left_calf), size_t(left_last), size_t(right_calf), size_t(right_last)});
    if (bone_map.size() <= last) return;
    for (uint16_t bone = left_first; bone <= left_last; ++bone) bone_map[bone] = bone_map[left_calf];
    for (uint16_t bone = right_first; bone <= right_last; ++bone) bone_map[bone] = bone_map[right_calf];
}

bool RewriteGfsChunk(const Bytes& gfs, const GfsChunk& chunk, const Bytes& payload, Bytes& out) {
    if (chunk.length < 16 || chunk.offset > gfs.size() || chunk.length > gfs.size() - chunk.offset) return false;
    const size_t chunk_length = 16 + payload.size();
    if (chunk_length > 0xFFFFFFFFu) return false;
    out.clear();
    out.reserve(gfs.size() - chunk.length + chunk_length);
    out.insert(out.end(), gfs.begin(), gfs.begin() + std::ptrdiff_t(chunk.offset));
    out.insert(out.end(), gfs.begin() + std::ptrdiff_t(chunk.offset),
               gfs.begin() + std::ptrdiff_t(chunk.offset + 16));
    const size_t header_at = chunk.offset;
    for (int i = 0; i < 4; ++i) out[header_at + 8 + size_t(i)] = uint8_t(chunk_length >> (24 - 8 * i));
    out.insert(out.end(), payload.begin(), payload.end());
    out.insert(out.end(), gfs.begin() + std::ptrdiff_t(chunk.offset + chunk.length), gfs.end());
    return true;
}

bool ReplaceMeshInGfs(const Bytes& gfs, const char* material_name, uint32_t vertices, const Bytes& new_mesh,
                      Bytes& out, std::string* error) {
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto node = chunks.find(0x00010003);
    if (node == chunks.end() || node->second.length < 16) return Fail(error, "GFS node chunk missing");
    const uint8_t* payload = gfs.data() + node->second.offset + 16;
    const size_t payload_size = node->second.length - 16;
    MeshSpan span;
    if (!FindMeshInPayload(payload, payload_size, material_name, span, error, vertices)) return false;
    Bytes new_node;
    new_node.reserve(payload_size - (span.end - span.start) + new_mesh.size());
    new_node.insert(new_node.end(), payload, payload + span.start);
    new_node.insert(new_node.end(), new_mesh.begin(), new_mesh.end());
    new_node.insert(new_node.end(), payload + span.end, payload + payload_size);
    return RewriteGfsChunk(gfs, node->second, new_node, out);
}

bool ReplaceMeshInGfs(const Bytes& gfs, const char* material_name, const Bytes& new_mesh, Bytes& out,
                      std::string* error) {
    return ReplaceMeshInGfs(gfs, material_name, 0, new_mesh, out, error);
}

struct GenitalVec {
    float x, y, z;
};
GenitalVec operator+(GenitalVec a, GenitalVec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
GenitalVec operator-(GenitalVec a, GenitalVec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
GenitalVec operator*(GenitalVec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(GenitalVec a, GenitalVec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
GenitalVec Cross(GenitalVec a, GenitalVec b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
GenitalVec Normalize(GenitalVec a) {
    const float length = std::sqrt(Dot(a, a));
    return length > 1e-8f ? a * (1.0f / length) : GenitalVec{0, -1, 0};
}

// Appends a small skinned flaccid genital mesh to a nude Vincent body mesh.
bool AppendVincentGenitals(Bytes& gfs, const char* body_material, std::string* error) {
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto node = chunks.find(0x00010003);
    if (node == chunks.end() || node->second.length < 16) return Fail(error, "Vincent model has no node chunk");
    const uint8_t* payload = gfs.data() + node->second.offset + 16;
    const size_t payload_size = node->second.length - 16;
    MeshSpan span;
    if (!FindMeshInPayload(payload, payload_size, body_material, span, error)) return false;
    double bone_weight[256] = {};
    for (uint32_t v = 0; v < span.vertex_count; ++v) {
        const uint8_t* vertex = payload + span.vertices + size_t(v) * 52;
        if (std::fabs(BeFloat(vertex)) > 12.0f) continue;
        const float z = BeFloat(vertex + 8);
        if (z < -34.0f || z > -24.0f) continue;
        for (int k = 0; k < 4; ++k) {
            const float weight = BeFloat(vertex + 32 + 4 * k);
            if (weight > 0.0f) bone_weight[vertex[51 - k]] += double(weight);
        }
    }
    uint32_t pelvis = 0;
    double pelvis_weight = 0.0;
    for (int b = 0; b < 256; ++b) {
        if (bone_weight[b] > pelvis_weight) {
            pelvis_weight = bone_weight[b];
            pelvis = uint32_t(b);
        }
    }
    if (pelvis_weight <= 0.5) return Fail(error, "Vincent pelvis bone not found");

    struct GeneratedVertex {
        GenitalVec p;
        float u = 0.0f, v = 0.0f;
    };
    std::vector<GeneratedVertex> vertices;
    std::vector<uint32_t> triangles;
    const auto add_vertex = [&](GenitalVec p) {
        vertices.push_back({p, 0.0f, 0.0f});
        return uint32_t(vertices.size() - 1);
    };
    const auto add_triangle = [&](uint32_t a, uint32_t b, uint32_t c) {
        triangles.push_back(a);
        triangles.push_back(b);
        triangles.push_back(c);
    };

    const GenitalVec root{0.0f, -7.6f, -24.8f};
    const GenitalVec axis = Normalize({0.0f, -0.60f, -0.80f});
    const GenitalVec side{1.0f, 0.0f, 0.0f};
    const GenitalVec up = Normalize(Cross(axis, side));
    const GenitalVec front{0.0f, -1.0f, 0.0f};
    const GenitalVec bend = Normalize(front - axis * Dot(front, axis));
    constexpr int kSides = 18;
    constexpr int kRings = 17;
    constexpr float kLength = 8.6f;
    constexpr float kEmbed = 1.7f;
    constexpr float kPi = 3.14159265358979323846f;
    const GenitalVec start = root - axis * kEmbed;
    const float total_length = kLength + kEmbed;
    const auto bend_offset = [&](float t) { return bend * (0.45f * std::sin(kPi * t)); };
    for (int i = 0; i < kRings; ++i) {
        const float t = float(i) / float(kRings - 1) * 0.96f;
        const GenitalVec center = start + axis * (total_length * t) + bend_offset(t);
        float radius = 1.0f;
        if (t < 0.12f) {
            radius = 1.30f - 0.12f * (t / 0.12f);
        } else if (t < 0.70f) {
            radius = 1.18f - 0.20f * ((t - 0.12f) / 0.58f);
        } else if (t < 0.82f) {
            radius = 0.98f + 0.20f * ((t - 0.70f) / 0.12f);
        } else if (t < 0.92f) {
            radius = 1.18f - 0.06f * ((t - 0.82f) / 0.10f);
        } else {
            const float u = (t - 0.92f) / 0.08f;
            radius = 1.12f * std::sqrt(std::max(0.0f, 1.0f - u * u));
        }
        for (int k = 0; k < kSides; ++k) {
            const float angle = 2.0f * kPi * float(k) / float(kSides);
            add_vertex(center + side * (radius * std::cos(angle)) + up * (radius * 0.86f * std::sin(angle)));
        }
    }
    for (int i = 0; i + 1 < kRings; ++i) {
        for (int k = 0; k < kSides; ++k) {
            const uint32_t a = uint32_t(i * kSides + k);
            const uint32_t b = uint32_t(i * kSides + (k + 1) % kSides);
            const uint32_t c = uint32_t((i + 1) * kSides + k);
            const uint32_t d = uint32_t((i + 1) * kSides + (k + 1) % kSides);
            add_triangle(a, b, c);
            add_triangle(b, d, c);
        }
    }
    const GenitalVec tip_center = start + axis * total_length + bend_offset(1.0f);
    const uint32_t tip = add_vertex(tip_center);
    const uint32_t last_ring = uint32_t((kRings - 1) * kSides);
    for (int k = 0; k < kSides; ++k)
        add_triangle(last_ring + uint32_t(k), last_ring + uint32_t((k + 1) % kSides), tip);

    constexpr int kLat = 8, kLon = 12;
    for (int sign = -1; sign <= 1; sign += 2) {
        const GenitalVec center{1.55f * float(sign), -8.1f, -28.6f};
        const GenitalVec radii{1.45f, 1.55f, 1.75f};
        const uint32_t base = uint32_t(vertices.size());
        for (int i = 1; i < kLat; ++i) {
            const float theta = kPi * float(i) / float(kLat);
            for (int j = 0; j < kLon; ++j) {
                const float phi = 2.0f * kPi * float(j) / float(kLon);
                add_vertex({center.x + radii.x * std::sin(theta) * std::cos(phi),
                            center.y + radii.y * std::sin(theta) * std::sin(phi),
                            center.z + radii.z * std::cos(theta)});
            }
        }
        const uint32_t top = uint32_t(vertices.size());
        add_vertex({center.x, center.y, center.z + radii.z});
        const uint32_t bottom = uint32_t(vertices.size());
        add_vertex({center.x, center.y, center.z - radii.z});
        const auto at = [&](int i, int j) {
            return base + uint32_t((i - 1) * kLon + (j % kLon));
        };
        for (int i = 1; i + 1 < kLat; ++i) {
            for (int j = 0; j < kLon; ++j) {
                const uint32_t a = at(i, j), b = at(i, j + 1);
                const uint32_t c = at(i + 1, j), d = at(i + 1, j + 1);
                add_triangle(a, c, b);
                add_triangle(b, c, d);
            }
        }
        for (int j = 0; j < kLon; ++j) {
            add_triangle(top, at(1, j), at(1, j + 1));
            add_triangle(bottom, at(kLat - 1, j + 1), at(kLat - 1, j));
        }
    }

    if (uint64_t(span.vertex_count) + vertices.size() > 0xFFFFu)
        return Fail(error, "Vincent body vertex limit exceeded");
    std::vector<GenitalVec> normals(vertices.size(), GenitalVec{0.0f, 0.0f, 0.0f});
    for (size_t i = 0; i + 2 < triangles.size(); i += 3) {
        const uint32_t ia = triangles[i], ib = triangles[i + 1], ic = triangles[i + 2];
        const GenitalVec n = Cross(vertices[ib].p - vertices[ia].p, vertices[ic].p - vertices[ia].p);
        normals[ia] = normals[ia] + n;
        normals[ib] = normals[ib] + n;
        normals[ic] = normals[ic] + n;
    }
    Bytes new_mesh;
    new_mesh.reserve(22 + size_t(span.vertex_count + vertices.size()) * 52 +
                     size_t(span.triangle_count + triangles.size() / 3) * 6 + (span.end - span.material));
    const auto append_be32 = [&](uint32_t value) {
        for (int i = 3; i >= 0; --i) new_mesh.push_back(uint8_t(value >> (8 * i)));
    };
    const auto append_be16 = [&](uint16_t value) {
        new_mesh.push_back(uint8_t(value >> 8));
        new_mesh.push_back(uint8_t(value));
    };
    const uint32_t flags = Be32(payload + span.start);
    const uint32_t attributes = Be32(payload + span.start + 4);
    const uint32_t extra = Be32(payload + span.start + 18);
    append_be32(flags);
    append_be32(attributes);
    append_be32(span.triangle_count + uint32_t(triangles.size() / 3));
    append_be16(1);
    append_be32(span.vertex_count + uint32_t(vertices.size()));
    append_be32(extra);
    new_mesh.insert(new_mesh.end(), payload + span.vertices,
                    payload + span.vertices + size_t(span.vertex_count) * 52);
    for (size_t i = 0; i < vertices.size(); ++i) {
        uint8_t raw[52] = {};
        const GenitalVec p = vertices[i].p;
        const GenitalVec normal = Normalize(normals[i]);
        PutBeFloat(raw, p.x);
        PutBeFloat(raw + 4, p.y);
        PutBeFloat(raw + 8, p.z);
        PutBeFloat(raw + 12, normal.x);
        PutBeFloat(raw + 16, normal.y);
        PutBeFloat(raw + 20, normal.z);
        const float u = 0.10f + std::clamp(p.x * 0.0125f, -0.04f, 0.04f);
        const float v = 0.86f + std::clamp((p.z + 27.5f) / 7.0f, -1.0f, 1.0f) * 0.035f;
        PutBeFloat(raw + 24, u);
        PutBeFloat(raw + 28, v);
        PutBeFloat(raw + 32, 1.0f);
        raw[48] = raw[49] = raw[50] = raw[51] = uint8_t(pelvis);
        new_mesh.insert(new_mesh.end(), raw, raw + 52);
    }
    new_mesh.insert(new_mesh.end(), payload + span.indices,
                    payload + span.indices + size_t(span.triangle_count) * 6);
    for (const uint32_t index : triangles) append_be16(uint16_t(span.vertex_count + index));
    new_mesh.insert(new_mesh.end(), payload + span.material, payload + span.end);
    Bytes replaced;
    if (!ReplaceMeshInGfs(gfs, body_material, new_mesh, replaced, error)) return false;
    gfs = std::move(replaced);
    return true;
}

bool LocateMaterialTexture(const Bytes& gfs, const char* material_name, const char* texture_name, size_t& ref_offset,
                           size_t& ref_size, Bytes* reference, GfsChunk* out_chunk, uint32_t& version,
                           std::string* error) {
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto chunk_it = chunks.find(0x000100FB);
    if (chunk_it == chunks.end() || chunk_it->second.length < 20) return Fail(error, "GFS material chunk missing");
    const GfsChunk& chunk = chunk_it->second;
    version = Be32(gfs.data() + chunk.offset);
    if (version <= 0x1080000) return Fail(error, "unsupported material chunk version");
    const uint8_t* data = gfs.data() + chunk.offset + 16;
    const size_t size = chunk.length - 16;
    size_t pos = 0;
    const auto require = [&](size_t count) { return pos <= size && count <= size - pos; };
    if (!require(4)) return Fail(error, "material table truncated");
    const uint32_t count = Be32(data + pos);
    pos += 4;
    if (count > 4096) return Fail(error, "material table too large");
    for (uint32_t m = 0; m < count; ++m) {
        if (!require(2)) return Fail(error, "material truncated");
        const size_t name_len = Be16(data + pos);
        if (!require(2 + name_len + 4)) return Fail(error, "material name truncated");
        const std::string name(reinterpret_cast<const char*>(data + pos + 2), name_len);
        pos += 2 + name_len + 4;
        if (!require(4)) return Fail(error, "material flags truncated");
        const uint32_t flags = Be32(data + pos);
        pos += 4;
        const size_t fixed =
            72 + (version <= 0x1103040 ? 10 : 6) + 20 + (version > 0x1103040 ? 4 : 0);
        if (!require(fixed)) return Fail(error, "material fields truncated");
        pos += fixed;
        const bool wanted_material = name == material_name;
        bool wanted_texture = false;
        for (int bit = 20; bit < 30; ++bit) {
            if (!(flags & (1u << bit))) continue;
            if (!require(2)) return Fail(error, "material texture name truncated");
            const size_t tex_len = Be16(data + pos);
            if (!require(2 + tex_len + 4)) return Fail(error, "material texture reference truncated");
            const std::string tex(reinterpret_cast<const char*>(data + pos + 2), tex_len);
            const size_t start = pos;
            const size_t ref_len = 2 + tex_len + 4;
            pos += ref_len;
            if (!require(72)) return Fail(error, "material texture slot truncated");
            pos += 72;
            if (wanted_material && tex == texture_name) {
                ref_offset = start;
                ref_size = ref_len;
                if (reference) reference->assign(data + start, data + start + ref_len);
                wanted_texture = true;
            }
        }
        if (flags & (1u << 16)) {
            if (!require(4)) return Fail(error, "material attributes truncated");
            const int32_t attribute_count = int32_t(Be32(data + pos));
            pos += 4;
            if (attribute_count < 0 || attribute_count > 65536) return Fail(error, "material attributes invalid");
            for (int32_t a = 0; a < attribute_count; ++a) {
                if (!require(4)) return Fail(error, "material attribute truncated");
                const uint32_t attribute = Be32(data + pos);
                pos += 4;
                const uint32_t type = attribute & 0xffff;
                size_t skip = 0;
                switch (type) {
                case 0:
                    if (version > 0x1104500) skip = 40;
                    else if (version > 0x1104220) skip = 24 + 3 + (version > 0x1104260 ? 1 : 0);
                    else skip = 32;
                    break;
                case 1:
                    if (version <= 0x1104500) {
                        skip = 16 + 8 + 16 + 8 + 1 + (version > 0x1104180 ? 1 : 0) +
                               (version > 0x1104210 ? 1 : 0) + (version > 0x1104400 ? 1 : 0);
                    } else {
                        skip = 52;
                    }
                    break;
                case 2: skip = 8; break;
                case 3: skip = 52; break;
                case 4: skip = 16 + 8 + 16 + 8 + 20 + 1 + 8 + 4; break;
                case 5: skip = 4 + 4 + 4 + 4 + 16 + 4 + 4 + 4 + 4 + 4 + 16; break;
                case 6: skip = 12; break;
                case 7: skip = 0; break;
                case 8: skip = 64; break;
                default: return Fail(error, "unknown material attribute type");
                }
                if (!require(skip)) return Fail(error, "material attribute data truncated");
                pos += skip;
            }
        }
        if (version <= 0x1105070 && (flags & (1u << 16))) {
            if (!require(8)) return Fail(error, "material trailer truncated");
            pos += 8;
        }
        if (wanted_material) {
            if (!wanted_texture)
                return Fail(error, std::string("texture ") + texture_name + " is not used by material " + material_name);
            if (out_chunk) *out_chunk = chunk;
            return true;
        }
    }
    return Fail(error, std::string("material ") + material_name + " not found");
}

bool SetMaterialTextureReference(const Bytes& gfs, const char* material_name, const char* texture_name,
                                 const Bytes& new_reference, Bytes& out, std::string* error) {
    size_t ref_offset = 0, ref_size = 0;
    GfsChunk chunk;
    uint32_t version = 0;
    if (!LocateMaterialTexture(gfs, material_name, texture_name, ref_offset, ref_size, nullptr, &chunk, version,
                               error))
        return false;
    const size_t payload_size = chunk.length - 16;
    if (ref_offset > payload_size || ref_size > payload_size - ref_offset)
        return Fail(error, "material reference out of range");
    const auto payload_begin = gfs.begin() + std::ptrdiff_t(chunk.offset + 16);
    Bytes new_payload;
    new_payload.reserve(payload_size - ref_size + new_reference.size());
    new_payload.insert(new_payload.end(), payload_begin, payload_begin + std::ptrdiff_t(ref_offset));
    new_payload.insert(new_payload.end(), new_reference.begin(), new_reference.end());
    new_payload.insert(new_payload.end(), payload_begin + std::ptrdiff_t(ref_offset + ref_size),
                       payload_begin + std::ptrdiff_t(payload_size));
    if (!RewriteGfsChunk(gfs, chunk, new_payload, out)) return Fail(error, "GFS chunk rewrite failed");
    return true;
}

bool AddTextureInGfs(const Bytes& gfs, const char* texture_name, const Bytes& dds, Bytes& out,
                     std::string* error) {
    if (dds.size() < 128 || dds.size() > 0xFFFFFFFFu) return Fail(error, "texture data invalid");
    const size_t name_len = std::strlen(texture_name);
    if (name_len > 0xFFFF) return Fail(error, "texture name too long");
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto chunk_it = chunks.find(0x000100FC);
    if (chunk_it == chunks.end() || chunk_it->second.length < 20) return Fail(error, "GFS texture chunk missing");
    const GfsChunk& chunk = chunk_it->second;
    const uint8_t* data = gfs.data() + chunk.offset + 16;
    const size_t size = chunk.length - 16;
    size_t pos = 0;
    const auto require = [&](size_t count) { return pos <= size && count <= size - pos; };
    if (!require(4)) return Fail(error, "texture table truncated");
    const uint32_t count = Be32(data);
    pos = 4;
    if (count > 4096) return Fail(error, "texture table too large");
    for (uint32_t i = 0; i < count; ++i) {
        if (!require(2)) return Fail(error, "texture entry truncated");
        const size_t n = Be16(data + pos);
        if (!require(2 + n + 6)) return Fail(error, "texture entry out of range");
        const bool exists = n == name_len && std::memcmp(data + pos + 2, texture_name, n) == 0;
        if (exists) return Fail(error, std::string("texture ") + texture_name + " already present");
        pos += 2 + n + 6;
        const size_t data_size = Be32(data + pos - 4);
        if (!require(data_size + 4)) return Fail(error, "texture data out of range");
        pos += data_size + 4;
    }
    Bytes payload;
    payload.reserve(size + 2 + name_len + 4 + dds.size() + 4);
    const auto append_be32 = [&](uint32_t value) {
        payload.push_back(uint8_t(value >> 24));
        payload.push_back(uint8_t(value >> 16));
        payload.push_back(uint8_t(value >> 8));
        payload.push_back(uint8_t(value));
    };
    const auto append_be16 = [&](uint16_t value) {
        payload.push_back(uint8_t(value >> 8));
        payload.push_back(uint8_t(value));
    };
    append_be32(count + 1);
    payload.insert(payload.end(), data + 4, data + size);
    append_be16(uint16_t(name_len));
    payload.insert(payload.end(), texture_name, texture_name + name_len);
    append_be16(1);
    append_be32(uint32_t(dds.size()));
    payload.insert(payload.end(), dds.begin(), dds.end());
    append_be32(0x01010000u);
    if (!RewriteGfsChunk(gfs, chunk, payload, out)) return Fail(error, "GFS chunk rewrite failed");
    return true;
}

bool ListMaterialTextures(const Bytes& gfs, const char* material_name, std::vector<std::string>& out,
                          std::string* error) {
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto chunk_it = chunks.find(0x000100FB);
    if (chunk_it == chunks.end() || chunk_it->second.length < 20) return Fail(error, "GFS material chunk missing");
    const GfsChunk& chunk = chunk_it->second;
    const uint32_t version = Be32(gfs.data() + chunk.offset);
    if (version <= 0x1080000) return Fail(error, "unsupported material chunk version");
    const uint8_t* data = gfs.data() + chunk.offset + 16;
    const size_t size = chunk.length - 16;
    size_t pos = 0;
    const auto require = [&](size_t count) { return pos <= size && count <= size - pos; };
    if (!require(4)) return Fail(error, "material table truncated");
    const uint32_t count = Be32(data + pos);
    pos += 4;
    if (count > 4096) return Fail(error, "material table too large");
    for (uint32_t m = 0; m < count; ++m) {
        if (!require(2)) return Fail(error, "material truncated");
        const size_t name_len = Be16(data + pos);
        if (!require(2 + name_len + 4)) return Fail(error, "material name truncated");
        const std::string name(reinterpret_cast<const char*>(data + pos + 2), name_len);
        pos += 2 + name_len + 4;
        if (!require(4)) return Fail(error, "material flags truncated");
        const uint32_t flags = Be32(data + pos);
        pos += 4;
        const size_t fixed = 72 + (version <= 0x1103040 ? 10 : 6) + 20 + (version > 0x1103040 ? 4 : 0);
        if (!require(fixed)) return Fail(error, "material fields truncated");
        pos += fixed;
        const bool wanted = name == material_name;
        for (int bit = 20; bit < 30; ++bit) {
            if (!(flags & (1u << bit))) continue;
            if (!require(2)) return Fail(error, "material texture name truncated");
            const size_t tex_len = Be16(data + pos);
            if (!require(2 + tex_len + 4)) return Fail(error, "material texture reference truncated");
            if (wanted) out.emplace_back(reinterpret_cast<const char*>(data + pos + 2), tex_len);
            pos += 2 + tex_len + 4;
            if (!require(72)) return Fail(error, "material texture slot truncated");
            pos += 72;
        }
        if (wanted) return true;
        if (flags & (1u << 16)) {
            if (!require(4)) return Fail(error, "material attributes truncated");
            const int32_t attribute_count = int32_t(Be32(data + pos));
            pos += 4;
            if (attribute_count < 0 || attribute_count > 65536) return Fail(error, "material attributes invalid");
            for (int32_t a = 0; a < attribute_count; ++a) {
                if (!require(4)) return Fail(error, "material attribute truncated");
                const uint32_t attribute = Be32(data + pos);
                pos += 4;
                const uint32_t type = attribute & 0xffff;
                size_t skip = 0;
                switch (type) {
                case 0:
                    if (version > 0x1104500) skip = 40;
                    else if (version > 0x1104220) skip = 24 + 3 + (version > 0x1104260 ? 1 : 0);
                    else skip = 32;
                    break;
                case 1:
                    if (version <= 0x1104500) {
                        skip = 16 + 8 + 16 + 8 + 1 + (version > 0x1104180 ? 1 : 0) +
                               (version > 0x1104210 ? 1 : 0) + (version > 0x1104400 ? 1 : 0);
                    } else {
                        skip = 52;
                    }
                    break;
                case 2: skip = 8; break;
                case 3: skip = 52; break;
                case 4: skip = 16 + 8 + 16 + 8 + 20 + 1 + 8 + 4; break;
                case 5: skip = 4 + 4 + 4 + 4 + 16 + 4 + 4 + 4 + 4 + 4 + 16; break;
                case 6: skip = 12; break;
                case 7: skip = 0; break;
                case 8: skip = 64; break;
                default: return Fail(error, "unknown material attribute type");
                }
                if (!require(skip)) return Fail(error, "material attribute data truncated");
                pos += skip;
            }
            if (version <= 0x1105070 && (flags & (1u << 16))) {
                if (!require(8)) return Fail(error, "material trailer truncated");
                pos += 8;
            }
        }
    }
    return Fail(error, std::string("material ") + material_name + " not found");
}

bool FindMaterialAttribute8(const Bytes& gfs, const char* material_name, size_t& offset, size_t& length,
                            std::string* error) {
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto chunk_it = chunks.find(0x000100FB);
    if (chunk_it == chunks.end() || chunk_it->second.length < 20) return Fail(error, "GFS material chunk missing");
    const GfsChunk& chunk = chunk_it->second;
    const uint32_t version = Be32(gfs.data() + chunk.offset);
    if (version <= 0x1080000) return Fail(error, "unsupported material chunk version");
    const uint8_t* data = gfs.data() + chunk.offset + 16;
    const size_t size = chunk.length - 16;
    size_t pos = 0;
    const auto require = [&](size_t count) { return pos <= size && count <= size - pos; };
    if (!require(4)) return Fail(error, "material table truncated");
    const uint32_t count = Be32(data + pos);
    pos += 4;
    if (count > 4096) return Fail(error, "material table too large");
    for (uint32_t m = 0; m < count; ++m) {
        if (!require(2)) return Fail(error, "material truncated");
        const size_t name_len = Be16(data + pos);
        if (!require(2 + name_len + 4)) return Fail(error, "material name truncated");
        const std::string name(reinterpret_cast<const char*>(data + pos + 2), name_len);
        pos += 2 + name_len + 4;
        if (!require(4)) return Fail(error, "material flags truncated");
        const uint32_t flags = Be32(data + pos);
        pos += 4;
        const size_t fixed = 72 + (version <= 0x1103040 ? 10 : 6) + 20 + (version > 0x1103040 ? 4 : 0);
        if (!require(fixed)) return Fail(error, "material fields truncated");
        pos += fixed;
        for (int bit = 20; bit < 30; ++bit) {
            if (!(flags & (1u << bit))) continue;
            if (!require(2)) return Fail(error, "material texture name truncated");
            const size_t tex_len = Be16(data + pos);
            if (!require(2 + tex_len + 4)) return Fail(error, "material texture reference truncated");
            pos += 2 + tex_len + 4;
            if (!require(72)) return Fail(error, "material texture slot truncated");
            pos += 72;
        }
        size_t attribute_offset = 0, attribute_length = 0;
        if (flags & (1u << 16)) {
            if (!require(4)) return Fail(error, "material attributes truncated");
            const int32_t attribute_count = int32_t(Be32(data + pos));
            pos += 4;
            if (attribute_count < 0 || attribute_count > 65536) return Fail(error, "material attributes invalid");
            for (int32_t a = 0; a < attribute_count; ++a) {
                if (!require(4)) return Fail(error, "material attribute truncated");
                const size_t at = pos;
                const uint32_t attribute = Be32(data + pos);
                pos += 4;
                const uint32_t type = attribute & 0xffff;
                size_t skip = 0;
                switch (type) {
                case 0:
                    if (version > 0x1104500) skip = 40;
                    else if (version > 0x1104220) skip = 24 + 3 + (version > 0x1104260 ? 1 : 0);
                    else skip = 32;
                    break;
                case 1:
                    if (version <= 0x1104500) {
                        skip = 16 + 8 + 16 + 8 + 1 + (version > 0x1104180 ? 1 : 0) +
                               (version > 0x1104210 ? 1 : 0) + (version > 0x1104400 ? 1 : 0);
                    } else {
                        skip = 52;
                    }
                    break;
                case 2: skip = 8; break;
                case 3: skip = 52; break;
                case 4: skip = 16 + 8 + 16 + 8 + 20 + 1 + 8 + 4; break;
                case 5: skip = 4 + 4 + 4 + 4 + 16 + 4 + 4 + 4 + 4 + 4 + 16; break;
                case 6: skip = 12; break;
                case 7: skip = 0; break;
                case 8: skip = 64; break;
                default: return Fail(error, "unknown material attribute type");
                }
                if (!require(skip)) return Fail(error, "material attribute data truncated");
                if (type == 8) {
                    attribute_offset = size_t(chunk.offset + 16) + at;
                    attribute_length = 4 + skip;
                }
                pos += skip;
            }
            if (version <= 0x1105070) {
                if (!require(8)) return Fail(error, "material trailer truncated");
                pos += 8;
            }
        }
        if (name == material_name) {
            if (attribute_length == 0) return Fail(error, std::string("material ") + material_name + " has no attribute 8");
            offset = attribute_offset;
            length = attribute_length;
            return true;
        }
    }
    return Fail(error, std::string("material ") + material_name + " not found");
}

// Copies the source skin material's CFB toon/rim attribute so a retargeted body keeps the source shading.
bool CopyMaterialAttribute8(Bytes& target, const char* target_material, const Bytes& source,
                            const char* source_material, std::string* error) {
    size_t source_offset = 0, source_length = 0, target_offset = 0, target_length = 0;
    if (!FindMaterialAttribute8(source, source_material, source_offset, source_length, error) ||
        !FindMaterialAttribute8(target, target_material, target_offset, target_length, error))
        return false;
    if (source_length != target_length) return Fail(error, "material shading attribute sizes differ");
    if (source_offset > source.size() || source_length > source.size() - source_offset ||
        target_offset > target.size() || target_length > target.size() - target_offset)
        return Fail(error, "material shading attribute out of range");
    std::memcpy(target.data() + target_offset, source.data() + source_offset, target_length);
    return true;
}

bool ReplaceTextureInGfs(const Bytes& gfs, const char* texture_name, const Bytes& new_dds, Bytes& out,
                         std::string* error);

bool ApplySkinTextures(const Bytes& gfs, const char* material_name, const Bytes& source_gfs,
                       const char* source_material_name, const Bytes& color_dds, const Bytes& shadow_dds, Bytes& out,
                       std::string* error, bool keep_target_names = false) {
    std::vector<std::string> source_textures, target_textures;
    if (!ListMaterialTextures(source_gfs, source_material_name, source_textures, error) ||
        !ListMaterialTextures(gfs, material_name, target_textures, error))
        return false;
    if (source_textures.empty() || target_textures.empty())
        return Fail(error, std::string("material ") + material_name + " has no texture");
    Bytes current = gfs;
    // Replacing in place preserves per-character texture names when multiple models share a scene (the GFD runtime
    // deduplicates textures by name across loaded models).
    if (keep_target_names) {
        Bytes next;
        if (!ReplaceTextureInGfs(current, target_textures[0].c_str(), color_dds, next, error)) return false;
        current = std::move(next);
        if (target_textures.size() >= 2 && !shadow_dds.empty()) {
            if (!ReplaceTextureInGfs(current, target_textures[1].c_str(), shadow_dds, next, error)) return false;
            current = std::move(next);
        }
        out = std::move(current);
        return true;
    }
    const auto ensure_texture = [&](const std::string& name, const Bytes& dds) -> bool {
        size_t offset = 0, size = 0;
        std::string unused;
        Bytes next;
        if (FindTextureData(current, name.c_str(), offset, size, &unused)) {
            if (!ReplaceTextureInGfs(current, name.c_str(), dds, next, error)) return false;
        } else {
            if (!AddTextureInGfs(current, name.c_str(), dds, next, error)) return false;
        }
        current = std::move(next);
        return true;
    };
    const auto bind_texture = [&](const std::string& target_name, const std::string& source_name) -> bool {
        size_t offset = 0, size = 0;
        uint32_t version = 0;
        Bytes reference, next;
        if (!LocateMaterialTexture(source_gfs, source_material_name, source_name.c_str(), offset, size, &reference,
                                   nullptr, version, error))
            return false;
        if (!SetMaterialTextureReference(current, material_name, target_name.c_str(), reference, next, error))
            return false;
        current = std::move(next);
        return true;
    };
    if (!ensure_texture(source_textures[0], color_dds) || !bind_texture(target_textures[0], source_textures[0]))
        return false;
    if (target_textures.size() >= 2 && source_textures.size() >= 2 && !shadow_dds.empty()) {
        if (!ensure_texture(source_textures[1], shadow_dds) ||
            !bind_texture(target_textures[1], source_textures[1]))
            return false;
    }
    out = std::move(current);
    return true;
}

size_t MeshVertexStride(uint32_t attributes, uint32_t flags) {
    size_t stride = 0;
    for (const std::pair<uint32_t, size_t>& part : {std::pair<uint32_t, size_t>{0x2, 12}, {0x10, 12},
                                                    {0x10000000, 12}, {0x20000000, 12}, {0x40, 4}, {0x100, 8},
                                                    {0x200, 8}, {0x400, 8}, {0x40000000, 4}}) {
        if (attributes & part.first) stride += part.second;
    }
    if (flags & 1) stride += 20;
    return stride;
}

// Collapses a mesh to degenerate triangles without changing the GFS chunk sizes.
bool HideMeshInGfsImpl(Bytes& gfs, const char* material, bool required, std::string* error,
                       uint32_t required_vertices = 0) {
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto node = chunks.find(0x00010003);
    if (node == chunks.end() || node->second.length < 16) {
        if (!required) return true;
        return Fail(error, "GFS node chunk missing");
    }
    uint8_t* payload = gfs.data() + node->second.offset + 16;
    const size_t payload_size = node->second.length - 16;
    const size_t name_len = std::strlen(material);
    for (size_t pos = 0; pos + 22 <= payload_size; ++pos) {
        const uint32_t flags = Be32(payload + pos);
        const uint32_t low = flags & 0x1f;
        if ((low != 0x1f && low != 0x1e) || (flags & 4) == 0) continue;
        const uint32_t attributes = Be32(payload + pos + 4);
        const uint32_t triangles = Be32(payload + pos + 8);
        if (Be16(payload + pos + 12) != 1 || triangles == 0 || triangles > 60000) continue;
        const uint32_t vertices = Be32(payload + pos + 14);
        if (vertices == 0 || vertices > 30000 || (required_vertices && vertices != required_vertices)) continue;
        const size_t stride = MeshVertexStride(attributes, flags);
        if (stride == 0 || stride > 256) continue;
        size_t index_pos = pos + 22 + stride * size_t(vertices);
        if (index_pos > payload_size) continue;
        if (flags & 64) {
            if (payload_size - index_pos < 8) continue;
            const uint32_t morph_count = Be32(payload + index_pos + 4);
            if (morph_count > 512) continue;
            size_t at = index_pos + 8;
            bool valid = true;
            for (uint32_t m = 0; m < morph_count; ++m) {
                if (at > payload_size || payload_size - at < 8) {
                    valid = false;
                    break;
                }
                const uint32_t morph_vertices = Be32(payload + at + 4);
                if (morph_vertices > 30000 || payload_size - at - 8 < size_t(morph_vertices) * 12) {
                    valid = false;
                    break;
                }
                at += 8 + size_t(morph_vertices) * 12;
            }
            if (!valid) continue;
            index_pos = at;
        }
        const size_t material_pos = index_pos + size_t(triangles) * 6;
        if (material_pos + 2 > payload_size) continue;
        if (material_pos + 2 + name_len > payload_size || Be16(payload + material_pos) != name_len ||
            std::memcmp(payload + material_pos + 2, material, name_len) != 0)
            continue;
        std::memset(payload + index_pos, 0, size_t(triangles) * 6);
        return true;
    }
    if (!required) return true;
    return Fail(error, std::string("mesh ") + material + " not found");
}

bool HideMeshInGfs(Bytes& gfs, const char* material, std::string* error) {
    return HideMeshInGfsImpl(gfs, material, true, error);
}

bool HideMeshIfPresent(Bytes& gfs, const char* material, std::string* error) {
    return HideMeshInGfsImpl(gfs, material, false, error);
}

bool HideMeshWithVerticesIfPresent(Bytes& gfs, const char* material, uint32_t vertices, std::string* error) {
    return HideMeshInGfsImpl(gfs, material, false, error, vertices);
}

// Pulls the retargeted upper body neck weights toward the head bone so the neck follows head poses and keeps the
// throat joined to the face rim.
void BlendNeckHeadWeights(Bytes& mesh, uint32_t vertex_count, uint8_t head_bone) {
    if (vertex_count == 0 || mesh.size() < 22 + size_t(vertex_count) * 52) return;
    float min_y = std::numeric_limits<float>::max(), max_y = std::numeric_limits<float>::lowest();
    float min_z = std::numeric_limits<float>::max(), max_z = std::numeric_limits<float>::lowest();
    for (uint32_t v = 0; v < vertex_count; ++v) {
        const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float y = BeFloat(vertex + 4), z = BeFloat(vertex + 8);
        min_y = std::min(min_y, y);
        max_y = std::max(max_y, y);
        min_z = std::min(min_z, z);
        max_z = std::max(max_z, z);
    }
    const bool y_up = (max_y - min_y) > (max_z - min_z);
    const int up_axis = y_up ? 1 : 2;
    const float h_low = y_up ? (max_y - 8.5f) : 71.0f;
    const float h_high = y_up ? (max_y - 4.0f) : 75.5f;
    for (uint32_t v = 0; v < vertex_count; ++v) {
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float x = BeFloat(vertex), h = BeFloat(vertex + 4 * up_axis);
        const float ax = std::fabs(x);
        if (h <= h_low || ax >= 8.0f) continue;
        const float weight =
            std::min(0.94f, SmoothStep(h_low, h_high, h)) * (1.0f - SmoothStep(5.0f, 8.0f, ax));
        if (weight <= 0.01f) continue;
        float w[4];
        uint8_t bones[4];
        int head_slot = -1;
        for (int k = 0; k < 4; ++k) {
            w[k] = BeFloat(vertex + 32 + 4 * k);
            bones[k] = vertex[51 - k];
            if (bones[k] == head_bone && w[k] > 0.0f) head_slot = k;
        }
        if (head_slot >= 0 && w[head_slot] >= weight) continue;
        if (head_slot < 0) {
            head_slot = 0;
            for (int k = 1; k < 4; ++k) {
                if (w[k] < w[head_slot]) head_slot = k;
            }
        }
        float other_sum = 0.0f;
        for (int k = 0; k < 4; ++k) {
            if (k != head_slot) other_sum += w[k];
        }
        if (other_sum <= 1e-6f) continue;
        const float scale = (1.0f - weight) / other_sum;
        for (int k = 0; k < 4; ++k) {
            if (k != head_slot) w[k] *= scale;
            PutBeFloat(vertex + 32 + 4 * k, w[k]);
        }
        bones[head_slot] = head_bone;
        w[head_slot] = weight;
        PutBeFloat(vertex + 32 + 4 * head_slot, weight);
        for (int k = 0; k < 4; ++k) vertex[51 - k] = bones[k];
    }
}

bool HideMeshes(Bytes& gfs, std::initializer_list<const char*> names, std::string* error) {
    for (const char* name : names) {
        if (!HideMeshInGfs(gfs, name, error)) return false;
    }
    return true;
}

bool HideMeshesIfPresent(Bytes& gfs, std::initializer_list<const char*> names, std::string* error) {
    for (const char* name : names) {
        if (!HideMeshIfPresent(gfs, name, error)) return false;
    }
    return true;
}

bool HideAllMeshesWithMaterialImpl(Bytes& gfs, const char* material, bool required, std::string* error) {
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto node = chunks.find(0x00010003);
    if (node == chunks.end() || node->second.length < 16) {
        if (!required) return true;
        return Fail(error, "GFS node chunk missing");
    }
    uint8_t* payload = gfs.data() + node->second.offset + 16;
    const size_t payload_size = node->second.length - 16;
    const size_t name_len = std::strlen(material);
    bool found = false;
    for (size_t pos = 0; pos + 22 <= payload_size; ++pos) {
        const uint32_t flags = Be32(payload + pos);
        const uint32_t low = flags & 0x1f;
        if ((low != 0x1f && low != 0x1e) || (flags & 4) == 0) continue;
        const uint32_t attributes = Be32(payload + pos + 4);
        const size_t stride = MeshVertexStride(attributes, flags);
        if (stride == 0 || stride > 256) continue;
        const uint32_t triangles = Be32(payload + pos + 8);
        if (Be16(payload + pos + 12) != 1 || triangles == 0 || triangles > 60000) continue;
        const uint32_t vertices = Be32(payload + pos + 14);
        if (vertices == 0 || vertices > 30000) continue;
        size_t at = pos + 22 + stride * size_t(vertices);
        if (at > payload_size) continue;
        if (flags & 64) {
            if (payload_size - at < 8) continue;
            const uint32_t morph_count = Be32(payload + at + 4);
            if (morph_count > 512) continue;
            at += 8;
            bool valid = true;
            for (uint32_t m = 0; m < morph_count; ++m) {
                if (payload_size - at < 8) {
                    valid = false;
                    break;
                }
                const uint32_t morph_vertices = Be32(payload + at + 4);
                if (morph_vertices > 30000 || payload_size - at - 8 < size_t(morph_vertices) * 12) {
                    valid = false;
                    break;
                }
                at += 8 + size_t(morph_vertices) * 12;
            }
            if (!valid) continue;
        }
        const size_t index_pos = at;
        const size_t material_pos = index_pos + size_t(triangles) * 6;
        if (material_pos + 2 + name_len > payload_size) continue;
        if (Be16(payload + material_pos) != name_len ||
            std::memcmp(payload + material_pos + 2, material, name_len) != 0)
            continue;
        std::memset(payload + index_pos, 0, size_t(triangles) * 6);
        found = true;
    }
    if (found) return true;
    if (!required) return true;
    return Fail(error, std::string("mesh ") + material + " not found");
}

bool HideAllMeshesWithMaterialIfPresent(Bytes& gfs, const char* material, std::string* error) {
    return HideAllMeshesWithMaterialImpl(gfs, material, false, error);
}

bool StripVincentClothes(Bytes& gfs, std::string* error) {
    static const char* const kParts[] = {
        "pant", "pant ura", "pant2", "houtai", "vinc_body_line", "vinc_body_line_1", "vinc_s_line_1_1_1",
    };
    for (const char* part : kParts) {
        if (!HideMeshIfPresent(gfs, part, error)) return false;
    }
    return true;
}

bool StripRinClothes(Bytes& gfs, std::string* error) {
    static const char* const kParts[] = {
        "rin_body", "rin_enamel", "rin_body_outline", "rin_body_40", "rin_enamel_40", "rin_body40_outline",
        "rin_body 02", "rin_enamel 02", "rin_body 02_outline",
        "mt_bra_40", "mt_bra_40_r", "mt_skin_outline",
        "rin_metal_br", "rin_glass_br", "rin_black_br", "rin_light_br", "bracelet_bure_outline", "rin_glass_br_1",
    };
    for (const char* part : kParts) {
        if (!HideMeshIfPresent(gfs, part, error)) return false;
    }
    return true;
}

bool ReplaceTextureInGfs(const Bytes& gfs, const char* texture_name, const Bytes& new_dds, Bytes& out,
                         std::string* error) {
    if (gfs.size() < 16 || std::memcmp(gfs.data(), "GFS0", 4) != 0) return Fail(error, "not a GFS model");
    size_t chunk_at = 0, chunk_len = 0, at = 16;
    while (at + 16 <= gfs.size()) {
        const uint32_t type = Be32(gfs.data() + at + 4);
        const size_t length = Be32(gfs.data() + at + 8);
        if (type == 0 && length == 0) break;
        if (length < 16 || length > gfs.size() - at) return Fail(error, "GFS chunk out of range");
        if (type == 0x000100FC) {
            chunk_at = at;
            chunk_len = length;
            break;
        }
        at += length;
    }
    if (chunk_at == 0) return Fail(error, "GFS texture chunk missing");
    const size_t data = chunk_at + 16, data_size = chunk_len - 16, end = data + data_size;
    if (data_size < 4) return Fail(error, "texture table truncated");
    const uint32_t count = Be32(gfs.data() + data);
    if (count > 4096) return Fail(error, "texture table too large");
    Bytes payload;
    payload.reserve(data_size + new_dds.size());
    const auto append_be32 = [&](uint32_t value) {
        payload.push_back(uint8_t(value >> 24));
        payload.push_back(uint8_t(value >> 16));
        payload.push_back(uint8_t(value >> 8));
        payload.push_back(uint8_t(value));
    };
    const auto append_be16 = [&](uint16_t value) {
        payload.push_back(uint8_t(value >> 8));
        payload.push_back(uint8_t(value));
    };
    append_be32(count);
    size_t pos = data + 4;
    bool found = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (pos > end || end - pos < 2) return Fail(error, "texture entry truncated");
        const size_t name_len = Be16(gfs.data() + pos);
        pos += 2;
        if (name_len > 255 || pos > end || end - pos < name_len + 6)
            return Fail(error, "texture entry out of range");
        const std::string name(reinterpret_cast<const char*>(gfs.data() + pos), name_len);
        const uint8_t* name_ptr = gfs.data() + pos;
        pos += name_len;
        const uint16_t format = Be16(gfs.data() + pos);
        pos += 2;
        const size_t size = Be32(gfs.data() + pos);
        pos += 4;
        if (size > end - pos || end - pos - size < 4) return Fail(error, "texture data out of range");
        const uint8_t* data_ptr = gfs.data() + pos;
        const uint8_t* trailing = gfs.data() + pos + size;
        const bool match = name == texture_name;
        append_be16(uint16_t(name_len));
        payload.insert(payload.end(), name_ptr, name_ptr + name_len);
        append_be16(format);
        if (match) {
            if (format != 1) return Fail(error, name + ": texture is not DDS");
            append_be32(uint32_t(new_dds.size()));
            payload.insert(payload.end(), new_dds.begin(), new_dds.end());
            found = true;
        } else {
            append_be32(uint32_t(size));
            payload.insert(payload.end(), data_ptr, data_ptr + size);
        }
        payload.insert(payload.end(), trailing, trailing + 4);
        pos += size + 4;
    }
    if (!found) return Fail(error, std::string("texture ") + texture_name + " not found");
    Bytes replacement;
    replacement.reserve(16 + payload.size());
    replacement.insert(replacement.end(), gfs.begin() + std::ptrdiff_t(chunk_at),
                       gfs.begin() + std::ptrdiff_t(chunk_at + 16));
    const uint32_t chunk_length = uint32_t(16 + payload.size());
    for (int i = 0; i < 4; ++i) replacement[8 + size_t(i)] = uint8_t(chunk_length >> (24 - 8 * i));
    replacement.insert(replacement.end(), payload.begin(), payload.end());
    out.clear();
    out.reserve(gfs.size() - chunk_len + replacement.size());
    out.insert(out.end(), gfs.begin(), gfs.begin() + std::ptrdiff_t(chunk_at));
    out.insert(out.end(), replacement.begin(), replacement.end());
    out.insert(out.end(), gfs.begin() + std::ptrdiff_t(chunk_at + chunk_len), gfs.end());
    return true;
}

bool CleanVincentModelTextures(Bytes& gfs, std::string* error) {
    static const char* const kTextures[] = {"vincent_p_body001FB.dds", "vincent_p_body001FB_sh.dds"};
    Bytes textures[2];
    bool present[2] = {false, false};
    size_t offset = 0, size = 0;
    std::string why;
    for (size_t i = 0; i < 2; ++i) {
        if (!FindTextureData(gfs, kTextures[i], offset, size, &why)) continue;
        if (!ExtractTextureDds(gfs, kTextures[i], textures[i], error)) return false;
        present[i] = true;
    }
    if (!present[0]) return true;
    std::vector<uint8_t> mask;
    uint32_t mask_width = 0, mask_height = 0;
    if (!CleanVincentBodyTexture(textures[0], error, &mask, &mask_width, &mask_height)) return false;
    if (present[1] && !CleanVincentShadowTexture(textures[1], mask.data(), mask_width, mask_height, error))
        return false;
    for (size_t i = 0; i < 2; ++i) {
        if (!present[i]) continue;
        Bytes full, replaced;
        if (!MakeFullMipDxt1Dds(textures[i], full, error) ||
            !ReplaceTextureInGfs(gfs, kTextures[i], full, replaced, error))
            return false;
        gfs = std::move(replaced);
    }
    return true;
}

// Rin's title model has no torso mesh under the dress. Builds one complete nude body from the skin body meshes of
// c03_03 scaled to the title body and remaps their skinning to the title skeleton by bone name.
bool BuildRinTitleModel(const Bytes& title, const Bytes& source, Bytes& out, std::string* error) {
    std::map<uint32_t, GfsChunk> title_chunks, source_chunks;
    if (!ReadGfsChunks(title, title_chunks, error) || !ReadGfsChunks(source, source_chunks, error)) return false;
    const auto title_node = title_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (title_node == title_chunks.end() || title_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Rin title model has no node chunk");
    const uint8_t* title_payload = title.data() + title_node->second.offset + 16;
    const size_t title_size = title_node->second.length - 16;
    const uint8_t* source_payload = source.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan skin, body, enamel;
    if (!FindMeshInPayload(title_payload, title_size, "rin_skin", skin, error) ||
        !FindMeshInPayload(title_payload, title_size, "rin_body", body, error) ||
        !FindMeshInPayload(title_payload, title_size, "rin_enamel", enamel, error))
        return false;
    const MeshSpan donors[] = {skin, body, enamel};
    float target_min[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                           std::numeric_limits<float>::max()};
    float target_max[3] = {std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
                           std::numeric_limits<float>::lowest()};
    for (const MeshSpan& donor : donors) {
        for (uint32_t i = 0; i < donor.vertex_count; ++i) {
            const uint8_t* vertex = title_payload + donor.vertices + size_t(i) * 52;
            const float xyz[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
            for (int c = 0; c < 3; ++c) {
                target_min[c] = std::min(target_min[c], xyz[c]);
                target_max[c] = std::max(target_max[c], xyz[c]);
            }
        }
    }
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    float source_min[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                           std::numeric_limits<float>::max()};
    float source_max[3] = {std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
                           std::numeric_limits<float>::lowest()};
    for (const char* name : source_names) {
        MeshSpan mesh;
        if (!FindMeshInPayload(source_payload, source_size, name, mesh, error)) return false;
        for (uint32_t i = 0; i < mesh.vertex_count; ++i) {
            const uint8_t* vertex = source_payload + mesh.vertices + size_t(i) * 52;
            const float xyz[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
            for (int c = 0; c < 3; ++c) {
                source_min[c] = std::min(source_min[c], xyz[c]);
                source_max[c] = std::max(source_max[c], xyz[c]);
            }
        }
    }
    VertexTransform transform;
    transform.reduce_chest = true;
    for (int c = 0; c < 3; ++c) {
        if (source_max[c] <= source_min[c]) return Fail(error, "nude body has no size");
        const float scale = (target_max[c] - target_min[c]) / (source_max[c] - source_min[c]);
        transform.m[c * 4] = scale;
        transform.t[c] = target_min[c] - source_min[c] * scale;
    }
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 4, transform, kRinBoneMap,
                           sizeof(kRinBoneMap), title_payload + skin.material, skin.end - skin.material, new_mesh,
                           error))
        return false;
    if (!ReplaceMeshInGfs(title, "rin_skin", new_mesh, out, error)) return false;
    if (!FillTexture(out, "rin_body10_t01FB_sh.dds", 0xFFFF, error)) return false;
    size_t title_diffuse_offset = 0, title_diffuse_size = 0;
    if (!FillTexture(out, "rin_body01_t01FB.dds", Rgb565(231, 204, 181), error) ||
        !FindTextureData(out, "rin_body01_t01FB.dds", title_diffuse_offset, title_diffuse_size, error))
        return false;
    static constexpr float kRinGain[3] = {1.030f, 1.000f, 1.030f};
    if (!PaintSkinDds(out.data() + title_diffuse_offset, title_diffuse_size, 0.09801f, 0.59317f, 24.0f,
                      kRinGain, error))
        return false;
    return HideMeshesIfPresent(out,
                               {"rin_body", "rin_enamel", "rin_body_outline", "rin_metal_br", "rin_glass_br",
                                "rin_black_br", "rin_light_br", "bracelet_bure_outline", "rin_glass_br_1"},
                               error);
}

// Catherine/Catharine title body (m091_004) already has nude body geometry with painted clothes; replace its body
// meshes with the c03_03 nude body, remap the skinning to its skeleton and use the clean painted c03 skin texture.
bool BuildTitle004Model(const Bytes& title, const Bytes& source, Bytes& out, std::string* error) {
    std::map<uint32_t, GfsChunk> title_chunks, source_chunks;
    if (!ReadGfsChunks(title, title_chunks, error) || !ReadGfsChunks(source, source_chunks, error)) return false;
    const auto title_node = title_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (title_node == title_chunks.end() || title_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Catherine title model has no node chunk");
    const uint8_t* title_payload = title.data() + title_node->second.offset + 16;
    const size_t title_size = title_node->second.length - 16;
    const uint8_t* source_payload = source.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_skin;
    if (!FindMeshInPayload(title_payload, title_size, "body_skin", target_skin, error)) return false;
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    VertexTransform transform;
    std::vector<uint8_t> bone_map(kC03ToTitle004Map, kC03ToTitle004Map + sizeof(kC03ToTitle004Map));
    RemapFeetToCalf(bone_map, 4, 16, 19, 44, 47, 50);
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 4, transform, bone_map.data(), bone_map.size(),
                           title_payload + target_skin.material, target_skin.end - target_skin.material, new_mesh,
                           error))
        return false;
    if (!ReplaceMeshInGfs(title, "body_skin", new_mesh, out, error)) return false;
    if (!FillTexture(out, "catharin_body_title_sh.dds", 0xFFFF, error)) return false;
    size_t title_diffuse_offset = 0, title_diffuse_size = 0, source_diffuse_offset = 0, source_diffuse_size = 0;
    if (!FindTextureData(out, "catharin_body_title_FB.dds", title_diffuse_offset, title_diffuse_size, error) ||
        !FindTextureData(source, "catharin_skinHD_t01FB.dds", source_diffuse_offset, source_diffuse_size, error))
        return false;
    if (title_diffuse_size != source_diffuse_size)
        return Fail(error, "Catherine title skin texture size differs");
    std::memcpy(out.data() + title_diffuse_offset, source.data() + source_diffuse_offset, title_diffuse_size);
    static constexpr float kNoGain[3] = {1.0f, 1.0f, 1.0f};
    return PaintSkinDds(out.data() + title_diffuse_offset, title_diffuse_size, 0.09801f, 0.59317f, 24.0f,
                        kNoGain, error);
}

bool AccumulateMeshBounds(const uint8_t* payload, size_t size, const char* const* names, size_t count,
                          float out_min[3], float out_max[3], std::string* error) {
    for (int c = 0; c < 3; ++c) {
        out_min[c] = std::numeric_limits<float>::max();
        out_max[c] = std::numeric_limits<float>::lowest();
    }
    for (size_t i = 0; i < count; ++i) {
        MeshSpan mesh;
        if (!FindMeshInPayload(payload, size, names[i], mesh, error)) return false;
        for (uint32_t v = 0; v < mesh.vertex_count; ++v) {
            const uint8_t* vertex = payload + mesh.vertices + size_t(v) * 52;
            const float xyz[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
            for (int c = 0; c < 3; ++c) {
                out_min[c] = std::min(out_min[c], xyz[c]);
                out_max[c] = std::max(out_max[c], xyz[c]);
            }
        }
    }
    return true;
}

struct BoneAffine {
    double r[9];
    double t[3];
};

bool InvertBoneAffine(const BoneAffine& a, BoneAffine& inv, std::string* error) {
    const double a00 = a.r[0], a01 = a.r[1], a02 = a.r[2];
    const double a10 = a.r[3], a11 = a.r[4], a12 = a.r[5];
    const double a20 = a.r[6], a21 = a.r[7], a22 = a.r[8];
    const double c00 = a11 * a22 - a12 * a21, c01 = -(a10 * a22 - a12 * a20), c02 = a10 * a21 - a11 * a20;
    const double c10 = -(a01 * a22 - a02 * a21), c11 = a00 * a22 - a02 * a20, c12 = -(a00 * a21 - a01 * a20);
    const double c20 = a01 * a12 - a02 * a11, c21 = -(a00 * a12 - a02 * a10), c22 = a00 * a11 - a01 * a10;
    const double det = a00 * c00 + a01 * c01 + a02 * c02;
    if (std::fabs(det) < 1e-12) return Fail(error, "bone matrix is singular");
    const double inv_det = 1.0 / det;
    inv.r[0] = c00 * inv_det;
    inv.r[1] = c10 * inv_det;
    inv.r[2] = c20 * inv_det;
    inv.r[3] = c01 * inv_det;
    inv.r[4] = c11 * inv_det;
    inv.r[5] = c21 * inv_det;
    inv.r[6] = c02 * inv_det;
    inv.r[7] = c12 * inv_det;
    inv.r[8] = c22 * inv_det;
    for (int row = 0; row < 3; ++row) {
        inv.t[row] = -(inv.r[row * 3] * a.t[0] + inv.r[row * 3 + 1] * a.t[1] + inv.r[row * 3 + 2] * a.t[2]);
    }
    return true;
}

int BoneAffineSign(const BoneAffine& a) {
    const double det = a.r[0] * (a.r[4] * a.r[8] - a.r[5] * a.r[7]) -
                       a.r[1] * (a.r[3] * a.r[8] - a.r[5] * a.r[6]) +
                       a.r[2] * (a.r[3] * a.r[7] - a.r[4] * a.r[6]);
    return det < 0.0 ? -1 : 1;
}

BoneAffine MultiplyBoneAffine(const BoneAffine& a, const BoneAffine& b) {
    BoneAffine out{};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            out.r[row * 3 + col] = a.r[row * 3] * b.r[col] + a.r[row * 3 + 1] * b.r[3 + col] +
                                   a.r[row * 3 + 2] * b.r[6 + col];
        }
        out.t[row] = a.r[row * 3] * b.t[0] + a.r[row * 3 + 1] * b.t[1] + a.r[row * 3 + 2] * b.t[2] + a.t[row];
    }
    return out;
}

// Mirrored helper bones on one rig can share a name with a right-handed bone on another; flipping the local axis that
// keeps the retarget rotation closest to its bind pose avoids reflecting the skin patch inside out.
bool RetargetBoneTransform(const BoneAffine& target, const BoneAffine& source, BoneAffine& out, std::string* error,
                           const BoneAffine* align_reference = nullptr) {
    BoneAffine inv_source{};
    if (!InvertBoneAffine(source, inv_source, error)) return false;
    out = MultiplyBoneAffine(target, inv_source);
    if (!align_reference && BoneAffineSign(target) == BoneAffineSign(source)) return true;
    double best_score = -1e30;
    BoneAffine best = out;
    for (int mask = 0; mask < 8; ++mask) {
        int flips = 0;
        for (int axis = 0; axis < 3; ++axis) flips += (mask >> axis) & 1;
        if (!align_reference && flips != 1) continue;
        BoneAffine flipped = target;
        for (int axis = 0; axis < 3; ++axis) {
            if ((mask & (1 << axis)) == 0) continue;
            for (int row = 0; row < 3; ++row) flipped.r[row * 3 + axis] = -flipped.r[row * 3 + axis];
        }
        const BoneAffine candidate = MultiplyBoneAffine(flipped, inv_source);
        double score = 0.0;
        if (align_reference) {
            if (BoneAffineSign(candidate) < 0) continue;
            for (int i = 0; i < 9; ++i) score += candidate.r[i] * align_reference->r[i];
        } else {
            score = candidate.r[0] + candidate.r[4] + candidate.r[8];
        }
        if (score > best_score) {
            best_score = score;
            best = candidate;
        }
    }
    out = best;
    return true;
}

// Erica's c08 rigs roll the left mune helper bone 180 degrees around its local X axis.
bool AlignsEricaLeftMune(const uint8_t* bone_map) {
    return bone_map == kC03ToEricaMap || bone_map == kC03ToEricaSelectMap || bone_map == kC03ToC08StoryMap ||
           bone_map == kC03ToC08WaitressMap || bone_map == kC03ToC08PuzzleMap;
}

BoneAffine ReadRawGfsAffine(const uint8_t* m) {
    BoneAffine b{};
    b.r[0] = BeFloat(m + 0);
    b.r[1] = BeFloat(m + 16);
    b.r[2] = BeFloat(m + 32);
    b.r[3] = BeFloat(m + 4);
    b.r[4] = BeFloat(m + 20);
    b.r[5] = BeFloat(m + 36);
    b.r[6] = BeFloat(m + 8);
    b.r[7] = BeFloat(m + 24);
    b.r[8] = BeFloat(m + 40);
    b.t[0] = BeFloat(m + 48);
    b.t[1] = BeFloat(m + 52);
    b.t[2] = BeFloat(m + 56);
    return b;
}

bool ReadGfsPalette(const Bytes& gfs, std::vector<BoneAffine>& out, std::string* error) {
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto node = chunks.find(0x00010003);
    if (node == chunks.end() || node->second.length < 16) return Fail(error, "GFS node chunk missing");
    const uint8_t* payload = gfs.data() + node->second.offset + 16;
    const size_t size = node->second.length - 16;
    if (size < 8) return Fail(error, "GFS palette truncated");
    if ((Be32(payload) & 4) == 0) return Fail(error, "GFS palette missing");
    const uint32_t count = Be32(payload + 4);
    if (count == 0 || count > 1024 || size < 8 + size_t(count) * 66) return Fail(error, "GFS palette invalid");
    out.clear();
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        BoneAffine p{};
        if (!InvertBoneAffine(ReadRawGfsAffine(payload + 8 + size_t(i) * 64), p, error)) return false;
        out.push_back(p);
    }
    return true;
}

// Adds a head entry in the body mesh's bind space; face and body palettes use different bind spaces.
bool AppendGfsBodyHeadPalette(const Bytes& gfs, uint8_t body_neck_palette, uint8_t face_neck_palette,
                              uint8_t face_head_palette, Bytes& out, uint8_t& head_palette, std::string* error) {
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto node = chunks.find(0x00010003);
    if (node == chunks.end() || node->second.length < 16) return Fail(error, "GFS node chunk missing");
    const uint8_t* payload = gfs.data() + node->second.offset + 16;
    const size_t size = node->second.length - 16;
    if (size < 8) return Fail(error, "GFS palette truncated");
    const uint32_t flags = Be32(payload), count = Be32(payload + 4);
    if ((flags & 4) == 0) return Fail(error, "GFS palette missing");
    if (count == 0 || count >= 256 || size < 8 + size_t(count) * 66)
        return Fail(error, "GFS palette cannot take another head bone");
    if (body_neck_palette >= count || face_neck_palette >= count || face_head_palette >= count)
        return Fail(error, "GFS palette index out of range");
    const size_t matrices = 8, indices = matrices + size_t(count) * 64;
    const uint16_t body_neck_node = Be16(payload + indices + size_t(body_neck_palette) * 2);
    const uint16_t face_neck_node = Be16(payload + indices + size_t(face_neck_palette) * 2);
    const uint8_t* head_node = payload + indices + size_t(face_head_palette) * 2;
    if (body_neck_node != face_neck_node) return Fail(error, "GFS head palette neck nodes differ");
    if (Be16(head_node) == face_neck_node) return Fail(error, "GFS head palette head node is the neck");
    const BoneAffine body_neck = ReadRawGfsAffine(payload + matrices + size_t(body_neck_palette) * 64);
    const BoneAffine face_neck = ReadRawGfsAffine(payload + matrices + size_t(face_neck_palette) * 64);
    const BoneAffine face_head = ReadRawGfsAffine(payload + matrices + size_t(face_head_palette) * 64);
    BoneAffine inverse_face_neck{};
    if (!InvertBoneAffine(face_neck, inverse_face_neck, error)) return false;
    const BoneAffine head = MultiplyBoneAffine(face_head, MultiplyBoneAffine(inverse_face_neck, body_neck));
    uint8_t raw[64] = {};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col)
            PutBeFloat(raw + (row * 4 + col) * 4, float(head.r[col * 3 + row]));
    }
    for (int col = 0; col < 3; ++col) PutBeFloat(raw + (12 + col) * 4, float(head.t[col]));
    PutBeFloat(raw + 15 * 4, 1.0f);
    Bytes updated;
    updated.reserve(size + 66);
    updated.insert(updated.end(), payload, payload + indices);
    updated.insert(updated.end(), raw, raw + 64);
    updated.insert(updated.end(), payload + indices, payload + indices + size_t(count) * 2);
    updated.insert(updated.end(), head_node, head_node + 2);
    updated.insert(updated.end(), payload + indices + size_t(count) * 2, payload + size);
    const uint32_t next = count + 1;
    for (int i = 0; i < 4; ++i) updated[4 + size_t(i)] = uint8_t(next >> (24 - 8 * i));
    if (!RewriteGfsChunk(gfs, node->second, updated, out)) return Fail(error, "GFS palette rewrite failed");
    head_palette = uint8_t(count);
    return true;
}

bool BuildRetargetedMesh(const uint8_t* source_payload, size_t source_size, const char* const* source_materials,
                         size_t mesh_count, const std::vector<BoneAffine>& source_palette,
                         const std::vector<BoneAffine>& target_palette, const uint8_t* bone_map,
                         size_t bone_map_size, const uint8_t* material_block, size_t material_block_size, Bytes& out,
                         std::string* error, const uint8_t* source_anchors = nullptr,
                         size_t source_anchors_size = 0, bool feet_to_calf = false,
                         uint32_t mesh_flags = 0x8000001fu, bool align_mune = false,
                         int uniform_source_bone = -1) {
    std::vector<MeshSpan> meshes(mesh_count);
    uint64_t total_vertices = 0, total_triangles = 0;
    for (size_t m = 0; m < mesh_count; ++m) {
        if (!FindMeshInPayload(source_payload, source_size, source_materials[m], meshes[m], error)) return false;
        total_vertices += meshes[m].vertex_count;
        total_triangles += meshes[m].triangle_count;
    }
    if (total_vertices == 0 || total_vertices > 0xFFFF || total_triangles == 0 || total_triangles > 0xFFFFFFFFu)
        return Fail(error, "nude body has invalid size");
    std::vector<size_t> group_anchor(target_palette.size(), 0);
    std::vector<uint8_t> group_anchor_ready(target_palette.size(), 0), group_anchor_matches(target_palette.size(), 0);
    if (source_anchors) {
        for (size_t source = 0; source < bone_map_size; ++source) {
            const size_t target = bone_map[source];
            if (target >= target_palette.size()) continue;
            const size_t own = source < source_anchors_size ? source_anchors[source] : source;
            if (own >= source_palette.size()) continue;
            const bool matches = BoneAffineSign(source_palette[own]) == BoneAffineSign(target_palette[target]);
            if (!group_anchor_ready[target] || (!group_anchor_matches[target] && matches)) {
                group_anchor[target] = own;
                group_anchor_ready[target] = 1;
                group_anchor_matches[target] = matches ? 1 : 0;
            }
        }
    }
    std::vector<BoneAffine> transforms(source_palette.size());
    std::vector<uint8_t> transform_ready(source_palette.size(), 0);
    BoneAffine uniform_transform{};
    const bool use_uniform_transform = uniform_source_bone >= 0;
    if (use_uniform_transform) {
        const size_t source_bone = size_t(uniform_source_bone);
        if (source_bone >= source_palette.size() || source_bone >= bone_map_size)
            return Fail(error, "uniform retarget bone out of range");
        const size_t target_bone = bone_map[source_bone];
        if (target_bone >= target_palette.size()) return Fail(error, "bone map target out of range");
        if (!RetargetBoneTransform(target_palette[target_bone], source_palette[source_bone], uniform_transform, error))
            return false;
    }
    BoneAffine align_reference{};
    bool have_align_reference = false;
    if (align_mune) {
        if (bone_map_size <= kC03LeftMuneBone) return Fail(error, "mune alignment bone map too short");
        const size_t reference_target = bone_map[kC03Spine2Bone];
        if (reference_target >= target_palette.size()) return Fail(error, "mune alignment target out of range");
        size_t reference_anchor =
            source_anchors && kC03Spine2Bone < source_anchors_size ? source_anchors[kC03Spine2Bone] : kC03Spine2Bone;
        if (source_anchors && reference_target < group_anchor_ready.size() && group_anchor_ready[reference_target])
            reference_anchor = group_anchor[reference_target];
        if (reference_anchor >= source_palette.size()) return Fail(error, "mune alignment source out of range");
        if (!RetargetBoneTransform(target_palette[reference_target], source_palette[reference_anchor],
                                   align_reference, error))
            return false;
        have_align_reference = true;
    }
    const uint32_t total_v = uint32_t(total_vertices), total_t = uint32_t(total_triangles);
    out.clear();
    out.reserve(22 + size_t(total_v) * 52 + size_t(total_t) * 6 + material_block_size);
    const auto append_be32 = [&](uint32_t value) {
        out.push_back(uint8_t(value >> 24));
        out.push_back(uint8_t(value >> 16));
        out.push_back(uint8_t(value >> 8));
        out.push_back(uint8_t(value));
    };
    const auto append_be16 = [&](uint16_t value) {
        out.push_back(uint8_t(value >> 8));
        out.push_back(uint8_t(value));
    };
    append_be32(mesh_flags);
    append_be32(0x112);
    append_be32(total_t);
    append_be16(1);
    append_be32(total_v);
    append_be32(0);
    for (size_t m = 0; m < mesh_count; ++m) {
        const MeshSpan& mesh = meshes[m];
        for (uint32_t i = 0; i < mesh.vertex_count; ++i) {
            const uint8_t* vertex = source_payload + mesh.vertices + size_t(i) * 52;
            const double px = BeFloat(vertex), py = BeFloat(vertex + 4), pz = BeFloat(vertex + 8);
            const double nx = BeFloat(vertex + 12), ny = BeFloat(vertex + 16), nz = BeFloat(vertex + 20);
            double ox = 0, oy = 0, oz = 0, wsum = 0;
            double linear[9] = {};
            for (int k = 0; k < 4; ++k) {
                const double weight = BeFloat(vertex + 32 + 4 * k);
                if (weight <= 0.0) continue;
                const unsigned bone = vertex[51 - k];
                if (bone >= transforms.size()) return Fail(error, "mesh bone index out of range");
                if (!use_uniform_transform && !transform_ready[bone]) {
                    const size_t target = bone < bone_map_size ? bone_map[bone] : 0;
                    if (target >= target_palette.size()) return Fail(error, "bone map target out of range");
                    size_t anchor = source_anchors && bone < source_anchors_size ? source_anchors[bone] : bone;
                    if (source_anchors && target < group_anchor_ready.size() && group_anchor_ready[target])
                        anchor = group_anchor[target];
                    if (anchor >= source_palette.size()) return Fail(error, "bone anchor out of range");
                    const BoneAffine* reference =
                        have_align_reference && bone == kC03LeftMuneBone ? &align_reference : nullptr;
                    if (!RetargetBoneTransform(target_palette[target], source_palette[anchor], transforms[bone], error,
                                               reference))
                        return false;
                    transform_ready[bone] = 1;
                }
                const BoneAffine& t = use_uniform_transform ? uniform_transform : transforms[bone];
                ox += weight * (t.r[0] * px + t.r[1] * py + t.r[2] * pz + t.t[0]);
                oy += weight * (t.r[3] * px + t.r[4] * py + t.r[5] * pz + t.t[1]);
                oz += weight * (t.r[6] * px + t.r[7] * py + t.r[8] * pz + t.t[2]);
                for (int i = 0; i < 9; ++i) linear[i] += weight * t.r[i];
                wsum += weight;
            }
            if (wsum <= 1e-8) return Fail(error, "mesh vertex has no skin weight");
            const double inv = 1.0 / wsum;
            ox *= inv;
            oy *= inv;
            oz *= inv;
            for (double& value : linear) value *= inv;
            const double m00 = linear[0], m01 = linear[1], m02 = linear[2];
            const double m10 = linear[3], m11 = linear[4], m12 = linear[5];
            const double m20 = linear[6], m21 = linear[7], m22 = linear[8];
            const double c00 = m11 * m22 - m12 * m21, c01 = -(m10 * m22 - m12 * m20),
                         c02 = m10 * m21 - m11 * m20;
            const double c10 = -(m01 * m22 - m02 * m21), c11 = m00 * m22 - m02 * m20,
                         c12 = -(m00 * m21 - m01 * m20);
            const double c20 = m01 * m12 - m02 * m11, c21 = -(m00 * m12 - m02 * m10),
                         c22 = m00 * m11 - m01 * m10;
            double onx = c00 * nx + c01 * ny + c02 * nz;
            double ony = c10 * nx + c11 * ny + c12 * nz;
            double onz = c20 * nx + c21 * ny + c22 * nz;
            double nlen = std::sqrt(onx * onx + ony * ony + onz * onz);
            if (nlen <= 1e-8) {
                onx = nx; ony = ny; onz = nz;
                nlen = std::sqrt(onx * onx + ony * ony + onz * onz);
            }
            if (nlen > 1e-8) {
                onx /= nlen;
                ony /= nlen;
                onz /= nlen;
            }
            const size_t base = out.size();
            out.resize(base + 52);
            uint8_t* target = out.data() + base;
            PutBeFloat(target, float(ox));
            PutBeFloat(target + 4, float(oy));
            PutBeFloat(target + 8, float(oz));
            PutBeFloat(target + 12, float(onx));
            PutBeFloat(target + 16, float(ony));
            PutBeFloat(target + 20, float(onz));
            std::memcpy(target + 24, vertex + 24, 24);
            for (int k = 0; k < 4; ++k) {
                const uint8_t bone = vertex[48 + k];
                uint8_t mapped = bone < bone_map_size ? bone_map[bone] : 0;
                if (feet_to_calf) {
                    if (bone >= 16 && bone <= 19 && bone_map_size > 4) mapped = bone_map[4];
                    else if (bone >= 47 && bone <= 50 && bone_map_size > 44) mapped = bone_map[44];
                }
                target[48 + k] = mapped;
            }
        }
    }
    uint16_t vertex_base = 0;
    for (size_t m = 0; m < mesh_count; ++m) {
        const MeshSpan& mesh = meshes[m];
        const uint8_t* indices = source_payload + mesh.indices;
        for (uint32_t t = 0; t < mesh.triangle_count * 3; ++t) {
            const uint16_t value = Be16(indices + size_t(t) * 2);
            append_be16(uint16_t(value + vertex_base));
        }
        vertex_base = uint16_t(vertex_base + mesh.vertex_count);
    }
    out.insert(out.end(), material_block, material_block + material_block_size);
    return true;
}

struct NeckPos {
    double v[3];
};

void RecomputeMeshNormals(Bytes& mesh, uint32_t vertex_count, bool weld) {
    if (vertex_count == 0 || mesh.size() < 22 + size_t(vertex_count) * 52) return;
    const uint32_t triangles = Be32(mesh.data() + 8);
    const size_t index_at = 22 + size_t(vertex_count) * 52;
    if (size_t(triangles) > (mesh.size() - index_at) / 6) return;
    std::vector<float> sums(size_t(vertex_count) * 3, 0.0f);
    for (uint32_t t = 0; t < triangles; ++t) {
        const uint8_t* indices = mesh.data() + index_at + size_t(t) * 6;
        const uint16_t a = Be16(indices), b = Be16(indices + 2), c = Be16(indices + 4);
        if (a >= vertex_count || b >= vertex_count || c >= vertex_count) continue;
        const uint8_t* va = mesh.data() + 22 + size_t(a) * 52;
        const uint8_t* vb = mesh.data() + 22 + size_t(b) * 52;
        const uint8_t* vc = mesh.data() + 22 + size_t(c) * 52;
        const float ab[3] = {BeFloat(vb) - BeFloat(va), BeFloat(vb + 4) - BeFloat(va + 4),
                             BeFloat(vb + 8) - BeFloat(va + 8)};
        const float ac[3] = {BeFloat(vc) - BeFloat(va), BeFloat(vc + 4) - BeFloat(va + 4),
                             BeFloat(vc + 8) - BeFloat(va + 8)};
        const float normal[3] = {ab[1] * ac[2] - ab[2] * ac[1], ab[2] * ac[0] - ab[0] * ac[2],
                                 ab[0] * ac[1] - ab[1] * ac[0]};
        for (uint16_t vertex : {a, b, c}) {
            sums[size_t(vertex) * 3] += normal[0];
            sums[size_t(vertex) * 3 + 1] += normal[1];
            sums[size_t(vertex) * 3 + 2] += normal[2];
        }
    }
    if (!weld) {
        for (uint32_t v = 0; v < vertex_count; ++v) {
            const float x = sums[size_t(v) * 3], y = sums[size_t(v) * 3 + 1], z = sums[size_t(v) * 3 + 2];
            const float length = std::sqrt(x * x + y * y + z * z);
            if (length <= 1e-8f) continue;
            uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
            PutBeFloat(vertex + 12, x / length);
            PutBeFloat(vertex + 16, y / length);
            PutBeFloat(vertex + 20, z / length);
        }
        return;
    }
    struct NormalKey {
        int x, y, z;
        bool operator<(const NormalKey& other) const {
            if (x != other.x) return x < other.x;
            if (y != other.y) return y < other.y;
            return z < other.z;
        }
    };
    std::map<NormalKey, size_t> groups;
    std::vector<size_t> group_of(vertex_count, 0);
    std::vector<float> group_sums(size_t(vertex_count) * 3, 0.0f);
    size_t group_count = 0;
    for (uint32_t v = 0; v < vertex_count; ++v) {
        const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const NormalKey key{int(std::lround(double(BeFloat(vertex)) * 1024.0)),
                            int(std::lround(double(BeFloat(vertex + 4)) * 1024.0)),
                            int(std::lround(double(BeFloat(vertex + 8)) * 1024.0))};
        auto inserted = groups.emplace(key, group_count);
        if (inserted.second) ++group_count;
        const size_t group = inserted.first->second;
        group_of[v] = group;
        for (int c = 0; c < 3; ++c) group_sums[group * 3 + size_t(c)] += sums[size_t(v) * 3 + size_t(c)];
    }
    for (uint32_t v = 0; v < vertex_count; ++v) {
        const size_t group = group_of[v];
        const float x = group_sums[group * 3], y = group_sums[group * 3 + 1], z = group_sums[group * 3 + 2];
        const float length = std::sqrt(x * x + y * y + z * z);
        if (length <= 1e-8f) continue;
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        PutBeFloat(vertex + 12, x / length);
        PutBeFloat(vertex + 16, y / length);
        PutBeFloat(vertex + 20, z / length);
    }
}

// Fits Katherine's retargeted upper neck smoothly onto the target body's original head-bone seam ring, closing the
// neck gap without deforming her face or jawline and without sampling the clothed collar below.
bool FitKatherineNeckSeam(Bytes& mesh, uint32_t vertex_count, const uint8_t* target_payload, size_t target_size,
                          const char* target_material, uint32_t target_vertices, uint8_t neck_bone, uint8_t head_bone,
                          std::string* error) {
    if (vertex_count == 0 || mesh.size() < 22 + size_t(vertex_count) * 52 || head_bone == neck_bone) return true;
    MeshSpan target_body;
    if (!FindMeshInPayload(target_payload, target_size, target_material, target_body, error, target_vertices))
        return false;
    const auto bone_weight = [](const uint8_t* vertex, int a, int b) {
        float q = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const float weight = BeFloat(vertex + 32 + 4 * k);
            if (weight <= 0.0f) continue;
            const int bone = vertex[51 - k];
            if ((a >= 0 && bone == a) || (b >= 0 && bone == b)) q += weight;
        }
        return q;
    };
    double min_y = std::numeric_limits<double>::max(), max_y = std::numeric_limits<double>::lowest();
    double min_z = std::numeric_limits<double>::max(), max_z = std::numeric_limits<double>::lowest();
    for (uint32_t v = 0; v < target_body.vertex_count; ++v) {
        const uint8_t* vertex = target_payload + target_body.vertices + size_t(v) * 52;
        const double y = BeFloat(vertex + 4), z = BeFloat(vertex + 8);
        min_y = std::min(min_y, y);
        max_y = std::max(max_y, y);
        min_z = std::min(min_z, z);
        max_z = std::max(max_z, z);
    }
    const int up_ax = (max_z - min_z) >= (max_y - min_y) ? 2 : 1;
    const int v1_ax = 0;
    const int v2_ax = up_ax == 2 ? 1 : 2;
    struct RingSample {
        double angle;
        double h;
        double v1;
        double v2;
    };
    const auto build_ring = [](const std::vector<NeckPos>& raw, double& c1, double& c2) {
        c1 = 0.0;
        c2 = 0.0;
        for (const NeckPos& p : raw) {
            c1 += p.v[1];
            c2 += p.v[2];
        }
        c1 /= double(raw.size());
        c2 /= double(raw.size());
        std::vector<RingSample> sorted;
        sorted.reserve(raw.size());
        for (const NeckPos& p : raw) {
            sorted.push_back({std::atan2(p.v[2] - c2, p.v[1] - c1), p.v[0], p.v[1], p.v[2]});
        }
        std::sort(sorted.begin(), sorted.end(),
                  [](const RingSample& a, const RingSample& b) { return a.angle < b.angle; });
        std::vector<RingSample> ring;
        for (const RingSample& s : sorted) {
            if (!ring.empty() && std::fabs(s.angle - ring.back().angle) < 0.03) {
                if (s.h > ring.back().h) ring.back() = s;
            } else {
                ring.push_back(s);
            }
        }
        return ring;
    };
    const auto sample_ring = [](const std::vector<RingSample>& ring, double theta) {
        constexpr double kTwoPi = 6.28318530717958647692;
        const size_t n = ring.size();
        for (size_t i = 0; i < n; ++i) {
            const double a0 = ring[i].angle;
            const double a1 = ring[(i + 1) % n].angle + (i + 1 == n ? kTwoPi : 0.0);
            const double t = theta + (theta < a0 ? kTwoPi : 0.0);
            if (t >= a0 - 1e-6 && t <= a1 + 1e-6) {
                const double span = a1 - a0;
                const double u = span < 1e-6 ? 0.0 : std::clamp((t - a0) / span, 0.0, 1.0);
                const RingSample& p0 = ring[i];
                const RingSample& p1 = ring[(i + 1) % n];
                return NeckPos{{p0.h * (1.0 - u) + p1.h * u, p0.v1 * (1.0 - u) + p1.v1 * u,
                                p0.v2 * (1.0 - u) + p1.v2 * u}};
            }
        }
        return NeckPos{{ring[0].h, ring[0].v1, ring[0].v2}};
    };
    std::vector<NeckPos> tgt_raw;
    for (uint32_t v = 0; v < target_body.vertex_count; ++v) {
        const uint8_t* vertex = target_payload + target_body.vertices + size_t(v) * 52;
        if (bone_weight(vertex, head_bone, -1) <= 0.5f) continue;
        const double p[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
        tgt_raw.push_back({{p[up_ax], p[v1_ax], p[v2_ax]}});
    }
    if (tgt_raw.size() < 6) return true;
    double tc1 = 0.0, tc2 = 0.0;
    const std::vector<RingSample> tgt_ring = build_ring(tgt_raw, tc1, tc2);
    if (tgt_ring.size() < 6) return true;
    const uint32_t triangles = Be32(mesh.data() + 8);
    const size_t index_at = 22 + size_t(vertex_count) * 52;
    if (size_t(triangles) > (mesh.size() - index_at) / 6) return true;
    std::map<uint32_t, uint32_t> edge_counts;
    for (uint32_t t = 0; t < triangles; ++t) {
        const uint8_t* idx = mesh.data() + index_at + size_t(t) * 6;
        const uint16_t tri[3] = {Be16(idx), Be16(idx + 2), Be16(idx + 4)};
        if (tri[0] >= vertex_count || tri[1] >= vertex_count || tri[2] >= vertex_count) continue;
        for (int e = 0; e < 3; ++e) {
            const uint32_t a = std::min(tri[e], tri[(e + 1) % 3]);
            const uint32_t b = std::max(tri[e], tri[(e + 1) % 3]);
            ++edge_counts[(a << 16) | b];
        }
    }
    std::vector<uint8_t> boundary(vertex_count, 0);
    for (const auto& entry : edge_counts) {
        if (entry.second != 1) continue;
        boundary[entry.first >> 16] = 1;
        boundary[entry.first & 0xFFFFu] = 1;
    }
    std::vector<NeckPos> src_raw;
    for (uint32_t v = 0; v < vertex_count; ++v) {
        if (!boundary[v]) continue;
        const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        if (bone_weight(vertex, head_bone, -1) <= 0.85f) continue;
        const double p[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
        if (std::hypot(p[v1_ax] - tc1, p[v2_ax] - tc2) < 1.8) continue;
        src_raw.push_back({{p[up_ax], p[v1_ax], p[v2_ax]}});
    }
    if (src_raw.size() < 6) return true;
    double sc1 = 0.0, sc2 = 0.0;
    const std::vector<RingSample> src_ring = build_ring(src_raw, sc1, sc2);
    if (src_ring.size() < 6) return true;
    double src_top_min = std::numeric_limits<double>::max();
    for (const RingSample& s : src_ring) src_top_min = std::min(src_top_min, s.h);
    const double h_base = src_top_min - 4.5;
    for (uint32_t v = 0; v < vertex_count; ++v) {
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float q = bone_weight(vertex, neck_bone, head_bone);
        if (q <= 0.10f) continue;
        double p[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
        const double h = p[up_ax], v1 = p[v1_ax], v2 = p[v2_ax];
        if (h <= h_base || std::hypot(v1 - sc1, v2 - sc2) < 1.8) continue;
        const double theta = std::atan2(v2 - sc2, v1 - sc1);
        const NeckPos tgt = sample_ring(tgt_ring, theta);
        const NeckPos src = sample_ring(src_ring, theta);
        const double t =
            double(SmoothStep(float(h_base), float(src.v[0]), float(h))) * std::clamp((double(q) - 0.10) / 0.40, 0.0, 1.0);
        if (t <= 0.0) continue;
        // Tuck the top rim upward and slightly inward inside the opaque head shell so jaw morphs and head tilts never
        // expose a transparent seam without poking through the face or jawline.
        const double tuck = double(SmoothStep(0.85f, 1.0f, float(t)));
        const double radial = 1.0 - 0.12 * tuck;
        const double tv1 = tc1 + (tgt.v[1] - tc1) * radial;
        const double tv2 = tc2 + (tgt.v[2] - tc2) * radial;
        p[up_ax] = h + t * ((tgt.v[0] + 0.15 + 1.35 * tuck) - src.v[0]);
        p[v1_ax] = v1 + t * (tv1 - src.v[1]);
        p[v2_ax] = v2 + t * (tv2 - src.v[2]);
        for (int c = 0; c < 3; ++c) PutBeFloat(vertex + c * 4, float(p[c]));
    }
    RecomputeMeshNormals(mesh, vertex_count, false);
    return true;
}

// Blends the retargeted neck toward the target model's original neck skin weights so the head interface stays covered.
bool WarpRetargetedNeck(Bytes& mesh, uint32_t vertex_count, const uint8_t* target_payload, size_t target_size,
                        const char* target_material, uint32_t target_vertices, uint8_t neck_bone, uint8_t head_bone,
                        const std::vector<BoneAffine>& target_palette, std::string* error, bool update_normals = true,
                        bool fit_envelope = false, bool align_neck = false, bool upper_neck_only = false) {
    if (vertex_count == 0 || mesh.size() < 22 + size_t(vertex_count) * 52) return true;
    MeshSpan target_body;
    if (!FindMeshInPayload(target_payload, target_size, target_material, target_body, error, target_vertices))
        return false;
    const auto bone_weight = [](const uint8_t* vertex, int a, int b) {
        float q = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const float weight = BeFloat(vertex + 32 + 4 * k);
            if (weight <= 0.0f) continue;
            const int bone = vertex[51 - k];
            if ((a >= 0 && bone == a) || (b >= 0 && bone == b)) q += weight;
        }
        return q;
    };
    const auto affine_distance = [](const BoneAffine& a, const BoneAffine& b) {
        double d = 0.0;
        for (int i = 0; i < 9; ++i) d = std::max(d, std::fabs(a.r[i] - b.r[i]));
        for (int i = 0; i < 3; ++i) d = std::max(d, std::fabs(a.t[i] - b.t[i]));
        return d;
    };
    std::vector<uint8_t> used(256, 0);
    for (uint32_t v = 0; v < target_body.vertex_count; ++v) {
        const uint8_t* vertex = target_payload + target_body.vertices + size_t(v) * 52;
        for (int k = 0; k < 4; ++k) {
            if (BeFloat(vertex + 32 + 4 * k) > 0.0f) used[vertex[51 - k]] = 1;
        }
    }
    const auto closest_used = [&](uint8_t reference) {
        int best_bone = -1;
        double best = 3.0;
        if (reference < target_palette.size()) {
            const size_t limit = std::min<size_t>(256, target_palette.size());
            for (size_t j = 0; j < limit; ++j) {
                if (!used[j]) continue;
                const double d = affine_distance(target_palette[j], target_palette[reference]);
                if (d < best) {
                    best = d;
                    best_bone = int(j);
                }
            }
        }
        return best_bone;
    };
    const int target_neck_bone = closest_used(neck_bone);
    const int target_head_bone = closest_used(head_bone);
    if (target_neck_bone < 0 && target_head_bone < 0) return true;
    std::vector<NeckPos> target_neck, source_neck;
    double body_min[3] = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max(),
                          std::numeric_limits<double>::max()};
    double body_max[3] = {std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest(),
                          std::numeric_limits<double>::lowest()};
    double body_sum[3] = {0.0, 0.0, 0.0};
    for (uint32_t v = 0; v < target_body.vertex_count; ++v) {
        const uint8_t* vertex = target_payload + target_body.vertices + size_t(v) * 52;
        const double p[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
        for (int c = 0; c < 3; ++c) {
            body_min[c] = std::min(body_min[c], p[c]);
            body_max[c] = std::max(body_max[c], p[c]);
            body_sum[c] += p[c];
        }
        if (bone_weight(vertex, target_neck_bone, target_head_bone) > 0.15f)
            target_neck.push_back({{p[0], p[1], p[2]}});
    }
    if (target_neck.size() < 8) return true;
    for (uint32_t v = 0; v < vertex_count; ++v) {
        const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        if (bone_weight(vertex, neck_bone, head_bone) > 0.15f) {
            source_neck.push_back({{double(BeFloat(vertex)), double(BeFloat(vertex + 4)),
                                    double(BeFloat(vertex + 8))}});
        }
    }
    if (source_neck.size() < 8) return true;
    double neck_mean[3] = {0.0, 0.0, 0.0};
    for (const NeckPos& p : target_neck) {
        for (int c = 0; c < 3; ++c) neck_mean[c] += p.v[c];
    }
    double up[3];
    double up_len = 0.0;
    for (int c = 0; c < 3; ++c) {
        const double body_mean = body_sum[c] / double(target_body.vertex_count);
        up[c] = neck_mean[c] / double(target_neck.size()) - body_mean;
        up_len += up[c] * up[c];
    }
    up_len = std::sqrt(up_len);
    if (up_len > 1e-4) {
        for (int c = 0; c < 3; ++c) up[c] /= up_len;
    } else {
        const int fallback = (body_max[0] - body_min[0] >= body_max[1] - body_min[1] &&
                              body_max[0] - body_min[0] >= body_max[2] - body_min[2])
                                 ? 0
                                 : (body_max[1] - body_min[1] >= body_max[2] - body_min[2] ? 1 : 2);
        up[0] = up[1] = up[2] = 0.0;
        up[fallback] = 1.0;
    }
    double v1[3], v2[3];
    if (fit_envelope) {
        up[0] = 0.0;
        up[1] = 0.0;
        up[2] = 1.0;
        v1[0] = 1.0;
        v1[1] = 0.0;
        v1[2] = 0.0;
        v2[0] = 0.0;
        v2[1] = 1.0;
        v2[2] = 0.0;
    } else {
        double ref[3] = {0.0, 0.0, 0.0};
        ref[std::fabs(up[0]) < 0.8 ? 0 : 1] = 1.0;
        v1[0] = up[1] * ref[2] - up[2] * ref[1];
        v1[1] = up[2] * ref[0] - up[0] * ref[2];
        v1[2] = up[0] * ref[1] - up[1] * ref[0];
        const double v1_len = std::sqrt(v1[0] * v1[0] + v1[1] * v1[1] + v1[2] * v1[2]);
        for (int c = 0; c < 3; ++c) v1[c] /= v1_len;
        v2[0] = up[1] * v1[2] - up[2] * v1[1];
        v2[1] = up[2] * v1[0] - up[0] * v1[2];
        v2[2] = up[0] * v1[1] - up[1] * v1[0];
    }
    const auto to_local = [&](std::vector<NeckPos>& pts) {
        for (NeckPos& p : pts) {
            const double x = p.v[0], y = p.v[1], z = p.v[2];
            p.v[0] = x * up[0] + y * up[1] + z * up[2];
            p.v[1] = x * v1[0] + y * v1[1] + z * v1[2];
            p.v[2] = x * v2[0] + y * v2[1] + z * v2[2];
        }
    };
    to_local(target_neck);
    to_local(source_neck);
    const int axis1 = 1, axis2 = 2;
    double src_low = std::numeric_limits<double>::max(), src_top = std::numeric_limits<double>::lowest();
    for (const NeckPos& p : source_neck) {
        const double h = p.v[0];
        src_low = std::min(src_low, h);
        src_top = std::max(src_top, h);
    }
    double tgt_low = std::numeric_limits<double>::max(), tgt_top = std::numeric_limits<double>::lowest();
    for (const NeckPos& p : target_neck) {
        const double h = p.v[0];
        tgt_low = std::min(tgt_low, h);
        tgt_top = std::max(tgt_top, h);
    }
    const double src_span = src_top - src_low, tgt_span = tgt_top - tgt_low;
    if (src_span < 0.5 || tgt_span < 0.5) return true;
    // Uniform collars can hide the lower back of the original neck; keep only its complete upper cylinder.
    double tgt_query_low = tgt_low;
    if (upper_neck_only) {
        const double upper_cut = tgt_top - 5.8;
        std::vector<NeckPos> upper_target;
        for (const NeckPos& p : target_neck) {
            if (p.v[0] >= upper_cut) upper_target.push_back(p);
        }
        if (upper_target.size() >= 8) {
            target_neck = std::move(upper_target);
            tgt_query_low = tgt_top - 5.5;
        }
    }
    const double h0 = src_low + (upper_neck_only ? 0.45 : 0.35) * src_span;
    if (src_top <= h0 + 0.25) return true;
    if (align_neck) {
        double src_min[2] = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
        double src_max[2] = {std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
        bool any_source = false;
        for (const NeckPos& p : source_neck) {
            if (p.v[0] < h0) continue;
            any_source = true;
            for (int c = 0; c < 2; ++c) {
                src_min[c] = std::min(src_min[c], p.v[c + 1]);
                src_max[c] = std::max(src_max[c], p.v[c + 1]);
            }
        }
        double tgt_min[2] = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
        double tgt_max[2] = {std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
        for (const NeckPos& p : target_neck) {
            for (int c = 0; c < 2; ++c) {
                tgt_min[c] = std::min(tgt_min[c], p.v[c + 1]);
                tgt_max[c] = std::max(tgt_max[c], p.v[c + 1]);
            }
        }
        if (!any_source) return true;
        const double shift[2] = {(tgt_min[0] + tgt_max[0]) * 0.5 - (src_min[0] + src_max[0]) * 0.5,
                                 (tgt_min[1] + tgt_max[1]) * 0.5 - (src_min[1] + src_max[1]) * 0.5};
        const double stretch = std::clamp((tgt_top - h0) / (src_top - h0), 0.6, 1.8);
        for (uint32_t v = 0; v < vertex_count; ++v) {
            uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
            const float q = bone_weight(vertex, neck_bone, head_bone);
            if (q <= 0.1f) continue;
            const double world[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
            const double p[3] = {world[0] * up[0] + world[1] * up[1] + world[2] * up[2],
                                 world[0] * v1[0] + world[1] * v1[1] + world[2] * v1[2],
                                 world[0] * v2[0] + world[1] * v2[1] + world[2] * v2[2]};
            const double h = p[0];
            if (h <= h0) continue;
            const double mapped[3] = {std::min(tgt_top, h0 + (h - h0) * stretch), p[1] + shift[0], p[2] + shift[1]};
            const double w = SmoothStep(h0, h0 + 0.2 * src_span, h) *
                             std::clamp((double(q) - 0.1) / 0.5, 0.0, 1.0);
            if (w <= 0.0) continue;
            for (int c = 0; c < 3; ++c) {
                const double moved = up[c] * mapped[0] + v1[c] * mapped[1] + v2[c] * mapped[2];
                PutBeFloat(vertex + c * 4, float(world[c] * (1.0 - w) + moved * w));
            }
        }
        if (update_normals) RecomputeMeshNormals(mesh, vertex_count, false);
        return true;
    }
    if (fit_envelope) {
        double src_min[2] = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
        double src_max[2] = {std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
        for (const NeckPos& p : source_neck) {
            if (p.v[0] < h0) continue;
            for (int c = 0; c < 2; ++c) {
                src_min[c] = std::min(src_min[c], p.v[c + 1]);
                src_max[c] = std::max(src_max[c], p.v[c + 1]);
            }
        }
        double tgt_min[2] = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
        double tgt_max[2] = {std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
        for (const NeckPos& p : target_neck) {
            for (int c = 0; c < 2; ++c) {
                tgt_min[c] = std::min(tgt_min[c], p.v[c + 1]);
                tgt_max[c] = std::max(tgt_max[c], p.v[c + 1]);
            }
        }
        const double src_center[2] = {(src_min[0] + src_max[0]) * 0.5, (src_min[1] + src_max[1]) * 0.5};
        const double tgt_center[2] = {(tgt_min[0] + tgt_max[0]) * 0.5, (tgt_min[1] + tgt_max[1]) * 0.5};
        const double src_radius[2] = {std::max(1e-4, (src_max[0] - src_min[0]) * 0.5),
                                      std::max(1e-4, (src_max[1] - src_min[1]) * 0.5)};
        const double tgt_radius[2] = {std::max(1e-4, (tgt_max[0] - tgt_min[0]) * 0.5),
                                      std::max(1e-4, (tgt_max[1] - tgt_min[1]) * 0.5)};
        for (uint32_t v = 0; v < vertex_count; ++v) {
            uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
            const float q = bone_weight(vertex, neck_bone, head_bone);
            if (q <= 0.1f) continue;
            const double world[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
            const double p[3] = {world[0] * up[0] + world[1] * up[1] + world[2] * up[2],
                                 world[0] * v1[0] + world[1] * v1[1] + world[2] * v1[2],
                                 world[0] * v2[0] + world[1] * v2[1] + world[2] * v2[2]};
            const double h = p[0];
            if (h <= h0) continue;
            const double u = std::clamp((h - h0) / (src_top - h0), 0.0, 1.0);
            const double w = SmoothStep(0.0, 0.28, u);
            if (w <= 0.0) continue;
            const double mapped[3] = {
                tgt_low + u * tgt_span,
                tgt_center[0] + (p[1] - src_center[0]) * (tgt_radius[0] / src_radius[0]),
                tgt_center[1] + (p[2] - src_center[1]) * (tgt_radius[1] / src_radius[1])};
            for (int c = 0; c < 3; ++c) {
                const double moved = up[c] * mapped[0] + v1[c] * mapped[1] + v2[c] * mapped[2];
                PutBeFloat(vertex + c * 4, float(world[c] * (1.0 - w) + moved * w));
            }
        }
        if (update_normals) RecomputeMeshNormals(mesh, vertex_count, false);
        return true;
    }
    const double stretch = std::clamp((tgt_top - h0) / (src_top - h0), 0.6, 1.8);
    const auto slice_bounds = [&](const std::vector<NeckPos>& pts, double h, double out_min[2], double out_max[2]) {
        double tol = std::max(0.6, 0.12 * src_span);
        size_t count = 0;
        for (int attempt = 0; attempt < 6; ++attempt) {
            out_min[0] = out_min[1] = std::numeric_limits<double>::max();
            out_max[0] = out_max[1] = std::numeric_limits<double>::lowest();
            count = 0;
            for (const NeckPos& p : pts) {
                if (std::fabs(p.v[0] - h) > tol) continue;
                ++count;
                const double d1 = p.v[axis1], d2 = p.v[axis2];
                out_min[0] = std::min(out_min[0], d1);
                out_max[0] = std::max(out_max[0], d1);
                out_min[1] = std::min(out_min[1], d2);
                out_max[1] = std::max(out_max[1], d2);
            }
            if (count >= 4 || tol > 4.0 * src_span) break;
            tol *= 1.6;
        }
        return count >= 2 && out_max[0] - out_min[0] > 1e-4 && out_max[1] - out_min[1] > 1e-4;
    };
    for (uint32_t v = 0; v < vertex_count; ++v) {
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float q = bone_weight(vertex, neck_bone, head_bone);
        if (q <= 0.1f) continue;
        double world[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
        double p[3] = {world[0] * up[0] + world[1] * up[1] + world[2] * up[2],
                       world[0] * v1[0] + world[1] * v1[1] + world[2] * v1[2],
                       world[0] * v2[0] + world[1] * v2[1] + world[2] * v2[2]};
        const double h = p[0];
        if (h <= h0) continue;
        const double ht = std::min(tgt_top, h0 + (h - h0) * stretch);
        const double ht_query = upper_neck_only ? std::max(tgt_query_low, ht) : ht;
        double smin[2], smax[2], tmin[2], tmax[2];
        if (!slice_bounds(source_neck, h, smin, smax) || !slice_bounds(target_neck, ht_query, tmin, tmax)) continue;
        const double wh = SmoothStep(h0, h0 + (upper_neck_only ? 0.25 : 0.2) * src_span, h);
        const double wq = std::clamp((double(q) - 0.1) / 0.5, 0.0, 1.0);
        const double w = wh * wq;
        if (w <= 0.0) continue;
        double mapped[3] = {ht, 0.0, 0.0};
        mapped[1] = (p[1] - smin[0]) / (smax[0] - smin[0]) * (tmax[0] - tmin[0]) + tmin[0];
        mapped[2] = (p[2] - smin[1]) / (smax[1] - smin[1]) * (tmax[1] - tmin[1]) + tmin[1];
        for (int c = 0; c < 3; ++c) {
            const double moved = up[c] * mapped[0] + v1[c] * mapped[1] + v2[c] * mapped[2];
            PutBeFloat(vertex + c * 4, float(world[c] * (1.0 - w) + moved * w));
        }
    }
    // Match the open head-bound top rim to the target's jaw/nape contour and tuck it slightly into the head.
    if (upper_neck_only && target_head_bone >= 0) {
        const uint32_t mesh_triangles = Be32(mesh.data() + 8);
        const size_t mesh_indices_at = 22 + size_t(vertex_count) * 52;
        if (size_t(mesh_triangles) <= (mesh.size() - mesh_indices_at) / 6) {
            const auto open_head_rim = [&](const uint8_t* verts, uint32_t vcount, const uint8_t* idx, uint32_t tcount,
                                           int hbone) {
                std::map<uint32_t, uint32_t> edge_count;
                for (uint32_t t = 0; t < tcount; ++t) {
                    const uint16_t tri[3] = {Be16(idx + size_t(t) * 6), Be16(idx + size_t(t) * 6 + 2),
                                             Be16(idx + size_t(t) * 6 + 4)};
                    if (tri[0] >= vcount || tri[1] >= vcount || tri[2] >= vcount) continue;
                    for (int e = 0; e < 3; ++e) {
                        const uint16_t a = std::min(tri[e], tri[(e + 1) % 3]);
                        const uint16_t b = std::max(tri[e], tri[(e + 1) % 3]);
                        ++edge_count[(uint32_t(a) << 16) | b];
                    }
                }
                std::vector<uint8_t> mark(vcount, 0);
                for (const auto& entry : edge_count) {
                    if (entry.second != 1) continue;
                    const uint32_t a = entry.first >> 16;
                    const uint32_t b = entry.first & 0xFFFFu;
                    if (bone_weight(verts + size_t(a) * 52, hbone, -1) > 0.95f) mark[a] = 1;
                    if (bone_weight(verts + size_t(b) * 52, hbone, -1) > 0.95f) mark[b] = 1;
                }
                std::vector<uint32_t> rim;
                for (uint32_t i = 0; i < vcount; ++i) {
                    if (mark[i]) rim.push_back(i);
                }
                return rim;
            };
            const std::vector<uint32_t> tgt_rim =
                open_head_rim(target_payload + target_body.vertices, target_body.vertex_count,
                              target_payload + target_body.indices, target_body.triangle_count, target_head_bone);
            const std::vector<uint32_t> src_rim =
                open_head_rim(mesh.data() + 22, vertex_count, mesh.data() + mesh_indices_at, mesh_triangles, head_bone);
            if (tgt_rim.size() >= 6 && !src_rim.empty()) {
                struct RimEntry {
                    double angle;
                    double loc[3];
                };
                std::vector<RimEntry> ring;
                ring.reserve(tgt_rim.size());
                double c1 = 0.0, c2 = 0.0;
                for (uint32_t i : tgt_rim) {
                    const uint8_t* tv = target_payload + target_body.vertices + size_t(i) * 52;
                    const double wx = BeFloat(tv), wy = BeFloat(tv + 4), wz = BeFloat(tv + 8);
                    const double loc[3] = {wx * up[0] + wy * up[1] + wz * up[2],
                                           wx * v1[0] + wy * v1[1] + wz * v1[2],
                                           wx * v2[0] + wy * v2[1] + wz * v2[2]};
                    c1 += loc[1];
                    c2 += loc[2];
                    ring.push_back({0.0, {loc[0], loc[1], loc[2]}});
                }
                c1 /= double(ring.size());
                c2 /= double(ring.size());
                for (RimEntry& e : ring) e.angle = std::atan2(e.loc[2] - c2, e.loc[1] - c1);
                std::sort(ring.begin(), ring.end(),
                          [](const RimEntry& a, const RimEntry& b) { return a.angle < b.angle; });
                constexpr double kTwoPi = 6.28318530717958647692;
                for (uint32_t i : src_rim) {
                    uint8_t* sv = mesh.data() + 22 + size_t(i) * 52;
                    const double wx = BeFloat(sv), wy = BeFloat(sv + 4), wz = BeFloat(sv + 8);
                    const double loc[3] = {wx * up[0] + wy * up[1] + wz * up[2],
                                           wx * v1[0] + wy * v1[1] + wz * v1[2],
                                           wx * v2[0] + wy * v2[1] + wz * v2[2]};
                    double ang = std::atan2(loc[2] - c2, loc[1] - c1);
                    if (ang < ring.front().angle) ang += kTwoPi;
                    double target_loc[3] = {ring.front().loc[0], ring.front().loc[1], ring.front().loc[2]};
                    const size_t n = ring.size();
                    for (size_t k = 0; k < n; ++k) {
                        const double a0 = ring[k].angle;
                        const double a1 = k + 1 < n ? ring[k + 1].angle : ring[0].angle + kTwoPi;
                        if (ang >= a0 && ang <= a1) {
                            const double span = a1 - a0;
                            const double t = span < 1e-6 ? 0.0 : (ang - a0) / span;
                            const RimEntry& next = ring[(k + 1) % n];
                            for (int c = 0; c < 3; ++c) target_loc[c] = ring[k].loc[c] * (1.0 - t) + next.loc[c] * t;
                            break;
                        }
                    }
                    const double nh = std::max(loc[0], target_loc[0] + 0.65);
                    const double na1 = c1 + (target_loc[1] - c1) * 0.96;
                    const double na2 = c2 + (target_loc[2] - c2) * 0.96;
                    for (int c = 0; c < 3; ++c) {
                        PutBeFloat(sv + c * 4, float(up[c] * nh + v1[c] * na1 + v2[c] * na2));
                    }
                }
            }
        }
    }
    if (update_normals) RecomputeMeshNormals(mesh, vertex_count, false);
    return true;
}

// Copies the target model's original neck skin weights onto the retargeted vertices that coincide with it, so the
// skin follows the target's head and neck rig when the source rig weights differ.
bool TransferTargetNeckWeights(Bytes& mesh, uint32_t vertex_count, const uint8_t* target_payload, size_t target_size,
                               const char* target_material, uint32_t target_vertices, uint8_t neck_bone,
                               uint8_t head_bone, std::string* error) {
    if (vertex_count == 0 || mesh.size() < 22 + size_t(vertex_count) * 52) return true;
    MeshSpan target_body;
    if (!FindMeshInPayload(target_payload, target_size, target_material, target_body, error, target_vertices))
        return false;
    const auto bone_weight = [](const uint8_t* vertex, int a, int b) {
        float q = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const float weight = BeFloat(vertex + 32 + 4 * k);
            if (weight <= 0.0f) continue;
            const int bone = vertex[51 - k];
            if ((a >= 0 && bone == a) || (b >= 0 && bone == b)) q += weight;
        }
        return q;
    };
    std::vector<uint8_t> used(256, 0);
    for (uint32_t v = 0; v < vertex_count; ++v) {
        const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        for (int k = 0; k < 4; ++k) {
            if (BeFloat(vertex + 32 + 4 * k) > 0.0f) used[vertex[51 - k]] = 1;
        }
    }
    struct Candidate {
        const uint8_t* vertex;
        double p[3];
    };
    const auto collect_targets = [&](bool compatible_only) {
        std::vector<Candidate> targets;
        for (uint32_t v = 0; v < target_body.vertex_count; ++v) {
            const uint8_t* vertex = target_payload + target_body.vertices + size_t(v) * 52;
            if (bone_weight(vertex, neck_bone, head_bone) <= 0.15f) continue;
            if (compatible_only) {
                bool compatible = true;
                for (int k = 0; k < 4; ++k) {
                    if (BeFloat(vertex + 32 + 4 * k) > 0.0f && !used[vertex[51 - k]]) compatible = false;
                }
                if (!compatible) continue;
            }
            targets.push_back({vertex, {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)}});
        }
        return targets;
    };
    std::vector<uint32_t> neck_vertices;
    for (uint32_t v = 0; v < vertex_count; ++v) {
        if (bone_weight(mesh.data() + 22 + size_t(v) * 52, neck_bone, head_bone) > 0.15f)
            neck_vertices.push_back(v);
    }
    if (neck_vertices.empty()) return true;
    std::vector<std::pair<uint32_t, const uint8_t*>> matches;
    const auto match_nearest = [&](const std::vector<Candidate>& targets, double limit) {
        matches.clear();
        for (uint32_t v : neck_vertices) {
            const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
            const double p[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
            const uint8_t* best = nullptr;
            double best_distance = limit;
            for (const Candidate& candidate : targets) {
                const double dx = p[0] - candidate.p[0], dy = p[1] - candidate.p[1], dz = p[2] - candidate.p[2];
                const double distance = dx * dx + dy * dy + dz * dz;
                if (distance <= best_distance) {
                    best_distance = distance;
                    best = candidate.vertex;
                }
            }
            if (best) matches.emplace_back(v, best);
        }
    };
    match_nearest(collect_targets(true), 0.1 * 0.1);
    if (matches.size() * 2 < neck_vertices.size()) match_nearest(collect_targets(false), 1e30);
    for (const auto& match : matches) {
        uint8_t* vertex = mesh.data() + 22 + size_t(match.first) * 52;
        std::memcpy(vertex + 32, match.second + 32, 20);
    }
    return true;
}

constexpr uint8_t kC03UpperArmBonesLeft[] = {11, 14};
constexpr uint8_t kC03UpperArmBonesRight[] = {45, 46};
constexpr uint8_t kC03ForearmBonesLeft[] = {21, 22};
constexpr uint8_t kC03ForearmBonesRight[] = {52, 53};

bool ArmPoint(const std::vector<BoneAffine>& palette, size_t slot, float out[3]) {
    if (slot >= palette.size()) return false;
    out[0] = float(palette[slot].t[0]);
    out[1] = float(palette[slot].t[1]);
    out[2] = float(palette[slot].t[2]);
    return true;
}

void ScaleRetargetedLimb(Bytes& mesh, const uint8_t* bone_map, size_t bone_map_size,
                         const std::vector<BoneAffine>& target_palette, float factor,
                         std::initializer_list<uint8_t> left_sources, std::initializer_list<uint8_t> right_sources,
                         uint8_t left_start, uint8_t left_end, uint8_t right_start, uint8_t right_end) {
    if (!(factor > 0.0f) || std::fabs(factor - 1.0f) < 1e-4f || mesh.size() < 22) return;
    size_t needed = std::max({size_t(left_start), size_t(left_end), size_t(right_start), size_t(right_end)});
    for (uint8_t source : left_sources) needed = std::max(needed, size_t(source));
    for (uint8_t source : right_sources) needed = std::max(needed, size_t(source));
    if (bone_map_size <= needed) return;
    const uint32_t vertices = Be32(mesh.data() + 14);
    if (vertices == 0 || mesh.size() < 22 + size_t(vertices) * 52) return;
    bool left_slot[256] = {}, right_slot[256] = {};
    for (uint8_t source : left_sources) left_slot[bone_map[source]] = true;
    for (uint8_t source : right_sources) right_slot[bone_map[source]] = true;
    float left[2][3], right[2][3];
    if (!ArmPoint(target_palette, bone_map[left_start], left[0]) ||
        !ArmPoint(target_palette, bone_map[left_end], left[1]) ||
        !ArmPoint(target_palette, bone_map[right_start], right[0]) ||
        !ArmPoint(target_palette, bone_map[right_end], right[1]))
        return;
    for (uint32_t v = 0; v < vertices; ++v) {
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        double wl = 0.0, wr = 0.0;
        for (int k = 0; k < 4; ++k) {
            const double weight = BeFloat(vertex + 32 + 4 * k);
            if (weight <= 0.0) continue;
            const uint8_t bone = vertex[51 - k];
            if (left_slot[bone]) wl += weight;
            else if (right_slot[bone]) wr += weight;
        }
        const double weight = std::max(wl, wr);
        if (weight <= 0.1) continue;
        const double blend = std::clamp((weight - 0.1) / 0.5, 0.0, 1.0);
        const float p[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
        const float (*points)[3] = wl >= wr ? left : right;
        const double dx = double(points[1][0]) - points[0][0];
        const double dy = double(points[1][1]) - points[0][1];
        const double dz = double(points[1][2]) - points[0][2];
        const double len2 = dx * dx + dy * dy + dz * dz;
        double t = len2 > 1e-9 ? ((p[0] - points[0][0]) * dx + (p[1] - points[0][1]) * dy +
                                  (p[2] - points[0][2]) * dz) / len2
                               : 0.0;
        t = std::clamp(t, 0.0, 1.0);
        const double q[3] = {points[0][0] + dx * t, points[0][1] + dy * t, points[0][2] + dz * t};
        const float taper = 1.0f - SmoothStep(0.25f, 0.90f, float(t));
        const double scale = 1.0 + (double(factor) - 1.0) * blend * taper;
        for (int c = 0; c < 3; ++c) PutBeFloat(vertex + c * 4, float(q[c] + (p[c] - q[c]) * scale));
    }
    RecomputeMeshNormals(mesh, vertices, true);
}

// Restores arm thickness lost when the source arm length and taper differ from the target skeleton.
void ScaleRetargetedArms(Bytes& mesh, const uint8_t* bone_map, size_t bone_map_size,
                         const std::vector<BoneAffine>& target_palette, float factor, float forearm_factor = 1.0f) {
    ScaleRetargetedLimb(mesh, bone_map, bone_map_size, target_palette, factor,
                        {kC03UpperArmBonesLeft[0], kC03UpperArmBonesLeft[1]},
                        {kC03UpperArmBonesRight[0], kC03UpperArmBonesRight[1]}, 14, 21, 46, 52);
    ScaleRetargetedLimb(mesh, bone_map, bone_map_size, target_palette, forearm_factor,
                        {kC03ForearmBonesLeft[0], kC03ForearmBonesLeft[1]},
                        {kC03ForearmBonesRight[0], kC03ForearmBonesRight[1]}, 21, 23, 52, 54);
}

bool BuildScaledRinBody(const Bytes& target, const Bytes& source_c03, const uint8_t* bone_map,
                        size_t bone_map_size, Bytes& new_mesh, std::string* error) {
    std::map<uint32_t, GfsChunk> target_chunks, source_chunks;
    if (!ReadGfsChunks(target, target_chunks, error) || !ReadGfsChunks(source_c03, source_chunks, error))
        return false;
    const auto target_node = target_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (target_node == target_chunks.end() || target_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Rin model has no node chunk");
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    const uint8_t* source_payload = source_c03.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_skin;
    if (!FindMeshInPayload(target_payload, target_size, "rin_skin", target_skin, error)) return false;
    const char* target_names[] = {"rin_skin", "rin_body", "rin_enamel"};
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    float target_min[3], target_max[3], source_min[3], source_max[3];
    if (!AccumulateMeshBounds(target_payload, target_size, target_names, 3, target_min, target_max, error) ||
        !AccumulateMeshBounds(source_payload, source_size, source_names, 4, source_min, source_max, error))
        return false;
    VertexTransform transform;
    transform.reduce_chest = true;
    for (int c = 0; c < 3; ++c) {
        if (source_max[c] <= source_min[c]) return Fail(error, "nude body has no size");
        const float scale = (target_max[c] - target_min[c]) / (source_max[c] - source_min[c]);
        transform.m[c * 4] = scale;
        transform.t[c] = target_min[c] - source_min[c] * scale;
    }
    return BuildCombinedMesh(source_payload, source_size, source_names, 4, transform, bone_map, bone_map_size,
                             target_payload + target_skin.material, target_skin.end - target_skin.material, new_mesh,
                             error);
}

bool PaintedCatherineSkin(const Bytes& source_c03, Bytes& out_dds, std::string* error) {
    size_t offset = 0, size = 0;
    if (!FindTextureData(source_c03, "catharin_skinHD_t01FB.dds", offset, size, error)) return false;
    Bytes painted(source_c03.begin() + std::ptrdiff_t(offset),
                  source_c03.begin() + std::ptrdiff_t(offset + size));
    static constexpr float kNoGain[3] = {1.0f, 1.0f, 1.0f};
    if (!PaintSkinDds(painted.data(), painted.size(), 0.09801f, 0.59317f, 24.0f, kNoGain, error)) return false;
    return MakeFullMipDxt1Dds(painted, out_dds, error);
}

bool PaintedRinSkin(const Bytes& source_c03, Bytes& out_dds, std::string* error) {
    size_t offset = 0, size = 0;
    if (!FindTextureData(source_c03, "catharin_skinHD_t01FB.dds", offset, size, error)) return false;
    Bytes painted(source_c03.begin() + std::ptrdiff_t(offset),
                  source_c03.begin() + std::ptrdiff_t(offset + size));
    static constexpr float kRinGain[3] = {1.030f, 1.000f, 1.030f};
    if (!PaintSkinDds(painted.data(), painted.size(), 0.09801f, 0.59317f, 24.0f, kRinGain, error)) return false;
    return MakeFullMipDxt1Dds(painted, out_dds, error);
}

bool PaintedKatherineStorySkin(const Bytes& source_c03, Bytes& out_dds, std::string* error) {
    size_t offset = 0, size = 0;
    if (!FindTextureData(source_c03, "catharin_skinHD_t01FB.dds", offset, size, error)) return false;
    Bytes painted(source_c03.begin() + std::ptrdiff_t(offset),
                  source_c03.begin() + std::ptrdiff_t(offset + size));
    static constexpr float kKatherineGain[3] = {0.841f, 0.821f, 0.777f};
    if (!PaintSkinDds(painted.data(), painted.size(), 0.09801f, 0.59317f, 24.0f, kKatherineGain, error))
        return false;
    return MakeFullMipDxt1Dds(painted, out_dds, error);
}

bool PaintedTrishaSkin(const Bytes& source_c03, Bytes& out_dds, std::string* error) {
    size_t offset = 0, size = 0;
    if (!FindTextureData(source_c03, "catharin_skinHD_t01FB.dds", offset, size, error)) return false;
    Bytes painted(source_c03.begin() + std::ptrdiff_t(offset),
                  source_c03.begin() + std::ptrdiff_t(offset + size));
    static constexpr float kNoGain[3] = {1.0f, 1.0f, 1.0f};
    if (!PaintSkinDds(painted.data(), painted.size(), 0.09801f, 0.59317f, 24.0f, kNoGain, error)) return false;
    return MakeFullMipDxt1Dds(painted, out_dds, error);
}

bool PaintedEricaSkin(const Bytes& source_c03, Bytes& out_dds, std::string* error) {
    size_t offset = 0, size = 0;
    if (!FindTextureData(source_c03, "catharin_skinHD_t01FB.dds", offset, size, error)) return false;
    Bytes painted(source_c03.begin() + std::ptrdiff_t(offset),
                  source_c03.begin() + std::ptrdiff_t(offset + size));
    static constexpr float kEricaGain[3] = {0.92f, 0.86f, 0.78f};
    if (!PaintSkinDds(painted.data(), painted.size(), 0.09801f, 0.59317f, 24.0f, kEricaGain, error)) return false;
    return MakeFullMipDxt1Dds(painted, out_dds, error);
}

bool PaintedVincentSkin(const Bytes& source_c02, const float gain[3], Bytes& out_dds, std::string* error) {
    size_t offset = 0, size = 0;
    if (!FindTextureData(source_c02, "vincent_p_body001FB.dds", offset, size, error)) return false;
    out_dds.assign(source_c02.begin() + std::ptrdiff_t(offset),
                   source_c02.begin() + std::ptrdiff_t(offset + size));
    return TintDxt1Dds(out_dds.data(), out_dds.size(), gain, error);
}

constexpr float kMuttonToneScale[3] = {0.765f, 0.675f, 0.595f};
constexpr float kMuttonToneGamma[3] = {0.800f, 0.820f, 0.860f};

bool PaintedMuttonSkin(const Bytes& source_c02, Bytes& out_dds, std::string* error) {
    size_t offset = 0, size = 0;
    if (!FindTextureData(source_c02, "vincent_p_body001FB.dds", offset, size, error)) return false;
    out_dds.assign(source_c02.begin() + std::ptrdiff_t(offset),
                   source_c02.begin() + std::ptrdiff_t(offset + size));
    return GradeDxt1Dds(out_dds.data(), out_dds.size(), kMuttonToneScale, kMuttonToneGamma, error);
}

bool PaintedKatherineSkin(const Bytes& source_c04, Bytes& out_dds, std::string* error) {
    size_t offset = 0, size = 0;
    if (!FindTextureData(source_c04, "c04_40_body.dds", offset, size, error)) return false;
    Bytes clean(source_c04.begin() + std::ptrdiff_t(offset),
                source_c04.begin() + std::ptrdiff_t(offset + size));
    if (!CleanSourceSkinDds(clean, error)) return false;
    Bytes full;
    if (!MakeFullMipDxt1Dds(clean, full, error)) return false;
    static constexpr float kNoGain[3] = {1.0f, 1.0f, 1.0f};
    if (!PaintSkinDds(full.data(), full.size(), 0.0863f, 0.6045f, 24.0f, kNoGain, error)) return false;
    out_dds = std::move(full);
    return true;
}

// Fits the scaled c03 neck into Trisha's original hada neck envelope so her wider arm-span X scale and forward offset
// do not push upper-neck corners out past her jawline.
void FitTrishaNeck(Bytes& mesh, uint32_t body_vertex_count, const uint8_t* target_payload, size_t target_size,
                   const MeshSpan& target_skin, float scale_x) {
    if (body_vertex_count == 0 || body_vertex_count > 0xFFFF || scale_x <= 0.1f || target_size < target_skin.end ||
        mesh.size() < 22 + size_t(body_vertex_count) * 52)
        return;
    const uint8_t* target_vertices = target_payload + target_skin.vertices;
    uint32_t bone_counts[256] = {};
    for (uint32_t i = 0; i < target_skin.vertex_count; ++i) {
        const uint8_t* vertex = target_vertices + size_t(i) * 52;
        if (BeFloat(vertex + 8) <= 154.0f || std::fabs(BeFloat(vertex)) >= 12.0f) continue;
        for (int k = 0; k < 4; ++k) {
            if (BeFloat(vertex + 32 + 4 * k) > 0.001f) ++bone_counts[vertex[51 - k]];
        }
    }
    const auto has_rare_bone = [&](const uint8_t* vertex) {
        for (int k = 0; k < 4; ++k) {
            if (BeFloat(vertex + 32 + 4 * k) > 0.001f && bone_counts[vertex[51 - k]] < 5) return true;
        }
        return false;
    };
    float tgt_min_x = std::numeric_limits<float>::max(), tgt_max_x = std::numeric_limits<float>::lowest();
    float tgt_min_y = std::numeric_limits<float>::max(), tgt_max_y = std::numeric_limits<float>::lowest();
    double bone_zsum[256] = {};
    uint32_t bone_zn[256] = {};
    for (uint32_t i = 0; i < target_skin.vertex_count; ++i) {
        const uint8_t* vertex = target_vertices + size_t(i) * 52;
        const float x = BeFloat(vertex), y = BeFloat(vertex + 4), z = BeFloat(vertex + 8);
        if (z <= 154.0f || std::fabs(x) >= 12.0f || has_rare_bone(vertex)) continue;
        if (z >= 167.0f) {
            tgt_min_x = std::min(tgt_min_x, x);
            tgt_max_x = std::max(tgt_max_x, x);
            tgt_min_y = std::min(tgt_min_y, y);
            tgt_max_y = std::max(tgt_max_y, y);
        }
        for (int k = 0; k < 4; ++k) {
            if (BeFloat(vertex + 32 + 4 * k) > 0.5f) {
                const uint8_t bone = vertex[51 - k];
                bone_zsum[bone] += double(z);
                ++bone_zn[bone];
            }
        }
    }
    if (tgt_max_x <= tgt_min_x || tgt_max_y <= tgt_min_y) return;
    int head_bone = -1;
    double best_z = std::numeric_limits<double>::lowest();
    for (int b = 0; b < 256; ++b) {
        if (bone_counts[b] < 5 || bone_zn[b] == 0) continue;
        const double avg_z = bone_zsum[b] / double(bone_zn[b]);
        if (avg_z > best_z) {
            best_z = avg_z;
            head_bone = b;
        }
    }
    if (head_bone < 0) return;
    const float tgt_cx = 0.5f * (tgt_min_x + tgt_max_x);
    const float tgt_cy = 0.5f * (tgt_min_y + tgt_max_y);
    struct RimPoint {
        float angle;
        float radius;
        float z;
    };
    std::vector<RimPoint> rim;
    for (uint32_t i = 0; i < target_skin.vertex_count; ++i) {
        const uint8_t* vertex = target_vertices + size_t(i) * 52;
        const float x = BeFloat(vertex), y = BeFloat(vertex + 4), z = BeFloat(vertex + 8);
        if (z <= 154.0f || std::fabs(x) >= 12.0f || has_rare_bone(vertex)) continue;
        bool is_head = false;
        for (int k = 0; k < 4; ++k) {
            if (vertex[51 - k] == uint8_t(head_bone) && BeFloat(vertex + 32 + 4 * k) > 0.5f) is_head = true;
        }
        if (!is_head) continue;
        rim.push_back(RimPoint{std::atan2(y - tgt_cy, x - tgt_cx), std::hypot(x - tgt_cx, y - tgt_cy), z});
    }
    if (rim.size() < 4) return;
    std::sort(rim.begin(), rim.end(), [](const RimPoint& a, const RimPoint& b) { return a.angle < b.angle; });
    float src_min_y = std::numeric_limits<float>::max(), src_max_y = std::numeric_limits<float>::lowest();
    for (uint32_t v = 0; v < body_vertex_count; ++v) {
        const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float x = BeFloat(vertex), y = BeFloat(vertex + 4), z = BeFloat(vertex + 8);
        if (z < 167.0f || std::fabs(x) >= 10.0f) continue;
        src_min_y = std::min(src_min_y, y);
        src_max_y = std::max(src_max_y, y);
    }
    if (src_max_y <= src_min_y) return;
    const float shift_y = tgt_cy - 0.5f * (src_min_y + src_max_y);
    constexpr float kTwoPi = 6.2831853071795864769f;
    const auto eval_rim = [&](float angle, float& out_r, float& out_z) {
        float a = angle;
        if (a < rim.front().angle) a += kTwoPi;
        const size_t n = rim.size();
        for (size_t i = 0; i < n; ++i) {
            const float a0 = rim[i].angle;
            const float a1 = rim[(i + 1) % n].angle + (i + 1 == n ? kTwoPi : 0.0f);
            if (a >= a0 && a <= a1) {
                const float t = (a1 > a0 + 1e-6f) ? (a - a0) / (a1 - a0) : 0.0f;
                const RimPoint& next = rim[(i + 1) % n];
                out_r = rim[i].radius * (1.0f - t) + next.radius * t;
                out_z = rim[i].z * (1.0f - t) + next.z * t;
                return;
            }
        }
        out_r = rim.front().radius;
        out_z = rim.front().z;
    };
    for (uint32_t v = 0; v < body_vertex_count; ++v) {
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float tx = BeFloat(vertex), ty = BeFloat(vertex + 4), tz = BeFloat(vertex + 8);
        const float ax = std::fabs(tx);
        if (tz <= 160.0f || ax >= 12.0f) continue;
        const float x_mask = 1.0f - SmoothStep(6.5f, 11.0f, ax);
        const float w_neck = SmoothStep(160.0f, 169.5f, tz) * x_mask;
        if (w_neck <= 0.001f) continue;
        float nx = tx * (1.0f - w_neck) + (tx / scale_x) * w_neck;
        float ny = ty + shift_y * w_neck;
        float nz = tz;
        const float w_rim = SmoothStep(166.0f, 170.5f, tz) * x_mask;
        if (w_rim > 0.001f) {
            const float r = std::hypot(nx - tgt_cx, ny - tgt_cy);
            if (r > 1e-4f) {
                float rim_r = 0.0f, rim_z = 0.0f;
                eval_rim(std::atan2(ny - tgt_cy, nx - tgt_cx), rim_r, rim_z);
                const float target_r = std::min(r, rim_r * 0.98f);
                const float new_r = r * (1.0f - w_rim) + target_r * w_rim;
                nx = tgt_cx + (nx - tgt_cx) * (new_r / r);
                ny = tgt_cy + (ny - tgt_cy) * (new_r / r);
                if (tz > 170.5f) {
                    const float w_top = SmoothStep(170.5f, 173.0f, tz);
                    nz = tz * (1.0f - w_top) + rim_z * w_top;
                }
            }
        }
        PutBeFloat(vertex, nx);
        PutBeFloat(vertex + 4, ny);
        PutBeFloat(vertex + 8, nz);
    }
}

// Blends the scaled neck skin toward the original hada neck weights so the neck follows the head rig.
void TransferTrishaNeckWeights(Bytes& mesh, uint32_t vertex_count, const uint8_t* target_payload,
                               size_t target_size, const MeshSpan& target_skin) {
    if (vertex_count == 0 || vertex_count > 0xFFFF || target_size < target_skin.end ||
        mesh.size() < 22 + size_t(vertex_count) * 52)
        return;
    const uint8_t* target_vertices = target_payload + target_skin.vertices;
    uint32_t bone_counts[256] = {};
    for (uint32_t i = 0; i < target_skin.vertex_count; ++i) {
        const uint8_t* vertex = target_vertices + size_t(i) * 52;
        if (BeFloat(vertex + 8) <= 154.0f || std::fabs(BeFloat(vertex)) >= 12.0f) continue;
        for (int k = 0; k < 4; ++k) {
            if (BeFloat(vertex + 32 + 4 * k) > 0.001f) ++bone_counts[vertex[51 - k]];
        }
    }
    std::vector<uint16_t> guide;
    for (uint32_t i = 0; i < target_skin.vertex_count; ++i) {
        const uint8_t* vertex = target_vertices + size_t(i) * 52;
        if (BeFloat(vertex + 8) <= 154.0f || std::fabs(BeFloat(vertex)) >= 12.0f) continue;
        bool rare = false;
        for (int k = 0; k < 4; ++k) {
            if (BeFloat(vertex + 32 + 4 * k) > 0.001f && bone_counts[vertex[51 - k]] < 5) rare = true;
        }
        if (!rare) guide.push_back(uint16_t(i));
    }
    if (guide.empty()) return;
    struct BoneWeight {
        uint8_t bone;
        float weight;
    };
    for (uint32_t v = 0; v < vertex_count; ++v) {
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float x = BeFloat(vertex), z = BeFloat(vertex + 8);
        if (z <= 154.0f || z >= 180.0f || std::fabs(x) >= 16.0f) continue;
        const float mask = (1.0f - SmoothStep(9.0f, 16.0f, std::fabs(x))) * SmoothStep(154.0f, 160.0f, z) *
                           (1.0f - SmoothStep(176.0f, 180.0f, z));
        if (mask <= 0.001f) continue;
        float best = std::numeric_limits<float>::max();
        const uint8_t* source = nullptr;
        for (const uint16_t index : guide) {
            const uint8_t* candidate = target_vertices + size_t(index) * 52;
            const float dx = BeFloat(candidate) - x, dy = BeFloat(candidate + 4) - BeFloat(vertex + 4),
                        dz = BeFloat(candidate + 8) - z;
            const float distance = dx * dx + dy * dy + dz * dz;
            if (distance < best) {
                best = distance;
                source = candidate;
            }
        }
        if (!source) continue;
        if (mask >= 0.999f) {
            std::memcpy(vertex + 32, source + 32, 20);
            continue;
        }
        BoneWeight combined[8];
        int count = 0;
        const auto add_weight = [&](uint8_t bone, float weight) {
            if (weight <= 1e-5f) return;
            for (int i = 0; i < count; ++i) {
                if (combined[i].bone == bone) {
                    combined[i].weight += weight;
                    return;
                }
            }
            combined[count++] = BoneWeight{bone, weight};
        };
        for (int k = 0; k < 4; ++k)
            add_weight(vertex[51 - k], BeFloat(vertex + 32 + 4 * k) * (1.0f - mask));
        for (int k = 0; k < 4; ++k)
            add_weight(source[51 - k], BeFloat(source + 32 + 4 * k) * mask);
        std::sort(combined, combined + count,
                  [](const BoneWeight& a, const BoneWeight& b) { return a.weight > b.weight; });
        if (count > 4) count = 4;
        float total = 0.0f;
        for (int i = 0; i < count; ++i) total += combined[i].weight;
        if (total <= 1e-6f) continue;
        for (int i = 0; i < 4; ++i) {
            const float weight = i < count ? combined[i].weight / total : 0.0f;
            const uint8_t bone = i < count ? combined[i].bone : 0;
            PutBeFloat(vertex + 32 + 4 * i, weight);
            vertex[51 - i] = bone;
        }
    }
}

// Undoes the arm-span X stretch and boot-induced forward Y shift on Trisha's chest, and recesses the breast dome on
// hair-down c12_01 so her front hair strands drape over the chest without clipping.
void FitTrishaChest(Bytes& mesh, uint32_t vertex_count, float scale_x, float shift_y, bool hair_down) {
    if (vertex_count == 0 || vertex_count > 0xFFFF || scale_x <= 0.1f ||
        mesh.size() < 22 + size_t(vertex_count) * 52)
        return;
    const float extra_recess = hair_down ? 0.9f : 0.0f;
    for (uint32_t v = 0; v < vertex_count; ++v) {
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float tx = BeFloat(vertex), ty = BeFloat(vertex + 4), tz = BeFloat(vertex + 8);
        const float ax = std::fabs(tx);
        if (tz <= 124.0f || tz >= 160.0f || ax >= 18.0f || ty >= 4.0f) continue;
        const float mz = SmoothStep(124.0f, 134.0f, tz) * (1.0f - SmoothStep(155.0f, 160.0f, tz));
        const float mx = 1.0f - SmoothStep(11.5f, 17.5f, ax);
        const float my = 1.0f - SmoothStep(-1.0f, 4.0f, ty);
        const float w_torso = mz * mx * my;
        if (w_torso <= 0.001f) continue;
        const float nx = tx * (1.0f - w_torso) + (tx / scale_x) * w_torso;
        float ny = ty + shift_y * w_torso;
        float nz = tz;
        const float bz = SmoothStep(136.0f, 143.0f, tz) * (1.0f - SmoothStep(154.0f, 159.5f, tz));
        const float bx = 1.0f - SmoothStep(10.5f, 14.5f, std::fabs(nx));
        const float by = SmoothStep(4.0f, 7.5f, -ny);
        const float w_breast = bz * bx * by;
        if (w_breast > 0.001f) {
            nz -= 1.8f * w_breast;
            ny += extra_recess * w_breast;
        }
        PutBeFloat(vertex, nx);
        PutBeFloat(vertex + 4, ny);
        PutBeFloat(vertex + 8, nz);
    }
}

// Gives Trisha a complete nude body scaled from the c03 meshes to the bounds of her original body parts, with her
// clothes and jewelry hidden and her neck skin weights blended to follow the head rig.
bool BuildTrishaModel(const Bytes& target, const Bytes& source_c03, const uint8_t* bone_map, size_t bone_map_size,
                      bool hair_down, Bytes& out, std::string* error) {
    if (bone_map_size < 70) return Fail(error, "Trisha bone map too short");
    std::map<uint32_t, GfsChunk> target_chunks, source_chunks;
    if (!ReadGfsChunks(target, target_chunks, error) || !ReadGfsChunks(source_c03, source_chunks, error))
        return false;
    const auto target_node = target_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (target_node == target_chunks.end() || target_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Trisha model has no node chunk");
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    const uint8_t* source_payload = source_c03.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_skin;
    if (!FindMeshInPayload(target_payload, target_size, "hada", target_skin, error)) return false;
    const char* target_names[] = {"hada", "momo", "kutu"};
    // Omit c03's tongue mesh: Trisha keeps her own animated tongue (face_1:1).
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt"};
    float target_min[3], target_max[3], source_min[3], source_max[3];
    if (!AccumulateMeshBounds(target_payload, target_size, target_names, 3, target_min, target_max, nullptr)) {
        const char* fallback_names[] = {"hada", "momo", "kutu_out"};
        if (!AccumulateMeshBounds(target_payload, target_size, fallback_names, 3, target_min, target_max, error))
            return false;
    }
    if (!AccumulateMeshBounds(source_payload, source_size, source_names, 3, source_min, source_max, error))
        return false;
    VertexTransform transform;
    transform.reduce_chest = true;
    for (int c = 0; c < 3; ++c) {
        if (source_max[c] <= source_min[c]) return Fail(error, "nude body has no size");
        const float scale = (target_max[c] - target_min[c]) / (source_max[c] - source_min[c]);
        transform.m[c * 4] = scale;
        transform.t[c] = target_min[c] - source_min[c] * scale;
    }
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 3, transform, bone_map, bone_map_size,
                           target_payload + target_skin.material, target_skin.end - target_skin.material, new_mesh,
                           error))
        return false;
    const uint32_t total_vertices = Be32(new_mesh.data() + 14);
    FitTrishaChest(new_mesh, total_vertices, transform.m[0], -transform.t[1], hair_down);
    FitTrishaNeck(new_mesh, total_vertices, target_payload, target_size, target_skin, transform.m[0]);
    RecomputeMeshNormals(new_mesh, total_vertices, true);
    TransferTrishaNeckWeights(new_mesh, total_vertices, target_payload, target_size, target_skin);
    Bytes working;
    if (!ReplaceMeshInGfs(target, "hada", new_mesh, working, error) ||
        !HideAllMeshesWithMaterialIfPresent(working, "gfdDefaultMat0", error) ||
        !HideMeshesIfPresent(working,
                             {"fuku", "fuku_ura", "fuku_01", "momo", "kutu", "g_kata", "kutu_out", "momo_out",
                              "ura_out", "fuku_ude_out", "g_kata_out", "sode", "sode_out", "sode_ura",
                              "sode_ura_out", "hada_out", "gold_1", "gold_1:1", "gold_out", "nek_res",
                              "nek_res_out", "yubi_wa"},
                             error))
        return false;
    Bytes skin;
    if (!PaintedTrishaSkin(source_c03, skin, error)) return false;
    Bytes with_skin;
    if (!ReplaceTextureInGfs(working, "FB_12_luu_body_t02_001.dds", skin, with_skin, error)) return false;
    if (!FillTexture(with_skin, "FB_12_luu_body_light_t02_001.dds", 0xFFFF, error)) return false;
    out = std::move(with_skin);
    return true;
}

void AlignRinTorsoRotations(std::vector<BoneAffine>& source_palette,
                            const std::vector<BoneAffine>& target_palette, const uint8_t* bone_map,
                            size_t bone_map_size) {
    for (uint8_t bone : {2, 3, 7, 8}) {
        if (bone >= source_palette.size() || bone >= bone_map_size) continue;
        const size_t target = bone_map[bone];
        if (target >= target_palette.size()) continue;
        std::memcpy(source_palette[bone].r, target_palette[target].r, sizeof(source_palette[bone].r));
    }
}

// Rin's shins are ~7 cm shorter than c03's; scaling the source calf bone along its length axis maps the source
// ankle onto Rin's ankle instead of driving the lower shin down through the foot.
void ScaleRinCalves(std::vector<BoneAffine>& source_palette,
                    const std::vector<BoneAffine>& target_palette, const uint8_t* bone_map,
                    size_t bone_map_size) {
    constexpr uint8_t kPairs[2][2] = {{4, 16}, {44, 47}};
    for (const auto& pair : kPairs) {
        const uint8_t calf = pair[0], ankle = pair[1];
        if (ankle >= source_palette.size() || ankle >= bone_map_size) continue;
        const size_t target_calf = bone_map[calf], target_ankle = bone_map[ankle];
        if (target_calf >= target_palette.size() || target_ankle >= target_palette.size()) continue;
        const auto dist = [](const double a[3], const double b[3]) {
            const double dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };
        const double source_len = dist(source_palette[calf].t, source_palette[ankle].t);
        const double target_len = dist(target_palette[target_calf].t, target_palette[target_ankle].t);
        if (source_len <= 1e-4 || target_len <= 1e-4) continue;
        const double inv_scale = source_len / target_len;
        for (int row = 0; row < 3; ++row) source_palette[calf].r[row * 3] *= inv_scale;
    }
}

std::vector<uint8_t> RinBodyAnchors() {
    std::vector<uint8_t> anchors(kC03BodyAnchors, kC03BodyAnchors + sizeof(kC03BodyAnchors));
    anchors[11] = 14;
    anchors[45] = 46;
    anchors[17] = anchors[18] = anchors[19] = 17;
    anchors[48] = anchors[49] = anchors[50] = 48;
    return anchors;
}

// The c03 breast concentrates its apex on the mune bones while the lower mound follows Spine1; mapped onto Rin's rig
// (where Spine2 sits at the underbust) that splits the mound into a detached cap when the spine moves. Move the arm
// helpers off the chest surface and spread the spine weights across the torso height so the breast bends with it.
void CleanRinTorsoWeights(Bytes& mesh, const uint8_t* bone_map, size_t bone_map_size) {
    if (bone_map_size <= 46 || mesh.size() < 22) return;
    const uint32_t vertex_count = Be32(mesh.data() + 14);
    if (vertex_count == 0 || mesh.size() < 22 + size_t(vertex_count) * 52) return;
    const uint8_t spine = bone_map[3], spine1 = bone_map[8], spine2 = bone_map[7];
    const uint8_t arm_bones[] = {bone_map[10], bone_map[41], bone_map[11],
                                 bone_map[45], bone_map[14], bone_map[46]};
    constexpr size_t kPalette = 256;
    std::vector<float> weights(size_t(vertex_count) * kPalette, 0.0f);
    for (uint32_t v = 0; v < vertex_count; ++v) {
        const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        float* row = weights.data() + size_t(v) * kPalette;
        for (int k = 0; k < 4; ++k) {
            const float weight = BeFloat(vertex + 32 + 4 * k);
            if (weight <= 0.0f) continue;
            row[vertex[51 - k]] += weight;
        }
    }
    std::vector<uint8_t> touched(vertex_count, 0);
    for (uint32_t v = 0; v < vertex_count; ++v) {
        const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float x = BeFloat(vertex), z = BeFloat(vertex + 8);
        float* row = weights.data() + size_t(v) * kPalette;
        const float arm_mask = (1.0f - SmoothStep(9.0f, 18.0f, std::fabs(x))) *
                               SmoothStep(100.0f, 112.0f, z) * (1.0f - SmoothStep(140.0f, 150.0f, z));
        if (arm_mask > 0.0f) {
            float removed = 0.0f;
            for (uint8_t bone : arm_bones) {
                const float take = row[bone] * arm_mask;
                row[bone] -= take;
                removed += take;
            }
            if (removed > 0.0f) {
                const float pool = row[spine2] + row[spine1] + row[spine];
                if (pool > 1e-5f) {
                    row[spine2] += removed * row[spine2] / pool;
                    row[spine1] += removed * row[spine1] / pool;
                    row[spine] += removed * row[spine] / pool;
                } else {
                    const float upper = SmoothStep(112.0f, 128.0f, z);
                    row[spine2] += removed * upper;
                    row[spine1] += removed * (1.0f - upper);
                }
                touched[v] = 1;
            }
        }
        const float torso_mask = (1.0f - SmoothStep(12.0f, 22.0f, std::fabs(x))) *
                                 SmoothStep(94.0f, 106.0f, z) * (1.0f - SmoothStep(140.0f, 150.0f, z));
        if (torso_mask > 0.0f) {
            const float pool = row[spine] + row[spine1] + row[spine2];
            if (pool > 1e-6f) {
                const float f2 = SmoothStep(114.0f, 134.0f, z);
                const float f1 = SmoothStep(104.0f, 116.0f, z) * (1.0f - f2);
                const float f0 = std::max(0.0f, 1.0f - f2 - f1);
                const float total = f0 + f1 + f2;
                row[spine] = row[spine] * (1.0f - torso_mask) + pool * (f0 / total) * torso_mask;
                row[spine1] = row[spine1] * (1.0f - torso_mask) + pool * (f1 / total) * torso_mask;
                row[spine2] = row[spine2] * (1.0f - torso_mask) + pool * (f2 / total) * torso_mask;
                touched[v] = 1;
            }
        }
    }
    for (uint32_t v = 0; v < vertex_count; ++v) {
        if (!touched[v]) continue;
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float* row = weights.data() + size_t(v) * kPalette;
        uint8_t bones[4] = {0, 0, 0, 0};
        float values[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        for (unsigned bone = 0; bone < kPalette; ++bone) {
            const float weight = row[bone];
            if (weight <= 1e-6f) continue;
            int slot = 0;
            for (int i = 1; i < 4; ++i) {
                if (values[i] < values[slot]) slot = i;
            }
            if (weight > values[slot]) {
                values[slot] = weight;
                bones[slot] = uint8_t(bone);
            }
        }
        const float sum = values[0] + values[1] + values[2] + values[3];
        if (sum <= 1e-8f) continue;
        for (int k = 0; k < 4; ++k) {
            const bool used = values[k] > 0.0f;
            PutBeFloat(vertex + 32 + 4 * k, used ? values[k] / sum : 0.0f);
            vertex[51 - k] = used ? bones[k] : 0;
        }
    }
}

// Fits the retargeted c03 legs and hips to Rin's slimmer event/story bodies so they stay inside the
// cramped bedding and clothes of those scenes instead of poking through them when the rig moves.
void FitRinEventLegs(Bytes& mesh, const uint8_t* bone_map, size_t bone_map_size,
                     const std::vector<BoneAffine>& target_palette) {
    if (bone_map_size <= 50 || target_palette.empty() || mesh.size() < 22) return;
    const uint32_t vertex_count = Be32(mesh.data() + 14);
    if (vertex_count == 0 || mesh.size() < 22 + size_t(vertex_count) * 52) return;
    const uint8_t right_sources[] = {0, 1, 4, 5, 16, 17, 18, 19};
    const uint8_t left_sources[] = {6, 42, 43, 44, 47, 48, 49, 50};
    bool right_slot[256] = {}, left_slot[256] = {};
    for (uint8_t source : right_sources) right_slot[bone_map[source]] = true;
    for (uint8_t source : left_sources) left_slot[bone_map[source]] = true;
    const auto joint = [&](uint8_t source, double out[3]) {
        const size_t target = bone_map[source];
        if (target >= target_palette.size()) return false;
        for (int c = 0; c < 3; ++c) out[c] = target_palette[target].t[c];
        return true;
    };
    double right_hip[3], right_knee[3], right_ankle[3];
    double left_hip[3], left_knee[3], left_ankle[3];
    if (!joint(1, right_hip) || !joint(4, right_knee) || !joint(16, right_ankle) ||
        !joint(6, left_hip) || !joint(44, left_knee) || !joint(47, left_ankle))
        return;
    const auto axis_at = [](const double start[3], const double end[3], double z, double out[2]) {
        const double span = end[2] - start[2];
        const double t = std::fabs(span) > 1e-6 ? std::clamp((z - start[2]) / span, 0.0, 1.0) : 0.0;
        out[0] = start[0] + (end[0] - start[0]) * t;
        out[1] = start[1] + (end[1] - start[1]) * t;
    };
    for (uint32_t v = 0; v < vertex_count; ++v) {
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        double wr = 0.0, wl = 0.0;
        for (int k = 0; k < 4; ++k) {
            const double weight = BeFloat(vertex + 32 + 4 * k);
            if (weight <= 0.0) continue;
            const uint8_t bone = vertex[51 - k];
            if (right_slot[bone]) wr += weight;
            else if (left_slot[bone]) wl += weight;
        }
        const double weight = std::max(wr, wl);
        if (weight <= 0.1) continue;
        const double blend = std::clamp((weight - 0.1) / 0.5, 0.0, 1.0);
        const double x = BeFloat(vertex), y = BeFloat(vertex + 4), z = BeFloat(vertex + 8);
        const bool right = wr >= wl;
        double center[2];
        const double* hip = right ? right_hip : left_hip;
        const double* knee = right ? right_knee : left_knee;
        const double* ankle = right ? right_ankle : left_ankle;
        if (z >= knee[2]) axis_at(knee, hip, z, center);
        else axis_at(ankle, knee, z, center);
        const double factor = 0.86 + 0.05 * SmoothStep(20.0f, 50.0f, float(z));
        const double scale = 1.0 + (factor - 1.0) * blend;
        PutBeFloat(vertex, float(center[0] + (x - center[0]) * scale));
        PutBeFloat(vertex + 4, float(center[1] + (y - center[1]) * scale));
    }
    RecomputeMeshNormals(mesh, vertex_count, true);
}

// Gives a Rin event/story outfit a complete nude body on its own skeleton, keeping hair, face, cage and props.
bool BuildC20StoryModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds,
                        const Bytes& shadow_dds, const char* skin_material, const uint8_t* bone_map,
                        size_t bone_map_size, const char* body_texture, const char* shadow_texture, bool rin_rig,
                        Bytes& out, std::string* error) {
    if (bone_map_size <= 13) return Fail(error, "Rin story bone map too short");
    std::vector<BoneAffine> source_palette, target_palette;
    if (!ReadGfsPalette(source_c03, source_palette, error) || !ReadGfsPalette(target, target_palette, error))
        return false;
    std::map<uint32_t, GfsChunk> target_chunks, source_chunks;
    if (!ReadGfsChunks(target, target_chunks, error) || !ReadGfsChunks(source_c03, source_chunks, error)) return false;
    const auto target_node = target_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (target_node == target_chunks.end() || target_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Rin story model has no node chunk");
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    const uint8_t* source_payload = source_c03.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_skin;
    if (!FindMeshInPayload(target_payload, target_size, skin_material, target_skin, error)) return false;
    std::vector<uint8_t> rin_anchors;
    const uint8_t* anchors = kC03BodyAnchors;
    size_t anchors_size = sizeof(kC03BodyAnchors);
    if (rin_rig) {
        AlignRinTorsoRotations(source_palette, target_palette, bone_map, bone_map_size);
        ScaleRinCalves(source_palette, target_palette, bone_map, bone_map_size);
        rin_anchors = RinBodyAnchors();
        anchors = rin_anchors.data();
        anchors_size = rin_anchors.size();
    }
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    Bytes new_mesh;
    if (!BuildRetargetedMesh(source_payload, source_size, source_names, 4, source_palette, target_palette,
                             bone_map, bone_map_size, target_payload + target_skin.material,
                             target_skin.end - target_skin.material, new_mesh, error, anchors, anchors_size))
        return false;
    if (rin_rig) {
        CleanRinTorsoWeights(new_mesh, bone_map, bone_map_size);
        FitRinEventLegs(new_mesh, bone_map, bone_map_size, target_palette);
    }
    if (!WarpRetargetedNeck(new_mesh, Be32(new_mesh.data() + 14), target_payload, target_size, skin_material,
                            target_skin.vertex_count, bone_map[12], bone_map[13], target_palette, error, !rin_rig))
        return false;
    Bytes working;
    if (!ReplaceMeshInGfs(target, skin_material, target_skin.vertex_count, new_mesh, working, error) ||
        !StripRinClothes(working, error))
        return false;
    Bytes replaced, reshadowed;
    if (!ReplaceTextureInGfs(working, body_texture, skin_dds, replaced, error)) return false;
    if (!ReplaceTextureInGfs(replaced, shadow_texture, shadow_dds, reshadowed, error)) return false;
    out = std::move(reshadowed);
    return true;
}

// Gives Erica a complete nude body retargeted from the c03 meshes onto the c08_40 skeleton, keeping her head, hair
// and face.
bool BuildEricaModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds, Bytes& out,
                     std::string* error) {
    std::vector<BoneAffine> source_palette, target_palette;
    if (!ReadGfsPalette(source_c03, source_palette, error) || !ReadGfsPalette(target, target_palette, error))
        return false;
    std::map<uint32_t, GfsChunk> target_chunks, source_chunks;
    if (!ReadGfsChunks(target, target_chunks, error) || !ReadGfsChunks(source_c03, source_chunks, error))
        return false;
    const auto target_node = target_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (target_node == target_chunks.end() || target_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Erica model has no node chunk");
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    const uint8_t* source_payload = source_c03.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_body;
    if (!FindMeshInPayload(target_payload, target_size, "body_40", target_body, error)) return false;
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    Bytes new_mesh;
    if (!BuildRetargetedMesh(source_payload, source_size, source_names, 4, source_palette, target_palette,
                             kC03ToEricaMap, sizeof(kC03ToEricaMap), target_payload + target_body.material,
                             target_body.end - target_body.material, new_mesh, error, kC03BodyAnchors,
                             sizeof(kC03BodyAnchors), false, 0x8000001fu, AlignsEricaLeftMune(kC03ToEricaMap)))
        return false;
    if (!WarpRetargetedNeck(new_mesh, Be32(new_mesh.data() + 14), target_payload, target_size, "body_40",
                            target_body.vertex_count, kC03ToEricaMap[12], kC03ToEricaMap[13], target_palette, error))
        return false;
    ScaleRetargetedArms(new_mesh, kC03ToEricaMap, sizeof(kC03ToEricaMap), target_palette, 1.65f);
    Bytes working;
    if (!ReplaceMeshInGfs(target, "body_40", new_mesh, working, error) ||
        !HideAllMeshesWithMaterialIfPresent(working, "body_red", error) ||
        !HideAllMeshesWithMaterialIfPresent(working, "epron", error) ||
        !HideAllMeshesWithMaterialIfPresent(working, "body_obj", error) ||
        !HideAllMeshesWithMaterialIfPresent(working, "body_40_outline", error))
        return false;
    Bytes replaced;
    if (!ReplaceTextureInGfs(working, "Erica_body40_FB.dds", skin_dds, replaced, error)) return false;
    if (!FillTexture(replaced, "Erica_body40_shFB.dds", 0xFFFF, error)) return false;
    out = std::move(replaced);
    return true;
}

bool IsMuttonBoneMap(const uint8_t* bone_map) {
    return bone_map == kC02ToC09Story00Map || bone_map == kC02ToC09Story01Map || bone_map == kC02ToC09Story02Map ||
           bone_map == kC02ToMuttonPuzzleMap || bone_map == kC02ToMutton40Map || bone_map == kC02ToMutton41Map ||
           bone_map == kC02ToMutton42Map;
}

// Broadens the retargeted c02 torso and welds the upper neck ring onto Mutton's Material #345_4 face seam in Bip01 Neck
// local space (matching its 100% Bip01 Neck weights and seam normals so the throat never separates or steps in poses).
void FitMuttonBodyAndNeck(Bytes& mesh, uint32_t vertex_count, const uint8_t* target_payload, size_t target_size,
                          const std::vector<BoneAffine>& target_palette, uint8_t neck_bone, uint8_t head_bone) {
    if (vertex_count == 0 || mesh.size() < 22 + size_t(vertex_count) * 52) return;
    float min_x = std::numeric_limits<float>::max(), max_x = std::numeric_limits<float>::lowest();
    float min_y = std::numeric_limits<float>::max(), max_y = std::numeric_limits<float>::lowest();
    float min_z = std::numeric_limits<float>::max(), max_z = std::numeric_limits<float>::lowest();
    for (uint32_t v = 0; v < vertex_count; ++v) {
        const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float x = BeFloat(vertex), y = BeFloat(vertex + 4), z = BeFloat(vertex + 8);
        min_x = std::min(min_x, x);
        max_x = std::max(max_x, x);
        min_y = std::min(min_y, y);
        max_y = std::max(max_y, y);
        min_z = std::min(min_z, z);
        max_z = std::max(max_z, z);
    }
    const bool y_up = (max_y - min_y) > (max_z - min_z);
    const int up_axis = y_up ? 1 : 2;
    const int depth_axis = y_up ? 2 : 1;
    const float max_h = y_up ? max_y : max_z;
    const float cx = 0.5f * (min_x + max_x);
    double torso_d_sum = 0.0;
    uint32_t torso_count = 0;
    for (uint32_t v = 0; v < vertex_count; ++v) {
        const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        const float x = BeFloat(vertex);
        const float h = BeFloat(vertex + 4 * up_axis);
        const float d = BeFloat(vertex + 4 * depth_axis);
        if (h > max_h - 60.0f && h < max_h - 14.0f && std::fabs(x - cx) < 16.0f) {
            torso_d_sum += d;
            ++torso_count;
        }
    }
    const float torso_cd = torso_count ? float(torso_d_sum / torso_count) : 0.0f;
    for (uint32_t v = 0; v < vertex_count; ++v) {
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        float x = BeFloat(vertex);
        const float h = BeFloat(vertex + 4 * up_axis);
        float d = BeFloat(vertex + 4 * depth_axis);
        const float ax = std::fabs(x - cx);
        if (h > max_h - 62.0f && h < max_h - 8.0f && ax < 22.0f) {
            const float torso_w = SmoothStep(max_h - 62.0f, max_h - 32.0f, h) *
                                  (1.0f - SmoothStep(max_h - 18.0f, max_h - 8.0f, h)) *
                                  (1.0f - SmoothStep(15.0f, 22.0f, ax));
            x = cx + (x - cx) * (1.0f + 0.10f * torso_w);
            d = torso_cd + (d - torso_cd) * (1.0f + 0.14f * torso_w);
            PutBeFloat(vertex, x);
            PutBeFloat(vertex + 4 * depth_axis, d);
        }
    }

    auto apply_pos = [](const BoneAffine& m, const double p[3], double out[3]) {
        for (int row = 0; row < 3; ++row)
            out[row] = m.r[row * 3] * p[0] + m.r[row * 3 + 1] * p[1] + m.r[row * 3 + 2] * p[2] + m.t[row];
    };
    auto apply_dir = [](const BoneAffine& m, const double d[3], double out[3]) {
        for (int row = 0; row < 3; ++row)
            out[row] = m.r[row * 3] * d[0] + m.r[row * 3 + 1] * d[1] + m.r[row * 3 + 2] * d[2];
        const double len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
        if (len > 1e-8) {
            out[0] /= len;
            out[1] /= len;
            out[2] /= len;
        }
    };

    std::vector<float> seam_t(vertex_count, 0.0f);
    std::vector<double> seam_n(size_t(vertex_count) * 3, 0.0);
    MeshSpan face_mesh;
    std::string unused;
    BoneAffine inv_body_neck{};
    if (target_payload && neck_bone < target_palette.size() &&
        FindMeshInPayload(target_payload, target_size, "Material #345_4", face_mesh, &unused) &&
        InvertBoneAffine(target_palette[neck_bone], inv_body_neck, &unused)) {
        double bone_totals[256] = {};
        for (uint32_t v = 0; v < face_mesh.vertex_count; ++v) {
            const uint8_t* vertex = target_payload + face_mesh.vertices + size_t(v) * 52;
            for (int k = 0; k < 4; ++k) {
                const float w = BeFloat(vertex + 32 + 4 * k);
                if (w > 0.01f) bone_totals[vertex[51 - k]] += w;
            }
        }
        int face_head = -1, face_neck = -1;
        for (int b = 0; b < 256; ++b) {
            if (bone_totals[b] <= 1.0) continue;
            if (face_head < 0 || bone_totals[b] > bone_totals[face_head]) {
                face_neck = face_head;
                face_head = b;
            } else if (face_neck < 0 || bone_totals[b] > bone_totals[face_neck]) {
                face_neck = b;
            }
        }
        BoneAffine inv_face_neck{};
        if (face_neck >= 0 && size_t(face_neck) < target_palette.size() &&
            InvertBoneAffine(target_palette[face_neck], inv_face_neck, &unused)) {
            struct SeamSample {
                double angle;
                double p[3];
                double n[3];
            };
            std::vector<SeamSample> tgt_raw;
            for (uint32_t v = 0; v < face_mesh.vertex_count; ++v) {
                const uint8_t* vertex = target_payload + face_mesh.vertices + size_t(v) * 52;
                float wn = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    if (vertex[51 - k] == uint8_t(face_neck)) wn += BeFloat(vertex + 32 + 4 * k);
                }
                if (wn <= 0.5f) continue;
                const double wp[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
                const double wnorm[3] = {BeFloat(vertex + 12), BeFloat(vertex + 16), BeFloat(vertex + 20)};
                SeamSample s{};
                apply_pos(inv_face_neck, wp, s.p);
                apply_dir(inv_face_neck, wnorm, s.n);
                tgt_raw.push_back(s);
            }
            const auto build_ring = [](std::vector<SeamSample>& raw, double& cy, double& cz, bool compute_center) {
                if (compute_center) {
                    cy = 0.0;
                    cz = 0.0;
                    for (const SeamSample& s : raw) {
                        cy += s.p[1];
                        cz += s.p[2];
                    }
                    cy /= double(raw.size());
                    cz /= double(raw.size());
                }
                for (SeamSample& s : raw) s.angle = std::atan2(s.p[2] - cz, s.p[1] - cy);
                std::sort(raw.begin(), raw.end(),
                          [](const SeamSample& a, const SeamSample& b) { return a.angle < b.angle; });
                std::vector<SeamSample> ring;
                for (const SeamSample& s : raw) {
                    if (!ring.empty() && std::fabs(s.angle - ring.back().angle) < 0.03) {
                        if (s.p[0] > ring.back().p[0]) ring.back() = s;
                    } else {
                        ring.push_back(s);
                    }
                }
                constexpr double kTwoPi = 6.28318530717958647692;
                if (ring.size() > 1 && kTwoPi - (ring.back().angle - ring.front().angle) < 0.03) {
                    if (ring.back().p[0] > ring.front().p[0]) ring.front() = ring.back();
                    ring.pop_back();
                }
                return ring;
            };
            const auto sample_ring = [](const std::vector<SeamSample>& ring, double theta) {
                constexpr double kTwoPi = 6.28318530717958647692;
                const size_t n = ring.size();
                for (size_t i = 0; i < n; ++i) {
                    const double a0 = ring[i].angle;
                    const double a1 = ring[(i + 1) % n].angle + (i + 1 == n ? kTwoPi : 0.0);
                    const double t = theta + (theta < a0 ? kTwoPi : 0.0);
                    if (t >= a0 - 1e-6 && t <= a1 + 1e-6) {
                        const double span = a1 - a0;
                        const double u = span < 1e-6 ? 0.0 : std::clamp((t - a0) / span, 0.0, 1.0);
                        const SeamSample& p0 = ring[i];
                        const SeamSample& p1 = ring[(i + 1) % n];
                        SeamSample out{};
                        out.angle = theta;
                        for (int c = 0; c < 3; ++c) {
                            out.p[c] = p0.p[c] * (1.0 - u) + p1.p[c] * u;
                            out.n[c] = p0.n[c] * (1.0 - u) + p1.n[c] * u;
                        }
                        return out;
                    }
                }
                return ring[0];
            };

            double tc_y = 0.0, tc_z = 0.0;
            const std::vector<SeamSample> tgt_ring =
                tgt_raw.size() >= 6 ? build_ring(tgt_raw, tc_y, tc_z, true) : std::vector<SeamSample>{};
            const uint32_t triangles = Be32(mesh.data() + 8);
            const size_t index_at = 22 + size_t(vertex_count) * 52;
            std::vector<SeamSample> src_raw;
            if (tgt_ring.size() >= 6 && size_t(triangles) <= (mesh.size() - index_at) / 6) {
                std::map<uint32_t, uint32_t> edge_counts;
                for (uint32_t t = 0; t < triangles; ++t) {
                    const uint8_t* idx = mesh.data() + index_at + size_t(t) * 6;
                    const uint16_t tri[3] = {Be16(idx), Be16(idx + 2), Be16(idx + 4)};
                    if (tri[0] >= vertex_count || tri[1] >= vertex_count || tri[2] >= vertex_count) continue;
                    for (int e = 0; e < 3; ++e) {
                        const uint32_t a = std::min(tri[e], tri[(e + 1) % 3]);
                        const uint32_t b = std::max(tri[e], tri[(e + 1) % 3]);
                        ++edge_counts[(a << 16) | b];
                    }
                }
                std::vector<uint8_t> boundary(vertex_count, 0);
                for (const auto& entry : edge_counts) {
                    if (entry.second != 1) continue;
                    boundary[entry.first >> 16] = 1;
                    boundary[entry.first & 0xFFFFu] = 1;
                }
                for (uint32_t v = 0; v < vertex_count; ++v) {
                    if (!boundary[v]) continue;
                    const uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
                    const double wp[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
                    SeamSample s{};
                    apply_pos(inv_body_neck, wp, s.p);
                    if (s.p[0] > 4.0 && std::hypot(s.p[1] - tc_y, s.p[2] - tc_z) < 9.0) src_raw.push_back(s);
                }
            }
            const std::vector<SeamSample> src_ring =
                src_raw.size() >= 6 ? build_ring(src_raw, tc_y, tc_z, false) : std::vector<SeamSample>{};
            if (tgt_ring.size() >= 6 && src_ring.size() >= 6) {
                double src_top_min = std::numeric_limits<double>::max();
                for (const SeamSample& s : src_ring) src_top_min = std::min(src_top_min, s.p[0]);
                const double x_base = src_top_min - 7.5;
                for (uint32_t v = 0; v < vertex_count; ++v) {
                    uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
                    const double wp[3] = {BeFloat(vertex), BeFloat(vertex + 4), BeFloat(vertex + 8)};
                    double lp[3];
                    apply_pos(inv_body_neck, wp, lp);
                    const double r = std::hypot(lp[1] - tc_y, lp[2] - tc_z);
                    if (lp[0] <= x_base || r >= 11.5) continue;
                    const double theta = std::atan2(lp[2] - tc_z, lp[1] - tc_y);
                    const SeamSample tgt = sample_ring(tgt_ring, theta);
                    const SeamSample src = sample_ring(src_ring, theta);
                    const float t = SmoothStep(float(x_base), float(src.p[0]), float(lp[0])) *
                                    (1.0f - SmoothStep(7.5f, 11.5f, float(r)));
                    if (t <= 0.0f) continue;
                    const double tuck = double(SmoothStep(0.85f, 1.0f, t));
                    lp[0] += double(t) * ((tgt.p[0] + 0.15 * tuck) - src.p[0]);
                    lp[1] += double(t) * (tgt.p[1] - src.p[1]);
                    lp[2] += double(t) * (tgt.p[2] - src.p[2]);
                    double out_p[3];
                    apply_pos(target_palette[neck_bone], lp, out_p);
                    PutBeFloat(vertex, float(out_p[0]));
                    PutBeFloat(vertex + 4, float(out_p[1]));
                    PutBeFloat(vertex + 8, float(out_p[2]));
                    // Match Material #345_4's bottom seam ring weights (100% Bip01 Neck, 0% Bip01 Head).
                    float w[4];
                    uint8_t bones[4];
                    int neck_slot = -1;
                    for (int k = 0; k < 4; ++k) {
                        w[k] = BeFloat(vertex + 32 + 4 * k);
                        bones[k] = vertex[51 - k];
                        if (bones[k] == neck_bone && w[k] > 0.0f) neck_slot = k;
                    }
                    if (head_bone != neck_bone) {
                        for (int k = 0; k < 4; ++k) {
                            if (bones[k] == head_bone && w[k] > 0.0f) {
                                if (neck_slot < 0) {
                                    bones[k] = neck_bone;
                                    neck_slot = k;
                                } else {
                                    w[neck_slot] += w[k];
                                    w[k] = 0.0f;
                                    bones[k] = 0;
                                }
                            }
                        }
                    }
                    const float min_neck_w = SmoothStep(0.55f, 0.90f, t);
                    if (min_neck_w > 0.0f) {
                        if (neck_slot < 0) {
                            neck_slot = 0;
                            for (int k = 1; k < 4; ++k)
                                if (w[k] < w[neck_slot]) neck_slot = k;
                            bones[neck_slot] = neck_bone;
                            w[neck_slot] = 0.0f;
                        }
                        if (w[neck_slot] < min_neck_w) {
                            float other_sum = 0.0f;
                            for (int k = 0; k < 4; ++k)
                                if (k != neck_slot) other_sum += w[k];
                            if (min_neck_w >= 0.9999f || other_sum <= 1e-6f) {
                                for (int k = 0; k < 4; ++k) {
                                    w[k] = k == neck_slot ? 1.0f : 0.0f;
                                    if (k != neck_slot) bones[k] = 0;
                                }
                            } else {
                                const float scale = (1.0f - min_neck_w) / other_sum;
                                for (int k = 0; k < 4; ++k)
                                    if (k != neck_slot) w[k] *= scale;
                                w[neck_slot] = min_neck_w;
                            }
                        }
                    }
                    for (int k = 0; k < 4; ++k) {
                        PutBeFloat(vertex + 32 + 4 * k, w[k]);
                        vertex[51 - k] = bones[k];
                    }
                    seam_t[v] = t;
                    double wn[3];
                    apply_dir(target_palette[neck_bone], tgt.n, wn);
                    seam_n[size_t(v) * 3] = wn[0];
                    seam_n[size_t(v) * 3 + 1] = wn[1];
                    seam_n[size_t(v) * 3 + 2] = wn[2];
                }
            }
        }
    }
    RecomputeMeshNormals(mesh, vertex_count, true);
    for (uint32_t v = 0; v < vertex_count; ++v) {
        if (seam_t[v] <= 0.65f) continue;
        const double alpha = double(SmoothStep(0.65f, 0.96f, seam_t[v]));
        uint8_t* vertex = mesh.data() + 22 + size_t(v) * 52;
        double nx = double(BeFloat(vertex + 12)) * (1.0 - alpha) + seam_n[size_t(v) * 3] * alpha;
        double ny = double(BeFloat(vertex + 16)) * (1.0 - alpha) + seam_n[size_t(v) * 3 + 1] * alpha;
        double nz = double(BeFloat(vertex + 20)) * (1.0 - alpha) + seam_n[size_t(v) * 3 + 2] * alpha;
        const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len > 1e-8) {
            PutBeFloat(vertex + 12, float(nx / len));
            PutBeFloat(vertex + 16, float(ny / len));
            PutBeFloat(vertex + 20, float(nz / len));
        }
    }
}

// Gives Mutton a complete nude male body retargeted from the c02_40 body onto the c09_40/41/42 skeletons, keeping
// his head, hair and glasses.
bool BuildMuttonModel(const Bytes& target, const Bytes& source_c02, const uint8_t* bone_map, size_t bone_map_size,
                      const char* skin_texture, const char* shadow_texture, const Bytes& skin_dds, Bytes& out,
                      std::string* error) {
    std::vector<BoneAffine> source_palette, target_palette;
    if (!ReadGfsPalette(source_c02, source_palette, error) || !ReadGfsPalette(target, target_palette, error))
        return false;
    std::map<uint32_t, GfsChunk> source_chunks, target_chunks;
    if (!ReadGfsChunks(source_c02, source_chunks, error) || !ReadGfsChunks(target, target_chunks, error))
        return false;
    const auto source_node = source_chunks.find(0x00010003);
    const auto target_node = target_chunks.find(0x00010003);
    if (source_node == source_chunks.end() || source_node->second.length < 16 ||
        target_node == target_chunks.end() || target_node->second.length < 16)
        return Fail(error, "Mutton model has no node chunk");
    const uint8_t* source_payload = source_c02.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    MeshSpan target_body;
    if (!FindMeshInPayload(target_payload, target_size, "mt_body40", target_body, error)) return false;
    const char* source_names[] = {"body"};
    Bytes new_mesh;
    if (!BuildRetargetedMesh(source_payload, source_size, source_names, 1, source_palette, target_palette, bone_map,
                             bone_map_size, target_payload + target_body.material,
                             target_body.end - target_body.material, new_mesh, error))
        return false;
    if (bone_map_size <= 10) return Fail(error, "Mutton bone map too short");
    const uint32_t new_vertices = Be32(new_mesh.data() + 14);
    if (!TransferTargetNeckWeights(new_mesh, new_vertices, target_payload, target_size, "mt_body40",
                                   target_body.vertex_count, bone_map[9], bone_map[10], error))
        return false;
    FitMuttonBodyAndNeck(new_mesh, new_vertices, target_payload, target_size, target_palette, bone_map[9], bone_map[10]);
    Bytes working;
    if (!ReplaceMeshInGfs(target, "mt_body40", new_mesh, working, error) ||
        !HideMeshesIfPresent(working, {"mt_ring40", "body_outline40"}, error))
        return false;
    Bytes replaced;
    if (!ReplaceTextureInGfs(working, skin_texture, skin_dds, replaced, error)) return false;
    if (!FillTexture(replaced, shadow_texture, 0xFFFF, error)) return false;
    out = std::move(replaced);
    return true;
}

bool BuildStoryNudeBody(const Bytes& target, const Bytes& source_c02, const uint8_t* bone_map, size_t bone_map_size,
                        const char* old_body_material, uint32_t old_body_vertices, const char* skin_texture,
                        const char* shadow_texture, std::initializer_list<const char*> hides, const Bytes& skin_dds,
                        Bytes& out, std::string* error) {
    if (bone_map_size <= 10) return Fail(error, "story bone map too short");
    std::vector<BoneAffine> source_palette, target_palette;
    if (!ReadGfsPalette(source_c02, source_palette, error) || !ReadGfsPalette(target, target_palette, error))
        return false;
    std::map<uint32_t, GfsChunk> source_chunks, target_chunks;
    if (!ReadGfsChunks(source_c02, source_chunks, error) || !ReadGfsChunks(target, target_chunks, error))
        return false;
    const auto source_node = source_chunks.find(0x00010003);
    const auto target_node = target_chunks.find(0x00010003);
    if (source_node == source_chunks.end() || source_node->second.length < 16 ||
        target_node == target_chunks.end() || target_node->second.length < 16)
        return Fail(error, "story model has no node chunk");
    const uint8_t* source_payload = source_c02.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    MeshSpan target_body;
    if (!FindMeshInPayload(target_payload, target_size, old_body_material, target_body, error, old_body_vertices))
        return false;
    const char* source_names[] = {"body"};
    Bytes new_mesh;
    if (!BuildRetargetedMesh(source_payload, source_size, source_names, 1, source_palette, target_palette, bone_map,
                             bone_map_size, target_payload + target_body.material,
                             target_body.end - target_body.material, new_mesh, error))
        return false;
    if (!WarpRetargetedNeck(new_mesh, Be32(new_mesh.data() + 14), target_payload, target_size, old_body_material,
                            old_body_vertices, bone_map[9], bone_map[10], target_palette, error))
        return false;
    Bytes working;
    if (!ReplaceMeshInGfs(target, old_body_material, old_body_vertices, new_mesh, working, error)) return false;
    for (const char* hide : hides) {
        if (!HideMeshIfPresent(working, hide, error)) return false;
    }
    Bytes replaced;
    if (!ReplaceTextureInGfs(working, skin_texture, skin_dds, replaced, error)) return false;
    if (!FillTexture(replaced, shadow_texture, 0xFFFF, error)) return false;
    out = std::move(replaced);
    return true;
}

bool BuildC05StoryModel(const Bytes& target, const Bytes& source_c02, const Bytes& skin_dds, Bytes& out,
                        std::string* error) {
    return BuildStoryNudeBody(target, source_c02, kC02ToJohnnyStoryMap, sizeof(kC02ToJohnnyStoryMap), "body40", 5046,
                              "c05_40.dds", "c05_40_light.dds", {"body40_outline"}, skin_dds, out, error);
}

bool BuildC06StoryModel(const Bytes& target, const Bytes& source_c02, const Bytes& skin_dds, Bytes& out,
                        std::string* error) {
    return BuildStoryNudeBody(target, source_c02, kC02ToOrlandoStoryMap, sizeof(kC02ToOrlandoStoryMap), "c06_40_body",
                              3069, "c06_40.dds", "c06_40_s.dds",
                              {"c06_40_body_outline", "body_a", "body_b", "body_a:1", "body_b:1",
                               "orlando_hat_outline"},
                              skin_dds, out, error);
}

bool BuildC07StoryModel(const Bytes& target, const Bytes& source_c02, const Bytes& skin_dds, Bytes& out,
                        std::string* error) {
    return BuildStoryNudeBody(target, source_c02, kC02ToTobyStoryMap, sizeof(kC02ToTobyStoryMap), "mt_c07_40", 3159,
                              "c07_40.dds", "c07_40s.dds", {"mt_c07_40_outline"}, skin_dds, out, error);
}

struct SelectBodyHide {
    const char* material;
    uint32_t vertices;
};

// Replaces a character-select body mesh with a nude body retargeted from the story model onto the select skeleton.
bool BuildRetargetedSelectBody(const Bytes& target, const Bytes& source, const char* const* source_materials,
                               size_t mesh_count, const uint8_t* bone_map, size_t bone_map_size,
                               uint8_t source_neck_palette, uint8_t source_head_palette, const char* old_body_material,
                               uint32_t old_body_vertices, const char* new_material, const char* source_material,
                               const char* source_texture, const char* old_texture,
                               std::initializer_list<SelectBodyHide> hides, const Bytes& skin_dds, Bytes& out,
                               std::string* error, const uint8_t* source_anchors = nullptr,
                               size_t source_anchors_size = 0, float arm_scale = 1.0f, bool feet_to_calf = false,
                               bool warp_neck = true) {
    std::vector<BoneAffine> source_palette, target_palette;
    if (!ReadGfsPalette(source, source_palette, error) || !ReadGfsPalette(target, target_palette, error))
        return false;
    std::map<uint32_t, GfsChunk> source_chunks, target_chunks;
    if (!ReadGfsChunks(source, source_chunks, error) || !ReadGfsChunks(target, target_chunks, error)) return false;
    const auto source_node = source_chunks.find(0x00010003);
    const auto target_node = target_chunks.find(0x00010003);
    if (source_node == source_chunks.end() || source_node->second.length < 16 ||
        target_node == target_chunks.end() || target_node->second.length < 16)
        return Fail(error, "character select model has no node chunk");
    const uint8_t* source_payload = source.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    MeshSpan old_body, new_material_span;
    if (!FindMeshInPayload(target_payload, target_size, old_body_material, old_body, error, old_body_vertices))
        return false;
    const size_t old_prefix = 2 + std::strlen(old_body_material) + 4;
    Bytes material_block;
    if (std::strcmp(new_material, old_body_material) == 0) {
        material_block.assign(target_payload + old_body.material, target_payload + old_body.end);
    } else {
        if (!FindMeshInPayload(target_payload, target_size, new_material, new_material_span, error)) return false;
        const size_t new_prefix = 2 + std::strlen(new_material) + 4;
        material_block.insert(material_block.end(), target_payload + new_material_span.material,
                              target_payload + new_material_span.material + new_prefix);
        if (old_body.end - old_body.material <= old_prefix) return Fail(error, "mesh material block truncated");
        material_block.insert(material_block.end(), target_payload + old_body.material + old_prefix,
                              target_payload + old_body.end);
    }
    Bytes new_mesh;
    if (!BuildRetargetedMesh(source_payload, source_size, source_materials, mesh_count, source_palette, target_palette,
                             bone_map, bone_map_size, material_block.data(), material_block.size(), new_mesh, error,
                             source_anchors, source_anchors_size, feet_to_calf, 0x8000001fu,
                             AlignsEricaLeftMune(bone_map)))
        return false;
    if (source_neck_palette < bone_map_size && source_head_palette < bone_map_size) {
        const uint8_t neck_target = bone_map[source_neck_palette];
        const uint8_t head_target = bone_map[source_head_palette];
        const uint32_t new_vertices = Be32(new_mesh.data() + 14);
        if (warp_neck) {
            if (!WarpRetargetedNeck(new_mesh, new_vertices, target_payload, target_size, old_body_material,
                                    old_body_vertices, neck_target, head_target, target_palette, error))
                return false;
        } else if (!TransferTargetNeckWeights(new_mesh, new_vertices, target_payload, target_size, old_body_material,
                                              old_body_vertices, neck_target, head_target, error)) {
            return false;
        }
    }
    ScaleRetargetedArms(new_mesh, bone_map, bone_map_size, target_palette, arm_scale);
    if (source_head_palette < bone_map_size && bone_map == kC03ToC04SelectMap &&
        bone_map_size == sizeof(kC03ToC04SelectMap))
        BlendNeckHeadWeights(new_mesh, Be32(new_mesh.data() + 14), bone_map[source_head_palette]);
    Bytes working = target;
    for (const SelectBodyHide& hide : hides) {
        if (hide.vertices ? !HideMeshWithVerticesIfPresent(working, hide.material, hide.vertices, error)
                          : !HideAllMeshesWithMaterialIfPresent(working, hide.material, error))
            return false;
    }
    Bytes replaced;
    if (!ReplaceMeshInGfs(working, old_body_material, old_body_vertices, new_mesh, replaced, error)) return false;
    size_t ref_offset = 0, ref_size = 0;
    uint32_t version = 0;
    Bytes reference;
    if (!LocateMaterialTexture(source, source_material, source_texture, ref_offset, ref_size, &reference, nullptr,
                               version, error))
        return false;
    Bytes added;
    if (!AddTextureInGfs(replaced, source_texture, skin_dds, added, error)) return false;
    return SetMaterialTextureReference(added, new_material, old_texture, reference, out, error);
}

bool BuildC05SelectModel(const Bytes& target, const Bytes& source_c02, const Bytes& skin_dds, Bytes& out,
                          std::string* error) {
    const char* source_names[] = {"body"};
    return BuildRetargetedSelectBody(target, source_c02, source_names, 1, kC02ToJohnnySelectMap,
                                     sizeof(kC02ToJohnnySelectMap), 9, 10, "body", 5400, "body", "body",
                                     "vincent_p_body001FB.dds", "johnny_t01.dds",
                                     {{"body", 0}, {"body_1", 0}, {"body_2", 0}}, skin_dds, out, error);
}

bool BuildC06SelectModel(const Bytes& target, const Bytes& source_c02, const Bytes& skin_dds, Bytes& out,
                          std::string* error) {
    const char* source_names[] = {"body"};
    return BuildRetargetedSelectBody(target, source_c02, source_names, 1, kC02ToOrlandoSelectMap,
                                     sizeof(kC02ToOrlandoSelectMap), 9, 10, "body_a", 3224, "body_a", "body",
                                     "vincent_p_body001FB.dds", "orlando_body_t01.dds",
                                     {{"body_a", 0}, {"body_b", 0}}, skin_dds, out, error);
}

bool BuildC07SelectModel(const Bytes& target, const Bytes& source_c02, const Bytes& skin_dds, Bytes& out,
                          std::string* error) {
    const char* source_names[] = {"body"};
    return BuildRetargetedSelectBody(target, source_c02, source_names, 1, kC02ToTobySelectMap,
                                     sizeof(kC02ToTobySelectMap), 9, 10, "body", 3186, "body", "body",
                                     "vincent_p_body001FB.dds", "tobi.dds", {{"ase", 0}, {"body3", 415}}, skin_dds,
                                     out, error);
}

bool BuildC08SelectModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds, Bytes& out,
                          std::string* error) {
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    return BuildRetargetedSelectBody(target, source_c03, source_names, 4, kC03ToEricaSelectMap,
                                     sizeof(kC03ToEricaSelectMap), 12, 13, "body", 7729, "body", "skin_body_aMt",
                                     "catharin_skinHD_t01FB.dds", "Erica_tex.dds",
                                     {{"body", 0}, {"epron", 0}, {"buhin", 0}, {"body:1", 0}}, skin_dds, out, error,
                                     kC03BodyAnchors, sizeof(kC03BodyAnchors), 1.90f, true);
}

bool BuildC09SelectModel(const Bytes& target, const Bytes& source_c02, const Bytes& skin_dds, Bytes& out,
                          std::string* error) {
    const char* source_names[] = {"body"};
    return BuildRetargetedSelectBody(target, source_c02, source_names, 1, kC02ToMuttonSelectMap,
                                     sizeof(kC02ToMuttonSelectMap), 9, 10, "body:1", 2418, "body:1", "body",
                                     "vincent_p_body001FB.dds", "maton_t01.dds", {{"body", 0}, {"body:1", 0}},
                                     skin_dds, out, error, nullptr, 0, 1.0f, false, false);
}

bool BuildC19SelectModel(const Bytes& target, const Bytes& source_c02, const Bytes& skin_dds, Bytes& out,
                          std::string* error) {
    const char* source_names[] = {"body"};
    if (!BuildRetargetedSelectBody(target, source_c02, source_names, 1, kC02ToJokerSelectMap,
                                   sizeof(kC02ToJokerSelectMap), 9, 10, "c0001_body_jyake2", 3781,
                                   "c0001_body_1_skin_te2", "body", "vincent_p_body001FB.dds",
                                   "c0001_t01_hand02.dds", {{"c0001_body_1_skin_te2", 0}, {"gfdDefaultMat0", 0}},
                                   skin_dds, out, error))
        return false;
    return FillTexture(out, "c0001_t01_hand02_shadow.dds", 0xFFFF, error);
}

bool BuildC03SelectModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds, Bytes& out,
                         std::string* error) {
    std::map<uint32_t, GfsChunk> target_chunks, source_chunks;
    if (!ReadGfsChunks(target, target_chunks, error) || !ReadGfsChunks(source_c03, source_chunks, error))
        return false;
    const auto target_node = target_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (target_node == target_chunks.end() || target_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Catherine select model has no node chunk");
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    const uint8_t* source_payload = source_c03.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_skin;
    if (!FindMeshInPayload(target_payload, target_size, "body_aMt", target_skin, error, 5280)) return false;
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    VertexTransform transform;
    std::vector<uint8_t> bone_map(kC03ToPuzzleMap, kC03ToPuzzleMap + sizeof(kC03ToPuzzleMap));
    RemapFeetToCalf(bone_map, 4, 16, 19, 44, 47, 50);
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 4, transform, bone_map.data(), bone_map.size(),
                           target_payload + target_skin.material, target_skin.end - target_skin.material, new_mesh,
                           error))
        return false;
    Bytes working;
    if (!ReplaceMeshInGfs(target, "body_aMt", 5280, new_mesh, working, error)) return false;
    size_t ref_offset = 0, ref_size = 0;
    uint32_t version = 0;
    Bytes reference;
    if (!LocateMaterialTexture(source_c03, "skin_body_aMt", "catharin_skinHD_t01FB.dds", ref_offset, ref_size,
                               &reference, nullptr, version, error))
        return false;
    Bytes added;
    if (!AddTextureInGfs(working, "catharin_skinHD_t01FB.dds", skin_dds, added, error)) return false;
    return SetMaterialTextureReference(added, "body_aMt", "catharin_normal_t01.dds", reference, out, error);
}

bool BuildC04SelectModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds, Bytes& out,
                         std::string* error) {
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    return BuildRetargetedSelectBody(target, source_c03, source_names, 4, kC03ToC04SelectMap,
                                     sizeof(kC03ToC04SelectMap), 12, 13, "body", 5109, "body", "skin_body_aMt",
                                     "catharin_skinHD_t01FB.dds", "lover_t01.dds", {}, skin_dds, out, error,
                                     kC03BodyAnchors, sizeof(kC03BodyAnchors), 1.0f, true, false);
}

bool BuildC20SelectModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds,
                         const Bytes& shadow_dds, Bytes& out, std::string* error) {
    std::vector<BoneAffine> source_palette, target_palette;
    if (!ReadGfsPalette(source_c03, source_palette, error) || !ReadGfsPalette(target, target_palette, error))
        return false;
    std::map<uint32_t, GfsChunk> source_chunks, target_chunks;
    if (!ReadGfsChunks(source_c03, source_chunks, error) || !ReadGfsChunks(target, target_chunks, error)) return false;
    const auto source_node = source_chunks.find(0x00010003);
    const auto target_node = target_chunks.find(0x00010003);
    if (source_node == source_chunks.end() || source_node->second.length < 16 ||
        target_node == target_chunks.end() || target_node->second.length < 16)
        return Fail(error, "Rin select model has no node chunk");
    const uint8_t* source_payload = source_c03.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    MeshSpan old_body;
    if (!FindMeshInPayload(target_payload, target_size, "rin_skin", old_body, error)) return false;
    AlignRinTorsoRotations(source_palette, target_palette, kC03ToRinSelectMap, sizeof(kC03ToRinSelectMap));
    ScaleRinCalves(source_palette, target_palette, kC03ToRinSelectMap, sizeof(kC03ToRinSelectMap));
    const std::vector<uint8_t> anchors = RinBodyAnchors();
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    Bytes new_mesh;
    if (!BuildRetargetedMesh(source_payload, source_size, source_names, 4, source_palette, target_palette,
                             kC03ToRinSelectMap, sizeof(kC03ToRinSelectMap), target_payload + old_body.material,
                             old_body.end - old_body.material, new_mesh, error, anchors.data(), anchors.size(),
                             true))
        return false;
    CleanRinTorsoWeights(new_mesh, kC03ToRinSelectMap, sizeof(kC03ToRinSelectMap));
    if (!WarpRetargetedNeck(new_mesh, Be32(new_mesh.data() + 14), target_payload, target_size, "rin_skin",
                            old_body.vertex_count, kC03ToRinSelectMap[12], kC03ToRinSelectMap[13], target_palette,
                            error, false))
        return false;
    Bytes working, replaced, reshadowed;
    if (!ReplaceMeshInGfs(target, "rin_skin", old_body.vertex_count, new_mesh, working, error)) return false;
    if (!ReplaceTextureInGfs(working, "rin_body01_t01FB.dds", skin_dds, replaced, error)) return false;
    if (!ReplaceTextureInGfs(replaced, "rin_body01_t01FB_sh.dds", shadow_dds, reshadowed, error)) return false;
    out = std::move(reshadowed);
    return StripRinClothes(out, error);
}

enum class StoryBodySource { kC03, kC02 };

struct StoryHideMesh {
    const char* material;
    uint32_t vertices;
};

struct StoryHeadPalette {
    uint8_t body_neck;
    uint8_t face_neck;
    uint8_t face_head;
};

struct StoryModelPatch {
    const char* old_material;
    uint32_t old_vertices;
    const char* const* hides;
    size_t hide_count;
    const StoryHideMesh* vertex_hides = nullptr;
    size_t vertex_hide_count = 0;
    const uint8_t* bone_map = nullptr;
    size_t bone_map_size = 0;
    StoryBodySource source = StoryBodySource::kC03;
    float arm_scale = 1.0f;
    bool warp_neck = true;
    bool feet_to_calf = false;
    bool fit_neck_envelope = false;
    bool align_neck = false;
    const StoryHeadPalette* head_palette = nullptr;
};

// Replaces the clothed body mesh of a story scene model in place, preserving its skeleton, animations, face, hair and props.
bool BuildStoryModelInPlace(const Bytes& target, const Bytes& source, const StoryModelPatch& spec,
                            const Bytes& skin_dds, const Bytes& shadow_dds, Bytes& out, std::string* error) {
    Bytes target_with_head;
    const Bytes* effective_target = &target;
    std::vector<uint8_t> active_map;
    if (spec.head_palette) {
        if (!spec.bone_map || spec.bone_map_size == 0) return Fail(error, "story bone map too short");
        uint8_t head_palette = 0;
        if (!AppendGfsBodyHeadPalette(target, spec.head_palette->body_neck, spec.head_palette->face_neck,
                                      spec.head_palette->face_head, target_with_head, head_palette, error))
            return false;
        effective_target = &target_with_head;
        active_map.assign(spec.bone_map, spec.bone_map + spec.bone_map_size);
        const uint8_t head_source = spec.source == StoryBodySource::kC03 ? 13 : 10;
        if (active_map.size() <= head_source) return Fail(error, "story bone map too short");
        active_map[head_source] = head_palette;
    }
    const uint8_t* bone_map = active_map.empty() ? spec.bone_map : active_map.data();
    const size_t bone_map_size = active_map.empty() ? spec.bone_map_size : active_map.size();
    std::vector<BoneAffine> source_palette, target_palette;
    if (!ReadGfsPalette(source, source_palette, error) ||
        !ReadGfsPalette(*effective_target, target_palette, error))
        return false;
    std::map<uint32_t, GfsChunk> source_chunks, target_chunks;
    if (!ReadGfsChunks(source, source_chunks, error) ||
        !ReadGfsChunks(*effective_target, target_chunks, error))
        return false;
    const auto source_node = source_chunks.find(0x00010003);
    const auto target_node = target_chunks.find(0x00010003);
    if (source_node == source_chunks.end() || source_node->second.length < 16 ||
        target_node == target_chunks.end() || target_node->second.length < 16)
        return Fail(error, "story model has no node chunk");
    const uint8_t* source_payload = source.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    const uint8_t* target_payload = effective_target->data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    MeshSpan target_body;
    if (!FindMeshInPayload(target_payload, target_size, spec.old_material, target_body, error, spec.old_vertices))
        return false;
    const char* c03_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    const char* c02_names[] = {"body"};
    const char* const* source_names = spec.source == StoryBodySource::kC03 ? c03_names : c02_names;
    const size_t source_count = spec.source == StoryBodySource::kC03 ? 4 : 1;
    const uint8_t* anchors = spec.source == StoryBodySource::kC03 ? kC03BodyAnchors : nullptr;
    size_t anchors_size = spec.source == StoryBodySource::kC03 ? sizeof(kC03BodyAnchors) : 0;
    if (spec.bone_map == kC03ToC03Story00Map && spec.bone_map_size == sizeof(kC03ToC03Story00Map)) {
        anchors = kC03Story00Anchors;
        anchors_size = sizeof(kC03Story00Anchors);
    } else if (spec.bone_map == kC03ToC03Story04Map && spec.bone_map_size == sizeof(kC03ToC03Story04Map)) {
        anchors = nullptr;
        anchors_size = 0;
    }
    const uint32_t target_flags = Be32(target_payload + target_body.start);
    const int uniform_source_bone =
        spec.source == StoryBodySource::kC02 && spec.bone_map == kC02ToC02StoryMap &&
                spec.bone_map_size == sizeof(kC02ToC02StoryMap)
            ? int(kC02StoryBindBone)
            : -1;
    Bytes new_mesh;
    if (!BuildRetargetedMesh(source_payload, source_size, source_names, source_count, source_palette, target_palette,
                             bone_map, bone_map_size, target_payload + target_body.material,
                             target_body.end - target_body.material, new_mesh, error, anchors, anchors_size,
                             spec.feet_to_calf, target_flags, AlignsEricaLeftMune(spec.bone_map),
                             uniform_source_bone))
        return false;
    const uint8_t neck_source = spec.source == StoryBodySource::kC03 ? 12 : 9;
    const uint8_t head_source = spec.source == StoryBodySource::kC03 ? 13 : 10;
    const uint32_t new_vertices = Be32(new_mesh.data() + 14);
    if (bone_map_size > neck_source && bone_map_size > head_source) {
        const uint8_t neck_target = bone_map[neck_source];
        const uint8_t head_target = bone_map[head_source];
        if (spec.warp_neck) {
            // Johnny's suit body mesh ends at the shirt collar; his hidden skin mesh has the neck that fits the head.
            const bool hidden_skin_neck =
                spec.bone_map == kC02ToC05StoryMap && spec.bone_map_size == sizeof(kC02ToC05StoryMap);
            const bool upper_neck_only = spec.source == StoryBodySource::kC02 &&
                                         spec.bone_map == kC02ToC07StoryMap &&
                                         spec.bone_map_size == sizeof(kC02ToC07StoryMap);
            const char* neck_material = hidden_skin_neck ? "body hada" : spec.old_material;
            const uint32_t neck_vertices = hidden_skin_neck ? 3117u : spec.old_vertices;
            if (!WarpRetargetedNeck(new_mesh, new_vertices, target_payload, target_size, neck_material, neck_vertices,
                                    neck_target, head_target, target_palette, error, true, spec.fit_neck_envelope,
                                    spec.align_neck, upper_neck_only))
                return false;
        } else if (spec.source == StoryBodySource::kC02) {
            if (!TransferTargetNeckWeights(new_mesh, new_vertices, target_payload, target_size, spec.old_material,
                                           spec.old_vertices, neck_target, head_target, error))
                return false;
            if (IsMuttonBoneMap(spec.bone_map))
                FitMuttonBodyAndNeck(new_mesh, new_vertices, target_payload, target_size, target_palette, neck_target,
                                     head_target);
        } else if (spec.source == StoryBodySource::kC03 &&
                   (spec.bone_map == kC04ToC04Story00Map || spec.bone_map == kC03ToC04ErglassMap)) {
            if (!FitKatherineNeckSeam(new_mesh, new_vertices, target_payload, target_size, spec.old_material,
                                      spec.old_vertices, neck_target, head_target, error))
                return false;
        }
    }
    if (spec.arm_scale > 0.0f && std::fabs(spec.arm_scale - 1.0f) > 1e-4f)
        ScaleRetargetedArms(new_mesh, bone_map, bone_map_size, target_palette, spec.arm_scale);
    if (bone_map && bone_map_size > head_source &&
        (spec.head_palette != nullptr || spec.bone_map == kC04ToC04Story00Map ||
         spec.bone_map == kC03ToC04ErglassMap))
        BlendNeckHeadWeights(new_mesh, new_vertices, bone_map[head_source]);
    Bytes working = *effective_target;
    for (size_t i = 0; i < spec.hide_count; ++i) {
        if (!HideAllMeshesWithMaterialIfPresent(working, spec.hides[i], error)) return false;
    }
    for (size_t i = 0; i < spec.vertex_hide_count; ++i) {
        if (!HideMeshWithVerticesIfPresent(working, spec.vertex_hides[i].material, spec.vertex_hides[i].vertices,
                                           error))
            return false;
    }
    Bytes replaced;
    if (!ReplaceMeshInGfs(working, spec.old_material, spec.old_vertices, new_mesh, replaced, error)) return false;
    const char* source_material = spec.source == StoryBodySource::kC03 ? "skin_body_aMt" : "body";
    return ApplySkinTextures(replaced, spec.old_material, source, source_material, skin_dds, shadow_dds, out,
                             error, IsMuttonBoneMap(spec.bone_map));
}

// The long-haired title woman (m091_005) has a coat merged into her body mesh; replace it with the nude c03 body on
// her skeleton and textures.
bool BuildTitle005Model(const Bytes& title, const Bytes& source_c03, const Bytes& skin_dds, const Bytes& shadow_dds,
                        Bytes& out, std::string* error) {
    const StoryModelPatch patch{"body", 5290, nullptr, 0, nullptr, 0, kC04ToC04Story00Map,
                                sizeof(kC04ToC04Story00Map), StoryBodySource::kC03, 1.0f, false, true};
    return BuildStoryModelInPlace(title, source_c03, patch, skin_dds, shadow_dds, out, error);
}

// Clears the baked toon shadow map on Vincent's body so the nude skin keeps its colour in shaded scenes.
bool FlattenVincentShadow(Bytes& gfs, std::string* error) {
    size_t offset = 0, size = 0;
    std::string why;
    if (!FindTextureData(gfs, "vincent_p_body001FB_sh.dds", offset, size, &why)) return true;
    return FillTexture(gfs, "vincent_p_body001FB_sh.dds", 0xFFFF, error);
}

// Removes the separate boxer meshes of Vincent's shirtless story models and adds genitals to their body mesh.
bool BuildC02ShirtlessModel(Bytes& gfs, std::string* error) {
    if (!HideMeshesIfPresent(gfs, {"pant", "pant2", "vinc_body_line", "vinc_body_line_1"}, error)) return false;
    if (!CleanVincentModelTextures(gfs, error) || !FlattenVincentShadow(gfs, error)) return false;
    return AppendVincentGenitals(gfs, "body", error);
}

// Vincent's loading-screen model carries the boxers as separate texture islands inside its body mesh; drops those
// islands, hides the boxer lining and appends the nude model's genital mesh while keeping its posed rig and motion.
bool BuildLoadingVincentModel(Bytes& gfs, std::string* error) {
    constexpr uint32_t kBodyVertices = 3263;
    std::map<uint32_t, GfsChunk> chunks;
    if (!ReadGfsChunks(gfs, chunks, error)) return false;
    const auto node = chunks.find(0x00010003);
    if (node == chunks.end() || node->second.length < 16) return Fail(error, "loading model has no node chunk");
    const uint8_t* payload = gfs.data() + node->second.offset + 16;
    const size_t payload_size = node->second.length - 16;
    MeshSpan body;
    if (!FindMeshInPayload(payload, payload_size, "body", body, error, kBodyVertices)) return false;
    if (body.triangle_count == 0) return Fail(error, "loading body has no triangles");
    std::vector<uint32_t> triangles(size_t(body.triangle_count) * 3);
    for (uint32_t i = 0; i < body.triangle_count * 3; ++i) {
        const uint32_t index = Be16(payload + body.indices + size_t(i) * 2);
        if (index >= body.vertex_count) return Fail(error, "loading body index out of range");
        triangles[i] = index;
    }
    std::vector<uint32_t> parent(body.vertex_count);
    for (uint32_t i = 0; i < body.vertex_count; ++i) parent[i] = i;
    const auto find_root = [&](uint32_t v) {
        while (parent[v] != v) {
            parent[v] = parent[parent[v]];
            v = parent[v];
        }
        return v;
    };
    for (size_t t = 0; t < triangles.size(); t += 3) {
        const uint32_t root = find_root(triangles[t]);
        for (size_t k = 1; k < 3; ++k) {
            const uint32_t other = find_root(triangles[t + k]);
            if (other != root) parent[other] = root;
        }
    }
    std::vector<uint8_t> boxer_component(body.vertex_count, 1);
    for (uint32_t v = 0; v < body.vertex_count; ++v) {
        const uint8_t* vertex = payload + body.vertices + size_t(v) * 52;
        const float x = BeFloat(vertex), y = BeFloat(vertex + 4), z = BeFloat(vertex + 8);
        const float u = BeFloat(vertex + 24), w = BeFloat(vertex + 28);
        const bool boxer_uv = (u >= 0.15f && u <= 0.42f && w >= 0.46f && w <= 0.625f) ||
                              (u >= 0.45f && u <= 0.54f && w >= 0.62f && w <= 0.69f);
        if (x <= -18.5f || x >= 18.5f || y <= -12.0f || y >= 15.0f || z <= -37.0f || z >= -8.5f || !boxer_uv)
            boxer_component[find_root(v)] = 0;
    }
    std::vector<uint32_t> kept;
    kept.reserve(triangles.size());
    uint32_t removed = 0;
    for (size_t t = 0; t < triangles.size(); t += 3) {
        if (boxer_component[find_root(triangles[t])]) {
            ++removed;
            continue;
        }
        kept.push_back(triangles[t]);
        kept.push_back(triangles[t + 1]);
        kept.push_back(triangles[t + 2]);
    }
    if (removed == 0 || kept.empty()) return Fail(error, "loading boxers not found");
    std::vector<uint8_t> used(body.vertex_count, 0);
    for (const uint32_t index : kept) used[index] = 1;
    std::vector<uint16_t> remap(body.vertex_count, 0);
    uint32_t kept_vertices = 0;
    for (uint32_t v = 0; v < body.vertex_count; ++v) {
        if (used[v]) remap[v] = uint16_t(kept_vertices++);
    }
    if (kept_vertices > 0xFFFF) return Fail(error, "loading body vertex limit exceeded");
    const uint32_t kept_triangles = uint32_t(kept.size() / 3);
    Bytes mesh;
    mesh.reserve(22 + size_t(kept_vertices) * 52 + kept.size() * 2 + (body.end - body.material));
    mesh.insert(mesh.end(), payload + body.start, payload + body.start + 22);
    for (int i = 0; i < 4; ++i) {
        mesh[8 + size_t(i)] = uint8_t(kept_triangles >> (24 - 8 * i));
        mesh[14 + size_t(i)] = uint8_t(kept_vertices >> (24 - 8 * i));
    }
    for (uint32_t v = 0; v < body.vertex_count; ++v) {
        if (!used[v]) continue;
        const uint8_t* vertex = payload + body.vertices + size_t(v) * 52;
        mesh.insert(mesh.end(), vertex, vertex + 52);
    }
    for (const uint32_t index : kept) {
        const uint16_t value = remap[index];
        mesh.push_back(uint8_t(value >> 8));
        mesh.push_back(uint8_t(value));
    }
    mesh.insert(mesh.end(), payload + body.material, payload + body.end);
    Bytes working;
    if (!ReplaceMeshInGfs(gfs, "body", kBodyVertices, mesh, working, error)) return false;
    gfs = std::move(working);
    if (!HideMeshInGfs(gfs, "body_ura", error)) return false;
    return AppendVincentGenitals(gfs, "body", error);
}

// Replaces the static clothed body of Vincent's bar counter model with the clean nude source body (same bind space),
// keeping its skeleton, props and textures.
bool BuildC02StaticModel(const Bytes& target, const Bytes& source_c02, const Bytes& skin_dds,
                         const Bytes& shadow_dds, Bytes& out, std::string* error) {
    std::map<uint32_t, GfsChunk> source_chunks, target_chunks;
    if (!ReadGfsChunks(source_c02, source_chunks, error) || !ReadGfsChunks(target, target_chunks, error))
        return false;
    const auto source_node = source_chunks.find(0x00010003);
    const auto target_node = target_chunks.find(0x00010003);
    if (source_node == source_chunks.end() || source_node->second.length < 16 ||
        target_node == target_chunks.end() || target_node->second.length < 16)
        return Fail(error, "Vincent static model has no node chunk");
    const uint8_t* source_payload = source_c02.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    MeshSpan source_body, target_body;
    if (!FindMeshInPayload(source_payload, source_size, "body", source_body, error) ||
        !FindMeshInPayload(target_payload, target_size, "body2", target_body, error, 2114))
        return false;
    Bytes new_mesh;
    new_mesh.reserve(source_body.material - source_body.start + target_body.end - target_body.material);
    new_mesh.insert(new_mesh.end(), source_payload + source_body.start, source_payload + source_body.material);
    new_mesh.insert(new_mesh.end(), target_payload + target_body.material, target_payload + target_body.end);
    Bytes working;
    if (!ReplaceMeshInGfs(target, "body2", 2114, new_mesh, working, error)) return false;
    if (!HideMeshesIfPresent(working, {"body", "body3"}, error)) return false;
    if (!ApplySkinTextures(working, "body2", source_c02, "body", skin_dds, shadow_dds, out, error)) return false;
    return CopyMaterialAttribute8(out, "body2", source_c02, "body", error);
}

bool BuildC03PuzzleModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds, Bytes& out,
                         std::string* error) {
    std::map<uint32_t, GfsChunk> target_chunks, source_chunks;
    if (!ReadGfsChunks(target, target_chunks, error) || !ReadGfsChunks(source_c03, source_chunks, error))
        return false;
    const auto target_node = target_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (target_node == target_chunks.end() || target_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Catherine puzzle model has no node chunk");
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    const uint8_t* source_payload = source_c03.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_skin;
    if (!FindMeshInPayload(target_payload, target_size, "body_skin", target_skin, error)) return false;
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    VertexTransform transform;
    std::vector<uint8_t> bone_map(kC03ToPuzzleMap, kC03ToPuzzleMap + sizeof(kC03ToPuzzleMap));
    RemapFeetToCalf(bone_map, 4, 16, 19, 44, 47, 50);
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 4, transform, bone_map.data(), bone_map.size(),
                           target_payload + target_skin.material, target_skin.end - target_skin.material, new_mesh,
                           error))
        return false;
    Bytes working;
    if (!ReplaceMeshInGfs(target, "body_skin", new_mesh, working, error)) return false;
    return ReplaceTextureInGfs(working, "catharin_body01_t30FB.dds", skin_dds, out, error);
}

bool BuildC04PuzzleModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds, const Bytes& shadow_dds,
                         Bytes& out, std::string* error) {
    std::vector<BoneAffine> source_palette, target_palette;
    if (!ReadGfsPalette(source_c03, source_palette, error) || !ReadGfsPalette(target, target_palette, error))
        return false;
    std::map<uint32_t, GfsChunk> target_chunks, source_chunks;
    if (!ReadGfsChunks(target, target_chunks, error) || !ReadGfsChunks(source_c03, source_chunks, error)) return false;
    const auto target_node = target_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (target_node == target_chunks.end() || target_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Katherine puzzle model has no node chunk");
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    const uint8_t* source_payload = source_c03.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_skin;
    if (!FindMeshInPayload(target_payload, target_size, "skin", target_skin, error, 3251)) return false;
    const char* source_names[] = {"skin_body_aMt", "skin_body_dMt", "skin_body_cMt", "skin_body_bMt"};
    Bytes new_mesh;
    if (!BuildRetargetedMesh(source_payload, source_size, source_names, 4, source_palette, target_palette,
                             kC04ToC04Story00Map, sizeof(kC04ToC04Story00Map),
                             target_payload + target_skin.material, target_skin.end - target_skin.material, new_mesh,
                             error, kC03BodyAnchors, sizeof(kC03BodyAnchors), true))
        return false;
    const uint32_t new_vertices = Be32(new_mesh.data() + 14);
    if (!FitKatherineNeckSeam(new_mesh, new_vertices, target_payload, target_size, "skin", 3251,
                              kC04ToC04Story00Map[12], kC04ToC04Story00Map[13], error))
        return false;
    BlendNeckHeadWeights(new_mesh, new_vertices, kC04ToC04Story00Map[13]);
    Bytes working;
    if (!ReplaceMeshInGfs(target, "skin", 3251, new_mesh, working, error)) return false;
    return ApplySkinTextures(working, "skin", source_c03, "skin_body_aMt", skin_dds, shadow_dds, out, error);
}

bool BuildC20PuzzleModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds, Bytes& out,
                         std::string* error) {
    std::vector<uint8_t> bone_map(kC03ToRinPuzzleMap, kC03ToRinPuzzleMap + sizeof(kC03ToRinPuzzleMap));
    RemapFeetToCalf(bone_map, 4, 16, 19, 44, 47, 50);
    Bytes new_mesh;
    if (!BuildScaledRinBody(target, source_c03, bone_map.data(), bone_map.size(), new_mesh, error)) return false;
    Bytes working, replaced;
    if (!ReplaceMeshInGfs(target, "rin_skin", new_mesh, working, error)) return false;
    if (!ReplaceTextureInGfs(working, "rin_body01_t01FB.dds", skin_dds, replaced, error)) return false;
    if (!FillTexture(replaced, "rin_body01_t01FB_sh.dds", 0xFFFF, error)) return false;
    out = std::move(replaced);
    return StripRinClothes(out, error);
}

bool MaterialTextureReference(const Bytes& gfs, const char* material, const char* texture, Bytes& out,
                              std::string* error) {
    size_t offset = 0, size = 0;
    uint32_t version = 0;
    return LocateMaterialTexture(gfs, material, texture, offset, size, &out, nullptr, version, error);
}

bool ReplaceVincentBodyMesh(const Bytes& target, const Bytes& source_c02, const char* material,
                            uint32_t target_vertices, const uint8_t* bone_map, size_t bone_map_size, Bytes& out,
                            std::string* error) {
    std::map<uint32_t, GfsChunk> target_chunks, source_chunks;
    if (!ReadGfsChunks(target, target_chunks, error) || !ReadGfsChunks(source_c02, source_chunks, error))
        return false;
    const auto target_node = target_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (target_node == target_chunks.end() || target_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Vincent model has no node chunk");
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    const uint8_t* source_payload = source_c02.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_body;
    if (!FindMeshInPayload(target_payload, target_size, material, target_body, error, target_vertices)) return false;
    const char* source_names[] = {"body"};
    VertexTransform transform;
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 1, transform, bone_map, bone_map_size,
                           target_payload + target_body.material, target_body.end - target_body.material, new_mesh,
                           error))
        return false;
    return ReplaceMeshInGfs(target, material, target_vertices, new_mesh, out, error);
}

// Replaces the merged body-and-boxers mesh of the title model with the plain body and its skin and shadow maps.
bool BuildTitle002Model(const Bytes& title, const Bytes& source_c02, Bytes& out, std::string* error) {
    Bytes working;
    if (!ReplaceVincentBodyMesh(title, source_c02, "pant", 3098, kC02ToTitleMap, sizeof(kC02ToTitleMap), working,
                                error))
        return false;
    if (!HideMeshes(working, {"pant2", "vinc_body_line_1"}, error)) return false;
    Bytes skin, shadow, shadow_full;
    std::vector<uint8_t> body_mask;
    uint32_t mask_width = 0, mask_height = 0;
    if (!ExtractTextureDds(source_c02, "vincent_p_body001FB.dds", skin, error) ||
        !ExtractTextureDds(source_c02, "vincent_p_body001FB_sh.dds", shadow, error) ||
        !CleanVincentBodyTexture(skin, error, &body_mask, &mask_width, &mask_height) ||
        !CleanVincentShadowTexture(shadow, body_mask.data(), mask_width, mask_height, error) ||
        !MakeFullMipDxt1Dds(shadow, shadow_full, error))
        return false;
    Bytes color_full;
    if (!MakeFullMipDxt1Dds(skin, color_full, error)) return false;
    Bytes gray_full = color_full;
    if (!GrayscaleDxt1(gray_full.data(), gray_full.size(), error)) return false;
    Bytes replaced, recolored, reshadowed;
    if (!ReplaceTextureInGfs(working, "vin_body01FB_title.dds", gray_full, replaced, error) ||
        !ReplaceTextureInGfs(replaced, "vin_body01FB_title_c.dds", color_full, recolored, error) ||
        !ReplaceTextureInGfs(recolored, "vin_body01FB_title_sh.dds", shadow_full, reshadowed, error))
        return false;
    out = std::move(reshadowed);
    return true;
}

// Replaces the merged body, shirt and boxers of the cutscene model with the plain body and its skin maps.
bool BuildC02SpecialModel(const Bytes& target, const Bytes& source_c02, Bytes& out, std::string* error) {
    Bytes working;
    if (!ReplaceVincentBodyMesh(target, source_c02, "body", 3121, kC02ToSpecialMap, sizeof(kC02ToSpecialMap),
                                working, error))
        return false;
    if (!HideMeshes(working, {"body2", "vinc_s_line_1:1", "vinc_s_line:1"}, error)) return false;
    Bytes skin, shadow, skin_ref, shadow_ref;
    if (!ExtractTextureDds(source_c02, "vincent_p_body001FB.dds", skin, error) ||
        !ExtractTextureDds(source_c02, "vincent_p_body001FB_sh.dds", shadow, error) ||
        !MaterialTextureReference(source_c02, "body", "vincent_p_body001FB.dds", skin_ref, error) ||
        !MaterialTextureReference(source_c02, "body", "vincent_p_body001FB_sh.dds", shadow_ref, error))
        return false;
    Bytes added;
    if (!AddTextureInGfs(working, "vincent_p_body001FB.dds", skin, added, error)) return false;
    Bytes added_shadow;
    if (!AddTextureInGfs(added, "vincent_p_body001FB_sh.dds", shadow, added_shadow, error)) return false;
    Bytes replaced;
    if (!SetMaterialTextureReference(added_shadow, "body", "vincent_f_011.dds", skin_ref, replaced, error))
        return false;
    return SetMaterialTextureReference(replaced, "body", "vincent_f_011_sh.dds", shadow_ref, out, error);
}

// Replaces Vincent's character-select body with the plain body and its skin maps.
bool BuildC02SelectModel(const Bytes& target, const Bytes& source_c02, bool sheep, Bytes& out, std::string* error) {
    Bytes working, skin, shadow, skin_ref, shadow_ref;
    if (!ExtractTextureDds(source_c02, "vincent_p_body001FB.dds", skin, error) ||
        !MaterialTextureReference(source_c02, "body", "vincent_p_body001FB.dds", skin_ref, error))
        return false;
    if (sheep) {
        if (!ReplaceVincentBodyMesh(target, source_c02, "body2_GFD", 3066, kC02ToSheepMap, sizeof(kC02ToSheepMap),
                                    working, error) ||
            !HideMeshes(working, {"body_GFD"}, error))
            return false;
        Bytes added;
        if (!AddTextureInGfs(working, "vincent_p_body001FB.dds", skin, added, error)) return false;
        return SetMaterialTextureReference(added, "body2_GFD", "vincent_p_001.dds", skin_ref, out, error);
    }
    if (!ReplaceVincentBodyMesh(target, source_c02, "body", 3108, kC02ToSelectMap, sizeof(kC02ToSelectMap), working,
                                error) ||
        !HideMeshes(working, {"body2"}, error) ||
        !ExtractTextureDds(source_c02, "vincent_p_body001FB_sh.dds", shadow, error) ||
        !MaterialTextureReference(source_c02, "body", "vincent_p_body001FB_sh.dds", shadow_ref, error))
        return false;
    Bytes added;
    if (!AddTextureInGfs(working, "vincent_p_body001FB.dds", skin, added, error)) return false;
    Bytes added_shadow;
    if (!AddTextureInGfs(added, "vincent_p_body001FB_sh.dds", shadow, added_shadow, error)) return false;
    Bytes replaced;
    if (!SetMaterialTextureReference(added_shadow, "body", "vincent_f_031.dds", skin_ref, replaced, error))
        return false;
    return SetMaterialTextureReference(replaced, "body", "vincent_f_031_sh.dds", shadow_ref, out, error);
}

bool BuildC02PuzzleModel(const Bytes& target, const Bytes& source_c02, bool normal, Bytes& out, std::string* error) {
    Bytes skin, shadow;
    if (!ExtractTextureDds(source_c02, "vincent_p_body001FB.dds", skin, error) ||
        !ExtractTextureDds(source_c02, "vincent_p_body001FB_sh.dds", shadow, error))
        return false;
    if (!normal) {
        Bytes working;
        if (!ReplaceVincentBodyMesh(target, source_c02, "pant", 3269, kC02ToPuzzleMap, sizeof(kC02ToPuzzleMap),
                                    working, error) ||
            !HideMeshes(working, {"vinc_body_line", "vinc_body_line_1"}, error))
            return false;
        Bytes replaced;
        if (!ReplaceTextureInGfs(working, "vincent_p_body030FB.dds", skin, replaced, error)) return false;
        return ReplaceTextureInGfs(replaced, "vincent_p_body030FB_sh.dds", shadow, out, error);
    }
    Bytes working;
    if (!ReplaceVincentBodyMesh(target, source_c02, "body", 3108, kC02ToSelectMap, sizeof(kC02ToSelectMap), working,
                                error) ||
        !HideMeshes(working, {"body2", "vinc_s_line_1:1", "vinc_s_line:1"}, error))
        return false;
    Bytes skin_ref, shadow_ref;
    if (!MaterialTextureReference(source_c02, "body", "vincent_p_body001FB.dds", skin_ref, error) ||
        !MaterialTextureReference(source_c02, "body", "vincent_p_body001FB_sh.dds", shadow_ref, error))
        return false;
    Bytes added;
    if (!AddTextureInGfs(working, "vincent_p_body001FB.dds", skin, added, error)) return false;
    Bytes added_shadow;
    if (!AddTextureInGfs(added, "vincent_p_body001FB_sh.dds", shadow, added_shadow, error)) return false;
    Bytes replaced;
    if (!SetMaterialTextureReference(added_shadow, "body", "vincent_f_031.dds", skin_ref, replaced, error))
        return false;
    return SetMaterialTextureReference(replaced, "body", "vincent_f_031_sh.dds", shadow_ref, out, error);
}

// Fills texture `name` of a GFS ModelPack (TextureDictionary chunk 0x000100FC).
bool FillTexture(Bytes& gfs, const char* texture_name, uint16_t color, std::string* error) {
    if (gfs.size() < 16 || std::memcmp(gfs.data(), "GFS0", 4) != 0) return Fail(error, "not a GFS model");
    if (Be32(gfs.data() + 8) != 1) return Fail(error, "not a GFS ModelPack");
    size_t at = 16;
    bool found = false;
    while (at + 16 < gfs.size()) {
        const uint32_t type = Be32(gfs.data() + at + 4);
        const uint64_t length = Be32(gfs.data() + at + 8);
        if (length < 16 || length > gfs.size() - at) return Fail(error, "GFS chunk out of range");
        const size_t data = at + 16, data_size = size_t(length) - 16;
        if (type == 0x000100FC) {
            if (data_size < 4) return Fail(error, "texture table truncated");
            const uint32_t count = Be32(gfs.data() + data);
            size_t pos = data + 4;
            const size_t end = data + data_size;
            if (count > 4096) return Fail(error, "texture table too large");
            for (uint32_t i = 0; i < count; ++i) {
                if (pos > end || end - pos < 2) return Fail(error, "texture entry truncated");
                const size_t name_len = Be16(gfs.data() + pos);
                pos += 2;
                if (name_len > 255 || pos > end || end - pos < name_len + 6) {
                    return Fail(error, "texture entry out of range");
                }
                const std::string name(reinterpret_cast<const char*>(gfs.data() + pos), name_len);
                pos += name_len;
                const uint16_t format = Be16(gfs.data() + pos);
                pos += 2;
                const size_t size = Be32(gfs.data() + pos);
                pos += 4;
                if (size > end - pos || end - pos - size < 4) return Fail(error, "texture data out of range");
                if (name == texture_name) {
                    if (format != 1) return Fail(error, name + ": texture is not DDS");
                    if (!FillDds(gfs, pos, size, color, error)) return false;
                    found = true;
                }
                pos += size + 4;
            }
        }
        at += size_t(length);
    }
    if (!found) return Fail(error, std::string("texture ") + texture_name + " not found");
    return true;
}

bool ReadEntry(const prompts::CpkArchive& archive, const std::string& path, Bytes& out, std::string* error) {
    const prompts::CpkEntry* entry = archive.Find(path);
    if (!entry) return Fail(error, "no " + path);
    std::optional<Bytes> data = archive.Read(*entry, kMaxEntry, error);
    if (!data) return false;
    out = std::move(*data);
    return true;
}

// Parses character/MM/cMM_NN.gfs; returns the character number or -1.
int CharacterModel(const std::string& lower, int* outfit) {
    if (lower.size() < 22 || lower.compare(0, 10, "character/") != 0 || lower[12] != '/') return -1;
    if (!std::isdigit(static_cast<unsigned char>(lower[10])) || !std::isdigit(static_cast<unsigned char>(lower[11])))
        return -1;
    const int directory = (lower[10] - '0') * 10 + (lower[11] - '0');
    const std::string_view name(lower.data() + 13, lower.size() - 13);
    if (name.size() != 10 || name[0] != 'c' || name[3] != '_' || name.compare(6, 4, ".gfs") != 0) return -1;
    for (const size_t at : {size_t(1), size_t(2), size_t(4), size_t(5)}) {
        if (!std::isdigit(static_cast<unsigned char>(name[at]))) return -1;
    }
    const int character = (name[1] - '0') * 10 + (name[2] - '0');
    if (character != directory) return -1;
    *outfit = (name[4] - '0') * 10 + (name[5] - '0');
    return character;
}

constexpr uint16_t kWhite = 0xFFFF;
constexpr float kJohnnyGain[3] = {1.0f, 1.02f, 1.03f};
constexpr float kOrlandoGain[3] = {1.025f, 1.025f, 1.03f};
constexpr float kTobyGain[3] = {1.01f, 1.02f, 1.05f};
constexpr float kJokerGain[3] = {1.18f, 1.22f, 1.26f};

enum class StorySkin { kCatherine, kErica, kKatherine, kVincent, kJohnny, kOrlando, kToby, kMutton };

const char* const kHide03_00[] = {"body_aMt", "body_bMt", "body_lace", "body_outlineMt"};
const char* const kHide03_04[] = {"skin_body_bMt", "skin_body_bMt_1", "shirtMt", "shirt_outlineMt",
                                  "catherine_outlineMt"};
const char* const kHide04_00[] = {"body_1", "body_3", "body_4", "body_outline"};
const char* const kHide04_10[] = {"body_1", "body_2", "body_3", "body_4"};
const char* const kHide05[] = {"body hada", "body ura", "body_outline hada", "body_outline", "body_outline2"};
const char* const kHide06[] = {"body_b_1", "body_c", "body_a", "body_b", "body_a:1", "body_b:1",
                               "orlando_body_outline", "orlando_hat_outline"};
const char* const kHide07[] = {"body2", "tobi_bodyline2"};
const char* const kHide08_00[] = {"epron", "buhin", "body_outline", "body_obj"};
const char* const kHide08Waitress[] = {"epron", "epron:1", "buhin"};
const StoryHideMesh kHide08WaitressVertices[] = {{"body:1", 2304}, {"outline", 8709}, {"outline", 3923},
                                                {"body", 24},  {"body", 125}};
const char* const kHide09Cloth[] = {"body_outline", "cloth", "ring"};
const char* const kHide09[] = {"body_outline", "ring"};
const StoryHeadPalette kC04Story10HeadPalette{47, 1, 0};
const char* const kHide02Body[] = {"body_2", "vinc_body_line", "vinc_body_line_1"};
const char* const kHide02Body2[] = {"pant", "pant ura", "vinc_s_line_1_1_1"};
const char* const kHide02Bandage[] = {"pant", "pant ura", "houtai", "vinc_s_line_1_1_1"};

struct StoryRecipe {
    const char* path;
    StoryModelPatch patch;
    StorySkin skin;
};

const StoryRecipe kStoryRecipes[] = {
    {"character/03/c03_00.gfs",
     {"body_skin", 5280, kHide03_00, 4, nullptr, 0, kC03ToC03Story00Map, sizeof(kC03ToC03Story00Map),
      StoryBodySource::kC03, 1.0f, false},
     StorySkin::kCatherine},
    {"character/03/c03_04.gfs",
     {"skin_body_aMt", 9828, kHide03_04, 5, nullptr, 0, kC03ToC03Story04Map, sizeof(kC03ToC03Story04Map),
      StoryBodySource::kC03, 1.0f, false},
     StorySkin::kCatherine},
    {"character/04/c04_00.gfs",
     {"body", 4813, kHide04_00, 4, nullptr, 0, kC04ToC04Story00Map, sizeof(kC04ToC04Story00Map),
      StoryBodySource::kC03, 1.0f, false, true},
     StorySkin::kKatherine},
    // Fit c04_10's vertical opening; the appended body-space head entry lets the upper neck follow Bip01 Head.
    {"character/04/c04_10.gfs",
     {"body", 4869, kHide04_10, 4, nullptr, 0, kC04ToC04Story10Map, sizeof(kC04ToC04Story10Map),
      StoryBodySource::kC03, 1.0f, true, true, true, false, &kC04Story10HeadPalette},
     StorySkin::kKatherine},
    {"character/05/c05_00.gfs",
     {"body", 2283, kHide05, 5, nullptr, 0, kC02ToC05StoryMap, sizeof(kC02ToC05StoryMap), StoryBodySource::kC02,
      1.0f, true},
     StorySkin::kJohnny},
    {"character/05/c05_06.gfs",
     {"body", 2283, kHide05, 5, nullptr, 0, kC02ToC05StoryMap, sizeof(kC02ToC05StoryMap), StoryBodySource::kC02,
      1.0f, true},
     StorySkin::kJohnny},
    // The original neck's collar helpers have sparse slice bounds that fold the retargeted neck.
    {"character/06/c06_00.gfs",
     {"body_a_1", 3322, kHide06, 8, nullptr, 0, kC02ToC06StoryMap, sizeof(kC02ToC06StoryMap), StoryBodySource::kC02,
      1.0f, true, false, false, true},
     StorySkin::kOrlando},
    {"character/06/c06_06.gfs",
     {"body_a_1", 3322, kHide06, 8, nullptr, 0, kC02ToC06StoryMap, sizeof(kC02ToC06StoryMap), StoryBodySource::kC02,
      1.0f, true, false, false, true},
     StorySkin::kOrlando},
    // Toby's uniform collar covers the lower back of his neck; warp only against its complete upper cylinder.
    {"character/07/c07_00.gfs",
     {"body", 3187, kHide07, 2, nullptr, 0, kC02ToC07StoryMap, sizeof(kC02ToC07StoryMap), StoryBodySource::kC02,
      1.0f, true},
     StorySkin::kToby},
    {"character/07/c07_04.gfs",
     {"body", 3187, kHide07, 2, nullptr, 0, kC02ToC07StoryMap, sizeof(kC02ToC07StoryMap), StoryBodySource::kC02,
      1.0f, true},
     StorySkin::kToby},
    {"character/08/c08_00.gfs",
     {"body", 7699, kHide08_00, 4, nullptr, 0, kC03ToC08StoryMap, sizeof(kC03ToC08StoryMap), StoryBodySource::kC03,
      1.65f, true},
     StorySkin::kErica},
    {"character/08/c08_02.gfs",
     {"body:1", 5501, kHide08Waitress, 3, kHide08WaitressVertices, 5, kC03ToC08WaitressMap,
      sizeof(kC03ToC08WaitressMap), StoryBodySource::kC03, 1.65f, true},
     StorySkin::kErica},
    {"character/08/c08_03.gfs",
     {"body:1", 5501, kHide08Waitress, 3, kHide08WaitressVertices, 5, kC03ToC08WaitressMap,
      sizeof(kC03ToC08WaitressMap), StoryBodySource::kC03, 1.65f, true},
     StorySkin::kErica},
    // Mutton's suit collar bounds shift and widen the retargeted neck off his head.
    {"character/09/c09_00.gfs",
     {"body", 2907, kHide09Cloth, 3, nullptr, 0, kC02ToC09Story00Map, sizeof(kC02ToC09Story00Map),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kMutton},
    {"character/09/c09_01.gfs",
     {"body", 2907, kHide09Cloth, 3, nullptr, 0, kC02ToC09Story01Map, sizeof(kC02ToC09Story01Map),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kMutton},
    {"character/09/c09_02.gfs",
     {"body", 2947, kHide09, 2, nullptr, 0, kC02ToC09Story02Map, sizeof(kC02ToC09Story02Map),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kMutton},
    // Vincent's own body matches his head; the suited models' original neck bounds include the collar.
    {"character/02/c02_01.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_02.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_03.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_04.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_07.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_09.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_12.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_14.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_18.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_19.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_23.gfs",
     {"body", 5580, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_24.gfs",
     {"body", 5526, kHide02Body, 3, nullptr, 0, kC02ToC02StoryMap, sizeof(kC02ToC02StoryMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_21.gfs",
     {"body", 5589, kHide02Body, 3, nullptr, 0, kC02ToC02Story21Map, sizeof(kC02ToC02Story21Map),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_05.gfs",
     {"body2", 10417, kHide02Body2, 3, nullptr, 0, kC02ToC02Story95Map, sizeof(kC02ToC02Story95Map),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_06.gfs",
     {"body2", 10417, kHide02Body2, 3, nullptr, 0, kC02ToC02Story95Map, sizeof(kC02ToC02Story95Map),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_08.gfs",
     {"body2", 10303, kHide02Bandage, 4, nullptr, 0, kC02ToC02Story95HandsMap, sizeof(kC02ToC02Story95HandsMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_13.gfs",
     {"body2", 10417, kHide02Body2, 3, nullptr, 0, kC02ToC02Story95Map, sizeof(kC02ToC02Story95Map),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_15.gfs",
     {"body2", 10417, kHide02Body2, 3, nullptr, 0, kC02ToC02Story95Map, sizeof(kC02ToC02Story95Map),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_20.gfs",
     {"body2", 10417, kHide02Body2, 3, nullptr, 0, kC02ToC02Story95Map, sizeof(kC02ToC02Story95Map),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_22.gfs",
     {"body2", 10417, kHide02Body2, 3, nullptr, 0, kC02ToC02Story95Map, sizeof(kC02ToC02Story95Map),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
    {"character/02/c02_45.gfs",
     {"body2", 10417, kHide02Body2, 3, nullptr, 0, kC02ToC02Story95HandsMap, sizeof(kC02ToC02Story95HandsMap),
      StoryBodySource::kC02, 1.0f, false},
     StorySkin::kVincent},
};

const StoryRecipe* FindStoryRecipe(const std::string& lower) {
    for (const StoryRecipe& recipe : kStoryRecipes) {
        if (lower == recipe.path) return &recipe;
    }
    return nullptr;
}

} // namespace

bool BuildModelEntries(const std::filesystem::path& app0, const prompts::CpkArchive& model,
                       std::vector<Replacement>& out, std::string* error) {
    prompts::CpkArchive patch;
    std::string why;
    if (!patch.Open(app0 / "data" / "Patch.cpk", &why)) return Fail(error, "Patch.cpk: " + why);
    Bytes source_c02, source_c03, source_c04;
    if (!ReadEntry(patch, "patch/character/eroglass/c02_40.gfs", source_c02, error) ||
        !CleanVincentModelTextures(source_c02, error) ||
        !AppendVincentGenitals(source_c02, "body", error) ||
        !ReadEntry(model, "character/03/c03_03.gfs", source_c03, error) ||
        !ReadEntry(patch, "patch/character/eroglass/c04_40.gfs", source_c04, error))
        return false;
    Bytes catherine_skin, rin_skin, katherine_story_skin, erica_skin, mutton_skin, johnny_skin, orlando_skin,
        toby_skin;
    Bytes c03_shadow, c02_shadow, vincent_skin, vincent_shadow_flat;
    Bytes c03_shadow_raw, c02_shadow_raw;
    if (!PaintedCatherineSkin(source_c03, catherine_skin, error) ||
        !PaintedRinSkin(source_c03, rin_skin, error) ||
        !PaintedKatherineStorySkin(source_c03, katherine_story_skin, error) ||
        !PaintedEricaSkin(source_c03, erica_skin, error) ||
        !PaintedMuttonSkin(source_c02, mutton_skin, error) ||
        !PaintedVincentSkin(source_c02, kJohnnyGain, johnny_skin, error) ||
        !PaintedVincentSkin(source_c02, kOrlandoGain, orlando_skin, error) ||
        !PaintedVincentSkin(source_c02, kTobyGain, toby_skin, error))
        return false;
    if (!ExtractTextureDds(source_c03, "catharin_skinHD_t01FB_sh.dds", c03_shadow_raw, error) ||
        !MakeFullMipDxt1Dds(c03_shadow_raw, c03_shadow, error) ||
        !ExtractTextureDds(source_c02, "vincent_p_body001FB.dds", vincent_skin, error) ||
        !ExtractTextureDds(source_c02, "vincent_p_body001FB_sh.dds", c02_shadow_raw, error) ||
        !MakeFullMipDxt1Dds(c02_shadow_raw, c02_shadow, error) ||
        !FlattenShadowDds(c02_shadow, vincent_shadow_flat, error))
        return false;
    for (const prompts::CpkEntry& entry : model.entries()) {
        const std::string lower = Lower(entry.path);
        const bool is_gmd = lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".gmd") == 0;
        if (is_gmd) {
            if (lower.rfind("character/02/c02_00_", 0) == 0) {
                Bytes target_bytes;
                if (!ReadEntry(model, entry.path, target_bytes, error) || !BuildC02ShirtlessModel(target_bytes, error))
                    return false;
                out.emplace_back(entry.path, std::move(target_bytes));
            } else if (lower.rfind("character/20/c20_02_", 0) == 0) {
                Bytes target_bytes, patched;
                if (!ReadEntry(model, entry.path, target_bytes, error) ||
                    !BuildC20StoryModel(target_bytes, source_c03, rin_skin, c03_shadow, "rin_skin 02",
                                        kC03ToRinEvent02Map, sizeof(kC03ToRinEvent02Map), "rin_body01_t01FB.dds",
                                        "rin_body01_t01FB_sh.dds", true, patched, error))
                    return false;
                out.emplace_back(entry.path, std::move(patched));
            }
            continue;
        }
        int outfit = 0;
        const int character = CharacterModel(lower, &outfit);
        if (character < 0) continue;
        if (lower == "character/02/c02_00.gfs") {
            Bytes target_bytes;
            if (!ReadEntry(model, entry.path, target_bytes, error) || !BuildC02ShirtlessModel(target_bytes, error))
                return false;
            out.emplace_back(entry.path, std::move(target_bytes));
            continue;
        }
        if (lower == "character/03/c03_03.gfs") {
            Bytes target_bytes, replaced;
            if (!ReadEntry(model, entry.path, target_bytes, error) ||
                !ReplaceTextureInGfs(target_bytes, "catharin_skinHD_t01FB.dds", catherine_skin, replaced, error))
                return false;
            out.emplace_back(entry.path, std::move(replaced));
            continue;
        }
        if (character == 20) {
            Bytes target_bytes, patched;
            if (!ReadEntry(model, entry.path, target_bytes, error)) return false;
            const uint8_t* map = kC03ToRinPalette221Map;
            size_t map_size = sizeof(kC03ToRinPalette221Map);
            const char* skin_material = "rin_skin";
            const char* body_texture = "rin_body01_t01FB.dds";
            const char* shadow_texture = "rin_body01_t01FB_sh.dds";
            if (lower.find("c20_01") != std::string::npos || lower.find("c20_10") != std::string::npos) {
                map = kC03ToRinPalette147Map;
                map_size = sizeof(kC03ToRinPalette147Map);
                if (lower.find("c20_10") != std::string::npos) {
                    body_texture = "rin_body10_t01FB.dds";
                    shadow_texture = "rin_body10_t01FB_sh.dds";
                }
            } else if (lower.find("c20_02") != std::string::npos) {
                map = kC03ToRinPalette02Map;
                map_size = sizeof(kC03ToRinPalette02Map);
                skin_material = "rin_skin 02";
            }
            if (!BuildC20StoryModel(target_bytes, source_c03, rin_skin, c03_shadow, skin_material, map, map_size,
                                    body_texture, shadow_texture, true, patched, error))
                return false;
            out.emplace_back(entry.path, std::move(patched));
            continue;
        }
        if (character == 12) {
            const bool hair_down = lower.find("c12_01") != std::string::npos;
            Bytes target_bytes, patched;
            if (!ReadEntry(model, entry.path, target_bytes, error) ||
                !BuildTrishaModel(target_bytes, source_c03,
                                  hair_down ? kC03ToTrisha01Map : kC03ToTrisha00Map,
                                  hair_down ? sizeof(kC03ToTrisha01Map) : sizeof(kC03ToTrisha00Map), hair_down,
                                  patched, error))
                return false;
            out.emplace_back(entry.path, std::move(patched));
            continue;
        }
        if (character == 2 && outfit == 11) {
            Bytes target_bytes, patched;
            if (!ReadEntry(model, entry.path, target_bytes, error) ||
                !BuildC02SpecialModel(target_bytes, source_c02, patched, error) || !StripVincentClothes(patched, error) ||
                !CleanVincentModelTextures(patched, error) || !FlattenVincentShadow(patched, error))
                return false;
            out.emplace_back(entry.path, std::move(patched));
            continue;
        }
        if (character == 2 && outfit == 10) {
            Bytes target_bytes, patched;
            if (!ReadEntry(model, entry.path, target_bytes, error) ||
                !BuildC02StaticModel(target_bytes, source_c02, vincent_skin, vincent_shadow_flat, patched, error))
                return false;
            out.emplace_back(entry.path, std::move(patched));
            continue;
        }
        if (character == 2 && outfit == 46) {
            Bytes original;
            if (!ReadEntry(model, entry.path, original, error) || !StripVincentClothes(original, error) ||
                !CleanVincentModelTextures(original, error) || !FlattenVincentShadow(original, error))
                return false;
            out.emplace_back(entry.path, std::move(original));
            continue;
        }
        const StoryRecipe* recipe = FindStoryRecipe(lower);
        // Other character directories hold NPCs and props that stay as they are.
        if (!recipe) continue;
        const Bytes* color = nullptr;
        const Bytes* shadow = nullptr;
        switch (recipe->skin) {
        case StorySkin::kCatherine: color = &catherine_skin; shadow = &c03_shadow; break;
        case StorySkin::kErica: color = &erica_skin; shadow = &c03_shadow; break;
        case StorySkin::kKatherine: color = &katherine_story_skin; shadow = &c03_shadow; break;
        case StorySkin::kVincent: color = &vincent_skin; shadow = &vincent_shadow_flat; break;
        case StorySkin::kJohnny: color = &johnny_skin; shadow = &c02_shadow; break;
        case StorySkin::kOrlando: color = &orlando_skin; shadow = &c02_shadow; break;
        case StorySkin::kToby: color = &toby_skin; shadow = &c02_shadow; break;
        case StorySkin::kMutton: color = &mutton_skin; shadow = &c02_shadow; break;
        }
        const Bytes& body_source = recipe->patch.source == StoryBodySource::kC03 ? source_c03 : source_c02;
        Bytes target_bytes, patched;
        if (!ReadEntry(model, entry.path, target_bytes, error) ||
            !BuildStoryModelInPlace(target_bytes, body_source, recipe->patch, *color, *shadow, patched, error))
            return false;
        if (recipe->skin == StorySkin::kVincent &&
            !CopyMaterialAttribute8(patched, recipe->patch.old_material, body_source, "body", error))
            return false;
        out.emplace_back(entry.path, std::move(patched));
    }
    const prompts::CpkEntry* title002 = model.Find("field/obj/m091_002.GMD");
    const prompts::CpkEntry* rin_title = model.Find("field/obj/m091_003.GMD");
    const prompts::CpkEntry* title004 = model.Find("field/obj/m091_004.GMD");
    const prompts::CpkEntry* title005 = model.Find("field/obj/m091_005.GMD");
    if (!title002) return Fail(error, "no field/obj/m091_002.GMD");
    if (!rin_title) return Fail(error, "no field/obj/m091_003.GMD");
    if (!title004) return Fail(error, "no field/obj/m091_004.GMD");
    if (!title005) return Fail(error, "no field/obj/m091_005.GMD");
    Bytes title002_bytes, title002_patched, rin_title_bytes, rin_patched, title004_bytes, title004_patched,
        title005_bytes, title005_patched;
    if (!ReadEntry(model, title002->path, title002_bytes, error) ||
        !BuildTitle002Model(title002_bytes, source_c02, title002_patched, error) ||
        !ReadEntry(model, rin_title->path, rin_title_bytes, error) ||
        !BuildRinTitleModel(rin_title_bytes, source_c03, rin_patched, error))
        return false;
    out.emplace_back(title002->path, std::move(title002_patched));
    out.emplace_back(rin_title->path, std::move(rin_patched));
    if (!ReadEntry(model, title004->path, title004_bytes, error) ||
        !BuildTitle004Model(title004_bytes, source_c03, title004_patched, error))
        return false;
    out.emplace_back(title004->path, std::move(title004_patched));
    if (!ReadEntry(model, title005->path, title005_bytes, error) ||
        !BuildTitle005Model(title005_bytes, source_c03, katherine_story_skin, c03_shadow, title005_patched, error))
        return false;
    out.emplace_back(title005->path, std::move(title005_patched));
    if (const prompts::CpkEntry* phone_photo = model.Find("character/99/c99_42_0001.GMD")) {
        const std::span<const uint8_t> asset = EmbeddedAsset("c99_42_gazo.dds.zzz1");
        if (asset.empty()) return Fail(error, "missing embedded c99_42_gazo.dds.zzz1");
        std::string gazo_why;
        std::optional<Bytes> gazo_dds = prompts::Zzz1Decompress(asset, kMaxEntry, &gazo_why);
        if (!gazo_dds) return Fail(error, "c99_42_gazo.dds.zzz1: " + gazo_why);
        Bytes phone_bytes, phone_patched;
        if (!ReadEntry(model, phone_photo->path, phone_bytes, error) ||
            !ReplaceTextureInGfs(phone_bytes, "gazo.dds", *gazo_dds, phone_patched, error))
            return false;
        out.emplace_back(phone_photo->path, std::move(phone_patched));
    }
    if (out.empty()) return Fail(error, "no character models to replace");
    return true;
}

namespace {

struct PreparedSources {
    bool ready = false;
    std::string error;
    Bytes c02;
    Bytes c03;
    Bytes c04;
    Bytes catherine_skin;
    Bytes rin_skin;
    Bytes katherine_skin;
    Bytes erica_skin;
    Bytes mutton_skin;
    Bytes johnny_skin;
    Bytes orlando_skin;
    Bytes toby_skin;
    Bytes joker_skin;
    Bytes katherine_story_skin;
    Bytes c03_shadow;
    Bytes c02_shadow;
    Bytes vincent_skin;
    Bytes katherine_shadow;
};

uint64_t Fnv1a(const Bytes& data) {
    uint64_t hash = 1469598103934665603ull;
    for (const uint8_t byte : data) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    return hash;
}

std::map<std::string, PreparedSources>& PreparedCache() {
    static std::map<std::string, PreparedSources> cache;
    return cache;
}

bool PreparedSourcesFor(const std::filesystem::path& app0, PreparedSources*& out, std::string* error) {
    std::map<std::string, PreparedSources>& cache = PreparedCache();
    const std::string key = app0.string();
    auto it = cache.find(key);
    if (it != cache.end()) {
        if (!it->second.ready) return Fail(error, it->second.error);
        out = &it->second;
        return true;
    }
    PreparedSources sources;
    const auto failed = [&](const std::string& why) {
        sources.error = why;
        cache.emplace(key, std::move(sources));
        return Fail(error, why);
    };
    prompts::CpkArchive model, patch;
    std::string why;
    if (!model.Open(app0 / "data" / "Model.cpk", &why)) return failed("Model.cpk: " + why);
    if (!patch.Open(app0 / "data" / "Patch.cpk", &why)) return failed("Patch.cpk: " + why);
    if (!ReadEntry(patch, "patch/character/eroglass/c02_40.gfs", sources.c02, &why) ||
        !CleanVincentModelTextures(sources.c02, &why) ||
        !AppendVincentGenitals(sources.c02, "body", &why))
        return failed(why);
    if (!ReadEntry(model, "character/03/c03_03.gfs", sources.c03, &why)) return failed(why);
    if (!ReadEntry(patch, "patch/character/eroglass/c04_40.gfs", sources.c04, &why)) return failed(why);
    if (!PaintedCatherineSkin(sources.c03, sources.catherine_skin, &why))
        return failed("Catherine skin: " + why);
    if (!PaintedRinSkin(sources.c03, sources.rin_skin, &why)) return failed("Rin skin: " + why);
    if (!PaintedKatherineSkin(sources.c04, sources.katherine_skin, &why))
        return failed("Katherine skin: " + why);
    if (!PaintedKatherineStorySkin(sources.c03, sources.katherine_story_skin, &why))
        return failed("Katherine story skin: " + why);
    if (!PaintedEricaSkin(sources.c03, sources.erica_skin, &why)) return failed("Erica skin: " + why);
    if (!PaintedMuttonSkin(sources.c02, sources.mutton_skin, &why))
        return failed("Mutton skin: " + why);
    if (!PaintedVincentSkin(sources.c02, kJohnnyGain, sources.johnny_skin, &why))
        return failed("Johnny skin: " + why);
    if (!PaintedVincentSkin(sources.c02, kOrlandoGain, sources.orlando_skin, &why))
        return failed("Orlando skin: " + why);
    if (!PaintedVincentSkin(sources.c02, kTobyGain, sources.toby_skin, &why)) return failed("Toby skin: " + why);
    if (!PaintedVincentSkin(sources.c02, kJokerGain, sources.joker_skin, &why))
        return failed("Joker skin: " + why);
    Bytes shadow_raw;
    if (!ExtractTextureDds(sources.c03, "catharin_skinHD_t01FB_sh.dds", shadow_raw, &why) ||
        !MakeFullMipDxt1Dds(shadow_raw, sources.c03_shadow, &why))
        return failed("Catherine shadow: " + why);
    if (!ExtractTextureDds(sources.c02, "vincent_p_body001FB.dds", sources.vincent_skin, &why))
        return failed("Vincent skin: " + why);
    if (!ExtractTextureDds(sources.c02, "vincent_p_body001FB_sh.dds", shadow_raw, &why) ||
        !MakeFullMipDxt1Dds(shadow_raw, sources.c02_shadow, &why))
        return failed("Vincent shadow: " + why);
    if (!ExtractTextureDds(sources.c04, "c04_40_body_s.dds", sources.katherine_shadow, &why) ||
        !FillDds(sources.katherine_shadow, 0, sources.katherine_shadow.size(), kWhite, &why))
        return failed("Katherine shadow: " + why);
    sources.ready = true;
    auto inserted = cache.emplace(key, std::move(sources));
    out = &inserted.first->second;
    return true;
}

bool IsBaseEntry(std::string_view entry) {
    const std::string lower = Lower(entry);
    for (const std::string& name : BaseEntryNames()) {
        if (lower == name) return true;
    }
    return false;
}

bool TransformSelectModel(const PreparedSources& sources, std::string_view member, const Bytes& input, Bytes& out,
                          std::string* error) {
    if (member == "title/c02_characterselect_normal.gmd")
        return BuildC02SelectModel(input, sources.c02, false, out, error);
    if (member == "title/c02_characterselect_sheep.gmd")
        return BuildC02SelectModel(input, sources.c02, true, out, error);
    if (member == "title/c03_characterselect.gmd")
        return BuildC03SelectModel(input, sources.c03, sources.catherine_skin, out, error);
    if (member == "title/c04_characterselect.gmd")
        return BuildC04SelectModel(input, sources.c03, sources.katherine_story_skin, out, error);
    if (member == "title/c05_characterselect.gmd")
        return BuildC05SelectModel(input, sources.c02, sources.johnny_skin, out, error);
    if (member == "title/c06_characterselect.gmd")
        return BuildC06SelectModel(input, sources.c02, sources.orlando_skin, out, error);
    if (member == "title/c07_characterselect.gmd")
        return BuildC07SelectModel(input, sources.c02, sources.toby_skin, out, error);
    if (member == "title/c08_characterselect.gmd")
        return BuildC08SelectModel(input, sources.c03, sources.erica_skin, out, error);
    if (member == "title/c09_characterselect.gmd")
        return BuildC09SelectModel(input, sources.c02, sources.mutton_skin, out, error);
    if (member == "title/c19_characterselect.gmd")
        return BuildC19SelectModel(input, sources.c02, sources.joker_skin, out, error);
    if (member == "title/c20_characterselect.gmd")
        return BuildC20SelectModel(input, sources.c03, sources.rin_skin, sources.c03_shadow, out, error);
    return Fail(error, "unsupported character select model");
}

struct SelectCacheEntry {
    std::string member;
    uint64_t hash = 0;
    size_t size = 0;
    Bytes transformed;
};

std::vector<SelectCacheEntry>& SelectCache() {
    static std::vector<SelectCacheEntry> cache;
    return cache;
}

bool IsCellphoneApk(std::string_view lower_entry) {
    return lower_entry == "cellphone/cellphone.apk" || lower_entry == "cellphone/f_cellphone.apk" ||
           lower_entry == "cellphone/g_cellphone.apk" || lower_entry == "cellphone/i_cellphone.apk" ||
           lower_entry == "cellphone/s_cellphone.apk";
}

bool ApplyCellphoneEntry(std::string_view entry_name, Bytes& data, std::string* error) {
    std::string why;
    std::optional<std::vector<prompts::Member>> members = prompts::ApkMembers(data, &why);
    if (!members) return Fail(error, std::string(entry_name) + ": " + why);
    const prompts::Member* member = prompts::FindMember(*members, "cellphone/keitai_image003.dds");
    if (!member) return Fail(error, std::string(entry_name) + ": no cellphone/keitai_image003.dds");
    const std::span<const uint8_t> asset = EmbeddedAsset("keitai_image003.dds.zzz1");
    if (asset.empty()) return Fail(error, "missing embedded keitai_image003.dds.zzz1");
    const std::span<const uint8_t> current = std::span<const uint8_t>(data).subspan(member->offset, member->size);
    Bytes replacement;
    if (prompts::IsZzz1(current)) {
        replacement.assign(asset.begin(), asset.end());
    } else {
        std::optional<Bytes> unpacked = prompts::Zzz1Decompress(asset, kMaxEntry, &why);
        if (!unpacked) return Fail(error, "keitai_image003.dds.zzz1: " + why);
        replacement = std::move(*unpacked);
    }
    std::optional<Bytes> replaced = prompts::ApkReplace(data, member->name, replacement, &why);
    if (!replaced) return Fail(error, std::string(entry_name) + ": " + why);
    data = std::move(*replaced);
    return true;
}

} // namespace

const std::vector<std::string>& BaseEntryNames() {
    static const std::vector<std::string> entries = {
        "title/setting.apk",      "title/f_setting.apk",      "title/g_setting.apk",
        "title/i_setting.apk",    "title/s_setting.apk",      "title/ld002_00.gmd",
        "cellphone/cellphone.apk", "cellphone/f_cellphone.apk", "cellphone/g_cellphone.apk",
        "cellphone/i_cellphone.apk", "cellphone/s_cellphone.apk",
    };
    return entries;
}

void ReleaseCaches() {
    PreparedCache().clear();
    SelectCache() = {};
}

bool ApplyBaseEntry(const std::filesystem::path& app0, std::string_view entry, Bytes& data, std::string* error) {
    if (!IsBaseEntry(entry)) return true;
    const std::string entry_name(entry);
    const std::string lower = Lower(entry);
    if (lower == "title/ld002_00.gmd") return BuildLoadingVincentModel(data, error);
    if (IsCellphoneApk(lower)) return ApplyCellphoneEntry(entry_name, data, error);
    std::string why;
    std::optional<std::vector<prompts::Member>> members = prompts::ApkMembers(data, &why);
    if (!members) return Fail(error, entry_name + ": " + why);
    std::vector<SelectCacheEntry>& cache = SelectCache();
    static const char* const kMembers[] = {
        "title/c02_characterselect_normal.GMD",
        "title/c02_characterselect_sheep.GMD",
        "title/c03_characterselect.GMD",
        "title/c04_characterselect.GMD",
        "title/c05_characterselect.GMD",
        "title/c06_characterselect.GMD",
        "title/c07_characterselect.GMD",
        "title/c08_characterselect.GMD",
        "title/c09_characterselect.GMD",
        "title/c19_characterselect.GMD",
        "title/c20_characterselect.GMD",
    };
    PreparedSources* sources = nullptr;
    std::vector<std::pair<std::string, Bytes>> replacements;
    replacements.reserve(11);
    for (const char* target_name : kMembers) {
        const prompts::Member* member = prompts::FindMember(*members, target_name);
        if (!member) return Fail(error, entry_name + ": no " + target_name);
        const std::span<const uint8_t> stored = std::span<const uint8_t>(data).subspan(member->offset, member->size);
        const bool compressed = prompts::IsZzz1(stored);
        Bytes payload;
        if (compressed) {
            std::optional<Bytes> unpacked = prompts::Zzz1Decompress(stored, kMaxEntry, &why);
            if (!unpacked) return Fail(error, std::string(target_name) + ": " + why);
            payload = std::move(*unpacked);
        } else {
            payload.assign(stored.begin(), stored.end());
        }
        const std::string member_lower = Lower(target_name);
        const uint64_t hash = Fnv1a(payload);
        const SelectCacheEntry* cached = nullptr;
        for (const SelectCacheEntry& entry_cache : cache) {
            if (entry_cache.member == member_lower && entry_cache.hash == hash && entry_cache.size == payload.size()) {
                cached = &entry_cache;
                break;
            }
        }
        Bytes transformed;
        if (cached) {
            transformed = cached->transformed;
        } else {
            if (!sources && !PreparedSourcesFor(app0, sources, error)) return false;
            if (!TransformSelectModel(*sources, member_lower, payload, transformed, &why))
                return Fail(error, std::string(target_name) + ": " + why);
            cache.push_back({member_lower, hash, payload.size(), transformed});
        }
        Bytes replacement = compressed ? prompts::Zzz1Compress(transformed) : std::move(transformed);
        replacements.emplace_back(member->name, std::move(replacement));
    }
    for (auto& [name, stored] : replacements) {
        std::optional<Bytes> replaced = prompts::ApkReplace(data, name, stored, &why);
        if (!replaced) return Fail(error, entry_name + ": " + why);
        data = std::move(*replaced);
    }
    return true;
}

bool BuildPatchOverlay(const std::filesystem::path& app0, prompts::ArchiveResult& out, std::string* error) {
    prompts::CpkArchive patch;
    std::string why;
    if (!patch.Open(app0 / "data" / "Patch.cpk", &why)) return Fail(error, "Patch.cpk: " + why);
    PreparedSources* sources = nullptr;
    if (!PreparedSourcesFor(app0, sources, error)) return false;
    struct Target {
        const char* path;
        int which;
    };
    static const Target kTargets[] = {
        {"patch/character/puzzle/c02_30.gfs", 2},
        {"patch/character/puzzle/c02_31.gfs", 21},
        {"patch/character/puzzle/c03_30.gfs", 3},
        {"patch/character/puzzle/c04_30.gfs", 4},
        {"patch/character/puzzle/c05_30.gfs", 5},
        {"patch/character/puzzle/c06_30.gfs", 6},
        {"patch/character/puzzle/c07_30.gfs", 7},
        {"patch/character/puzzle/c08_30.gfs", 8},
        {"patch/character/puzzle/c09_30.gfs", 9},
        {"patch/character/puzzle/c19_30.gfs", 19},
        {"patch/character/puzzle/c20_30.gfs", 20},
        {"patch/character/eroglass/c02_40.gfs", 102},
        {"patch/character/eroglass/c03_40.gfs", 103},
        {"patch/character/eroglass/c04_40.gfs", 104},
        {"patch/character/eroglass/c05_40.gfs", 105},
        {"patch/character/eroglass/c06_40.gfs", 106},
        {"patch/character/eroglass/c07_40.gfs", 107},
        {"patch/character/eroglass/c07_44.gfs", 108},
        {"patch/character/eroglass/c08_40.gfs", 109},
        {"patch/character/eroglass/c09_40.gfs", 110},
        {"patch/character/eroglass/c09_41.gfs", 111},
        {"patch/character/eroglass/c09_42.gfs", 112},
        {"patch/character/eroglass/c20_40.gfs", 113},
    };
    std::vector<std::pair<std::string, Bytes>> built;
    built.reserve(sizeof(kTargets) / sizeof(*kTargets));
    for (const Target& target : kTargets) {
        const prompts::CpkEntry* entry = patch.Find(target.path);
        if (!entry) return Fail(error, std::string("Patch.cpk: no ") + target.path);
        std::optional<Bytes> original = patch.Read(*entry, kMaxEntry, &why);
        if (!original) return Fail(error, std::string(target.path) + ": " + why);
        Bytes replacement;
        if (target.which == 2) {
            if (!BuildC02PuzzleModel(*original, sources->c02, false, replacement, error)) return false;
        } else if (target.which == 21) {
            if (!BuildC02PuzzleModel(*original, sources->c02, true, replacement, error)) return false;
        } else if (target.which == 3) {
            if (!BuildC03PuzzleModel(*original, sources->c03, sources->catherine_skin, replacement, error))
                return false;
        } else if (target.which == 4) {
            if (!BuildC04PuzzleModel(*original, sources->c03, sources->katherine_story_skin, sources->c03_shadow,
                                     replacement, error))
                return false;
        } else if (target.which == 5) {
            const StoryModelPatch patch{"body", 2283, kHide05, 5, nullptr, 0, kC02ToC05StoryMap,
                                        sizeof(kC02ToC05StoryMap), StoryBodySource::kC02, 1.0f, true};
            if (!BuildStoryModelInPlace(*original, sources->c02, patch, sources->johnny_skin, sources->c02_shadow,
                                        replacement, error))
                return false;
        } else if (target.which == 6) {
            const StoryModelPatch patch{"body_a_1", 3322, kHide06, 8, nullptr, 0, kC02ToC06StoryMap,
                                        sizeof(kC02ToC06StoryMap), StoryBodySource::kC02, 1.0f, true, false, false,
                                        true};
            if (!BuildStoryModelInPlace(*original, sources->c02, patch, sources->orlando_skin, sources->c02_shadow,
                                        replacement, error))
                return false;
        } else if (target.which == 7) {
            const StoryModelPatch patch{"body", 3187, kHide07, 2, nullptr, 0, kC02ToC07StoryMap,
                                        sizeof(kC02ToC07StoryMap), StoryBodySource::kC02, 1.0f, true};
            if (!BuildStoryModelInPlace(*original, sources->c02, patch, sources->toby_skin, sources->c02_shadow,
                                        replacement, error))
                return false;
        } else if (target.which == 8) {
            const StoryModelPatch patch{"body", 7699, kHide08_00, 4, nullptr, 0, kC03ToC08PuzzleMap,
                                        sizeof(kC03ToC08PuzzleMap), StoryBodySource::kC03, 1.65f, true};
            if (!BuildStoryModelInPlace(*original, sources->c03, patch, sources->erica_skin, sources->c03_shadow,
                                        replacement, error))
                return false;
        } else if (target.which == 9) {
            const StoryModelPatch patch{"body", 2465, kHide09, 2, nullptr, 0, kC02ToMuttonPuzzleMap,
                                        sizeof(kC02ToMuttonPuzzleMap), StoryBodySource::kC02, 1.0f, false};
            if (!BuildStoryModelInPlace(*original, sources->c02, patch, sources->mutton_skin, sources->c02_shadow,
                                        replacement, error))
                return false;
        } else if (target.which == 19) {
            const char* source_names[] = {"body"};
            if (!BuildRetargetedSelectBody(
                    *original, sources->c02, source_names, 1, kC02ToJokerSelectMap, sizeof(kC02ToJokerSelectMap), 9,
                    10, "c0001_body_outline", 3781, "c0001_body_1_skin_te2", "body", "vincent_p_body001FB.dds",
                    "c0001_t01_hand02.dds",
                    {{"c0001_body_1_skin_te2", 0}, {"c0001_hand_outline", 0}, {"c0001_body_pant2", 0},
                     {"c0001_body_syatu2", 0}, {"c0001_body_jyake3", 0}, {"c0001_body_jyake2", 0},
                     {"c0001_body_1_skin2", 0}},
                    sources->joker_skin, replacement, error))
                return false;
            if (!FillTexture(replacement, "c0001_t01_hand02_shadow.dds", 0xFFFF, error)) return false;
        } else if (target.which == 20) {
            if (!BuildC20PuzzleModel(*original, sources->c03, sources->rin_skin, replacement, error)) return false;
        } else if (target.which == 102) {
            replacement = sources->c02;
            if (!StripVincentClothes(replacement, error)) return false;
        } else if (target.which == 103) {
            if (!BuildC20StoryModel(*original, sources->c03, sources->catherine_skin, sources->c03_shadow, "mt_skin",
                                    kC03ToCatherinePalette40Map, sizeof(kC03ToCatherinePalette40Map),
                                    "catharin_body_40.dds", "catharin_body40_sh.dds", false, replacement, error))
                return false;
        } else if (target.which == 104) {
            const StoryModelPatch patch{"40_body", 6987, nullptr, 0, nullptr, 0, kC03ToC04ErglassMap,
                                        sizeof(kC03ToC04ErglassMap), StoryBodySource::kC03, 1.0f, false, true};
            if (!BuildStoryModelInPlace(*original, sources->c03, patch, sources->katherine_story_skin,
                                        sources->c03_shadow, replacement, error))
                return false;
        } else if (target.which == 105) {
            if (!BuildC05StoryModel(*original, sources->c02, sources->johnny_skin, replacement, error)) return false;
        } else if (target.which == 106) {
            if (!BuildC06StoryModel(*original, sources->c02, sources->orlando_skin, replacement, error)) return false;
        } else if (target.which == 107 || target.which == 108) {
            if (!BuildC07StoryModel(*original, sources->c02, sources->toby_skin, replacement, error)) return false;
        } else if (target.which == 109) {
            if (!BuildEricaModel(*original, sources->c03, sources->erica_skin, replacement, error)) return false;
        } else if (target.which == 110) {
            if (!BuildMuttonModel(*original, sources->c02, kC02ToMutton40Map, sizeof(kC02ToMutton40Map),
                                  "c09_40.dds", "c09_40_s.dds", sources->mutton_skin, replacement, error))
                return false;
        } else if (target.which == 111) {
            if (!BuildMuttonModel(*original, sources->c02, kC02ToMutton41Map, sizeof(kC02ToMutton41Map),
                                  "c09_40.dds", "c09_40_s.dds", sources->mutton_skin, replacement, error))
                return false;
        } else if (target.which == 112) {
            if (!BuildMuttonModel(*original, sources->c02, kC02ToMutton42Map, sizeof(kC02ToMutton42Map),
                                  "c09_40_390.dds", "c09_40_390_s.dds", sources->mutton_skin, replacement, error))
                return false;
        } else {
            if (!BuildC20StoryModel(*original, sources->c03, sources->rin_skin, sources->c03_shadow, "rin_skin_40",
                                    kC03ToRinPalette40Map, sizeof(kC03ToRinPalette40Map),
                                    "rin_body40_t01FB.dds", "rin_body40_t01FB_sh.dds", true, replacement, error))
                return false;
        }
        built.emplace_back(entry->path, std::move(replacement));
    }
    std::vector<std::pair<std::string, const Bytes*>> refs;
    refs.reserve(built.size());
    for (const auto& item : built) refs.emplace_back(item.first, &item.second);
    std::optional<prompts::ArchiveOverlay> overlay = patch.Overlay(refs, &why);
    if (!overlay) return Fail(error, "Patch.cpk: " + why);
    out.guest = "/app0/data/Patch.cpk";
    out.overlay = std::move(*overlay);
    return true;
}

} // namespace cfb::no_clothes
