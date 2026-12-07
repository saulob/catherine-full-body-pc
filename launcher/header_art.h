// How assets/launcher/header-art.png is cropped, shaded and drawn behind the launcher's header.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace cfb {

inline constexpr int kHeaderArtStripWidth = 128;

struct HeaderArtRect {
    float min_x, min_y, max_x, max_y;
};

struct HeaderArtStrip {
    float min_x, max_x, min_u, max_u;
};

struct HeaderArtCrop {
    int x, y, width, height;
};

// Largest part of the picture with the target's shape (no stretch); its height is centred on `focus_y` (0 top, 1 bottom).
// Empty on bad input.
HeaderArtCrop CoverHeaderArt(int width, int height, int target_width, int target_height, float focus_y);

// SDL's software renderer, the launcher's on Windows, drops triangles whose texture width times area overflows an int.
std::vector<HeaderArtStrip> SplitHeaderArt(const HeaderArtRect& rect);

// Area-averaged RGBA of `crop` at the size it is shown: that renderer samples without filtering. Empty on bad input.
std::vector<uint8_t> ScaleArtRgba(const uint8_t* rgba, int width, int height, const HeaderArtCrop& crop, int out_width,
                                  int out_height);

// How much of the picture shows at a point of the header (0..1 across and down): faint under the title, full on the right.
float HeaderArtOpacity(float across, float down);

// Darkens the picture to the launcher's plum and fades it by HeaderArtOpacity.
void ShadeHeaderArt(std::vector<uint8_t>& rgba, int width, int height);

// The picture of `image` ready to draw over a header of out_width x out_height pixels. Empty on bad input.
std::vector<uint8_t> BuildHeaderArt(const uint8_t* rgba, int width, int height, int out_width, int out_height);

} // namespace cfb
