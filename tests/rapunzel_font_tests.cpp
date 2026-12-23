// Focused headless tests for the pt-BR Rapunzel arcade font: the executable's glyph table change (src/rapunzel_font_ptbr.c)
// on a synthetic image and, when CFB_GAME_ROOT is set, on the real executable, and the accented letters composed by the
// production pt-BR installation from the real data/Base.cpk (read only). CFB_LOCALIZATION_PREVIEW_DIR receives PNGs.
// --export-rapunzel-font IMAGE prints the production change of an executable image for tests/unicorn_rapunzel_font.py.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <zlib.h>

#include "game_translation.h"
#include "prompt_archive.h"
#include "rapunzel_font.h"
#include "rapunzel_font_ptbr.h"
#include "utf8.h"

namespace {

int g_failures = 0;

void Check(bool ok, const char* expr, int line) {
    if (!ok) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

constexpr uint32_t kTableRva = 0x597ae0, kPreloadRva = 0x637960, kTextFileOffset = 0x47d0;
constexpr size_t kTableBytes = (CFB_RAPUNZEL_TABLE_ENTRIES + 2) * 4;
constexpr size_t kPreloadBytes = (CFB_RAPUNZEL_TABLE_ENTRIES + 1) * 2;
constexpr int kCell = CFB_RAPUNZEL_CELL;
constexpr const char* kBuild = "CUSA14836-1.00";

std::span<const CfbRapunzelGlyph> Glyphs() {
    size_t count = 0;
    const CfbRapunzelGlyph* glyphs = cfb_rapunzel_font_ptbr_glyphs(&count);
    return {glyphs, count};
}

uint16_t U16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }

void Put16(uint8_t* p, uint16_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
}

char16_t Preload(const std::vector<uint8_t>& image, size_t i) {
    return char16_t(image[kPreloadRva + i * 2] << 8 | image[kPreloadRva + i * 2 + 1]);
}

// The cell the game's glyph search (first record with the code unit) finds, or -1.
int FindCell(const uint8_t* table, char16_t unit) {
    for (int i = 0; i < CFB_RAPUNZEL_TABLE_ENTRIES + 2; ++i)
        if (U16(table + i * 4) == unit) return i;
    return -1;
}

// The supported executable's font setup, glyph table and preload text, as far as the change reads them.
std::vector<uint8_t> SyntheticImage() {
    std::vector<uint8_t> image(kPreloadRva + kPreloadBytes, 0xcc);
    const uint8_t alloc[] = {0xbf, 0x62, 0x00, 0x00, 0x00};
    const uint8_t count[] = {0x41, 0xc7, 0x47, 0x28, 0x62, 0x00, 0x00, 0x00};
    const uint8_t lea[] = {0x48, 0x8d, 0x3d, 0x67, 0x38, 0x50, 0x00};
    std::memcpy(image.data() + 0x94131, alloc, sizeof(alloc));
    std::memcpy(image.data() + 0x9413f, count, sizeof(count));
    std::memcpy(image.data() + 0x94272, lea, sizeof(lea));
    uint8_t* table = image.data() + kTableRva;
    std::memset(table, 0, kTableBytes);
    for (uint16_t i = 0; i < CFB_RAPUNZEL_TABLE_ENTRIES; ++i) Put16(table + i * 4, uint16_t(0x2600 + i));
    for (const CfbRapunzelGlyph& g : Glyphs()) {
        Put16(table + g.cell * 4, g.old_code);
        Put16(table + g.cell * 4 + 2, g.old_width);
        Put16(table + g.base_cell * 4, g.base_code);
        Put16(table + g.base_cell * 4 + 2, g.width);
    }
    uint8_t* preload = image.data() + kPreloadRva;
    std::memset(preload, 0, kPreloadBytes);
    for (size_t i = 0; i < CFB_RAPUNZEL_TABLE_ENTRIES; ++i) {
        preload[i * 2] = table[i * 4 + 1];
        preload[i * 2 + 1] = table[i * 4];
    }
    return image;
}

// CFB-UZTGFS: the game asks for the glyph of every preload unit when Rapunzel opens and crashes on one without a cell.
void CheckPreload(const std::vector<uint8_t>& original, const std::vector<uint8_t>& patched) {
    const uint8_t* table = patched.data() + kTableRva;
    size_t left_behind = 0, replaced = 0;
    for (size_t i = 0; i < CFB_RAPUNZEL_TABLE_ENTRIES; ++i) {
        CHECK(FindCell(table, Preload(patched, i)) == int(i));
        left_behind += FindCell(table, Preload(original, i)) < 0;
    }
    for (const CfbRapunzelGlyph& g : Glyphs()) replaced += g.cell < CFB_RAPUNZEL_TABLE_ENTRIES;
    CHECK(replaced > 0 && left_behind == replaced);
    CHECK(Preload(patched, CFB_RAPUNZEL_TABLE_ENTRIES) == 0);
}

void TestNativePatchSynthetic() {
    char err[256] = {};
    std::vector<uint8_t> image = SyntheticImage();
    const std::vector<uint8_t> original = image;
    CHECK(cfb_rapunzel_font_ptbr_apply(nullptr, 0, kBuild, err, sizeof(err)) == 0);
    CHECK(cfb_rapunzel_font_ptbr_apply(image.data(), image.size(), "CUSA99999-1.00", err, sizeof(err)) == 0);
    CHECK(cfb_rapunzel_font_ptbr_apply(image.data(), image.size() - 1, kBuild, err, sizeof(err)) == 0);
    CHECK(cfb_rapunzel_font_ptbr_apply(image.data(), kTableRva + kTableBytes - 1, kBuild, err, sizeof(err)) == 0);
    CHECK(image == original);
    for (size_t i = 0; i < kPreloadBytes; ++i) {
        image[kPreloadRva + i] ^= 0x01;
        CHECK(cfb_rapunzel_font_ptbr_apply(image.data(), image.size(), kBuild, err, sizeof(err)) == 0);
        image[kPreloadRva + i] ^= 0x01;
        CHECK(image == original);
    }
    for (const uint32_t site : {0x94131u, 0x94143u, 0x94275u}) {
        std::vector<uint8_t> changed = original;
        changed[site] ^= 0x01;
        CHECK(cfb_rapunzel_font_ptbr_apply(changed.data(), changed.size(), kBuild, err, sizeof(err)) == 0);
        changed[site] ^= 0x01;
        CHECK(changed == original);
    }
    for (const CfbRapunzelGlyph& g : Glyphs()) {
        for (const uint8_t cell : {g.cell, g.base_cell}) {
            std::vector<uint8_t> changed = original;
            changed[kTableRva + cell * 4 + 2] ^= 0x01;
            CHECK(cfb_rapunzel_font_ptbr_apply(changed.data(), changed.size(), kBuild, err, sizeof(err)) == 0);
            changed[kTableRva + cell * 4 + 2] ^= 0x01;
            CHECK(changed == original);
        }
    }
    CHECK(cfb_rapunzel_font_ptbr_apply(image.data(), image.size(), kBuild, err, sizeof(err)) == int(Glyphs().size()));
    std::set<size_t> written;
    for (const CfbRapunzelGlyph& g : Glyphs()) {
        const uint8_t* entry = image.data() + kTableRva + g.cell * 4;
        CHECK(U16(entry) == g.code && U16(entry + 2) == g.width);
        for (size_t i = 0; i < 4; ++i) written.insert(kTableRva + g.cell * 4 + i);
        if (g.cell >= CFB_RAPUNZEL_TABLE_ENTRIES) continue;
        CHECK(Preload(image, g.cell) == g.code);
        for (size_t i = 0; i < 2; ++i) written.insert(kPreloadRva + g.cell * 2 + i);
    }
    CheckPreload(original, image);
    for (size_t i = 0; i < image.size(); ++i)
        if (!written.contains(i)) CHECK(image[i] == original[i]);
    const std::vector<uint8_t> patched = image;
    CHECK(cfb_rapunzel_font_ptbr_apply(image.data(), image.size(), kBuild, err, sizeof(err)) == 0);
    CHECK(image == patched);
}

// A straight-alpha RGBA image as a PNG.
void WritePng(const std::filesystem::path& path, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    std::vector<uint8_t> raw;
    for (uint32_t y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba.begin() + std::ptrdiff_t(size_t(y) * w * 4), rgba.begin() + std::ptrdiff_t(size_t(y + 1) * w * 4));
    }
    uLongf packed_size = compressBound(uLong(raw.size()));
    std::vector<uint8_t> packed(packed_size);
    compress2(packed.data(), &packed_size, raw.data(), uLong(raw.size()), 9);
    packed.resize(packed_size);
    std::ofstream out(path, std::ios::binary);
    const auto be32 = [&](uint32_t v) { const char b[4] = {char(v >> 24), char(v >> 16), char(v >> 8), char(v)}; out.write(b, 4); };
    const auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        be32(uint32_t(data.size()));
        std::vector<uint8_t> typed(type, type + 4);
        typed.insert(typed.end(), data.begin(), data.end());
        out.write(reinterpret_cast<const char*>(typed.data()), std::streamsize(typed.size()));
        be32(uint32_t(crc32(0, typed.data(), uInt(typed.size()))));
    };
    out.write("\x89PNG\r\n\x1a\n", 8);
    std::vector<uint8_t> ihdr = {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w), uint8_t(h >> 24),
                                 uint8_t(h >> 16), uint8_t(h >> 8), uint8_t(h), 8, 6, 0, 0, 0};
    chunk("IHDR", ihdr);
    chunk("IDAT", packed);
    chunk("IEND", {});
}

std::u16string Utf16(std::string_view utf8) {
    std::u16string out;
    for (size_t i = 0; i < utf8.size();) {
        const uint8_t c = uint8_t(utf8[i]);
        if (c < 0x80) {
            out.push_back(c);
            i += 1;
        } else if ((c & 0xe0) == 0xc0) {
            out.push_back(char16_t((c & 0x1f) << 6 | (uint8_t(utf8[i + 1]) & 0x3f)));
            i += 2;
        } else {
            out.push_back(char16_t((c & 0x0f) << 12 | (uint8_t(utf8[i + 1]) & 0x3f) << 6 | (uint8_t(utf8[i + 2]) & 0x3f)));
            i += 3;
        }
    }
    return out;
}

std::string Utf8Unit(uint16_t code) { return {char(0xc0 | code >> 6), char(0x80 | (code & 0x3f))}; }

void TestBaseLetters() {
    using cfb::rapunzel_font::BaseLetters;
    CHECK(BaseLetters("") == "");
    CHECK(BaseLetters("{D841}{D901:0008}NO WAY、　♥") == "{D841}{D901:0008}NO WAY、　♥");
    CHECK(BaseLetters("{D901:0002}VOCÊ　NÃO　É　VÃ、　AÇÃO") == "{D901:0002}VOCE　NAO　E　VA、　ACAO");
    for (const CfbRapunzelGlyph& g : Glyphs())
        CHECK(BaseLetters(Utf8Unit(g.code) + Utf8Unit(g.code)) == std::string(2, char(g.base_code)));
}

struct Box {
    int left = kCell, right = -1, top = kCell, bottom = -1;
};

Box CellInk(const std::vector<uint8_t>& alpha, int cell, bool* binary) {
    Box b;
    const int x0 = cell % CFB_RAPUNZEL_COLUMNS * kCell, y0 = cell / CFB_RAPUNZEL_COLUMNS * kCell;
    for (int y = 0; y < kCell; ++y)
        for (int x = 0; x < kCell; ++x) {
            const uint8_t a = alpha[size_t(y0 + y) * cfb::rapunzel_font::kWidth + size_t(x0 + x)];
            if (a != 0 && a != 255) *binary = false;
            if (a < 128) continue;
            b.left = std::min(b.left, x);
            b.right = std::max(b.right, x);
            b.top = std::min(b.top, y);
            b.bottom = std::max(b.bottom, y);
        }
    return b;
}

// Text drawn as the game draws it: each glyph's whole cell at the pen, the pen moved by the glyph's width (the sheet's
// letter spacing is 0); white on the arcade's dark blue, `scale` times.
std::vector<uint8_t> RenderLines(const std::vector<uint8_t>& alpha, const uint8_t* table, const std::vector<std::u16string>& lines,
                                 int scale, uint32_t* w_out, uint32_t* h_out) {
    int width = 0;
    for (const std::u16string& line : lines) {
        int pen = 0;
        for (const char16_t u : line) {
            const int cell = FindCell(table, u);
            CHECK(cell >= 0);
            if (cell >= 0) pen += U16(table + cell * 4 + 2);
        }
        width = std::max(width, pen + kCell);
    }
    const int margin = 8, line_height = kCell + 4;
    const uint32_t w = uint32_t((width + 2 * margin) * scale), h = uint32_t((int(lines.size()) * line_height + 2 * margin) * scale);
    std::vector<uint8_t> rgba(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        rgba[i * 4] = 32;
        rgba[i * 4 + 1] = 28;
        rgba[i * 4 + 2] = 96;
        rgba[i * 4 + 3] = 255;
    }
    for (size_t l = 0; l < lines.size(); ++l) {
        int pen = margin;
        const int top = margin + int(l) * line_height;
        for (const char16_t u : lines[l]) {
            const int cell = FindCell(table, u);
            if (cell < 0) continue;
            const int cx = cell % CFB_RAPUNZEL_COLUMNS * kCell, cy = cell / CFB_RAPUNZEL_COLUMNS * kCell;
            for (int y = 0; y < kCell; ++y)
                for (int x = 0; x < kCell; ++x) {
                    if (alpha[size_t(cy + y) * cfb::rapunzel_font::kWidth + size_t(cx + x)] < 128) continue;
                    for (int sy = 0; sy < scale; ++sy)
                        for (int sx = 0; sx < scale; ++sx) {
                            const size_t p = (size_t((top + y) * scale + sy) * w + size_t((pen + x) * scale + sx)) * 4;
                            rgba[p] = rgba[p + 1] = rgba[p + 2] = 255;
                        }
                }
            pen += U16(table + cell * 4 + 2);
        }
    }
    *w_out = w;
    *h_out = h;
    return rgba;
}

std::vector<uint8_t> RenderSheet(const std::vector<uint8_t>& alpha, int scale) {
    const uint32_t w = cfb::rapunzel_font::kWidth * uint32_t(scale), h = cfb::rapunzel_font::kHeight * uint32_t(scale);
    std::set<int> added;
    for (const CfbRapunzelGlyph& g : Glyphs()) added.insert(g.cell);
    std::vector<uint8_t> rgba(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t sx = x / uint32_t(scale), sy = y / uint32_t(scale);
            const int cell = int(sy / kCell) * CFB_RAPUNZEL_COLUMNS + int(sx / kCell);
            const bool in_grid = sx / kCell < CFB_RAPUNZEL_COLUMNS && sy / kCell < 7;
            uint8_t* p = rgba.data() + (size_t(y) * w + x) * 4;
            p[3] = 255;
            if (alpha[size_t(sy) * cfb::rapunzel_font::kWidth + sx] >= 128) {
                p[0] = p[1] = p[2] = 255;
            } else if (in_grid && added.contains(cell)) {
                p[0] = 110, p[1] = 30, p[2] = 60;
            } else {
                p[0] = 32, p[1] = 28, p[2] = 96;
                if (in_grid && (sx % kCell == 0 || sy % kCell == 0)) p[0] = 60, p[1] = 56, p[2] = 130;
            }
        }
    return rgba;
}

void TestRealGameIfPresent() {
    const char* root = std::getenv("CFB_GAME_ROOT");
    if (!root || !*root) {
        std::cout << "CFB_GAME_ROOT not set: real executable and archive checks skipped.\n";
        return;
    }
    const std::filesystem::path app0 = cfb::PathFromUtf8(root);
    char err[256] = {};

    // The executable's text segment (RVA 0 at file offset 0x47d0) up to the end of the preload text.
    std::vector<uint8_t> image(kPreloadRva + kPreloadBytes);
    {
        std::ifstream f(app0 / "eboot.bin", std::ios::binary);
        f.seekg(kTextFileOffset);
        f.read(reinterpret_cast<char*>(image.data()), std::streamsize(image.size()));
        CHECK(size_t(f.gcount()) == image.size());
    }
    const std::vector<uint8_t> original = image;
    CHECK(cfb_rapunzel_font_ptbr_apply(image.data(), image.size(), kBuild, err, sizeof(err)) == int(Glyphs().size()));
    const uint8_t* table = image.data() + kTableRva;
    for (const CfbRapunzelGlyph& g : Glyphs()) {
        CHECK(FindCell(table, g.code) == g.cell);
        CHECK(FindCell(original.data() + kTableRva, g.code) < 0);
    }
    CheckPreload(original, image);

    // The production pt-BR installation: the sheet it puts in the data/Base.cpk overlay.
    cfb_rapunzel_font_ptbr_set_ready(0);
    std::string why;
    const cfb::localization::TranslationCatalog catalog =
        cfb::localization::ParseCatalog(cfb::localization::EmbeddedPtBrSheets());
    const auto install = cfb::localization::BuildPtBrInstallation(catalog, app0, nullptr, &why);
    CHECK(install.has_value());
    if (!install) {
        std::cerr << "pt-BR installation failed: " << why << "\n";
        return;
    }
    CHECK(cfb_rapunzel_font_ptbr_ready() == 1);
    const cfb::prompts::Bytes* built = nullptr;
    for (const cfb::prompts::ArchiveResult& archive : install->installation.archives)
        if (archive.guest == std::string("/app0/") + cfb::rapunzel_font::kArchive)
            for (const cfb::prompts::FilePatch& patch : archive.overlay.patches)
                if (patch.label == cfb::rapunzel_font::kEntry) built = &patch.data;
    CHECK(built != nullptr);
    if (!built) return;

    cfb::prompts::CpkArchive base;
    CHECK(base.Open(app0 / cfb::rapunzel_font::kArchive, &why));
    const cfb::prompts::CpkEntry* entry = base.Find(cfb::rapunzel_font::kEntry);
    CHECK(entry != nullptr);
    if (!entry) return;
    const std::optional<cfb::prompts::Bytes> sheet = base.Read(*entry, 1u << 20, &why);
    CHECK(sheet.has_value());
    if (!sheet) return;
    CHECK(built->size() >= sheet->size());
    const cfb::prompts::Bytes font(built->begin(), built->begin() + std::ptrdiff_t(std::min(built->size(), sheet->size())));
    CHECK(font == *cfb::rapunzel_font::Paint(*sheet, &why));
    CHECK(std::equal(sheet->begin(), sheet->begin() + 128, font.begin()));

    // Only the blocks of the added cells differ.
    std::set<int> added;
    for (const CfbRapunzelGlyph& g : Glyphs()) added.insert(g.cell);
    for (size_t block = 0; block < (sheet->size() - 128) / 16; ++block) {
        const size_t bx = block % 128, by = block / 128;
        const int cell = int(by * 4 / kCell) * CFB_RAPUNZEL_COLUMNS + int(bx * 4 / kCell);
        const bool in_grid = bx * 4 / kCell < CFB_RAPUNZEL_COLUMNS && by * 4 / kCell < 7;
        if (in_grid && added.contains(cell)) continue;
        CHECK(std::equal(sheet->begin() + std::ptrdiff_t(128 + block * 16), sheet->begin() + std::ptrdiff_t(128 + block * 16 + 16),
                         font.begin() + std::ptrdiff_t(128 + block * 16)));
    }

    const auto before = cfb::rapunzel_font::DecodeAlpha(*sheet, &why);
    const auto after = cfb::rapunzel_font::DecodeAlpha(font, &why);
    CHECK(before && after);
    if (!before || !after) return;
    for (const CfbRapunzelGlyph& g : Glyphs()) {
        bool binary = true;
        const Box base_box = CellInk(*before, g.base_cell, &binary);
        const Box box = CellInk(*after, g.cell, &binary);
        CHECK(binary);
        CHECK(box.right >= 0);
        // Inside its cell, clear of the cell's right and bottom edges, within its advance (as the sheet's own letters).
        CHECK(box.left >= 1 && box.right <= g.width && box.right <= kCell - 2 && box.bottom <= kCell - 3);
        CHECK(box.left <= base_box.left && box.right >= base_box.right);
        if (g.mark == CFB_RAPUNZEL_CEDILLA) {
            CHECK(box.top == base_box.top && box.bottom > base_box.bottom);
        } else {
            CHECK(box.top < base_box.top && box.bottom == base_box.bottom);
        }
    }
    // Every other cell's pixels unchanged.
    for (size_t y = 0; y < cfb::rapunzel_font::kHeight; ++y)
        for (size_t x = 0; x < cfb::rapunzel_font::kWidth; ++x) {
            const int cell = int(y / kCell) * CFB_RAPUNZEL_COLUMNS + int(x / kCell);
            if (x / kCell < CFB_RAPUNZEL_COLUMNS && y / kCell < 7 && added.contains(cell)) continue;
            CHECK((*before)[y * cfb::rapunzel_font::kWidth + x] == (*after)[y * cfb::rapunzel_font::kWidth + x]);
        }

    // Every code unit of the Rapunzel text in Portuguese finds a glyph. The ASCII space is left out: the game's own
    // mixed-case lines ("First Day") have it too, and the sheet has no cell for it.
    const auto missing = [](const uint8_t* glyphs, const std::string& text) {
        size_t count = 0;
        bool control = false;
        for (const char16_t u : Utf16(text)) {
            if (u == u'{') control = true;
            if (control) {
                control = u != u'}';
                continue;
            }
            if (u == u' ' || FindCell(glyphs, u) >= 0) continue;
            std::cerr << "no Rapunzel glyph for U+" << std::hex << unsigned(u) << std::dec << "\n";
            ++count;
        }
        return count;
    };
    size_t lines = 0, folded = 0;
    for (const cfb::localization::TranslationEntry& e : catalog.entries) {
        if (e.entry != cfb::rapunzel_font::kTextEntry) continue;
        ++lines;
        CHECK(e.archive == cfb::rapunzel_font::kArchive);
        CHECK(missing(table, e.pt_br) == 0);
        // Without the painted sheet the original table draws the base letters.
        const std::string base_text = cfb::rapunzel_font::BaseLetters(e.pt_br);
        folded += base_text != e.pt_br;
        CHECK(missing(original.data() + kTableRva, base_text) == 0);
    }
    CHECK(lines > 700 && folded > 100);

    if (const char* preview = std::getenv("CFB_LOCALIZATION_PREVIEW_DIR"); preview && *preview) {
        const std::filesystem::path dir = cfb::PathFromUtf8(preview);
        std::filesystem::create_directories(dir);
        WritePng(dir / "rapunzel_font02_ptbr.png", RenderSheet(*after, 2), cfb::rapunzel_font::kWidth * 2,
                 cfb::rapunzel_font::kHeight * 2);
        const std::vector<std::u16string> sample = {
            u"VOCÊ　IRÁ　MORRER.", u"AÇÃO　ÚNICA、　ÓTIMO!", u"SEU　JARDIM　ESTÁ　A　SALVO　AQUI、",
            u"PRÍNCIPE、　TENTAÇÃO　NÃO　É　VÃ.",
            u"À　Á　Â　Ã　Ç　É　Ê　Í　Ó　Ô　Õ　Ú　á　ã"};
        uint32_t w = 0, h = 0;
        const std::vector<uint8_t> text = RenderLines(*after, table, sample, 2, &w, &h);
        WritePng(dir / "rapunzel_sample_ptbr.png", text, w, h);
        std::cout << "Rapunzel font previews written to " << cfb::Utf8(dir) << "\n";
    }
}

// "rapunzel-patch RVA BYTES" for every changed run and "rapunzel-base CODE BASE" for every added letter.
int Export(const char* path) {
    std::ifstream file(cfb::PathFromUtf8(path), std::ios::binary);
    std::vector<uint8_t> image((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const std::vector<uint8_t> original = image;
    char err[256] = {};
    if (!cfb_rapunzel_font_ptbr_apply(image.data(), image.size(), kBuild, err, sizeof(err))) {
        std::cerr << "rapunzel-patch none " << err << "\n";
        return 1;
    }
    for (size_t i = 0; i < image.size(); ++i) {
        if (image[i] == original[i]) continue;
        std::printf("rapunzel-patch %zx ", i);
        for (; i < image.size() && image[i] != original[i]; ++i) std::printf("%02x", image[i]);
        std::printf("\n");
    }
    for (const CfbRapunzelGlyph& g : Glyphs()) {
        const std::string base = cfb::rapunzel_font::BaseLetters(Utf8Unit(g.code));
        std::printf("rapunzel-base %04x %02x\n", unsigned(g.code), unsigned(uint8_t(base[0])));
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--export-rapunzel-font") return Export(argv[2]);
    TestNativePatchSynthetic();
    TestBaseLetters();
    TestRealGameIfPresent();
    if (g_failures) {
        std::cerr << g_failures << " Rapunzel font test(s) failed.\n";
        return 1;
    }
    std::cout << "All Rapunzel font tests passed.\n";
    return 0;
}
