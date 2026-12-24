// Focused headless tests for the pt-BR movie subtitles (src/movie_subtitles_ptbr.c): the cue table redirection on a
// synthetic image (refusals: another build, a changed code site, row, cue or language pointer, a cut image, a second
// apply), the embedded table's line rules and, when CFB_GAME_ROOT is set, on the real executable as the production boot
// image builder maps and the loader relocates it (built into a temporary folder; the game files are only read): every
// English row the cue table reaches resolves to its Portuguese row, nothing else changes, and Catherine.ttf, the
// subtitles' font, has a glyph for every character of the table.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "boot_image.h"
#include "movie_subtitles_ptbr.h"
#include "prompt_archive.h"
#include "utf8.h"

namespace {

namespace fs = std::filesystem;
using Image = std::vector<uint8_t>;

int g_failures = 0;

void Check(bool ok, const char* expr, int line) {
    if (!ok) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

constexpr const char* kBuild = "CUSA14836-1.00";

std::string Hex(const uint8_t* digest) {
    static const char* const kDigits = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 32; ++i) {
        out += kDigits[digest[i] >> 4];
        out += kDigits[digest[i] & 15];
    }
    return out;
}

std::string Sha(std::string_view text) {
    uint8_t digest[32];
    cfb_movie_subtitles_sha256(text.data(), text.size(), digest);
    return Hex(digest);
}

uint64_t Get64(const Image& image, uint64_t at) {
    uint64_t v = 0;
    std::memcpy(&v, image.data() + at, 8);
    return v;
}

void Put64(Image& image, uint64_t at, uint64_t v) { std::memcpy(image.data() + at, &v, 8); }

void Put32(Image& image, uint64_t at, int32_t v) { std::memcpy(image.data() + at, &v, 4); }

uint64_t Base(const Image& image) { return reinterpret_cast<uint64_t>(image.data()); }

struct TableLine {
    uint32_t row = 0;
    std::string sha, text;
};

std::vector<TableLine> ParseTable(std::string_view table) {
    std::vector<TableLine> lines;
    size_t pos = table.find('\n');
    while (pos != std::string_view::npos && pos + 1 < table.size()) {
        const size_t start = pos + 1;
        size_t end = table.find('\n', start);
        if (end == std::string_view::npos) end = table.size();
        std::string_view line = table.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!line.empty()) {
            const size_t a = line.find('\t'), b = line.find('\t', a + 1);
            TableLine l;
            l.row = uint32_t(std::stoul(std::string(line.substr(0, a))));
            l.sha = std::string(line.substr(a + 1, b - a - 1));
            l.text = std::string(line.substr(b + 1));
            lines.push_back(l);
        }
        pos = end < table.size() ? end : std::string_view::npos;
    }
    return lines;
}

std::vector<uint32_t> CodePoints(std::string_view s) {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < s.size();) {
        const uint8_t c = uint8_t(s[i]);
        if (c < 0x80) out.push_back(c), i += 1;
        else if (c < 0xe0) out.push_back((c & 0x1fu) << 6 | (uint8_t(s[i + 1]) & 0x3fu)), i += 2;
        else out.push_back((c & 0x0fu) << 12 | (uint8_t(s[i + 1]) & 0x3fu) << 6 | (uint8_t(s[i + 2]) & 0x3fu)), i += 3;
    }
    return out;
}

void TestSha256() {
    CHECK(Sha("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(Sha("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Sha("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(Sha(std::string(1000, 'a')) == "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
}

// ---------------------------------------------------------------------------------------------------------------------
// A synthetic image: a code site, the language pointer, four rows (one empty) and three records.

constexpr uint64_t kCodeAt = 0x100, kLanguage = 0x200, kRows = 0x1000, kTable = 0x2000;
const CfbMovieSubtitleCode kSynthCode[] = {{uint32_t(kCodeAt), 4, {0xde, 0xad, 0xbe, 0xef}}};

struct Synthetic {
    Image image = Image(0x10000);
    CfbMovieSubtitleSites sites{};
    uint64_t row[3] = {}, empty = 0;
    uint64_t slots[5] = {};
};

void BuildSynthetic(Synthetic& s) {
    Image& im = s.image;
    std::memcpy(im.data() + kCodeAt, kSynthCode[0].bytes, 4);
    const char rows[] = "\xff" "What a terrible dream...\0Hey\0\0Second<BR>line\0";
    std::memcpy(im.data() + kRows - 1, rows, sizeof(rows) - 1);
    s.row[0] = kRows, s.row[1] = kRows + 25, s.empty = kRows + 29, s.row[2] = kRows + 30;
    const uint64_t rows_end = kRows + 30 + 15;
    // record 0: none; record 1 (movie 1): row 0, row 1, the empty row; record 2 (movie 5): row 2, row 0.
    const uint64_t r0 = kTable, r1 = kTable + CFB_MOVIE_SUBTITLE_RECORD, r2 = kTable + 2 * CFB_MOVIE_SUBTITLE_RECORD;
    Put32(im, r0 + 8, -1), Put32(im, r0 + 12, -1);
    const uint64_t texts[5] = {s.row[0], s.row[1], s.empty, s.row[2], s.row[0]};
    const uint64_t cues[5] = {r1 + 8, r1 + 24, r1 + 40, r2 + 8, r2 + 24};
    Put32(im, r1, 1), Put32(im, r2, 5);
    for (int i = 0; i < 5; ++i) {
        Put32(im, cues[i], 1000 * i), Put32(im, cues[i] + 4, 1000 * i + 900);
        s.slots[i] = cues[i] + 8;
        Put64(im, s.slots[i], Base(im) + texts[i]);
    }
    Put32(im, r1 + 56, -1), Put32(im, r1 + 60, -1), Put32(im, r2 + 40, -1), Put32(im, r2 + 44, -1);
    Put64(im, kLanguage, Base(im) + kTable);
    s.sites = CfbMovieSubtitleSites{kLanguage, kTable, 3, 5, kRows, rows_end, 3, {}, {}, kSynthCode, 1};
    CHECK(cfb_movie_subtitles_ptbr_measure(im.data(), im.size(), &s.sites, s.sites.rows_sha256, s.sites.table_sha256) == 1);
}

std::string Line(uint32_t row, std::string_view english, std::string_view text) {
    return std::to_string(row) + "\t" + Sha(english) + "\t" + std::string(text) + "\n";
}

void TestSynthetic() {
    Synthetic s;
    BuildSynthetic(s);
    const std::string table = std::string("row\ten_sha256\tpt_br\r\n") + Line(0, "What a terrible dream...", "Que sonho terr\xc3\xadvel...") +
                              Line(1, "Not Hey", "Ei") +                                          // stale: other English
                              Line(2, "Second<BR>line", "Segunda<BR>linha \xc3\xa3\xc3\xb5\xc3\xa7") +
                              Line(0, "What a terrible dream...", "duplicate") +                  // rejected
                              Line(9, "Hey", "Ei") +                                              // stale: no such row
                              Line(1, "Hey", std::string(256, 'a')) +                             // rejected: too long
                              Line(1, "Hey", "a<BR>b<BR>c<BR>d") +                                // rejected: four lines
                              Line(1, "Hey", "\xc3(") +                                           // rejected: not UTF-8
                              Line(1, "Hey", "\xf0\x9f\x98\x80") +                                // rejected: not UTF-16 BMP
                              "1\tnot-a-digest\tEi\n\n";                                          // rejected
    char err[256] = {};
    CfbMovieSubtitleStats stats{};

    // Refusals leave every byte as it was.
    const Image original = s.image;
    // A copy relocated for its own address, as the loader relocates.
    const auto copy = [&]() {
        Image c = s.image;
        const uint64_t delta = Base(c) - Base(s.image);
        Put64(c, kLanguage, Get64(c, kLanguage) + delta);
        for (uint64_t slot : s.slots) Put64(c, slot, Get64(c, slot) + delta);
        return c;
    };
    {
        Image same = copy();
        CHECK(cfb_movie_subtitles_ptbr_apply(same.data(), same.size(), &s.sites, table.data(), table.size(), &stats, err,
                                             sizeof(err)) == 3);
    }
    const auto refuses = [&](Image& image, const CfbMovieSubtitleSites* sites, std::string_view t, uint64_t size) {
        const Image before = image;
        const int n = cfb_movie_subtitles_ptbr_apply(image.data(), size, sites, t.data(), t.size(), &stats, err, sizeof(err));
        return n == 0 && image == before && err[0] != 0;
    };
    CHECK(cfb_movie_subtitles_ptbr_sites("CUSA12345-1.00") == nullptr);
    CHECK(cfb_movie_subtitles_ptbr_sites(nullptr) == nullptr);
    CHECK(refuses(s.image, nullptr, table, s.image.size()));
    CHECK(refuses(s.image, &s.sites, table, kTable + 0x100)); // cut image
    {
        Image changed = copy();
        changed[kCodeAt + 2] ^= 1;
        CHECK(refuses(changed, &s.sites, table, changed.size()));
        CHECK(std::string(err) == "movie subtitle code mismatch");
    }
    {
        Image changed = copy();
        changed[s.row[1] + 1] = 'a'; // "Hay"
        CHECK(refuses(changed, &s.sites, table, changed.size()));
        CHECK(std::string(err) == "movie subtitle rows mismatch");
    }
    {
        Image changed = copy();
        Put32(changed, kTable + CFB_MOVIE_SUBTITLE_RECORD + 12, 1); // a cue's end time
        CHECK(refuses(changed, &s.sites, table, changed.size()));
        CHECK(std::string(err) == "movie subtitle cue table mismatch");
    }
    {
        Image changed = copy();
        Put64(changed, s.slots[1], Base(changed) + s.row[2]); // a cue pointing at another row
        CHECK(refuses(changed, &s.sites, table, changed.size()));
    }
    {
        Image changed = copy();
        Put64(changed, kLanguage, Base(changed) + kTable + CFB_MOVIE_SUBTITLE_RECORD);
        CHECK(refuses(changed, &s.sites, table, changed.size()));
        CHECK(std::string(err) == "movie subtitle language table mismatch");
    }
    {
        Image unrelocated = s.image;
        for (uint64_t slot : s.slots) Put64(unrelocated, slot, 0);
        Put64(unrelocated, kLanguage, 0);
        CHECK(refuses(unrelocated, &s.sites, table, unrelocated.size()));
    }
    CHECK(refuses(s.image, &s.sites, "row\tsha\tpt\n0\t00\tx\n", s.image.size())); // another header
    CHECK(refuses(s.image, &s.sites, "row\ten_sha256\tpt_br\n" + Line(1, "Not Hey", "Ei"), s.image.size())); // none usable
    CHECK(std::string(err) == "no usable pt-BR movie subtitle row");
    CHECK(s.image == original);

    // Applied: rows 0 and 2 (three cues); row 1 and the empty row stay English.
    CHECK(cfb_movie_subtitles_ptbr_apply(s.image.data(), s.image.size(), &s.sites, table.data(), table.size(), &stats, err,
                                         sizeof(err)) == 3);
    CHECK(stats.rows == 3 && stats.translated == 2 && stats.cues == 3 && stats.stale == 2 && stats.rejected == 6);
    const auto text_at = [&](int slot) { return std::string(reinterpret_cast<const char*>(Get64(s.image, s.slots[slot]))); };
    CHECK(text_at(0) == "Que sonho terr\xc3\xadvel...");
    CHECK(text_at(4) == "Que sonho terr\xc3\xadvel...");
    CHECK(Get64(s.image, s.slots[0]) == Get64(s.image, s.slots[4])); // one copy per row
    CHECK(text_at(3) == "Segunda<BR>linha \xc3\xa3\xc3\xb5\xc3\xa7");
    CHECK(Get64(s.image, s.slots[1]) == Base(s.image) + s.row[1]);
    CHECK(Get64(s.image, s.slots[2]) == Base(s.image) + s.empty);
    size_t unexpected = 0;
    for (uint64_t i = 0; i < s.image.size(); ++i) {
        const bool slot = (i >= s.slots[0] && i < s.slots[0] + 8) || (i >= s.slots[3] && i < s.slots[3] + 8) ||
                          (i >= s.slots[4] && i < s.slots[4] + 8);
        if (!slot && s.image[i] != original[i]) ++unexpected;
    }
    CHECK(unexpected == 0);
    // A second apply finds its own pointers outside the image and refuses.
    CHECK(refuses(s.image, &s.sites, table, s.image.size()));
}

void TestEmbeddedTable() {
    size_t size = 0;
    const char* data = cfb_movie_subtitles_ptbr_table(&size);
    const std::string_view table(data, size);
    CHECK(table.starts_with("row\ten_sha256\tpt_br\n"));
    const std::vector<TableLine> lines = ParseTable(table);
    CHECK(!lines.empty());
    std::set<uint32_t> rows;
    for (const TableLine& l : lines) {
        CHECK(rows.insert(l.row).second);
        CHECK(l.sha.size() == 64);
        CHECK(!l.text.empty() && l.text.size() <= CFB_MOVIE_SUBTITLE_TEXT_MAX);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The real executable: the boot image the launcher builds, relocated as the loader relocates it.

struct Boot {
    Image image;
    std::vector<std::pair<uint64_t, uint64_t>> relative; // target, value
};

std::optional<Boot> LoadBoot(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    const auto read64 = [&]() {
        uint64_t value = 0;
        in.read(reinterpret_cast<char*>(&value), 8);
        return value;
    };
    char magic[8];
    in.read(magic, 8);
    if (std::memcmp(magic, "CFBBOOT1", 8) != 0) return std::nullopt;
    const uint64_t size = read64();
    read64();
    const uint64_t segments = read64(), relocations = read64(), imports = read64();
    read64();
    read64();
    for (int i = 0; i < 4; ++i) read64();
    const uint64_t modules = read64();
    for (uint64_t i = 0; i < modules * 7; ++i) read64();
    const uint64_t bindings = read64();
    for (uint64_t i = 0; i < bindings * 3; ++i) read64();
    for (uint64_t i = 0; i < segments * 3; ++i) read64();
    in.seekg(std::streamoff(imports * 128), std::ios::cur);
    Boot boot;
    for (uint64_t i = 0; i < relocations; ++i) {
        const uint64_t target = read64(), kind = read64(), value = read64();
        read64();
        if (kind == 0) boot.relative.emplace_back(target, value);
    }
    boot.image.resize(size);
    in.read(reinterpret_cast<char*>(boot.image.data()), std::streamsize(size));
    if (!in) return std::nullopt;
    return boot;
}

// The code points with a glyph in a TrueType font's Unicode BMP cmap (format 4).
std::set<uint32_t> FontCodePoints(const std::vector<uint8_t>& f) {
    const auto u16 = [&](size_t at) { return at + 2 <= f.size() ? uint32_t(f[at] << 8 | f[at + 1]) : 0u; };
    const auto u32 = [&](size_t at) { return u16(at) << 16 | u16(at + 2); };
    std::set<uint32_t> out;
    size_t cmap = 0;
    for (uint32_t i = 0; i < u16(4); ++i)
        if (std::memcmp(f.data() + 12 + i * 16, "cmap", 4) == 0) cmap = u32(12 + i * 16 + 8);
    if (!cmap) return out;
    for (uint32_t i = 0; i < u16(cmap + 2); ++i) {
        const size_t rec = cmap + 4 + i * 8;
        if (u16(rec) != 3 || u16(rec + 2) != 1) continue;
        const size_t t = cmap + u32(rec + 4);
        if (u16(t) != 4) continue;
        const uint32_t segs = u16(t + 6) / 2;
        const size_t ends = t + 14, starts = ends + segs * 2 + 2, deltas = starts + segs * 2, ranges = deltas + segs * 2;
        for (uint32_t s = 0; s < segs; ++s) {
            const uint32_t start = u16(starts + s * 2), end = u16(ends + s * 2), delta = u16(deltas + s * 2),
                           range = u16(ranges + s * 2);
            for (uint32_t cp = start; cp <= end && cp != 0xffff; ++cp) {
                uint32_t glyph = 0;
                if (!range) glyph = (cp + delta) & 0xffff;
                else if (const uint32_t g = u16(ranges + s * 2 + range + (cp - start) * 2)) glyph = (g + delta) & 0xffff;
                if (glyph) out.insert(cp);
            }
        }
    }
    return out;
}

void TestRealGameIfPresent() {
    const char* root = std::getenv("CFB_GAME_ROOT");
    if (!root || !*root) {
        std::cout << "CFB_GAME_ROOT not set: the real executable and font were not checked.\n";
        return;
    }
    const fs::path app0 = cfb::PathFromUtf8(root);
    const fs::path out = fs::temp_directory_path() / ("cfb-movie-subtitles-tests-" + std::to_string(std::random_device()()));
    std::error_code ec;
    fs::remove_all(out, ec);
    const std::string built = cfb::BuildBootImage(app0, out);
    CHECK(built.empty());
    if (!built.empty()) std::cerr << "boot image: " << built << "\n";
    std::optional<Boot> boot = LoadBoot(out / "boot.bin");
    fs::remove_all(out, ec);
    CHECK(boot.has_value());
    if (!boot) return;
    const CfbMovieSubtitleSites* sites = cfb_movie_subtitles_ptbr_sites(kBuild);
    CHECK(sites != nullptr);
    if (!sites) return;

    Image& image = boot->image;
    const uint64_t base = Base(image);
    for (const auto& [target, value] : boot->relative) Put64(image, target, base + value);
    const Image relocated = image;

    // The English rows as the game holds them: row n is the n-th non-empty string from the first.
    std::vector<uint64_t> rows;
    std::map<uint64_t, uint32_t> row_of;
    for (uint64_t at = sites->rows; at < sites->rows_end;) {
        const size_t n = std::strlen(reinterpret_cast<const char*>(image.data() + at));
        if (n) row_of[at] = uint32_t(rows.size()), rows.push_back(at);
        at += n + 1;
    }
    CHECK(rows.size() == 931);
    CHECK(std::string(reinterpret_cast<const char*>(image.data() + rows.front())) == "What a terrible dream...");
    CHECK(std::string(reinterpret_cast<const char*>(image.data() + rows.back())) ==
          "It appears to have already begun...<BR>Stay strong, Joker.");

    // Every English cue slot and the row it shows.
    std::vector<std::pair<uint64_t, uint64_t>> cues; // slot, text offset
    std::set<uint32_t> used;
    for (uint32_t r = 0; r < sites->records; ++r) {
        const uint64_t record = sites->english + uint64_t(r) * CFB_MOVIE_SUBTITLE_RECORD;
        for (uint32_t c = 0; c < CFB_MOVIE_SUBTITLE_CUES; ++c) {
            const uint64_t slot = record + 16 + c * 16, value = Get64(image, slot);
            if (!value) break;
            cues.emplace_back(slot, value - base);
            if (row_of.count(value - base)) used.insert(row_of[value - base]);
        }
    }
    CHECK(cues.size() == sites->cues);
    CHECK(used.size() == 931);

    size_t size = 0;
    const char* data = cfb_movie_subtitles_ptbr_table(&size);
    const std::vector<TableLine> lines = ParseTable(std::string_view(data, size));
    std::map<uint32_t, std::string> portuguese;
    for (const TableLine& l : lines) {
        CHECK(l.row < rows.size());
        if (l.row >= rows.size()) continue;
        CHECK(Sha(reinterpret_cast<const char*>(image.data() + rows[l.row])) == l.sha); // indexed as the game holds them
        portuguese[l.row] = l.text;
    }
    CHECK(portuguese.size() == 931);

    char err[256] = {};
    CfbMovieSubtitleStats stats{};
    const int changed = cfb_movie_subtitles_ptbr_apply(image.data(), image.size(), sites, data, size, &stats, err, sizeof(err));
    if (!changed) std::cerr << "apply: " << err << "\n";
    size_t to_rows = 0;
    for (const auto& c : cues) to_rows += row_of.count(c.second);
    CHECK(changed == int(to_rows));
    CHECK(to_rows == 1170); // 18 cues show the empty row
    CHECK(stats.rows == 931 && stats.translated == 931 && stats.rejected == 0 && stats.stale == 0);
    std::printf("real executable: %d of %d English rows translated, %d of %zu cue slots redirected\n", stats.translated,
                stats.rows, stats.cues, cues.size());

    std::set<uint64_t> slots;
    for (const auto& [slot, text] : cues) {
        const auto row = row_of.find(text);
        const char* shown = reinterpret_cast<const char*>(Get64(image, slot));
        if (row == row_of.end()) {
            CHECK(Get64(image, slot) == base + text && *shown == 0);
            continue;
        }
        slots.insert(slot);
        CHECK(shown == portuguese[row->second]);
        CHECK(Get64(image, slot) < base || Get64(image, slot) >= base + image.size()); // memory the loader owns
    }
    size_t differing = 0, unexpected = 0;
    for (uint64_t i = 0; i < image.size(); ++i) {
        if (image[i] == relocated[i]) continue;
        ++differing;
        if (!slots.count(i & ~uint64_t(7))) ++unexpected;
    }
    CHECK(unexpected == 0 && differing > 0);
    // The rows' bytes, and so the other languages' slots into them, untouched.
    CHECK(std::equal(image.begin() + std::ptrdiff_t(sites->rows), image.begin() + std::ptrdiff_t(sites->rows_end),
                     relocated.begin() + std::ptrdiff_t(sites->rows)));
    Image again = image;
    CHECK(cfb_movie_subtitles_ptbr_apply(again.data(), again.size(), sites, data, size, nullptr, err, sizeof(err)) == 0);
    CHECK(again == image);

    // Catherine.ttf (the font the movie player's text object opens) draws every character of the Portuguese rows.
    cfb::prompts::CpkArchive base_cpk;
    std::string why;
    CHECK(base_cpk.Open(app0 / "data" / "Base.cpk", &why));
    const cfb::prompts::CpkEntry* entry = base_cpk.Find("font/Catherine.ttf");
    CHECK(entry != nullptr);
    if (!entry) return;
    const auto font = base_cpk.Read(*entry, 1u << 20, &why);
    CHECK(font.has_value());
    if (!font) return;
    const std::set<uint32_t> glyphs = FontCodePoints(*font);
    for (uint32_t cp : CodePoints("\xc3\xa1\xc3\xa9\xc3\xad\xc3\xb3\xc3\xba\xc3\xa2\xc3\xaa\xc3\xb4\xc3\xa3\xc3\xb5\xc3\xa7\xc3\xa0"
                                  "\xc3\x81\xc3\x89\xc3\x8d\xc3\x93\xc3\x9a\xc3\x82\xc3\x8a\xc3\x94\xc3\x83\xc3\x95\xc3\x87\xc3\x80"))
        CHECK(glyphs.count(cp) == 1);
    std::set<uint32_t> missing;
    for (const auto& [row, text] : portuguese) {
        std::string plain = text;
        for (size_t at; (at = plain.find("<BR>")) != std::string::npos;) plain.erase(at, 4);
        for (uint32_t cp : CodePoints(plain))
            if (!glyphs.count(cp)) missing.insert(cp);
    }
    CHECK(missing.empty());
    for (uint32_t cp : missing) std::fprintf(stderr, "  no glyph for U+%04X\n", unsigned(cp));
}

} // namespace

int main() {
    TestSha256();
    TestSynthetic();
    TestEmbeddedTable();
    TestRealGameIfPresent();
    if (g_failures) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "movie subtitle tests passed\n";
    return 0;
}
