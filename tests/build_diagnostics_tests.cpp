// Focused tests of the unsupported-build diagnostics: the boot image builder's SELF/ELF reader and mapper run read-only,
// the production locators, the CPK metadata reader, the PKG and folder sources, the Catherine identity, the installer's
// refusal paths and the log block. Synthetic SELFs, CPKs and fake PKGs in an isolated temporary folder: no game files.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "boot_image.h"
#include "build_diagnostics.h"
#include "cfb_launcher.h"
#include "cpk_info.h"
#include "crypto.h"
#include "game_files.h"
#include "game_install.h"
#include "game_profile.h"
#include "frame_timing.h"
#include "engine_probe.h"
#include "exit_game.h"
#include "game_timing.h"
#include "render_resolution.h"
#include "skip_intro.h"
#include "pkg_extract.h"
#include "pkg_keys.h"
#include "runtime_log.h"
#include "support/test_isolation.h"
#include "utf8.h"

#ifdef _WIN32
#include "support/windows_junction.h"
#endif

#ifndef CFB_SOURCE_DIR
#define CFB_SOURCE_DIR "."
#endif

using namespace cfb;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ++g_failures;                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
        }                                                                                                      \
    } while (0)

// ---------------------------------------------------------------------------------------------- isolated folders

// main() points the temporary folder at one of this run before the first use.
const fs::path& TestRoot() {
    static const fs::path root = fs::temp_directory_path() / "t";
    return root;
}

// Removes and recreates a folder, only inside the isolated test root and never the repository.
fs::path TempDir(const std::string& name) {
    const fs::path dir = (TestRoot() / name).lexically_normal();
    const fs::path repository = fs::weakly_canonical(fs::path(CFB_SOURCE_DIR));
    const std::string relative = dir.lexically_relative(TestRoot()).generic_string();
    const std::string in_repository = dir.lexically_relative(repository).generic_string();
    if (name.empty() || relative.empty() || relative.starts_with("..") || relative == "." ||
        (!in_repository.empty() && !in_repository.starts_with(".."))) {
        std::printf("refusing to touch %s\n", Utf8(dir).c_str());
        std::exit(3);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

void WriteBytes(const fs::path& path, const Bytes& data) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}

Bytes ReadBytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}

Bytes Text(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

// Every file under a folder with its size and hash, for byte-for-byte comparisons.
std::map<std::string, std::string> Snapshot(const fs::path& root) {
    std::map<std::string, std::string> files;
    std::error_code ec;
    if (!fs::exists(root, ec)) {
        return files;
    }
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file()) {
            files[it->path().lexically_relative(root).generic_string()] =
                std::to_string(it->file_size()) + ":" + Sha256Hex(it->path());
        } else if (it->is_directory()) {
            files[it->path().lexically_relative(root).generic_string() + "/"] = "dir";
        }
    }
    return files;
}

std::string Hex(const uint8_t* data, size_t size) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < size; ++i) {
        out += digits[data[i] >> 4];
        out += digits[data[i] & 15];
    }
    return out;
}

std::string Sha(const Bytes& data) {
    uint8_t digest[32];
    crypto::Sha256(data.data(), data.size(), digest);
    return Hex(digest, 32);
}

template <typename T> void Put(Bytes& out, size_t at, T value) {
    if (out.size() < at + sizeof(T)) {
        out.resize(at + sizeof(T));
    }
    std::memcpy(out.data() + at, &value, sizeof(T));
}

void PutBe(Bytes& out, size_t at, uint64_t value, int bytes) {
    if (out.size() < at + size_t(bytes)) {
        out.resize(at + size_t(bytes));
    }
    for (int i = 0; i < bytes; ++i) {
        out[at + size_t(i)] = uint8_t(value >> (8 * (bytes - 1 - i)));
    }
}

// ---------------------------------------------------------------------------------------------- param.sfo

using SfoValues = std::vector<std::pair<std::string, std::string>>;

std::string MakeSfo(const SfoValues& values) {
    std::string keys, data;
    std::vector<std::array<uint32_t, 4>> entries;
    for (const auto& [key, value] : values) {
        entries.push_back({uint32_t(keys.size()) | (0x0204u << 16), uint32_t(value.size() + 1), uint32_t(value.size() + 1),
                           uint32_t(data.size())});
        keys += key;
        keys += '\0';
        data += value;
        data += '\0';
    }
    const uint32_t key_table = 20 + uint32_t(entries.size()) * 16;
    const uint32_t data_table = key_table + uint32_t(keys.size()) + 4;
    std::string out(data_table + data.size() + 4, '\0');
    const auto put32 = [&](size_t at, uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
    std::memcpy(out.data(), "\0PSF", 4);
    put32(4, 0x101);
    put32(8, key_table);
    put32(12, data_table);
    put32(16, uint32_t(entries.size()));
    for (size_t i = 0; i < entries.size(); ++i) {
        for (int k = 0; k < 4; ++k) {
            put32(20 + i * 16 + size_t(k) * 4, entries[i][size_t(k)]);
        }
    }
    std::memcpy(out.data() + key_table, keys.data(), keys.size());
    std::memcpy(out.data() + data_table, data.data(), data.size());
    return out;
}

SfoValues GameSfo(const char* title_id, const char* content_id, const char* app_ver, const char* category = "gd",
                  const char* title = "Catherine: Full Body") {
    return {{"TITLE", title},       {"TITLE_ID", title_id}, {"CONTENT_ID", content_id}, {"CATEGORY", category},
            {"APP_VER", app_ver},   {"VERSION", "01.00"},   {"SYSTEM_VER", "x"}};
}

constexpr char kUsaContent[] = "UP2611-CUSA14836_00-CATHERINEFBUS009";

// ---------------------------------------------------------------------------------------------- SELF/ELF modules

struct Symbol {
    std::string name; // NID#library#module, or empty
    uint8_t type = 2, binding = 1;
    uint16_t section = 1;
    uint64_t value = 0, size = 1;
};

struct Reloc {
    uint64_t target;
    uint32_t kind, symbol;
    int64_t addend = 0;
};

struct Library {
    uint64_t tag;
    uint16_t id;
    std::string name;
    uint16_t version = 1;
};

struct ModuleSpec {
    Bytes code = Bytes(0x200, 0xcc);
    uint64_t data_size = 0x40, data_memsz = 0x200;
    uint64_t entry = 0x10;
    bool procparam = false, eh_frame = true;
    std::vector<Symbol> symbols;
    std::vector<Reloc> relocs;
    std::vector<Library> libraries;
    std::vector<std::string> needed;
    uint32_t code_flags = 5;
    uint64_t code_vaddr = 0;
    size_t notes = 0;
};

constexpr uint64_t kDataVaddr = 0x4000;

struct SelfSegment {
    uint32_t type, flags;
    uint64_t vaddr;
    Bytes data;
    uint64_t memsz;
    bool carried = true;
};

Bytes MakeSelf(const std::vector<SelfSegment>& segments, uint64_t entry) {
    size_t carried = 0;
    for (const SelfSegment& s : segments) {
        carried += s.carried ? 1 : 0;
    }
    const uint64_t base = 32 + uint64_t(carried) * 32;
    const uint64_t headers = base + 64;
    uint64_t at = (headers + 56 * segments.size() + 15) & ~uint64_t(15);
    Bytes file(at, 0);
    const uint8_t magic[4] = {'O', 0x15, '=', 0x1d};
    std::memcpy(file.data(), magic, 4);
    file[4] = 0;
    file[5] = 1;
    file[6] = 1;
    file[7] = 0x12;
    Put<uint16_t>(file, 24, uint16_t(carried));
    const uint8_t ident[7] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    std::memcpy(file.data() + base, ident, sizeof(ident));
    Put<uint16_t>(file, base + 16, 0xfe10);
    Put<uint16_t>(file, base + 18, 62);
    Put<uint64_t>(file, base + 24, entry);
    Put<uint64_t>(file, base + 32, 64);
    Put<uint16_t>(file, base + 54, 56);
    Put<uint16_t>(file, base + 56, uint16_t(segments.size()));
    size_t entry_index = 0;
    for (size_t i = 0; i < segments.size(); ++i) {
        const SelfSegment& s = segments[i];
        const uint64_t ph = headers + i * 56;
        Put<uint32_t>(file, ph, s.type);
        Put<uint32_t>(file, ph + 4, s.flags);
        Put<uint64_t>(file, ph + 8, at);
        Put<uint64_t>(file, ph + 16, s.vaddr);
        Put<uint64_t>(file, ph + 24, s.vaddr);
        Put<uint64_t>(file, ph + 32, s.data.size());
        Put<uint64_t>(file, ph + 40, s.memsz);
        Put<uint64_t>(file, ph + 48, 0x4000);
        if (s.carried) {
            const uint64_t self_at = 32 + entry_index++ * 32;
            Put<uint64_t>(file, self_at, 0x800 | (uint64_t(i) << 20));
            Put<uint64_t>(file, self_at + 8, at);
            Put<uint64_t>(file, self_at + 16, s.data.size());
            Put<uint64_t>(file, self_at + 24, s.data.size());
        }
        file.resize(at + s.data.size());
        std::memcpy(file.data() + at, s.data.data(), s.data.size());
        at = (at + s.data.size() + 15) & ~uint64_t(15);
        file.resize(at, 0);
    }
    return file;
}

// A module the boot image builder accepts: code, data, dynamic table and dynlib data, optionally a procparam.
Bytes MakeModule(const ModuleSpec& spec) {
    std::string strings(1, '\0');
    const auto string = [&](const std::string& text) {
        const uint64_t at = strings.size();
        strings += text;
        strings += '\0';
        return at;
    };
    Bytes symbols(24, 0);
    for (const Symbol& s : spec.symbols) {
        const size_t at = symbols.size();
        Put<uint32_t>(symbols, at, uint32_t(string(s.name)));
        Put<uint8_t>(symbols, at + 4, uint8_t(s.binding << 4 | s.type));
        Put<uint16_t>(symbols, at + 6, s.section);
        Put<uint64_t>(symbols, at + 8, s.value);
        Put<uint64_t>(symbols, at + 16, s.size);
    }
    Bytes relocs;
    for (const Reloc& r : spec.relocs) {
        const size_t at = relocs.size();
        Put<uint64_t>(relocs, at, r.target);
        Put<uint64_t>(relocs, at + 8, uint64_t(r.symbol) << 32 | r.kind);
        Put<int64_t>(relocs, at + 16, r.addend);
    }
    std::vector<std::pair<uint64_t, uint64_t>> tags;
    for (const Library& library : spec.libraries) {
        tags.emplace_back(library.tag, uint64_t(library.id) << 48 | uint64_t(library.version) << 32 | string(library.name));
    }
    for (const std::string& name : spec.needed) {
        tags.emplace_back(1, string(name));
    }
    Bytes blob(strings.begin(), strings.end());
    const uint64_t symbols_at = blob.size();
    blob.insert(blob.end(), symbols.begin(), symbols.end());
    const uint64_t relocs_at = blob.size();
    blob.insert(blob.end(), relocs.begin(), relocs.end());
    tags.insert(tags.end(), {{0x61000035, 0},
                             {0x61000037, strings.size()},
                             {0x61000039, symbols_at},
                             {0x6100003f, symbols.size()},
                             {0x61000029, relocs_at},
                             {0x6100002d, relocs.size()},
                             {0x6100002f, blob.size()},
                             {0x61000031, 0}});
    Bytes dynamic;
    for (const auto& [tag, value] : tags) {
        Put<uint64_t>(dynamic, dynamic.size(), tag);
        Put<uint64_t>(dynamic, dynamic.size(), value);
    }
    Put<uint64_t>(dynamic, dynamic.size(), 0);
    Put<uint64_t>(dynamic, dynamic.size(), 0);

    std::vector<SelfSegment> segments;
    segments.push_back({1, spec.code_flags, spec.code_vaddr, spec.code, spec.code.size()});
    segments.push_back({1, 6, kDataVaddr, Bytes(spec.data_size, 0x11), spec.data_memsz});
    segments.push_back({2, 4, 0, dynamic, dynamic.size()});
    segments.push_back({0x61000000, 4, 0, blob, blob.size()});
    if (spec.procparam) {
        Bytes procparam(0x40, 0);
        Put<uint64_t>(procparam, 16, 0x05508001);
        segments.push_back({0x61000001, 4, kDataVaddr + 0x100, procparam, procparam.size(), true});
    }
    if (spec.eh_frame) {
        segments.push_back({0x6474e550, 4, 0x100, {}, 0, false});
    }
    for (size_t i = 0; i < spec.notes; ++i) {
        segments.push_back({4, 4, 0, {}, 0, false});
    }
    return MakeSelf(segments, spec.entry);
}

constexpr char kInitEnvNid[] = "bzQExy189ZI";

ModuleSpec LibcSpec() {
    ModuleSpec spec;
    spec.code[0x40] = 0xc3;
    spec.libraries = {{0x61000013, 0, "libc"}, {0x6100000d, 0, "libc"}};
    spec.symbols = {{std::string(kInitEnvNid) + "#A#A", 2, 1, 1, 0x40, 1},
                    {"q0R1d0NxEQ0#A#A", 2, 1, 1, 0x80, 4}};
    return spec;
}

ModuleSpec FiosSpec() {
    ModuleSpec spec;
    spec.code = Bytes(0x100, 0xcc);
    spec.libraries = {{0x61000013, 0, "libSceFios2"}, {0x6100000d, 0, "libSceFios2"}};
    spec.symbols = {{"f1os2Exprt0#A#A", 2, 1, 1, 0x20, 4}};
    return spec;
}

ModuleSpec EbootSpec() {
    ModuleSpec spec;
    spec.code = Bytes(0x1000, 0xcc);
    spec.procparam = true;
    spec.libraries = {{0x61000013, 0, "libc"}, {0x6100000d, 0, "libc"}, {0x61000013, 1, "libSceGnmDriver"},
                      {0x6100000d, 1, "libSceGnmDriver"}};
    spec.symbols = {{"q0R1d0NxEQ0#A#A", 2, 1, 0, 0, 0}, {"gnmSubmit00#B#B", 2, 1, 0, 0, 0}};
    spec.relocs = {{kDataVaddr + 0x10, 7, 1}, {kDataVaddr + 0x18, 7, 2}};
    spec.needed = {"libc.prx", "libSceGnmDriver.prx"};
    return spec;
}

constexpr uint8_t kFsLoad[] = {0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0};
constexpr uint8_t kGsLoad[] = {0x65, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0};

std::vector<std::optional<Bytes>> StandardModules() {
    return {MakeModule(LibcSpec()), MakeModule(FiosSpec())};
}

// ---------------------------------------------------------------------------------------------- CRI CPK

void CryptUtf(Bytes& packet) {
    uint32_t m = 0x5F;
    for (uint8_t& b : packet) {
        b ^= uint8_t(m);
        m = (m * 0x15) & 0xFF;
    }
}

using UtfValue = std::variant<uint64_t, std::string>;

Bytes BuildUtf(const std::string& name, const std::vector<std::pair<std::string, uint8_t>>& columns,
               const std::vector<std::vector<UtfValue>>& rows, bool obfuscate) {
    std::string strings("<NULL>\0", 7);
    const auto string = [&](const std::string& text) {
        const uint32_t at = uint32_t(strings.size());
        strings += text;
        strings += '\0';
        return at;
    };
    const uint32_t name_at = string(name);
    const auto size_of = [](uint8_t type) -> size_t { return type == 0x0A ? 4 : type == 6 ? 8 : type == 2 ? 2 : 4; };
    size_t row_size = 0;
    for (const auto& column : columns) {
        row_size += size_of(column.second);
    }
    Bytes packet(32, 0);
    std::memcpy(packet.data(), "@UTF", 4);
    for (const auto& [column, type] : columns) {
        packet.push_back(uint8_t(0x50 | type));
        PutBe(packet, packet.size(), string(column), 4);
    }
    const size_t rows_at = packet.size();
    for (const auto& row : rows) {
        for (size_t c = 0; c < columns.size(); ++c) {
            const uint8_t type = columns[c].second;
            const uint64_t value = type == 0x0A ? string(std::get<std::string>(row[c])) : std::get<uint64_t>(row[c]);
            PutBe(packet, packet.size(), value, int(size_of(type)));
        }
    }
    const size_t strings_at = packet.size();
    packet.insert(packet.end(), strings.begin(), strings.end());
    PutBe(packet, 4, packet.size() - 8, 4);
    PutBe(packet, 8, rows_at - 8, 4);
    PutBe(packet, 12, strings_at - 8, 4);
    PutBe(packet, 16, packet.size() - 8, 4);
    PutBe(packet, 20, name_at, 4);
    PutBe(packet, 24, columns.size(), 2);
    PutBe(packet, 26, row_size, 2);
    PutBe(packet, 28, rows.size(), 4);
    if (obfuscate) {
        CryptUtf(packet);
    }
    return packet;
}

void Section(Bytes& file, const char* magic, const Bytes& packet) {
    file.insert(file.end(), magic, magic + 4);
    file.insert(file.end(), {0xff, 0, 0, 0});
    Put<uint64_t>(file, file.size(), packet.size());
    file.insert(file.end(), packet.begin(), packet.end());
}

// A CPK with a header and a TOC naming `entries` (folder, file); each entry's data is one byte.
Bytes BuildCpk(const std::vector<std::pair<std::string, std::string>>& entries, bool obfuscate = true,
               uint64_t toc_offset = 0x800) {
    std::vector<std::vector<UtfValue>> rows;
    uint64_t offset = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        rows.push_back({entries[i].first, entries[i].second, uint64_t(1), uint64_t(1), offset++, uint64_t(i)});
    }
    const Bytes toc = BuildUtf("CpkTocInfo",
                               {{"DirName", 0x0A}, {"FileName", 0x0A}, {"FileSize", 4}, {"ExtractSize", 4},
                                {"FileOffset", 6}, {"ID", 4}},
                               rows, obfuscate);
    const uint64_t content = (toc_offset + 16 + toc.size() + 0x7ff) & ~uint64_t(0x7ff);
    const Bytes header = BuildUtf("CpkHeader",
                                  {{"Version", 2}, {"Revision", 2}, {"Files", 4}, {"Align", 2}, {"TocOffset", 6},
                                   {"ContentOffset", 6}, {"Tvers", 0x0A}},
                                  {{uint64_t(7), uint64_t(14), uint64_t(entries.size()), uint64_t(0x800), toc_offset,
                                    content, std::string("CPKMC2.49.32, DLL3.24.00")}},
                                  obfuscate);
    Bytes file;
    Section(file, "CPK ", header);
    file.resize(toc_offset, 0);
    Section(file, "TOC ", toc);
    file.resize(content + entries.size(), 'x');
    return file;
}

Bytes PuzzleCpk(size_t stages = 70) {
    std::vector<std::pair<std::string, std::string>> entries;
    for (size_t i = 0; i < stages; ++i) {
        entries.emplace_back("puzzle/stage" + std::to_string(i / 10), "stage" + std::to_string(i) + ".pbd");
    }
    entries.emplace_back("puzzle/common", "block.gmd");
    return BuildCpk(entries);
}

Bytes KeyfreeCpk() {
    std::vector<std::pair<std::string, std::string>> entries;
    for (int i = 0; i < 10; ++i) {
        entries.emplace_back("keyfree", "floor" + std::to_string(i) + ".bf");
    }
    return BuildCpk(entries);
}

Bytes GenericCpk(const std::string& folder = "event") {
    std::vector<std::pair<std::string, std::string>> entries;
    for (int i = 0; i < 12; ++i) {
        entries.emplace_back(folder, "scene" + std::to_string(i) + ".gfs");
    }
    return BuildCpk(entries);
}

// ---------------------------------------------------------------------------------------------- game trees

using Tree = std::map<std::string, Bytes>;

Tree GameTree(const SfoValues& sfo, const Bytes& eboot, bool archives = true) {
    Tree tree;
    const std::string sfo_text = MakeSfo(sfo);
    tree["sce_sys/param.sfo"] = Text(sfo_text);
    tree["eboot.bin"] = eboot;
    tree["sce_module/libc.prx"] = MakeModule(LibcSpec());
    tree["sce_module/libSceFios2.prx"] = MakeModule(FiosSpec());
    tree["sce_discmap.plt"] = Text("discmap");
    if (archives) {
        tree["data/Base.cpk"] = GenericCpk("event");
        tree["data/Model.cpk"] = GenericCpk("character");
        tree["data/Patch.cpk"] = GenericCpk("patch");
        tree["data/Puzzle.cpk"] = PuzzleCpk();
        tree["data/Shader.cpk"] = GenericCpk("shaders");
        tree["data/keyfree.cpk"] = KeyfreeCpk();
    }
    return tree;
}

Tree UpdateTree(const SfoValues& sfo, const Bytes& eboot) {
    Tree tree;
    tree["sce_sys/param.sfo"] = Text(MakeSfo(sfo));
    tree["eboot.bin"] = eboot;
    return tree;
}

void WriteTree(const fs::path& root, const Tree& tree) {
    for (const auto& [path, data] : tree) {
        WriteBytes(root / path, data);
    }
}

// ---------------------------------------------------------------------------------------------- fake PKG

using Big = std::array<uint64_t, 32>;

Big FromBe(const uint8_t* p) {
    Big b{};
    for (size_t i = 0; i < 256; ++i) {
        b[i / 8] |= uint64_t(p[255 - i]) << (8 * (i % 8));
    }
    return b;
}

void ToBe(const Big& b, uint8_t* out) {
    for (size_t i = 0; i < 256; ++i) {
        out[255 - i] = uint8_t(b[i / 8] >> (8 * (i % 8)));
    }
}

bool AtLeast(const Big& a, const Big& b) {
    for (int i = 31; i >= 0; --i) {
        if (a[size_t(i)] != b[size_t(i)]) {
            return a[size_t(i)] > b[size_t(i)];
        }
    }
    return true;
}

void Subtract(Big& a, const Big& b) {
    uint64_t borrow = 0;
    for (size_t i = 0; i < 32; ++i) {
        const uint64_t x = a[i], y = b[i];
        const uint64_t d = x - y - borrow;
        borrow = (x < y + borrow) || (y + borrow < y) ? 1 : 0;
        a[i] = d;
    }
}

uint64_t AddTo(Big& a, const Big& b) {
    uint64_t carry = 0;
    for (size_t i = 0; i < 32; ++i) {
        const unsigned __int128 sum = (unsigned __int128)a[i] + b[i] + carry;
        a[i] = uint64_t(sum);
        carry = uint64_t(sum >> 64);
    }
    return carry;
}

Big ModMul(const Big& a, const Big& b, const Big& n) {
    Big r{};
    for (int bit = 2047; bit >= 0; --bit) {
        const uint64_t top = r[31] >> 63;
        for (int i = 31; i > 0; --i) {
            r[size_t(i)] = r[size_t(i)] << 1 | r[size_t(i) - 1] >> 63;
        }
        r[0] <<= 1;
        if (top || AtLeast(r, n)) {
            Subtract(r, n);
        }
        if ((b[size_t(bit) / 64] >> (bit % 64)) & 1) {
            if (AddTo(r, a) || AtLeast(r, n)) {
                Subtract(r, n);
            }
        }
    }
    return r;
}

// RSAES-PKCS1-v1_5 with public exponent 65537.
std::array<uint8_t, 256> RsaEncrypt(const uint8_t* modulus, const uint8_t (&message)[32]) {
    uint8_t block[256] = {0, 2};
    for (size_t i = 2; i < 256 - 33; ++i) {
        block[i] = uint8_t(0x31 + i % 200);
    }
    block[256 - 33] = 0;
    std::memcpy(block + 256 - 32, message, 32);
    const Big n = FromBe(modulus), m = FromBe(block);
    Big r = m;
    for (int i = 0; i < 16; ++i) {
        r = ModMul(r, r, n);
    }
    r = ModMul(r, m, n);
    std::array<uint8_t, 256> out{};
    ToBe(r, out.data());
    return out;
}

void XtsEncrypt(Bytes& pfs, uint64_t first_sector, const uint8_t* tweak_key, const uint8_t* data_key) {
    crypto::AesKey tweak, data;
    tweak.Init(crypto::AesMode::kEcb, tweak_key);
    data.Init(crypto::AesMode::kEcb, data_key);
    Bytes mask(0x1000);
    for (uint64_t sector = first_sector; sector < pfs.size() / 0x1000; ++sector) {
        uint8_t t[16] = {};
        std::memcpy(t, &sector, 8);
        tweak.Encrypt(t, 16);
        uint64_t low, high;
        std::memcpy(&low, t, 8);
        std::memcpy(&high, t + 8, 8);
        for (size_t block = 0; block < 0x1000; block += 16) {
            std::memcpy(&mask[block], &low, 8);
            std::memcpy(&mask[block + 8], &high, 8);
            const uint64_t carry = high >> 63;
            high = high << 1 | low >> 63;
            low = low << 1 ^ (carry ? 0x87 : 0);
        }
        uint8_t* p = pfs.data() + sector * 0x1000;
        for (size_t i = 0; i < 0x1000; ++i) {
            p[i] ^= mask[i];
        }
        data.Encrypt(p, 0x1000);
        for (size_t i = 0; i < 0x1000; ++i) {
            p[i] ^= mask[i];
        }
    }
}

constexpr uint64_t kBlock = 0x10000;

// The inner PFS: header block, inode block, one block per directory, then the files' blocks.
Bytes BuildInnerPfs(const Tree& tree, uint64_t& blocks_out) {
    struct Node {
        bool dir;
        std::string name;
        std::vector<size_t> children;
        const Bytes* data = nullptr;
        uint32_t loc = 0, blocks = 0;
    };
    std::vector<Node> nodes{{true, "", {1}}, {true, "uroot", {}}};
    for (const auto& [path, data] : tree) {
        size_t parent = 1, start = 0;
        while (true) {
            const size_t slash = path.find('/', start);
            const std::string part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
            if (slash == std::string::npos) {
                nodes.push_back({false, part, {}, &data});
                nodes[parent].children.push_back(nodes.size() - 1);
                break;
            }
            size_t found = 0;
            for (const size_t child : nodes[parent].children) {
                found = nodes[child].dir && nodes[child].name == part ? child : found;
            }
            if (!found) {
                nodes.push_back({true, part, {}});
                found = nodes.size() - 1;
                nodes[parent].children.push_back(found);
            }
            parent = found;
            start = slash + 1;
        }
    }
    uint32_t next = 2;
    for (Node& node : nodes) {
        node.blocks = node.dir ? 1 : uint32_t((node.data->size() + kBlock - 1) / kBlock);
        node.loc = node.blocks ? next : 0;
        next += node.blocks;
    }
    Bytes image(size_t(next) * kBlock, 0);
    Put<int64_t>(image, 0, 1);
    Put<int64_t>(image, 8, 20130315);
    Put<uint16_t>(image, 28, 0);
    Put<int32_t>(image, 32, int32_t(kBlock));
    Put<int64_t>(image, 40, next);
    Put<int64_t>(image, 48, int64_t(nodes.size()));
    Put<int64_t>(image, 64, 1);
    Put<int64_t>(image, 72, 0);
    for (size_t i = 0; i < nodes.size(); ++i) {
        const Node& node = nodes[i];
        const size_t at = kBlock + i * 0xA8;
        Put<uint16_t>(image, at, node.dir ? 0x41ED : 0x81A4);
        Put<int64_t>(image, at + 8, node.dir ? int64_t(kBlock) : int64_t(node.data->size()));
        Put<uint32_t>(image, at + 96, node.blocks);
        Put<uint32_t>(image, at + 100, node.loc);
        if (node.dir) {
            size_t entry = size_t(node.loc) * kBlock;
            for (const size_t child : node.children) {
                const std::string& name = nodes[child].name;
                const int32_t size = int32_t((16 + name.size() + 1 + 7) & ~size_t(7));
                Put<int32_t>(image, entry, int32_t(child));
                Put<int32_t>(image, entry + 4, nodes[child].dir ? 3 : 2);
                Put<int32_t>(image, entry + 8, int32_t(name.size()));
                Put<int32_t>(image, entry + 12, size);
                std::memcpy(image.data() + entry + 16, name.data(), name.size());
                entry += size_t(size);
            }
        } else if (node.blocks) {
            std::memcpy(image.data() + size_t(node.loc) * kBlock, node.data->data(), node.data->size());
        }
    }
    blocks_out = next;
    return image;
}

// A fake PKG (image key index 3) the production reader unpacks: its param.sfo entry and a PFSC image of `tree`.
Bytes BuildPkg(const std::string& content_id, const Tree& tree, uint32_t key_index = 3) {
    uint64_t blocks = 0;
    const Bytes inner = BuildInnerPfs(tree, blocks);
    Bytes pfsc(kBlock, 0);
    Put<uint32_t>(pfsc, 0, 0x43534650);
    Put<int32_t>(pfsc, 12, int32_t(kBlock));
    Put<int64_t>(pfsc, 0x10, int64_t(kBlock));
    Put<int64_t>(pfsc, 0x18, 0x400);
    Put<uint64_t>(pfsc, 0x20, kBlock);
    Put<int64_t>(pfsc, 0x28, int64_t(blocks * kBlock));
    for (uint64_t i = 0; i <= blocks; ++i) {
        Put<uint64_t>(pfsc, 0x400 + i * 8, kBlock + i * kBlock);
    }
    pfsc.insert(pfsc.end(), inner.begin(), inner.end());

    Bytes pfs(0x20000, 0);
    const uint8_t seed[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    std::memcpy(pfs.data() + 0x370, seed, 16);
    pfs.insert(pfs.end(), pfsc.begin(), pfsc.end());

    uint8_t ekpfs[32], dk3[32];
    for (int i = 0; i < 32; ++i) {
        ekpfs[i] = uint8_t(0xA0 + i);
        dk3[i] = uint8_t(0x40 + i);
    }
    uint8_t input[20], digest[32];
    const uint32_t one = 1;
    std::memcpy(input, &one, 4);
    std::memcpy(input + 4, seed, 16);
    crypto::HmacSha256(ekpfs, 32, input, 20, digest);
    XtsEncrypt(pfs, 0x20000 / 0x1000, digest, digest + 16);

    const std::string sfo = tree.at("sce_sys/param.sfo").empty() ? std::string()
                                                                  : std::string(tree.at("sce_sys/param.sfo").begin(),
                                                                                tree.at("sce_sys/param.sfo").end());
    const uint64_t keys_at = 0x2000, image_key_at = 0x2800, sfo_at = 0x2900, pfs_at = 0x10000;
    Bytes pkg(pfs_at, 0);
    PutBe(pkg, 0, 0x7F434E54, 4);
    PutBe(pkg, 0x10, 3, 4);
    PutBe(pkg, 0x18, 0x1000, 4);
    PutBe(pkg, 0x30, pfs_at, 8);
    PutBe(pkg, 0x38, pfs.size(), 8);
    std::memcpy(pkg.data() + 0x40, content_id.data(), std::min<size_t>(content_id.size(), 0x24));
    PutBe(pkg, 0x410, pfs_at, 8);
    PutBe(pkg, 0x418, pfs.size(), 8);
    PutBe(pkg, 0x430, pfs_at + pfs.size(), 8);
    PutBe(pkg, 0x43C, pfs.size(), 4);
    const auto entry = [&](size_t index, uint32_t id, uint32_t flags2, uint64_t offset, uint64_t size) {
        const size_t at = 0x1000 + index * 32;
        PutBe(pkg, at, id, 4);
        PutBe(pkg, at + 12, flags2, 4);
        PutBe(pkg, at + 16, offset, 4);
        PutBe(pkg, at + 20, size, 4);
    };
    entry(0, 0x10, 0, keys_at, 0x800);
    entry(1, 0x20, key_index << 12, image_key_at, 0x100);
    entry(2, 0x1000, 0, sfo_at, sfo.size());
    const std::array<uint8_t, 256> key3 = RsaEncrypt(pkg_keys::kPkgDerivedKey3KeysetModulus, dk3);
    std::memcpy(pkg.data() + keys_at + 32 + 7 * 32 + 3 * 256, key3.data(), 256);
    std::array<uint8_t, 256> image_key = RsaEncrypt(pkg_keys::kFakeKeysetModulus, ekpfs);
    uint8_t ivkey_input[64], ivkey[32];
    std::memcpy(ivkey_input, pkg.data() + 0x1000 + 32, 32);
    std::memcpy(ivkey_input + 32, dk3, 32);
    crypto::Sha256(ivkey_input, 64, ivkey);
    crypto::AesKey cbc;
    cbc.Init(crypto::AesMode::kCbc, ivkey + 16);
    uint8_t iv[16];
    std::memcpy(iv, ivkey, 16);
    cbc.Encrypt(image_key.data(), 256, iv);
    std::memcpy(pkg.data() + image_key_at, image_key.data(), 256);
    std::memcpy(pkg.data() + sfo_at, sfo.data(), sfo.size());
    pkg.insert(pkg.end(), pfs.begin(), pfs.end());
    return pkg;
}

// ---------------------------------------------------------------------------------------------- builds and reports

constexpr PackageLayer kBaseLayers[] = {{"01.00", "01.00", false}};
constexpr const char* kDataFiles[] = {"data/Base.cpk",   "data/Model.cpk",  "data/Patch.cpk",
                                      "data/Puzzle.cpk", "data/Shader.cpk", "data/keyfree.cpk"};

// The supported build's identity with a synthetic executable's fingerprint, so a full installation can run.
std::vector<GameBuild> SyntheticBuilds(const std::string& sha) {
    static std::list<std::string> keep;
    keep.push_back(sha);
    return {{"CUSA14836", kUsaContent, "1.00", "CUSA14836-1.00", keep.back().c_str(), {}, kDataFiles,
             "CUSA14836 1.00 USA", "USA", kBaseLayers}};
}

std::string Joined(const std::vector<std::string>& lines) {
    std::string text;
    for (const std::string& line : lines) {
        text += line + "\n";
    }
    return text;
}

bool Has(const std::vector<std::string>& lines, const std::string& text) {
    return std::any_of(lines.begin(), lines.end(), [&](const std::string& line) { return line.find(text) != std::string::npos; });
}

bool Delimited(const std::vector<std::string>& lines) {
    return lines.size() > 2 && lines.front() == kDiagnosticsBegin && lines.back() == kDiagnosticsEnd &&
           std::count(lines.begin(), lines.end(), std::string(kDiagnosticsBegin)) == 1 &&
           std::count(lines.begin(), lines.end(), std::string(kDiagnosticsEnd)) == 1;
}

bool CleanLines(const std::vector<std::string>& lines) {
    return std::all_of(lines.begin(), lines.end(), [](const std::string& line) {
        return line.size() <= kMaxReportLineBytes &&
               std::none_of(line.begin(), line.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; });
    });
}

UnsupportedBuildReport DiagnoseFolder(const fs::path& root, std::span<const GameBuild> builds = SupportedBuilds()) {
    const std::unique_ptr<GameSource> source = OpenFolderSource(root);
    const Bytes sfo = ReadBytes(root / "sce_sys" / "param.sfo");
    return DiagnoseUnsupportedBuild(*source, std::string(sfo.begin(), sfo.end()), builds);
}

std::string Line(const std::vector<std::string>& lines, const std::string& prefix) {
    for (const std::string& line : lines) {
        if (line.starts_with(prefix)) {
            return line;
        }
    }
    return {};
}

// ---------------------------------------------------------------------------------------------- tests

void TestLogSafety() {
    CHECK(LogSafe("plain text") == "plain text");
    CHECK(LogSafe("a\nb") == "a\\x0ab");
    CHECK(LogSafe("\x1b[31m") == "\\x1b[31m");
    CHECK(LogSafe("back\\slash") == "back\\x5cslash");
    CHECK(LogSafe("\xE3\x82\xAD") == "\xE3\x82\xAD");
    CHECK(LogSafe("bad \xFF\xC3") == "bad \\xff\\xc3");
    CHECK(LogSafe(std::string(400, 'a'), 10) == "aaaaaaaaaa...");
    const std::string sfo = MakeSfo({{"TITLE", "Catherine\n========== UNSUPPORTED BUILD DIAGNOSTICS END =========="},
                                     {"TITLE_ID", "CUSA\r14836"}});
    const std::vector<SfoField> fields = SfoFields(sfo);
    CHECK(fields.size() == 2);
    for (const SfoField& field : fields) {
        CHECK(field.value.find('\n') == std::string::npos && field.value.find('\r') == std::string::npos);
    }
    CHECK(SfoFields("not a psf").empty());
    std::string truncated = sfo.substr(0, 30);
    CHECK(SfoFields(truncated).size() <= 1);
}

size_t ElfBase(const Bytes& self) {
    uint16_t count = 0;
    std::memcpy(&count, self.data() + 24, 2);
    return 32 + size_t(count) * 32;
}

void TestExecutableParsing() {
    const Bytes eboot = MakeModule(EbootSpec());
    const size_t base = ElfBase(eboot);
    BootImageInspection good = InspectBootImage(eboot, StandardModules());
    CHECK(good.eboot.parsed());
    CHECK(good.eboot.self && good.eboot.elf && good.eboot.machine == 62 && good.eboot.elf_class == 2);
    CHECK(good.eboot.entry == 0x10 && good.eboot.phnum == 6);
    CHECK(good.eboot.sdk_version && *good.eboot.sdk_version == 0x05508001);
    CHECK(good.eboot.needed.size() == 2 && good.eboot.relocations == 2);
    CHECK(good.eboot_mapped && good.eboot_image_size == kDataVaddr + 0x200);
    CHECK(good.layout_error.empty());

    const fs::path dir = TempDir("hash");
    WriteBytes(dir / "eboot.bin", eboot);
    CHECK(good.eboot.sha256 == Sha256Hex(dir / "eboot.bin") && good.eboot.sha256.size() == 64);

    // RVA to file offset: file-backed bytes map to their SELF segment, zero-filled bytes have no file offset.
    const ExecutableLayout& layout = good.eboot;
    const std::optional<uint64_t> code = FileOffsetOf(layout, 0x123);
    CHECK(code && eboot[*code] == 0xcc && *code == layout.self_segments[0].offset + 0x123);
    const std::optional<uint64_t> data = FileOffsetOf(layout, kDataVaddr + 0x20);
    CHECK(data && eboot[*data] == 0x11);
    CHECK(!FileOffsetOf(layout, kDataVaddr + 0x100));
    CHECK(!FileOffsetOf(layout, 0x9999999));

    const auto rejected = [&](Bytes file, const char* reason) {
        const BootImageInspection image = InspectBootImage(file, StandardModules());
        const bool ok = !image.eboot.parsed() && image.eboot.error.find(reason) != std::string::npos && !image.eboot_mapped;
        if (!ok) {
            std::printf("  expected '%s', got '%s'\n", reason, image.eboot.error.c_str());
        }
        return ok;
    };
    Bytes bad_self = eboot;
    bad_self[0] = 'X';
    CHECK(rejected(bad_self, "expected PS4 SELF"));
    Bytes bad_elf = eboot;
    bad_elf[base + 18] = 3; // e_machine
    CHECK(rejected(bad_elf, "x86-64 ELF"));
    CHECK(rejected(Bytes(eboot.begin(), eboot.begin() + 40), "out of bounds"));
    CHECK(rejected(Bytes(eboot.begin(), eboot.begin() + 300), "out of bounds"));
    Bytes no_headers = eboot;
    Put<uint16_t>(no_headers, base + 56, 0);
    CHECK(rejected(no_headers, "unsupported program headers"));
    Bytes many_headers = eboot;
    Put<uint16_t>(many_headers, base + 56, 300);
    CHECK(rejected(many_headers, "unsupported program headers"));
    Bytes overflow = eboot;
    const size_t ph0 = base + 64;
    Put<uint64_t>(overflow, ph0 + 8, ~uint64_t(0) - 0x10);
    CHECK(rejected(overflow, "overflows"));
    Bytes bad_offset = eboot;
    Put<uint64_t>(bad_offset, 32 + 8, uint64_t(1) << 40); // first SELF segment's file offset
    CHECK(rejected(bad_offset, "out of bounds"));
    Bytes encrypted = eboot;
    Put<uint64_t>(encrypted, 32, 0x800 | 2);
    CHECK(rejected(encrypted, "encrypted/compressed"));
    Bytes truncated_segment = eboot;
    truncated_segment.resize(truncated_segment.size() - 0x40);
    CHECK(rejected(truncated_segment, "out of bounds"));
    Bytes self_count = eboot;
    Put<uint16_t>(self_count, 24, 5000);
    CHECK(rejected(self_count, "too many SELF segments"));

    // An image far above the limit is refused before anything that size is allocated.
    ModuleSpec huge = EbootSpec();
    huge.data_memsz = 0x40000000;
    const BootImageInspection large = InspectBootImage(MakeModule(huge), StandardModules(), kMaxDiagnosticImage);
    CHECK(large.eboot.parsed() && !large.eboot_mapped && large.map_error.find("256 MiB limit") != std::string::npos);
    ModuleSpec outside = EbootSpec();
    outside.entry = 0x900000;
    const BootImageInspection entry = InspectBootImage(MakeModule(outside), StandardModules());
    CHECK(!entry.eboot_mapped && entry.map_error.find("entry") != std::string::npos);
    CHECK(InspectBootImage({}, StandardModules()).eboot.error == "expected PS4 SELF");
}

void TestModules() {
    const Bytes eboot = MakeModule(EbootSpec());
    const BootImageInspection image = InspectBootImage(eboot, StandardModules());
    CHECK(image.linked.size() == 2 && image.linked[0].linked && image.linked[1].linked);
    const uint64_t libc_base = (image.eboot_image_size + 0xffff) & ~uint64_t(0xffff);
    CHECK(image.linked[0].file == "libc.prx" && image.linked[0].base == libc_base);
    CHECK(image.linked[1].base == ((libc_base + image.linked[0].size + 0xffff) & ~uint64_t(0xffff)));
    CHECK(image.linked[0].exports == 2 && image.linked[1].exports == 1);
    CHECK(image.image_size == image.linked[1].base + image.linked[1].size);
    CHECK(image.imports_bound && image.imports == 2 && image.bindings == 1 && image.unresolved == 1);
    CHECK(image.unresolved_by_library.size() == 1 && image.unresolved_by_library[0].first == "libSceGnmDriver");
    CHECK(image.segments.size() == 6);

    std::vector<std::optional<Bytes>> missing{MakeModule(LibcSpec()), std::nullopt};
    const BootImageInspection absent = InspectBootImage(eboot, missing);
    CHECK(absent.modules[1].second.error == "absent" && absent.linked[0].linked && !absent.linked[1].linked);
    CHECK(!absent.imports_bound && absent.layout_error.find("did not link") != std::string::npos);

    Bytes bad_libc = MakeModule(LibcSpec());
    bad_libc[1] = 0;
    const BootImageInspection invalid = InspectBootImage(eboot, {bad_libc, MakeModule(FiosSpec())});
    CHECK(!invalid.modules[0].second.parsed() && !invalid.linked[0].linked);
    CHECK(!invalid.linked[1].linked && invalid.linked[1].error.find("follows a module") != std::string::npos);
    CHECK(!invalid.init_env.evaluated);

    ModuleSpec unexpected = FiosSpec();
    unexpected.symbols[0].value = 0x900000;
    const BootImageInspection layout = InspectBootImage(eboot, {MakeModule(LibcSpec()), MakeModule(unexpected)});
    CHECK(layout.linked[0].linked && !layout.linked[1].linked &&
          layout.linked[1].error.find("export outside load segments") != std::string::npos);
}

void TestLocators() {
    const Bytes eboot = MakeModule(EbootSpec());
    const auto with_libc = [&](const ModuleSpec& libc) { return InspectBootImage(eboot, {MakeModule(libc), MakeModule(FiosSpec())}); };

    BootImageInspection image = with_libc(LibcSpec());
    CHECK(image.init_env.evaluated && image.init_env.found && image.init_env.in_code && image.init_env.is_ret);
    CHECK(image.init_env.matches == 1 && image.init_env.address == 0x40);

    ModuleSpec missing = LibcSpec();
    missing.symbols.erase(missing.symbols.begin());
    image = with_libc(missing);
    CHECK(image.init_env.evaluated && !image.init_env.found && image.init_env.matches == 0);

    ModuleSpec twice = LibcSpec();
    twice.symbols.push_back({std::string(kInitEnvNid) + "#A#A", 2, 1, 1, 0x60, 1});
    image = with_libc(twice);
    CHECK(image.init_env.matches == 2 && image.init_env.found);

    ModuleSpec partial = LibcSpec();
    partial.code[0x40] = 0x90;
    image = with_libc(partial);
    CHECK(image.init_env.found && image.init_env.in_code && !image.init_env.is_ret);

    ModuleSpec data_segment = LibcSpec();
    data_segment.symbols[0].value = kDataVaddr + 8;
    image = with_libc(data_segment);
    CHECK(image.init_env.found && !image.init_env.in_code && !image.init_env.is_ret);

    // libSceLibcInternal imports bind to libc's export only when exactly one libc library exports the NID.
    ModuleSpec internal = EbootSpec();
    internal.libraries.push_back({0x61000013, 2, "libSceLibcInternal"});
    internal.libraries.push_back({0x6100000d, 2, "libSceLibcInternal"});
    internal.symbols.push_back({"q0R1d0NxEQ0#C#C", 2, 1, 0, 0, 0});
    internal.relocs.push_back({kDataVaddr + 0x20, 7, 3});
    image = InspectBootImage(MakeModule(internal), StandardModules());
    CHECK(image.imports == 3 && image.bindings == 2);
    ModuleSpec two_libraries = LibcSpec();
    two_libraries.libraries.push_back({0x61000013, 1, "libc", 2});
    two_libraries.symbols.push_back({"q0R1d0NxEQ0#B#A", 2, 1, 1, 0x90, 4});
    image = InspectBootImage(MakeModule(internal), {MakeModule(two_libraries), MakeModule(FiosSpec())});
    CHECK(image.imports == 3 && image.bindings == 1 && image.unresolved == 2);

    // The fs:[0] scan only finds: had it rewritten the loads, the TCB scan would count them as gs:[0] loads.
    ModuleSpec loads = EbootSpec();
    std::memcpy(loads.code.data() + 0x100, kFsLoad, sizeof(kFsLoad));
    std::memcpy(loads.code.data() + 0x300, kFsLoad, sizeof(kFsLoad));
    std::memcpy(loads.code.data() + 0x500, kGsLoad, sizeof(kGsLoad));
    const Bytes loads_eboot = MakeModule(loads);
    const Bytes before = loads_eboot;
    image = InspectBootImage(loads_eboot, StandardModules());
    CHECK(loads_eboot == before);
    CHECK(image.fs_loads.size() == 3 && image.fs_loads[0].module == "eboot.bin");
    CHECK((image.fs_loads[0].sites == std::vector<uint64_t>{0x100, 0x300}));
    CHECK(image.fs_loads[1].sites.empty() && image.fs_loads[2].sites.empty());
    CHECK(image.tcb_evaluated && (image.tcb_loads == std::vector<uint64_t>{0x500}));
    ModuleSpec readonly = EbootSpec();
    readonly.code_flags = 4;
    std::memcpy(readonly.code.data() + 0x100, kFsLoad, sizeof(kFsLoad));
    readonly.entry = kDataVaddr;
    image = InspectBootImage(MakeModule(readonly), StandardModules());
    CHECK(image.eboot_mapped && image.fs_loads[0].sites.empty());
}

void TestCpkReader() {
    const Bytes puzzle = PuzzleCpk();
    std::vector<std::pair<uint64_t, uint64_t>> reads;
    const auto reader = [&](const Bytes& file) {
        return [&reads, &file](uint64_t offset, uint64_t length, Bytes& out) {
            reads.emplace_back(offset, length);
            if (offset > file.size() || length > file.size() - offset) {
                return false;
            }
            out.assign(file.begin() + std::ptrdiff_t(offset), file.begin() + std::ptrdiff_t(offset + length));
            return true;
        };
    };
    CpkInfo info = ReadCpkInfo(puzzle.size(), reader(puzzle));
    CHECK(info.ok() && info.header_encrypted && info.toc_encrypted);
    CHECK(info.version == 7u && info.revision == 14u && info.files == 71u && info.toc_offset == 0x800u);
    CHECK(info.tool_version == "CPKMC2.49.32, DLL3.24.00");
    CHECK(info.entries.size() == 71 && info.entries[0].dir == "puzzle/stage0" && info.entries[0].name == "stage0.pbd");
    const uint64_t content = *info.content_offset;
    CHECK(std::all_of(reads.begin(), reads.end(), [&](const auto& r) { return r.first + r.second <= content; }));

    const Bytes plain = BuildCpk({{"event", "a.gfs"}, {"", "b.bin"}}, false);
    info = ReadCpkInfo(plain.size(), reader(plain));
    CHECK(info.ok() && !info.header_encrypted && info.entries.size() == 2 && info.entries[1].dir.empty());

    Bytes truncated(puzzle.begin(), puzzle.begin() + 0x820);
    CHECK(ReadCpkInfo(truncated.size(), reader(truncated)).error.find("truncated") != std::string::npos);
    CHECK(!ReadCpkInfo(10, reader(puzzle)).ok());
    CHECK(ReadCpkInfo(4, reader(puzzle)).error.find("no CPK") != std::string::npos);

    Bytes far_toc = BuildCpk({{"a", "b"}}, true, 0x800);
    Bytes header_only(far_toc.begin(), far_toc.begin() + 0x800);
    CHECK(ReadCpkInfo(header_only.size(), reader(header_only)).error.find("no TOC") != std::string::npos);

    Bytes huge_section = puzzle;
    Put<uint64_t>(huge_section, 8, uint64_t(1) << 40);
    CHECK(ReadCpkInfo(huge_section.size(), reader(huge_section)).error.find("exceeds the limit") != std::string::npos);

    Bytes rows = BuildCpk({{"a", "b"}}, false);
    PutBe(rows, 0x800 + 16 + 28, 70000, 4); // TOC row count
    CHECK(ReadCpkInfo(rows.size(), reader(rows)).error.find("out of range") != std::string::npos);
    Bytes row_size = BuildCpk({{"a", "b"}}, false);
    PutBe(row_size, 0x800 + 16 + 26, 0xffff, 2);
    CHECK(ReadCpkInfo(row_size.size(), reader(row_size)).error.find("out of range") != std::string::npos);
    Bytes string_offset = BuildCpk({{"a", "b"}}, false);
    PutBe(string_offset, 0x800 + 16 + 12, 0x7fffffff, 4);
    CHECK(!ReadCpkInfo(string_offset.size(), reader(string_offset)).ok());
    CHECK(!ReadCpkInfo(4096, [](uint64_t, uint64_t, Bytes&) { return false; }).ok());
}

Bytes PatternBytes(const CfbLocator& locator) {
    Bytes bytes;
    for (size_t i = 0; i < locator.count; ++i) {
        bytes.push_back(locator.pattern[i] == CFB_ANY ? 0 : uint8_t(locator.pattern[i]));
    }
    return bytes;
}

// The Render resolution, Skip Intro and Frame timing patterns are counted in the mapped executable: all found once is
// accepted; one missing or found twice rejects that feature and names the pattern.
void TestPatchLocators() {
    const fs::path root = TempDir("locators");
    std::vector<Bytes> patterns;
    size_t count = 0;
    const CfbLocator* locators = cfb_resolution_locators(&count);
    for (size_t i = 0; i < count; ++i) {
        patterns.push_back(PatternBytes(locators[i]));
    }
    const size_t skip_first = count;
    locators = cfb_skip_intro_locators(&count);
    for (size_t i = 0; i < count; ++i) {
        patterns.push_back(PatternBytes(locators[i]));
    }
    const size_t timing_first = patterns.size();
    locators = cfb_frame_timing_locators(&count);
    for (size_t i = 0; i < count; ++i) {
        patterns.push_back(PatternBytes(locators[i]));
    }
    const size_t timing_patterns_first = patterns.size();
    locators = cfb_timing_locators(&count);
    for (size_t i = 0; i < count; ++i) {
        patterns.push_back(PatternBytes(locators[i]));
    }
    const size_t probe_first = patterns.size();
    locators = cfb_engine_locators(&count);
    for (size_t i = 0; i < count; ++i) {
        patterns.push_back(PatternBytes(locators[i]));
    }
    const size_t exit_first = patterns.size();
    locators = cfb_exit_game_locators(&count);
    for (size_t i = 0; i < count; ++i) {
        patterns.push_back(PatternBytes(locators[i]));
    }
    const auto eboot = [&](size_t missing, size_t twice) {
        ModuleSpec spec = EbootSpec();
        spec.code = Bytes(0x3000, 0xcc);
        size_t at = 0x100;
        for (size_t i = 0; i < patterns.size(); ++i) {
            for (int copy = 0; copy < (i == missing ? 0 : i == twice ? 2 : 1); ++copy) {
                std::copy(patterns[i].begin(), patterns[i].end(), spec.code.begin() + std::ptrdiff_t(at));
                at += patterns[i].size() + 0x10;
            }
        }
        return MakeModule(spec);
    };
    const size_t none = patterns.size();
    WriteTree(root / "found", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), eboot(none, none)));
    UnsupportedBuildReport report = DiagnoseFolder(root / "found");
    const std::vector<std::string> lines_found = report.lines;
    CHECK(Delimited(report.lines) && CleanLines(report.lines));
    CHECK(Has(report.lines, "  Render resolution patterns (src/render_resolution.c; works today in: ") &&
          Has(report.lines, "): ACCEPTED, 7 of 7 found once") && Has(report.lines, "): ACCEPTED, 4 of 4 found once"));
    CHECK(Has(report.lines, "    [pass] target-bind screen size: once, at 0x") &&
          Has(report.lines, "    [pass] attract movie call: once, at 0x"));
    CHECK(Has(report.lines, "    Render resolution: fully mapped") && Has(report.lines, "    Skip Intro: fully mapped"));
    CHECK(Has(report.lines, "  Frame timing patterns (src/frame_timing.c; works today in: ") &&
          Has(report.lines, "): ACCEPTED, 5 of 5 found once") &&
          Has(report.lines, "    [pass] flip rate setter: once, at 0x") &&
          Has(report.lines, "    [pass] game process step: once, at 0x") && Has(report.lines, "    Frame timing: fully mapped"));

    // The timing is only checked, never patched: a build without it keeps its presentation and is named as such.
    WriteTree(root / "timing", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), eboot(timing_first + 3, timing_first)));
    report = DiagnoseFolder(root / "timing");
    CHECK(Has(report.lines, "): REJECTED, 3 of 5 found once") && Has(report.lines, "    [FAIL] flip rate setter: not found") &&
          Has(report.lines, "    [FAIL] start-up frame rate request: more than once"));
    CHECK(Has(report.lines, "    reason: the game's original 30 FPS timing is unverified for this build; the presentation "
                            "still follows its own flip rate; 1 missing, 1 ambiguous"));
    CHECK(Has(report.lines, "    Frame timing: partially mapped") && Has(report.lines, "): ACCEPTED, 7 of 7 found once"));

    // The engine probe the hang reports read: all ten found once accepted; a missing one leaves the reports with thread
    // stacks only, and nothing about the game changes.
    CHECK(Has(lines_found, "  Engine probe patterns (src/engine_probe.c; works today in: ") &&
          Has(lines_found, "): ACCEPTED, 10 of 10 found once") &&
          Has(lines_found, "    [pass] engine probe: fiber list: once, at 0x") &&
          Has(lines_found, "    [pass] engine probe: render buffer toggle: once, at 0x") &&
          Has(lines_found, "    Engine probe: fully mapped"));
    // Timing corrections of the frame rates above 30 FPS: all eighteen found once accepted; a missing one keeps the original 30 FPS.
    CHECK(Has(lines_found, "  Authored timing patterns (src/game_timing.c; works today in: ") &&
          Has(lines_found, "): ACCEPTED, 18 of 18 found once") &&
          Has(lines_found, "    [pass] timing: script SYNC: once, at 0x") &&
          Has(lines_found, "    [pass] timing: action completion: once, at 0x") &&
          Has(lines_found, "    [pass] timing: per-frame spin step: once, at 0x") &&
          Has(lines_found, "    [pass] timing: event sway phase: once, at 0x") &&
          Has(lines_found, "    [pass] timing: character action loop: once, at 0x") &&
          Has(lines_found, "    [pass] timing: app step: once, at 0x") && Has(lines_found, "    Authored timing: fully mapped"));
    WriteTree(root / "authored", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), eboot(timing_patterns_first, none)));
    report = DiagnoseFolder(root / "authored");
    CHECK(Has(report.lines, "): REJECTED, 17 of 18 found once") &&
          Has(report.lines, "    [FAIL] timing: app step: not found") &&
          Has(report.lines, "    reason: frame rates above 30 FPS stay off and the game runs at 30 FPS; 1 missing, 0 ambiguous") &&
          Has(report.lines, "    Authored timing: partially mapped"));
    WriteTree(root / "probe", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), eboot(probe_first, none)));
    report = DiagnoseFolder(root / "probe");
    CHECK(Has(report.lines, "): REJECTED, 9 of 10 found once") &&
          Has(report.lines, "    [FAIL] engine probe: fiber list: not found") &&
          Has(report.lines, "    reason: hang reports show thread stacks only, without the engine's state; 1 missing, 0 "
                            "ambiguous") &&
          Has(report.lines, "    Engine probe: partially mapped"));

    // Exit Game, the main menu's sixth row: three patterns; one missing leaves the menu with its five rows.
    CHECK(Has(lines_found, "  Exit Game patterns (src/exit_game.c; works today in: ") &&
          Has(lines_found, "): ACCEPTED, 3 of 3 found once") &&
          Has(lines_found, "    [pass] menu row handler call: once, at 0x") &&
          Has(lines_found, "    [pass] menu table, row count and cursor: once, at 0x") && Has(lines_found, "    Exit Game: fully mapped"));
    WriteTree(root / "exit", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), eboot(exit_first + 1, none)));
    report = DiagnoseFolder(root / "exit");
    CHECK(Has(report.lines, "): REJECTED, 2 of 3 found once") &&
          Has(report.lines, "    [FAIL] menu table, row count and label colours: not found") &&
          Has(report.lines, "    reason: the main menu keeps its five rows; 1 missing, 0 ambiguous") &&
          Has(report.lines, "    Exit Game: partially mapped"));

    WriteTree(root / "damaged", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), eboot(4, skip_first)));
    report = DiagnoseFolder(root / "damaged");
    CHECK(Has(report.lines, "): REJECTED, 6 of 7 found once") && Has(report.lines, "): REJECTED, 3 of 4 found once"));
    CHECK(Has(report.lines, "    [FAIL] screen size getters: not found") &&
          Has(report.lines, "    [FAIL] ATLUS logo call: more than once"));
    CHECK(Has(report.lines, "1 missing, 0 ambiguous") && Has(report.lines, "0 missing, 1 ambiguous"));
    CHECK(Has(report.lines, "    Render resolution: partially mapped") && Has(report.lines, "    Skip Intro: ambiguous sites"));
}

const Bytes& UnknownEboot() {
    static const Bytes eboot = [] {
        ModuleSpec spec = EbootSpec();
        spec.code[0x777] = 0x42;
        return MakeModule(spec);
    }();
    return eboot;
}

void TestIdentity() {
    const fs::path root = TempDir("identity");

    // Known TITLE_ID and version with an executable that is not the supported one.
    WriteTree(root / "revision", GameTree(GameSfo("CUSA14836", kUsaContent, "01.00"), UnknownEboot()));
    UnsupportedBuildReport report = DiagnoseFolder(root / "revision");
    CHECK(report.identity == GameIdentity::kConfirmed && Delimited(report.lines) && CleanLines(report.lines));
    CHECK(Has(report.lines, "classification: unsupported executable revision of a known TITLE_ID and version"));
    CHECK(Has(report.lines, "expected SHA-256 for CUSA14836 1.00 USA: 715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d: differs"));
    CHECK(Has(report.lines, "executable SHA-256: " + Sha(UnknownEboot()) + " (complete)"));
    CHECK(Has(report.lines, "known build sharing this TITLE_ID: CUSA14836 1.00 USA"));
    CHECK(Has(report.lines, "region (from CONTENT_ID): USA"));

    WriteTree(root / "version", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), UnknownEboot()));
    report = DiagnoseFolder(root / "version");
    CHECK(report.identity == GameIdentity::kConfirmed);
    CHECK(Has(report.lines, "classification: unsupported version of a known TITLE_ID"));

    WriteTree(root / "region", GameTree(GameSfo("CUSA99999", "EP0177-CUSA99999_00-CATHERINEFBEU000", "01.00"), UnknownEboot()));
    report = DiagnoseFolder(root / "region");
    CHECK(report.identity == GameIdentity::kConfirmed);
    CHECK(Has(report.lines, "classification: potentially unsupported region or edition (Europe)"));
    CHECK(Has(report.lines, "known builds sharing this TITLE_ID: none"));
    CHECK(Has(report.lines, "data/Puzzle.cpk holds 71 puzzle/*.pbd") == false);
    CHECK(Has(report.lines, "data/Puzzle.cpk holds 70 puzzle/*.pbd puzzle stage files"));

    // The title alone is not identity: without the game's archives, content or layout nothing is reported.
    WriteTree(root / "unrelated", UpdateTree(GameSfo("CUSA00001", "UP0000-CUSA00001_00-OTHERGAME0000001", "01.00", "gd",
                                                     "Other Game"),
                                            UnknownEboot()));
    report = DiagnoseFolder(root / "unrelated");
    CHECK(report.identity == GameIdentity::kUnrelated && !report.Reported());

    Tree contradictory = UpdateTree(GameSfo("CUSA00002", "UP0000-CUSA00002_00-CATHERINECLONE01", "01.00"), UnknownEboot());
    contradictory["data/Other.cpk"] = GenericCpk("stage");
    WriteTree(root / "contradictory", contradictory);
    report = DiagnoseFolder(root / "contradictory");
    CHECK(report.identity == GameIdentity::kUnrelated && !report.Reported());
    CHECK(std::any_of(report.evidence.begin(), report.evidence.end(),
                      [](const std::string& e) { return e.find("not the game's") != std::string::npos; }));

    WriteTree(root / "missing", GameTree({{"TITLE", "Catherine: Full Body"}, {"TITLE_ID", "CUSA99998"}}, UnknownEboot()));
    report = DiagnoseFolder(root / "missing");
    CHECK(report.identity == GameIdentity::kIncomplete && report.Reported());
    CHECK(Has(report.lines, "missing evidence: CONTENT_ID is missing from param.sfo"));
    CHECK(Has(report.lines, "identity: incomplete: a candidate, not confirmed"));

    WriteTree(root / "conflict", GameTree(GameSfo("CUSA14836", "UP2611-CUSA99999_00-CATHERINEFBUS009", "01.00"), UnknownEboot()));
    report = DiagnoseFolder(root / "conflict");
    CHECK(report.identity == GameIdentity::kIncomplete);
    CHECK(Has(report.lines, "conflicting evidence: CONTENT_ID names CUSA99999 but TITLE_ID is CUSA14836"));

    WriteTree(root / "nosfo", [] {
        Tree tree = GameTree({}, UnknownEboot());
        tree.erase("sce_sys/param.sfo");
        return tree;
    }());
    report = DiagnoseFolder(root / "nosfo");
    CHECK(report.identity == GameIdentity::kIncomplete && Has(report.lines, "param.sfo is absent or unreadable"));

    Tree unsafe = GameTree(GameSfo("CUSA14836", kUsaContent, "01.00", "gd", "Catherine\n[run] injected\x1b[2J"), UnknownEboot());
    WriteTree(root / "unsafe", unsafe);
    report = DiagnoseFolder(root / "unsafe");
    CHECK(Delimited(report.lines) && CleanLines(report.lines));
    CHECK(Has(report.lines, "TITLE: Catherine\\x0a[run] injected\\x1b[2J"));
    CHECK(!std::any_of(report.lines.begin(), report.lines.end(), [](const std::string& l) { return l.starts_with("[run]"); }));

    // The supported identity with its own executable is not diagnosed by the installer.
    const std::vector<GameBuild> builds = SyntheticBuilds(Sha(UnknownEboot()));
    CHECK(CheckGameTree(root / "revision", builds).state == GameFileState::kValid);
    CHECK(CheckGameTree(root / "revision").state == GameFileState::kDifferentVersion);
    CHECK(Has(DiagnoseFolder(root / "revision", builds).lines, "classification: the supported build CUSA14836 1.00 USA"));
}

// The compatibility lines tell the executable's family and the metadata apart, for every kind of selection.
void TestCompatibilityDiagnostics() {
    const fs::path root = TempDir("compatibility");
    const std::string sha = Sha(UnknownEboot());
    const std::vector<GameBuild> builds = SyntheticBuilds(sha);
    constexpr char kEuContent[] = "EP0177-CUSA15036_00-CATHERINEFBEU009";

    WriteTree(root / "supported", GameTree(GameSfo("CUSA14836", kUsaContent, "01.00"), UnknownEboot()));
    std::vector<std::string> lines = DiagnoseFolder(root / "supported", builds).lines;
    CHECK(Has(lines, "compatibility: supported regional build CUSA14836 1.00 USA"));
    CHECK(Has(lines, "executable family: CUSA14836-1.00") && Has(lines, "code patches: the verified sites of CUSA14836-1.00"));
    CHECK(Has(lines, "built-in DLC content: not verified for this build"));

    WriteTree(root / "repackaged", GameTree(GameSfo("CUSA15036", kEuContent, "01.00"), UnknownEboot()));
    lines = DiagnoseFolder(root / "repackaged", builds).lines;
    CHECK(Has(lines, "compatibility: supported executable with alternate packaging (the executable of CUSA14836 1.00 USA)"));

    // The real European identity with an executable that is none of the verified ones.
    lines = DiagnoseFolder(root / "repackaged").lines;
    CHECK(Has(lines, "compatibility: unknown executable"));
    CHECK(Has(lines, "executable family: none: the executable matches no verified fingerprint"));
    CHECK(Has(lines, "code patches: not verified for this executable"));
    CHECK(Has(lines, "assets: not established") && Has(lines, "trophies: not established"));
    CHECK(Has(lines, "built-in DLC content: not verified for this build"));

    static constexpr PackageLayer kBackportLayers[] = {{"01.00", "01.00", false}, {"01.01", "01.00", true}};
    std::vector<GameBuild> with_backport = builds;
    with_backport.push_back({"CUSA14836", kUsaContent, "1.01", "CUSA14836-1.01", with_backport[0].eboot_sha256, {},
                             kDataFiles, "CUSA14836 1.01 USA (backport)", "USA", kBackportLayers, "CUSA14836-1.00",
                             "CFB-WEST-1.00", "NPWR17582_00", true});
    with_backport[0].eboot_sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
    WriteTree(root / "backport", UpdateTree(GameSfo("CUSA14836", kUsaContent, "01.01", "gp"), UnknownEboot()));
    lines = DiagnoseFolder(root / "backport", with_backport).lines;
    CHECK(Has(lines, "compatibility: compatible backport CUSA14836 1.01 USA (backport)"));
    CHECK(Has(lines, "assets: CFB-WEST-1.00") && Has(lines, "trophies: NPWR17582_00"));
    CHECK(Has(lines, "built-in DLC content: verified"));

    ModuleSpec other = EbootSpec();
    other.code[0x10] = 0x90;
    WriteTree(root / "update", UpdateTree(GameSfo("CUSA14836", kUsaContent, "01.02", "gp"), MakeModule(other)));
    CHECK(Has(DiagnoseFolder(root / "update", builds).lines, "compatibility: unsupported game update"));

    WriteTree(root / "conflict", GameTree(GameSfo("CUSA14836", "UP2611-CUSA99999_00-CATHERINEFBUS009", "01.00"), UnknownEboot()));
    CHECK(Has(DiagnoseFolder(root / "conflict", builds).lines, "compatibility: invalid package metadata"));
}

void TestPackagesAndFolders() {
    const fs::path root = TempDir("packages");
    const SfoValues update_sfo = GameSfo("CUSA14836", kUsaContent, "01.01", "gp");
    const Tree base = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), UnknownEboot());
    const Tree update = UpdateTree(update_sfo, UnknownEboot());
    WriteTree(root / "base", base);
    WriteTree(root / "update", update);
    WriteBytes(root / "base.pkg", BuildPkg(kUsaContent, base));
    WriteBytes(root / "update.pkg", BuildPkg(kUsaContent, update));

    Package package;
    CHECK(package.Open(root / "base.pkg").ok());
    const PackageResult loaded = package.LoadFiles();
    CHECK(loaded.ok());
    const std::unique_ptr<GameSource> pkg_source = OpenPackageSource(package, loaded);
    CHECK(pkg_source->Files().size() == base.size() && std::string(pkg_source->Kind()) == "PKG");
    Bytes eboot;
    CHECK(package.ReadFile("eboot.bin", 1u << 20, eboot).ok() && eboot == UnknownEboot());
    CHECK(package.ReadFile("eboot.bin", 16, eboot).code == PackageResult::kIncomplete);
    CHECK(package.ReadFile("missing.bin", 1u << 20, eboot).code == PackageResult::kIncomplete);
    CHECK(package.ReadFileRange("eboot.bin", 4, 8, eboot).ok() && eboot == Bytes(UnknownEboot().begin() + 4, UnknownEboot().begin() + 12));
    CHECK(!package.ReadFileRange("eboot.bin", UnknownEboot().size() - 2, 8, eboot).ok());
    CHECK(ExecutableSha256(*pkg_source) == Sha(UnknownEboot()));
    const UnsupportedBuildReport from_pkg = DiagnoseUnsupportedBuild(*pkg_source, package.sfo());
    const UnsupportedBuildReport from_folder = DiagnoseFolder(root / "base");
    CHECK(Delimited(from_pkg.lines) && Delimited(from_folder.lines));
    CHECK(Has(from_pkg.lines, "type: PKG") && Has(from_folder.lines, "type: extracted directory"));
    const auto without_source = [](std::vector<std::string> lines) {
        lines.erase(std::remove_if(lines.begin(), lines.end(),
                                   [](const std::string& l) {
                                       return l.find("type: ") != std::string::npos || l.find("read in place") != std::string::npos ||
                                              l.find("package: base, ") != std::string::npos || l.starts_with("  PKG ");
                                   }),
                    lines.end());
        return lines;
    };
    CHECK(without_source(from_pkg.lines) == without_source(from_folder.lines));
    if (without_source(from_pkg.lines) != without_source(from_folder.lines)) {
        const auto a = without_source(from_pkg.lines), b = without_source(from_folder.lines);
        for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
            if (a[i] != b[i]) {
                std::printf("  pkg:    %s\n  folder: %s\n", a[i].c_str(), b[i].c_str());
                break;
            }
        }
    }

    // An update carries only what changed: the base package's files are not required from it.
    for (const UnsupportedBuildReport& report : {DiagnoseFolder(root / "update"), [&] {
             Package p;
             p.Open(root / "update.pkg");
             const PackageResult contents = p.LoadFiles();
             return DiagnoseUnsupportedBuild(*OpenPackageSource(p, contents), p.sfo());
         }()}) {
        CHECK(report.identity == GameIdentity::kConfirmed && Delimited(report.lines));
        CHECK(Has(report.lines, "package: update (CATEGORY gp)"));
        CHECK(Has(report.lines, "data/Puzzle.cpk: absent: may belong to the base package"));
        CHECK(Has(report.lines, "sce_module/libc.prx: absent: may belong to the base package"));
        CHECK(Has(report.lines, "evidence: an update (CATEGORY gp) that carries eboot.bin"));
        CHECK(Has(report.lines, "libc _init_env contract") && Has(report.lines, "NOT EVALUATED"));
        CHECK(Has(report.lines, "reason: sce_module/libc.prx is not in this update; it belongs to the base package"));
        CHECK(Has(report.lines, "this update was analyzed alone"));
        CHECK(Has(report.lines, "eboot.bin: mapped"));
        CHECK(!Has(report.lines, "is missing from this base package"));
    }

    Tree incomplete = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), UnknownEboot());
    incomplete.erase("data/Base.cpk");
    WriteTree(root / "incomplete", incomplete);
    UnsupportedBuildReport report = DiagnoseFolder(root / "incomplete");
    CHECK(Has(report.lines, "data/Base.cpk: absent: required by a base package"));
    CHECK(Has(report.lines, "- data/Base.cpk is missing from this base package"));

    Tree broken = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), UnknownEboot());
    broken["data/Model.cpk"] = Text("not an archive at all");
    broken["sce_module/libSceFios2.prx"] = Text("garbage");
    WriteTree(root / "broken", broken);
    report = DiagnoseFolder(root / "broken");
    CHECK(Has(report.lines, "archive data/Model.cpk: 21 bytes, NOT a readable CPK"));
    CHECK(Has(report.lines, "sce_module/libSceFios2.prx parse: REJECTED: expected PS4 SELF"));
    CHECK(Has(report.lines, "[FAIL] sce_module/libSceFios2.prx linked: not linked: expected PS4 SELF"));
    CHECK(Has(report.lines, "Boot image mapping") && Has(report.lines, "REJECTED"));
}

struct Install {
    fs::path root, prepared, image, user;
    GameRoots roots() const { return {prepared, image}; }
};

Install InstalledGame(const std::string& name, const std::vector<GameBuild>& builds) {
    Install install;
    install.root = TempDir(name);
    install.prepared = install.root / "game" / "prepared";
    install.image = install.root / "game" / "image";
    install.user = install.root / "user";
    const fs::path source = install.root / "supported";
    WriteTree(source, GameTree(GameSfo("CUSA14836", kUsaContent, "01.00"), UnknownEboot()));
    const InstallResult result = InstallFromFolder(source, install.roots(), {}, builds);
    CHECK(result.status == InstallStatus::kInstalled);
    if (!result.ok()) {
        std::printf("  install failed: %s\n", result.detail.c_str());
    }
    WriteBytes(install.user / "cfb.ini", Text("vsync = 1\ndetailed_logging = 0\n"));
    WriteBytes(install.user / "savedata" / "CUSA14836" / "SAVE0000" / "sce_sys" / "param.sfo", Text("save"));
    WriteBytes(install.user / "savedata" / "CUSA14836" / "SAVE0000" / "data.bin", Bytes(4096, 0x5a));
    return install;
}

void TestInstaller() {
    const std::vector<GameBuild> builds = SyntheticBuilds(Sha(UnknownEboot()));
    const Install install = InstalledGame("installer", builds);
    CHECK(CheckGameFiles(BuildPaths(install.roots(), builds[0]), builds).state == GameFileState::kValid);
    const auto before = Snapshot(install.root / "game");
    const auto user_before = Snapshot(install.user);
    CHECK(!before.empty());

    const fs::path sources = install.root / "sources";
    ModuleSpec other = EbootSpec();
    other.code[0x10] = 0x90;
    const Bytes other_eboot = MakeModule(other);
    const Tree revision = GameTree(GameSfo("CUSA14836", kUsaContent, "01.00"), other_eboot);
    const Tree version = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), other_eboot);
    const Tree region = GameTree(GameSfo("CUSA99999", "EP0177-CUSA99999_00-CATHERINEFBEU000", "01.00"), other_eboot);
    const Tree update = UpdateTree(GameSfo("CUSA14836", kUsaContent, "01.01", "gp"), other_eboot);
    WriteTree(sources / "revision", revision);
    WriteTree(sources / "update", update);
    WriteBytes(sources / "revision.pkg", BuildPkg(kUsaContent, revision));
    WriteBytes(sources / "version.pkg", BuildPkg(kUsaContent, version));
    WriteBytes(sources / "region.pkg", BuildPkg("EP0177-CUSA99999_00-CATHERINEFBEU000", region));
    WriteBytes(sources / "update.pkg", BuildPkg(kUsaContent, update));
    const auto sources_before = Snapshot(sources);

    for (const char* name : {"revision", "update", "revision.pkg", "version.pkg", "region.pkg", "update.pkg"}) {
        std::vector<std::string> phases;
        InstallHooks hooks;
        hooks.phase = [&](const char* phase) { phases.emplace_back(phase); };
        hooks.replace_active = true;
        const InstallResult result = InstallGame(sources / name, install.roots(), hooks, builds);
        CHECK(result.status == InstallStatus::kUnsupportedBuild && !result.ok());
        CHECK(Delimited(result.diagnostics) && CleanLines(result.diagnostics));
        CHECK(std::find(phases.begin(), phases.end(), "Analyzing the game files...") != phases.end());
        CHECK(std::none_of(phases.begin(), phases.end(), [](const std::string& p) {
            return p.find("Unpacking") != std::string::npos || p.find("Copying") != std::string::npos;
        }));
        if (result.status != InstallStatus::kUnsupportedBuild) {
            std::printf("  %s: status %d, %s\n", name, int(result.status), result.detail.c_str());
        }
        const std::string text = Joined(result.diagnostics);
        CHECK(text.find(Utf8(install.root)) == std::string::npos && text.find(Utf8(TestRoot())) == std::string::npos);
        CHECK(text.find("cc cc cc") == std::string::npos && text.find("cccccccc") == std::string::npos);
    }
    CHECK(Snapshot(install.root / "game") == before);
    CHECK(Snapshot(install.user) == user_before);
    CHECK(Snapshot(sources) == sources_before);
    CHECK(!fs::exists(install.prepared / "CUSA14836-1.00.install-temp") &&
          !fs::exists(install.prepared / "CUSA14836-1.00.install-update"));

    // The supported identity with its own executable still installs, from a folder and from a package.
    const Tree supported = GameTree(GameSfo("CUSA14836", kUsaContent, "01.00"), UnknownEboot());
    WriteBytes(sources / "supported.pkg", BuildPkg(kUsaContent, supported));
    InstallHooks replace;
    replace.replace_active = true;
    InstallResult reinstalled = InstallGame(sources / "supported.pkg", install.roots(), replace, builds);
    CHECK(reinstalled.status == InstallStatus::kInstalled && reinstalled.diagnostics.empty());
    if (!reinstalled.ok()) {
        std::printf("  supported package: %d %s\n", int(reinstalled.status), reinstalled.detail.c_str());
    }
    CHECK(CheckGameFiles(BuildPaths(install.roots(), builds[0]), builds).state == GameFileState::kValid);
    CHECK(InstallGame(sources / "supported.pkg", install.roots(), {}, builds).status == InstallStatus::kUpToDate);

    // An unrelated game keeps its refusal and adds no diagnostics.
    WriteTree(sources / "other", UpdateTree(GameSfo("CUSA00001", "UP0000-CUSA00001_00-OTHERGAME0000001", "01.00", "gd", "Other"),
                                            other_eboot));
    const InstallResult unrelated = InstallGame(sources / "other", install.roots(), {}, builds);
    CHECK(unrelated.status == InstallStatus::kWrongGame && unrelated.diagnostics.empty());

    // Malformed sources fail without touching anything.
    Bytes cut = ReadBytes(sources / "version.pkg");
    cut.resize(cut.size() / 2);
    WriteBytes(sources / "cut.pkg", cut);
    const auto game_before = Snapshot(install.root / "game");
    const InstallResult truncated = InstallGame(sources / "cut.pkg", install.roots(), {}, builds);
    CHECK(!truncated.ok() && truncated.diagnostics.empty() && truncated.status == InstallStatus::kIncomplete);
    Bytes garbage(8192, 0x7f);
    WriteBytes(sources / "garbage.pkg", garbage);
    CHECK(InstallGame(sources / "garbage.pkg", install.roots(), {}, builds).status == InstallStatus::kNotPackage);
    Tree malformed = version;
    malformed["eboot.bin"] = Bytes(100, 0xee);
    WriteTree(sources / "malformed", malformed);
    const InstallResult bad = InstallGame(sources / "malformed", install.roots(), {}, builds);
    CHECK(bad.status == InstallStatus::kUnsupportedBuild && Has(bad.diagnostics, "eboot.bin parse: REJECTED: expected PS4 SELF"));
    WriteBytes(sources / "console.pkg", BuildPkg(kUsaContent, version, 1));
    const InstallResult console = InstallGame(sources / "console.pkg", install.roots(), {}, builds);
    CHECK(console.status == InstallStatus::kWrongVersion && Delimited(console.diagnostics));
    CHECK(Snapshot(install.root / "game") == game_before);
    CHECK(Snapshot(install.user) == user_before);

    // A known build whose folder misses a data file is incomplete when its executable is the supported one.
    Tree incomplete = supported;
    incomplete.erase("data/Base.cpk");
    WriteTree(sources / "incomplete", incomplete);
    CHECK(InstallGame(sources / "incomplete", install.roots(), {}, builds).status == InstallStatus::kIncomplete);
    Tree incomplete_other = revision;
    incomplete_other.erase("data/Base.cpk");
    WriteTree(sources / "incomplete-other", incomplete_other);
    CHECK(InstallGame(sources / "incomplete-other", install.roots(), {}, builds).status == InstallStatus::kUnsupportedBuild);
    CHECK(Snapshot(install.root / "game") == game_before);
}

// A junction where the installer keeps its working folders is removed itself, never emptied through.
void TestLinkedInstallFolders() {
#ifdef _WIN32
    const std::vector<GameBuild> builds = SyntheticBuilds(Sha(UnknownEboot()));
    const Install install = InstalledGame("linked-folders", builds);
    std::error_code ec;
    CHECK(fs::remove(install.prepared / "CUSA14836-1.00" / "data" / "Base.cpk", ec));
    const fs::path stage_target = install.root / "outside" / "stage";
    const fs::path backup_target = install.root / "outside" / "backup";
    WriteBytes(stage_target / "keep.txt", Text("keep"));
    WriteBytes(backup_target / "keep.txt", Text("keep"));
    CHECK(MakeJunction(install.prepared / "CUSA14836-1.00.install-temp", stage_target));
    CHECK(MakeJunction(install.prepared / "CUSA14836-1.00.install-backup", backup_target));
    const InstallResult result = InstallFromFolder(install.root / "supported", install.roots(), {}, builds);
    CHECK(result.status == InstallStatus::kInstalled);
    if (!result.ok()) {
        std::printf("  install failed: %d %s\n", int(result.status), result.detail.c_str());
    }
    CHECK(fs::exists(stage_target / "keep.txt", ec));
    CHECK(fs::exists(backup_target / "keep.txt", ec));

    // A link inside the replaced installation: the folder holding it is deleted after the swap.
    const fs::path nested_target = install.root / "outside" / "nested";
    WriteBytes(nested_target / "keep.txt", Text("keep"));
    CHECK(fs::remove(install.prepared / "CUSA14836-1.00" / "data" / "Base.cpk", ec));
    CHECK(MakeJunction(install.prepared / "CUSA14836-1.00" / "linked", nested_target));
    const InstallResult again = InstallFromFolder(install.root / "supported", install.roots(), {}, builds);
    CHECK(again.status == InstallStatus::kInstalled);
    CHECK(fs::exists(nested_target / "keep.txt", ec));
#endif
}

// An add-on package is not a game: refused like any other, nothing is written, the installed game and saves unchanged.
void TestAddonPackageRefused() {
    const std::vector<GameBuild> builds = SyntheticBuilds(Sha(UnknownEboot()));
    const Install install = InstalledGame("addon-refused", builds);
    const auto game_before = Snapshot(install.root / "game");
    const auto user_before = Snapshot(install.user);
    Tree tree;
    tree["sce_sys/param.sfo"] = Text(MakeSfo({{"TITLE", "Playable Character Set"}, {"TITLE_ID", "CUSA14836"},
                                              {"CONTENT_ID", "UP2611-CUSA14836_00-DLCPLAYER0000000"},
                                              {"CATEGORY", "ac"}, {"VERSION", "01.00"}}));
    tree["DLCPLAYER0000000.txt"] = Bytes{0xEF, 0xBB, 0xBF};
    WriteBytes(install.root / "dlc" / "player.pkg", BuildPkg("UP2611-CUSA14836_00-DLCPLAYER0000000", tree));
    const InstallResult result = InstallGame(install.root / "dlc" / "player.pkg", install.roots(), {}, builds);
    CHECK(!result.ok() && result.status == InstallStatus::kWrongGame && result.diagnostics.empty());
    CHECK(Snapshot(install.root / "game") == game_before);
    CHECK(Snapshot(install.user) == user_before);
    CHECK(!fs::exists(install.root / "game" / "addcont"));
}

void TestCancellationAndConcurrency() {
    const std::vector<GameBuild> builds = SyntheticBuilds(Sha(UnknownEboot()));
    const fs::path root = TempDir("cancel");
    const GameRoots roots{root / "prepared", root / "image"};
    ModuleSpec other = EbootSpec();
    other.code[0x20] = 0x90;
    const Tree version = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), MakeModule(other));
    WriteTree(root / "folder", version);
    WriteBytes(root / "version.pkg", BuildPkg(kUsaContent, version));

    for (const char* name : {"folder", "version.pkg"}) {
        bool analyzing = false;
        int calls = 0;
        InstallHooks hooks;
        hooks.phase = [&](const char* phase) { analyzing = std::string(phase).starts_with("Analyzing"); };
        hooks.progress = [&](uint64_t, uint64_t) { return !(analyzing && ++calls > 1); };
        const InstallResult result = InstallGame(root / name, roots, hooks, builds);
        CHECK(result.status == InstallStatus::kCancelled && Delimited(result.diagnostics) && CleanLines(result.diagnostics));
        CHECK(Has(result.diagnostics, "ANALYSIS CANCELLED during identity and archive metadata"));
        CHECK(Has(result.diagnostics, "[SUMMARY]") && Has(result.diagnostics, "TITLE_ID: CUSA14836"));
        CHECK(!fs::exists(roots.prepared) && !fs::exists(roots.image));
    }

    {
        bool analyzing = false;
        int calls = 0;
        InstallHooks hooks;
        hooks.phase = [&](const char* phase) { analyzing = std::string(phase).starts_with("Analyzing"); };
        hooks.progress = [&](uint64_t, uint64_t) { return !(analyzing && ++calls > 26); };
        const InstallResult late = InstallGame(root / "folder", roots, hooks, builds);
        CHECK(late.status == InstallStatus::kCancelled && Delimited(late.diagnostics));
        CHECK(Has(late.diagnostics, "ANALYSIS CANCELLED during executable and modules"));
        CHECK(Has(late.diagnostics, "[PACKAGE CONTENT]") == false && Has(late.diagnostics, "  remaining requirements for support:"));
    }

    // A second analysis of the same source while one runs is refused; the first one finishes.
    std::mutex mutex;
    std::condition_variable changed;
    bool inside = false, release = false;
    InstallHooks blocking;
    bool analyzing = false;
    blocking.phase = [&](const char* phase) { analyzing = std::string(phase).starts_with("Analyzing"); };
    blocking.progress = [&](uint64_t, uint64_t) {
        if (analyzing) {
            std::unique_lock<std::mutex> lock(mutex);
            inside = true;
            changed.notify_all();
            changed.wait_for(lock, std::chrono::seconds(20), [&] { return release; });
        }
        return true;
    };
    InstallResult first;
    std::thread worker([&] { first = InstallGame(root / "version.pkg", roots, blocking, builds); });
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait_for(lock, std::chrono::seconds(20), [&] { return inside; });
    }
    const InstallResult second = InstallGame(root / "version.pkg", roots, {}, builds);
    CHECK(second.status == InstallStatus::kAnalysisRunning && second.diagnostics.empty());
    const InstallResult other_source = InstallGame(root / "folder", roots, {}, builds);
    CHECK(other_source.status == InstallStatus::kUnsupportedBuild);
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    changed.notify_all();
    worker.join();
    CHECK(first.status == InstallStatus::kUnsupportedBuild && Delimited(first.diagnostics));
    CHECK(InstallGame(root / "version.pkg", roots, {}, builds).status == InstallStatus::kUnsupportedBuild);
    CHECK(!fs::exists(roots.prepared) && !fs::exists(roots.image));
}

void TestLimitsAndOutput() {
    const fs::path root = TempDir("limits");
    Tree tree = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), UnknownEboot());
    for (int i = 0; i < 300; ++i) {
        tree["extra" + std::to_string(i) + ".dat"] = Text("x");
    }
    for (int i = 0; i < 40; ++i) {
        tree["folder" + std::to_string(i) + "/file.bin"] = Text("y");
    }
    std::vector<std::pair<std::string, std::string>> many;
    for (int i = 0; i < 3000; ++i) {
        many.emplace_back("bulk" + std::to_string(i % 50), "asset" + std::to_string(i) + ".gfs");
    }
    tree["data/Base.cpk"] = BuildCpk(many);
    WriteTree(root / "many", tree);
    UnsupportedBuildReport report = DiagnoseFolder(root / "many");
    CHECK(Delimited(report.lines) && CleanLines(report.lines) && report.lines.size() <= kMaxReportLines);
    CHECK(Has(report.lines, "... 276 other root files not listed"));
    CHECK(Has(report.lines, "3000 TOC entries"));
    CHECK(!Has(report.lines, "asset17.gfs"));
    const std::string summary = Line(report.lines, "  production locators:");
    size_t accepted = 0;
    for (const std::string& line : report.lines) {
        accepted += line.find("): ACCEPTED,") != std::string::npos ? 1 : 0;
    }
    CHECK(summary == "  production locators: " + std::to_string(accepted) + " accepted, 6 rejected, 0 not evaluated");
    CHECK(accepted == 2);
    CHECK(Has(report.lines, "  features: 4 fully mapped, 0 partially mapped, 6 with missing sites, 0 with ambiguous sites, 2 not evaluated"));
    CHECK(Has(report.lines, "registry: NOT AVAILABLE in this process"));
    CHECK(Has(report.lines, "Runtime import coverage: not evaluated"));
    CHECK(Has(report.lines, "analysis limits reached: none"));

    // An executable above the analysis limit is not parsed, but its fingerprint is complete.
    Tree oversized = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), UnknownEboot());
    WriteTree(root / "oversized", oversized);
    fs::resize_file(root / "oversized" / "eboot.bin", kMaxDiagnosticExecutable + 1);
    const std::string full_hash = Sha256Hex(root / "oversized" / "eboot.bin");
    report = DiagnoseFolder(root / "oversized");
    CHECK(Delimited(report.lines));
    CHECK(Has(report.lines, "analysis limit reached: eboot.bin is 134217729 bytes, above the 128 MiB analysis limit"));
    CHECK(Has(report.lines, "executable SHA-256: " + full_hash + " (complete)"));
    CHECK(Has(report.lines, "eboot.bin: NOT MAPPED"));

    // Site lists are bounded.
    Tree loads = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), [] {
        ModuleSpec spec = EbootSpec();
        spec.code = Bytes(0x3000, 0xcc);
        for (size_t at = 0x100; at + sizeof(kFsLoad) < spec.code.size(); at += 0x40) {
            std::memcpy(spec.code.data() + at, kFsLoad, sizeof(kFsLoad));
        }
        return MakeModule(spec);
    }());
    WriteTree(root / "loads", loads);
    report = DiagnoseFolder(root / "loads");
    CHECK(Delimited(report.lines) && report.lines.size() <= kMaxReportLines && CleanLines(report.lines));
    CHECK(Has(report.lines, "eboot.bin: 188 sites"));
    CHECK(Has(report.lines, "eboot.bin: 188 sites: (176 more not listed) 0x100 @ "));

    // A report that would exceed the line limit is cut before the summary and the end delimiter, which always follow.
    ModuleSpec noisy_eboot = EbootSpec(), noisy_libc = LibcSpec(), noisy_fios = FiosSpec();
    noisy_eboot.notes = noisy_libc.notes = noisy_fios.notes = 240;
    Tree noisy = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), MakeModule(noisy_eboot));
    noisy["sce_module/libc.prx"] = MakeModule(noisy_libc);
    noisy["sce_module/libSceFios2.prx"] = MakeModule(noisy_fios);
    WriteTree(root / "noisy", noisy);
    report = DiagnoseFolder(root / "noisy");
    CHECK(Delimited(report.lines) && report.lines.size() <= kMaxReportLines && CleanLines(report.lines));
    CHECK(report.lines.size() >= kMaxReportLines - 1);
    CHECK(Has(report.lines, "detail lines omitted ([MODULES] ") && Has(report.lines, "the report's line limit was reached"));
    CHECK(Has(report.lines, "analysis limit reached: report output: "));
    CHECK(Has(report.lines, "  remaining requirements for support:") && Has(report.lines, "  unavailable checks: "));
    CHECK(report.lines[report.lines.size() - 2].find("This report does not show") != std::string::npos);
    CHECK(Has(report.lines, "[SUMMARY]") && Has(report.lines, "production locators: 2 accepted"));

#ifdef _WIN32
    // A junction inside the folder is never followed.
    const fs::path outside = TempDir("limits-outside");
    WriteBytes(outside / "secret.bin", Text("outside"));
    const fs::path link = root / "many" / "linked";
    const std::string command = "mklink /J \"" + link.string() + "\" \"" + outside.string() + "\" >nul 2>nul";
    if (std::system(command.c_str()) == 0 && fs::exists(link / "secret.bin")) {
        const std::unique_ptr<GameSource> source = OpenFolderSource(root / "many");
        CHECK(!source->Find("linked/secret.bin"));
        CHECK(std::any_of(source->Notes().begin(), source->Notes().end(),
                          [](const std::string& n) { return n.find("links, junctions") != std::string::npos; }));
        fs::remove(link);
    }
#endif
    const std::unique_ptr<GameSource> folder = OpenFolderSource(root / "many");
    Bytes out;
    CHECK(!folder->ReadRange("../limits-outside/secret.bin", 0, 1, out));
    CHECK(!folder->ReadRange("eboot.bin", 1u << 30, 1, out));
}

void TestLogRetentionAndMessages() {
    const InstallMessage message = DescribeInstall(InstallStatus::kUnsupportedBuild);
    CHECK(message.title == "This version of Catherine: Full Body is not supported");
    CHECK(message.text.find("Open logs folder") != std::string::npos && message.text.find("log") != std::string::npos);
    CHECK(message.text.find("Bug Report") == std::string::npos && message.text.find("0x") == std::string::npos);
    CHECK(message.text.find("not changed") != std::string::npos);
    CHECK(!DescribeInstall(InstallStatus::kAnalysisRunning).title.empty());

    CHECK(cfb_launcher_keep_log() == 0 && !SessionLogKept());
    KeepSessionLog();
    CHECK(cfb_launcher_keep_log() == 1);

    // The loader's sequence after a launcher that closed normally, with Detailed logging off.
    const fs::path file = TempDir("retention") / "catherine_full_body_001.log";
    WriteBytes(file, Text("run\n" + std::string(kDiagnosticsBegin) + "\n" + kDiagnosticsEnd + "\n"));
    runtime_log_set_session_path(Utf8(file).c_str());
    runtime_log_set_detailed(0);
    if (cfb_launcher_keep_log()) {
        runtime_log_keep();
    }
    runtime_log_mark_clean_exit();
    runtime_log_finalize();
    CHECK(fs::exists(file));
    CHECK(runtime_log_should_remove(0, 1, 0));

    std::ifstream loader(fs::path(CFB_SOURCE_DIR) / "src" / "loader.c", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(loader)), {});
    const size_t run = source.find("cfb_launcher_run(&launcher)");
    const size_t keep = source.find("if (cfb_launcher_keep_log()) runtime_log_keep();");
    const size_t quit = source.find("runtime_log_mark_clean_exit(); exit(0);");
    CHECK(run != std::string::npos && keep != std::string::npos && quit != std::string::npos && run < keep && keep < quit);
    CHECK(source.find("cfb_set_import_registry(import_provider,runtime_import_symbol);") < run);

    // Every analyzed source's block reaches the log from the install thread, which marks the log kept.
    std::ifstream launcher(fs::path(CFB_SOURCE_DIR) / "launcher" / "launcher.cpp", std::ios::binary);
    const std::string ui((std::istreambuf_iterator<char>(launcher)), {});
    const size_t install = ui.find("*outcome = InstallGame(source, roots, hooks);");
    const size_t write = ui.find("WriteDiagnostics(outcome->diagnostics);");
    const size_t body = ui.find("static void WriteDiagnostics(");
    CHECK(install != std::string::npos && write != std::string::npos && write > install && write - install < 120);
    CHECK(body != std::string::npos && ui.find("KeepSessionLog();", body) < ui.find("// Runs every frame", body));
}

int FakeProvider(const char* name, int is_data) {
    const std::string import = name;
    if (import.starts_with("hostFunc000#")) {
        return CFB_IMPORT_HOST;
    }
    return import.starts_with("gnmSubmit00#") && !is_data ? CFB_IMPORT_VIDEO_CORE : CFB_IMPORT_NONE;
}

const char* FakeSymbol(const char* name) {
    const std::string import = name;
    return import == "hostFunc000#libkernel"         ? "sceKernelHostThing"
           : import == "gnmSubmit00#libSceGnmDriver" ? "sceGnmSubmitThing"
           : import == "q0R1d0NxEQ0#libc"            ? "libcThing"
                                                     : nullptr;
}

ModuleSpec ImportingEboot(size_t missing) {
    ModuleSpec spec = EbootSpec();
    spec.libraries.push_back({0x61000013, 2, "libkernel"});
    spec.libraries.push_back({0x6100000d, 2, "libkernel"});
    spec.libraries.push_back({0x61000013, 3, "libSceNew"});
    spec.libraries.push_back({0x6100000d, 3, "libSceNew"});
    spec.symbols.push_back({"hostFunc000#C#C", 2, 1, 0, 0, 0});
    spec.relocs.push_back({kDataVaddr + 0x20, 7, 3});
    for (size_t i = 0; i < missing; ++i) {
        char nid[16];
        std::snprintf(nid, sizeof(nid), "newData%04zu", i);
        spec.symbols.push_back({std::string(nid) + "#D#D", 1, 1, 0, 0, 0});
        spec.relocs.push_back({kDataVaddr + 0x28 + 8 * i, 1, uint32_t(4 + i)});
    }
    spec.data_memsz = 0x1000;
    return spec;
}

void TestRuntimeImports() {
    const fs::path root = TempDir("imports");
    WriteTree(root / "one", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), MakeModule(ImportingEboot(1))));
    WriteTree(root / "none", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), MakeModule(ImportingEboot(0))));
    WriteTree(root / "many", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), MakeModule(ImportingEboot(60))));
    Tree no_libc = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), MakeModule(ImportingEboot(1)));
    ModuleSpec nop = LibcSpec();
    nop.code[0x40] = 0x90;
    no_libc["sce_module/libc.prx"] = MakeModule(nop);
    WriteTree(root / "nolibc", no_libc);

    UnsupportedBuildReport report = DiagnoseFolder(root / "one");
    CHECK(Has(report.lines, "left to the host runtime (library, module, NID, kind, symbol):"));
    CHECK(Has(report.lines, "    libSceNew v1, module libSceNew v1, NID newData0000, data, symbol unknown"));

    cfb_set_import_registry(FakeProvider, FakeSymbol);
    report = DiagnoseFolder(root / "one");
    CHECK(Delimited(report.lines) && CleanLines(report.lines));
    CHECK(Has(report.lines, "imports: 4 total; 1 bound to the bundled modules; 1 implemented by the host runtime; 1 registered "
                            "by the video core; 1 NOT IMPLEMENTED"));
    CHECK(Has(report.lines, "it marks no stubs, so a registered function is counted as implemented"));
    CHECK(Has(report.lines, "compared with the supported build's imports (src/import_names.inc): 3 shared, 1 new (1 of them "
                            "not implemented)"));
    CHECK(Has(report.lines, "    libSceNew v1, module libSceNew v1, NID newData0000, data, symbol unknown, NEW"));
    CHECK(!Has(report.lines, "NID hostFunc000") && !Has(report.lines, "NID gnmSubmit00"));
    CHECK(Has(report.lines, "runtime imports: 4 total, 1 bound to the bundled modules, 1 host runtime, 1 video core, 1 NOT "
                            "IMPLEMENTED (1 new to this build)"));
    CHECK(Has(report.lines, "    Runtime import coverage: partially mapped"));
    CHECK(Has(report.lines, "    - the host runtime lacks 1 imports: newData0000#libSceNew"));
    CHECK(!Has(report.lines, "native libc: OFF"));

    report = DiagnoseFolder(root / "none");
    CHECK(Has(report.lines, "1 registered by the video core; 0 NOT IMPLEMENTED") && Has(report.lines, "    none"));
    CHECK(Has(report.lines, "    Runtime import coverage: fully mapped") && !Has(report.lines, "the host runtime lacks"));

    report = DiagnoseFolder(root / "many");
    CHECK(Has(report.lines, "60 NOT IMPLEMENTED") && Has(report.lines, "    ... 20 more not listed"));
    CHECK(Has(report.lines, "NID newData0039") && !Has(report.lines, "NID newData0040"));
    CHECK(Has(report.lines, "the host runtime lacks 60 imports: newData0000#libSceNew") && Has(report.lines, ", ..."));

    report = DiagnoseFolder(root / "nolibc");
    CHECK(Has(report.lines, "native libc: OFF: libc's _init_env is not a bare RET"));
    cfb_set_import_registry(nullptr, nullptr);
}

void TestEncryptedPackages() {
    const std::vector<GameBuild> builds = SyntheticBuilds(Sha(UnknownEboot()));
    const Install install = InstalledGame("encrypted", builds);
    const auto game_before = Snapshot(install.root / "game");
    const auto user_before = Snapshot(install.user);
    const fs::path sources = install.root / "sources";
    const Tree version = GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), UnknownEboot());
    const Tree supported = GameTree(GameSfo("CUSA14836", kUsaContent, "01.00"), UnknownEboot());
    const char* other = "UP0000-CUSA00003_00-OTHERGAMEPINBALL";
    WriteBytes(sources / "version.pkg", BuildPkg(kUsaContent, version, 1));
    WriteBytes(sources / "supported.pkg", BuildPkg(kUsaContent, supported, 1));
    WriteBytes(sources / "unrelated.pkg",
               BuildPkg(other, UpdateTree(GameSfo("CUSA00003", other, "01.00", "gd", "Catherine Pinball"), UnknownEboot()), 1));
    WriteBytes(sources / "mismatch.pkg", BuildPkg("UP2611-CUSA14836_00-CATHERINEFBUS010", version, 1));
    const auto sources_before = Snapshot(sources);

    const InstallResult encrypted = InstallGame(sources / "version.pkg", install.roots(), {}, builds);
    const std::vector<std::string>& lines = encrypted.diagnostics;
    CHECK(encrypted.status == InstallStatus::kWrongVersion);
    CHECK(Delimited(lines) && CleanLines(lines) && lines.size() <= kMaxReportLines);
    CHECK(Has(lines, "  PKG entry table: 3 entries") && Has(lines, "  PKG entry param.sfo: ") && Has(lines, ", plain"));
    CHECK(Has(lines, "header CONTENT_ID UP2611-CUSA14836_00-CATHERINEFBUS009"));
    CHECK(Has(lines, "limitation: package contents unreadable: image key index 1, not a fake package"));
    CHECK(Has(lines, "only its header, entry table and param.sfo were read; nothing was decrypted"));
    CHECK(Has(lines, "missing evidence: the package's files cannot be read (image key index 1, not a fake package)"));
    CHECK(Has(lines, "region (from CONTENT_ID): USA") && Has(lines, "CATEGORY: gd"));
    CHECK(Has(lines, "classification: unsupported version of a known TITLE_ID"));
    CHECK(Has(lines, "expected SHA-256 for CUSA14836 1.00 USA: " + Sha(UnknownEboot()) + ": cannot compare"));
    CHECK(Has(lines, "executable SHA-256: not available (the package's file system cannot be read: image key index 1"));
    CHECK(Has(lines, "  eboot.bin: NOT READABLE: inside the package's file system"));
    CHECK(Has(lines, "  sce_module/libc.prx: NOT EVALUATED: the package's file system cannot be read"));
    CHECK(Has(lines, "  Boot image mapping: NOT EVALUATED, 0 checks") && Has(lines, "  libc _init_env contract: NOT EVALUATED"));
    CHECK(Has(lines, "identity: incomplete: a candidate from metadata alone, not confirmed"));
    CHECK(Has(lines, "package: base, PKG, file system NOT READABLE"));
    CHECK(Has(lines, "executable mapping: not evaluated") && Has(lines, "modules: not evaluated"));
    CHECK(Has(lines, "runtime imports: not evaluated: the package's files cannot be read"));
    CHECK(Has(lines, "features: 0 fully mapped, 0 partially mapped, 0 with missing sites, 0 with ambiguous sites, 12 not evaluated"));
    CHECK(Has(lines, "production locators: 0 accepted, 0 rejected, 8 not evaluated"));
    CHECK(Has(lines, "  Render resolution patterns: NOT EVALUATED, 0 checks") && Has(lines, "  Skip Intro patterns: NOT EVALUATED") &&
          Has(lines, "  Frame timing patterns: NOT EVALUATED") && Has(lines, "  Engine probe patterns: NOT EVALUATED") &&
          Has(lines, "  Exit Game patterns: NOT EVALUATED") &&
          Has(lines, "  Authored timing patterns: NOT EVALUATED"));
    CHECK(Has(lines, "  missing information: eboot.bin and its SHA-256"));
    CHECK(Has(lines, "a fake (decrypted) PKG or the extracted folder"));
    CHECK(Has(lines, "eboot SHA-256 (not available)"));

    CHECK(InstallGame(sources / "supported.pkg", install.roots(), {}, builds).status == InstallStatus::kUpToDate);
    InstallHooks replace;
    replace.replace_active = true;
    const InstallResult same = InstallGame(sources / "supported.pkg", install.roots(), replace, builds);
    CHECK(same.status == InstallStatus::kUnsupportedPackage && Delimited(same.diagnostics));
    CHECK(Has(same.diagnostics, "classification: known TITLE_ID and version; the executable cannot be compared"));

    const InstallResult unrelated = InstallGame(sources / "unrelated.pkg", install.roots(), {}, builds);
    CHECK(unrelated.status == InstallStatus::kWrongGame && unrelated.diagnostics.empty());
    CHECK(unrelated.detail.find("names the game 1 time(s); two are needed") != std::string::npos);

    const InstallResult mismatch = InstallGame(sources / "mismatch.pkg", install.roots(), {}, builds);
    CHECK(mismatch.status == InstallStatus::kWrongVersion && mismatch.diagnostics.empty());
    CHECK(mismatch.detail.find("the PKG header's CONTENT_ID") != std::string::npos);

    bool analyzing = false;
    int calls = 0;
    InstallHooks cancel;
    cancel.phase = [&](const char* phase) { analyzing = std::string(phase).starts_with("Analyzing"); };
    cancel.progress = [&](uint64_t, uint64_t) { return !(analyzing && ++calls > 1); };
    CHECK(InstallGame(sources / "version.pkg", install.roots(), cancel, builds).status == InstallStatus::kWrongVersion);

    CHECK(Snapshot(install.root / "game") == game_before);
    CHECK(Snapshot(install.user) == user_before);
    CHECK(Snapshot(sources) == sources_before);
}

void TestNoEnablement() {
    // Only the verified fingerprints are supported; a TITLE_ID alone never is.
    const char* verified[] = {"715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d",
                              "c60bf0f29d5000f385c4cc53c43173c1d80d496e1794bd6b7e2b3f668a328942",
                              "77082df94e4ee69650a7d456c41fb26307f1d76927698158c8e8bc01de99bef0"};
    CHECK(SupportedBuilds().size() == std::size(verified));
    for (size_t i = 0; i < SupportedBuilds().size() && i < std::size(verified); ++i) {
        CHECK(std::string(SupportedBuilds()[i].eboot_sha256) == verified[i]);
    }
    WriteTree(TempDir("enablement-eu") / "source",
              GameTree(GameSfo("CUSA15036", "EP0177-CUSA15036_00-CATHERINEFBEU009", "01.00"), UnknownEboot()));
    CHECK(CheckGameTree(TestRoot() / "enablement-eu" / "source").state == GameFileState::kDifferentVersion);
    const fs::path root = TempDir("enablement");
    WriteTree(root / "source", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), UnknownEboot()));
    const GameRoots roots{root / "prepared", root / "image"};
    const InstallResult result = InstallGame(root / "source", roots);
    CHECK(result.status == InstallStatus::kUnsupportedBuild);
    CHECK(LastPreparedBuild(roots) == nullptr && !fs::exists(roots.prepared) && !fs::exists(roots.image));
    CHECK(CheckGameTree(root / "source").state == GameFileState::kDifferentVersion);
}

// One complete report from a synthetic fixture, for the documentation of the format.
void PrintExample() {
    if (!std::getenv("CFB_PRINT_DIAGNOSTICS_EXAMPLE")) {
        return;
    }
    const fs::path root = TempDir("example");
    WriteTree(root / "source", GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), UnknownEboot()));
    for (const std::string& line : DiagnoseFolder(root / "source").lines) {
        std::printf("%s\n", line.c_str());
    }
    WriteBytes(root / "encrypted.pkg",
               BuildPkg(kUsaContent, GameTree(GameSfo("CUSA14836", kUsaContent, "01.05"), UnknownEboot()), 1));
    Package package;
    package.Open(root / "encrypted.pkg");
    const PackageResult contents = package.LoadFiles();
    for (const std::string& line : DiagnoseUnsupportedBuild(*OpenPackageSource(package, contents), package.sfo()).lines) {
        std::printf("%s\n", line.c_str());
    }
}

// Only the validator sees these places: nothing is created or removed in them.
void TestForbiddenTestRoots() {
    const fs::path repository = fs::weakly_canonical(fs::path(CFB_SOURCE_DIR));
    std::vector<fs::path> refused = {{}, "relative", TestRoot().root_path(), repository, repository.parent_path(),
                                     repository / ".git", repository / ".claude", repository / "build"};
#ifdef _WIN32
    wchar_t windows[MAX_PATH];
    CHECK(GetSystemWindowsDirectoryW(windows, MAX_PATH) != 0);
    const fs::path system(windows);
    const fs::path drive = system.root_path();
    refused.insert(refused.end(), {system, system / "Temp", system / "System32", drive / "Program Files",
                                   drive / "Program Files (x86)", drive / "ProgramData", drive / "Users"});
    CHECK(isolation::IsSystemDirectory(system / "Temp"));
#else
    refused.insert(refused.end(), {"/usr", "/usr/tmp", "/etc", "/bin", "/var", "/var/lib", "/opt", "/proc"});
    CHECK(isolation::IsSystemDirectory("/usr/tmp") && !isolation::IsSystemDirectory("/var/tmp/x") &&
          !isolation::IsSystemDirectory("/var/lib/ubuntu-build/tmp/x"));
#endif
    for (const fs::path& place : refused) {
        CHECK(!isolation::ValidateIsolatedTestRoot(place, repository));
    }
    CHECK(isolation::ValidateIsolatedTestRoot(fs::temp_directory_path(), repository));
}

} // namespace

int main() {
    isolation::TestTemporaryRoot temporary("cfb-diag", CFB_SOURCE_DIR);
    TestForbiddenTestRoots();
    TestLogSafety();
    TestExecutableParsing();
    TestModules();
    TestLocators();
    TestCpkReader();
    TestIdentity();
    TestCompatibilityDiagnostics();
    TestPatchLocators();
    TestPackagesAndFolders();
    TestInstaller();
    TestLinkedInstallFolders();
    TestAddonPackageRefused();
    TestCancellationAndConcurrency();
    TestLimitsAndOutput();
    TestRuntimeImports();
    TestEncryptedPackages();
    TestLogRetentionAndMessages();
    TestNoEnablement();
    PrintExample();
    CHECK(temporary.Cleanup());
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
