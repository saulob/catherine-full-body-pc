// Focused tests of the runtime import registry used by the unsupported-build diagnostics: the production runtime and
// video core are linked, and only their lookups run (no runtime start, service thread, window or guest code). A
// synthetic game folder is diagnosed with that registry, as the loader wires it for the launcher.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "build_diagnostics.h"
#include "cfb_launcher.h"
#include "cfbgpu.h"
#include "utf8.h"
extern "C" {
#include "runtime.h"
}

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

int Provider(const char* name, int is_data) {
    cfbgpu_register_symbols();
    switch (runtime_import_provider(name, is_data)) {
    case RUNTIME_IMPORT_HOST: return CFB_IMPORT_HOST;
    case RUNTIME_IMPORT_VIDEO_CORE: return CFB_IMPORT_VIDEO_CORE;
    }
    return CFB_IMPORT_NONE;
}

template <typename T> void Put(Bytes& out, size_t at, T value) {
    if (out.size() < at + sizeof(T)) {
        out.resize(at + sizeof(T));
    }
    std::memcpy(out.data() + at, &value, sizeof(T));
}

struct Segment {
    uint32_t type, flags;
    uint64_t vaddr;
    Bytes data;
    uint64_t memsz;
};

// A SELF the boot image builder accepts, as in build_diagnostics_tests.cpp: code, data, dynamic table, dynlib data.
Bytes MakeModule(const std::vector<std::pair<std::string, uint8_t>>& symbols, const std::vector<std::pair<uint64_t, std::string>>& libs,
                 const std::vector<uint32_t>& imports, bool procparam, uint64_t code_size, uint8_t ret_at_0x40) {
    std::string strings(1, '\0');
    const auto string = [&](const std::string& text) {
        const uint64_t at = strings.size();
        strings += text;
        strings += '\0';
        return at;
    };
    Bytes symtab(24, 0);
    for (const auto& [name, section] : symbols) {
        const size_t at = symtab.size();
        Put<uint32_t>(symtab, at, uint32_t(string(name)));
        Put<uint8_t>(symtab, at + 4, uint8_t(1 << 4 | 2));
        Put<uint16_t>(symtab, at + 6, section);
        Put<uint64_t>(symtab, at + 8, section ? 0x40 : 0);
        Put<uint64_t>(symtab, at + 16, section ? 1 : 0);
    }
    Bytes relocs;
    for (size_t i = 0; i < imports.size(); ++i) {
        const size_t at = relocs.size();
        Put<uint64_t>(relocs, at, 0x4010 + i * 8);
        Put<uint64_t>(relocs, at + 8, uint64_t(imports[i]) << 32 | 7);
        Put<int64_t>(relocs, at + 16, 0);
    }
    std::vector<std::pair<uint64_t, uint64_t>> tags;
    uint64_t id = 0;
    for (const auto& [tag, name] : libs) {
        tags.emplace_back(tag, (id++ / 2) << 48 | uint64_t(1) << 32 | string(name));
    }
    Bytes blob(strings.begin(), strings.end());
    const uint64_t symbols_at = blob.size();
    blob.insert(blob.end(), symtab.begin(), symtab.end());
    const uint64_t relocs_at = blob.size();
    blob.insert(blob.end(), relocs.begin(), relocs.end());
    tags.insert(tags.end(), {{0x61000035, 0}, {0x61000037, strings.size()}, {0x61000039, symbols_at}, {0x6100003f, symtab.size()},
                             {0x61000029, relocs_at}, {0x6100002d, relocs.size()}, {0x6100002f, blob.size()}, {0x61000031, 0}});
    Bytes dynamic;
    for (const auto& [tag, value] : tags) {
        Put<uint64_t>(dynamic, dynamic.size(), tag);
        Put<uint64_t>(dynamic, dynamic.size(), value);
    }
    Put<uint64_t>(dynamic, dynamic.size(), 0);
    Put<uint64_t>(dynamic, dynamic.size(), 0);
    Bytes code(code_size, 0xcc);
    code[0x40] = ret_at_0x40;
    std::vector<Segment> segments{{1, 5, 0, code, code.size()}, {1, 6, 0x4000, Bytes(0x40, 0x11), 0x200},
                                  {2, 4, 0, dynamic, dynamic.size()}, {0x61000000, 4, 0, blob, blob.size()}};
    if (procparam) {
        segments.push_back({0x61000001, 4, 0x4100, Bytes(0x40, 0), 0x40});
    }
    const uint64_t base = 32 + segments.size() * 32, headers = base + 64;
    uint64_t at = (headers + 56 * segments.size() + 15) & ~uint64_t(15);
    Bytes file(at, 0);
    const uint8_t magic[4] = {'O', 0x15, '=', 0x1d};
    std::memcpy(file.data(), magic, 4);
    Put<uint16_t>(file, 24, uint16_t(segments.size()));
    const uint8_t ident[7] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    std::memcpy(file.data() + base, ident, sizeof(ident));
    Put<uint16_t>(file, base + 18, 62);
    Put<uint64_t>(file, base + 24, 0x10);
    Put<uint64_t>(file, base + 32, 64);
    Put<uint16_t>(file, base + 54, 56);
    Put<uint16_t>(file, base + 56, uint16_t(segments.size()));
    for (size_t i = 0; i < segments.size(); ++i) {
        const Segment& s = segments[i];
        const uint64_t ph = headers + i * 56;
        Put<uint32_t>(file, ph, s.type);
        Put<uint32_t>(file, ph + 4, s.flags);
        Put<uint64_t>(file, ph + 8, at);
        Put<uint64_t>(file, ph + 16, s.vaddr);
        Put<uint64_t>(file, ph + 32, s.data.size());
        Put<uint64_t>(file, ph + 40, s.memsz);
        Put<uint64_t>(file, 32 + i * 32, 0x800 | (uint64_t(i) << 20));
        Put<uint64_t>(file, 32 + i * 32 + 8, at);
        Put<uint64_t>(file, 32 + i * 32 + 16, s.data.size());
        Put<uint64_t>(file, 32 + i * 32 + 24, s.data.size());
        file.resize(at + s.data.size());
        std::memcpy(file.data() + at, s.data.data(), s.data.size());
        at = (at + s.data.size() + 15) & ~uint64_t(15);
        file.resize(at, 0);
    }
    return file;
}

void Write(const fs::path& path, const Bytes& data) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}

bool Has(const std::vector<std::string>& lines, const std::string& text) {
    for (const std::string& line : lines) {
        if (line.find(text) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void TestLookups() {
    // The gate the game uses is unchanged: the runtime was never started, so it resolves nothing.
    CHECK(runtime_resolve("bzQExy189ZI#libc", 0) == 0);
    CHECK(runtime_import_provider("bzQExy189ZI#libc", 0) == RUNTIME_IMPORT_HOST);
    CHECK(runtime_import_provider("aI+OeCz8xrQ#libkernel", 0) == RUNTIME_IMPORT_HOST);
    CHECK(runtime_import_provider("aI+OeCz8xrQ#libScePosix", 0) == RUNTIME_IMPORT_HOST);
    CHECK(runtime_import_provider("f7uOxY9mM1U#libkernel", 1) == RUNTIME_IMPORT_HOST);
    CHECK(runtime_import_provider("ZZZZZZZZZZZ#libSceNothing", 0) == RUNTIME_IMPORT_NONE);
    CHECK(runtime_import_provider("ZZZZZZZZZZZ#libSceNothing", 1) == RUNTIME_IMPORT_NONE);
    CHECK(runtime_import_provider("b0xyllnVY-I#libSceGnmDriver", 0) == RUNTIME_IMPORT_NONE);
    cfbgpu_register_symbols();
    const unsigned registered = cfbgpu_symbol_count();
    CHECK(registered > 0);
    cfbgpu_register_symbols();
    CHECK(cfbgpu_symbol_count() == registered);
    CHECK(runtime_import_provider("b0xyllnVY-I#libSceGnmDriver", 0) == RUNTIME_IMPORT_VIDEO_CORE);
    CHECK(runtime_import_provider("b0xyllnVY-I#libSceGnmDriver", 1) == RUNTIME_IMPORT_NONE);
    CHECK(std::string(runtime_import_symbol("bzQExy189ZI#libc")) == "_init_env");
    CHECK(std::string(runtime_import_symbol("aI+OeCz8xrQ#libScePosix")) == "scePthreadSelf");
    CHECK(runtime_import_symbol("ZZZZZZZZZZZ#libSceNothing") == nullptr);
    CHECK(std::string(runtime_import_name("ZZZZZZZZZZZ#libSceNothing")).find("not resolved") != std::string::npos);
}

void TestDiagnosticsWithRegistry() {
    const fs::path root = fs::temp_directory_path() / "cfb-import-registry-tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    const auto sfo = [] {
        const std::vector<std::pair<std::string, std::string>> values = {
            {"TITLE", "Catherine: Full Body"}, {"TITLE_ID", "CUSA14836"},
            {"CONTENT_ID", "UP2611-CUSA14836_00-CATHERINEFBUS009"}, {"CATEGORY", "gd"}, {"APP_VER", "01.05"}, {"VERSION", "01.00"}};
        std::string keys, data;
        std::vector<uint32_t> entries;
        for (const auto& [key, value] : values) {
            entries.insert(entries.end(), {uint32_t(keys.size()) | 0x0204u << 16, uint32_t(value.size() + 1),
                                           uint32_t(value.size() + 1), uint32_t(data.size())});
            keys += key + '\0';
            data += value + '\0';
        }
        const uint32_t key_table = 20 + uint32_t(values.size()) * 16, data_table = key_table + uint32_t(keys.size()) + 4;
        Bytes out(data_table + data.size() + 4, 0);
        std::memcpy(out.data(), "\0PSF", 4);
        Put<uint32_t>(out, 8, key_table);
        Put<uint32_t>(out, 12, data_table);
        Put<uint32_t>(out, 16, uint32_t(values.size()));
        for (size_t i = 0; i < entries.size(); ++i) {
            Put<uint32_t>(out, 20 + i * 4, entries[i]);
        }
        std::memcpy(out.data() + key_table, keys.data(), keys.size());
        std::memcpy(out.data() + data_table, data.data(), data.size());
        return out;
    }();
    // libc exports _init_env (a bare RET); the eboot imports a host runtime function, a video core function and a
    // function no host provides.
    Write(root / "game" / "sce_sys" / "param.sfo", sfo);
    Write(root / "game" / "sce_module" / "libc.prx",
          MakeModule({{"bzQExy189ZI#A#A", 1}}, {{0x61000013, "libc"}, {0x6100000d, "libc"}}, {}, false, 0x200, 0xc3));
    Write(root / "game" / "sce_module" / "libSceFios2.prx",
          MakeModule({{"f1os2Exprt0#A#A", 1}}, {{0x61000013, "libSceFios2"}, {0x6100000d, "libSceFios2"}}, {}, false, 0x100, 0xcc));
    Write(root / "game" / "eboot.bin",
          MakeModule({{"aI+OeCz8xrQ#A#A", 0}, {"b0xyllnVY-I#B#B", 0}, {"ZZZZZZZZZZZ#C#C", 0}},
                     {{0x61000013, "libkernel"}, {0x6100000d, "libkernel"}, {0x61000013, "libSceGnmDriver"},
                      {0x6100000d, "libSceGnmDriver"}, {0x61000013, "libSceNothing"}, {0x6100000d, "libSceNothing"}},
                     {1, 2, 3}, true, 0x1000, 0xcc));
    Write(root / "game" / "data" / "Puzzle.cpk", Bytes(16, 0));

    cfb_set_import_registry(Provider, runtime_import_symbol);
    const std::unique_ptr<GameSource> source = OpenFolderSource(root / "game");
    const UnsupportedBuildReport report = DiagnoseUnsupportedBuild(*source, std::string(sfo.begin(), sfo.end()));
    CHECK(report.Reported());
    CHECK(Has(report.lines, "registry: the runtime's runtime_import_provider"));
    CHECK(Has(report.lines, "imports: 3 total; 0 bound to the bundled modules; 1 implemented by the host runtime; 1 "
                            "registered by the video core; 1 NOT IMPLEMENTED"));
    CHECK(Has(report.lines, "compared with the supported build's imports (src/import_names.inc): 2 shared, 1 new (1 of them "
                            "not implemented)"));
    CHECK(Has(report.lines, "    libSceNothing v1, module libSceNothing v1, NID ZZZZZZZZZZZ, function, symbol unknown, NEW"));
    CHECK(Has(report.lines, "runtime imports: 3 total, 0 bound to the bundled modules, 1 host runtime, 1 video core, 1 NOT "
                            "IMPLEMENTED (1 new to this build)"));
    CHECK(Has(report.lines, "the host runtime lacks 1 imports: ZZZZZZZZZZZ#libSceNothing"));
    CHECK(Has(report.lines, "Runtime import coverage: partially mapped"));
    CHECK(report.lines.back() == kDiagnosticsEnd);
    cfb_set_import_registry(nullptr, nullptr);
    fs::remove_all(root, ec);
}

} // namespace

int main() {
    TestLookups();
    TestDiagnosticsWithRegistry();
    std::printf("import registry tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
