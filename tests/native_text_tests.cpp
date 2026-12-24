// Focused headless tests for the pt-BR strings of the executable (src/native_text_ptbr.c): in-place writes, the pool with
// pointer and lea references, every refusal on a synthetic image and, when CFB_GAME_ROOT is set, on the real executable as
// the production boot image builder maps and the loader relocates it (built into a temporary folder; the game files are
// only read): every row of the embedded table finds its English string and takes the Portuguese one, and nothing else
// changes.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "boot_image.h"
#include "native_text_ptbr.h"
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
const char kHeader[] = "rva\tenc\ten\tpt_br\tcap\trefs\n";

void Put16(Image& image, uint64_t at, bool big, std::u16string_view text) {
    for (size_t i = 0; i <= text.size(); ++i) {
        const uint16_t u = i < text.size() ? uint16_t(text[i]) : 0;
        image[at + 2 * i + (big ? 0 : 1)] = uint8_t(u >> 8);
        image[at + 2 * i + (big ? 1 : 0)] = uint8_t(u & 0xff);
    }
}

std::u16string Get16(const Image& image, uint64_t at, bool big) {
    std::u16string out;
    for (uint64_t i = at;; i += 2) {
        const uint16_t u = big ? uint16_t(image[i] << 8 | image[i + 1]) : uint16_t(image[i] | image[i + 1] << 8);
        if (!u) return out;
        out.push_back(char16_t(u));
    }
}

uint64_t Get64(const Image& image, uint64_t at) {
    uint64_t v = 0;
    std::memcpy(&v, image.data() + at, 8);
    return v;
}

void Put64(Image& image, uint64_t at, uint64_t v) { std::memcpy(image.data() + at, &v, 8); }

uint64_t Base(const Image& image) { return reinterpret_cast<uint64_t>(image.data()); }

std::string Hex(uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%llx", static_cast<unsigned long long>(v));
    return buf;
}

// A synthetic image with the pool right after it: a BE string with a pointer slot, an LE string with a lea, and a string
// with nothing pointing at it.
constexpr uint64_t kSize = 0x4000, kPool = 0x4000, kPoolBytes = 256;
constexpr uint64_t kSlot = 0x100, kLea = 0x200, kBe = 0x1000, kLe = 0x1100, kLone = 0x1200;

struct Synth {
    Image image = Image(kSize + kPoolBytes);
    Synth() {
        Put16(image, kBe, true, u"Resume");
        Put16(image, kLe, false, u"Skip");
        Put16(image, kLone, false, u"Hello");
        Put64(image, kSlot, Base(image) + kBe);
        const uint8_t lea[7] = {0x48, 0x8d, 0x3d, 0, 0, 0, 0};
        std::memcpy(image.data() + kLea, lea, 7);
        const int32_t disp = int32_t(kLe - (kLea + 7));
        std::memcpy(image.data() + kLea + 3, &disp, 4);
    }
    uint8_t* pool() { return image.data() + kPool; }
};

int Apply(Synth& s, const std::string& table, CfbNativeTextStats* stats, const char* build = kBuild) {
    char err[256] = {};
    return cfb_native_text_ptbr_apply(s.image.data(), kSize, s.pool(), kPoolBytes, build, table.data(), table.size(), stats,
                                      err, sizeof(err));
}

std::string Row(uint64_t rva, char enc, const std::string& en, const std::string& pt, uint32_t cap, const std::string& refs) {
    return Hex(rva) + "\t" + enc + "\t" + en + "\t" + pt + "\t" + std::to_string(cap) + "\t" + refs + "\n";
}

void TestSynthetic() {
    CfbNativeTextStats stats{};
    {
        Synth s;
        const std::string table = std::string(kHeader) + Row(kLone, 'l', "Hello", "Oi", 12, "");
        CHECK(Apply(s, table, &stats) == 1);
        CHECK(stats.in_place == 1 && stats.redirected == 0 && stats.stale == 0 && stats.rejected == 0);
        CHECK(Get16(s.image, kLone, false) == u"Oi");
        CHECK(s.image[kLone + 6] == 0 && s.image[kLone + 10] == 0); // the English tail is gone
    }
    {
        Synth s; // longer than the slot: the pool, the pointer and the lea follow
        const std::string table = std::string(kHeader) + Row(kBe, 'b', "Resume", "Continuar", 16, "p" + Hex(kSlot)) +
                                  Row(kLe, 'l', "Skip", "Pular agora", 10, "c" + Hex(kLea));
        CHECK(Apply(s, table, &stats) == 2);
        CHECK(stats.redirected == 2 && stats.in_place == 0);
        const uint64_t at = Get64(s.image, kSlot);
        CHECK(at >= Base(s.image) + kPool && at < Base(s.image) + kPool + kPoolBytes);
        const uint8_t* text = reinterpret_cast<const uint8_t*>(at);
        CHECK(text[0] == 0 && text[1] == 'C' && text[2] == 0 && text[3] == 'o'); // UTF-16BE
        int32_t disp;
        std::memcpy(&disp, s.image.data() + kLea + 3, 4);
        const uint64_t target = Base(s.image) + kLea + 7 + disp;
        CHECK(target >= Base(s.image) + kPool && target < Base(s.image) + kPool + kPoolBytes);
        CHECK(s.image[kLea] == 0x48 && s.image[kLea + 1] == 0x8d && s.image[kLea + 2] == 0x3d);
        CHECK(target != Base(s.image) + kLe && s.image[target - Base(s.image)] == 'P');
        CHECK(Get16(s.image, kBe, true) == u"Resume"); // the original stays for whatever else reads it
    }
    const auto refused = [&](const std::string& table, const char* build, int stale, int rejected) {
        Synth s;
        const Image before = s.image;
        CfbNativeTextStats st{};
        const int n = Apply(s, table, &st, build);
        return n == 0 && s.image == before && st.stale == stale && st.rejected == rejected;
    };
    const std::string head = kHeader;
    CHECK(refused(head + Row(kLone, 'l', "Hello", "Oi", 12, ""), "CUSA12345-1.00", 0, 0));
    CHECK(refused(head + Row(kLone, 'l', "Hellx", "Oi", 12, ""), kBuild, 1, 0));                  // another English
    CHECK(refused(head + Row(kLone, 'b', "Hello", "Oi", 12, ""), kBuild, 1, 0));                  // another encoding
    CHECK(refused(head + Row(kLone, 'l', "Hello", "Muito longo para caber", 12, ""), kBuild, 0, 1)); // no reference
    CHECK(refused(head + Row(kBe, 'b', "Resume", "Continuar", 16, "p" + Hex(kSlot + 8)), kBuild, 1, 0));
    CHECK(refused(head + Row(kLe, 'l', "Skip", "Pular agora", 10, "c" + Hex(kLea + 1)), kBuild, 1, 0));
    CHECK(refused(head + Row(kLone, 'l', "Hello", "\xf0\x9f\x98\x80", 12, ""), kBuild, 0, 1));    // not BMP
    CHECK(refused(head + Row(kLone, 'l', "Hello", "\xc3(", 12, ""), kBuild, 0, 1));              // not UTF-8
    CHECK(refused(head + "zz\tq\tHello\tOi\t12\t\n", kBuild, 0, 1));
    CHECK(refused(head + "1000\tl\tHello\n", kBuild, 0, 1));
    {
        Synth s;
        char err[256] = {};
        CHECK(cfb_native_text_ptbr_apply(s.image.data(), kSize, s.pool(), kPoolBytes, kBuild, "nope\n", 5, nullptr, err,
                                         sizeof(err)) == 0 &&
              err[0]);
    }
    {
        Synth s; // a pool too small
        const std::string table = head + Row(kBe, 'b', "Resume", "Continuar", 16, "p" + Hex(kSlot));
        CfbNativeTextStats st{};
        char err[256] = {};
        CHECK(cfb_native_text_ptbr_apply(s.image.data(), kSize, s.pool(), 8, kBuild, table.data(), table.size(), &st, err,
                                         sizeof(err)) == 0 &&
              st.rejected == 1);
    }
}

struct Row3 {
    uint64_t rva = 0;
    bool big = false;
    std::string en, pt;
    std::vector<std::string> refs;
};

std::vector<Row3> ParseTable(std::string_view table) {
    std::vector<Row3> rows;
    size_t pos = table.find('\n') + 1;
    while (pos < table.size()) {
        size_t end = table.find('\n', pos);
        if (end == std::string_view::npos) end = table.size();
        std::vector<std::string_view> f;
        std::string_view line = table.substr(pos, end - pos);
        for (size_t s = 0;;) {
            const size_t t = line.find('\t', s);
            f.push_back(line.substr(s, t == std::string_view::npos ? t : t - s));
            if (t == std::string_view::npos) break;
            s = t + 1;
        }
        Row3 r;
        r.rva = std::stoull(std::string(f[0]), nullptr, 16);
        r.big = f[1] == "b";
        r.en = f[2];
        r.pt = f[3];
        if (f.size() > 5)
            for (size_t s = 0; s < f[5].size();) {
                size_t c = f[5].find(',', s);
                if (c == std::string_view::npos) c = f[5].size();
                r.refs.emplace_back(f[5].substr(s, c - s));
                s = c + 1;
            }
        rows.push_back(r);
        pos = end + 1;
    }
    return rows;
}

std::u16string Utf16(std::string_view s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        const uint8_t c = uint8_t(s[i]);
        if (c < 0x80) out.push_back(c), i += 1;
        else if (c < 0xe0) out.push_back(char16_t((c & 0x1fu) << 6 | (uint8_t(s[i + 1]) & 0x3fu))), i += 2;
        else out.push_back(char16_t((c & 0x0fu) << 12 | (uint8_t(s[i + 1]) & 0x3fu) << 6 | (uint8_t(s[i + 2]) & 0x3fu))), i += 3;
    }
    return out;
}

void TestTable() {
    size_t size = 0;
    const char* data = cfb_native_text_ptbr_table(&size);
    const std::string_view table(data, size);
    CHECK(table.rfind("rva\tenc\ten\tpt_br\tcap\trefs\n", 0) == 0);
    const std::vector<Row3> rows = ParseTable(table);
    CHECK(rows.size() > 500);
    std::set<uint64_t> seen;
    for (const Row3& r : rows) {
        CHECK(seen.insert(r.rva).second);
        CHECK(r.pt != r.en && !r.pt.empty());
        CHECK(r.pt.find_first_of("\r\n\t") == std::string::npos);
        CHECK(r.pt.find("J1") == std::string::npos && r.pt.find("P1") == std::string::npos);
    }
    const auto find = [&](std::string_view en) {
        size_t n = 0;
        for (const Row3& r : rows) n += r.en == en;
        return n;
    };
    CHECK(find("Default Settings") >= 1 && find("Reverse") >= 1 && find("Japanese") >= 1 && find("Resume") >= 1);
    for (const Row3& r : rows) {
        if (r.en == "Default Settings") CHECK(r.pt == "Restaurar padr\xc3\xb5" "es");
        if (r.en == "Return") CHECK(r.pt == "Voltar");
        if (r.en == "Confirm") CHECK(r.pt == "Confirmar");
        if (r.en == "Resume") CHECK(r.pt == "Continuar");
        if (r.en == "Skip") CHECK(r.pt == "Pular");
        if (r.en == "On") CHECK(r.pt == "Ligado");
        if (r.en == "Off") CHECK(r.pt == "Desligado");
        if (r.en == "Reverse") CHECK(r.pt == "Invertido");
        if (r.en == "English") CHECK(r.pt == "Ingl\xc3\xaas");
        if (r.en == "Japanese") CHECK(r.pt == "Japon\xc3\xaas");
        if (r.en == "Safety") CHECK(r.pt == "Seguro");
        if (r.en == "Easy") CHECK(r.pt == "F\xc3\xa1" "cil");
        if (r.en == "Hard") CHECK(r.pt == "Dif\xc3\xad" "cil");
        if (r.en == "Classic") CHECK(r.pt == "Cl\xc3\xa1ssico");
        if (r.en == "Yes") CHECK(r.pt == "Sim");
    }
}

struct Boot {
    Image image;
    std::vector<std::pair<uint64_t, uint64_t>> relative;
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
        std::cout << "CFB_GAME_ROOT not set: the real executable was not checked.\n";
        return;
    }
    const fs::path out = fs::temp_directory_path() / ("cfb-native-text-tests-" + std::to_string(std::random_device()()));
    std::error_code ec;
    fs::remove_all(out, ec);
    const std::string built = cfb::BuildBootImage(cfb::PathFromUtf8(root), out);
    CHECK(built.empty());
    if (!built.empty()) std::cerr << "boot image: " << built << "\n";
    std::optional<Boot> boot = LoadBoot(out / "boot.bin");
    fs::remove_all(out, ec);
    CHECK(boot.has_value());
    if (!boot) return;
    const uint64_t size = boot->image.size();
    Image image = boot->image;
    image.resize(size + CFB_NATIVE_TEXT_POOL);
    const uint64_t base = Base(image);
    for (const auto& [target, value] : boot->relative) Put64(image, target, base + value);
    const Image relocated = image;

    size_t table_size = 0;
    const char* data = cfb_native_text_ptbr_table(&table_size);
    const std::vector<Row3> rows = ParseTable(std::string_view(data, table_size));
    CfbNativeTextStats stats{};
    char err[256] = {};
    const int changed = cfb_native_text_ptbr_apply(image.data(), size, image.data() + size, CFB_NATIVE_TEXT_POOL, kBuild, data,
                                                   table_size, &stats, err, sizeof(err));
    if (!changed) std::cerr << "apply: " << err << "\n";
    std::printf("real executable: %d of %d strings (%d in place, %d moved, %d stale, %d rejected)\n", changed, stats.rows,
                stats.in_place, stats.redirected, stats.stale, stats.rejected);
    CHECK(stats.rows == int(rows.size()));
    CHECK(stats.stale == 0 && stats.rejected == 0);
    CHECK(changed == stats.rows);

    for (const Row3& r : rows) {
        const std::u16string pt = Utf16(r.pt);
        bool shown = false;
        if (Get16(image, r.rva, r.big) == pt) {
            shown = true;
        } else {
            for (const std::string& ref : r.refs) {
                const uint64_t at = std::stoull(ref.substr(1), nullptr, 16);
                uint64_t target = 0;
                if (ref[0] == 'p') {
                    target = Get64(image, at);
                } else {
                    int32_t disp;
                    std::memcpy(&disp, image.data() + at + 3, 4);
                    target = base + at + 7 + disp;
                }
                if (target >= base + size && target < base + size + CFB_NATIVE_TEXT_POOL) {
                    shown = Get16(image, target - base, r.big) == pt;
                    if (!shown) break;
                }
            }
        }
        CHECK(shown);
    }
    // Only what the table names changed.
    size_t changed_bytes = 0, outside = 0;
    std::set<uint64_t> allowed;
    for (const Row3& r : rows) {
        for (uint64_t i = 0; i < 2 * (Utf16(r.en).size() + 1) + 128 * 2; ++i) allowed.insert(r.rva + i);
        for (const std::string& ref : r.refs) {
            const uint64_t at = std::stoull(ref.substr(1), nullptr, 16);
            for (uint64_t i = 0; i < 8; ++i) allowed.insert(at + i);
        }
    }
    for (uint64_t i = 0; i < size; ++i)
        if (image[i] != relocated[i]) {
            ++changed_bytes;
            if (!allowed.count(i)) ++outside;
        }
    CHECK(changed_bytes > 0 && outside == 0);
    Image again = image;
    CfbNativeTextStats second{};
    cfb_native_text_ptbr_apply(again.data(), size, again.data() + size, CFB_NATIVE_TEXT_POOL, kBuild, data, table_size, &second,
                               err, sizeof(err));
    CHECK(second.stale + second.rejected + second.in_place + second.redirected == second.rows);

    // Every character the Portuguese adds to the English has a glyph in Catherine.ttf, the font of the game's own text.
    cfb::prompts::CpkArchive base_cpk;
    std::string why;
    CHECK(base_cpk.Open(cfb::PathFromUtf8(root) / "data" / "Base.cpk", &why));
    const cfb::prompts::CpkEntry* entry = base_cpk.Find("font/Catherine.ttf");
    CHECK(entry != nullptr);
    if (!entry) return;
    const auto font = base_cpk.Read(*entry, 1u << 20, &why);
    CHECK(font.has_value());
    if (!font) return;
    const std::set<uint32_t> glyphs = FontCodePoints(*font);
    std::set<char16_t> missing;
    for (const Row3& r : rows) {
        const std::u16string en = Utf16(r.en);
        for (const char16_t c : Utf16(r.pt))
            if (en.find(c) == std::u16string::npos && !glyphs.count(c)) missing.insert(c);
    }
    for (const char16_t c : missing) std::fprintf(stderr, "  no glyph for U+%04X\n", unsigned(c));
    CHECK(missing.empty());
}

} // namespace

int main() {
    TestSynthetic();
    TestTable();
    TestRealGameIfPresent();
    if (g_failures) {
        std::cerr << g_failures << " failures\n";
        return 1;
    }
    std::cout << "native text tests passed\n";
    return 0;
}
