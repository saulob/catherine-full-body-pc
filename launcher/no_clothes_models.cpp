#include "no_clothes_models.h"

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

namespace cfb::no_clothes {
namespace {

using prompts::Bytes;

constexpr size_t kMaxEntry = 64u << 20;

bool Fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return false;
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
        const size_t index_pos = vertex_start + size_t(vertices) * 52;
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
    const float vv = (v - 0.9455f) / 0.0165f;
    const float taper = std::max(0.0f, 1.0f - std::fabs(vv));
    const float w0 = dxv / 32.0f;
    const float mound =
        std::exp(-(w0 * w0 * 1.6f + vv * vv * 1.4f)) * std::sqrt(taper) * (dxv >= -2.0f ? 1.0f : 0.0f);
    BlendRgb(rgb, 231.0f, 171.0f, 166.0f, mound * 0.36f);
    const float w1 = dxv / 17.0f;
    const float outer =
        std::exp(-(w1 * w1 * 1.4f + vv * vv * 1.8f)) * std::pow(taper, 0.7f) * (dxv >= -1.0f ? 1.0f : 0.0f);
    BlendRgb(rgb, 212.0f, 133.0f, 138.0f, outer * 0.60f);
    const float w2 = dxv / 8.0f;
    const float inner =
        std::exp(-(w2 * w2 * 1.4f + vv * vv * 2.2f)) * std::pow(taper, 0.9f) * (dxv >= -1.0f ? 1.0f : 0.0f);
    BlendRgb(rgb, 190.0f, 108.0f, 120.0f, inner * 0.66f);
    const float cv = vv * 1.02f, cv2 = cv * cv;
    const float crease_v = std::exp(-cv2 * cv2 * 2.2f) * std::pow(taper, 0.35f);
    const float cr = (dxv - 0.5f) / 2.2f;
    const float crease = (v > 0.925f && v < 0.964f) ? crease_v * std::exp(-cr * cr) : 0.0f;
    BlendRgb(rgb, 145.0f, 74.0f, 92.0f, crease * 0.82f);
    const float tx = (dxv - 1.0f) / 5.0f, ty = (v - 0.9585f) / 0.0045f;
    BlendRgb(rgb, 198.0f, 110.0f, 122.0f, std::exp(-(tx * tx + ty * ty)) * 0.65f);
    const float hx = (dxv - 9.0f) / 7.0f;
    const float hl = std::exp(-hx * hx * 1.3f - vv * vv * 1.8f) * taper;
    BlendRgb(rgb, 245.0f, 205.0f, 198.0f, hl * 0.22f);
}

bool OverlapsBox(float u0, float u1, float v0, float v1, const float box[4]) {
    return u1 >= box[0] && u0 <= box[1] && v1 >= box[2] && v0 <= box[3];
}

// Paints the nipples and vulva into every mip level of a DXT1 skin DDS and optionally applies a per-channel tint.
bool PaintSkinDds(uint8_t* dds, size_t size, float nipple_u, float nipple_v, float areola, const float gain[3],
                  std::string* error) {
    if (size < 128) return Fail(error, "skin texture data too small");
    if (std::memcmp(dds, "DDS ", 4) != 0 || std::memcmp(dds + 84, "DXT1", 4) != 0)
        return Fail(error, "skin texture is not DXT1");
    const uint32_t base_width = Le32(dds + 16), base_height = Le32(dds + 12);
    if (base_width == 0 || base_height == 0 || base_width > 8192 || base_height > 8192)
        return Fail(error, "skin texture size invalid");
    const bool tint = gain && (gain[0] != 1.0f || gain[1] != 1.0f || gain[2] != 1.0f);
    static constexpr float kNippleBox[4] = {0.040f, 0.160f, 0.500f, 0.700f};
    static constexpr float kVulvaBox[4] = {0.000f, 0.080f, 0.880f, 0.995f};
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
                const bool paint =
                    OverlapsBox(u0, u1, v0, v1, kNippleBox) || OverlapsBox(u0, u1, v0, v1, kVulvaBox);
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

// Skinning bone indices of the nude c03/c04 bodies remapped to the bone order of the title skeletons.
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
constexpr uint8_t kC04ToTitle005Map[] = {
    87, 55, 52, 93, 91, 53, 56, 54, 127, 70, 63, 63, 64, 63, 67, 65, 57, 57, 64, 57,
    68, 69, 64, 91, 98, 92, 97, 94, 100, 95, 96, 99, 105, 101, 102, 108, 103, 104, 106, 107,
    83, 111, 84, 72, 74, 75, 76, 109, 116, 110, 115, 112, 113, 118, 114, 117, 123, 119, 120, 126,
    121, 122, 124, 125,
};
constexpr uint8_t kC03ToPuzzleMap[] = {
    35, 34, 4, 5, 36, 37, 40, 1, 0, 2, 3, 51, 49, 97, 52, 7, 38, 39, 39, 39,
    53, 54, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 32,
    33, 6, 41, 42, 43, 75, 76, 44, 45, 45, 45, 77, 78, 80, 81, 82, 83, 84, 85, 86,
    87, 88, 89, 90, 91, 92, 93, 94, 95, 96,
};
constexpr uint8_t kC04ToSelectMap[] = {
    37, 4, 2, 43, 41, 3, 5, 17, 17, 20, 12, 12, 13, 12, 16, 14, 6, 6, 13, 6,
    18, 19, 13, 41, 48, 42, 47, 44, 50, 45, 46, 49, 55, 51, 52, 58, 53, 54, 56, 57,
    33, 61, 34, 22, 24, 25, 26, 59, 66, 60, 65, 62, 63, 68, 64, 67, 73, 69, 70, 76,
    71, 72, 74, 75,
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

// Collapses a mesh to degenerate triangles without changing the GFS chunk sizes.
bool HideMeshInGfsImpl(Bytes& gfs, const char* material, bool required, std::string* error) {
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
        if ((low != 0x1f && low != 0x1e) || Be32(payload + pos + 4) != 0x112) continue;
        const uint32_t triangles = Be32(payload + pos + 8);
        if (Be16(payload + pos + 12) != 1 || triangles == 0 || triangles > 40000) continue;
        const uint32_t vertices = Be32(payload + pos + 14);
        if (vertices == 0 || vertices > 20000) continue;
        const size_t stride = (flags & 1) ? 52 : 32;
        const size_t index_pos = pos + 22 + stride * size_t(vertices);
        const size_t material_pos = index_pos + size_t(triangles) * 6;
        if (material_pos + 2 > payload_size || Be16(payload + material_pos) != name_len) continue;
        if (material_pos + 2 + name_len > payload_size ||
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
    size_t title_diffuse_offset = 0, title_diffuse_size = 0, source_diffuse_offset = 0, source_diffuse_size = 0;
    if (!FindTextureData(out, "rin_body01_t01FB.dds", title_diffuse_offset, title_diffuse_size, error) ||
        !FindTextureData(source, "catharin_skinHD_t01FB.dds", source_diffuse_offset, source_diffuse_size, error))
        return false;
    if (!ResampleDxt1(out.data() + title_diffuse_offset, title_diffuse_size,
                      source.data() + source_diffuse_offset, source_diffuse_size, error))
        return false;
    static constexpr float kRinGain[3] = {0.958f, 0.920f, 0.941f};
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
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 4, transform, kC03ToTitle004Map,
                           sizeof(kC03ToTitle004Map), title_payload + target_skin.material,
                           target_skin.end - target_skin.material, new_mesh, error))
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

// The long-haired title woman (m091_005) has a coat merged into her body mesh; replace it with the c04_40 nude
// body converted into the title mesh space, remap skinning to her skeleton, and clean/paint the c04 skin texture.
bool BuildTitle005Model(const Bytes& title, const Bytes& source, Bytes& out, std::string* error) {
    std::map<uint32_t, GfsChunk> title_chunks, source_chunks;
    if (!ReadGfsChunks(title, title_chunks, error) || !ReadGfsChunks(source, source_chunks, error)) return false;
    const auto title_node = title_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (title_node == title_chunks.end() || title_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "title 005 model has no node chunk");
    const uint8_t* title_payload = title.data() + title_node->second.offset + 16;
    const size_t title_size = title_node->second.length - 16;
    const uint8_t* source_payload = source.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_body;
    if (!FindMeshInPayload(title_payload, title_size, "body", target_body, error)) return false;
    const char* source_names[] = {"40_body"};
    VertexTransform transform;
    transform.m[0] = 1.0f;
    transform.m[1] = 0.0f;
    transform.m[2] = 0.0f;
    transform.m[3] = 0.0f;
    transform.m[4] = 0.0f;
    transform.m[5] = -1.0f;
    transform.m[6] = 0.0f;
    transform.m[7] = 1.0f;
    transform.m[8] = 0.0f;
    transform.t[0] = -0.0007f;
    transform.t[1] = -3.2489f;
    transform.t[2] = -82.5342f;
    transform.normals = true;
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 1, transform, kC04ToTitle005Map,
                           sizeof(kC04ToTitle005Map), title_payload + target_body.material,
                           target_body.end - target_body.material, new_mesh, error))
        return false;
    Bytes replaced;
    if (!ReplaceMeshInGfs(title, "body", new_mesh, replaced, error)) return false;
    if (!FillTexture(replaced, "lover_body_t_sh.dds", 0xFFFF, error)) return false;
    size_t source_offset = 0, source_size_dds = 0;
    if (!FindTextureData(source, "c04_40_body.dds", source_offset, source_size_dds, error)) return false;
    Bytes clean_dds(source.begin() + std::ptrdiff_t(source_offset),
                    source.begin() + std::ptrdiff_t(source_offset + source_size_dds));
    if (!CleanSourceSkinDds(clean_dds, error)) return false;
    Bytes full_dds;
    if (!MakeFullMipDxt1Dds(clean_dds, full_dds, error)) return false;
    static constexpr float kNoGain[3] = {1.0f, 1.0f, 1.0f};
    if (!PaintSkinDds(full_dds.data(), full_dds.size(), 0.0863f, 0.6045f, 24.0f, kNoGain, error)) return false;
    return ReplaceTextureInGfs(replaced, "lover_body.dds", full_dds, out, error);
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
    out_dds.assign(source_c03.begin() + std::ptrdiff_t(offset),
                   source_c03.begin() + std::ptrdiff_t(offset + size));
    static constexpr float kNoGain[3] = {1.0f, 1.0f, 1.0f};
    return PaintSkinDds(out_dds.data(), out_dds.size(), 0.09801f, 0.59317f, 24.0f, kNoGain, error);
}

bool PaintedRinSkin(const Bytes& source_c03, Bytes& out_dds, std::string* error) {
    size_t offset = 0, size = 0;
    if (!FindTextureData(source_c03, "catharin_skinHD_t01FB.dds", offset, size, error)) return false;
    out_dds.assign(source_c03.begin() + std::ptrdiff_t(offset),
                   source_c03.begin() + std::ptrdiff_t(offset + size));
    static constexpr float kRinGain[3] = {0.958f, 0.920f, 0.941f};
    return PaintSkinDds(out_dds.data(), out_dds.size(), 0.09801f, 0.59317f, 24.0f, kRinGain, error);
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
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 4, transform, kC03ToPuzzleMap,
                           sizeof(kC03ToPuzzleMap), target_payload + target_skin.material,
                           target_skin.end - target_skin.material, new_mesh, error))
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

bool BuildC04SelectModel(const Bytes& target, const Bytes& source_c04, const Bytes& skin_dds, Bytes& out,
                         std::string* error) {
    std::map<uint32_t, GfsChunk> target_chunks, source_chunks;
    if (!ReadGfsChunks(target, target_chunks, error) || !ReadGfsChunks(source_c04, source_chunks, error))
        return false;
    const auto target_node = target_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (target_node == target_chunks.end() || target_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Katherine select model has no node chunk");
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    const uint8_t* source_payload = source_c04.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_body;
    if (!FindMeshInPayload(target_payload, target_size, "body", target_body, error, 5109)) return false;
    const char* source_names[] = {"40_body"};
    VertexTransform transform;
    transform.m[0] = 1.0f;
    transform.m[1] = 0.0f;
    transform.m[2] = 0.0f;
    transform.m[3] = 0.0f;
    transform.m[4] = 0.0f;
    transform.m[5] = -1.0f;
    transform.m[6] = 0.0f;
    transform.m[7] = 1.0f;
    transform.m[8] = 0.0f;
    transform.t[0] = -0.00003f;
    transform.t[1] = -3.37739f;
    transform.t[2] = -82.5345f;
    transform.normals = true;
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 1, transform, kC04ToSelectMap,
                           sizeof(kC04ToSelectMap), target_payload + target_body.material,
                           target_body.end - target_body.material, new_mesh, error))
        return false;
    Bytes working;
    if (!ReplaceMeshInGfs(target, "body", 5109, new_mesh, working, error)) return false;
    size_t ref_offset = 0, ref_size = 0;
    uint32_t version = 0;
    Bytes reference;
    if (!LocateMaterialTexture(source_c04, "40_body", "c04_40_body.dds", ref_offset, ref_size, &reference, nullptr,
                               version, error))
        return false;
    Bytes added;
    if (!AddTextureInGfs(working, "c04_40_body.dds", skin_dds, added, error)) return false;
    return SetMaterialTextureReference(added, "body", "lover_t01.dds", reference, out, error);
}

bool BuildC20SelectModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds, Bytes& out,
                         std::string* error) {
    Bytes new_mesh;
    if (!BuildScaledRinBody(target, source_c03, kC03ToRinSelectMap, sizeof(kC03ToRinSelectMap), new_mesh, error))
        return false;
    Bytes working, replaced;
    if (!ReplaceMeshInGfs(target, "rin_skin", new_mesh, working, error)) return false;
    if (!ReplaceTextureInGfs(working, "rin_body01_t01FB.dds", skin_dds, replaced, error)) return false;
    if (!FillTexture(replaced, "rin_body01_t01FB_sh.dds", 0xFFFF, error)) return false;
    out = std::move(replaced);
    return StripRinClothes(out, error);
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
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 4, transform, kC03ToPuzzleMap,
                           sizeof(kC03ToPuzzleMap), target_payload + target_skin.material,
                           target_skin.end - target_skin.material, new_mesh, error))
        return false;
    Bytes working;
    if (!ReplaceMeshInGfs(target, "body_skin", new_mesh, working, error)) return false;
    return ReplaceTextureInGfs(working, "catharin_body01_t30FB.dds", skin_dds, out, error);
}

bool BuildC04PuzzleModel(const Bytes& target, const Bytes& source_c04, const Bytes& skin_dds, Bytes& out,
                         std::string* error) {
    std::map<uint32_t, GfsChunk> target_chunks, source_chunks;
    if (!ReadGfsChunks(target, target_chunks, error) || !ReadGfsChunks(source_c04, source_chunks, error))
        return false;
    const auto target_node = target_chunks.find(0x00010003);
    const auto source_node = source_chunks.find(0x00010003);
    if (target_node == target_chunks.end() || target_node->second.length < 16 ||
        source_node == source_chunks.end() || source_node->second.length < 16)
        return Fail(error, "Katherine puzzle model has no node chunk");
    const uint8_t* target_payload = target.data() + target_node->second.offset + 16;
    const size_t target_size = target_node->second.length - 16;
    const uint8_t* source_payload = source_c04.data() + source_node->second.offset + 16;
    const size_t source_size = source_node->second.length - 16;
    MeshSpan target_skin;
    if (!FindMeshInPayload(target_payload, target_size, "skin", target_skin, error, 3251)) return false;
    const char* source_names[] = {"40_body"};
    VertexTransform transform;
    transform.m[0] = 1.0f;
    transform.m[1] = 0.0f;
    transform.m[2] = 0.0f;
    transform.m[3] = 0.0f;
    transform.m[4] = 0.0f;
    transform.m[5] = -1.0f;
    transform.m[6] = 0.0f;
    transform.m[7] = 1.0f;
    transform.m[8] = 0.0f;
    transform.t[0] = 0.00002f;
    transform.t[1] = -3.24844f;
    transform.t[2] = -82.53459f;
    transform.normals = true;
    Bytes new_mesh;
    if (!BuildCombinedMesh(source_payload, source_size, source_names, 1, transform, kC04ToTitle005Map,
                           sizeof(kC04ToTitle005Map), target_payload + target_skin.material,
                           target_skin.end - target_skin.material, new_mesh, error))
        return false;
    Bytes working;
    if (!ReplaceMeshInGfs(target, "skin", 3251, new_mesh, working, error)) return false;
    size_t ref_offset = 0, ref_size = 0;
    uint32_t version = 0;
    Bytes reference;
    if (!LocateMaterialTexture(source_c04, "40_body", "c04_40_body.dds", ref_offset, ref_size, &reference, nullptr,
                               version, error))
        return false;
    Bytes added;
    if (!AddTextureInGfs(working, "c04_40_body.dds", skin_dds, added, error)) return false;
    Bytes painted;
    if (!SetMaterialTextureReference(added, "skin", "lover_body.dds", reference, painted, error)) return false;
    if (!FillTexture(painted, "lover_body_sh.dds", 0xFFFF, error)) return false;
    out = std::move(painted);
    return true;
}

bool BuildC20PuzzleModel(const Bytes& target, const Bytes& source_c03, const Bytes& skin_dds, Bytes& out,
                         std::string* error) {
    Bytes new_mesh;
    if (!BuildScaledRinBody(target, source_c03, kC03ToRinPuzzleMap, sizeof(kC03ToRinPuzzleMap), new_mesh, error))
        return false;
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

struct TextureFill {
    const char* texture;
    uint16_t color;
};

struct Target {
    const char* path;
    std::vector<TextureFill> fills;
};

bool ReadEntry(const prompts::CpkArchive& archive, const std::string& path, Bytes& out, std::string* error) {
    const prompts::CpkEntry* entry = archive.Find(path);
    if (!entry) return Fail(error, "no " + path);
    std::optional<Bytes> data = archive.Read(*entry, kMaxEntry, error);
    if (!data) return false;
    out = std::move(*data);
    return true;
}

bool CachedModel(const prompts::CpkArchive& archive, const Target& target, std::map<std::string, Bytes>& cache,
                 const Bytes*& out, std::string* error) {
    auto it = cache.find(target.path);
    if (it == cache.end()) {
        Bytes data;
        if (!ReadEntry(archive, target.path, data, error)) return false;
        for (const TextureFill& fill : target.fills) {
            std::string why;
            if (!FillTexture(data, fill.texture, fill.color, &why)) {
                return Fail(error, std::string(target.path) + ": " + why);
            }
        }
        it = cache.emplace(target.path, std::move(data)).first;
    }
    out = &it->second;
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
constexpr uint16_t kCatherineSkin = Rgb565(227, 197, 167);
constexpr uint16_t kJohnnySkin = Rgb565(188, 157, 123);
constexpr uint16_t kOrlandoSkin = Rgb565(192, 158, 123);
constexpr uint16_t kTobySkin = Rgb565(189, 156, 125);
constexpr uint16_t kEricaSkin = Rgb565(216, 176, 138);
constexpr uint16_t kMuttonSkin = Rgb565(162, 129, 93);

bool TargetFor(int character, int outfit, Target& target) {
    switch (character) {
    case 4:
        target = {"patch/character/eroglass/c04_40.gfs",
                  {{"c04_40_body.dds", kCatherineSkin}, {"c04_40_body_s.dds", kWhite}}};
        return true;
    case 5:
        target = {"patch/character/eroglass/c05_40.gfs",
                  {{"c05_40.dds", kJohnnySkin}, {"c05_40_light.dds", kWhite}}};
        return true;
    case 6:
        target = {"patch/character/eroglass/c06_40.gfs",
                  {{"c06_40.dds", kOrlandoSkin}, {"c06_40_s.dds", kWhite}}};
        return true;
    case 7:
        target = {outfit == 4 ? "patch/character/eroglass/c07_44.gfs" : "patch/character/eroglass/c07_40.gfs",
                  {{"c07_40.dds", kTobySkin}, {"c07_40s.dds", kWhite}}};
        return true;
    case 8:
        target = {"patch/character/eroglass/c08_40.gfs",
                  {{"Erica_body40_FB.dds", kEricaSkin}, {"Erica_body40_shFB.dds", kWhite}}};
        return true;
    case 9:
        if (outfit == 2) {
            target = {"patch/character/eroglass/c09_42.gfs",
                      {{"c09_40_390.dds", kMuttonSkin}, {"c09_40_390_s.dds", kWhite}}};
        } else {
            target = {outfit == 1 ? "patch/character/eroglass/c09_41.gfs" : "patch/character/eroglass/c09_40.gfs",
                      {{"c09_40.dds", kMuttonSkin}, {"c09_40_s.dds", kWhite}}};
        }
        return true;
    case 20:
        target = {"patch/character/eroglass/c20_40.gfs", {}};
        return true;
    default:
        return false;
    }
}

} // namespace

bool BuildModelEntries(const std::filesystem::path& app0, const prompts::CpkArchive& model,
                       std::vector<Replacement>& out, std::string* error) {
    prompts::CpkArchive patch;
    std::string why;
    if (!patch.Open(app0 / "data" / "Patch.cpk", &why)) return Fail(error, "Patch.cpk: " + why);
    std::map<std::string, Bytes> cache;
    Bytes source_c02;
    if (!ReadEntry(patch, "patch/character/eroglass/c02_40.gfs", source_c02, error)) return false;
    Bytes vincent_model = source_c02;
    if (!StripVincentClothes(vincent_model, error) || !CleanVincentModelTextures(vincent_model, error)) return false;
    Bytes rin_model;
    if (!ReadEntry(patch, "patch/character/eroglass/c20_40.gfs", rin_model, error) ||
        !StripRinClothes(rin_model, error))
        return false;
    const Target katherine{"character/03/c03_03.gfs", {}};
    const auto add = [&](const prompts::CpkEntry& entry, const Target& target) -> bool {
        const Bytes* bytes = nullptr;
        if (!CachedModel(patch, target, cache, bytes, error)) return false;
        out.emplace_back(entry.path, *bytes);
        return true;
    };
    for (const prompts::CpkEntry& entry : model.entries()) {
        const std::string lower = Lower(entry.path);
        int outfit = 0;
        const int character = CharacterModel(lower, &outfit);
        if (character < 0) continue;
        if (character == 3) {
            if (lower == "character/03/c03_03.gfs") continue;
            const Bytes* bytes = nullptr;
            if (!CachedModel(model, katherine, cache, bytes, error)) return false;
            out.emplace_back(entry.path, *bytes);
            continue;
        }
        if (character == 20) {
            out.emplace_back(entry.path, rin_model);
            continue;
        }
        if (character == 2) {
            if (outfit == 11) {
                Bytes target_bytes, patched;
                if (!ReadEntry(model, entry.path, target_bytes, error) ||
                    !BuildC02SpecialModel(target_bytes, source_c02, patched, error) ||
                    !StripVincentClothes(patched, error) || !CleanVincentModelTextures(patched, error))
                    return false;
                out.emplace_back(entry.path, std::move(patched));
                continue;
            }
            switch (outfit) {
            case 1: case 2: case 3: case 4: case 7: case 9: case 12: case 14:
            case 18: case 19: case 21: case 23: case 24:
                out.emplace_back(entry.path, vincent_model);
                break;
            default: {
                Bytes original;
                if (!ReadEntry(model, entry.path, original, error) || !StripVincentClothes(original, error) ||
                    !CleanVincentModelTextures(original, error))
                    return false;
                out.emplace_back(entry.path, std::move(original));
                break;
            }
            }
            continue;
        }
        Target target;
        if (!TargetFor(character, outfit, target)) continue;
        if (!add(entry, target)) return false;
    }
    const prompts::CpkEntry* title002 = model.Find("field/obj/m091_002.GMD");
    const prompts::CpkEntry* rin_title = model.Find("field/obj/m091_003.GMD");
    const prompts::CpkEntry* title004 = model.Find("field/obj/m091_004.GMD");
    const prompts::CpkEntry* title005 = model.Find("field/obj/m091_005.GMD");
    if (!title002) return Fail(error, "no field/obj/m091_002.GMD");
    if (!rin_title) return Fail(error, "no field/obj/m091_003.GMD");
    if (!title004) return Fail(error, "no field/obj/m091_004.GMD");
    if (!title005) return Fail(error, "no field/obj/m091_005.GMD");
    Bytes source_c03, source_c04, title002_bytes, title002_patched, rin_title_bytes, rin_patched, title004_bytes,
        title004_patched, title005_bytes, title005_patched;
    if (!ReadEntry(model, "character/03/c03_03.gfs", source_c03, error) ||
        !ReadEntry(patch, "patch/character/eroglass/c04_40.gfs", source_c04, error) ||
        !ReadEntry(model, title002->path, title002_bytes, error) ||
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
        !BuildTitle005Model(title005_bytes, source_c04, title005_patched, error))
        return false;
    out.emplace_back(title005->path, std::move(title005_patched));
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
};

uint64_t Fnv1a(const Bytes& data) {
    uint64_t hash = 1469598103934665603ull;
    for (const uint8_t byte : data) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    return hash;
}

bool PreparedSourcesFor(const std::filesystem::path& app0, PreparedSources*& out, std::string* error) {
    static std::map<std::string, PreparedSources> cache;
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
    if (!ReadEntry(patch, "patch/character/eroglass/c02_40.gfs", sources.c02, &why)) return failed(why);
    if (!ReadEntry(model, "character/03/c03_03.gfs", sources.c03, &why)) return failed(why);
    if (!ReadEntry(patch, "patch/character/eroglass/c04_40.gfs", sources.c04, &why)) return failed(why);
    if (!PaintedCatherineSkin(sources.c03, sources.catherine_skin, &why))
        return failed("Catherine skin: " + why);
    if (!PaintedRinSkin(sources.c03, sources.rin_skin, &why)) return failed("Rin skin: " + why);
    if (!PaintedKatherineSkin(sources.c04, sources.katherine_skin, &why))
        return failed("Katherine skin: " + why);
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
        return BuildC04SelectModel(input, sources.c04, sources.katherine_skin, out, error);
    if (member == "title/c20_characterselect.gmd")
        return BuildC20SelectModel(input, sources.c03, sources.rin_skin, out, error);
    return Fail(error, "unsupported character select model");
}

struct SelectCacheEntry {
    std::string member;
    uint64_t hash = 0;
    size_t size = 0;
    Bytes transformed;
};

} // namespace

const std::vector<std::string>& BaseEntryNames() {
    static const std::vector<std::string> entries = {
        "title/setting.apk",   "title/f_setting.apk", "title/g_setting.apk",
        "title/i_setting.apk", "title/s_setting.apk",
    };
    return entries;
}

bool ApplyBaseEntry(const std::filesystem::path& app0, std::string_view entry, Bytes& data, std::string* error) {
    if (!IsBaseEntry(entry)) return true;
    const std::string entry_name(entry);
    std::string why;
    std::optional<std::vector<prompts::Member>> members = prompts::ApkMembers(data, &why);
    if (!members) return Fail(error, entry_name + ": " + why);
    static std::vector<SelectCacheEntry> cache;
    static const char* const kMembers[] = {
        "title/c02_characterselect_normal.GMD",
        "title/c02_characterselect_sheep.GMD",
        "title/c03_characterselect.GMD",
        "title/c04_characterselect.GMD",
        "title/c20_characterselect.GMD",
    };
    PreparedSources* sources = nullptr;
    std::vector<std::pair<std::string, Bytes>> replacements;
    replacements.reserve(5);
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
        {"patch/character/puzzle/c20_30.gfs", 20},
    };
    std::vector<std::pair<std::string, Bytes>> built;
    built.reserve(5);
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
            if (!BuildC04PuzzleModel(*original, sources->c04, sources->katherine_skin, replacement, error))
                return false;
        } else {
            if (!BuildC20PuzzleModel(*original, sources->c03, sources->rin_skin, replacement, error)) return false;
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
