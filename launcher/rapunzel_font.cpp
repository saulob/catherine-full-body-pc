#include "rapunzel_font.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "rapunzel_font_ptbr.h"

namespace cfb::rapunzel_font {
namespace {

constexpr int kCell = CFB_RAPUNZEL_CELL;
constexpr size_t kHeader = 128;
constexpr size_t kBlocksPerRow = kWidth / 4;
constexpr size_t kFileSize = kHeader + size_t(kWidth) * kHeight; // DXT5: one byte per pixel
// Capitals stand on row 28 from row 2; an accent takes rows 0-4 and a row of space, so the letter starts on row 6.
constexpr int kAccentBottom = 4, kCapitalTop = 6, kLowercaseGap = 2;

using Row = std::array<bool, kCell>;
using Glyph = std::array<Row, kCell>;

struct Mark {
    int width, height;
    const char* rows[5];
};

constexpr Mark kAcute = {11, 5, {".....######", "....######.", "..#######..", ".######....", "######....."}};
constexpr Mark kGrave = {11, 5, {"######.....", ".######....", "..#######..", "....######.", ".....######"}};
constexpr Mark kCircumflex = {16, 5, {".....######.....", "...##########...", ".######..######.", "######....######",
                                      "####........####"}};
constexpr Mark kTilde = {16, 4, {"..######....####", "###########.####", "####.###########", "####....######.."}};
constexpr Mark kCedilla = {9, 5, {"...######", "......###", "......###", ".#######.", ".######.."}};

template <typename T>
std::optional<T> Fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return std::nullopt;
}

uint32_t U32(std::span<const uint8_t> d, size_t at) {
    return uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 | uint32_t(d[at + 3]) << 24;
}

bool CheckSheet(std::span<const uint8_t> dds, std::string* error) {
    if (dds.size() != kFileSize || std::memcmp(dds.data(), "DDS ", 4) != 0 || U32(dds, 4) != 124 ||
        U32(dds, 12) != kHeight || U32(dds, 16) != kWidth || U32(dds, 28) > 1 || std::memcmp(dds.data() + 84, "DXT5", 4) != 0) {
        if (error) *error = "font/rapunzel_font02.dds is not the 512 x 256 DXT5 sheet";
        return false;
    }
    return true;
}

// The 16 alpha values of a DXT5 block.
std::array<uint8_t, 16> BlockAlpha(const uint8_t* block) {
    const unsigned a0 = block[0], a1 = block[1];
    std::array<unsigned, 8> palette = {a0, a1};
    if (a0 > a1) {
        for (unsigned i = 1; i < 7; ++i) palette[i + 1] = ((7 - i) * a0 + i * a1) / 7;
    } else {
        for (unsigned i = 1; i < 5; ++i) palette[i + 1] = ((5 - i) * a0 + i * a1) / 5;
        palette[6] = 0;
        palette[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= uint64_t(block[2 + i]) << (8 * i);
    std::array<uint8_t, 16> alpha{};
    for (int i = 0; i < 16; ++i) alpha[size_t(i)] = uint8_t(palette[(bits >> (3 * i)) & 7]);
    return alpha;
}

Glyph CellGlyph(const std::vector<uint8_t>& alpha, int cell) {
    const int x0 = cell % CFB_RAPUNZEL_COLUMNS * kCell, y0 = cell / CFB_RAPUNZEL_COLUMNS * kCell;
    Glyph g{};
    for (int y = 0; y < kCell; ++y)
        for (int x = 0; x < kCell; ++x) g[size_t(y)][size_t(x)] = alpha[size_t(y0 + y) * kWidth + size_t(x0 + x)] >= 128;
    return g;
}

struct Box {
    int left = kCell, right = -1, top = kCell, bottom = -1;
};

Box InkBox(const Glyph& g) {
    Box b;
    for (int y = 0; y < kCell; ++y)
        for (int x = 0; x < kCell; ++x)
            if (g[size_t(y)][size_t(x)]) {
                b.left = std::min(b.left, x);
                b.right = std::max(b.right, x);
                b.top = std::min(b.top, y);
                b.bottom = std::max(b.bottom, y);
            }
    return b;
}

// The letter `remove` rows shorter, standing on the same row: rows are dropped from its longest runs of repeated rows
// (the middle one of the run nearest the letter's middle first), so bars, corners and serifs keep their pixels.
Glyph Shorten(const Glyph& g, const Box& box, int remove) {
    std::vector<Row> body(g.begin() + box.top, g.begin() + box.bottom + 1);
    for (int n = 0; n < remove; ++n) {
        size_t best_start = 0, best_length = 0;
        double best_distance = 0;
        for (size_t s = 0; s < body.size();) {
            size_t e = s + 1;
            while (e < body.size() && body[e] == body[s]) ++e;
            const size_t length = e - s;
            const double distance = std::abs(double(s) + double(length) / 2 - double(body.size()) / 2);
            if (length > best_length || (length == best_length && distance < best_distance)) {
                best_start = s;
                best_length = length;
                best_distance = distance;
            }
            s = e;
        }
        body.erase(body.begin() + std::ptrdiff_t(best_start + best_length / 2));
    }
    Glyph out{};
    const size_t top = size_t(box.bottom) + 1 - body.size();
    for (size_t y = 0; y < body.size(); ++y) out[top + y] = body[y];
    return out;
}

bool Stamp(Glyph& g, const Mark& mark, int x0, int y0) {
    if (x0 < 0 || y0 < 0 || x0 + mark.width > kCell || y0 + mark.height > kCell) return false;
    for (int y = 0; y < mark.height; ++y)
        for (int x = 0; x < mark.width; ++x)
            if (mark.rows[y][x] == '#') g[size_t(y0 + y)][size_t(x0 + x)] = true;
    return true;
}

std::optional<Glyph> Compose(const Glyph& base, bool capital, uint8_t mark_kind, std::string* error) {
    const Box box = InkBox(base);
    if (box.right < 0) return Fail<Glyph>(error, "a Rapunzel base letter is empty");
    const int doubled_middle = box.left + box.right + 1;
    if (mark_kind == CFB_RAPUNZEL_CEDILLA) {
        Glyph g = base;
        if (!Stamp(g, kCedilla, (doubled_middle - kCedilla.width) / 2 + 1, box.bottom + 1))
            return Fail<Glyph>(error, "the cedilla does not fit its cell");
        return g;
    }
    const Mark* mark = mark_kind == CFB_RAPUNZEL_ACUTE        ? &kAcute
                       : mark_kind == CFB_RAPUNZEL_GRAVE      ? &kGrave
                       : mark_kind == CFB_RAPUNZEL_CIRCUMFLEX ? &kCircumflex
                       : mark_kind == CFB_RAPUNZEL_TILDE      ? &kTilde
                                                              : nullptr;
    if (!mark) return Fail<Glyph>(error, "unknown Rapunzel accent");
    Glyph g = base;
    int y0 = box.top - kLowercaseGap - mark->height;
    if (capital) {
        if (box.top < kCapitalTop) g = Shorten(base, box, kCapitalTop - box.top);
        y0 = kAccentBottom + 1 - mark->height;
    }
    if (!Stamp(g, *mark, (doubled_middle - mark->width) / 2, y0)) return Fail<Glyph>(error, "an accent does not fit its cell");
    return g;
}

// White DXT5 blocks whose alpha is exactly 255 on the glyph and 0 elsewhere, like the sheet's own.
void EncodeCell(prompts::Bytes& dds, int cell, const Glyph& g) {
    const size_t bx0 = size_t(cell % CFB_RAPUNZEL_COLUMNS * kCell / 4), by0 = size_t(cell / CFB_RAPUNZEL_COLUMNS * kCell / 4);
    for (size_t by = 0; by < kCell / 4; ++by)
        for (size_t bx = 0; bx < kCell / 4; ++bx) {
            uint8_t* block = dds.data() + kHeader + ((by0 + by) * kBlocksPerRow + bx0 + bx) * 16;
            uint64_t bits = 0;
            for (size_t i = 0; i < 16; ++i)
                if (!g[by * 4 + i / 4][bx * 4 + i % 4]) bits |= uint64_t(1) << (3 * i); // index 1: alpha1 = 0
            block[0] = 255;
            block[1] = 0;
            for (int i = 0; i < 6; ++i) block[2 + i] = uint8_t(bits >> (8 * i));
            std::memset(block + 8, 0xff, 4); // both colours white
            std::memset(block + 12, 0, 4);
        }
}

} // namespace

std::optional<std::vector<uint8_t>> DecodeAlpha(std::span<const uint8_t> dds, std::string* error) {
    if (!CheckSheet(dds, error)) return std::nullopt;
    std::vector<uint8_t> alpha(size_t(kWidth) * kHeight);
    for (size_t by = 0; by < kHeight / 4; ++by)
        for (size_t bx = 0; bx < kBlocksPerRow; ++bx) {
            const std::array<uint8_t, 16> a = BlockAlpha(dds.data() + kHeader + (by * kBlocksPerRow + bx) * 16);
            for (size_t i = 0; i < 16; ++i) alpha[(by * 4 + i / 4) * kWidth + bx * 4 + i % 4] = a[i];
        }
    return alpha;
}

std::optional<prompts::Bytes> Paint(std::span<const uint8_t> dds, std::string* error) {
    const std::optional<std::vector<uint8_t>> alpha = DecodeAlpha(dds, error);
    if (!alpha) return std::nullopt;
    prompts::Bytes out(dds.begin(), dds.end());
    size_t count = 0;
    const CfbRapunzelGlyph* glyphs = cfb_rapunzel_font_ptbr_glyphs(&count);
    for (const CfbRapunzelGlyph& glyph : std::span(glyphs, count)) {
        const bool capital = glyph.base_code >= 'A' && glyph.base_code <= 'Z';
        std::optional<Glyph> g = Compose(CellGlyph(*alpha, glyph.base_cell), capital, glyph.mark, error);
        if (!g) return std::nullopt;
        EncodeCell(out, glyph.cell, *g);
    }
    return out;
}

std::optional<prompts::Bytes> BuildPtBr(const prompts::CpkArchive& base, std::string* error) {
    const prompts::CpkEntry* entry = base.Find(kEntry);
    if (!entry) return Fail<prompts::Bytes>(error, std::string("missing ") + kEntry);
    const std::optional<prompts::Bytes> dds = base.Read(*entry, kFileSize, error);
    if (!dds) return std::nullopt;
    return Paint(*dds, error);
}

std::string BaseLetters(std::string_view text) {
    std::string out(text);
    size_t count = 0;
    const CfbRapunzelGlyph* glyphs = cfb_rapunzel_font_ptbr_glyphs(&count);
    for (const CfbRapunzelGlyph& glyph : std::span(glyphs, count)) {
        const char letter[] = {char(0xc0 | glyph.code >> 6), char(0x80 | (glyph.code & 0x3f)), 0};
        for (size_t at = out.find(letter); at != std::string::npos; at = out.find(letter, at + 1))
            out.replace(at, 2, 1, char(glyph.base_code));
    }
    return out;
}

} // namespace cfb::rapunzel_font
