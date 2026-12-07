#include "header_art.h"

#include <algorithm>
#include <cmath>

namespace cfb {
namespace {

constexpr float kFocusY = 0.13f;
constexpr float kBrightness = 0.92f;
constexpr float kTitleSideOpacity = 0.3f;
constexpr float kFullOpacity = 1.0f;
constexpr float kRampStart = 0.28f;
constexpr float kRampEnd = 0.68f;
constexpr float kFloorStart = 0.7f;
constexpr float kFloorOpacity = 0.55f;

struct Weight {
    int source;
    float amount;
};

std::vector<std::vector<Weight>> AreaWeights(int source, int target) {
    std::vector<std::vector<Weight>> weights(static_cast<size_t>(target));
    const double ratio = double(source) / double(target);
    for (int i = 0; i < target; ++i) {
        const double begin = i * ratio, end = (i + 1) * ratio;
        for (int s = int(begin); s < source && s < end; ++s) {
            const double covered = std::min(end, s + 1.0) - std::max(begin, double(s));
            if (covered > 0.0) {
                weights[size_t(i)].push_back({s, float(covered / ratio)});
            }
        }
    }
    return weights;
}

float Smooth(float edge0, float edge1, float value) {
    const float t = std::clamp((value - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

HeaderArtCrop CoverHeaderArt(int width, int height, int target_width, int target_height, float focus_y) {
    if (width <= 0 || height <= 0 || target_width <= 0 || target_height <= 0) {
        return {0, 0, 0, 0};
    }
    const double target = double(target_width) / double(target_height);
    int crop_width = width;
    int crop_height = std::clamp(int(std::lround(double(width) / target)), 1, height);
    if (double(width) / double(height) > target) {
        crop_height = height;
        crop_width = std::clamp(int(std::lround(double(height) * target)), 1, width);
    }
    const float focus = std::clamp(focus_y, 0.0f, 1.0f);
    const int y = std::clamp(int(std::lround(focus * float(height) - float(crop_height) * 0.5f)), 0, height - crop_height);
    return {(width - crop_width) / 2, y, crop_width, crop_height};
}

std::vector<HeaderArtStrip> SplitHeaderArt(const HeaderArtRect& rect) {
    std::vector<HeaderArtStrip> strips;
    const float width = rect.max_x - rect.min_x;
    for (float x = 0.0f; x < width; x += float(kHeaderArtStripWidth)) {
        const float end = std::min(x + float(kHeaderArtStripWidth), width);
        strips.push_back({rect.min_x + x, rect.min_x + end, x / width, end / width});
    }
    return strips;
}

std::vector<uint8_t> ScaleArtRgba(const uint8_t* rgba, int width, int height, const HeaderArtCrop& crop, int out_width,
                                  int out_height) {
    if (!rgba || width <= 0 || height <= 0 || out_width <= 0 || out_height <= 0 || crop.width <= 0 || crop.height <= 0 ||
        crop.x < 0 || crop.y < 0 || crop.x + crop.width > width || crop.y + crop.height > height) {
        return {};
    }
    const auto across = AreaWeights(crop.width, out_width);
    const auto down = AreaWeights(crop.height, out_height);
    const size_t out_w = size_t(out_width), src_w = size_t(width), rows_in = size_t(crop.height);

    // Premultiplied, so that transparent texels add no colour to an edge.
    std::vector<float> rows(out_w * rows_in * 4);
    for (size_t y = 0; y < rows_in; ++y) {
        const uint8_t* source = rgba + ((size_t(crop.y) + y) * src_w + size_t(crop.x)) * 4;
        float* row = rows.data() + y * out_w * 4;
        for (size_t x = 0; x < out_w; ++x) {
            float* pixel = row + x * 4;
            for (const Weight& weight : across[x]) {
                const uint8_t* texel = source + size_t(weight.source) * 4;
                const float alpha = texel[3] / 255.0f * weight.amount;
                pixel[0] += texel[0] * alpha;
                pixel[1] += texel[1] * alpha;
                pixel[2] += texel[2] * alpha;
                pixel[3] += alpha;
            }
        }
    }

    std::vector<uint8_t> out(out_w * size_t(out_height) * 4);
    std::vector<float> sum(out_w * 4);
    for (size_t y = 0; y < size_t(out_height); ++y) {
        std::fill(sum.begin(), sum.end(), 0.0f);
        for (const Weight& weight : down[y]) {
            const float* row = rows.data() + size_t(weight.source) * out_w * 4;
            for (size_t i = 0; i < sum.size(); ++i) {
                sum[i] += row[i] * weight.amount;
            }
        }
        uint8_t* target = out.data() + y * out_w * 4;
        for (size_t x = 0; x < out_w; ++x) {
            const float* pixel = sum.data() + x * 4;
            const float alpha = std::clamp(pixel[3], 0.0f, 1.0f);
            for (size_t c = 0; c < 3; ++c) {
                target[x * 4 + c] = alpha > 0.0f ? uint8_t(std::clamp(pixel[c] / alpha + 0.5f, 0.0f, 255.0f)) : 0;
            }
            target[x * 4 + 3] = uint8_t(alpha * 255.0f + 0.5f);
        }
    }
    return out;
}

float HeaderArtOpacity(float across, float down) {
    const float ramp = kTitleSideOpacity + (kFullOpacity - kTitleSideOpacity) * Smooth(kRampStart, kRampEnd, across);
    const float floor = 1.0f - (1.0f - kFloorOpacity) * Smooth(kFloorStart, 1.0f, down);
    return std::clamp(ramp * floor, 0.0f, 1.0f);
}

void ShadeHeaderArt(std::vector<uint8_t>& rgba, int width, int height) {
    if (width <= 0 || height <= 0 || rgba.size() != size_t(width) * size_t(height) * 4) {
        return;
    }
    for (int y = 0; y < height; ++y) {
        const float down = (float(y) + 0.5f) / float(height);
        for (int x = 0; x < width; ++x) {
            uint8_t* pixel = rgba.data() + (size_t(y) * size_t(width) + size_t(x)) * 4;
            const float opacity = HeaderArtOpacity((float(x) + 0.5f) / float(width), down);
            for (int c = 0; c < 3; ++c) {
                pixel[c] = uint8_t(float(pixel[c]) * kBrightness + 0.5f);
            }
            pixel[3] = uint8_t(float(pixel[3]) * opacity + 0.5f);
        }
    }
}

std::vector<uint8_t> BuildHeaderArt(const uint8_t* rgba, int width, int height, int out_width, int out_height) {
    const HeaderArtCrop crop = CoverHeaderArt(width, height, out_width, out_height, kFocusY);
    std::vector<uint8_t> art = ScaleArtRgba(rgba, width, height, crop, out_width, out_height);
    ShadeHeaderArt(art, out_width, out_height);
    return art;
}

} // namespace cfb
