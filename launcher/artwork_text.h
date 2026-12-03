// Brazilian Portuguese (pt-BR) lettering for the game's baked-text artwork (SPR0 sprite sheets, DDS textures and APK
// members holding them). Each recipe (localization/pt-BR/artwork/*.json, embedded at build time) names a resource, the
// size and CRC32 of its English, French, German, Italian and Spanish variants, and, for every label to change, the
// sprite rectangle, where the English lettering is cleared and the letters or letter runs of the variants the
// Portuguese word is composed from. The pixels come from the player's own archives at start; the recipes are numbers.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "controller_prompts.h"
#include "embedded_file.h"
#include "prompt_archive.h"

namespace cfb::artwork {

using Bytes = prompts::Bytes;

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
};

// A stretch of a variant's lettering: the ink of `box` whose sheared column (x + slant * (y - bottom of the box)) is in
// [from, to), set after the previous piece with `gap` pixels between them, its source row `base` (the baseline at its
// left edge) on the label's baseline. A piece with
// `on` set is a diacritic over (or, `below`, under) the letter of piece `on` whose sheared columns are in `at`: cut from
// a variant, or, with `draw`, drawn in the lettering's colour.
struct Piece {
    char lang = 'E';
    std::optional<Rect> box;  // default: the label's rectangle
    std::optional<std::pair<int, int>> rows; // [top, bottom) of the box to cut from; the columns keep the box's shear
    std::optional<int> base;  // source baseline row; default: the lowest row of the piece's ink
    double from = -1e9, to = 1e9;
    int gap = 0, dy = 0, dx = 0;
    int scale = 1000; // per mille
    std::vector<Rect> erase;
    int on = -1;
    double at_from = -1e9, at_to = 1e9;
    bool below = false;
    bool whole = false; // only the letters wholly inside the box and the columns
    std::string draw; // tilde, acute, grave, circumflex, cedilla, ring (a letter o, beside its host with dx)
    int size = 0, stroke = 0;
    std::string donor; // cut from the recipe's donor of that name instead of a variant
    std::vector<std::pair<int, int>> keep; // when set, only the cut's ink within 2 pixels of one of these source pixels
    bool flip_x = false, flip_y = false; // mirrored after the cut (both: turned half a turn), its baseline its lowest ink
    int rotate = 0; // tenths of a degree, clockwise, about the middle of the cut's baseline (lettering set on an arc)
    // When set, the piece goes where it lies in its own texture relative to the first piece, moved by this, not kerned.
    std::optional<std::pair<int, int>> shift;
    std::optional<std::array<uint8_t, 3>> tint; // the cut's colour replaced, its alpha kept
    // When set, only the ink inside this polygon (source pixels): a letter parted from the joined script around it.
    std::vector<std::pair<double, double>> clip;
    // The cut's colour channels times tone.first per mille plus tone.second: a letter moved along a graded lettering.
    std::optional<std::pair<int, int>> tone;
    // A letter the variants lack, drawn from strokes (glyph coordinates: pixels at the source's scale, y down; `base` is
    // its baseline row) and then cut like a texture's letter.
    struct Glyph {
        struct Stroke {
            std::vector<std::pair<double, double>> path; // a polyline, or the points of an arc
            std::vector<double> width;                   // one, or one per point of the path
            // With `along` (a source stroke's spine in the piece's texture, `half` its half width) the stroke's pixels are
            // that stroke's, bent along the path: its brush texture, edges and ends. Otherwise drawn in `color`.
            std::vector<std::pair<double, double>> along;
            double half = 0;
        };
        std::vector<Stroke> strokes;
        std::optional<std::array<uint8_t, 3>> color; // default: the fill of the label's lettering in the source
        int rough = 0;                               // drawn edges' noise, tenths of a pixel
        int seed = 1;
        double slant = 0; // the strokes sheared by this (x += slant * (base - y))
    };
    std::optional<Glyph> glyph;
};

// Artwork painted over a polygon of the texture (after the clear, before the lettering): the colour `fill`, or the source
// texture (a variant, or a donor) seen through a scaling by `scale` per mille about `center` and a move by `shift`, its
// pixels sampled bilinearly. The polygon is grown by `grow` pixels (round corners) and its edge ramps over twice
// `feather`. blend: replace; max (the more opaque pixel wins: ground made whole around new holes); min (the less
// opaque wins: holes punched with the source's own edges and shading).
struct Patch {
    std::vector<std::pair<double, double>> points;
    double grow = 0, feather = 0.5;
    std::optional<std::array<uint8_t, 4>> fill;
    char lang = 'E';
    std::string donor;
    std::pair<double, double> center{0, 0}, shift{0, 0};
    int scale = 1000;
    std::string blend = "replace";
    // A copy's red, green and blue times tone[0..2] per mille plus tone[3..5]: ground taken from a lighter or darker place.
    std::optional<std::array<int, 6>> tone;
    bool flip_x = false, flip_y = false; // the copy mirrored about `center` (ground carried across an edge seamlessly)
};

struct Label {
    std::string text;
    uint32_t texture = 1;
    int sprite = 0; // 0: none (a plain DDS)
    Rect rect;
    // The sprite moved to this free rectangle of its texture and drawn at its size, as the European builds do for
    // longer words; the label is set there.
    std::optional<Rect> place;
    // Added to the sprite's quad offset (its entry's 0x30 and 0x34, where the game draws it from its position) and to the
    // `twins`' (sprites drawn over it from the same rectangle): letters set in slots the game places spread evenly.
    std::optional<std::pair<int, int>> offset;
    std::vector<int> twins;
    // The part of the rectangle the game shows (a model's UV box, the room between the arrows drawn beside it): the
    // lettering is scaled to fit inside it.
    std::optional<Rect> visible;
    // rect: transparent; letters: the ink lying wholly inside; median: the variants' common background; shade: the
    // glow's shade, opaque; fill: the colour `fill`; union: the most opaque of the variants (a ground whose holes, the
    // lettering, differ between them, made whole for a knockout label); darkest: each pixel the variants' darkest (light
    // lettering they place differently taken off an opaque ground); inpaint: the ground around each rectangle carried
    // across it (lettering on a smooth ground no variant lacks); heal: see `heal`; none
    std::string clear = "rect";
    // Clear "heal" [luminance, alpha]: in the clear rectangles the pixels darker than the luminance (0-255) and less opaque
    // than the alpha are refilled from the other translucent pixels around them, and the pixels at least that opaque
    // (paint over the lettering) stay over the new lettering. A negative luminance -s: the pixels more saturated than s
    // (0-255) instead (coloured lettering on a duller ground).
    std::optional<std::pair<int, int>> heal;
    std::vector<Rect> clear_rects; // default: the rectangle
    uint8_t fill[4] = {0, 0, 0, 255};
    std::vector<Rect> fill_rects; // painted `fill` after the clear (within the rectangle): holes all the variants share
    double slant = 0, rise = 0;
    std::optional<std::pair<int, int>> anchor; // default: where the first piece sits in its own texture
    std::string align = "left"; // left, center, right
    int margin = 2, ink = 24, min_fragment = 40, max_scale = 1000;
    int halo = 3; // how far (pixels) the faint ink around the cut letters is kept: their soft edge or glow
    // Lettering punched out of a ground (a white disk): the pieces are cut from the ground's holes and the set label is
    // cut out of the texture; clear "fill" paints the ground over the old holes first.
    bool knockout = false;
    std::optional<std::pair<int, int>> shadow; // offset of the lettering's shadow, for drawn diacritics
    std::vector<Piece> pieces;
    std::vector<Patch> patches; // a label may be patches alone (artwork moved and remade, no pieces)
    // Lettering over a soft shadow that is knocked out under it: the pieces are cut as their fill alone (a pixel's share
    // from its luminance between `shade` and `fill`, `full` the fill's own alpha) and the shadow is made again around the
    // set label, `gain` times a Gaussian blur (sigma in pixels) of the fill, at most `cap`, moved by (dx, dy). A light
    // glow on an opaque ground: `floor` the luminance where the fill starts, `ground` the colour clear "shade" paints.
    struct Glow {
        std::array<uint8_t, 3> fill{255, 255, 255}, shade{0, 0, 0};
        std::optional<std::array<uint8_t, 3>> ground;
        double sigma = 5;
        int gain = 490, cap = 255, full = 255, dx = 0, dy = 0, floor = -1;
        bool own = false; // the pieces keep their own colours and alpha (a textured fill); only the glow is made again
                          // (with `floor`, their alpha is the share of their luminance above it: a dark shadow dropped)
        double sigma_x = 0; // across, when not `sigma` (a glow smeared sideways)
        // When set, the shade varies as the original's did: each pixel the colour of the English sprite's glow around it
        // (its pixels darker than `floor`, weighted by alpha, blurred by this sigma), `shade` where it had none.
        double tones = 0;
        // The pieces' share by their saturation above `floor` (0-255) instead of their luminance: coloured lettering cut
        // from its white outline and glow, which are made again.
        bool chroma = false;
    };
    std::optional<Glow> glow;
};

struct Source {
    char lang = 'E';
    std::string entry;
    std::string member; // when the variant's APK member has its own name
    uint32_t size = 0, crc = 0;
};

// Another resource of the same archive whose lettering pieces may be cut from (another texture in the same font).
struct Donor {
    std::string name, entry, member; // member: an APK member or a GMD model's texture
    uint32_t texture = 1, size = 0, crc = 0;
};

// member: an APK member or, for a GMD model, the name of its texture to paint.
struct Recipe {
    std::string name; // the recipe file
    std::string archive, entry, member;
    std::vector<Source> sources;
    std::vector<Donor> donors;
    std::vector<Label> labels;
};

struct Plan {
    std::vector<Recipe> recipes;
    std::vector<std::string> errors;
};

std::span<const EmbeddedFile> EmbeddedPtBrArtwork();
Plan ParsePlan(std::span<const EmbeddedFile> files);
// The embedded recipes, parsed once.
const Plan& PtBrPlan();

// Model.cpk's recipes are painted into the title scene's overlay of that archive (exit_game_art), not the translation's.
inline constexpr char kModelArchive[] = "data/Model.cpk";

// Archive (relative to app0, "data/Base.cpk") -> the entries the plan paints.
std::map<std::string, std::set<std::string>> Targets(const Plan& plan);

// Paints `data`, the bytes the overlay will serve for `entry` of `archive` (the original or already patched), with every
// recipe for it, the variants read from `cpk`. A recipe whose inputs are not the supported game's is skipped; `log`
// gets one line per recipe. True when `data` changed.
bool Apply(const Plan& plan, const prompts::CpkArchive& cpk, std::string_view archive, std::string_view entry, Bytes& data,
           std::vector<std::string>* log);
// Apply with the embedded recipes, its lines printed to the log.
bool ApplyPtBr(const prompts::CpkArchive& cpk, std::string_view archive, std::string_view entry, Bytes& data);

// Decoded texture of an entry, for checks and previews.
struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba; // straight alpha
};
struct TextureInfo {
    uint32_t width = 0, height = 0, levels = 0;
    std::string format; // DXT1, DXT3, DXT5, RGBA8
    size_t dds_offset = 0, dds_size = 0, data_offset = 0; // within the payload (the APK member decompressed)
};
// The payload of an entry: the entry itself, its APK member decompressed, or the DDS of a GMD model's texture.
std::optional<Bytes> Payload(std::span<const uint8_t> entry, const std::string& member, std::string* error);
// Texture `id` of an SPR0 payload, the id-th texture (from 1) of a GFS0 model, or the payload itself when it is a DDS.
std::optional<TextureInfo> FindTexture(std::span<const uint8_t> payload, uint32_t id, std::string* error);
Image DecodeLevel(std::span<const uint8_t> payload, const TextureInfo& texture, uint32_t level);
// The rectangle of sprite `id` in an SPR0 payload.
std::optional<Rect> SpriteRect(std::span<const uint8_t> payload, int id);
// A glyph piece's strokes drawn on a canvas, `source` the texture its transplanted strokes come from; `origin` receives
// the canvas pixel of glyph coordinate (0, 0). `fallback` colours drawn strokes without a colour of their own.
Image DrawGlyph(const Piece::Glyph& glyph, int base, const Image& source, const std::array<uint8_t, 3>& fallback,
                std::pair<int, int>* origin);
// A patch painted into `target` within `clip`; `source` is the texture it copies (unused for a fill).
void PaintPatch(Image& target, const Patch& patch, const Image* source, const Rect& clip);

} // namespace cfb::artwork
