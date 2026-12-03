#include "prompt_texture.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace cfb::prompts {
namespace {

void Unpack565(uint16_t c, int rgb[3]) {
    const int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    rgb[0] = (r << 3) | (r >> 2);
    rgb[1] = (g << 2) | (g >> 4);
    rgb[2] = (b << 3) | (b >> 2);
}

uint16_t Pack565(const float rgb[3]) {
    const auto q = [](float v, int max) { return std::clamp(int(std::lround(v / 255.0f * float(max))), 0, max); };
    return uint16_t(q(rgb[0], 31) << 11 | q(rgb[1], 63) << 5 | q(rgb[2], 31));
}

void AlphaPalette(int a0, int a1, int out[8]) {
    out[0] = a0;
    out[1] = a1;
    if (a0 > a1) {
        for (int i = 1; i < 7; ++i) out[i + 1] = ((7 - i) * a0 + i * a1) / 7;
    } else {
        for (int i = 1; i < 5; ++i) out[i + 1] = ((5 - i) * a0 + i * a1) / 5;
        out[6] = 0;
        out[7] = 255;
    }
}

void ColorPalette(uint16_t c0, uint16_t c1, int out[4][3]) {
    Unpack565(c0, out[0]);
    Unpack565(c1, out[1]);
    for (int k = 0; k < 3; ++k) {
        if (c0 > c1) {
            out[2][k] = (2 * out[0][k] + out[1][k]) / 3;
            out[3][k] = (out[0][k] + 2 * out[1][k]) / 3;
        } else {
            out[2][k] = (out[0][k] + out[1][k]) / 2;
            out[3][k] = 0;
        }
    }
}

// The alpha half: indices for one palette, and its squared error.
long FitAlpha(const uint8_t rgba[64], int a0, int a1, uint8_t out[8]) {
    int palette[8];
    AlphaPalette(a0, a1, palette);
    uint64_t bits = 0;
    long error = 0;
    for (int i = 0; i < 16; ++i) {
        int best = 0;
        long best_error = 1L << 30;
        for (int k = 0; k < 8; ++k) {
            const long d = long(rgba[i * 4 + 3]) - palette[k];
            if (d * d < best_error) {
                best_error = d * d;
                best = k;
            }
        }
        error += best_error;
        bits |= uint64_t(best) << (3 * i);
    }
    out[0] = uint8_t(a0);
    out[1] = uint8_t(a1);
    for (int i = 0; i < 6; ++i) out[2 + i] = uint8_t(bits >> (8 * i));
    return error;
}

void EncodeAlpha(const uint8_t rgba[64], uint8_t out[8]) {
    int lo = 255, hi = 0, lo_inner = 255, hi_inner = 0;
    for (int i = 0; i < 16; ++i) {
        const int a = rgba[i * 4 + 3];
        lo = std::min(lo, a);
        hi = std::max(hi, a);
        if (a != 0 && a != 255) {
            lo_inner = std::min(lo_inner, a);
            hi_inner = std::max(hi_inner, a);
        }
    }
    if (lo == hi) {
        FitAlpha(rgba, hi, lo, out);
        return;
    }
    uint8_t six[8];
    const long eight_error = FitAlpha(rgba, hi, lo, out);
    if (lo_inner > hi_inner) {
        lo_inner = hi_inner = lo == 0 ? hi : lo;
    }
    if (FitAlpha(rgba, lo_inner, hi_inner, six) < eight_error) std::memcpy(out, six, 8);
}

// The color half for two endpoints: indices and the alpha-weighted squared error.
long FitColor(const uint8_t rgba[64], uint16_t c0, uint16_t c1, uint8_t out[8]) {
    if (c0 < c1) std::swap(c0, c1);
    int palette[4][3];
    ColorPalette(c0, c1, palette);
    const int choices = c0 > c1 ? 4 : 3;
    uint32_t bits = 0;
    long error = 0;
    for (int i = 0; i < 16; ++i) {
        int best = 0;
        long best_error = 1L << 30;
        for (int k = 0; k < choices; ++k) {
            long d = 0;
            for (int c = 0; c < 3; ++c) {
                const long v = long(rgba[i * 4 + c]) - palette[k][c];
                d += v * v;
            }
            if (d < best_error) {
                best_error = d;
                best = k;
            }
        }
        error += best_error * (rgba[i * 4 + 3] + 1);
        bits |= uint32_t(best) << (2 * i);
    }
    out[0] = uint8_t(c0);
    out[1] = uint8_t(c0 >> 8);
    out[2] = uint8_t(c1);
    out[3] = uint8_t(c1 >> 8);
    std::memcpy(out + 4, &bits, 4);
    return error;
}

void EncodeColor(const uint8_t rgba[64], uint8_t out[8]) {
    // Pixels nobody sees do not steer the endpoints.
    float weights[16], mean[3] = {}, total = 0;
    for (int i = 0; i < 16; ++i) {
        weights[i] = rgba[i * 4 + 3] ? float(rgba[i * 4 + 3]) : 0.01f;
        total += weights[i];
        for (int c = 0; c < 3; ++c) mean[c] += weights[i] * rgba[i * 4 + c];
    }
    for (float& m : mean) m /= total;
    float cov[6] = {};
    for (int i = 0; i < 16; ++i) {
        float d[3];
        for (int c = 0; c < 3; ++c) d[c] = rgba[i * 4 + c] - mean[c];
        cov[0] += weights[i] * d[0] * d[0];
        cov[1] += weights[i] * d[0] * d[1];
        cov[2] += weights[i] * d[0] * d[2];
        cov[3] += weights[i] * d[1] * d[1];
        cov[4] += weights[i] * d[1] * d[2];
        cov[5] += weights[i] * d[2] * d[2];
    }
    float axis[3] = {1, 1, 1};
    for (int iteration = 0; iteration < 8; ++iteration) {
        const float x = cov[0] * axis[0] + cov[1] * axis[1] + cov[2] * axis[2];
        const float y = cov[1] * axis[0] + cov[3] * axis[1] + cov[4] * axis[2];
        const float z = cov[2] * axis[0] + cov[4] * axis[1] + cov[5] * axis[2];
        const float length = std::sqrt(x * x + y * y + z * z);
        if (length < 1e-6f) break;
        axis[0] = x / length;
        axis[1] = y / length;
        axis[2] = z / length;
    }
    float lo = 1e9f, hi = -1e9f;
    float box_lo[3] = {255, 255, 255}, box_hi[3] = {0, 0, 0};
    for (int i = 0; i < 16; ++i) {
        if (!rgba[i * 4 + 3] && total > 0.5f) continue;
        float t = 0;
        for (int c = 0; c < 3; ++c) {
            t += (rgba[i * 4 + c] - mean[c]) * axis[c];
            box_lo[c] = std::min(box_lo[c], float(rgba[i * 4 + c]));
            box_hi[c] = std::max(box_hi[c], float(rgba[i * 4 + c]));
        }
        lo = std::min(lo, t);
        hi = std::max(hi, t);
    }
    if (lo > hi) lo = hi = 0;
    float a[3], b[3];
    for (int c = 0; c < 3; ++c) {
        a[c] = std::clamp(mean[c] + axis[c] * hi, 0.0f, 255.0f);
        b[c] = std::clamp(mean[c] + axis[c] * lo, 0.0f, 255.0f);
    }
    uint8_t candidate[8];
    long best = FitColor(rgba, Pack565(a), Pack565(b), out);
    if (box_lo[0] <= box_hi[0] && FitColor(rgba, Pack565(box_hi), Pack565(box_lo), candidate) < best) {
        std::memcpy(out, candidate, 8);
    }
}

} // namespace

void DecodeBc3Block(const uint8_t* block, uint8_t rgba[64]) {
    int alpha[8];
    AlphaPalette(block[0], block[1], alpha);
    uint64_t alpha_bits = 0;
    for (int i = 0; i < 6; ++i) alpha_bits |= uint64_t(block[2 + i]) << (8 * i);
    const uint16_t c0 = uint16_t(block[8] | block[9] << 8), c1 = uint16_t(block[10] | block[11] << 8);
    int colors[4][3];
    ColorPalette(c0, c1, colors);
    uint32_t color_bits;
    std::memcpy(&color_bits, block + 12, 4);
    for (int i = 0; i < 16; ++i) {
        const int c = (color_bits >> (2 * i)) & 3;
        for (int k = 0; k < 3; ++k) rgba[i * 4 + k] = uint8_t(colors[c][k]);
        rgba[i * 4 + 3] = uint8_t(alpha[(alpha_bits >> (3 * i)) & 7]);
    }
}

void EncodeBc3Block(const uint8_t rgba[64], uint8_t* block) {
    EncodeAlpha(rgba, block);
    EncodeColor(rgba, block + 8);
}

std::vector<uint8_t> DecodeBc3Region(std::span<const uint8_t> surface, uint32_t width, uint32_t height, uint32_t x,
                                     uint32_t y, uint32_t w, uint32_t h) {
    if (width % 4 || height % 4 || w == 0 || h == 0 || x > width || w > width - x || y > height || h > height - y ||
        surface.size() < uint64_t(width) * height || uint64_t(w) * h > SIZE_MAX / 4) {
        return {};
    }
    std::vector<uint8_t> rgba(size_t(w) * h * 4);
    for (uint32_t by = y / 4; by <= (y + h - 1) / 4; ++by) {
        for (uint32_t bx = x / 4; bx <= (x + w - 1) / 4; ++bx) {
            uint8_t pixels[64];
            DecodeBc3Block(surface.data() + (size_t(by) * (width / 4) + bx) * 16, pixels);
            const uint32_t left = std::max(x, bx * 4), right = std::min(x + w, bx * 4 + 4);
            for (uint32_t row = std::max(y, by * 4); row < std::min(y + h, by * 4 + 4); ++row) {
                std::memcpy(rgba.data() + (size_t(row - y) * w + left - x) * 4,
                            pixels + ((row - by * 4) * 4 + left - bx * 4) * 4, (right - left) * 4);
            }
        }
    }
    return rgba;
}

bool ReplaceBc3Region(std::span<uint8_t> surface, uint32_t width, uint32_t height, uint32_t x, uint32_t y, uint32_t w,
                      uint32_t h, std::span<const uint8_t> rgba) {
    if (width % 4 || height % 4 || w == 0 || h == 0 || x > width || w > width - x || y > height || h > height - y ||
        rgba.size() != size_t(w) * h * 4 || surface.size() < size_t(width) * height) {
        return false;
    }
    const uint32_t blocks_wide = width / 4;
    for (uint32_t by = y / 4; by <= (y + h - 1) / 4; ++by) {
        for (uint32_t bx = x / 4; bx <= (x + w - 1) / 4; ++bx) {
            uint8_t* block = surface.data() + (size_t(by) * blocks_wide + bx) * 16;
            uint8_t pixels[64];
            DecodeBc3Block(block, pixels);
            for (uint32_t py = 0; py < 4; ++py) {
                for (uint32_t px = 0; px < 4; ++px) {
                    const uint32_t sx = bx * 4 + px, sy = by * 4 + py;
                    if (sx < x || sx >= x + w || sy < y || sy >= y + h) continue;
                    std::memcpy(pixels + (py * 4 + px) * 4, rgba.data() + (size_t(sy - y) * w + (sx - x)) * 4, 4);
                }
            }
            EncodeBc3Block(pixels, block);
        }
    }
    return true;
}

} // namespace cfb::prompts
