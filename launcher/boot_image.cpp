#include "boot_image.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cfb_boot_format.h"
#include "crypto.h"
#include "cutscene_borders.h"
#include "cfb_launcher.h"
#include "game_files.h"
#include "game_profile.h"
#include "render_resolution.h"
#include "frame_timing.h"
#include "engine_probe.h"
#include "exit_game.h"
#include "game_timing.h"
#include "skip_intro.h"
#include "utf8.h"

namespace cfb {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t PT_LOAD = 1, PT_DYNAMIC = 2, PT_TLS = 7;
constexpr uint32_t PT_SCE_DYNLIBDATA = 0x61000000, PT_SCE_PROCPARAM = 0x61000001, PT_SCE_RELRO = 0x61000010;
constexpr uint64_t DT_NEEDED = 1, DT_INIT = 12;
constexpr uint64_t kMaxImage = CFB_BOOT_MAX_IMAGE;
constexpr uint16_t kMaxSelfSegments = 1024;
constexpr size_t kMaxDynamicEntries = 1u << 16;
constexpr uint64_t kMaxSymbols = 1u << 20, kMaxRelocations = 1u << 22;
constexpr uint64_t kModuleAlignment = 65536;
constexpr uint64_t kKindCode = 1, kKindData = 2;
constexpr uint8_t kSelfMagic[] = {'O', 0x15, '=', 0x1d};
// mov rax, fs:[0]: initial-exec TLS loads are rewritten to GS because the host owns FS.
constexpr uint8_t kFsLoad[] = {0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00};
constexpr uint8_t kNidSalt[] = {0x51, 0x8d, 0x64, 0xa6, 0x35, 0xde, 0xd8, 0xc1,
                                0xe6, 0xb0, 0x39, 0xb1, 0xc3, 0xe5, 0x52, 0x30};
constexpr char kIdAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";

struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};
[[noreturn]] void Fail(const std::string& message) { throw Failure(message); }

std::string Hex(uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

void CheckSpan(size_t size, uint64_t offset, uint64_t length) {
    if (offset > size || length > size - offset) {
        Fail("out of bounds: " + Hex(offset) + "+" + Hex(length) + " / " + Hex(size));
    }
}

uint64_t Add(uint64_t a, uint64_t b, const char* what) {
    uint64_t sum;
    if (__builtin_add_overflow(a, b, &sum)) {
        Fail(std::string(what) + " overflows: " + Hex(a) + "+" + Hex(b));
    }
    return sum;
}

// [address, address + length) lies inside [start, start + size).
bool Within(uint64_t start, uint64_t size, uint64_t address, uint64_t length) {
    return address >= start && address - start <= size && length <= size - (address - start);
}

uint64_t AlignModule(uint64_t address) {
    return (Add(address, kModuleAlignment - 1, "module base")) & ~(kModuleAlignment - 1);
}

template <typename T> T Read(const Bytes& data, uint64_t offset) {
    CheckSpan(data.size(), offset, sizeof(T));
    T value;
    std::memcpy(&value, data.data() + offset, sizeof(T));
    return value;
}

Bytes Span(const Bytes& data, uint64_t offset, uint64_t length) {
    CheckSpan(data.size(), offset, length);
    return Bytes(data.begin() + offset, data.begin() + offset + length);
}

void Put64(Bytes& image, uint64_t offset, uint64_t value) {
    CheckSpan(image.size(), offset, 8);
    std::memcpy(image.data() + offset, &value, 8);
}

Bytes ReadFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        Fail("cannot read " + path.filename().string());
    }
    return Bytes(std::istreambuf_iterator<char>(in), {});
}

std::string HexDigest(const Bytes& data) {
    uint8_t digest[32];
    if (!crypto::Sha256(data.data(), data.size(), digest)) {
        Fail("SHA-256 failed");
    }
    static const char digits[] = "0123456789abcdef";
    std::string hex;
    for (const uint8_t byte : digest) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    return hex;
}

std::string Base64(const uint8_t* data, size_t size) {
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t chunk = uint32_t(data[i]) << 16 | (i + 1 < size ? uint32_t(data[i + 1]) << 8 : 0) |
                               (i + 2 < size ? data[i + 2] : 0);
        out += digits[chunk >> 18 & 63];
        out += digits[chunk >> 12 & 63];
        out += i + 1 < size ? digits[chunk >> 6 & 63] : '=';
        out += i + 2 < size ? digits[chunk & 63] : '=';
    }
    return out;
}

// The NID of a symbol name: SHA-1 of the name and a fixed salt, first 8 bytes reversed, URL-ish base64.
std::string Nid(const std::string& name) {
    Bytes input(name.begin(), name.end());
    input.insert(input.end(), std::begin(kNidSalt), std::end(kNidSalt));
    uint8_t digest[20] = {};
    if (!crypto::Sha1(input.data(), input.size(), digest)) {
        Fail("SHA-1 failed");
    }
    uint8_t reversed[8];
    std::reverse_copy(digest, digest + 8, reversed);
    std::string id = Base64(reversed, 8);
    id.erase(id.find_last_not_of('=') + 1);
    std::replace(id.begin(), id.end(), '/', '-');
    return id;
}

std::string EncodeId(uint64_t value) {
    std::string result(1, kIdAlphabet[value & 63]);
    for (value >>= 6; value; value >>= 6) {
        result.insert(result.begin(), kIdAlphabet[value & 63]);
    }
    return result;
}

struct ProgramHeader {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
};

struct LibraryId {
    std::string name;
    uint32_t version = 0;
    bool operator==(const LibraryId&) const = default;
};

// (NID, (library, version), (module, version)), as an import or export names it.
struct Identity {
    std::string nid;
    LibraryId library, module;
    std::string Key() const {
        return nid + '\0' + library.name + '\0' + std::to_string(library.version) + '\0' + module.name + '\0' +
               std::to_string(module.version);
    }
    std::string Canonical() const { return nid + "#" + library.name; }
};

struct Symbol {
    std::string name;
    uint8_t type, binding;
    uint16_t section;
    uint64_t value, size;
    std::optional<Identity> identity;
};

struct Relocation {
    uint64_t target;
    uint32_t kind, symbol;
    int64_t addend;
};

struct Module {
    Bytes elf;
    uint64_t entry = 0;
    std::vector<ProgramHeader> ph;
    std::map<uint64_t, uint64_t> tags;
    std::vector<Symbol> symbols;
    std::vector<Relocation> relocs;
    std::vector<std::string> needed;
    std::string sha256;
};

const ProgramHeader* FindHeader(const Module& module, uint32_t type) {
    for (const ProgramHeader& p : module.ph) {
        if (p.type == type) {
            return &p;
        }
    }
    return nullptr;
}

const ProgramHeader& RequireHeader(const Module& module, uint32_t type) {
    const ProgramHeader* p = FindHeader(module, type);
    if (!p) {
        Fail("missing program header " + Hex(type));
    }
    return *p;
}

bool IsLoadable(const ProgramHeader& p) { return p.type == PT_LOAD || p.type == PT_SCE_RELRO; }

// A plaintext PS4 SELF (fake-signed or decrypted dump) back to its ELF image; `layout` keeps what was read.
void ParseSelf(const Bytes& data, Module& module, ExecutableLayout& layout) {
    layout.file_size = data.size();
    if (data.size() < 32 || std::memcmp(data.data(), kSelfMagic, 4) != 0) {
        Fail("expected PS4 SELF");
    }
    layout.self = true;
    layout.self_version = data[4];
    layout.self_mode = data[5];
    layout.self_endian = data[6];
    layout.self_attributes = data[7];
    layout.key_type = Read<uint32_t>(data, 8);
    layout.header_size = Read<uint16_t>(data, 12);
    layout.meta_size = Read<uint16_t>(data, 14);
    layout.self_file_size = Read<uint64_t>(data, 16);
    const uint16_t count = Read<uint16_t>(data, 24);
    layout.self_segment_count = count;
    layout.self_flags = Read<uint16_t>(data, 26);
    if (count > kMaxSelfSegments) {
        Fail("too many SELF segments: " + std::to_string(count));
    }
    const uint64_t base = 32 + uint64_t(count) * 32;
    CheckSpan(data.size(), base, 64);
    layout.elf_offset = base;
    layout.elf_class = data[base + 4];
    layout.elf_data = data[base + 5];
    layout.elf_type = Read<uint16_t>(data, base + 16);
    layout.machine = Read<uint16_t>(data, base + 18);
    static const uint8_t elf_ident[] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    if (std::memcmp(data.data() + base, elf_ident, sizeof(elf_ident)) != 0 || layout.machine != 62) {
        Fail("expected little-endian x86-64 ELF");
    }
    layout.elf = true;
    module.entry = layout.entry = Read<uint64_t>(data, base + 24);
    const uint64_t phoff = layout.phoff = Read<uint64_t>(data, base + 32);
    const uint16_t phentsize = Read<uint16_t>(data, base + 54), phnum = Read<uint16_t>(data, base + 56);
    layout.phnum = phnum;
    if (phentsize != 56 || phnum == 0 || phnum >= 256) {
        Fail("unsupported program headers");
    }
    const uint64_t header_end = Add(phoff, uint64_t(phnum) * 56, "program header table");
    CheckSpan(data.size(), base, header_end);
    for (uint16_t i = 0; i < phnum; ++i) {
        const uint64_t at = base + phoff + uint64_t(i) * 56;
        const ProgramHeader p{Read<uint32_t>(data, at),      Read<uint32_t>(data, at + 4),  Read<uint64_t>(data, at + 8),
                              Read<uint64_t>(data, at + 16), Read<uint64_t>(data, at + 24), Read<uint64_t>(data, at + 32),
                              Read<uint64_t>(data, at + 40), Read<uint64_t>(data, at + 48)};
        module.ph.push_back(p);
        layout.segments.push_back({p.type, p.flags, p.offset, p.vaddr, p.filesz, p.memsz, p.align});
    }
    for (uint16_t i = 0; i < count; ++i) {
        const uint64_t at = 32 + uint64_t(i) * 32;
        layout.self_segments.push_back(
            {Read<uint64_t>(data, at), Read<uint64_t>(data, at + 8), Read<uint64_t>(data, at + 16), Read<uint64_t>(data, at + 24)});
    }
    uint64_t end = 0;
    for (const ProgramHeader& p : module.ph) {
        end = std::max(end, Add(p.offset, p.filesz, "segment file range"));
    }
    if (end > kMaxImage) {
        Fail("image exceeds 512 MiB limit");
    }
    module.elf.assign(std::max(end, header_end), 0);
    std::memcpy(module.elf.data(), data.data() + base, header_end);
    std::vector<std::pair<uint64_t, uint64_t>> covered{{0, header_end}};
    for (const SelfSegmentInfo& s : layout.self_segments) {
        if (!(s.flags & 0x800)) {
            continue;
        }
        if (s.flags & 10) {
            Fail("encrypted/compressed SELF segment is unsupported");
        }
        const uint64_t index = (s.flags >> 20) & 4095;
        if (index >= module.ph.size()) {
            Fail("invalid segment index");
        }
        const ProgramHeader& p = module.ph[index];
        if (s.size != p.filesz || s.size != s.memory) {
            Fail("unsupported blocked segment layout");
        }
        CheckSpan(data.size(), s.offset, s.size);
        std::memcpy(module.elf.data() + p.offset, data.data() + s.offset, s.size);
        covered.emplace_back(p.offset, p.offset + s.size);
    }
    for (size_t i = 0; i < module.ph.size(); ++i) {
        const ProgramHeader& p = module.ph[i];
        const bool present = std::any_of(covered.begin(), covered.end(), [&](const auto& range) {
            return range.first <= p.offset && p.offset + p.filesz <= range.second;
        });
        if (p.filesz && !present &&
            (p.type == PT_LOAD || p.type == PT_DYNAMIC || p.type == PT_SCE_PROCPARAM || p.type == PT_SCE_RELRO)) {
            Fail("required segment " + std::to_string(i) + " is unavailable");
        }
    }
}

uint64_t Tag(const Module& module, uint64_t tag) {
    const auto it = module.tags.find(tag);
    if (it == module.tags.end()) {
        Fail("missing dynamic tag " + Hex(tag));
    }
    return it->second;
}

// The module's dynamic data: imports, exports, relocations and library identities.
Module ReadModule(const Bytes& source, ExecutableLayout& layout) {
    layout.sha256 = HexDigest(source);
    Module m;
    m.sha256 = layout.sha256;
    ParseSelf(source, m, layout);
    if (const ProgramHeader* procparam = FindHeader(m, PT_SCE_PROCPARAM);
        procparam && Within(0, m.elf.size(), procparam->offset, 24)) {
        layout.sdk_version = Read<uint64_t>(m.elf, procparam->offset + 16);
    }
    const ProgramHeader& dp = RequireHeader(m, PT_DYNAMIC);
    std::vector<std::pair<uint64_t, uint64_t>> dynamic;
    for (uint64_t at = dp.offset; at < dp.offset + dp.filesz; at += 16) {
        const uint64_t tag = Read<uint64_t>(m.elf, at), value = Read<uint64_t>(m.elf, at + 8);
        if (!tag) {
            break;
        }
        if (dynamic.size() >= kMaxDynamicEntries) {
            Fail("too many dynamic entries");
        }
        dynamic.emplace_back(tag, value);
        m.tags[tag] = value;
    }
    const ProgramHeader& lp = RequireHeader(m, PT_SCE_DYNLIBDATA);
    const Bytes blob = Span(m.elf, lp.offset, lp.filesz);
    const Bytes strings = Span(blob, Tag(m, 0x61000035), Tag(m, 0x61000037));
    const auto string = [&](uint64_t offset) {
        CheckSpan(strings.size(), offset, 1);
        const auto end = std::find(strings.begin() + offset, strings.end(), 0);
        if (end == strings.end()) {
            Fail("unterminated string");
        }
        std::string text(strings.begin() + offset, end);
        if (std::any_of(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) >= 0x80; })) {
            Fail("non-ASCII symbol string");
        }
        return text;
    };
    std::map<std::string, LibraryId> libraries, modules;
    for (const auto& [tag, value] : dynamic) {
        std::map<std::string, LibraryId>* table = tag == 0x61000013 || tag == 0x61000015   ? &libraries
                                                  : tag == 0x6100000d || tag == 0x6100000f ? &modules
                                                                                           : nullptr;
        if (!table) {
            continue;
        }
        const std::string key = EncodeId(value >> 48);
        const LibraryId identity{string(value & 0xffffffff), uint32_t((value >> 32) & 65535)};
        const auto [it, added] = table->emplace(key, identity);
        if (!added && !(it->second == identity)) {
            Fail("conflicting module/library IDs");
        }
    }
    const auto identity = [&](const std::string& name) -> std::optional<Identity> {
        const size_t first = name.find('#');
        const size_t second = first == std::string::npos ? first : name.find('#', first + 1);
        if (second == std::string::npos || name.find('#', second + 1) != std::string::npos) {
            return std::nullopt; // plain names such as module_start are not linkable
        }
        const auto library = libraries.find(name.substr(first + 1, second - first - 1));
        const auto module = modules.find(name.substr(second + 1));
        if (library == libraries.end() || module == modules.end()) {
            Fail("unknown library or module in " + name);
        }
        return Identity{name.substr(0, first), library->second, module->second};
    };
    const Bytes symbols = Span(blob, Tag(m, 0x61000039), Tag(m, 0x6100003f));
    if (symbols.size() / 24 > kMaxSymbols) {
        Fail("too many symbols");
    }
    for (uint64_t at = 0; at < symbols.size(); at += 24) {
        Symbol s;
        s.name = string(Read<uint32_t>(symbols, at));
        const uint8_t info = Read<uint8_t>(symbols, at + 4);
        s.type = info & 15;
        s.binding = info >> 4;
        s.section = Read<uint16_t>(symbols, at + 6);
        s.value = Read<uint64_t>(symbols, at + 8);
        s.size = Read<uint64_t>(symbols, at + 16);
        if (!s.name.empty()) {
            s.identity = identity(s.name);
        }
        m.symbols.push_back(std::move(s));
    }
    for (const auto& [offset_tag, size_tag] : {std::pair{0x61000029ull, 0x6100002dull}, {0x6100002full, 0x61000031ull}}) {
        const Bytes table = Span(blob, Tag(m, offset_tag), Tag(m, size_tag));
        if (table.size() % 24) {
            Fail("bad relocation table size");
        }
        if (m.relocs.size() + table.size() / 24 > kMaxRelocations) {
            Fail("too many relocations");
        }
        for (uint64_t at = 0; at < table.size(); at += 24) {
            const uint64_t info = Read<uint64_t>(table, at + 8);
            m.relocs.push_back({Read<uint64_t>(table, at), uint32_t(info), uint32_t(info >> 32),
                                Read<int64_t>(table, at + 16)});
        }
    }
    for (const auto& [tag, value] : dynamic) {
        if (tag == DT_NEEDED) {
            m.needed.push_back(string(value));
        }
    }
    layout.needed = m.needed;
    layout.symbols = m.symbols.size();
    layout.relocations = m.relocs.size();
    return m;
}

Module ReadModuleFile(const std::filesystem::path& path) {
    ExecutableLayout layout;
    return ReadModule(ReadFile(path), layout);
}

struct InitEnvSite {
    bool found = false, in_code = false, is_ret = false;
    uint64_t address = 0, size = 0;
    size_t matches = 0;
};

bool IsInitEnv(const Symbol& s, const std::string& nid) {
    return s.identity && s.identity->nid == nid && s.section && s.type == 2;
}

// libc's _init_env by its NID (the first definition, as the runtime binds it), and whether its body is a bare RET.
InitEnvSite LocateInitEnv(const Module& libc) {
    const std::string wanted = Nid("_init_env");
    InitEnvSite site;
    site.matches = size_t(std::count_if(libc.symbols.begin(), libc.symbols.end(),
                                        [&](const Symbol& s) { return IsInitEnv(s, wanted); }));
    for (const Symbol& s : libc.symbols) {
        if (IsInitEnv(s, wanted)) {
            site.found = true;
            site.address = s.value;
            site.size = s.size;
            const auto p = std::find_if(libc.ph.begin(), libc.ph.end(), [&](const ProgramHeader& p) {
                return p.type == PT_LOAD && (p.flags & 1) && Within(p.vaddr, p.filesz, s.value, 1);
            });
            if (p == libc.ph.end()) {
                return site;
            }
            site.in_code = true;
            site.is_ret = Span(libc.elf, p->offset + s.value - p->vaddr, s.size) == Bytes{0xc3};
            return site;
        }
    }
    return site;
}

// The runtime stands in for libc's _init_env, which is only valid when the original is a bare RET.
bool LibcInitEnvIsRet(const Module& libc) {
    const InitEnvSite site = LocateInitEnv(libc);
    if (site.found && !site.in_code) {
        Fail("_init_env outside the code");
    }
    return site.is_ret;
}

std::vector<uint64_t> FindFsLoads(const Bytes& image, const std::vector<ProgramHeader>& ph, uint64_t base) {
    std::vector<uint64_t> sites;
    for (const ProgramHeader& p : ph) {
        if (p.type != PT_LOAD || !(p.flags & 1)) {
            continue;
        }
        const uint64_t start = std::min<uint64_t>(Add(base, p.vaddr, "segment address"), image.size());
        const uint64_t end = std::min<uint64_t>(Add(start, p.filesz, "segment range"), image.size());
        auto at = std::search(image.begin() + start, image.begin() + end, std::begin(kFsLoad), std::end(kFsLoad));
        while (at != image.begin() + end) {
            sites.push_back(uint64_t(at - image.begin()));
            at = std::search(at + sizeof(kFsLoad), image.begin() + end, std::begin(kFsLoad), std::end(kFsLoad));
        }
    }
    return sites;
}

struct OutRelocation {
    uint64_t target, kind;
    int64_t value, addend;
};

struct Export {
    uint64_t address, kind;
};

struct ModuleEntry {
    std::string file;
    uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module, tls_relocations, exports;
    std::string sha256;
};

// Maps the eboot and links modules after it. With `patch` off the fs:[0] loads are only found, not rewritten.
class ImageBuilder {
public:
    explicit ImageBuilder(uint64_t limit = kMaxImage, bool patch = true) : limit_(limit), patch_(patch) {}

    void MapEboot(const Module& main) {
        std::vector<const ProgramHeader*> loads;
        uint64_t size = 0;
        for (const ProgramHeader& p : main.ph) {
            if (IsLoadable(p)) {
                loads.push_back(&p);
                size = std::max(size, Add(p.vaddr, p.memsz, "segment memory range"));
            }
        }
        const auto mapped = [&](uint64_t address, uint64_t length = 8) {
            return std::any_of(loads.begin(), loads.end(),
                               [&](const ProgramHeader* p) { return Within(p->vaddr, p->memsz, address, length); });
        };
        if (size > limit_) {
            Fail("invalid memory image: " + Hex(size) + " bytes exceed the " + std::to_string(limit_ >> 20) + " MiB limit");
        }
        if (!mapped(main.entry, 1)) {
            Fail("invalid memory image: entry " + Hex(main.entry) + " is outside the load segments");
        }
        image.assign(size, 0);
        for (const ProgramHeader* p : loads) {
            if (p->filesz > p->memsz) {
                Fail("segment file size exceeds memory size");
            }
            CheckSpan(main.elf.size(), p->offset, p->filesz);
            std::memcpy(image.data() + p->vaddr, main.elf.data() + p->offset, p->filesz);
            segments.push_back({p->vaddr, p->memsz, p->flags});
        }
        for (const Relocation& r : main.relocs) {
            if (!mapped(r.target)) {
                Fail("relocation outside mapped segments: " + Hex(r.target));
            }
            if (r.kind == 8) {
                relocs.push_back({r.target, 0, r.addend, 0});
            } else if (r.kind == 1 || r.kind == 6 || r.kind == 7) {
                const Symbol& symbol = SymbolOf(main, r);
                if (symbol.section) {
                    if (symbol.section == 0xfff1) {
                        Put64(image, r.target, symbol.value + r.addend);
                    } else {
                        relocs.push_back({r.target, 0, int64_t(symbol.value + r.addend), 0});
                    }
                } else {
                    if (!symbol.identity) {
                        Fail("unlinkable import '" + symbol.name + "'");
                    }
                    AddImport(symbol, r, r.target, "");
                }
            } else {
                Fail("unsupported relocation " + std::to_string(r.kind));
            }
        }
        eboot_size = image.size();
        next_base_ = AlignModule(image.size());
        FsLoads("eboot.bin", main.ph, 0);
    }

    void LinkModule(const std::string& file, const Module& m) {
        const uint64_t base = next_base_;
        std::vector<const ProgramHeader*> loads;
        uint64_t modsize = 0;
        for (const ProgramHeader& p : m.ph) {
            if (IsLoadable(p)) {
                loads.push_back(&p);
                modsize = std::max(modsize, Add(p.vaddr, p.memsz, "segment memory range"));
            }
        }
        if (Add(base, modsize, "linked image size") > limit_) {
            Fail("linked image exceeds the " + std::to_string(limit_ >> 20) + " MiB limit");
        }
        if (base + modsize < image.size()) {
            Fail(file + ": overlapping module layout");
        }
        image.resize(base + modsize, 0);
        const auto mapped = [&](uint64_t address, uint64_t length = 8) {
            return std::any_of(loads.begin(), loads.end(),
                               [&](const ProgramHeader* p) { return Within(p->vaddr, p->memsz, address, length); });
        };
        for (const ProgramHeader* p : loads) {
            if (p->filesz > p->memsz) {
                Fail(file + ": invalid segment size");
            }
            CheckSpan(m.elf.size(), p->offset, p->filesz);
            std::memcpy(image.data() + base + p->vaddr, m.elf.data() + p->offset, p->filesz);
            segments.push_back({base + p->vaddr, p->memsz, p->flags});
        }
        const ProgramHeader* tls = FindHeader(m, PT_TLS);
        uint64_t module_id = 0;
        if (tls) {
            if (tls->filesz > tls->memsz || !mapped(tls->vaddr, tls->memsz)) {
                Fail(file + ": unsupported TLS layout");
            }
            module_id = tls_module_++;
        }
        uint64_t tls_relocations = 0;
        for (const Relocation& r : m.relocs) {
            if (!mapped(r.target)) {
                Fail(file + ": relocation outside image " + Hex(r.target));
            }
            const uint64_t target = r.target + base;
            if (r.kind == 8) {
                relocs.push_back({target, 0, int64_t(base + r.addend), 0});
            } else if (r.kind == 16) {
                const Symbol& symbol = SymbolOf(m, r);
                if (!symbol.name.empty() || symbol.type != 3 || r.addend || !module_id) {
                    Fail(file + ": unsupported external TLS relocation");
                }
                Put64(image, target, module_id);
                ++tls_relocations;
            } else if (r.kind == 1 || r.kind == 6 || r.kind == 7) {
                const Symbol& symbol = SymbolOf(m, r);
                if (symbol.section) {
                    if (symbol.section == 0xfff1) {
                        Put64(image, target, symbol.value + r.addend);
                    } else {
                        relocs.push_back({target, 0, int64_t(base + symbol.value + r.addend), 0});
                    }
                } else if (!symbol.identity && symbol.binding == 2) {
                    Put64(image, target, 0); // weak undefined (module_start/stop)
                } else {
                    if (!symbol.identity) {
                        Fail(file + ": unlinkable import '" + symbol.name + "'");
                    }
                    AddImport(symbol, r, target, file + ": ");
                }
            } else {
                Fail(file + ": unsupported relocation type " + std::to_string(r.kind));
            }
        }
        uint64_t count = 0;
        for (const Symbol& s : m.symbols) {
            if (s.section && (s.binding == 1 || s.binding == 2) && s.identity && (s.type == 1 || s.type == 2)) {
                if (!mapped(s.value, std::max<uint64_t>(1, s.size))) {
                    Fail(file + ": export outside load segments");
                }
                const Export value{base + s.value, s.type == 1 ? kKindData : kKindCode};
                if (!exports.emplace(s.identity->Key(), value).second) {
                    Fail(file + ": ambiguous export");
                }
                by_nid[s.identity->nid + '\0' + s.identity->library.name].push_back(value);
                ++count;
            }
        }
        FsLoads(file, m.ph, base);
        table.push_back({file, base, modsize, base + (m.tags.count(DT_INIT) ? m.tags.at(DT_INIT) : 0),
                         tls ? base + tls->vaddr : 0, tls ? tls->memsz : 0, tls ? tls->filesz : 0, module_id,
                         tls_relocations, count, m.sha256});
        next_base_ = AlignModule(base + modsize);
    }

    Bytes image;
    uint64_t eboot_size = 0;
    std::vector<std::array<uint64_t, 3>> segments;
    std::vector<OutRelocation> relocs;
    std::vector<Identity> imported;
    std::vector<bool> imported_data;
    std::unordered_map<std::string, size_t> import_index;
    std::unordered_map<std::string, Export> exports;
    std::unordered_map<std::string, std::vector<Export>> by_nid;
    std::vector<ModuleEntry> table;
    std::vector<FsLoadScan> fs_loads;
    int fs_patched = 0;

private:
    static const Symbol& SymbolOf(const Module& m, const Relocation& r) {
        if (r.symbol >= m.symbols.size()) {
            Fail("relocation symbol out of range");
        }
        return m.symbols[r.symbol];
    }

    void FsLoads(const std::string& file, const std::vector<ProgramHeader>& ph, uint64_t base) {
        FsLoadScan scan{file, true, FindFsLoads(image, ph, base)};
        if (patch_) {
            for (const uint64_t site : scan.sites) {
                image[site] = 0x65;
            }
            fs_patched += int(scan.sites.size());
        }
        fs_loads.push_back(std::move(scan));
    }

    void AddImport(const Symbol& symbol, const Relocation& r, uint64_t target, const std::string& where) {
        const uint64_t kind = symbol.type == 1 ? kKindData : kKindCode;
        if ((kind == kKindCode && r.addend) || r.addend < 0 || r.addend >= 4096) {
            Fail(where + "unsupported import addend");
        }
        const auto [it, added] = import_index.emplace(symbol.identity->Key(), imported.size());
        if (added) {
            imported.push_back(*symbol.identity);
            imported_data.push_back(kind == kKindData);
        }
        relocs.push_back({target, kind, int64_t(it->second), r.addend});
    }

    uint64_t limit_;
    bool patch_;
    uint64_t next_base_ = 0, tls_module_ = 2;
};

struct ImportBindings {
    std::vector<std::string> names;
    std::vector<std::array<uint64_t, 3>> bindings;
    std::vector<std::string> unresolved;
};

// Imports a bundled module exports are bound to it; libSceLibcInternal falls back to libc's unique export.
ImportBindings BindImports(const ImageBuilder& builder) {
    ImportBindings out;
    for (const Identity& identity : builder.imported) {
        out.names.push_back(identity.Canonical());
    }
    for (size_t index = 0; index < builder.imported.size(); ++index) {
        const Identity& identity = builder.imported[index];
        std::optional<Export> found;
        if (const auto it = builder.exports.find(identity.Key()); it != builder.exports.end()) {
            found = it->second;
        } else if (identity.library.name == "libSceLibcInternal") {
            const auto candidates = builder.by_nid.find(identity.nid + '\0' + "libc");
            if (candidates != builder.by_nid.end() && candidates->second.size() == 1) {
                found = candidates->second.front();
            }
        }
        if (found) {
            out.bindings.push_back({index, found->address, found->kind});
        } else {
            out.unresolved.push_back(out.names[index]);
        }
    }
    return out;
}

std::array<uint64_t, 4> MainTls(const Module& main, uint64_t eboot_size) {
    const ProgramHeader* tls = FindHeader(main, PT_TLS);
    if (!tls) {
        return {};
    }
    if (tls->filesz > tls->memsz || tls->memsz > 1024 * 1024 || !Within(0, eboot_size, tls->vaddr, tls->filesz)) {
        Fail("unsupported eboot TLS layout");
    }
    return {tls->vaddr, tls->filesz, tls->memsz, tls->align};
}

// What the loader refuses in a boot image (src/loader.c).
std::string LoaderLimitProblem(const ImageBuilder& builder, const ImportBindings& imports,
                               const std::array<uint64_t, 4>& tls, uint64_t entry) {
    if (builder.image.empty() || builder.image.size() > CFB_BOOT_MAX_IMAGE || entry >= builder.image.size()) {
        return "the loader refuses the image size or entry";
    }
    if (builder.segments.empty() || builder.segments.size() > CFB_BOOT_MAX_SEGMENTS) {
        return std::to_string(builder.segments.size()) + " segments, the loader accepts 1 to " +
               std::to_string(CFB_BOOT_MAX_SEGMENTS);
    }
    if (builder.relocs.size() > CFB_BOOT_MAX_RELOCATIONS) {
        return std::to_string(builder.relocs.size()) + " relocations exceed the loader's limit";
    }
    if (imports.names.size() > CFB_BOOT_MAX_IMPORTS) {
        return std::to_string(imports.names.size()) + " imports exceed the loader's limit";
    }
    if (builder.table.empty() || builder.table.size() > CFB_BOOT_MAX_MODULES) {
        return std::to_string(builder.table.size()) + " linked modules exceed the loader's limit";
    }
    if ((tls[3] & (tls[3] - 1)) || tls[3] > 4096) {
        return "eboot TLS alignment " + Hex(tls[3]) + " is refused by the loader";
    }
    return {};
}

// Python's json.dumps(indent=2) for the report: the same text, so the file matches prepare_image.py's.
class Json {
public:
    static Json Str(std::string v) { Json j; j.text_ = Quote(v); return j; }
    static Json Int(uint64_t v) { Json j; j.text_ = std::to_string(v); return j; }
    static Json Bool(bool v) { Json j; j.text_ = v ? "true" : "false"; return j; }
    static Json Null() { Json j; j.text_ = "null"; return j; }
    static Json Array() { Json j; j.kind_ = 'a'; return j; }
    static Json Object() { Json j; j.kind_ = 'o'; return j; }
    Json& Add(Json v) { items_.emplace_back("", std::move(v)); return *this; }
    Json& Add(std::string key, Json v) { items_.emplace_back(std::move(key), std::move(v)); return *this; }

    std::string Dump(int depth = 0) const {
        if (!kind_) {
            return text_;
        }
        const char open = kind_ == 'a' ? '[' : '{', close = kind_ == 'a' ? ']' : '}';
        if (items_.empty()) {
            return std::string{open, close};
        }
        const std::string inner(size_t(depth + 1) * 2, ' ');
        std::string out(1, open);
        for (size_t i = 0; i < items_.size(); ++i) {
            out += (i ? ",\n" : "\n") + inner;
            if (kind_ == 'o') {
                out += Quote(items_[i].first) + ": ";
            }
            out += items_[i].second.Dump(depth + 1);
        }
        return out + "\n" + std::string(size_t(depth) * 2, ' ') + close;
    }

private:
    static std::string Quote(const std::string& v) {
        std::string out = "\"";
        for (const unsigned char c : v) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20 || c >= 0x80) {
                    char escaped[8];
                    std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
                    out += escaped;
                } else {
                    out += static_cast<char>(c);
                }
            }
        }
        return out + "\"";
    }

    char kind_ = 0;
    std::string text_;
    std::vector<std::pair<std::string, Json>> items_;
};

// Counter.most_common(): by count, highest first; equal counts keep their first-seen order.
std::vector<std::pair<std::string, uint64_t>> CountsByLibrary(const std::vector<std::string>& names) {
    std::vector<std::pair<std::string, uint64_t>> counts;
    for (const std::string& name : names) {
        const std::string library = name.substr(name.find('#') + 1);
        const auto it = std::find_if(counts.begin(), counts.end(), [&](const auto& c) { return c.first == library; });
        if (it == counts.end()) {
            counts.emplace_back(library, 1);
        } else {
            ++it->second;
        }
    }
    std::stable_sort(counts.begin(), counts.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return counts;
}

Json CountByLibrary(const std::vector<std::string>& names) {
    Json object = Json::Object();
    for (const auto& [library, count] : CountsByLibrary(names)) {
        object.Add(library, Json::Int(count));
    }
    return object;
}

Json StringList(const std::vector<std::string>& values) {
    Json array = Json::Array();
    for (const std::string& value : values) {
        array.Add(Json::Str(value));
    }
    return array;
}

template <typename T> void Append(Bytes& out, const T& value) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
    out.insert(out.end(), bytes, bytes + sizeof(T));
}

void WriteFile(const std::filesystem::path& path, const void* data, size_t size) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(data), std::streamsize(size));
    if (!out.flush()) {
        Fail("cannot write " + path.filename().string());
    }
}


void Build(const std::filesystem::path& game, const std::filesystem::path& out) {
    const Module main = ReadModuleFile(game / "eboot.bin");
    std::vector<std::pair<std::string, Module>> modules;
    for (const char* filename : kBundledModules) {
        modules.emplace_back(filename, ReadModuleFile(game / "sce_module" / filename));
    }
    const auto libc = std::find_if(modules.begin(), modules.end(), [](const auto& m) { return m.first == "libc.prx"; });
    if (libc == modules.end()) {
        Fail("libc.prx is not a bundled module");
    }
    const bool init_env_ret = LibcInitEnvIsRet(libc->second);
    ImageBuilder builder;
    builder.MapEboot(main);
    const uint64_t eboot_size = builder.eboot_size;
    for (const auto& [file, module] : modules) {
        builder.LinkModule(file, module);
    }

    const ImportBindings imports = BindImports(builder);
    const std::vector<std::string>& names = imports.names;
    const std::vector<std::array<uint64_t, 3>>& bindings = imports.bindings;
    const std::vector<std::string>& unresolved = imports.unresolved;
    const std::array<uint64_t, 4> tls_values = MainTls(main, eboot_size);
    const ProgramHeader& procparam = RequireHeader(main, PT_SCE_PROCPARAM);

    std::string sfo;
    {
        const Bytes raw = ReadFile(game / "sce_sys" / "param.sfo");
        sfo.assign(raw.begin(), raw.end());
    }

    Bytes boot;
    boot.insert(boot.end(), {'C', 'F', 'B', 'B', 'O', 'O', 'T', '1'});
    for (const uint64_t value : {uint64_t(builder.image.size()), main.entry, uint64_t(builder.segments.size()),
                                 uint64_t(builder.relocs.size()), uint64_t(names.size()), uint64_t(init_env_ret),
                                 procparam.vaddr, tls_values[0], tls_values[1], tls_values[2], tls_values[3],
                                 uint64_t(builder.table.size())}) {
        Append(boot, value);
    }
    for (const ModuleEntry& t : builder.table) {
        for (const uint64_t value : {t.base, t.size, t.init, t.tls_address, t.tls_memsz, t.tls_filesz, t.tls_module}) {
            Append(boot, value);
        }
    }
    Append(boot, uint64_t(bindings.size()));
    for (const auto& binding : bindings) {
        Append(boot, binding);
    }
    for (const auto& segment : builder.segments) {
        Append(boot, segment);
    }
    for (const std::string& name : names) {
        if (name.size() >= 128) {
            Fail("import name too long");
        }
        std::array<char, 128> field{};
        std::memcpy(field.data(), name.data(), name.size());
        Append(boot, field);
    }
    for (const OutRelocation& r : builder.relocs) {
        Append(boot, r);
    }
    boot.insert(boot.end(), builder.image.begin(), builder.image.end());

    const ProgramHeader* sdk = FindHeader(main, PT_SCE_PROCPARAM);
    Json module_list = Json::Array();
    for (const ModuleEntry& t : builder.table) {
        module_list.Add(Json::Object()
                            .Add("file", Json::Str(t.file))
                            .Add("base", Json::Str(Hex(t.base)))
                            .Add("size", Json::Int(t.size))
                            .Add("init", Json::Str(Hex(t.init)))
                            .Add("tls_address", Json::Str(Hex(t.tls_address)))
                            .Add("tls_memsz", Json::Int(t.tls_memsz))
                            .Add("tls_filesz", Json::Int(t.tls_filesz))
                            .Add("tls_module", Json::Int(t.tls_module))
                            .Add("tls_relocations", Json::Int(t.tls_relocations))
                            .Add("exports", Json::Int(t.exports))
                            .Add("sha256", Json::Str(t.sha256)));
    }
    const std::string title_id = SfoString(sfo, "TITLE_ID"), app_ver = SfoString(sfo, "APP_VER");
    Json report = Json::Object();
    report.Add("title_id", title_id.empty() ? Json::Null() : Json::Str(title_id))
        .Add("app_ver", app_ver.empty() ? Json::Null() : Json::Str(app_ver))
        .Add("eboot_sha256", Json::Str(main.sha256))
        .Add("entry", Json::Str(Hex(main.entry)))
        .Add("image_bytes", Json::Int(builder.image.size()))
        .Add("eboot_image_bytes", Json::Int(eboot_size))
        .Add("sdk_version", Json::Str(Hex(sdk ? Read<uint64_t>(main.elf, sdk->offset + 16) : 0)))
        .Add("needed_modules", StringList(main.needed))
        .Add("init_env_is_ret", Json::Bool(init_env_ret))
        .Add("fs_loads_patched", Json::Int(uint64_t(builder.fs_patched)))
        .Add("modules", std::move(module_list))
        .Add("main_tls", Json::Object()
                             .Add("vaddr", Json::Int(tls_values[0]))
                             .Add("filesz", Json::Int(tls_values[1]))
                             .Add("memsz", Json::Int(tls_values[2]))
                             .Add("align", Json::Int(tls_values[3])))
        .Add("imports", Json::Int(names.size()))
        .Add("native_bindings", Json::Int(bindings.size()))
        .Add("unresolved", Json::Int(unresolved.size()))
        .Add("imports_by_library", CountByLibrary(names))
        .Add("unresolved_by_library", CountByLibrary(unresolved))
        .Add("unresolved_imports", StringList(unresolved))
        .Add("import_list", StringList(names));
    std::string json = report.Dump() + "\n";
    for (size_t at = json.find('\n'); at != std::string::npos; at = json.find('\n', at + 2)) {
        json.insert(at, 1, '\r'); // prepare_image.py writes the report in Windows text mode
    }

    std::error_code ec;
    std::filesystem::create_directories(out, ec);
    WriteFile(out / "boot.bin", boot.data(), boot.size());
    WriteFile(out / "image.json", json.data(), json.size());
}

std::string FailureText(const std::exception& error) {
    return dynamic_cast<const Failure*>(&error) ? error.what() : std::string("unexpected error: ") + error.what();
}

std::optional<Module> InspectModule(const Bytes& bytes, ExecutableLayout& layout) {
    try {
        return ReadModule(bytes, layout);
    } catch (const std::exception& error) {
        layout.error = FailureText(error);
        return std::nullopt;
    }
}

void LinkInspected(BootImageInspection& out, ImageBuilder& builder, const std::vector<std::optional<Module>>& parsed) {
    bool chained = true;
    for (size_t i = 0; i < parsed.size(); ++i) {
        LinkedModuleInfo info;
        info.file = kBundledModules[i];
        if (!chained) {
            info.error = "not linked: its base follows a module that did not link";
        } else if (!parsed[i]) {
            info.error = "not linked: " + out.modules[i].second.error;
            chained = false;
        } else {
            try {
                builder.LinkModule(info.file, *parsed[i]);
                const ModuleEntry& entry = builder.table.back();
                info.linked = true;
                info.base = entry.base;
                info.size = entry.size;
                info.exports = entry.exports;
                info.tls_relocations = entry.tls_relocations;
            } catch (const std::exception& error) {
                info.error = FailureText(error);
                chained = false;
            }
        }
        out.linked.push_back(std::move(info));
    }
}

} // namespace

std::string BuildBootImage(const std::filesystem::path& game, const std::filesystem::path& out) {
    try {
        Build(game, out);
        return {};
    } catch (const Failure& failure) {
        return failure.what();
    } catch (const std::exception& error) {
        return std::string("unexpected error: ") + error.what();
    }
}

std::optional<uint64_t> FileOffsetOf(const ExecutableLayout& layout, uint64_t vaddr) {
    for (size_t i = 0; i < layout.segments.size(); ++i) {
        const ProgramSegmentInfo& p = layout.segments[i];
        if ((p.type != PT_LOAD && p.type != PT_SCE_RELRO) || !Within(p.vaddr, p.filesz, vaddr, 1)) {
            continue;
        }
        for (const SelfSegmentInfo& s : layout.self_segments) {
            if ((s.flags & 0x800) && ((s.flags >> 20) & 4095) == i && s.size == p.filesz) {
                return s.offset + (vaddr - p.vaddr);
            }
        }
    }
    return std::nullopt;
}

BootImageInspection InspectBootImage(const std::vector<uint8_t>& eboot,
                                     const std::vector<std::optional<std::vector<uint8_t>>>& modules,
                                     uint64_t image_limit) {
    BootImageInspection out;
    out.image_limit = image_limit ? std::min(image_limit, kMaxImage) : kMaxImage;
    const std::optional<Module> main = InspectModule(eboot, out.eboot);

    std::vector<std::optional<Module>> parsed;
    for (size_t i = 0; i < std::size(kBundledModules); ++i) {
        ExecutableLayout layout;
        if (i < modules.size() && modules[i]) {
            parsed.push_back(InspectModule(*modules[i], layout));
        } else {
            layout.error = "absent";
            parsed.emplace_back();
        }
        out.modules.emplace_back(std::string("sce_module/") + kBundledModules[i], std::move(layout));
    }

    for (size_t i = 0; i < parsed.size(); ++i) {
        if (std::string_view(kBundledModules[i]) != "libc.prx") {
            continue;
        }
        if (!parsed[i]) {
            out.init_env.failure = "libc.prx " + out.modules[i].second.error;
            break;
        }
        out.init_env.evaluated = true;
        try {
            const InitEnvSite site = LocateInitEnv(*parsed[i]);
            out.init_env.found = site.found;
            out.init_env.in_code = site.in_code;
            out.init_env.is_ret = site.is_ret;
            out.init_env.address = site.address;
            out.init_env.size = site.size;
            out.init_env.matches = site.matches;
        } catch (const std::exception& error) {
            out.init_env.failure = FailureText(error);
        }
    }

    if (!main) {
        out.map_error = "eboot.bin cannot be read: " + out.eboot.error;
        return out;
    }
    ImageBuilder builder(out.image_limit, false);
    try {
        builder.MapEboot(*main);
        out.eboot_mapped = true;
        out.eboot_image_size = builder.eboot_size;
    } catch (const std::exception& error) {
        out.map_error = FailureText(error);
        return out;
    }
    LinkInspected(out, builder, parsed);
    out.image_size = builder.image.size();
    out.segments = builder.segments;
    out.relocations = builder.relocs.size();
    out.fs_loads = builder.fs_loads;

    const auto scan_locators = [&](const char* feature, const CfbLocator* locators, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            PatchLocatorScan scan{feature, locators[i].name};
            scan.matches = cfb_pattern_count(builder.image.data(), builder.eboot_size, locators[i].pattern,
                                             locators[i].count, 2, &scan.first);
            out.patch_locators.push_back(std::move(scan));
        }
    };
    size_t locator_count = 0;
    const CfbLocator* locators = cfb_resolution_locators(&locator_count);
    scan_locators("Render resolution", locators, locator_count);
    locators = cfb_skip_intro_locators(&locator_count);
    scan_locators("Skip Intro", locators, locator_count);
    locators = cfb_cutscene_borders_locators(&locator_count);
    scan_locators("Remove Cutscene Borders", locators, locator_count);
    locators = cfb_frame_timing_locators(&locator_count);
    scan_locators("Frame timing", locators, locator_count);
    locators = cfb_engine_locators(&locator_count);
    scan_locators("Engine probe", locators, locator_count);
    locators = cfb_timing_locators(&locator_count);
    scan_locators("Authored timing", locators, locator_count);
    locators = cfb_exit_game_locators(&locator_count);
    scan_locators("Exit Game", locators, locator_count);

    out.tcb_evaluated = true;
    for (const auto& [address, size, flags] : builder.segments) {
        if (!(flags & 1)) {
            continue;
        }
        const unsigned char* start = builder.image.data() + address;
        for (const unsigned char* at = start; (at = cfb_next_tcb_load(at, start + size)); at += sizeof(CFB_TCB_LOAD)) {
            out.tcb_loads.push_back(address + uint64_t(at - start));
        }
    }

    const bool all_linked = std::all_of(out.linked.begin(), out.linked.end(), [](const LinkedModuleInfo& m) { return m.linked; });
    if (!all_linked) {
        out.layout_error = "not checked: a bundled module did not link";
        return out;
    }
    const ImportBindings imports = BindImports(builder);
    out.imports_bound = true;
    out.imports = imports.names.size();
    out.bindings = imports.bindings.size();
    out.unresolved = imports.unresolved.size();
    out.imports_by_library = CountsByLibrary(imports.names);
    out.unresolved_by_library = CountsByLibrary(imports.unresolved);
    std::vector<bool> bound(builder.imported.size());
    for (const auto& binding : imports.bindings) {
        bound[binding[0]] = true;
    }
    for (size_t i = 0; i < builder.imported.size(); ++i) {
        const Identity& identity = builder.imported[i];
        out.import_list.push_back({imports.names[i], identity.nid, identity.library.name, identity.module.name,
                                   identity.library.version, identity.module.version, builder.imported_data[i], bound[i]});
    }
    try {
        const std::array<uint64_t, 4> tls = MainTls(*main, builder.eboot_size);
        RequireHeader(*main, PT_SCE_PROCPARAM);
        for (const std::string& name : imports.names) {
            if (name.size() >= 128) {
                Fail("import name too long");
            }
        }
        out.layout_error = LoaderLimitProblem(builder, imports, tls, main->entry);
    } catch (const std::exception& error) {
        out.layout_error = FailureText(error);
    }
    return out;
}

} // namespace cfb

extern "C" int cfb_build_boot_image(const char* app0, const char* out, char* error, size_t error_size) {
    const std::string failure = cfb::BuildBootImage(cfb::PathFromUtf8(app0), cfb::PathFromUtf8(out));
    if (error && error_size) {
        std::snprintf(error, error_size, "%s", failure.c_str());
    }
    return failure.empty() ? 0 : 1;
}
