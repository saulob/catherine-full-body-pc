// No Clothes (src/no_clothes.c, launcher/no_clothes_models.cpp): the geometry reader slot on a synthetic image of the
// supported executable's sites and, when present, the real boot image; the identified parts and Online Play; the
// launcher setting and the model overlay wiring; the F9 scene list hook. Synthetic data only, in an isolated temporary
// folder.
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
#include "no_clothes.h"
#include "no_clothes_scenes.h"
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

void TestSceneList() {
    cfb_no_clothes_scenes_reset();
    const size_t count = cfb_no_clothes_scene_count();
    CHECK(count == 14);
    CHECK(std::string(cfb_no_clothes_scene_section(0)) == "Estágios");
    CHECK(std::string(cfb_no_clothes_scene_label(0)).find("Tela de título") != std::string::npos);
    CfbNoClothesSceneRequest request{};
    CHECK(cfb_no_clothes_scene_build(0, &request) && request.scene == 2 && request.length == 0 && request.delay == 2 &&
          request.pre_global == 0);
    CHECK(cfb_no_clothes_scene_build(1, &request) && request.scene == 17 && request.length == 0x30 &&
          request.params[0] == 1 && request.pre_global == 5 && request.delay == 2);
    CHECK(!cfb_no_clothes_scene_build(count, &request));
    bool event = false;
    for (size_t i = 2; i < count; ++i) {
        if (std::string(cfb_no_clothes_scene_label(i)).find("e001/011") == std::string::npos) continue;
        event = true;
        CHECK(std::string(cfb_no_clothes_scene_section(i)) == "Cinematics (Eventos)");
        CHECK(cfb_no_clothes_scene_build(i, &request) && request.scene == 24 && request.length == 6 &&
              request.params[0] == 1 && request.params[1] == 0 && request.params[2] == 11 && request.params[3] == 0 &&
              request.params[4] == 1 && request.params[5] == 0 && request.delay == 8);
    }
    CHECK(event);
    CHECK(!cfb_no_clothes_scene_request(0));
    static const uint8_t task_update[38] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x18,
        0x4c, 0x8d, 0x25, 0x38, 0x34, 0x95, 0x00, 0xc5, 0xfa, 0x11, 0x45, 0xc4, 0x41, 0x80, 0x8c, 0x24,
        0xa0, 0x1d, 0x00, 0x00, 0x01,
    };
    static const uint8_t menu_confirm[15] = {0x48, 0x8d, 0x05, 0x25, 0xd7, 0x60, 0x00, 0x0f,
                                             0xb7, 0x00, 0x3d, 0xff, 0xff, 0x00, 0x00};
    static const uint8_t event_exit_args[14] = {0xbf, 0x0b, 0x00, 0x00, 0x00, 0x31, 0xf6,
                                                0x31, 0xd2, 0xb9, 0x05, 0x00, 0x00, 0x00};
    Image image(0xb3cd40, 0);
    std::memcpy(image.data() + 0x3f22f0, task_update, sizeof(task_update));
    std::memcpy(image.data() + 0x38a132, menu_confirm, sizeof(menu_confirm));
    std::memcpy(image.data() + 0xaabe9, event_exit_args, sizeof(event_exit_args));
    image[0xdf170] = 0xc3;
    CHECK(!cfb_no_clothes_scenes_install(image.data(), image.size(), "CUSA15036-1.00", 0));
    CHECK(!cfb_no_clothes_scenes_install(image.data(), image.size(), kBuild, 1));
    Image bad_menu = image;
    bad_menu[0x38a132] ^= 0xff;
    CHECK(!cfb_no_clothes_scenes_install(bad_menu.data(), bad_menu.size(), kBuild, 0));
    Image bad_event = image;
    bad_event[0xaabe9] ^= 0xff;
    CHECK(!cfb_no_clothes_scenes_install(bad_event.data(), bad_event.size(), kBuild, 0));
    CHECK(cfb_no_clothes_scenes_install(image.data(), image.size(), kBuild, 0));
    CHECK(cfb_no_clothes_scenes_install(image.data(), image.size(), kBuild, 0));
    CHECK(cfb_no_clothes_scenes_installed() && cfb_no_clothes_scenes_enabled());
    CHECK(cfb_no_clothes_scene_request(0) && cfb_no_clothes_scenes_pending());
    CHECK(cfb_no_clothes_scenes_take_pending(&request) && request.scene == 2 && request.length == 0);
    CHECK(!cfb_no_clothes_scenes_pending());
    CHECK(cfb_no_clothes_scene_request(2) && cfb_no_clothes_scenes_take_pending(&request) && request.scene == 24 &&
          request.length == 6 && request.params[2] == 11 && request.params[4] == 1);
    CHECK(cfb_no_clothes_scene_request(0) && cfb_no_clothes_scene_menu_take());
    CHECK(!cfb_no_clothes_scenes_pending() && !cfb_no_clothes_scene_menu_take());
    CHECK(cfb_no_clothes_scene_request(2) && cfb_no_clothes_scene_menu_take());
    CHECK(cfb_no_clothes_scene_request(0) && !cfb_no_clothes_scene_menu_take());
    CHECK(!cfb_no_clothes_scenes_pending() && !cfb_no_clothes_scene_menu_take());
    CHECK(image[0x38a132] == 0xff && image[0x38a133] == 0x25 && image[0x38a134] == 0 &&
          image[0x38a135] == 0 && image[0x38a136] == 0 && image[0x38a137] == 0 && image[0x38a140] == 0x90);
    CHECK(image[0xaabe9] == 0xff && image[0xaabea] == 0x25 && image[0xaabeb] == 0 && image[0xaabec] == 0 &&
          image[0xaabed] == 0 && image[0xaabee] == 0 && image[0xaabf7] == 0xe8 && image[0xaabf8] == 0x74);
    cfb_no_clothes_scenes_set_enabled(0);
    CHECK(!cfb_no_clothes_scenes_enabled() && !cfb_no_clothes_scene_request(0));
    cfb_no_clothes_scenes_reset();
    CHECK(!cfb_no_clothes_scenes_installed() && !cfb_no_clothes_scenes_enabled());

    // The gameplay probe already redirects the task scheduler to its thunk; the F9 hook chains through it.
    const auto probed_image = [&] {
        Image image(0xb3cd40, 0);
        std::memcpy(image.data() + 0x3f22f0, task_update, sizeof(task_update));
        std::memcpy(image.data() + 0x38a132, menu_confirm, sizeof(menu_confirm));
        std::memcpy(image.data() + 0xaabe9, event_exit_args, sizeof(event_exit_args));
        uint8_t* thunk = image.data() + 0x200000;
        static const uint8_t head[] = {0x48, 0x8d, 0x64, 0x24, 0x80, 0x9c, 0xf0, 0x48, 0x83, 0x05};
        static const uint8_t keep[] = {0x48, 0x89, 0x3d};
        static const uint8_t restore[] = {0x48, 0x8d, 0xa4, 0x24, 0x80, 0x00, 0x00, 0x00};
        static const uint8_t jump[] = {0xff, 0x25, 0, 0, 0, 0};
        std::memcpy(thunk, head, sizeof(head));
        thunk[14] = 1;
        std::memcpy(thunk + 15, keep, sizeof(keep));
        thunk[22] = 0x9d;
        std::memcpy(thunk + 23, restore, sizeof(restore));
        std::memcpy(thunk + 31, task_update, 17);
        std::memcpy(thunk + 48, jump, sizeof(jump));
        const uint64_t back = reinterpret_cast<uintptr_t>(image.data() + 0x3f22f0 + 17);
        std::memcpy(thunk + 54, &back, sizeof(back));
        uint8_t trampoline[14] = {0xff, 0x25, 0, 0, 0, 0};
        const uint64_t thunk_address = reinterpret_cast<uintptr_t>(thunk);
        std::memcpy(trampoline + 6, &thunk_address, sizeof(thunk_address));
        std::memcpy(image.data() + 0x3f22f0, trampoline, sizeof(trampoline));
        return image;
    };
    Image invalid = probed_image();
    uint64_t wrong_back = reinterpret_cast<uintptr_t>(invalid.data() + 0x3f22f0 + 20);
    std::memcpy(invalid.data() + 0x200000 + 54, &wrong_back, sizeof(wrong_back));
    CHECK(!cfb_no_clothes_scenes_install(invalid.data(), invalid.size(), kBuild, 0));
    CHECK(!cfb_no_clothes_scenes_installed());
    Image probed = probed_image();
    CHECK(cfb_no_clothes_scenes_install(probed.data(), probed.size(), kBuild, 0));
    CHECK(cfb_no_clothes_scenes_installed() && cfb_no_clothes_scenes_enabled());
    CHECK(probed[0x3f22f0] == 0x49 && probed[0x3f22f1] == 0xbb && probed[0x3f22f0 + 10] == 0x41 &&
          probed[0x3f22f0 + 11] == 0xff && probed[0x3f22f0 + 12] == 0xe3);
    CHECK(probed[0x3f22f0 + 14] == 0x83 && probed[0x3f22f0 + 15] == 0xec && probed[0x3f22f0 + 16] == 0x18);
    cfb_no_clothes_scenes_reset();
}

std::string ReadSource(const char* relative) {
    std::ifstream in(fs::path(CFB_SOURCE_DIR) / relative, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

size_t Find(const std::string& text, const char* what) { return text.find(what); }

void TestWiring() {
    const std::string loader = ReadSource("src/loader.c");
    const size_t online_start = Find(loader, "runtime_online_start(engine_hz);");
    const size_t install = Find(loader, "install_no_clothes(image,size,game_build.key,settings_file);");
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
    for (const char* text : {"character/03/c03_03.gfs", "patch/character/eroglass/c04_40.gfs",
                             "patch/character/eroglass/c05_40.gfs", "patch/character/eroglass/c06_40.gfs",
                             "patch/character/eroglass/c07_40.gfs", "patch/character/eroglass/c07_44.gfs",
                             "patch/character/eroglass/c08_40.gfs", "patch/character/eroglass/c09_40.gfs",
                             "patch/character/eroglass/c09_41.gfs", "patch/character/eroglass/c09_42.gfs",
                             "patch/character/eroglass/c20_40.gfs", "c09_40_390.dds",
                             "field/obj/m091_002.GMD", "field/obj/m091_003.GMD", "field/obj/m091_004.GMD",
                             "field/obj/m091_005.GMD", "vin_body01FB_title_c.dds", "catharin_body_title_FB.dds",
                             "lover_body.dds", "BuildRinTitleModel", "BuildTitle004Model",
                             "BuildTitle005Model", "BuildTitle002Model", "BuildC02SpecialModel",
                             "BuildC02SelectModel", "BuildC02PuzzleModel", "skin_body_aMt",
                             "catharin_skinHD_t01FB.dds", "PaintSkinDds", "CleanSourceSkinDds",
                             "c04_40_body.dds", "LocateMaterialTexture", "AddTextureInGfs",
                             "SetMaterialTextureReference", "BuildC03SelectModel", "BuildC04SelectModel",
                             "BuildC20SelectModel", "BuildC03PuzzleModel", "BuildC04PuzzleModel",
                             "BuildC20PuzzleModel", "ApplyBaseEntry", "BuildPatchOverlay",
                             "kC03ToRinPuzzleMap", "kC04ToSelectMap", "kC02ToTitleMap",
                             "kC02ToSheepMap", "kC02ToPuzzleMap", "kC02ToSpecialMap",
                             "kC02ToSelectMap", "title/c02_characterselect_sheep.GMD",
                             "patch/character/puzzle/c02_30.gfs"}) {
        CHECK(Find(models, text) != std::string::npos);
    }
    const std::string cmake = ReadSource("launcher/CMakeLists.txt");
    CHECK(Find(cmake, "no_clothes_models.cpp") != std::string::npos);
    const std::string root_cmake = ReadSource("CMakeLists.txt");
    CHECK(Find(root_cmake, "src/no_clothes_scenes.c") != std::string::npos);
    const std::string translation = ReadSource("launcher/game_translation.cpp");
    CHECK(Find(translation, "no_clothes::ApplyBaseEntry") != std::string::npos);
    CHECK(Find(translation, "with_no_clothes") != std::string::npos);
    const std::string prompts = ReadSource("launcher/controller_prompts_install.cpp");
    CHECK(Find(prompts, "no_clothes::ApplyBaseEntry") != std::string::npos);
    CHECK(Find(prompts, "no_clothes::BuildPatchOverlay") != std::string::npos);
    CHECK(Find(loader, "cfb_no_clothes_scenes_install") != std::string::npos);
    const std::string overlay = ReadSource("gpu/shim/cfb_overlay.cpp");
    CHECK(Find(overlay, "NoClothesSceneList") != std::string::npos);
    CHECK(Find(overlay, "cfb_no_clothes_scene_request") != std::string::npos);
    CHECK(Find(overlay, "SDL_SCANCODE_F9") != std::string::npos);
    const std::string online_menu = ReadSource("src/runtime_online_menu.cpp");
    const size_t main_menu = Find(online_menu, "const bool main_menu = cfb_exit_game_main_menu(");
    const size_t scene_take = Find(online_menu, "if (main_menu && cfb_no_clothes_scene_menu_take && "
                                                "cfb_no_clothes_scene_menu_take())");
    CHECK(main_menu != std::string::npos && scene_take != std::string::npos && main_menu < scene_take);
    CHECK(Find(models, "wineglass") == std::string::npos);
    for (const char* text : {"GrayscaleDxt1", "HideMeshIfPresent", "StripVincentClothes", "StripRinClothes",
                             "StripRinClothes(out, error)", "StripVincentClothes(original, error)",
                             "CleanVincentBodyTexture", "CleanVincentShadowTexture", "CleanVincentModelTextures",
                             "0.958f, 0.920f, 0.941f"}) {
        CHECK(Find(models, text) != std::string::npos);
    }
    const std::string scenes = ReadSource("src/no_clothes_scenes.c");
    for (const char* text : {"g_event_return_title", "build_event_return_stub", "No Clothes F9 event return",
                             "kEventExitArgsRva = 0xaabe9", "F9 scene %d ignored while an event is playing"}) {
        CHECK(Find(scenes, text) != std::string::npos);
    }

    const std::string ptbr = ReadSource("launcher/localization/pt_br_ui_text.cpp");
    CHECK(Find(ptbr, "\nClothes\t") != std::string::npos);
    CHECK(Find(ptbr, "\nNo Clothes\t") != std::string::npos);
    CHECK(Find(ptbr, "Oculta as roupas dos personagens principais") != std::string::npos);
    CHECK(Find(ptbr, "F9 abre uma lista de estágios e cinematics") != std::string::npos);
    CHECK(Find(ptbr, "No Clothes: On\t") == std::string::npos);
}

// The real executable, read only, when the prepared image is present: every site checks out after the relocations.
void TestRealImage() {
    const fs::path file = fs::path(CFB_SOURCE_DIR) / "build" / "image" / kBuild / "boot.bin";
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) {
        std::puts("no prepared boot image: the real executable was not checked");
        return;
    }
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
    const CfbNoClothesSites* sites = cfb_no_clothes_sites(kBuild);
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
    if (!installed) std::printf("  %s\n", error);
    CHECK(installed && cfb_no_clothes_uninstall(image.data(), image.size(), sites, handler));
    cfb_no_clothes_reset();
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
    TestSceneList();
    TestWiring();
    TestRealImage();
    if (SafeRoot(base)) fs::remove_all(base, ec);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
