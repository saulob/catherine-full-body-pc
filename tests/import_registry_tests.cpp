// Focused tests of the runtime import registry used by the unsupported-build diagnostics: the production runtime and
// video core are linked, and only their lookups run (no runtime start, service thread, window or guest code). A
// synthetic game folder is diagnosed with that registry, as the loader wires it for the launcher. The production
// MsgDialog exports are also called as the game calls them; --export-msg-dialog <image> locates the start-up
// check in an executable image and prints the answers for tests/unicorn_msg_dialog.py.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "build_diagnostics.h"
#include "cfb_launcher.h"
#include "cfbgpu.h"
#include "msg_dialog.h"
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
    const fs::path root = fs::temp_directory_path() / ("cfb-import-registry-tests-" + std::to_string(std::random_device()()));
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

typedef int32_t (ABI* DialogCall)(void);
typedef int32_t (ABI* DialogOpen)(const unsigned char*);
typedef int32_t (ABI* DialogResult)(unsigned char*);
struct MsgDialogApi {
    DialogCall init, update, term, close;
    DialogOpen open;
    DialogResult result;
};

bool ResolveMsgDialog(MsgDialogApi& api) {
    const auto get = [](const char* nid) { return runtime_services_resolve((std::string(nid) + "#libSceMsgDialog").c_str()); };
    api.init = reinterpret_cast<DialogCall>(get("lDqxaY1UbEo"));
    api.update = reinterpret_cast<DialogCall>(get("6fIC3XKt2k0"));
    api.term = reinterpret_cast<DialogCall>(get("ePw-kqZmelo"));
    api.close = reinterpret_cast<DialogCall>(get("HTrcDKlFKuM"));
    api.open = reinterpret_cast<DialogOpen>(get("b06Hh0DPEaE"));
    api.result = reinterpret_cast<DialogResult>(get("Lr8ovHH9l6A"));
    return api.init && api.update && api.term && api.close && api.open && api.result;
}

// SceMsgDialogParam with a user message (mode 1) or progress bar (mode 2): the pointer for the mode, then its type and
// text.
struct DialogParam {
    alignas(8) unsigned char param[0x88] = {};
    alignas(8) unsigned char detail[24] = {};
    DialogParam(uint32_t mode, uint32_t type, const char* text) {
        const unsigned char* at = detail;
        std::memcpy(param + CFB_MSG_DIALOG_PARAM_MODE, &mode, 4);
        std::memcpy(param + CFB_MSG_DIALOG_PARAM_USER + 8 * (mode - 1), &at, 8);
        std::memcpy(detail, &type, 4);
        std::memcpy(detail + 8, &text, 8);
    }
};

const char kSignInText[] = "You must be signed in to PlayStation\xae Network.\nAttempt to connect to the network?";
const char kOverwriteText[] = "There is existing data. Okay to overwrite?";
const uint32_t kTypes[] = {CFB_MSG_DIALOG_TYPE_OK, CFB_MSG_DIALOG_TYPE_YESNO, CFB_MSG_DIALOG_TYPE_NONE, CFB_MSG_DIALOG_TYPE_OK_CANCEL,
                           CFB_MSG_DIALOG_TYPE_YESNO_FOCUS_NO, CFB_MSG_DIALOG_TYPE_OK_CANCEL_FOCUS_CANCEL, CFB_MSG_DIALOG_TYPE_TWO_BUTTONS};
constexpr uint32_t kMessageCount = 16;

// The game's result reader (USA 1.00 +0x6ecd0) takes the button only when the result is 0, else it is a cancel.
uint32_t GameButton(const unsigned char* out) {
    uint32_t result, button;
    std::memcpy(&result, out + 4, 4);
    std::memcpy(&button, out + 8, 4);
    return result ? 0 : button;
}

uint32_t Word(const unsigned char* out, size_t at) {
    uint32_t value;
    std::memcpy(&value, out + at, 4);
    return value;
}

bool Asks(uint32_t type) { return type != CFB_MSG_DIALOG_TYPE_OK && type != CFB_MSG_DIALOG_TYPE_NONE; }

// The game's NetworkMessage data: a 16-byte header, 8-byte entries (id, text offset), then the texts.
struct MessageTable {
    Bytes bin;
    MessageTable() : bin(0x10 + 8 * kMessageCount + 0x30 * kMessageCount, 0) {
        const uint32_t version = 1, count = kMessageCount;
        std::memcpy(bin.data(), &version, 4);
        std::memcpy(bin.data() + 4, &count, 4);
        for (uint32_t i = 0; i < kMessageCount; ++i) {
            const uint32_t offset = 0x10 + 8 * kMessageCount + 0x30 * i;
            std::memcpy(bin.data() + 0x10 + 8 * i, &i, 4);
            std::memcpy(bin.data() + 0x10 + 8 * i + 4, &offset, 4);
            std::snprintf(reinterpret_cast<char*>(bin.data()) + offset, 0x30, "NetworkMessage %u", i);
        }
    }
    const char* Text(uint32_t index) const {
        uint32_t offset;
        std::memcpy(&offset, bin.data() + 0x10 + 8 * index + 4, 4);
        return reinterpret_cast<const char*>(bin.data()) + offset;
    }
    // The table object as the game keeps it: the data pointer at +8, the entry size at +0x14.
    void Install(Bytes& image, uint32_t table_rva) const {
        const unsigned char* data = bin.data();
        const int32_t stride = 8;
        std::memcpy(image.data() + table_rva + 8, &data, 8);
        std::memcpy(image.data() + table_rva + 0x14, &stride, 4);
    }
};

// Instructions as the executable has them: the pattern's bytes, wildcards zero, then the operands the locator follows.
void Place(Bytes& image, size_t at, const short* pattern, size_t count) {
    for (size_t i = 0; i < count; ++i) image[at + i] = pattern[i] == CFB_ANY ? 0 : uint8_t(pattern[i]);
}

void Rel32(Bytes& image, size_t instruction, size_t length, size_t target) {
    const int32_t disp = int32_t(int64_t(target) - int64_t(instruction + length));
    std::memcpy(image.data() + instruction + length - 4, &disp, 4);
}

struct CodeLayout {
    size_t machine = 0x100, handler = 0x400, namer = 0x700, state = 0x2000, jump = 0x2100, table = 0x2200;
    uint32_t ask = 9;
    size_t size = 0x3000;
};

Bytes MakeCode(const CodeLayout& layout) {
    Bytes image(layout.size, 0x90);
    Place(image, layout.machine, cfb_msg_dialog_machine, CFB_MSG_DIALOG_N(cfb_msg_dialog_machine));
    Rel32(image, layout.machine + CFB_MSG_DIALOG_MACHINE_STATE_LEA, 7, layout.state);
    Rel32(image, layout.machine + CFB_MSG_DIALOG_MACHINE_JUMP_LEA, 7, layout.jump);
    Place(image, layout.handler, cfb_msg_dialog_handler, CFB_MSG_DIALOG_N(cfb_msg_dialog_handler));
    Rel32(image, layout.handler + CFB_MSG_DIALOG_HANDLER_CALL, 5, layout.namer);
    Place(image, layout.namer, cfb_msg_dialog_namer, CFB_MSG_DIALOG_N(cfb_msg_dialog_namer));
    Rel32(image, layout.namer + CFB_MSG_DIALOG_NAMER_TABLE, 7, layout.table);
    for (uint32_t i = 0; i < CFB_MSG_DIALOG_STATES; ++i) {
        const int32_t entry = int32_t((i == layout.ask ? layout.handler : layout.machine) - layout.jump);
        std::memcpy(image.data() + layout.jump + 4 * i, &entry, 4);
    }
    return image;
}

bool Locate(const Bytes& image, CfbMsgDialogFlow& flow, std::string& error) {
    char text[160] = "";
    const bool ok = cfb_msg_dialog_locate(image.data(), image.size(), &flow, text, sizeof(text)) != 0;
    error = text;
    return ok;
}

bool Fails(const Bytes& image, const char* why) {
    CfbMsgDialogFlow flow{0xdead, 0xbeef, 77};
    std::string error;
    const bool refused = !Locate(image, flow, error) && error.find(why) != std::string::npos;
    return refused && flow.state_rva == 0xdead && flow.table_rva == 0xbeef && flow.ask == 77;
}

void TestMsgDialogLocator() {
    const CodeLayout layout;
    CfbMsgDialogFlow flow{};
    std::string error;
    Bytes image = MakeCode(layout);
    CHECK(Locate(image, flow, error));
    CHECK(flow.state_rva == layout.state && flow.table_rva == layout.table && flow.ask == layout.ask);

    CodeLayout other = layout;
    other.ask = 3;
    other.state = 0x2400;
    other.table = 0x2800;
    CHECK(Locate(MakeCode(other), flow, error) && flow.state_rva == 0x2400 && flow.table_rva == 0x2800 && flow.ask == 3);

    Bytes broken = image;
    broken[layout.machine + 3] ^= 1;
    CHECK(Fails(broken, "network state machine was not found"));
    broken = image;
    broken[layout.handler + 8] = 7;
    CHECK(Fails(broken, "message 8 handler was not found"));
    broken = image;
    Place(broken, 0x1800, cfb_msg_dialog_handler, CFB_MSG_DIALOG_N(cfb_msg_dialog_handler));
    CHECK(Fails(broken, "message 8 handler is ambiguous"));
    broken = image;
    Place(broken, 0x1800, cfb_msg_dialog_machine, CFB_MSG_DIALOG_N(cfb_msg_dialog_machine));
    CHECK(Fails(broken, "network state machine is ambiguous"));

    CodeLayout far_away = layout;
    far_away.handler = 0x1800;
    CHECK(Fails(MakeCode(far_away), "outside the state machine"));

    broken = image;
    const int32_t to_machine = int32_t(layout.machine - layout.jump);
    std::memcpy(broken.data() + layout.jump + 4 * layout.ask, &to_machine, 4);
    CHECK(Fails(broken, "exactly one state"));
    broken = image;
    const int32_t to_handler = int32_t(layout.handler - layout.jump);
    std::memcpy(broken.data() + layout.jump + 4 * 2, &to_handler, 4);
    CHECK(Fails(broken, "exactly one state"));

    broken = image;
    broken[layout.namer + 4] = 0x54;
    CHECK(Fails(broken, "does not call the message lookup"));

    broken = image;
    broken.resize(0x600);
    CHECK(Fails(broken, "was not found") || Fails(broken, "outside"));
    CHECK(!cfb_msg_dialog_locate(nullptr, 0, &flow, nullptr, 0));
    CHECK(!cfb_msg_dialog_locate(image.data(), image.size(), nullptr, nullptr, 0));
}

// Opens one user message of `type` with `text`; the button the game reads.
bool Ask(MsgDialogApi& api, uint32_t type, const char* text, unsigned char* out) {
    const DialogParam param(CFB_MSG_DIALOG_MODE_USER, type, text);
    std::memset(out, 0xee, 44);
    const bool ok = api.init() == 0 && api.open(param.param) == 0 && api.update() == 3 && api.result(out) == 0;
    return api.term() == 0 && ok;
}

void SetState(Bytes& image, const CfbMsgDialogFlow& flow, uint32_t state) {
    std::memcpy(image.data() + flow.state_rva, &state, 4);
}

void TestMsgDialog() {
    MsgDialogApi api{};
    CHECK(ResolveMsgDialog(api));
    if (!api.init || !api.update || !api.term || !api.close || !api.open || !api.result) return;
    TestMsgDialogLocator();

    const CodeLayout layout;
    Bytes image = MakeCode(layout);
    const MessageTable table;
    table.Install(image, layout.table);
    CfbMsgDialogFlow flow{};
    std::string error;
    CHECK(Locate(image, flow, error));
    runtime_msg_dialog_configure(image.data(), image.size());
    unsigned char out[44];

    // The game's sequence: message 6 (state 5/6) is refused, message 8 (state ask) accepted, with the verified layout.
    SetState(image, flow, 6);
    CHECK(Ask(api, CFB_MSG_DIALOG_TYPE_YESNO, table.Text(6), out));
    CHECK(Word(out, 0) == CFB_MSG_DIALOG_MODE_USER && Word(out, 4) == 0);
    CHECK(Word(out, 8) == CFB_MSG_DIALOG_BUTTON_NO && GameButton(out) == CFB_MSG_DIALOG_BUTTON_NO);
    SetState(image, flow, flow.ask);
    CHECK(Ask(api, CFB_MSG_DIALOG_TYPE_YESNO, table.Text(CFB_MSG_DIALOG_CONTINUE_MESSAGE), out));
    CHECK(Word(out, 0) == CFB_MSG_DIALOG_MODE_USER && Word(out, 4) == 0);
    CHECK(Word(out, 8) == CFB_MSG_DIALOG_BUTTON_OK && GameButton(out) == CFB_MSG_DIALOG_BUTTON_OK);

    // YES needs the state, the button type and the table's own message 8; every other combination is refused, and
    // information still gets OK. Another message, a copy of message 8's words, or no text is not message 8.
    const std::string copy = table.Text(CFB_MSG_DIALOG_CONTINUE_MESSAGE);
    const char* texts[] = {table.Text(CFB_MSG_DIALOG_CONTINUE_MESSAGE), table.Text(6), table.Text(12), table.Text(0),
                           kOverwriteText, kSignInText, copy.c_str(), nullptr};
    for (uint32_t state : {0u, 1u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 14u, 15u, 0xffffffffu})
        for (const char* text : texts)
            for (uint32_t type : kTypes) {
                SetState(image, flow, state);
                CHECK(Ask(api, type, text, out));
                const bool yes = state == flow.ask && text == texts[0] && Asks(type);
                CHECK(Word(out, 8) == (Asks(type) ? (yes ? CFB_MSG_DIALOG_BUTTON_OK : CFB_MSG_DIALOG_BUTTON_NO) : CFB_MSG_DIALOG_BUTTON_OK));
            }

    // The message table not loaded (data pointer 0) identifies nothing.
    Bytes unloaded = image;
    std::memset(unloaded.data() + layout.table + 8, 0, 8);
    runtime_msg_dialog_set_flow(&flow, unloaded.data());
    SetState(unloaded, flow, flow.ask);
    CHECK(Ask(api, CFB_MSG_DIALOG_TYPE_YESNO, table.Text(CFB_MSG_DIALOG_CONTINUE_MESSAGE), out));
    CHECK(Word(out, 8) == CFB_MSG_DIALOG_BUTTON_NO);

    // An executable whose network check cannot be located uniquely refuses even the start-up question.
    Bytes unverified = image;
    unverified[layout.handler + 8] = 7;
    runtime_msg_dialog_configure(unverified.data(), unverified.size());
    SetState(unverified, flow, flow.ask);
    CHECK(Ask(api, CFB_MSG_DIALOG_TYPE_YESNO, table.Text(CFB_MSG_DIALOG_CONTINUE_MESSAGE), out));
    CHECK(Word(out, 8) == CFB_MSG_DIALOG_BUTTON_NO);
    runtime_msg_dialog_configure(nullptr, 0);
    CHECK(Ask(api, CFB_MSG_DIALOG_TYPE_YESNO, table.Text(CFB_MSG_DIALOG_CONTINUE_MESSAGE), out));
    CHECK(Word(out, 8) == CFB_MSG_DIALOG_BUTTON_NO);
    runtime_msg_dialog_configure(image.data(), image.size());

    // The earlier layout (result 1, no button) read as a cancel, which looped the sign-in questions forever.
    unsigned char legacy[44] = {};
    const uint32_t legacy_values[2] = {0, CFB_MSG_DIALOG_BUTTON_OK};
    std::memcpy(legacy, legacy_values, sizeof(legacy_values));
    CHECK(GameButton(legacy) == 0);

    // A progress bar runs until the game closes it.
    const DialogParam progress(CFB_MSG_DIALOG_MODE_PROGRESS, 0, "Saving...");
    CHECK(api.init() == 0);
    CHECK(api.open(progress.param) == 0);
    CHECK(api.update() == 2);
    CHECK(api.result(out) == int32_t(0x80B80005));
    CHECK(api.close() == 0);
    CHECK(api.update() == 3);
    CHECK(api.result(out) == 0);
    CHECK(Word(out, 0) == CFB_MSG_DIALOG_MODE_PROGRESS && Word(out, 4) == 0);
    CHECK(api.term() == 0);

    const DialogParam yes_no(CFB_MSG_DIALOG_MODE_USER, CFB_MSG_DIALOG_TYPE_YESNO, kSignInText);
    CHECK(api.open(yes_no.param) == int32_t(0x80B80003));
    CHECK(api.init() == 0);
    CHECK(api.open(nullptr) == int32_t(0x80B8000D));
    CHECK(api.term() == 0);

    char line[200];
    cfb_msg_dialog_describe(yes_no.param, line, sizeof(line));
    CHECK(std::string(line).rfind("user message, buttons YES/NO, \"You must be signed in", 0) == 0);
    CHECK(std::string(line).find('\n') == std::string::npos);
    alignas(8) unsigned char system[0x88] = {};
    alignas(8) const uint32_t system_type[2] = {4, 0};
    const void* system_at = system_type;
    const uint32_t system_mode = CFB_MSG_DIALOG_MODE_SYSTEM;
    std::memcpy(system + CFB_MSG_DIALOG_PARAM_MODE, &system_mode, 4);
    std::memcpy(system + CFB_MSG_DIALOG_PARAM_SYSTEM, &system_at, 8);
    cfb_msg_dialog_describe(system, line, sizeof(line));
    CHECK(std::string(line) == "system message 4");

    // Session 073 alternated two dialogs 875 times: each is logged once, then counted at 10 and 100.
    CfbDialogRepeats repeats{};
    int logged = 0;
    for (int i = 0; i < 875; ++i) logged += cfb_dialog_count_reported(cfb_dialog_repeat(&repeats, i % 2 ? "message 8" : "message 6"));
    CHECK(logged == 6);
    CHECK(cfb_dialog_count_reported(1) && cfb_dialog_count_reported(1000) && !cfb_dialog_count_reported(2) &&
          !cfb_dialog_count_reported(20) && !cfb_dialog_count_reported(110));
}

// The production locator and answers for tests/unicorn_msg_dialog.py, on the executable image (laid out by RVA) in `path`:
// the flow it locates, then the answer to every button type, state and message identity, from the real MsgDialog exports.
int ExportMsgDialog(const char* path) {
    std::ifstream file(path, std::ios::binary);
    Bytes image((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    MsgDialogApi api{};
    if (image.empty() || !ResolveMsgDialog(api)) return 1;
    CfbMsgDialogFlow flow{};
    std::string error;
    const bool located = Locate(image, flow, error);
    runtime_msg_dialog_configure(image.data(), image.size());
    if (located)
        std::printf("msg-dialog-flow %x %x %u\n", flow.state_rva, flow.table_rva, flow.ask);
    else
        std::printf("msg-dialog-flow none %s\n", error.c_str());
    const MessageTable table;
    if (located) table.Install(image, flow.table_rva);
    const std::string other = "NetworkMessage 8";
    for (uint32_t type : kTypes)
        for (int in_state = 0; in_state < 2; ++in_state)
            for (int is_message = 0; is_message < 2; ++is_message) {
                unsigned char out[CFB_MSG_DIALOG_RESULT_BYTES + 32] = {};
                if (located) SetState(image, flow, in_state ? flow.ask : 0);
                const char* text = is_message ? table.Text(CFB_MSG_DIALOG_CONTINUE_MESSAGE) : other.c_str();
                if (!Ask(api, type, text, out)) return 1;
                std::printf("msg-dialog-answer %d %u %d %d ", located ? 1 : 0, type, in_state, is_message);
                for (int i = 0; i < CFB_MSG_DIALOG_RESULT_BYTES; ++i) std::printf("%02x", out[i]);
                std::printf("\n");
            }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && !std::strcmp(argv[1], "--export-msg-dialog")) return ExportMsgDialog(argv[2]);
    TestLookups();
    TestDiagnosticsWithRegistry();
    TestMsgDialog();
    std::printf("import registry tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
