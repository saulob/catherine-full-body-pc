// No Clothes (src/no_clothes.c, launcher/no_clothes_models.cpp): the geometry reader slot on a synthetic image of the
// supported executable's sites and, when present, the real boot image; the identified parts and Online Play; the
// launcher setting and the model overlay wiring. Synthetic data only, in an isolated temporary folder.
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#define _getpid getpid
#endif

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "cfb_launcher.h"
#include "game_patch.h"
#include "game_profile.h"
#include "no_clothes.h"
#include "no_clothes_models.h"
#include "no_clothes_movie.h"
#include "prompt_archive.h"
#include "settings.h"

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL line %d: %s\n", line, what);
    }
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

constexpr char kBuild[] = "CUSA14836-1.00";
using Image = std::vector<uint8_t>;

constexpr uint8_t kSetVisible[] = {0x8b, 0x47, 0x20, 0x89, 0xc1, 0x83, 0xe0, 0xdf, 0x83, 0xc9, 0x20,
                                   0x40, 0x84, 0xf6, 0x0f, 0x44, 0xc1, 0x89, 0x47, 0x20, 0xc3};
constexpr uint8_t kReadPrologue[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53};
constexpr uint8_t kMaterialStore[] = {0x49, 0x89, 0x5c, 0x24, 0x60, 0x48, 0x81, 0xc3, 0xd8, 0x00, 0x00, 0x00, 0x48,
                                      0x89, 0xdf, 0xe8, 0x11, 0x22, 0x33, 0x44, 0x41, 0x80, 0x4c, 0x24, 0x20, 0x02};
constexpr uint8_t kAuthoredHidden[] = {0x41, 0x80, 0x4c, 0x24, 0x20, 0x20};
constexpr uint8_t kCloneHidden[] = {0x41, 0x8b, 0x46, 0x20, 0xa8, 0x20, 0x0f, 0x84,
                                    0x10, 0x00, 0x00, 0x00, 0x80, 0x4b, 0x20, 0x20};
constexpr uint8_t kCounts[] = {0x44, 0x89, 0x7b, 0x30, 0x44, 0x89, 0x73, 0x48, 0x44, 0x89, 0x63, 0x34};
constexpr uint8_t kMaterialName[] = {0x49, 0x8b, 0x3c, 0xdc, 0x4c, 0x89, 0xf6, 0x44, 0x89,
                                     0xea, 0x48, 0x81, 0xc7, 0x90, 0x00, 0x00, 0x00};
constexpr uint8_t kStringText[] = {0x48, 0x89, 0xf8, 0x48, 0x8b, 0x78, 0x08};
constexpr char kTypeName[] = "geometry";

template <size_t N>
void Put(Image& image, uint32_t offset, const uint8_t (&bytes)[N]) {
    std::memcpy(image.data() + offset, bytes, N);
}

void Put64(Image& image, uint64_t offset, uint64_t value) { std::memcpy(image.data() + offset, &value, 8); }

uint64_t Get64(const Image& image, uint64_t offset) {
    uint64_t value = 0;
    std::memcpy(&value, image.data() + offset, 8);
    return value;
}

// The supported executable's sites, relocated as the loader leaves them.
Image Synthetic(const CfbNoClothesSites& s) {
    Image image(s.table + 0x100, 0xcc);
    Put(image, s.set_visible, kSetVisible);
    Put(image, s.read, kReadPrologue);
    Put(image, s.material_store, kMaterialStore);
    Put(image, s.authored_hidden, kAuthoredHidden);
    Put(image, s.clone_hidden, kCloneHidden);
    Put(image, s.counts, kCounts);
    Put(image, s.material_name, kMaterialName);
    Put(image, s.string_text, kStringText);
    std::memcpy(image.data() + s.type_name, kTypeName, sizeof(kTypeName));
    const uint64_t base = reinterpret_cast<uintptr_t>(image.data());
    Put64(image, s.table, base + s.type_name);
    Put64(image, s.table + 0x38, base + s.read);
    return image;
}

// The guest's reader: returns the geometry it was given, as the game's returns the one it built.
int g_reads = 0;
CFB_GUEST_ABI void* FakeRead(void* reader) {
    ++g_reads;
    return reader;
}

// A geometry object as the game's reader leaves it: type, flags, attributes, vertex count and material.
struct Geometry {
    alignas(16) uint8_t bytes[0x1a0] = {};
    alignas(16) uint8_t material[0x100] = {};
    std::string name;

    Geometry(const char* material_name, uint32_t vertices, uint32_t attributes, uint32_t flags = 0x2) : name(material_name) {
        const uint32_t type = 4;
        std::memcpy(bytes, &type, 4);
        std::memcpy(bytes + 0x20, &flags, 4);
        std::memcpy(bytes + 0x30, &attributes, 4);
        std::memcpy(bytes + 0x34, &vertices, 4);
        uint8_t* m = material;
        std::memcpy(bytes + 0x60, &m, sizeof(m));
        const char* text = name.c_str();
        std::memcpy(material + 0x98, &text, sizeof(text));
    }
    uint32_t Flags() const {
        uint32_t flags = 0;
        std::memcpy(&flags, bytes + 0x20, 4);
        return flags;
    }
};

void TestSites() {
    const CfbNoClothesSites* sites = cfb_no_clothes_sites(kBuild);
    CHECK(sites != nullptr);
    for (const cfb::GameBuild& build : cfb::SupportedBuilds()) {
        CHECK(std::string(cfb::ExecutableFamily(build)) == kBuild);
        CHECK(cfb_no_clothes_sites(cfb::ExecutableFamily(build)) == sites);
    }
    for (const char* other : {"CUSA15036-1.00", "CUSA15036-1.01", "", "unknown"}) CHECK(cfb_no_clothes_sites(other) == nullptr);
    CHECK(cfb_no_clothes_sites(nullptr) == nullptr);
    size_t count = 0;
    const CfbLocator* locators = cfb_no_clothes_locators(&count);
    CHECK(locators && count == 3);
    if (!sites) return;
    const Image image = Synthetic(*sites);
    const uint32_t expected[] = {sites->set_visible, sites->material_store, sites->clone_hidden};
    for (size_t i = 0; i < count && i < 3; ++i) {
        CHECK(cfb_pattern_at(image.data(), image.size(), expected[i], locators[i].pattern, locators[i].count));
    }
}

void TestIdentify() {
    size_t count = 0;
    const CfbNoClothesPart* parts = cfb_no_clothes_parts(&count);
    CHECK(count == 54);
    for (size_t i = 0; i < count; ++i) {
        CHECK(cfb_no_clothes_identify(parts[i].material, parts[i].vertices, parts[i].attributes) == int(i));
        CHECK(parts[i].model && std::strlen(parts[i].model) > 0);
    }
    struct PartCheck { const char* material; uint32_t vertices; int index; };
    static const PartCheck checks[] = {
        {"pant", 344, 0}, {"pant2", 171, 1}, {"pant", 603, 2}, {"pant ura", 622, 3}, {"houtai", 172, 4},
        {"vinc_body_line", 3175, 5}, {"vinc_body_line_1", 171, 6},
        {"vinc_s_line_1_1_1", 11519, 7}, {"vinc_s_line_1_1_1", 11398, 8}, {"40_bra", 1257, 9},
        {"40_body_o", 6920, 10}, {"epron", 771, 11}, {"body_red", 1075, 12}, {"body_40_outline", 7355, 13},
        {"body_a", 294, 14}, {"body_b", 280, 15}, {"body_a:1", 294, 16}, {"body_b:1", 280, 17},
        {"orlando_hat_outline", 574, 18}, {"rin_body_40", 2466, 19}, {"rin_enamel_40", 526, 20},
        {"rin_body40_outline", 7613, 21}, {"vinc_body_line_1", 3346, 22}, {"rin_body", 2938, 23},
        {"rin_enamel", 800, 24}, {"rin_body_outline", 8422, 25}, {"body_bMt", 2815, 26},
        {"body_lace", 162, 27}, {"body_lace:1", 588, 28}, {"body_outlineMt:1", 7979, 29},
        {"rin_metal_br", 396, 30}, {"rin_glass_br", 154, 31}, {"rin_black_br", 49, 32},
        {"rin_light_br", 198, 33}, {"bracelet_bure_outline", 445, 34}, {"rin_glass_br_1", 154, 35},
        {"body_aMt", 5673, 36}, {"body_outlineMt", 5532, 37}, {"body_outline", 5385, 38},
        {"body_aMt", 1748, 39}, {"body_bMt", 958, 40}, {"catherine_innerMt", 179, 41}, {"body_1", 119, 42},
        {"body_2", 28, 43}, {"body_aMt", 1680, 44}, {"body_bMt", 950, 45}, {"body_lace", 72, 46},
        {"body_lace:1", 179, 47}, {"body_aMt", 42, 48}, {"body_outlineMt", 2383, 49}, {"body_1", 579, 50},
        {"body", 1561, 51}, {"rin_body", 3664, 52}, {"rin_body_outline", 9211, 53},
    };
    for (const PartCheck& c : checks)
        CHECK(cfb_no_clothes_identify(c.material, c.vertices, 0x112) == c.index);
    CHECK(count == sizeof(checks) / sizeof(checks[0]));
    static const PartCheck removed[] = {
        {"body_3", 67, 0}, {"body_4", 28, 0}, {"body_nail", 222, 0}, {"body_cMt", 222, 0},
        {"vinc_s_line_1_1", 44, 0}, {"wire", 694, 0},
    };
    for (const PartCheck& c : removed) CHECK(cfb_no_clothes_identify(c.material, c.vertices, 0x112) < 0);
    CHECK(cfb_no_clothes_identify("body_aMt", 5280, 0x112) < 0);
    CHECK(cfb_no_clothes_identify("pant", 345, 0x112) < 0);
    CHECK(cfb_no_clothes_identify("pant", 344, 0x113) < 0);
    CHECK(cfb_no_clothes_identify("Pant", 344, 0x112) < 0);
    CHECK(cfb_no_clothes_identify("body", 2754, 0x112) < 0);
    CHECK(cfb_no_clothes_identify(nullptr, 344, 0x112) < 0);
}

void TestToggle() {
    cfb_no_clothes_reset();
    CHECK(!cfb_no_clothes_enabled() && !cfb_no_clothes_installed() && !cfb_no_clothes_online_locked());

    const CfbNoClothesSites* sites = cfb_no_clothes_sites(kBuild);
    Image image = Synthetic(*sites);
    char error[128] = "";
    CHECK(cfb_no_clothes_install(image.data(), image.size(), sites, 0x1122334455667788ull, error, sizeof(error)));
    CHECK(!cfb_no_clothes_enabled());
    cfb_no_clothes_set_enabled(1);
    CHECK(cfb_no_clothes_enabled());
    cfb_no_clothes_set_online(1);
    CHECK(cfb_no_clothes_online_locked() && !cfb_no_clothes_enabled());
    cfb_no_clothes_set_online(0);
    CHECK(cfb_no_clothes_enabled());
    cfb_no_clothes_set_enabled(0);
    CHECK(!cfb_no_clothes_enabled());
    cfb_no_clothes_reset();
}

void TestInspect() {
    cfb_no_clothes_reset();
    Geometry boxers("pant", 344, 0x112), lining("pant ura", 622, 0x112), body("body", 2754, 0x112),
        unknown("pant", 999, 0x112), authored("pant2", 171, 0x112, 0x22);
    cfb_no_clothes_inspect(boxers.bytes);
    CHECK(boxers.Flags() == 0x2);
    CfbNoClothesCounts counts{};
    cfb_no_clothes_counts(&counts);
    CHECK(counts.hidden == 0 && counts.kept == 1 && counts.incompatible == 0);

    cfb_no_clothes_set_enabled(1);
    for (Geometry* g : {&boxers, &lining, &body, &unknown, &authored}) cfb_no_clothes_inspect(g->bytes);
    CHECK(boxers.Flags() == 0x22);
    CHECK(lining.Flags() == 0x22);
    CHECK(body.Flags() == 0x2);
    CHECK(unknown.Flags() == 0x2);
    CHECK(authored.Flags() == 0x22);
    cfb_no_clothes_counts(&counts);
    CHECK(counts.hidden == 3 && counts.kept == 1 && counts.incompatible == 1);

    // Off again: models loaded from now on keep their clothes; the hidden ones come back when the game reloads them.
    cfb_no_clothes_set_enabled(0);
    Geometry reloaded("pant", 344, 0x112);
    cfb_no_clothes_inspect(reloaded.bytes);
    CHECK(reloaded.Flags() == 0x2);

    // Online Play keeps every model dressed.
    cfb_no_clothes_set_enabled(1);
    cfb_no_clothes_set_online(1);
    Geometry online("pant", 344, 0x112);
    cfb_no_clothes_inspect(online.bytes);
    CHECK(online.Flags() == 0x2);

    // Other attachment types and geometries without a material or name are left alone.
    cfb_no_clothes_set_online(0);
    Geometry other("pant", 344, 0x112);
    const uint32_t mesh = 1;
    std::memcpy(other.bytes, &mesh, 4);
    cfb_no_clothes_inspect(other.bytes);
    CHECK(other.Flags() == 0x2);
    Geometry no_material("pant", 344, 0x112);
    std::memset(no_material.bytes + 0x60, 0, 8);
    cfb_no_clothes_inspect(no_material.bytes);
    CHECK(no_material.Flags() == 0x2);
    Geometry no_name("pant", 344, 0x112);
    std::memset(no_name.material + 0x98, 0, 8);
    cfb_no_clothes_inspect(no_name.bytes);
    CHECK(no_name.Flags() == 0x2);
    cfb_no_clothes_reset();
}

void TestInstall() {
    cfb_no_clothes_reset();
    const CfbNoClothesSites* sites = cfb_no_clothes_sites(kBuild);
    const uint64_t handler = reinterpret_cast<uintptr_t>(&cfb_no_clothes_read_geometry);
    char error[160] = "";

    CHECK(!cfb_no_clothes_install(nullptr, 0, nullptr, handler, error, sizeof(error)));
    CHECK(std::string(error).find("not supported") != std::string::npos);

    // Every checked site and both table slots: a single wrong byte refuses the install and writes nothing.
    const uint32_t code_sites[] = {sites->set_visible, sites->read, sites->material_store, sites->authored_hidden,
                                   sites->clone_hidden, sites->counts, sites->material_name, sites->string_text,
                                   sites->type_name};
    for (const uint32_t at : code_sites) {
        Image image = Synthetic(*sites);
        image[at] ^= 0xff;
        const Image before = image;
        CHECK(!cfb_no_clothes_install(image.data(), image.size(), sites, handler, error, sizeof(error)));
        CHECK(image == before && !cfb_no_clothes_installed());
    }
    for (const uint32_t slot : {sites->table, sites->table + 0x38}) {
        Image image = Synthetic(*sites);
        Put64(image, slot, Get64(image, slot) + 8);
        const Image before = image;
        CHECK(!cfb_no_clothes_install(image.data(), image.size(), sites, handler, error, sizeof(error)));
        CHECK(std::string(error).find("geometry table") != std::string::npos);
        CHECK(image == before && !cfb_no_clothes_installed());
    }
    Image small = Synthetic(*sites);
    small.resize(sites->table + 0x20);
    CHECK(!cfb_no_clothes_install(small.data(), small.size(), sites, handler, error, sizeof(error)));
    CHECK(!cfb_no_clothes_install(Synthetic(*sites).data(), sites->table + 0x100, sites, 0, error, sizeof(error)));

    // Only the reader slot changes, and the uninstall puts the game's reader back.
    Image image = Synthetic(*sites);
    const Image before = image;
    const uint64_t original = Get64(image, sites->table + 0x38);
    CHECK(cfb_no_clothes_install(image.data(), image.size(), sites, handler, error, sizeof(error)));
    CHECK(cfb_no_clothes_installed());
    CHECK(Get64(image, sites->table + 0x38) == handler);
    size_t differing = 0;
    for (size_t i = 0; i < image.size(); ++i) {
        if (image[i] != before[i]) {
            ++differing;
            CHECK(i >= sites->table + 0x38 && i < sites->table + 0x40);
        }
    }
    CHECK(differing > 0 && differing <= 8);
    CHECK(!cfb_no_clothes_uninstall(image.data(), image.size(), sites, handler + 1));
    CHECK(cfb_no_clothes_uninstall(image.data(), image.size(), sites, handler));
    CHECK(Get64(image, sites->table + 0x38) == original && image == before && !cfb_no_clothes_installed());
    CHECK(!cfb_no_clothes_uninstall(image.data(), image.size(), sites, handler));
    cfb_no_clothes_reset();
}

// The wrapper calls the game's reader, then looks at what it returned.
void TestReadWrapper() {
    cfb_no_clothes_reset();
    CHECK(cfb_no_clothes_read_geometry(nullptr) == nullptr);
    cfb_no_clothes_set_reader(reinterpret_cast<uintptr_t>(&FakeRead));
    Geometry boxers("pant2", 171, 0x112), body("body", 2754, 0x112);
    g_reads = 0;
    CHECK(cfb_no_clothes_read_geometry(boxers.bytes) == boxers.bytes);
    CHECK(g_reads == 1 && boxers.Flags() == 0x2);
    cfb_no_clothes_set_enabled(1);
    CHECK(cfb_no_clothes_read_geometry(boxers.bytes) == boxers.bytes);
    CHECK(cfb_no_clothes_read_geometry(body.bytes) == body.bytes);
    CHECK(cfb_no_clothes_read_geometry(nullptr) == nullptr);
    CHECK(g_reads == 4 && boxers.Flags() == 0x22 && body.Flags() == 0x2);
    cfb_no_clothes_reset();
}

constexpr const char* kRootPrefix = "cfb_no_clothes_tests_";

bool SafeRoot(const fs::path& root) {
    std::error_code ec;
    const fs::path temp = fs::weakly_canonical(fs::temp_directory_path(ec), ec);
    if (ec || temp.empty() || root.parent_path() != temp || root.filename().string().rfind(kRootPrefix, 0) != 0) return false;
    const fs::path source = fs::weakly_canonical(CFB_SOURCE_DIR, ec);
    const auto inside = [](const fs::path& path, const fs::path& folder) {
        std::error_code error;
        const fs::path relative = fs::relative(path, folder, error);
        return !error && !relative.empty() && *relative.begin() != "..";
    };
    return !ec && !inside(root, source) && !inside(source, root);
}

void WriteText(const fs::path& file, const std::string& text) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
}

void TestSetting(const fs::path& base) {
    using namespace cfb;
    const fs::path file = base / "cfb.ini";
    const std::string path = file.string();
    CHECK(cfb_no_clothes_setting(nullptr) == 0);
    CHECK(cfb_no_clothes_setting("") == 0);
    CHECK(cfb_no_clothes_setting(path.c_str()) == 0); // missing file: the default is off
    WriteText(file, "no_clothes = 1\n");
    CHECK(cfb_no_clothes_setting(path.c_str()) == 1);
    WriteText(file, "no_clothes = 1\nonline_enabled = 1\n");
    CHECK(cfb_no_clothes_setting(path.c_str()) == 1);
    WriteText(file, "no_clothes = maybe\n");
    CHECK(cfb_no_clothes_setting(path.c_str()) == 0);
    WriteText(file, "no_clothes = 0\n");
    CHECK(cfb_no_clothes_setting(path.c_str()) == 0);

    LauncherSettings settings(file);
    CHECK(!settings.GetBool(kNoClothesKey, true));
    settings.Set(kNoClothesKey, "maybe");
    CHECK(settings.Get(kNoClothesKey).empty()); // not a boolean: refused like every other toggle
    size_t managed = 0;
    for (const ManagedSetting& setting : ManagedSettings()) {
        if (std::string_view(setting.key) == kNoClothesKey) {
            ++managed;
            CHECK(std::string_view(setting.default_value) == "0");
        }
    }
    CHECK(managed == 1);
}

std::string ReadSource(const char* relative) {
    std::ifstream in(fs::path(CFB_SOURCE_DIR) / relative, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

size_t Find(const std::string& text, const char* what) { return text.find(what); }

std::vector<int> MapValues(const std::string& source, const char* name) {
    const size_t declared = source.find(std::string("constexpr uint8_t ") + name + "[] = {");
    if (declared == std::string::npos) return {};
    const size_t begin = source.find('{', declared);
    const size_t end = source.find('}', begin);
    if (begin == std::string::npos || end == std::string::npos) return {};
    std::vector<int> values;
    int value = 0;
    bool have = false;
    for (size_t i = begin + 1; i < end; ++i) {
        const char ch = source[i];
        if (ch >= '0' && ch <= '9') {
            value = value * 10 + (ch - '0');
            have = true;
        } else if (have) {
            values.push_back(value);
            value = 0;
            have = false;
        }
    }
    if (have) values.push_back(value);
    return values;
}

void TestWiring() {
    const std::string loader = ReadSource("src/loader.c");
    const size_t online_start = Find(loader, "runtime_online_start(engine_hz);");
    const size_t install = Find(loader, "install_no_clothes(image,size,game_build.key,settings_file,app0);");
    const size_t protect = Find(loader, "protect(image, round_page(size), 0);");
    CHECK(online_start != std::string::npos && install != std::string::npos && online_start < install && install < protect);
    CHECK(Find(loader, "const int online=runtime_online_active(), enabled=cfb_no_clothes_setting(settings_file);") !=
          std::string::npos);
    CHECK(Find(loader, "cfb_no_clothes_set_online(online);") != std::string::npos);

    const std::string window = ReadSource("gpu/shim/window.cpp");
    CHECK(Find(window, "clothes_shortcut") == std::string::npos);
    CHECK(Find(window, "ToggleNoClothes") == std::string::npos);
    CHECK(Find(window, "SaveNoClothes") == std::string::npos);
    const std::string core_settings = ReadSource("gpu/shim/cfb_settings.cpp");
    CHECK(Find(core_settings, "no_clothes_key") == std::string::npos);
    CHECK(Find(core_settings, "SaveNoClothes") == std::string::npos);
    const std::string keys = ReadSource("src/cfb_keys.c");
    CHECK(Find(keys, "hotkey_no_clothes") == std::string::npos);

    const std::string pages = ReadSource("launcher/launcher_pages.cpp");
    const size_t heading = Find(pages, "ui.Heading(\"Clothes\");");
    const size_t toggle = Find(pages, "ui.Toggle(\"No Clothes\", kNoClothesHelp, kNoClothesKey, false");
    CHECK(heading != std::string::npos && toggle != std::string::npos && heading < toggle);
    CHECK(Find(pages, "BeginDisabled(ui.settings().GetBool(kOnlineEnabledKey") == std::string::npos);

    const std::string art = ReadSource("launcher/exit_game_art.cpp");
    CHECK(Find(art, "no_clothes::BuildModelEntries") != std::string::npos);
    const std::string install_code = ReadSource("launcher/exit_game_install.cpp");
    CHECK(Find(install_code, "cfb_no_clothes_setting(settings_file)") != std::string::npos);
    CHECK(Find(install_code, "!runtime_online_active()") != std::string::npos);
    const std::string models = ReadSource("launcher/no_clothes_models.cpp");
    CHECK(Find(models, "\"title/ld002_00.gmd\"") != std::string::npos);
    CHECK(Find(models, "if (lower == \"title/ld002_00.gmd\") return BuildLoadingVincentModel(data, error);") !=
          std::string::npos);
    const size_t loading_model = Find(models, "bool BuildLoadingVincentModel(");
    const size_t loading_end = Find(models, "// Replaces the static clothed body of Vincent's bar counter model");
    CHECK(loading_model != std::string::npos && loading_end != std::string::npos && loading_model < loading_end);
    if (loading_model != std::string::npos && loading_end != std::string::npos && loading_model < loading_end) {
        const std::string function = models.substr(loading_model, loading_end - loading_model);
        CHECK(Find(function, "ReplaceMeshInGfs(gfs, \"body\", kBodyVertices, mesh, working, error)") !=
              std::string::npos);
        CHECK(Find(function, "HideMeshInGfs(gfs, \"body_ura\", error)") != std::string::npos);
        CHECK(Find(function, "AppendVincentGenitals(gfs, \"body\", error)") != std::string::npos);
        CHECK(Find(function, "loading boxers not found") != std::string::npos);
    }
    for (const char* text : {"character/03/c03_03.gfs", "patch/character/eroglass/c04_40.gfs",
                             "patch/character/eroglass/c05_40.gfs", "patch/character/eroglass/c06_40.gfs",
                             "patch/character/eroglass/c07_40.gfs", "patch/character/eroglass/c07_44.gfs",
                             "patch/character/eroglass/c08_40.gfs", "patch/character/eroglass/c09_40.gfs",
                             "patch/character/eroglass/c09_41.gfs", "patch/character/eroglass/c09_42.gfs",
                             "c09_40_390.dds", "rin_skin 02", "rin_body 02", "rin_body10_t01FB.dds",
                             "field/obj/m091_002.GMD", "field/obj/m091_003.GMD", "field/obj/m091_004.GMD",
                             "field/obj/m091_005.GMD", "vin_body01FB_title_c.dds", "catharin_body_title_FB.dds",
                             "BuildRinTitleModel", "BuildTitle004Model",
                             "BuildTitle005Model", "BuildTitle002Model", "BuildC02SpecialModel",
                             "BuildC02SelectModel", "BuildC02PuzzleModel", "skin_body_aMt",
                             "catharin_skinHD_t01FB.dds", "PaintSkinDds", "CleanSourceSkinDds",
                             "c04_40_body.dds", "LocateMaterialTexture", "AddTextureInGfs",
                             "SetMaterialTextureReference", "BuildC03SelectModel", "BuildC04SelectModel",
                             "BuildC20SelectModel", "BuildC03PuzzleModel", "BuildC04PuzzleModel",
                             "BuildC20PuzzleModel", "ApplyBaseEntry", "BuildPatchOverlay",
                             "kC03ToRinPuzzleMap", "kC03ToC08PuzzleMap", "kC02ToMuttonPuzzleMap",
                             "kC04ToC04Story00Map", "kC02ToTitleMap",
                             "kC02ToSheepMap", "kC02ToPuzzleMap", "kC02ToSpecialMap",
                             "kC02ToSelectMap", "title/c02_characterselect_sheep.GMD",
                             "patch/character/puzzle/c02_30.gfs", "patch/character/puzzle/c02_31.gfs",
                             "patch/character/puzzle/c03_30.gfs", "patch/character/puzzle/c04_30.gfs",
                             "patch/character/puzzle/c05_30.gfs", "patch/character/puzzle/c06_30.gfs",
                             "patch/character/puzzle/c07_30.gfs", "patch/character/puzzle/c08_30.gfs",
                             "patch/character/puzzle/c09_30.gfs", "patch/character/puzzle/c19_30.gfs",
                             "patch/character/puzzle/c20_30.gfs", "c0001_body_jyake2", "c0001_body_1_skin_te2",
                             "c0001_body_pant2", "c0001_body_syatu2", "c0001_body_jyake3",
                             "c0001_body_outline", "c0001_t01_hand02_shadow.dds",
                             "BuildTrishaModel", "c12_01",
                             "kC03ToTrisha00Map", "kC03ToTrisha01Map",
                             "FB_12_luu_body_t02_001.dds", "FB_12_luu_body_light_t02_001.dds",
                             "TransferTrishaNeckWeights",
                             "AppendVincentGenitals", "BuildC20StoryModel",
                             "kC03ToRinPalette221Map", "kC03ToRinPalette147Map", "kC03ToRinPalette02Map",
                             "kC03ToCatherinePalette40Map", "kC03ToRinPalette40Map", "rin_skin_40",
                             "catharin_body_40.dds", "catharin_body40_sh.dds", "mt_skin_outline",
                             "mt_bra_40_r", "patch/character/eroglass/c03_40.gfs",
                             "patch/character/eroglass/c20_40.gfs", "gfdDefaultMat0",
                             "HideAllMeshesWithMaterial",
                             "PaintedKatherineSkin", "BuildEricaModel",
                             "BuildMuttonModel", "kC03ToEricaMap", "kC02ToMutton40Map",
                             "kC02ToMutton41Map", "kC02ToMutton42Map", "BuildRetargetedMesh",
                             "kC02ToJohnnySelectMap", "kC02ToOrlandoSelectMap", "kC02ToTobySelectMap",
                             "kC03ToEricaSelectMap", "kC02ToMuttonSelectMap", "BuildC05SelectModel",
                             "BuildC06SelectModel", "BuildC07SelectModel", "BuildC08SelectModel",
                             "BuildC09SelectModel", "title/c05_characterselect.GMD",
                             "title/c09_characterselect.GMD", "PaintedEricaSkin", "PaintedVincentSkin",
                             "TintDxt1Dds", "GradeDxt1Dds", "PaintedMuttonSkin", "kMuttonToneScale",
                             "kMuttonToneGamma", "BuildC19SelectModel",
                             "title/c19_characterselect.GMD", "kC02ToJokerSelectMap", "kJokerGain",
                             "BuildC05StoryModel", "BuildC06StoryModel", "BuildC07StoryModel",
                             "BuildStoryNudeBody", "kC02ToJohnnyStoryMap", "kC02ToOrlandoStoryMap",
                             "kC02ToTobyStoryMap", "kC03BodyAnchors", "kC03UpperArmBonesLeft",
                             "kC03UpperArmBonesRight", "kC03ForearmBonesLeft", "kC03ForearmBonesRight",
                             "BoneAffineSign", "RetargetBoneTransform", "ScaleRetargetedArms",
                             "ScaleRetargetedLimb",
                             "kC03ToRinSelectMap", "WarpRetargetedNeck", "TransferTargetNeckWeights",
                             "FeatherSkinSeamDxt1", "source_anchors",
                             "BoneAffineSign(source_palette[own])", "RecomputeMeshNormals",
                             "\"sode_ura_out\", \"hada_out\", \"gold_1\", \"gold_1:1\", \"gold_out\", \"nek_res\"",
                             "\"nek_res_out\", \"yubi_wa\"",
                             "BuildStoryModelInPlace", "BuildC02ShirtlessModel", "BuildC02StaticModel",
                             "kC03ToC08StoryMap", "kC03ToC08WaitressMap", "kC03ToRinEvent02Map",
                             "kC03ToC03Story00Map", "kC03ToC03Story04Map", "ListMaterialTextures",
                             "ApplySkinTextures", "FlattenShadowDds", "FindMaterialAttribute8",
                             "CopyMaterialAttribute8", "FlattenVincentShadow", "vincent_shadow_flat",
                             "feet_to_calf", "StoryBodySource::kC03", "StoryBodySource::kC02",
                             "character/02/c02_00_", "character/20/c20_02_", "\"body2\", 2114",
                             "RemapFeetToCalf", "RemapFeetToCalf(bone_map, 4, 16, 19, 44, 47, 50)",
                             "kC03ToC04SelectMap", "kC03ToC04ErglassMap", "AlignRinTorsoRotations",
                             "RinBodyAnchors", "anchors[11] = 14", "anchors[45] = 46",
                             "anchors[17] = anchors[18] = anchors[19] = 17",
                             "anchors[48] = anchors[49] = anchors[50] = 48",
                             "ScaleRinCalves", "CleanRinTorsoWeights",
                             "CleanRinTorsoWeights(new_mesh, bone_map, bone_map_size)",
                             "CleanRinTorsoWeights(new_mesh, kC03ToRinSelectMap",
                             "FitRinEventLegs",
                             "FitRinEventLegs(new_mesh, bone_map, bone_map_size, target_palette)",
                             "\"epron\", \"buhin\", \"body_outline\", \"body_obj\"",
                             "{\"body\", 24}", "{\"body\", 125}"}) {
        CHECK(Find(models, text) != std::string::npos);
    }
    const size_t trisha_skin = Find(models, "bool PaintedTrishaSkin(");
    const size_t erica_skin = Find(models, "bool PaintedEricaSkin(");
    CHECK(trisha_skin != std::string::npos && erica_skin != std::string::npos && trisha_skin < erica_skin);
    if (trisha_skin != std::string::npos && erica_skin != std::string::npos && trisha_skin < erica_skin) {
        const std::string function = models.substr(trisha_skin, erica_skin - trisha_skin);
        CHECK(Find(function, "kNoGain") != std::string::npos);
        CHECK(Find(function, "kTrishaGain") == std::string::npos);
    }
    const size_t erica_build = Find(models, "bool BuildEricaModel(");
    const size_t mutton_build_model = Find(models, "bool BuildMuttonModel(");
    CHECK(erica_build != std::string::npos && mutton_build_model != std::string::npos &&
          erica_build < mutton_build_model);
    if (erica_build != std::string::npos && mutton_build_model != std::string::npos &&
        erica_build < mutton_build_model) {
        const std::string function = models.substr(erica_build, mutton_build_model - erica_build);
        CHECK(Find(function, "HideAllMeshesWithMaterialIfPresent(working, \"body_obj\"") != std::string::npos);
        CHECK(Find(function, "AlignsEricaLeftMune(kC03ToEricaMap)") != std::string::npos);
    }
    CHECK(Find(models, "kHide08_00, 4,") != std::string::npos);
    CHECK(Find(models, "kHide08WaitressVertices, 5,") != std::string::npos);
    const size_t mune_align = Find(models, "bool AlignsEricaLeftMune(const uint8_t* bone_map)");
    CHECK(mune_align != std::string::npos);
    if (mune_align != std::string::npos) {
        const std::string function = models.substr(mune_align, 400);
        for (const char* map : {"kC03ToEricaMap", "kC03ToEricaSelectMap", "kC03ToC08StoryMap",
                                "kC03ToC08WaitressMap", "kC03ToC08PuzzleMap"})
            CHECK(Find(function, map) != std::string::npos);
    }
    CHECK(Find(models, "AlignsEricaLeftMune(bone_map)") != std::string::npos);
    CHECK(Find(models, "const BoneAffine* align_reference = nullptr") != std::string::npos);
    CHECK(Find(models, "if (!align_reference && BoneAffineSign(target) == BoneAffineSign(source)) return true;") !=
          std::string::npos);
    CHECK(Find(models, "if (BoneAffineSign(candidate) < 0) continue;") != std::string::npos);
    CHECK(Find(models, "have_align_reference && bone == kC03LeftMuneBone ? &align_reference : nullptr") !=
          std::string::npos);
    const size_t trisha = Find(models, "bool BuildTrishaModel(");
    const size_t after_trisha = Find(models, "void AlignRinTorsoRotations");
    CHECK(trisha != std::string::npos && after_trisha != std::string::npos && trisha < after_trisha);
    if (trisha != std::string::npos && after_trisha != std::string::npos && trisha < after_trisha) {
        const std::string function = models.substr(trisha, after_trisha - trisha);
        CHECK(Find(function, "BuildCombinedMesh") != std::string::npos);
        CHECK(Find(function, "AccumulateMeshBounds") != std::string::npos);
        CHECK(Find(function, "reduce_chest = true") != std::string::npos);
        CHECK(Find(function, "FitTrishaChest") != std::string::npos);
        CHECK(Find(function, "FitTrishaNeck") != std::string::npos);
        CHECK(Find(function, "RecomputeMeshNormals") != std::string::npos);
        CHECK(Find(function, "TransferTrishaNeckWeights") != std::string::npos);
        CHECK(Find(function, "AppendTrishaNeck") == std::string::npos);
        CHECK(Find(function, "skin_body_bMt") == std::string::npos);
        CHECK(Find(function, "\"hada\", \"momo\", \"kutu\"") != std::string::npos);
        CHECK(Find(function, "\"hada\", \"momo\", \"kutu_out\"") != std::string::npos);
        CHECK(Find(function, "BuildRetargetedMesh") == std::string::npos);
        CHECK(Find(function, "AlignRetargetedTorsoToBody") == std::string::npos);
        CHECK(Find(function, "WarpRetargetedNeck") == std::string::npos);
        CHECK(Find(function, "\"gold_1\"") != std::string::npos);
        CHECK(Find(function, "\"gold_1:1\"") != std::string::npos);
        CHECK(Find(function, "\"gold_out\"") != std::string::npos);
        CHECK(Find(function, "\"nek_res\"") != std::string::npos);
        CHECK(Find(function, "\"nek_res_out\"") != std::string::npos);
        CHECK(Find(function, "\"yubi_wa\"") != std::string::npos);
    }
    const size_t c20_select = Find(models, "bool BuildC20SelectModel(");
    const size_t c20_story = Find(models, "enum class StoryBodySource");
    CHECK(c20_select != std::string::npos && c20_story != std::string::npos && c20_select < c20_story);
    if (c20_select != std::string::npos && c20_story != std::string::npos && c20_select < c20_story) {
        const std::string function = models.substr(c20_select, c20_story - c20_select);
        CHECK(Find(function, "BuildRetargetedMesh") != std::string::npos);
        CHECK(Find(function, "ScaleRetargetedArms") == std::string::npos);
        CHECK(Find(function, "ScaleRinCalves") != std::string::npos);
        CHECK(Find(function, "CleanRinTorsoWeights") != std::string::npos);
        CHECK(Find(function, "WarpRetargetedNeck") != std::string::npos);
        CHECK(Find(function, "error, false") != std::string::npos);
    }
    const size_t c20_story_model = Find(models, "bool BuildC20StoryModel(");
    const size_t erica_model = Find(models, "bool BuildEricaModel(");
    CHECK(c20_story_model != std::string::npos && erica_model != std::string::npos &&
          c20_story_model < erica_model);
    if (c20_story_model != std::string::npos && erica_model != std::string::npos &&
        c20_story_model < erica_model) {
        const std::string function = models.substr(c20_story_model, erica_model - c20_story_model);
        CHECK(Find(function, "ScaleRinCalves") != std::string::npos);
        CHECK(Find(function, "CleanRinTorsoWeights") != std::string::npos);
    }
    const size_t c04_puzzle = Find(models, "bool BuildC04PuzzleModel(");
    const size_t c20_puzzle = Find(models, "bool BuildC20PuzzleModel(");
    CHECK(c04_puzzle != std::string::npos && c20_puzzle != std::string::npos && c04_puzzle < c20_puzzle);
    if (c04_puzzle != std::string::npos && c20_puzzle != std::string::npos && c04_puzzle < c20_puzzle) {
        const std::string function = models.substr(c04_puzzle, c20_puzzle - c04_puzzle);
        CHECK(Find(function, "BuildRetargetedMesh") != std::string::npos);
        CHECK(Find(function, "kC04ToC04Story00Map") != std::string::npos);
        CHECK(Find(function, "ApplySkinTextures(working, \"skin\", source_c03, \"skin_body_aMt\"") !=
              std::string::npos);
        CHECK(Find(function, "WarpRetargetedNeck") == std::string::npos);
        CHECK(Find(function, "40_body") == std::string::npos);
        CHECK(Find(function, "REMOVED: RemapFeetToCalf") == std::string::npos);
    }
    const size_t c04_select = Find(models, "bool BuildC04SelectModel(");
    const size_t c04_select_end = Find(models, "bool BuildC20SelectModel(");
    CHECK(c04_select != std::string::npos && c04_select_end != std::string::npos && c04_select < c04_select_end);
    if (c04_select != std::string::npos && c04_select_end != std::string::npos && c04_select < c04_select_end) {
        const std::string function = models.substr(c04_select, c04_select_end - c04_select);
        CHECK(Find(function, "kC03BodyAnchors, sizeof(kC03BodyAnchors), 1.0f, true, false)") != std::string::npos);
    }
    const size_t title005 = Find(models, "bool BuildTitle005Model(");
    const size_t title005_end = Find(models, "bool FlattenVincentShadow(");
    CHECK(title005 != std::string::npos && title005_end != std::string::npos && title005 < title005_end);
    if (title005 != std::string::npos && title005_end != std::string::npos && title005 < title005_end) {
        const std::string function = models.substr(title005, title005_end - title005);
        CHECK(Find(function, "StoryBodySource::kC03, 1.0f, false, true}") != std::string::npos);
        CHECK(Find(function, "BuildStoryModelInPlace(title, source_c03, patch,") != std::string::npos);
    }
    CHECK(Find(models, "TuckFaceNeck") == std::string::npos);
    CHECK(Find(models, "bool FitKatherineNeckSeam(") != std::string::npos);
    CHECK(Find(models, "const double tuck = double(SmoothStep(0.85f, 1.0f, float(t)));") != std::string::npos);
    CHECK(Find(models, "FitKatherineNeckSeam(new_mesh, new_vertices, target_payload, target_size, spec.old_material,") !=
          std::string::npos);
    CHECK(Find(models, "FitKatherineNeckSeam(new_mesh, new_vertices, target_payload, target_size, \"skin\", 3251,") !=
          std::string::npos);
    CHECK(Find(models, "void BlendNeckHeadWeights(") != std::string::npos);
    CHECK(Find(models, "const bool y_up = (max_y - min_y) > (max_z - min_z);") != std::string::npos);
    CHECK(Find(models, "spec.bone_map == kC04ToC04Story00Map") != std::string::npos);
    CHECK(Find(models, "bone_map == kC03ToC04SelectMap") != std::string::npos);
    CHECK(Find(models, "sizeof(kC03ToC04ErglassMap), StoryBodySource::kC03, 1.0f, false, true}") !=
          std::string::npos);
    const auto map_value = [&](const char* name, size_t index, int expected) {
        const std::vector<int> values = MapValues(models, name);
        return index < values.size() && values[index] == expected;
    };
    CHECK(map_value("kC03ToRinSelectMap", 22, 109) && map_value("kC03ToRinSelectMap", 45, 93) &&
          map_value("kC03ToRinSelectMap", 53, 130));
    CHECK(map_value("kC03ToC04SelectMap", 0, 12) && map_value("kC03ToC04SelectMap", 13, 17) &&
          map_value("kC03ToC04SelectMap", 45, 33));
    CHECK(map_value("kC03ToC04ErglassMap", 0, 10) && map_value("kC03ToC04ErglassMap", 20, 3) &&
          map_value("kC03ToC04ErglassMap", 51, 42));
    CHECK(map_value("kC03ToRinPuzzleMap", 45, 182));
    CHECK(map_value("kC03ToRinPalette221Map", 3, 186) && map_value("kC03ToRinPalette221Map", 8, 185) &&
          map_value("kC03ToRinPalette221Map", 45, 182));
    CHECK(map_value("kC03ToRinPalette147Map", 45, 40));
    CHECK(map_value("kC03ToRinPalette02Map", 13, 147) && map_value("kC03ToRinPalette02Map", 39, 147) &&
          map_value("kC03ToRinPalette02Map", 40, 147) && map_value("kC03ToRinPalette02Map", 45, 59));
    CHECK(map_value("kC03ToRinEvent02Map", 13, 148) && map_value("kC03ToRinEvent02Map", 39, 148) &&
          map_value("kC03ToRinEvent02Map", 40, 148) && map_value("kC03ToRinEvent02Map", 45, 60));
    CHECK(map_value("kC03ToRinPalette40Map", 45, 106));
    CHECK(map_value("kC03ToEricaSelectMap", 22, 49) && map_value("kC03ToEricaSelectMap", 53, 76));
    CHECK(map_value("kC03ToC08PuzzleMap", 13, 0) && map_value("kC03ToC08PuzzleMap", 22, 26) &&
          map_value("kC03ToC08PuzzleMap", 53, 47));
    CHECK(map_value("kC02ToMuttonPuzzleMap", 12, 25) && map_value("kC02ToMuttonPuzzleMap", 45, 70) &&
          map_value("kC02ToMuttonPuzzleMap", 53, 44));
    CHECK(map_value("kC02ToC02Story95Map", 36, 41) && map_value("kC02ToC02Story95Map", 37, 40) &&
          map_value("kC02ToC02Story95Map", 55, 60) && map_value("kC02ToC02Story95Map", 56, 59) &&
          map_value("kC02ToC02Story95Map", 65, 70) && map_value("kC02ToC02Story95Map", 66, 69));
    CHECK(map_value("kC02ToC02Story95HandsMap", 36, 40) && map_value("kC02ToC02Story95HandsMap", 37, 41) &&
          map_value("kC02ToC02Story95HandsMap", 55, 59) && map_value("kC02ToC02Story95HandsMap", 56, 60) &&
          map_value("kC02ToC02Story95HandsMap", 65, 69) && map_value("kC02ToC02Story95HandsMap", 66, 70));
    CHECK(map_value("kC03ToC03Story00Map", 12, 75) && map_value("kC03ToC03Story00Map", 13, 120));
    CHECK(map_value("kC03Story00Anchors", 17, 17) && map_value("kC03Story00Anchors", 18, 17) &&
          map_value("kC03Story00Anchors", 19, 17) && map_value("kC03Story00Anchors", 22, 22) &&
          map_value("kC03Story00Anchors", 48, 48) && map_value("kC03Story00Anchors", 49, 48) &&
          map_value("kC03Story00Anchors", 50, 48) && map_value("kC03Story00Anchors", 53, 53));
    for (const char* path : {"character/03/c03_00.gfs", "character/03/c03_04.gfs"}) {
        const size_t at = models.find(std::string("{\"") + path + "\",");
        const size_t end = at == std::string::npos ? at : models.find("StorySkin::kCatherine}", at);
        CHECK(at != std::string::npos && end != std::string::npos);
        if (at == std::string::npos || end == std::string::npos) continue;
        const std::string recipe = models.substr(at, end - at);
        CHECK(Find(recipe, "StoryBodySource::kC03, 1.0f, false}") != std::string::npos);
        CHECK(Find(recipe, "StoryBodySource::kC03, 1.0f, true}") == std::string::npos);
    }
    for (const char* kept : {"\"face_1:1\"", "\"aho\"", "\"aho_o\""})
        CHECK(Find(models, kept) == std::string::npos);
    const size_t recipe_lookup = Find(models, "const StoryRecipe* recipe = FindStoryRecipe(lower);");
    const size_t recipe_skip = Find(models, "if (!recipe) continue;");
    CHECK(recipe_lookup != std::string::npos && recipe_skip != std::string::npos && recipe_lookup < recipe_skip);
    CHECK(Find(models, "no story patch for") == std::string::npos);
    for (const char* path : {"character/02/c02_01.gfs", "character/02/c02_02.gfs", "character/02/c02_03.gfs",
                             "character/02/c02_04.gfs", "character/02/c02_05.gfs", "character/02/c02_06.gfs",
                             "character/02/c02_07.gfs", "character/02/c02_08.gfs", "character/02/c02_09.gfs",
                             "character/02/c02_12.gfs", "character/02/c02_13.gfs", "character/02/c02_14.gfs",
                             "character/02/c02_15.gfs", "character/02/c02_18.gfs", "character/02/c02_19.gfs",
                             "character/02/c02_20.gfs", "character/02/c02_21.gfs", "character/02/c02_22.gfs",
                             "character/02/c02_23.gfs", "character/02/c02_24.gfs", "character/02/c02_45.gfs"}) {
        const size_t at = models.find(std::string("{\"") + path + "\",");
        const size_t end = at == std::string::npos ? at : models.find("StorySkin::kVincent}", at);
        CHECK(at != std::string::npos && end != std::string::npos);
        if (at == std::string::npos || end == std::string::npos) continue;
        const std::string recipe = models.substr(at, end - at);
        CHECK(Find(recipe, "StoryBodySource::kC02, 1.0f, false}") != std::string::npos);
        CHECK(Find(recipe, "StoryBodySource::kC02, 1.0f, true}") == std::string::npos);
        const bool swapped_hands = std::string(path) == "character/02/c02_08.gfs" ||
                                   std::string(path) == "character/02/c02_45.gfs";
        if (swapped_hands) {
            CHECK(Find(recipe, "kC02ToC02Story95HandsMap, sizeof(kC02ToC02Story95HandsMap)") != std::string::npos);
            CHECK(Find(recipe, "kC02ToC02Story95Map, sizeof(kC02ToC02Story95Map)") == std::string::npos);
        } else {
            CHECK(Find(recipe, "kC02ToC02Story95HandsMap") == std::string::npos);
        }
    }
    CHECK(Find(models, "constexpr float kMuttonToneScale[3] = {0.765f, 0.675f, 0.595f};") != std::string::npos);
    CHECK(Find(models, "constexpr float kMuttonToneGamma[3] = {0.800f, 0.820f, 0.860f};") != std::string::npos);
    CHECK(Find(models, "kMuttonGain") == std::string::npos);
    CHECK(Find(models, "!PaintedMuttonSkin(source_c02, mutton_skin, error)") != std::string::npos);
    CHECK(Find(models, "PaintedMuttonSkin(sources.c02, sources.mutton_skin, &why)") != std::string::npos);
    CHECK(Find(models, "match_nearest(collect_targets(false), 1e30)") != std::string::npos);
    for (const char* path : {"character/09/c09_00.gfs", "character/09/c09_01.gfs", "character/09/c09_02.gfs"}) {
        const size_t at = models.find(std::string("{\"") + path + "\",");
        const size_t end = at == std::string::npos ? at : models.find("StorySkin::kMutton}", at);
        CHECK(at != std::string::npos && end != std::string::npos);
        if (at == std::string::npos || end == std::string::npos) continue;
        const std::string recipe = models.substr(at, end - at);
        CHECK(Find(recipe, "StoryBodySource::kC02, 1.0f, false}") != std::string::npos);
        CHECK(Find(recipe, "StoryBodySource::kC02, 1.0f, true}") == std::string::npos);
    }
    const size_t mutton_build = Find(models, "bool BuildMuttonModel(");
    const size_t select_nude = Find(models, "bool BuildStoryNudeBody(");
    CHECK(mutton_build != std::string::npos && select_nude != std::string::npos && mutton_build < select_nude);
    if (mutton_build != std::string::npos && select_nude != std::string::npos && mutton_build < select_nude) {
        const std::string function = models.substr(mutton_build, select_nude - mutton_build);
        CHECK(Find(function, "WarpRetargetedNeck") == std::string::npos);
        CHECK(Find(function, "TransferTargetNeckWeights") != std::string::npos);
        CHECK(Find(function, "FitMuttonBodyAndNeck") != std::string::npos);
    }
    CHECK(Find(models, "void FitMuttonBodyAndNeck(") != std::string::npos);
    CHECK(Find(models, "FindMeshInPayload(target_payload, target_size, \"Material #345_4\", face_mesh") !=
          std::string::npos);
    CHECK(Find(models, "bool keep_target_names = false") != std::string::npos);
    CHECK(Find(models, "error, IsMuttonBoneMap(spec.bone_map));") != std::string::npos);
    CHECK(Find(models, "IsMuttonBoneMap(spec.bone_map)") != std::string::npos);
    CHECK(Find(models, "const char* const kHide09Cloth[] = {\"body_outline\", \"cloth\", \"ring\"};") !=
          std::string::npos);
    CHECK(Find(models, "const char* const kHide09[] = {\"body_outline\", \"ring\"};") != std::string::npos);
    CHECK(Find(models, "kHide09Cloth, 3") != std::string::npos);
    CHECK(Find(models, "kHide09, 2") != std::string::npos);
    CHECK(Find(models, "recipe->skin == StorySkin::kMutton") == std::string::npos);
    CHECK(Find(models, "if (recipe->skin == StorySkin::kVincent &&") != std::string::npos);
    CHECK(Find(models, "RemoveMuttonClothingComponents") == std::string::npos);
    CHECK(Find(models, "BuildMuttonStoryModel") == std::string::npos);
    CHECK(Find(models, "BuildMuttonErglassModel") == std::string::npos);
    CHECK(Find(models, "collar_shell") == std::string::npos);
    CHECK(Find(models, "case StorySkin::kMutton: color = &mutton_skin; shadow = &c02_shadow; break;") !=
          std::string::npos);
    CHECK(Find(models, "BuildMuttonModel(*original, sources->c02, kC02ToMutton40Map") != std::string::npos);
    CHECK(Find(models, "BuildMuttonModel(*original, sources->c02, kC02ToMutton41Map") != std::string::npos);
    CHECK(Find(models, "BuildMuttonModel(*original, sources->c02, kC02ToMutton42Map") != std::string::npos);
    const size_t c09_select = Find(models, "bool BuildC09SelectModel(");
    const size_t c19_select = Find(models, "bool BuildC19SelectModel(");
    CHECK(c09_select != std::string::npos && c19_select != std::string::npos && c09_select < c19_select);
    if (c09_select != std::string::npos && c19_select != std::string::npos && c09_select < c19_select) {
        const std::string function = models.substr(c09_select, c19_select - c09_select);
        CHECK(Find(function, "error, nullptr, 0, 1.0f, false, false);") != std::string::npos);
    }
    const size_t story_patch = Find(models, "bool BuildStoryModelInPlace(");
    const size_t c02_shirtless = Find(models, "bool BuildC02ShirtlessModel(");
    CHECK(story_patch != std::string::npos && c02_shirtless != std::string::npos && story_patch < c02_shirtless);
    if (story_patch != std::string::npos && c02_shirtless != std::string::npos && story_patch < c02_shirtless) {
        const std::string function = models.substr(story_patch, c02_shirtless - story_patch);
        CHECK(Find(function, "TransferTargetNeckWeights") != std::string::npos);
        CHECK(Find(function, "else if (spec.source == StoryBodySource::kC02)") != std::string::npos);
        CHECK(Find(function, "neck_target, head_target, error") != std::string::npos);
        CHECK(Find(function, "Be32(target_payload + target_body.start)") != std::string::npos);
        CHECK(Find(function, "spec.feet_to_calf, target_flags") != std::string::npos);
        CHECK(Find(function, "AlignsEricaLeftMune(spec.bone_map)") != std::string::npos);
        CHECK(Find(function, "spec.bone_map == kC02ToC02StoryMap") != std::string::npos);
        CHECK(Find(function, "int(kC02StoryBindBone)") != std::string::npos);
        CHECK(Find(function, "uniform_source_bone") != std::string::npos);
        CHECK(Find(function, "spec.bone_map == kC02ToC05StoryMap") != std::string::npos);
        CHECK(Find(function, "\"body hada\"") != std::string::npos);
        CHECK(Find(function, "hidden_skin_neck ? 3117u : spec.old_vertices") != std::string::npos);
        CHECK(Find(function, "spec.bone_map == kC02ToC07StoryMap") != std::string::npos);
        CHECK(Find(function, "upper_neck_only") != std::string::npos);
        CHECK(Find(function, "spec.bone_map == kC03ToC03Story00Map") != std::string::npos);
        CHECK(Find(function, "anchors = kC03Story00Anchors;") != std::string::npos);
        CHECK(Find(function, "spec.bone_map == kC03ToC03Story04Map") != std::string::npos);
    }
    CHECK(Find(models, "ReplaceTobyNeckShell") == std::string::npos);
    const size_t warp_neck = Find(models, "bool WarpRetargetedNeck(");
    const size_t transfer_neck = Find(models, "bool TransferTargetNeckWeights(");
    CHECK(warp_neck != std::string::npos && transfer_neck != std::string::npos && warp_neck < transfer_neck);
    if (warp_neck != std::string::npos && transfer_neck != std::string::npos && warp_neck < transfer_neck) {
        const std::string function = models.substr(warp_neck, transfer_neck - warp_neck);
        CHECK(Find(function, "bool upper_neck_only = false") != std::string::npos);
        CHECK(Find(function, "const double upper_cut = tgt_top - 5.8;") != std::string::npos);
        CHECK(Find(function, "std::max(tgt_query_low, ht)") != std::string::npos);
        CHECK(Find(function, "std::max(loc[0], target_loc[0] + 0.65)") != std::string::npos);
    }
    CHECK(Find(models, "kC02StoryBindBone = 7") != std::string::npos);
    CHECK(Find(models, "int uniform_source_bone = -1") != std::string::npos);
    CHECK(Find(models, "const bool use_uniform_transform = uniform_source_bone >= 0;") != std::string::npos);
    CHECK(Find(models, "uniform_transform : transforms[bone]") != std::string::npos);
    CHECK(Find(models, "uint32_t mesh_flags = 0x8000001f") != std::string::npos);
    CHECK(Find(models, "append_be32(mesh_flags);") != std::string::npos);
    CHECK(Find(models, "FlattenShadowDds(c02_shadow, vincent_shadow_flat, error)") != std::string::npos);
    CHECK(Find(models, "FillTexture(gfs, \"vincent_p_body001FB_sh.dds\", 0xFFFF, error)") != std::string::npos);
    CHECK(Find(models, "recipe->skin == StorySkin::kVincent &&") != std::string::npos);
    CHECK(Find(models, "CopyMaterialAttribute8(patched, recipe->patch.old_material, body_source, \"body\", error)") !=
          std::string::npos);
    CHECK(Find(models, "kHide02Body2[] = {\"pant\", \"pant ura\", \"vinc_s_line_1_1_1\"}") != std::string::npos);
    CHECK(Find(models, "kHide02Bandage[] = {\"pant\", \"pant ura\", \"houtai\", \"vinc_s_line_1_1_1\"}") !=
          std::string::npos);
    CHECK(Find(models, "bool fit_envelope = false, bool align_neck = false") != std::string::npos);
    CHECK(Find(models, "bool fit_neck_envelope = false;") != std::string::npos);
    CHECK(Find(models, "bool align_neck = false;") != std::string::npos);
    CHECK(Find(models, "AppendGfsBodyHeadPalette") != std::string::npos);
    CHECK(Find(models, "const StoryHeadPalette* head_palette = nullptr;") != std::string::npos);
    CHECK(Find(models, "const StoryHeadPalette kC04Story10HeadPalette{47, 1, 0};") != std::string::npos);
    CHECK(Find(models, "const BoneAffine head = MultiplyBoneAffine(face_head, "
                       "MultiplyBoneAffine(inverse_face_neck, body_neck));") != std::string::npos);
    CHECK(Find(models, "GFS head palette neck nodes differ") != std::string::npos);
    CHECK(Find(models, "GFS head palette head node is the neck") != std::string::npos);
    CHECK(Find(models, "PutBeFloat(raw + (row * 4 + col) * 4, float(head.r[col * 3 + row]));") !=
          std::string::npos);
    CHECK(Find(models, "updated.insert(updated.end(), head_node, head_node + 2);") != std::string::npos);
    CHECK(Find(models, "head_palette = uint8_t(count);") != std::string::npos);
    CHECK(Find(models, "active_map[head_source] = head_palette;") != std::string::npos);
    CHECK(Find(models, "up[2] = 1.0;") != std::string::npos);
    CHECK(Find(models, "const double w = SmoothStep(0.0, 0.28, u);") != std::string::npos);
    CHECK(Find(models, "if (align_neck)") != std::string::npos);
    const size_t c04_story = models.find("{\"character/04/c04_10.gfs\",");
    const size_t c04_story_end = c04_story == std::string::npos ? c04_story : models.find("StorySkin::kKatherine}", c04_story);
    CHECK(c04_story != std::string::npos && c04_story_end != std::string::npos);
    if (c04_story != std::string::npos && c04_story_end != std::string::npos) {
        const std::string recipe = models.substr(c04_story, c04_story_end - c04_story);
        CHECK(Find(recipe, "kC04ToC04Story10Map") != std::string::npos);
        CHECK(Find(recipe, "StoryBodySource::kC03, 1.0f, true, true, true, false, &kC04Story10HeadPalette}") !=
              std::string::npos);
    }
    const size_t c04_cafe = models.find("{\"character/04/c04_00.gfs\",");
    const size_t c04_cafe_end =
        c04_cafe == std::string::npos ? c04_cafe : models.find("StorySkin::kKatherine}", c04_cafe);
    CHECK(c04_cafe != std::string::npos && c04_cafe_end != std::string::npos);
    if (c04_cafe != std::string::npos && c04_cafe_end != std::string::npos) {
        const std::string recipe = models.substr(c04_cafe, c04_cafe_end - c04_cafe);
        CHECK(Find(recipe, "kC04ToC04Story00Map") != std::string::npos);
        CHECK(Find(recipe, "StoryBodySource::kC03, 1.0f, false, true}") != std::string::npos);
    }
    for (const char* path : {"character/06/c06_00.gfs", "character/06/c06_06.gfs"}) {
        const size_t c06_story = models.find(std::string("{\"") + path + "\",");
        const size_t c06_story_end =
            c06_story == std::string::npos ? c06_story : models.find("StorySkin::kOrlando}", c06_story);
        CHECK(c06_story != std::string::npos && c06_story_end != std::string::npos);
        if (c06_story != std::string::npos && c06_story_end != std::string::npos) {
            const std::string recipe = models.substr(c06_story, c06_story_end - c06_story);
            CHECK(Find(recipe, "1.0f, true, false, false, true}") != std::string::npos);
        }
    }
    for (const char* path : {"character/05/c05_00.gfs", "character/05/c05_06.gfs"}) {
        const size_t c05_story = models.find(std::string("{\"") + path + "\",");
        const size_t c05_story_end =
            c05_story == std::string::npos ? c05_story : models.find("StorySkin::kJohnny}", c05_story);
        CHECK(c05_story != std::string::npos && c05_story_end != std::string::npos);
        if (c05_story != std::string::npos && c05_story_end != std::string::npos) {
            const std::string recipe = models.substr(c05_story, c05_story_end - c05_story);
            CHECK(Find(recipe, "kC02ToC05StoryMap") != std::string::npos);
            CHECK(Find(recipe, "1.0f, true}") != std::string::npos);
        }
    }
    for (const char* path : {"character/07/c07_00.gfs", "character/07/c07_04.gfs"}) {
        const size_t c07_story = models.find(std::string("{\"") + path + "\",");
        const size_t c07_story_end =
            c07_story == std::string::npos ? c07_story : models.find("StorySkin::kToby}", c07_story);
        CHECK(c07_story != std::string::npos && c07_story_end != std::string::npos);
        if (c07_story != std::string::npos && c07_story_end != std::string::npos) {
            const std::string recipe = models.substr(c07_story, c07_story_end - c07_story);
            CHECK(Find(recipe, "kC02ToC07StoryMap") != std::string::npos);
            CHECK(Find(recipe, "1.0f, true}") != std::string::npos);
        }
    }
    const size_t c07_puzzle = models.find("const StoryModelPatch patch{\"body\", 3187, kHide07");
    CHECK(c07_puzzle != std::string::npos);
    if (c07_puzzle != std::string::npos) {
        const std::string patch = models.substr(c07_puzzle, 300);
        CHECK(Find(patch, "StoryBodySource::kC02, 1.0f, true};") != std::string::npos);
    }
    const std::string cmake = ReadSource("launcher/CMakeLists.txt");
    CHECK(Find(cmake, "no_clothes_models.cpp") != std::string::npos);
    const std::string root_cmake = ReadSource("CMakeLists.txt");
    CHECK(Find(root_cmake, "src/no_clothes.c") != std::string::npos);
    const std::string translation = ReadSource("launcher/game_translation.cpp");
    CHECK(Find(translation, "no_clothes::ApplyBaseEntry") != std::string::npos);
    CHECK(Find(translation, "with_no_clothes") != std::string::npos);
    const std::string prompts = ReadSource("launcher/controller_prompts_install.cpp");
    CHECK(Find(prompts, "no_clothes::ApplyBaseEntry") != std::string::npos);
    CHECK(Find(prompts, "no_clothes::BuildPatchOverlay") != std::string::npos);
    CHECK(Find(prompts, "CUSA14836") == std::string::npos);
    CHECK(Find(prompts, "only the USA 1.00 build is supported") == std::string::npos);
    CHECK(Find(prompts, "no_clothes_requested && build_label && *build_label") != std::string::npos);
    const std::string overlay = ReadSource("gpu/shim/cfb_overlay.cpp");
    const std::string pad = ReadSource("src/runtime_pad.c");
    const std::string online_menu = ReadSource("src/runtime_online_menu.cpp");
    for (const std::string* source : {&overlay, &pad, &online_menu, &loader}) {
        for (const char* debug : {"no_clothes_scene", "NoClothesScene", "SDL_SCANCODE_F8", "SDL_SCANCODE_F10",
                                  "ui_camera_active", "DEBUG_SAULO"})
            CHECK(Find(*source, debug) == std::string::npos);
    }
    CHECK(Find(models, "wineglass") == std::string::npos);
    for (const char* text : {"GrayscaleDxt1", "HideMeshIfPresent", "StripVincentClothes", "StripRinClothes",
                             "StripRinClothes(out, error)", "StripVincentClothes(original, error)",
                             "CleanVincentBodyTexture", "CleanVincentShadowTexture", "CleanVincentModelTextures",
                             "1.030f, 1.000f, 1.030f"}) {
        CHECK(Find(models, text) != std::string::npos);
    }
    const std::string ptbr = ReadSource("launcher/localization/pt_br_ui_text.cpp");
    CHECK(Find(ptbr, "\nClothes\t") != std::string::npos);
    CHECK(Find(ptbr, "\nNo Clothes\t") != std::string::npos);
    CHECK(Find(ptbr, "Oculta as roupas dos personagens principais") != std::string::npos);
    CHECK(Find(ptbr, "F8") == std::string::npos);
    CHECK(Find(ptbr, "F9") == std::string::npos);
    CHECK(Find(ptbr, "F10") == std::string::npos);
    CHECK(Find(ptbr, "No Clothes: On\t") == std::string::npos);
    const std::string readme = ReadSource("README.md");
    CHECK(Find(readme, "**F8**") == std::string::npos);
    CHECK(Find(readme, "**F9**") == std::string::npos);
    CHECK(Find(readme, "**F10**") == std::string::npos);
    const std::string pages_help = ReadSource("launcher/launcher_pages.cpp");
    CHECK(Find(pages_help, "F8 opens") == std::string::npos);
    CHECK(Find(pages_help, "F9 opens") == std::string::npos);
    CHECK(Find(pages_help, "F10") == std::string::npos);
}

void TestCellphonePhoto() {
    using namespace cfb;
    const std::vector<std::string>& entries = no_clothes::BaseEntryNames();
    for (const char* expected : {"cellphone/cellphone.apk", "cellphone/f_cellphone.apk", "cellphone/g_cellphone.apk",
                                 "cellphone/i_cellphone.apk", "cellphone/s_cellphone.apk"}) {
        bool listed = false;
        for (const std::string& entry : entries) {
            if (entry == expected) listed = true;
        }
        CHECK(listed);
    }

    const auto make_apk = [](std::string_view member_name, const prompts::Bytes& payload) {
        const auto put32 = [](prompts::Bytes& buf, size_t at, uint32_t v) {
            buf[at] = uint8_t(v & 0xFF);
            buf[at + 1] = uint8_t((v >> 8) & 0xFF);
            buf[at + 2] = uint8_t((v >> 16) & 0xFF);
            buf[at + 3] = uint8_t((v >> 24) & 0xFF);
        };
        const size_t data_off = 16 + 0xB0;
        prompts::Bytes apk(data_off + payload.size(), 0);
        put32(apk, 0, 0x20000);
        put32(apk, 4, 1);
        put32(apk, 8, 16);
        put32(apk, 12, 0xB0);
        std::memcpy(apk.data() + 16, member_name.data(), member_name.size());
        put32(apk, 16 + 0x80, uint32_t(payload.size()));
        put32(apk, 16 + 0x98, uint32_t(data_off));
        std::memcpy(apk.data() + data_off, payload.data(), payload.size());
        return apk;
    };

    // ZZZ1-compressed member path (as shipped in Base.cpk cellphone APKs).
    prompts::Bytes compressed_apk =
        make_apk("cellphone/keitai_image003.dds", prompts::Zzz1Compress(prompts::Bytes(16, 0x11)));
    std::string error;
    CHECK(no_clothes::ApplyBaseEntry(fs::path{}, "cellphone/cellphone.APK", compressed_apk, &error));
    std::optional<std::vector<prompts::Member>> members = prompts::ApkMembers(compressed_apk, &error);
    CHECK(members.has_value());
    const prompts::Member* photo = members ? prompts::FindMember(*members, "cellphone/keitai_image003.dds") : nullptr;
    CHECK(photo != nullptr);
    if (photo) {
        const std::span<const uint8_t> stored =
            std::span<const uint8_t>(compressed_apk).subspan(photo->offset, photo->size);
        CHECK(prompts::IsZzz1(stored));
        std::optional<prompts::Bytes> dds = prompts::Zzz1Decompress(stored, 4u << 20, &error);
        CHECK(dds.has_value());
        if (dds) {
            CHECK(dds->size() == 1048704);
            std::optional<prompts::DdsInfo> info = prompts::ReadDds(*dds, &error);
            CHECK(info.has_value() && info->width == 1024 && info->height == 1024);
        }
    }

    // Uncompressed member path preserves uncompressed storage.
    prompts::Bytes raw_apk = make_apk("cellphone/keitai_image003.dds", prompts::Bytes(32, 0x22));
    CHECK(no_clothes::ApplyBaseEntry(fs::path{}, "cellphone/s_cellphone.apk", raw_apk, &error));
    members = prompts::ApkMembers(raw_apk, &error);
    photo = members ? prompts::FindMember(*members, "cellphone/keitai_image003.dds") : nullptr;
    CHECK(photo != nullptr && photo->size == 1048704);

    // Missing member fails cleanly.
    prompts::Bytes missing_apk = make_apk("cellphone/other.dds", prompts::Bytes(16, 0));
    error.clear();
    CHECK(!no_clothes::ApplyBaseEntry(fs::path{}, "cellphone/cellphone.apk", missing_apk, &error));
    CHECK(!error.empty());

    // Event 3D phone prop (Model.cpk::character/99/c99_42_0001.GMD -> gazo.dds) wiring.
    const std::string models = ReadSource("launcher/no_clothes_models.cpp");
    CHECK(Find(models, "\"character/99/c99_42_0001.GMD\"") != std::string::npos);
    CHECK(Find(models, "\"c99_42_gazo.dds.zzz1\"") != std::string::npos);
    CHECK(Find(models, "\"gazo.dds\"") != std::string::npos);
    const std::string launcher_cmake = ReadSource("launcher/CMakeLists.txt");
    CHECK(Find(launcher_cmake, "assets/no_clothes/c99_42_gazo.dds.zzz1") != std::string::npos);
}

void TestPhoneMovie() {
    // Path matching for Rin's e350/020 cellphone video (data/movie2/mov332.usm).
    CHECK(cfb_no_clothes_movie_is_target("/app0/data/movie2/mov332.usm") == 1);
    CHECK(cfb_no_clothes_movie_is_target("data\\movie2\\MOV332.USM") == 1);
    CHECK(cfb_no_clothes_movie_is_target("movie2/mov332.usm") == 1);
    CHECK(cfb_no_clothes_movie_is_target("/app0/data/movie2/mov331.usm") == 0);
    CHECK(cfb_no_clothes_movie_is_target("/app0/data/movie/mov332.usm") == 0);
    CHECK(cfb_no_clothes_movie_is_target("/app0/data/xmovie2/mov332.usm") == 0);
    CHECK(cfb_no_clothes_movie_is_target(nullptr) == 0);

    constexpr uint32_t W = 960, H = 1088, pitch = 1024;
    const auto make_frame = []() {
        std::vector<uint8_t> luma(size_t(pitch) * H, 36);
        std::vector<uint8_t> chroma(size_t(pitch) * (H / 2), 128);
        for (uint32_t uy = 0; uy < H / 2; ++uy) {
            for (uint32_t ux = 0; ux < W / 2; ++ux) {
                chroma[size_t(uy) * pitch + ux * 2] = 125;
                chroma[size_t(uy) * pitch + ux * 2 + 1] = 133;
            }
        }
        const auto fill_rect = [&](uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint8_t y, uint8_t u,
                                   uint8_t v) {
            for (uint32_t py = y0; py < y1; ++py) {
                for (uint32_t px = x0; px < x1; ++px) luma[size_t(py) * pitch + px] = y;
            }
            for (uint32_t uy = y0 / 2; uy < y1 / 2; ++uy) {
                for (uint32_t ux = x0 / 2; ux < x1 / 2; ++ux) {
                    chroma[size_t(uy) * pitch + ux * 2] = u;
                    chroma[size_t(uy) * pitch + ux * 2 + 1] = v;
                }
            }
        };
        fill_rect(260, 480, 420, 860, 165, 128, 129); // clothed torso placeholder
        fill_rect(300, 260, 440, 420, 150, 122, 164); // pink hair
        fill_rect(470, 760, 620, 860, 20, 128, 128);  // black piano keyboard shelf
        return std::pair<std::vector<uint8_t>, std::vector<uint8_t>>(std::move(luma), std::move(chroma));
    };

    const auto uv_at = [](const std::vector<uint8_t>& chroma, uint32_t x, uint32_t y) {
        const size_t at = size_t(y / 2) * pitch + (x / 2) * 2;
        return std::pair<uint8_t, uint8_t>(chroma[at], chroma[at + 1]);
    };

    // Observer skips cleanly when disabled, locked by Online Play, targeting another movie, or without Model.cpk.
    cfb_no_clothes_reset();
    cfb_no_clothes_movie_reset();
    int dec_a = 0, dec_b = 0;
    {
        auto [luma, chroma] = make_frame();
        cfb_no_clothes_set_enabled(0);
        cfb_no_clothes_set_online(0);
        cfb_no_clothes_movie_opened("/app0/data/movie2/mov332.usm", nullptr);
        cfb_no_clothes_movie_frame(&dec_a, luma.data(), chroma.data(), pitch, W, H, 0);
        CHECK(uv_at(chroma, 280, 700).first == 128 && uv_at(chroma, 280, 700).second == 129);

        cfb_no_clothes_set_enabled(1);
        cfb_no_clothes_set_online(1);
        cfb_no_clothes_movie_frame(&dec_a, luma.data(), chroma.data(), pitch, W, H, 33);
        CHECK(uv_at(chroma, 280, 700).first == 128 && uv_at(chroma, 280, 700).second == 129);

        cfb_no_clothes_set_online(0);
        cfb_no_clothes_movie_opened("/app0/data/movie2/mov316.usm", nullptr);
        cfb_no_clothes_movie_frame(&dec_b, luma.data(), chroma.data(), pitch, W, H, 0);
        CHECK(uv_at(chroma, 280, 700).first == 128 && uv_at(chroma, 280, 700).second == 129);
    }

    // When a prepared game's Model.cpk is present, render Rin's real 3D nude model onto a synthetic NV12 frame.
    for (const cfb::GameBuild& build : cfb::SupportedBuilds()) {
        const fs::path app0 = fs::path(CFB_SOURCE_DIR) / "game" / "prepared" / build.folder;
        std::error_code ec;
        if (!fs::is_regular_file(app0 / "data" / "Model.cpk", ec)) continue;
        auto [luma, chroma] = make_frame();
        cfb_no_clothes_movie_reset();
        cfb_no_clothes_set_enabled(1);
        cfb_no_clothes_set_online(0);
        cfb_no_clothes_movie_configure(app0.string().c_str());
        cfb_no_clothes_movie_opened("/app0/data/movie2/mov332.usm", nullptr);
        cfb_no_clothes_movie_frame(&dec_a, luma.data(), chroma.data(), pitch, W, H, 0);

        size_t skin_px = 0;
        for (uint32_t y = 500; y < 860; y += 4) {
            for (uint32_t x = 220; x < 440; x += 4) {
                const auto [u, v] = uv_at(chroma, x, y);
                if (luma[size_t(y) * pitch + x] >= 120 && u <= 122 && v >= 139) ++skin_px;
            }
        }
        CHECK(skin_px > 200);                                         // 3D nude body rendered onto torso/hips
        CHECK(luma[size_t(800) * pitch + 520] == 20);                 // black piano shelf kept in front
        CHECK(uv_at(chroma, 360, 320).second == 164);                 // pink hair preserved
        cfb_no_clothes_movie_frame(&dec_a, nullptr, nullptr, 0, 0, 0, 0);
        break;
    }
    cfb_no_clothes_movie_reset();
    cfb_no_clothes_reset();

    // Production wiring in loader.c and CMakeLists.txt (shared by Windows and Linux).
    const std::string loader = ReadSource("src/loader.c");
    CHECK(Find(loader, "cfb_no_clothes_movie_configure") != std::string::npos);
    CHECK(Find(loader, "cfb_no_clothes_movie_opened") != std::string::npos);
    CHECK(Find(loader, "cfb_no_clothes_movie_frame") != std::string::npos);
    const std::string root_cmake = ReadSource("CMakeLists.txt");
    CHECK(Find(root_cmake, "src/no_clothes_movie.cpp") != std::string::npos);
}

// The real executables, read only, when prepared images are present: every site checks out after the relocations.
void TestRealImage() {
    size_t checked = 0;
    for (const cfb::GameBuild& build : cfb::SupportedBuilds()) {
        const fs::path file = fs::path(CFB_SOURCE_DIR) / "build" / "image" / build.folder / "boot.bin";
        std::error_code ec;
        if (!fs::is_regular_file(file, ec)) continue;
        ++checked;
        std::ifstream in(file, std::ios::binary);
        const auto read64 = [&]() {
            uint64_t value = 0;
            in.read(reinterpret_cast<char*>(&value), 8);
            return value;
        };
        char magic[8] = {};
        in.read(magic, 8);
        CHECK(std::memcmp(magic, "CFBBOOT1", 8) == 0);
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
        std::vector<uint64_t> targets, values;
        for (uint64_t i = 0; i < relocations; ++i) {
            const uint64_t target = read64(), kind = read64(), value = read64();
            read64();
            if (kind == 0) {
                targets.push_back(target);
                values.push_back(value);
            }
        }
        Image image(size);
        in.read(reinterpret_cast<char*>(image.data()), std::streamsize(size));
        CHECK(bool(in));
        if (!in) return;
        const uint64_t base = reinterpret_cast<uintptr_t>(image.data());
        for (size_t i = 0; i < targets.size(); ++i) {
            if (targets[i] + 8 <= image.size()) Put64(image, targets[i], base + values[i]);
        }
        const CfbNoClothesSites* sites = cfb_no_clothes_sites(cfb::ExecutableFamily(build));
        CHECK(sites != nullptr);
        if (!sites) {
            cfb_no_clothes_reset();
            continue;
        }
        size_t count = 0;
        const CfbLocator* locators = cfb_no_clothes_locators(&count);
        for (size_t i = 0; i < count; ++i) {
            size_t hits = 0;
            for (uint64_t at = 0; at + locators[i].count <= image.size() && hits < 2; ++at) {
                hits += cfb_pattern_at(image.data(), image.size(), at, locators[i].pattern, locators[i].count) != 0;
            }
            CHECK(hits == 1);
        }
        cfb_no_clothes_reset();
        char error[160] = "";
        const uint64_t handler = reinterpret_cast<uintptr_t>(&cfb_no_clothes_read_geometry);
        const bool installed = cfb_no_clothes_install(image.data(), image.size(), sites, handler, error, sizeof(error));
        CHECK(installed);
        if (!installed) std::printf("  %s (%s)\n", error, build.label);
        CHECK(installed && cfb_no_clothes_uninstall(image.data(), image.size(), sites, handler));
        cfb_no_clothes_reset();
    }
    if (!checked) std::puts("no prepared boot image: the real executable was not checked");
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::error_code ec;
    const fs::path base =
        fs::weakly_canonical(fs::temp_directory_path(ec), ec) / (std::string(kRootPrefix) + std::to_string(_getpid()));
    if (!SafeRoot(base) || (fs::exists(base, ec) && !fs::remove_all(base, ec)) || !fs::create_directories(base, ec)) {
        std::printf("FAIL: could not create an isolated temporary folder\n");
        return 1;
    }
    TestSites();
    TestIdentify();
    TestToggle();
    TestInspect();
    TestInstall();
    TestReadWrapper();
    TestSetting(base);
    TestWiring();
    TestCellphonePhoto();
    TestPhoneMovie();
    TestRealImage();
    if (SafeRoot(base)) fs::remove_all(base, ec);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
