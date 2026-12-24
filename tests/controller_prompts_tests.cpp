// Controller prompts: the setting and its automatic choice, the containers the Xbox set is applied to (CPK with CRILAYLA
// entries, PAC, APK with ZZZ1 members, SPR0 sheets, DDS), BC3 blocks, the set itself and its all-or-nothing install.
// Synthetic files only, in an isolated temporary folder; with CFB_GAME_ROOT set to a prepared game folder, the embedded set
// is also applied to the real archives, read only, and the archives are checked to be unchanged.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include <zlib.h>

#include "controller_prompts.h"
#include "overlay_modules.h"
#include "prompt_archive.h"
#include "prompt_texture.h"
#include "cfb_launcher.h"
#include "cfb_online_view.h"
#include "settings.h"
extern "C" {
#include "runtime.h"
}

// What the runtime file system needs from the rest of the runtime.
extern "C" {
int runtime_online_active(void) { return 0; }
int32_t runtime_guest_errno(int host_errno) { return host_errno; }
int32_t* runtime_errno(void) {
    static int32_t value;
    return &value;
}
uintptr_t runtime_lookup(const RuntimeExport* table, size_t count, const char* name) {
    for (size_t i = 0; i < count; ++i) {
        if (!std::strcmp(table[i].name, name)) return reinterpret_cast<uintptr_t>(table[i].function);
    }
    return 0;
}
}

namespace {

using namespace cfb;
using namespace cfb::prompts;
namespace fs = std::filesystem;

int failures = 0;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

void Le32(Bytes& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i)));
}
void Le16(Bytes& out, uint32_t v) {
    out.push_back(uint8_t(v));
    out.push_back(uint8_t(v >> 8));
}
void Be(Bytes& out, uint64_t v, int size) {
    for (int i = size - 1; i >= 0; --i) out.push_back(uint8_t(v >> (8 * i)));
}
void Str(Bytes& out, const std::string& s) {
    Le16(out, uint32_t(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}

void Crypt(Bytes& b) {
    uint32_t m = 0x5F;
    for (uint8_t& x : b) {
        x ^= uint8_t(m);
        m = (m * 0x15) & 0xFF;
    }
}

// A @UTF table: per-row columns of type 0x0A (string), 4 (u32) or 6 (u64).
struct Column {
    std::string name;
    int type;
};
Bytes Utf(const std::vector<Column>& columns, const std::vector<std::vector<uint64_t>>& numbers,
          const std::vector<std::vector<std::string>>& texts) {
    Bytes strings = {'<', 'N', 'U', 'L', 'L', '>', 0};
    const auto add = [&](const std::string& s) {
        const uint32_t at = uint32_t(strings.size());
        strings.insert(strings.end(), s.begin(), s.end());
        strings.push_back(0);
        return at;
    };
    const uint32_t name = add("Table");
    Bytes cols, rows;
    for (const Column& c : columns) {
        cols.push_back(uint8_t(0x50 | c.type));
        Be(cols, add(c.name), 4);
    }
    for (size_t r = 0; r < numbers.size(); ++r) {
        size_t n = 0, t = 0;
        for (const Column& c : columns) {
            if (c.type == 0x0A) Be(rows, add(texts[r][t++]), 4);
            else Be(rows, numbers[r][n++], c.type == 6 ? 8 : 4);
        }
    }
    const uint32_t row_len = numbers.empty() ? 0 : uint32_t(rows.size() / numbers.size());
    const uint32_t rows_off = 24 + uint32_t(cols.size());
    Bytes p = {'@', 'U', 'T', 'F'};
    Be(p, 0, 4);
    Be(p, rows_off, 4);
    Be(p, rows_off + rows.size(), 4);
    Be(p, rows_off + rows.size() + strings.size(), 4);
    Be(p, name, 4);
    Be(p, columns.size(), 2);
    Be(p, row_len, 2);
    Be(p, numbers.size(), 4);
    p.insert(p.end(), cols.begin(), cols.end());
    p.insert(p.end(), rows.begin(), rows.end());
    p.insert(p.end(), strings.begin(), strings.end());
    const uint32_t size = uint32_t(p.size() - 8);
    for (int i = 0; i < 4; ++i) p[4 + i] = uint8_t(size >> (24 - 8 * i));
    return p;
}

Bytes Section(const char* magic, Bytes packet) {
    Bytes out(magic, magic + 4);
    Le32(out, 0xFF);
    Le32(out, uint32_t(packet.size()));
    Le32(out, 0);
    out.insert(out.end(), packet.begin(), packet.end());
    return out;
}

// A CRILAYLA block holding `payload` with literal bytes only.
Bytes Crilayla(const Bytes& payload) {
    const Bytes head(payload.begin(), payload.begin() + 0x100), body(payload.begin() + 0x100, payload.end());
    std::vector<int> bits;
    for (auto it = body.rbegin(); it != body.rend(); ++it) {
        bits.push_back(0);
        for (int i = 7; i >= 0; --i) bits.push_back((*it >> i) & 1);
    }
    while (bits.size() % 8) bits.push_back(0);
    Bytes stream;
    for (size_t i = 0; i < bits.size(); i += 8) {
        uint8_t b = 0;
        for (int k = 0; k < 8; ++k) b = uint8_t(b << 1 | bits[i + k]);
        stream.push_back(b);
    }
    std::reverse(stream.begin(), stream.end());
    Bytes out = {'C', 'R', 'I', 'L', 'A', 'Y', 'L', 'A'};
    Le32(out, uint32_t(body.size()));
    Le32(out, uint32_t(stream.size()));
    out.insert(out.end(), stream.begin(), stream.end());
    out.insert(out.end(), head.begin(), head.end());
    return out;
}

// An encrypted-header CPK with the files given, the second one CRILAYLA-compressed.
Bytes MakeCpk(const std::vector<std::pair<std::string, Bytes>>& files) {
    constexpr uint64_t kToc = 0x800, kContent = 0x1000, kAlign = 0x800;
    Bytes content;
    std::vector<std::vector<uint64_t>> numbers;
    std::vector<std::vector<std::string>> texts;
    for (size_t i = 0; i < files.size(); ++i) {
        const Bytes stored = i == 1 ? Crilayla(files[i].second) : files[i].second;
        while (content.size() % kAlign) content.push_back(0);
        const std::string& path = files[i].first;
        texts.push_back({path.substr(0, path.rfind('/')), path.substr(path.rfind('/') + 1)});
        numbers.push_back({stored.size(), files[i].second.size(), kContent - 0x800 + content.size(), i});
        content.insert(content.end(), stored.begin(), stored.end());
    }
    Bytes toc = Section("TOC ", Utf({{"DirName", 0x0A}, {"FileName", 0x0A}, {"FileSize", 4}, {"ExtractSize", 4},
                                     {"FileOffset", 6}, {"ID", 4}},
                                    numbers, texts));
    Bytes header_packet = Utf({{"TocOffset", 6}, {"ContentOffset", 6}, {"Files", 4}, {"Align", 4}},
                              {{kToc, kContent, files.size(), kAlign}}, {{}});
    Crypt(header_packet);
    Bytes cpk = Section("CPK ", header_packet);
    cpk.resize(kToc, 0);
    cpk.insert(cpk.end(), toc.begin(), toc.end());
    cpk.resize(kContent, 0);
    cpk.insert(cpk.end(), content.begin(), content.end());
    return cpk;
}

Bytes MakeDds(uint32_t w, uint32_t h, uint8_t fill) {
    Bytes dds(128, 0);
    std::memcpy(dds.data(), "DDS ", 4);
    dds[4] = 124;
    for (int i = 0; i < 4; ++i) {
        dds[12 + i] = uint8_t(h >> (8 * i));
        dds[16 + i] = uint8_t(w >> (8 * i));
    }
    std::memcpy(dds.data() + 84, "DXT5", 4);
    Bytes surface(size_t(w) * h, fill);
    uint8_t opaque[64];
    for (int i = 0; i < 16; ++i) {
        opaque[i * 4] = 200;
        opaque[i * 4 + 1] = 40;
        opaque[i * 4 + 2] = 90;
        opaque[i * 4 + 3] = 255;
    }
    for (size_t b = 0; b < surface.size(); b += 16) EncodeBc3Block(opaque, surface.data() + b);
    dds.insert(dds.end(), surface.begin(), surface.end());
    return dds;
}

// An SPR0 sheet with one texture, id 3.
Bytes MakeSpd(const Bytes& dds) {
    Bytes spd(0x20, 0);
    std::memcpy(spd.data(), "SPR0", 4);
    spd[0x14] = 1;
    spd[0x18] = 0x20;
    spd[0x1C] = 0x50;
    Bytes entry;
    Le32(entry, 3);
    Le32(entry, 0);
    Le32(entry, 0x50);
    Le32(entry, uint32_t(dds.size()));
    entry.resize(0x30, 0);
    spd.insert(spd.end(), entry.begin(), entry.end());
    spd.insert(spd.end(), dds.begin(), dds.end());
    return spd;
}

Bytes MakePac(const std::vector<std::pair<std::string, Bytes>>& members) {
    Bytes pac;
    for (const auto& [name, data] : members) {
        Bytes head(256, 0);
        std::memcpy(head.data(), name.data(), name.size());
        for (int i = 0; i < 4; ++i) head[252 + i] = uint8_t(data.size() >> (8 * i));
        pac.insert(pac.end(), head.begin(), head.end());
        pac.insert(pac.end(), data.begin(), data.end());
        while (pac.size() % 64) pac.push_back(0);
    }
    return pac;
}

Bytes MakeApk(const std::vector<std::pair<std::string, Bytes>>& members) {
    Bytes apk;
    Le32(apk, 0x20000);
    Le32(apk, uint32_t(members.size()));
    Le32(apk, 16);
    Le32(apk, 60);
    const size_t table = apk.size();
    apk.resize(table + members.size() * 0xB0, 0);
    for (size_t i = 0; i < members.size(); ++i) {
        uint8_t* e = apk.data() + table + i * 0xB0;
        std::memcpy(e, members[i].first.data(), members[i].first.size());
        const uint32_t size = uint32_t(members[i].second.size()), offset = uint32_t(apk.size());
        for (int k = 0; k < 4; ++k) {
            apk[table + i * 0xB0 + 0x80 + k] = uint8_t(size >> (8 * k));
            apk[table + i * 0xB0 + 0x98 + k] = uint8_t(offset >> (8 * k));
        }
        apk.insert(apk.end(), members[i].second.begin(), members[i].second.end());
    }
    return apk;
}

// The bytes of `length` a reader of an overlaid file sees.
Bytes Overlaid(const Bytes& host, const ArchiveOverlay& overlay) {
    Bytes view(overlay.length, 0);
    std::copy(host.begin(), host.begin() + std::ptrdiff_t(std::min<uint64_t>(host.size(), overlay.length)), view.begin());
    for (const FilePatch& p : overlay.patches) std::copy(p.data.begin(), p.data.end(), view.begin() + std::ptrdiff_t(p.offset));
    return view;
}

Bytes Image(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    Bytes rgba;
    for (uint32_t i = 0; i < w * h; ++i) rgba.insert(rgba.end(), {r, g, b, a});
    return rgba;
}

Bytes PackBytes(const std::vector<std::pair<std::pair<uint32_t, uint32_t>, Bytes>>& images, const Bytes& targets,
                uint32_t target_count) {
    Bytes out = {'C', 'F', 'B', 'X', 'P', 'R', 'M', '1'};
    Le32(out, uint32_t(images.size()));
    for (const auto& [size, rgba] : images) {
        uLongf packed_size = compressBound(uLong(rgba.size()));
        Bytes packed(packed_size);
        compress(packed.data(), &packed_size, rgba.data(), uLong(rgba.size()));
        Le16(out, size.first);
        Le16(out, size.second);
        Le32(out, uint32_t(packed_size));
        out.insert(out.end(), packed.begin(), packed.begin() + std::ptrdiff_t(packed_size));
    }
    Le32(out, target_count);
    out.insert(out.end(), targets.begin(), targets.end());
    return out;
}

void Target(Bytes& out, const std::string& archive, const std::string& entry, const Bytes& data,
            const std::vector<std::tuple<std::string, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>>& regions,
            const std::vector<std::tuple<std::string, uint32_t, Bytes, Bytes>>& words) {
    Str(out, archive);
    Str(out, entry);
    Le32(out, uint32_t(data.size()));
    Le32(out, Crc32(data));
    Le32(out, uint32_t(regions.size()));
    for (const auto& [member, texture, x, y, w, h, image] : regions) {
        Str(out, member);
        Le32(out, texture);
        Le16(out, x);
        Le16(out, y);
        Le16(out, w);
        Le16(out, h);
        Le32(out, image);
    }
    Le32(out, uint32_t(words.size()));
    for (const auto& [member, offset, before, after] : words) {
        Str(out, member);
        Le32(out, offset);
        Le16(out, uint32_t(before.size()));
        out.insert(out.end(), before.begin(), before.end());
        out.insert(out.end(), after.begin(), after.end());
    }
}

Bytes Utf16(const std::u16string& text) {
    Bytes out;
    for (char16_t c : text) Le16(out, c);
    return out;
}

// One decoded pixel of a BC3 surface.
std::array<uint8_t, 4> Pixel(const uint8_t* surface, uint32_t width, uint32_t x, uint32_t y) {
    uint8_t block[64];
    DecodeBc3Block(surface + (size_t(y / 4) * (width / 4) + x / 4) * 16, block);
    const uint8_t* p = block + ((y % 4) * 4 + x % 4) * 4;
    return {p[0], p[1], p[2], p[3]};
}

void WriteFile(const fs::path& path, const Bytes& data) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}

Bytes ReadFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}

void TestSetting(const fs::path& folder) {
    CHECK(ParsePromptStyle("auto") == PromptStyle::kAutomatic);
    CHECK(ParsePromptStyle("xbox") == PromptStyle::kXbox);
    CHECK(ParsePromptStyle("playstation") == PromptStyle::kPlayStation);
    CHECK(ParsePromptStyle("") == PromptStyle::kAutomatic);
    CHECK(ParsePromptStyle("Xbox") == PromptStyle::kAutomatic);
    CHECK(ParsePromptStyle("nintendo") == PromptStyle::kAutomatic);
    CHECK(IsValidSetting(kControllerPromptsKey, "auto") && IsValidSetting(kControllerPromptsKey, "xbox") &&
          IsValidSetting(kControllerPromptsKey, "playstation"));
    CHECK(!IsValidSetting(kControllerPromptsKey, "steam") && !IsValidSetting(kControllerPromptsKey, ""));
    const auto has_default = [] {
        for (const ManagedSetting& s : ManagedSettings()) {
            if (s.key == kControllerPromptsKey) return s.default_value == "auto";
        }
        return false;
    };
    CHECK(has_default());

    const fs::path ini = folder / "cfb.ini";
    {
        std::ofstream(ini) << "# an older file\nframe_rate = 30\npad_cross = a\n";
    }
    CHECK(LauncherSettings(ini).Get(kControllerPromptsKey, "auto") == "auto"); // a file from before the setting
    {
        LauncherSettings s(ini);
        s.Set(kControllerPromptsKey, "playstation");
        CHECK(s.Save());
    }
    CHECK(LauncherSettings(ini).Get(kControllerPromptsKey, "auto") == "playstation");
    const std::string text = [&] {
        std::ifstream in(ini);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }();
    CHECK(text.find("controller_prompts = playstation") != std::string::npos || text.find("controller_prompts=playstation") != std::string::npos);
    CHECK(text.find("pad_cross") != std::string::npos && text.find("frame_rate") != std::string::npos);
    {
        std::ofstream(ini) << "controller_prompts = gamecube\n";
    }
    CHECK(LauncherSettings(ini).Get(kControllerPromptsKey, "auto") == "auto");
}

void TestLanguages() {
    CHECK(EntryLanguage("title/F_setting.APK") == 'F');
    CHECK(EntryLanguage("puzzle/script_G/p01_01.bf") == 'G');
    CHECK(EntryLanguage("keyfree/kfsprite/I/cath_main01sp2.spd") == 'I');
    CHECK(EntryLanguage("event_S/event_skiphelp02sp2.spd") == 'S');
    CHECK(EntryLanguage("vs/F/roomsearch.spd") == 'F');
    CHECK(EntryLanguage("kflounge/message/S_lgmsg.bmd") == 'S');
    CHECK(EntryLanguage("title/setting.APK") == 0);
    CHECK(EntryLanguage("tuto_image/image055.dds") == 0);
    CHECK(EntryLanguage("puzzle/panel/GoodEscape_02sp2.spd") == 0);
    CHECK(EntryLanguage("config/config_03.spd") == 0);
    CHECK(LanguageLetter(1) == 0 && LanguageLetter(2) == 'F' && LanguageLetter(3) == 'S' && LanguageLetter(4) == 'G' &&
          LanguageLetter(5) == 'I' && LanguageLetter(9) == 0);
}

void TestAutomatic() {
    CHECK(PadFamilyOfType(SDL_GAMEPAD_TYPE_XBOX360) == PadFamily::kXbox);
    CHECK(PadFamilyOfType(SDL_GAMEPAD_TYPE_XBOXONE) == PadFamily::kXbox);
    CHECK(PadFamilyOfType(SDL_GAMEPAD_TYPE_PS3) == PadFamily::kPlayStation);
    CHECK(PadFamilyOfType(SDL_GAMEPAD_TYPE_PS4) == PadFamily::kPlayStation);
    CHECK(PadFamilyOfType(SDL_GAMEPAD_TYPE_PS5) == PadFamily::kPlayStation);
    CHECK(PadFamilyOfType(SDL_GAMEPAD_TYPE_STANDARD) == PadFamily::kOther);
    CHECK(PadFamilyOfType(SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO) == PadFamily::kOther);
    CHECK(UsesXboxPrompts(PromptStyle::kAutomatic, PadFamily::kXbox));
    CHECK(!UsesXboxPrompts(PromptStyle::kAutomatic, PadFamily::kPlayStation));
    CHECK(UsesXboxPrompts(PromptStyle::kAutomatic, PadFamily::kOther));
    CHECK(UsesXboxPrompts(PromptStyle::kAutomatic, PadFamily::kNone));
    for (PadFamily f : {PadFamily::kNone, PadFamily::kXbox, PadFamily::kPlayStation, PadFamily::kOther}) {
        CHECK(UsesXboxPrompts(PromptStyle::kXbox, f));
        CHECK(!UsesXboxPrompts(PromptStyle::kPlayStation, f));
    }
}

void TestBc3() {
    std::mt19937 random(7);
    double error = 0, visible = 0;
    for (int n = 0; n < 2000; ++n) {
        uint8_t in[64], block[16], out[64];
        const int base = int(random() % 200);
        for (int i = 0; i < 16; ++i) {
            for (int c = 0; c < 3; ++c) in[i * 4 + c] = uint8_t(base + (i * (c + 1)) % 40);
            in[i * 4 + 3] = uint8_t(i < 4 ? 0 : i < 8 ? 255 : 30 * (i - 8));
        }
        EncodeBc3Block(in, block);
        DecodeBc3Block(block, out);
        for (int i = 0; i < 16; ++i) {
            CHECK(std::abs(out[i * 4 + 3] - in[i * 4 + 3]) <= 18);
            if (in[i * 4 + 3] == 0) CHECK(out[i * 4 + 3] == 0);
            if (in[i * 4 + 3] == 255) CHECK(out[i * 4 + 3] == 255);
            if (in[i * 4 + 3] == 0) continue; // a colour nobody sees
            for (int c = 0; c < 3; ++c) error += std::pow(out[i * 4 + c] - in[i * 4 + c], 2);
            visible += 3;
        }
    }
    const double psnr = 10 * std::log10(255.0 * 255.0 / (error / visible));
    std::printf("BC3 colour PSNR of visible pixels: %.1f dB\n", psnr);
    CHECK(psnr > 32);
    // Flat and two-colour blocks come back exactly where 565 can hold them.
    uint8_t flat[64], block[16], out[64];
    for (int i = 0; i < 16; ++i) {
        flat[i * 4] = i % 2 ? 255 : 0;
        flat[i * 4 + 1] = i % 2 ? 255 : 0;
        flat[i * 4 + 2] = i % 2 ? 255 : 0;
        flat[i * 4 + 3] = i % 2 ? 255 : 0;
    }
    EncodeBc3Block(flat, block);
    DecodeBc3Block(block, out);
    for (int i = 0; i < 16; ++i) {
        CHECK(out[i * 4 + 3] == flat[i * 4 + 3]);
        if (flat[i * 4 + 3]) CHECK(std::memcmp(out + i * 4, flat + i * 4, 3) == 0);
    }

    // A region replaces its pixels and keeps the others of the blocks it touches.
    Bytes dds = MakeDds(16, 16, 0);
    std::span<uint8_t> surface(dds.data() + 128, 256);
    const auto before = Pixel(surface.data(), 16, 1, 1);
    CHECK(ReplaceBc3Region(surface, 16, 16, 3, 3, 6, 5, Image(6, 5, 20, 200, 30, 255)));
    const auto inside = Pixel(surface.data(), 16, 4, 4), outside = Pixel(surface.data(), 16, 1, 1);
    CHECK(std::abs(inside[1] - 200) < 8 && inside[3] == 255);
    CHECK(std::abs(outside[0] - before[0]) < 8 && std::abs(outside[2] - before[2]) < 8);
    const Bytes crop = DecodeBc3Region(surface, 16, 16, 3, 5, 7, 5);
    CHECK(crop.size() == 7 * 5 * 4);
    if (crop.size() == 7 * 5 * 4) {
        for (int y = 0; y < 5; ++y) {
            for (int x = 0; x < 7; ++x) {
                const auto pixel = Pixel(surface.data(), 16, x + 3, y + 5);
                CHECK(std::equal(pixel.begin(), pixel.end(), crop.begin() + (y * 7 + x) * 4));
            }
        }
    }
    CHECK(DecodeBc3Region(surface, 16, 16, 15, 0, 2, 1).empty());
    CHECK(DecodeBc3Region(surface.first(255), 16, 16, 0, 0, 4, 4).empty());
    CHECK(Pixel(surface.data(), 16, 12, 12) == Pixel(MakeDds(16, 16, 0).data() + 128, 16, 12, 12)); // untouched block
    CHECK(ReplaceBc3Region(surface, 16, 16, 0, 0, 16, 16, Image(16, 16, 0, 0, 0, 0)));
    CHECK(Pixel(surface.data(), 16, 9, 9)[3] == 0);
    CHECK(!ReplaceBc3Region(surface, 16, 16, 12, 12, 8, 2, Image(8, 2, 0, 0, 0, 0)));
    CHECK(!ReplaceBc3Region(surface, 16, 16, 0, 0, 4, 4, Image(4, 3, 0, 0, 0, 0)));
    CHECK(!ReplaceBc3Region(surface, 18, 16, 0, 0, 4, 4, Image(4, 4, 0, 0, 0, 0)));
}

// Modules of one overlay over a synthetic archive: a failing one leaves nothing behind and takes no other with it.
void TestOverlayModules(const fs::path& folder) {
    const Bytes one(0x300, 1), two(0x300, 2), three(0x300, 3), four(0x300, 4);
    const Bytes cpk = MakeCpk({{"a/one.bin", one}, {"a/two.bin", two}, {"a/three.bin", three}, {"a/four.bin", four}});
    const fs::path file = folder / "data" / "Modules.cpk";
    WriteFile(file, cpk);
    CpkArchive archive;
    std::string error;
    CHECK(archive.Open(file, &error));

    const auto replace = [](const char* name, const char* path, uint8_t fill) {
        return OverlayModule{name, [path, fill](EntryStage& stage, std::string*) {
                                 stage.Put(path, Bytes(0x200, fill));
                                 return true;
                             }};
    };
    const auto bytes_of = [](const Composition& composition, std::string_view path) -> const Bytes* {
        for (const auto& [name, data] : composition.entries)
            if (name == path) return &data;
        return nullptr;
    };
    const auto failure = [](const Composition& composition, std::string_view module) -> std::string {
        for (const ModuleFailure& failed : composition.failed)
            if (failed.module == module) return failed.error;
        return {};
    };

    // Every way a module fails, each between modules that succeed; all of them staged a change first.
    const std::vector<OverlayModule> modules = {
        replace("first", "a/one.bin", 10),
        {"refuses",
         [](EntryStage& stage, std::string* why) {
             stage.Put("a/two.bin", Bytes(8, 20));
             *why = "bad input";
             return false;
         }},
        {"allocation",
         [](EntryStage& stage, std::string*) -> bool {
             stage.Put("a/two.bin", Bytes(8, 21));
             throw std::bad_alloc();
         }},
        {"throws",
         [](EntryStage& stage, std::string*) -> bool {
             stage.Put("a/two.bin", Bytes(8, 22));
             throw std::runtime_error("broken resource");
         }},
        {"missing entry",
         [](EntryStage& stage, std::string*) {
             stage.Put("a/two.bin", Bytes(8, 23));
             stage.Put("a/none.bin", Bytes(8, 23));
             return true;
         }},
        {"empty entry",
         [](EntryStage& stage, std::string*) {
             stage.Put("a/two.bin", {});
             return true;
         }},
        {"twice",
         [](EntryStage& stage, std::string*) {
             stage.Put("a/two.bin", Bytes(8, 24));
             stage.Put("A/TWO.BIN", Bytes(8, 24));
             return true;
         }},
        {"conflict",
         [](EntryStage& stage, std::string*) {
             stage.Put("a/two.bin", Bytes(8, 25));
             stage.Put("A/One.bin", Bytes(8, 25));
             return true;
         }},
        replace("last", "a/three.bin", 30),
    };
    const Composition composition = ComposeModules(archive, modules);
    CHECK((composition.applied == std::vector<std::string>{"first", "last"}));
    CHECK(composition.Applied("first") && !composition.Applied("conflict"));
    CHECK(composition.failed.size() == 7 && composition.entries.size() == 2);
    CHECK(failure(composition, "refuses") == "bad input");
    CHECK(failure(composition, "allocation") == "out of memory");
    CHECK(failure(composition, "throws") == "broken resource");
    CHECK(failure(composition, "missing entry").find("a/none.bin") != std::string::npos);
    CHECK(failure(composition, "empty entry").find("no data") != std::string::npos);
    CHECK(failure(composition, "twice").find("two replacements") != std::string::npos);
    CHECK(failure(composition, "conflict").find("conflicts") != std::string::npos);
    CHECK(bytes_of(composition, "a/two.bin") == nullptr);
    CHECK(bytes_of(composition, "a/one.bin") && *bytes_of(composition, "a/one.bin") == Bytes(0x200, 10));

    // A module that reads what an earlier one left builds on it.
    const std::vector<OverlayModule> layered = {
        replace("base", "a/one.bin", 10),
        {"layer",
         [](EntryStage& stage, std::string*) {
             const Bytes* base = stage.Read("A/ONE.BIN");
             if (!base) return false;
             Bytes painted = *base;
             painted[0] = 99;
             stage.Put("a/one.bin", std::move(painted));
             return true;
         }},
    };
    const Composition built = ComposeModules(archive, layered);
    CHECK(built.failed.empty() && built.entries.size() == 1);
    CHECK(built.entries.size() == 1 && built.entries[0].second[0] == 99 && built.entries[0].second[1] == 10);

    // The composed overlay serves the applied modules' entries and the originals of the rest; the file is unchanged.
    std::vector<std::pair<std::string, const Bytes*>> replaced;
    for (const auto& [path, data] : composition.entries) replaced.emplace_back(path, &data);
    const std::optional<ArchiveOverlay> overlay = archive.Overlay(replaced, &error);
    CHECK(overlay.has_value());
    if (!overlay) return;
    WriteFile(folder / "data" / "ModulesView.cpk", Overlaid(cpk, *overlay));
    CpkArchive view;
    CHECK(view.Open(folder / "data" / "ModulesView.cpk", &error));
    const std::pair<const char*, Bytes> expected[] = {
        {"a/one.bin", Bytes(0x200, 10)}, {"a/two.bin", two}, {"a/three.bin", Bytes(0x200, 30)}, {"a/four.bin", four}};
    for (const auto& [path, data] : expected) {
        const CpkEntry* entry = view.Find(path);
        CHECK(entry && view.Read(*entry, 1 << 20, &error) == data);
    }
    // Either of two independent modules fails alone, both fail, both succeed, or there are none; order does not matter.
    const auto composed = [&](const std::vector<OverlayModule>& list) {
        const Composition result = ComposeModules(archive, list);
        std::map<std::string, Bytes> entries(result.entries.begin(), result.entries.end());
        return std::pair{entries, result.failed.size()};
    };
    const auto broken = [](const char* name) {
        return OverlayModule{name, [](EntryStage&, std::string*) { return false; }};
    };
    const OverlayModule a = replace("a", "a/one.bin", 40), b = replace("b", "a/two.bin", 50);
    const std::map<std::string, Bytes> only_a = {{"a/one.bin", Bytes(0x200, 40)}};
    const std::map<std::string, Bytes> only_b = {{"a/two.bin", Bytes(0x200, 50)}};
    const std::map<std::string, Bytes> both = {{"a/one.bin", Bytes(0x200, 40)}, {"a/two.bin", Bytes(0x200, 50)}};
    CHECK((composed({broken("a"), b}) == std::pair{only_b, size_t(1)}));
    CHECK((composed({a, broken("b")}) == std::pair{only_a, size_t(1)}));
    CHECK((composed({broken("a"), broken("b")}) == std::pair{std::map<std::string, Bytes>{}, size_t(2)}));
    CHECK((composed({a, b}) == std::pair{both, size_t(0)}));
    CHECK((composed({b, a}) == std::pair{both, size_t(0)}));
    CHECK((composed({}) == std::pair{std::map<std::string, Bytes>{}, size_t(0)}));
    // Out of order, only the module that needs the earlier one fails.
    const Composition reversed = ComposeModules(archive, std::vector<OverlayModule>{layered[1], layered[0]});
    CHECK(reversed.applied == std::vector<std::string>{"base"});
    CHECK(reversed.failed.size() == 1 && reversed.failed[0].module == "layer");
    CHECK(reversed.entries.size() == 1 && reversed.entries[0].second == Bytes(0x200, 10));
    const OverlayModule tolerant = {"tolerant", [](EntryStage& stage, std::string*) {
                                        const Bytes* under = stage.Read("a/one.bin");
                                        stage.Put("a/one.bin", Bytes(0x200, under ? 61 : 60));
                                        return true;
                                    }};
    const Composition swapped = ComposeModules(archive, std::vector<OverlayModule>{tolerant, a});
    CHECK(swapped.applied == std::vector<std::string>{"tolerant"});
    CHECK(failure(swapped, "a").find("conflicts") != std::string::npos);

    // Optional replacements are left out when they cannot be built with the required ones.
    const Bytes kept(0x200, 70), extra(0x200, 80), empty;
    const Replacements required = {{"a/one.bin", &kept}};
    const auto overlaid_names = [](const ArchiveOverlay& result) {
        std::vector<std::string> names;
        for (const FilePatch& patch : result.patches)
            if (!patch.label.empty()) names.push_back(patch.label);
        return names;
    };
    std::string dropped;
    std::optional<ArchiveOverlay> kept_overlay =
        OverlayKeeping(archive, required, {{"a/two.bin", &extra}}, &dropped, &error);
    CHECK(kept_overlay && dropped.empty());
    CHECK((kept_overlay && overlaid_names(*kept_overlay) == std::vector<std::string>{"a/one.bin", "a/two.bin"}));
    for (const Replacements& bad : {Replacements{{"a/two.bin", &extra}, {"a/none.bin", &extra}},
                                    Replacements{{"A/ONE.BIN", &extra}}, Replacements{{"a/two.bin", &empty}},
                                    Replacements{{"a/two.bin", nullptr}},
                                    Replacements{{"a/two.bin", &extra}, {"a/two.bin", &extra}}}) {
        kept_overlay = OverlayKeeping(archive, required, bad, &dropped, &error);
        CHECK(kept_overlay && !dropped.empty());
        CHECK(kept_overlay && overlaid_names(*kept_overlay) == std::vector<std::string>{"a/one.bin"});
    }
    CHECK(!OverlayKeeping(archive, {}, {{"a/none.bin", &extra}}, &dropped, &error) && !error.empty());

    // Build attempts run in order of preference until one succeeds, whatever the others do.
    std::vector<int> ran;
    const auto attempt = [&ran](int id, std::function<std::optional<Installation>(std::string*)> build) {
        return BuildAttempt{std::to_string(id), [&ran, id, build](std::string* why) {
                                ran.push_back(id);
                                return build(why);
                            }};
    };
    const auto installs = [](std::string*) {
        Installation result;
        result.entries = 1;
        return std::optional<Installation>(result);
    };
    const std::vector<BuildAttempt> attempts = {
        attempt(0, [](std::string*) -> std::optional<Installation> { throw std::bad_alloc(); }),
        attempt(1, [](std::string*) -> std::optional<Installation> { throw std::runtime_error("broken resource"); }),
        attempt(2,
                [](std::string* why) -> std::optional<Installation> {
                    *why = "bad input";
                    return std::nullopt;
                }),
        attempt(3, installs), attempt(4, installs)};
    std::vector<ModuleFailure> failed;
    const std::optional<Built> first = FirstBuild(attempts, &failed);
    CHECK(first && first->attempt == 3 && first->installation.entries == 1);
    CHECK((ran == std::vector<int>{0, 1, 2, 3}));
    CHECK(failed.size() == 3 && failed[0].error == "out of memory" && failed[1].error == "broken resource" &&
          failed[2].error == "bad input");
    failed.clear();
    CHECK(!FirstBuild({}, &failed) && failed.empty());

    std::ifstream in(file, std::ios::binary);
    CHECK((Bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()} == cpk));
}

void TestContainers(const fs::path& folder) {
    Bytes text(0x400);
    for (size_t i = 0; i < text.size(); ++i) text[i] = uint8_t(i * 13 + 1);
    const Bytes sheet = MakeSpd(MakeDds(16, 16, 0));
    const Bytes cpk = MakeCpk({{"ui/sheet.spd", sheet}, {"msg/text.bmd", text}, {"ui/other.bin", Bytes(300, 7)}});
    WriteFile(folder / "data" / "Test.cpk", cpk);
    CpkArchive archive;
    std::string error;
    CHECK(archive.Open(folder / "data" / "Test.cpk", &error));
    CHECK(archive.entries().size() == 3);
    const CpkEntry* compressed = archive.Find("MSG/Text.BMD");
    CHECK(compressed && compressed->extract_size == text.size());
    std::optional<Bytes> read = compressed ? archive.Read(*compressed, 1 << 20, &error) : std::nullopt;
    CHECK(read && *read == text);
    CHECK(compressed && !archive.Read(*compressed, 100, &error)); // decompression limit

    // Replaced entries are appended, aligned, and the table of contents points at them; the rest reads as before.
    Bytes changed = sheet;
    changed[200] ^= 0xFF;
    const std::vector<std::pair<std::string, const Bytes*>> replaced = {{"ui/sheet.spd", &changed}, {"msg/text.bmd", &text}};
    std::optional<ArchiveOverlay> overlay = archive.Overlay(replaced, &error);
    CHECK(overlay && overlay->length > cpk.size());
    if (overlay) {
        for (const FilePatch& p : overlay->patches) CHECK(p.offset + p.data.size() <= overlay->length);
        WriteFile(folder / "data" / "View.cpk", Overlaid(cpk, *overlay));
        CpkArchive view;
        CHECK(view.Open(folder / "data" / "View.cpk", &error));
        const CpkEntry* e = view.Find("ui/sheet.spd");
        CHECK(e && e->offset >= cpk.size() && e->offset % 0x800 == 0 && e->size == e->extract_size);
        CHECK(e && view.Read(*e, 1 << 20, &error) == changed);
        const CpkEntry* t = view.Find("msg/text.bmd");
        CHECK(t && view.Read(*t, 1 << 20, &error) == text);
        const CpkEntry* o = view.Find("ui/other.bin");
        CHECK(o && view.Read(*o, 1 << 20, &error) == Bytes(300, 7));
    }
    const std::vector<std::pair<std::string, const Bytes*>> missing = {{"ui/none.spd", &changed}};
    CHECK(!archive.Overlay(missing, &error));

    // Malformed archives are refused.
    for (size_t cut : {size_t(8), size_t(0x700), size_t(0x900)}) {
        WriteFile(folder / "data" / "Cut.cpk", Bytes(cpk.begin(), cpk.begin() + std::ptrdiff_t(cut)));
        CpkArchive bad;
        CHECK(!bad.Open(folder / "data" / "Cut.cpk", &error));
    }
    Bytes corrupt = Crilayla(text);
    corrupt[12] = 0xFF;
    CHECK(!CrilaylaDecompress(corrupt, 1 << 20, &error));

    // PAC and APK members; ZZZ1 round trip; an APK member replaced moves the ones after it.
    const Bytes pac = MakePac({{"a.spd", sheet}, {"b.bin", Bytes(70, 1)}});
    std::optional<std::vector<Member>> pm = PacMembers(pac, &error);
    CHECK(pm && pm->size() == 2 && FindMember(*pm, "B.BIN") && FindMember(*pm, "b.bin")->size == 70);
    CHECK(!PacMembers(Bytes(10, 0), &error));
    Bytes big(200000);
    for (size_t i = 0; i < big.size(); ++i) big[i] = uint8_t((i / 7) * 31);
    const Bytes packed = Zzz1Compress(big);
    CHECK(IsZzz1(packed) && Zzz1Decompress(packed, 1 << 20, &error) == big);
    CHECK(!Zzz1Decompress(packed, 1000, &error));
    Bytes broken = packed;
    broken[broken.size() - 5] ^= 0x55;
    CHECK(!Zzz1Decompress(broken, 1 << 20, &error));
    const Bytes apk = MakeApk({{"x/one.dds", Bytes(40, 2)}, {"x/sheet.spd", Zzz1Compress(sheet)}, {"x/three.bin", Bytes(90, 3)}});
    std::optional<Bytes> rebuilt = ApkReplace(apk, "x/sheet.spd", Bytes(10, 9), &error);
    std::optional<std::vector<Member>> am = rebuilt ? ApkMembers(*rebuilt, &error) : std::nullopt;
    CHECK(am && am->size() == 3);
    if (am) {
        CHECK((*am)[1].size == 10 && (*am)[2].offset == (*am)[1].offset + 10);
        CHECK(Bytes(rebuilt->begin() + std::ptrdiff_t((*am)[2].offset), rebuilt->begin() + std::ptrdiff_t((*am)[2].offset + 90)) ==
              Bytes(90, 3));
    }
    CHECK(!ApkReplace(apk, "x/none", Bytes(1), &error));
    CHECK(SpdTexture(sheet, 3, &error) && !SpdTexture(sheet, 4, &error));
}

void TestPack(const fs::path& folder) {
    std::string error;
    const Bytes sheet = MakeSpd(MakeDds(16, 16, 0));
    const Bytes message = Utf16(u"Press the \xD901\x0004L1 button\xD901\x0001 to undo.");
    const Bytes apk = MakeApk({{"x/one.dds", Bytes(40, 2)}, {"x/sheet.spd", Zzz1Compress(sheet)}});
    const Bytes pac = MakePac({{"a.spd", sheet}});
    Bytes padded = message; // CRILAYLA entries store their first 0x100 bytes raw
    padded.resize(0x200, 0);
    const Bytes cpk = MakeCpk({{"ui/sheet.spd", sheet}, {"msg/text.bmd", padded}, {"ui/set.apk", apk}, {"ui/set.pac", pac}});
    WriteFile(folder / "game" / "data" / "Test.cpk", cpk);
    const size_t at = std::u16string(u"Press the \xD901\x0004").size() * 2;

    Bytes targets;
    Target(targets, "data/Test.cpk", "ui/sheet.spd", sheet, {{"", 3, 4, 4, 8, 8, 0}}, {});
    Target(targets, "data/Test.cpk", "msg/text.bmd", padded, {}, {{"", uint32_t(at), Utf16(u"L1 button"), Utf16(u"LB button")}});
    Target(targets, "data/Test.cpk", "ui/set.apk", apk, {{"x/sheet.spd", 3, 0, 0, 4, 4, 1}}, {});
    Target(targets, "data/Test.cpk", "ui/set.pac", pac, {{"a.spd", 3, 8, 8, 4, 4, 1}}, {});
    const Bytes good = PackBytes({{{8, 8}, Image(8, 8, 10, 120, 240, 255)}, {{4, 4}, Image(4, 4, 0, 0, 0, 0)}}, targets, 4);
    std::optional<Pack> pack = ParsePack(good, &error);
    CHECK(pack && pack->images.size() == 2 && pack->targets.size() == 4);
    if (!pack) return;

    const Bytes before = ReadFile(folder / "game" / "data" / "Test.cpk");
    std::optional<Installation> installation = BuildInstallation(*pack, folder / "game", 0, &error);
    CHECK(installation && installation->entries == 4 && installation->archives.size() == 1);
    CHECK(ReadFile(folder / "game" / "data" / "Test.cpk") == before); // the original stays byte for byte
    if (installation) {
        CHECK(installation->archives[0].guest == "/app0/data/Test.cpk");
        WriteFile(folder / "view" / "View.cpk", Overlaid(cpk, installation->archives[0].overlay));
        CpkArchive view;
        CHECK(view.Open(folder / "view" / "View.cpk", &error));
        const auto entry = [&](const char* path) { return view.Read(*view.Find(path), 1 << 20, &error).value_or(Bytes()); };
        const Bytes s = entry("ui/sheet.spd");
        CHECK(s.size() == sheet.size());
        if (s.size() == sheet.size()) {
            const auto px = Pixel(s.data() + 0x50 + 128, 16, 6, 6);
            CHECK(std::abs(px[2] - 240) < 10 && px[3] == 255);
        }
        const Bytes m = entry("msg/text.bmd");
        CHECK(m.size() == padded.size() && std::equal(m.begin() + std::ptrdiff_t(at), m.begin() + std::ptrdiff_t(at + 18),
                                                      Utf16(u"LB button").begin()));
        const Bytes a = entry("ui/set.apk");
        std::optional<std::vector<Member>> members = ApkMembers(a, &error);
        const Member* member = members ? FindMember(*members, "x/sheet.spd") : nullptr;
        CHECK(member);
        if (member) {
            std::optional<Bytes> inner = Zzz1Decompress(std::span<const uint8_t>(a).subspan(member->offset, member->size), 1 << 20, &error);
            CHECK(inner && Pixel(inner->data() + 0x50 + 128, 16, 1, 1)[3] == 0);
            CHECK(inner && Pixel(inner->data() + 0x50 + 128, 16, 9, 9)[3] == 255);
        }
        const Bytes p = entry("ui/set.pac");
        CHECK(p.size() == pac.size() && Pixel(p.data() + 256 + 0x50 + 128, 16, 9, 9)[3] == 0 &&
              Pixel(p.data() + 256 + 0x50 + 128, 16, 1, 1)[3] == 255);
    }

    // Any target that does not verify leaves nothing to install.
    const auto refused = [&](const Bytes& bytes) {
        std::optional<Pack> p = ParsePack(bytes, &error);
        return p && !BuildInstallation(*p, folder / "game", 0, &error);
    };
    Bytes wrong_crc;
    Target(wrong_crc, "data/Test.cpk", "ui/sheet.spd", sheet, {{"", 3, 4, 4, 8, 8, 0}}, {});
    Target(wrong_crc, "data/Test.cpk", "ui/set.pac", Bytes(pac.size(), 0), {{"a.spd", 3, 8, 8, 4, 4, 1}}, {});
    CHECK(refused(PackBytes({{{8, 8}, Image(8, 8, 1, 1, 1, 255)}, {{4, 4}, Image(4, 4, 0, 0, 0, 0)}}, wrong_crc, 2)));
    Bytes wrong_word;
    Target(wrong_word, "data/Test.cpk", "msg/text.bmd", padded, {}, {{"", uint32_t(at), Utf16(u"R1 button"), Utf16(u"RB button")}});
    CHECK(refused(PackBytes({}, wrong_word, 1)));
    Bytes outside;
    Target(outside, "data/Test.cpk", "ui/sheet.spd", sheet, {{"", 3, 12, 12, 8, 8, 0}}, {});
    CHECK(refused(PackBytes({{{8, 8}, Image(8, 8, 1, 1, 1, 255)}}, outside, 1)));
    Bytes no_texture;
    Target(no_texture, "data/Test.cpk", "ui/sheet.spd", sheet, {{"", 9, 0, 0, 8, 8, 0}}, {});
    CHECK(refused(PackBytes({{{8, 8}, Image(8, 8, 1, 1, 1, 255)}}, no_texture, 1)));
    Bytes no_member;
    Target(no_member, "data/Test.cpk", "ui/set.pac", pac, {{"z.spd", 3, 0, 0, 8, 8, 0}}, {});
    CHECK(refused(PackBytes({{{8, 8}, Image(8, 8, 1, 1, 1, 255)}}, no_member, 1)));
    Bytes no_entry;
    Target(no_entry, "data/Test.cpk", "ui/none.spd", sheet, {{"", 3, 0, 0, 8, 8, 0}}, {});
    CHECK(refused(PackBytes({{{8, 8}, Image(8, 8, 1, 1, 1, 255)}}, no_entry, 1)));
    Bytes no_archive;
    Target(no_archive, "data/Missing.cpk", "ui/sheet.spd", sheet, {{"", 3, 0, 0, 8, 8, 0}}, {});
    CHECK(refused(PackBytes({{{8, 8}, Image(8, 8, 1, 1, 1, 255)}}, no_archive, 1)));

    // Malformed sets are refused before anything is read.
    CHECK(!ParsePack(Bytes(), &error));
    CHECK(!ParsePack(Bytes(good.begin(), good.begin() + 8), &error));
    for (size_t cut = 9; cut < good.size(); cut += std::max<size_t>(1, good.size() / 37)) {
        CHECK(!ParsePack(Bytes(good.begin(), good.begin() + std::ptrdiff_t(cut)), &error));
    }
    Bytes trailing = good;
    trailing.push_back(0);
    CHECK(!ParsePack(trailing, &error));
    Bytes bad_image_index;
    Target(bad_image_index, "data/Test.cpk", "ui/sheet.spd", sheet, {{"", 3, 0, 0, 8, 8, 5}}, {});
    CHECK(!ParsePack(PackBytes({{{8, 8}, Image(8, 8, 1, 1, 1, 255)}}, bad_image_index, 1), &error));
    Bytes escape;
    Target(escape, "../outside.cpk", "ui/sheet.spd", sheet, {}, {});
    CHECK(!ParsePack(PackBytes({}, escape, 1), &error));
    Bytes huge = PackBytes({{{8, 8}, Image(8, 8, 1, 1, 1, 255)}}, Bytes(), 0);
    huge[12] = 0xFF; // width 0x..FF with height 8: pixels do not match the data
    huge[13] = 0x7F;
    CHECK(!ParsePack(huge, &error));
}

// The game process's C entry, linked with the runtime file system as in the game: PlayStation prompts and every
// fallback register no overlay.
void TestInstallEntry(const fs::path& folder) {
    const fs::path ini = folder / "install" / "cfb.ini";
    const fs::path empty_game = folder / "install" / "game";
    fs::create_directories(empty_game);
    const auto install = [&](const char* style, const char* build) {
        std::ofstream(ini) << "controller_prompts = " << style << "\n";
        return cfb_controller_prompts_install(ini.string().c_str(), empty_game.string().c_str(), build);
    };
    CHECK(install("playstation", "CUSA14836 1.00") == 0);
    CHECK(cfb_hud_prompt_artwork() == nullptr && cfb_controller_prompts_xbox() == 0);
    CHECK(runtime_file_overlay_count() == 0);
    CHECK(install("xbox", nullptr) == 0); // unsupported build
    CHECK(runtime_file_overlay_count() == 0);
    CHECK(install("xbox", "CUSA14836 1.00") == 0); // no archives to verify
    CHECK(cfb_hud_prompt_artwork() == nullptr && cfb_controller_prompts_xbox() == 0);
    CHECK(runtime_file_overlay_count() == 0);
    for (const char* style : {"xbox", "playstation"}) { // No Clothes without archives: retried without it, then given up
        std::ofstream(ini) << "controller_prompts = " << style << "\nno_clothes = 1\n";
        CHECK(cfb_controller_prompts_install(ini.string().c_str(), empty_game.string().c_str(), "CUSA14836 1.00") == 0);
        CHECK(cfb_hud_prompt_artwork() == nullptr && runtime_file_overlay_count() == 0);
    }
    static const uint8_t data[4] = {1, 2, 3, 4};
    const RuntimeFilePatch patch = {0, sizeof(data), data, nullptr};
    CHECK(runtime_file_overlay("/app0/data/Link.cpk", 4, &patch, 1) == 0 && runtime_file_overlay_count() == 1);
    CHECK(runtime_file_overlay("/app0/data/Link.cpk", 4, &patch, 1) != 0 && runtime_file_overlay_count() == 1);
    runtime_file_overlay_truncate(0);
    CHECK(runtime_file_overlay_count() == 0);
}

void TestHudArtwork(const Pack& pack, const fs::path& app0) {
    std::string error;
    const auto xbox = LoadHudPromptArtwork(app0, &pack, &error);
    const auto ps = LoadHudPromptArtwork(app0, nullptr, &error);
    CHECK(xbox && ps);
    if (!xbox || !ps) {
        std::fprintf(stderr, "online HUD artwork: %s\n", error.c_str());
        return;
    }
    CHECK(xbox->font == ps->font && xbox->font.size() == 31468);
    CHECK(xbox->button.width == 40 && xbox->button.height == 40);
    CHECK(ps->button.width == 40 && ps->button.height == 40);
    CHECK(xbox->button.rgba != ps->button.rgba);
    size_t yellow = 0;
    for (size_t i = 0; i < xbox->button.rgba.size(); i += 4) {
        const auto* pixel = xbox->button.rgba.data() + i;
        yellow += pixel[0] > 180 && pixel[1] > 125 && pixel[2] < 80 && pixel[3] > 200;
    }
    CHECK(yellow > 20);

    const prompts::Target* english = nullptr;
    std::optional<uint32_t> raw_image;
    for (const std::string folder : {"vs/", "vs/F/", "vs/G/", "vs/I/", "vs/S/"}) {
        const auto target = std::find_if(pack.targets.begin(), pack.targets.end(), [&](const prompts::Target& t) {
            return t.archive == "data/Base.cpk" && t.entry == folder + "roomsearch.spd";
        });
        CHECK(target != pack.targets.end());
        if (target == pack.targets.end()) continue;
        const auto region = std::find_if(target->regions.begin(), target->regions.end(), [](const RegionEdit& r) {
            return r.member.empty() && r.texture == 1 && r.x == 57 && r.y == 14 && r.w == 40 && r.h == 40;
        });
        CHECK(region != target->regions.end());
        if (region == target->regions.end()) continue;
        if (folder == "vs/") {
            english = &*target;
            raw_image = region->image;
        }
        CHECK(raw_image && pack.images[*raw_image].rgba == pack.images[region->image].rgba);
    }

    const Pack empty;
    CHECK(!LoadHudPromptArtwork(app0, &empty, &error));
    if (!english) return;
    CpkArchive cpk;
    CHECK(cpk.Open(app0 / english->archive, &error));
    const auto* entry = cpk.Find(english->entry);
    CHECK(entry);
    if (!entry) return;
    auto sheet = cpk.Read(*entry, english->size, &error);
    CHECK(sheet);
    if (!sheet) return;
    sheet = ApplyTarget(pack, *english, std::move(*sheet), &error);
    CHECK(sheet);
    if (!sheet) return;
    const auto texture = SpdTexture(*sheet, 1, &error);
    CHECK(texture);
    if (!texture) return;
    const auto dds = std::span(*sheet).subspan(texture->first, texture->second);
    const auto info = ReadDds(dds, &error);
    CHECK(info);
    if (!info) return;
    const Bytes cropped = DecodeBc3Region(dds.subspan(info->data_offset), info->width, info->height, 57, 14, 40, 40);
    CHECK(xbox->button.rgba == cropped);
    CHECK(xbox->button.rgba != pack.images[*raw_image].rgba);
}

// The embedded set on the player's prepared game, when there is one: every target verifies and the archives stay as they
// were. Reads several hundred MiB; nothing is written.
void TestRealGame() {
    const char* root = std::getenv("CFB_GAME_ROOT");
    std::string error;
    std::optional<Pack> pack = ParsePack(EmbeddedXboxPack(), &error);
    CHECK(pack && pack->targets.size() > 50 && pack->images.size() > 10);
    if (!pack) {
        std::fprintf(stderr, "embedded set: %s\n", error.c_str());
        return;
    }
    size_t tutorials = 0, words = 0, languages = 0;
    for (const prompts::Target& t : pack->targets) {
        tutorials += t.entry.rfind("tuto_image/", 0) == 0;
        words += t.bytes.size();
        for (const RegionEdit& r : t.regions) CHECK(r.image < pack->images.size() && r.w && r.h);
        for (const ByteEdit& w : t.bytes) CHECK(w.before.size() == w.after.size() && w.before.size() % 2 == 0);
    }
    for (const char* prefix : {"puzzle/script/", "puzzle/script_F/", "puzzle/script_G/", "puzzle/script_I/", "puzzle/script_S/"}) {
        languages += std::any_of(pack->targets.begin(), pack->targets.end(),
                                 [&](const prompts::Target& t) { return t.entry.rfind(prefix, 0) == 0 && !t.bytes.empty(); });
    }
    CHECK(tutorials == 4);
    CHECK(words >= 40);
    CHECK(languages == 5);
    const auto tutorial = std::find_if(pack->targets.begin(), pack->targets.end(),
                                       [](const prompts::Target& t) { return t.entry == "tuto_image/image055.dds"; });
    CHECK(tutorial != pack->targets.end() && tutorial->regions.size() == 1 && tutorial->regions[0].w == 1024 &&
          tutorial->regions[0].h == 1024);
    const auto regions_of = [&](const std::string& entry, const std::string& member) {
        size_t count = 0;
        for (const prompts::Target& t : pack->targets) {
            if (t.entry != entry) continue;
            for (const RegionEdit& r : t.regions) count += r.member == member;
        }
        return count;
    };
    const auto words_of = [&](const std::string& entry) {
        for (const prompts::Target& t : pack->targets) {
            if (t.entry == entry) return t.bytes.size();
        }
        return size_t(0);
    };
    for (const std::string language : {"", "F", "G", "I", "S"}) {
        const std::string prefix = language.empty() ? "" : language + "_";
        // Options: the four face buttons and both category labels (Ｌ1 is named with a full-width L).
        CHECK(regions_of("config/" + prefix + "config_03.spd", "") == 6);
        // The event and movie pause: English in event/, the others in event_F/G/I/S.
        CHECK(regions_of((language.empty() ? "event/" : "event_" + language + "/") + "event_skiphelp02sp2.spd", "") == 4);
        // The phone's face buttons, named in hiragana and after the Xbox 360 sheets.
        CHECK(regions_of("cellphone/" + prefix + "cellphone.APK", "cellphone/catherine_keitai01sp2.spd") == 8);
        // The bar's sheet: the Xbox-named sprites that show PlayStation shapes too.
        CHECK(regions_of(language.empty() ? "keyfree/kfsprite/cath_main01sp2.spd"
                                          : "keyfree/kfsprite/" + language + "/cath_main01sp2.spd", "") >= 17);
        // Q&A: the unhighlighted Cross button name.
        CHECK(words_of("makaimura/" + prefix + "makaimura.bmd") >= 1);
    }
    if (!root || !*root) {
        std::puts("CFB_GAME_ROOT not set: the embedded set was not applied to game files");
        return;
    }
    const fs::path app0(root);
    TestHudArtwork(*pack, app0);
    std::vector<std::pair<fs::path, uintmax_t>> sizes;
    for (const char* name : {"data/Base.cpk", "data/Puzzle.cpk", "data/keyfree.cpk"}) {
        sizes.emplace_back(app0 / name, fs::file_size(app0 / name));
    }
    size_t entries = 0;
    for (char language : {'\0', 'F', 'G', 'I', 'S'}) {
        std::optional<Installation> installation = BuildInstallation(*pack, app0, language, &error);
        CHECK(installation);
        if (!installation) {
            std::fprintf(stderr, "real game (%c): %s\n", language ? language : 'E', error.c_str());
            return;
        }
        std::printf("real game, %s text: %zu entries in %zu archives, %llu KiB of replaced entries\n",
                    language ? std::string(1, language).c_str() : "English", installation->entries,
                    installation->archives.size(), static_cast<unsigned long long>(installation->bytes / 1024));
        CHECK(installation->bytes < (160ull << 20));
        entries += installation->entries;
        for (const ArchiveResult& archive : installation->archives) {
            CHECK(archive.overlay.length > 0);
            for (const FilePatch& patch : archive.overlay.patches) {
                CHECK(patch.offset + patch.data.size() <= archive.overlay.length);
            }
        }
    }
    CHECK(entries >= pack->targets.size()); // every copy verified in its language, shared ones in each
    for (const auto& [path, size] : sizes) CHECK(fs::file_size(path) == size);
}

} // namespace

int main() {
    const char* temp = std::getenv("TEMP");
    const fs::path base = temp && *temp ? fs::path(temp) : fs::temp_directory_path();
    const fs::path folder = base / ("cfb-controller-prompts-tests-" + std::to_string(std::random_device()()));
    fs::create_directories(folder);
    TestSetting(folder);
    TestAutomatic();
    TestLanguages();
    TestBc3();
    TestContainers(folder);
    TestOverlayModules(folder);
    TestPack(folder);
    TestInstallEntry(folder);
    TestRealGame();
    // Only the folder this run created, and only when it is still inside the temporary folder.
    std::error_code ec;
    const fs::path canonical = fs::weakly_canonical(folder, ec);
    if (!ec && canonical.filename().string().rfind("cfb-controller-prompts-tests-", 0) == 0 &&
        canonical.parent_path() == fs::weakly_canonical(base, ec)) {
        fs::remove_all(canonical, ec);
    }
    if (failures) {
        std::fprintf(stderr, "%d controller prompt check(s) failed\n", failures);
        return 1;
    }
    std::puts("controller prompt tests passed");
    return 0;
}
