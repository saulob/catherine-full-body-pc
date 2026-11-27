// The in-memory changes to the supported executable (src/game_patch.c, src/render_resolution.c, src/skip_intro.c) on a
// synthetic image holding the verified instructions at their offsets, their settings in an isolated temporary folder,
// and how the loader and the presenter use them.
#include <process.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "cfb_launcher.h"
#include "cfb_title.h"
#include "game_patch.h"
#include "render_resolution.h"
#include "settings.h"
#include "skip_intro.h"
#include "utf8.h"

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
constexpr uint64_t kImageSize = 0xbb0000;
constexpr uint64_t kScreenRoutine = 0x1122334455667788;

std::vector<uint8_t> Hex(const char* text) {
    std::vector<uint8_t> bytes;
    std::istringstream in(text);
    for (std::string byte; in >> byte;) bytes.push_back(uint8_t(std::stoul(byte, nullptr, 16)));
    return bytes;
}

void Put(std::vector<uint8_t>& image, uint64_t at, const std::vector<uint8_t>& bytes) {
    std::copy(bytes.begin(), bytes.end(), image.begin() + std::ptrdiff_t(at));
}

void PutText(std::vector<uint8_t>& image, uint64_t at, const char* text) {
    std::memcpy(image.data() + at, text, std::strlen(text) + 1);
}

uint32_t U32(const std::vector<uint8_t>& image, uint64_t at) {
    uint32_t value;
    std::memcpy(&value, image.data() + at, sizeof(value));
    return value;
}

uint64_t U64(const std::vector<uint8_t>& image, uint64_t at) {
    uint64_t value;
    std::memcpy(&value, image.data() + at, sizeof(value));
    return value;
}

// The supported build's instructions and data at the offsets the site tables name; everything else is zero.
std::vector<uint8_t> SupportedImage() {
    std::vector<uint8_t> image(kImageSize, 0);
    // Render resolution: the start-up settings copy, the settings, the reflection target, the two heap readers and the
    // GPU heap size.
    Put(image, 0xe178c, Hex("be 98 00 00 00 48 89 df 49 8b 06 48 89 45 e8 e8 90 10 32 00 c5 fc 10 05 b8 b5 4c 00 48 8d "
                            "0d e1 b5 4c 00 48 8d 15 d4 b5 4c 00 48 b8 00 00 00 04 1e 00 00 00"));
    Put(image, 0x5acd60, Hex("00 00 00 00 80 07 00 00 38 04 00 00 20 00 00 00 1e 00 00 00 00 00 00 00 00 00 00 40 00 00 "
                             "00 02"));
    Put(image, 0x40a84d, Hex("4c 8d 05 ca 1a 2c 00 bf 80 07 00 00 be 38 04 00 00 ba 0c c7 fa 00 31 c9 48 89 83 a8 16 00 "
                             "00 e8 7f 95 00 00"));
    PutText(image, 0x6cc31e, "reflectionMap");
    Put(image, 0x415c2b, Hex("4c 8b 35 56 9a 42 00 48 8d 0d 1f a5 55 00 49 8b 06 48 89 45 e8 48 c7 45 e0 00 00 00 00 48 "
                             "8b 19 e8"));
    Put(image, 0x4024bb, Hex("e8 80 2c 18 00 48 89 c3 48 8d 05 8e dc 56 00 4c 8d 0d b7 17 7a 00 31 ff b9 00 00 20 00 45 "
                             "31 c0 4c 89 f6 48 2b 18 48 81 c3 00 00 f0 ff"));
    Put(image, 0x970158, Hex("00 00 00 80 00 00 00 00"));
    // The 2D layer's screen: the size getters and the safe area query after them, the frame's half size and the
    // target-bind screen size, with the 0.5 and 1.0 they load.
    Put(image, 0x40cf00, Hex("48 8d 05 89 6f 79 00 8b 40 50 c3 90 90 90 90 90 48 8d 05 79 6f 79 00 8b 40 54 c3 90 90 90 90 "
                             "90 48 8d 05 19 88 93 00 48 8d 15 62 6f 79 00 c5 fa 2c 88 94 1c 00 00"));
    Put(image, 0x40bb0e, Hex("4c 8d 25 7b 83 79 00 89 fb 4d 8b b4 24 08 01 00 00 4c 89 f7 e8 99 c2 00 00 48 b8 00 00 80 "
                             "3f 00 00 00 3f 41 c7 86 14 03 00 00 ff ff ff ff 41 c7 86 78 05 00 00 ff ff ff ff c5 fa 10 0d "
                             "c5 05 2c 00 c5 fa 10 15 c1 05 2c 00 4c 8d 3d e2 9b 93 00 48 63 db 49 89 46 10 41 8b 44 24 "
                             "50 c4 e1 fa 2a c0 c5 fa 59 c1 c4 c1 7a 11 46 18 41 8b 44 24 54 c4 e1 e2 2a c0 c5 fa 59 c1 "
                             "c4 c1 7a 11 46 1c"));
    Put(image, 0x417df0, Hex("c5 fa 10 15 f8 45 2b 00 48 b8 00 00 80 3f 00 00 00 3f 48 89 47 10 c5 fa 59 da c5 f2 59 d2 "
                             "c5 fa 11 5f 18 c5 fa 10 1d d9 45 2b 00 c5 fa 11 57 1c c5 fa 11 87 60 03 00 00 c5 fa 11 8f "
                             "64 03 00 00 c5 e2 5e c0 c5 e2 5e c9 c5 fa 11 87 68 03 00 00 c5 fa 11 8f 6c 03 00 00 80 8f "
                             "14 03 00 00 01 c3"));
    Put(image, 0x6cc114, Hex("00 00 00 3f 00 00 80 3f"));
    Put(image, 0x6cc3f0, Hex("00 00 00 3f 00 00 80 3f"));
    // Skip Intro: the title sequence's logo loads and calls, the opening and attract movie calls, the code after a
    // movie that played to its end, the logo and movie players, and the logo names.
    Put(image, 0x3878be, Hex("48 8d 3d 63 55 2d 00 be 01 00 00 00 31 d2 e8 ff 69 06 00"));
    Put(image, 0x38792c, Hex("48 8d 3d 0a 55 2d 00 be 01 00 00 00 31 d2 e8 91 69 06 00"));
    Put(image, 0x387967, Hex("4c 89 e7 48 89 de 49 89 c5 e8 9b 05 00 00 48 89 df e8 63 6c 06 00"));
    Put(image, 0x3879c4, Hex("4c 89 e7 4c 89 ee e8 41 05 00 00 4c 89 ef e8 09 6c 06 00"));
    Put(image, 0x387a07, Hex("be 96 00 00 00 c5 f0 57 c9 b9 01 00 00 00 41 b8 0c 0d 00 00 41 b9 d3 02 00 00 4c 89 e7 c5 "
                             "fa 11 45 94 c5 fa 10 05 5f 52 2d 00 e8 ea 06 00 00 4c 8b 2d 4b 7c 4b 00 84 c0 0f 84 fe 00 "
                             "00 00"));
    Put(image, 0x387b43, Hex("48 8d 05 12 fd 60 00 48 8d 0d 0d fd 60 00 66 c7 00 ff ff 66 c7 01 ff ff 45 84 f6 74 40"));
    Put(image, 0x387cdc, Hex("be 17 00 00 00 c5 f8 57 c0 c5 f0 57 c9 31 c9 41 b8 ff ff ff ff 41 b9 ff ff ff ff 4c 89 e7 "
                             "48 89 da e8 1e 04 00 00"));
    Put(image, 0x387f10, Hex("55 48 89 e5 41 57 41 56 41 55 41 54 53 48 83 ec 58"));
    Put(image, 0x388120, Hex("55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec b8 00 00 00"));
    Put(image, 0x38848a, Hex("48 8d 05 47 47 7b 00 48 8b 95 28 ff ff ff 31 f6 c5 f8 57 c0 45 31 f6 48 8b 38"));
    Put(image, 0x388581, Hex("44 89 f0"));
    PutText(image, 0x65ce28, "title/ATLUS_logo.dds");
    PutText(image, 0x65ce3d, "title/cri_logo.dds");
    return image;
}

const CfbResolution& Resolution(const char* key) {
    return cfb_resolutions[cfb_resolution_index(key)];
}

bool Plan(const std::vector<uint8_t>& image, const char* key, CfbPatchSet& set, std::string* why = nullptr) {
    char error[256] = "";
    const int ok = cfb_resolution_plan(image.data(), image.size(), cfb_resolution_sites(kBuild), &Resolution(key),
                                       kScreenRoutine, &set, error, sizeof(error));
    if (why) *why = error;
    return ok != 0;
}

bool PlanSkip(const std::vector<uint8_t>& image, CfbPatchSet& set, std::string* why = nullptr) {
    char error[256] = "";
    const int ok = cfb_skip_intro_plan(image.data(), image.size(), cfb_skip_intro_sites(kBuild), &set, error, sizeof(error));
    if (why) *why = error;
    return ok != 0;
}

bool Apply(std::vector<uint8_t>& image, const CfbPatchSet& set, std::string* why = nullptr) {
    char error[256] = "";
    const int ok = cfb_patch_apply(image.data(), image.size(), &set, error, sizeof(error));
    if (why) *why = error;
    return ok != 0;
}

void TestPresets() {
    CHECK(CFB_RESOLUTION_COUNT == 6);
    const struct {
        const char* key;
        int width, height;
    } expected[] = {{"native", 1920, 1080}, {"480p", 854, 480},    {"720p", 1280, 720},
                    {"1440p", 2560, 1440},  {"1800p", 3200, 1800}, {"4K", 3840, 2160}};
    for (int i = 0; i < CFB_RESOLUTION_COUNT; ++i) {
        CHECK(std::string(cfb_resolutions[i].key) == expected[i].key && cfb_resolutions[i].width == expected[i].width &&
              cfb_resolutions[i].height == expected[i].height && cfb_resolution_find(expected[i].key) == i);
    }
    CHECK(cfb_resolution_find("8K") == -1 && cfb_resolution_find("") == -1 && cfb_resolution_find(nullptr) == -1);
    CHECK(cfb_resolution_index("8K") == 0 && cfb_resolution_index(nullptr) == 0 && cfb_resolution_index("4k") == 0);
    CHECK(cfb_resolution_sites(kBuild) && !cfb_resolution_sites("CUSA00000-1.00") && !cfb_resolution_sites(nullptr));
    CHECK(cfb_skip_intro_sites(kBuild) && !cfb_skip_intro_sites("CUSA14836-1.01") && !cfb_skip_intro_sites(nullptr));
}

// The GPU heap grows with the pixels above native, in 2 MiB steps, enough for 160 bytes a pixel; never below native.
void TestHeapGrowth() {
    constexpr uint64_t kStep = uint64_t(2) << 20;
    CHECK(cfb_resolution_heap_growth(1920, 1080) == 0 && cfb_resolution_heap_growth(854, 480) == 0 &&
          cfb_resolution_heap_growth(1280, 720) == 0);
    CHECK(cfb_resolution_heap_growth(2560, 1440) == uint64_t(248) << 20);
    CHECK(cfb_resolution_heap_growth(3200, 1800) == uint64_t(564) << 20);
    CHECK(cfb_resolution_heap_growth(3840, 2160) == uint64_t(950) << 20);
    for (const auto& [w, h] : {std::pair{2560, 1440}, {3200, 1800}, {3840, 2160}, {1921, 1080}, {8192, 8192}}) {
        const uint64_t growth = cfb_resolution_heap_growth(w, h);
        const uint64_t needed = (uint64_t(w) * uint64_t(h) - 1920u * 1080u) * 160u;
        CHECK(growth % kStep == 0 && growth >= needed && growth - needed < kStep);
    }
    CHECK(cfb_resolution_heap_growth(8192, 8192) < (uint64_t(16) << 30));
    for (const auto& [w, h] : {std::pair{0, 0}, {-1920, 1080}, {1920, -1}, {8193, 1080}, {1920, 8193}, {INT32_MAX, INT32_MAX}}) {
        CHECK(cfb_resolution_heap_growth(w, h) == 0);
    }
}

bool Bytes(const std::vector<uint8_t>& image, uint64_t at, const char* hex) {
    const std::vector<uint8_t> bytes = Hex(hex);
    return std::equal(bytes.begin(), bytes.end(), image.begin() + std::ptrdiff_t(at));
}

// Native changes nothing. Every other preset changes the render size, the reflection target, above native the GPU heap,
// and the 2D layer's screen (getters answer 1920x1080, the frame's half size, the target-bind screen size), nothing else:
// the fixed-size targets (tone map, luminance, shadows) and the UI's own sizes keep their bytes.
void TestResolutionPlans() {
    const std::vector<uint8_t> original = SupportedImage();
    CfbPatchSet set;
    CHECK(Plan(original, "native", set) && set.count == 0);
    for (const char* key : {"480p", "720p", "1440p", "1800p", "4K"}) {
        std::vector<uint8_t> image = original;
        const CfbResolution& r = Resolution(key);
        CHECK(Plan(image, key, set) && set.count == (r.width * r.height > 1920 * 1080 ? 10u : 9u));
        CHECK(Apply(image, set));
        CHECK(U32(image, 0x5acd64) == uint32_t(r.width) && U32(image, 0x5acd68) == uint32_t(r.height));
        CHECK(U32(image, 0x40a855) == uint32_t(r.width) && U32(image, 0x40a85a) == uint32_t(r.height));
        CHECK(U64(image, 0x970158) == 0x80000000u + cfb_resolution_heap_growth(r.width, r.height));
        CHECK(U32(image, 0x5acd60) == 0 && U32(image, 0x5acd6c) == 32 && U32(image, 0x5acd70) == 30 &&
              U32(image, 0x5acd78) == 0x40000000u && U32(image, 0x5acd7c) == 0x02000000u);
        CHECK(Bytes(image, 0x40cf00, "b8 80 07 00 00 c3 0f 1f 44 00 00") &&
              Bytes(image, 0x40cf10, "b8 38 04 00 00 c3 0f 1f 44 00 00"));
        CHECK(Bytes(image, 0x40bb65, "b8 80 07 00 00 c4 e1 fa 2a c0") && Bytes(image, 0x40bb79, "b8 38 04 00 00"));
        CHECK(Bytes(image, 0x417df0, "ff 25 00 00 00 00") && U64(image, 0x417df6) == kScreenRoutine &&
              std::equal(image.begin() + 0x417dfe, image.begin() + 0x417e50, original.begin() + 0x417dfe));
        CHECK(Bytes(image, 0x40cf20, "48 8d 05 19 88 93 00"));
        std::vector<bool> planned(kImageSize, false);
        std::size_t planned_bytes = 0;
        for (std::size_t i = 0; i < set.count; ++i) {
            for (uint8_t b = 0; b < set.items[i].length; ++b) planned[set.items[i].offset + b] = true;
            planned_bytes += set.items[i].length;
        }
        std::size_t changed = 0, unplanned = 0;
        for (uint64_t i = 0; i < kImageSize; ++i) {
            changed += image[i] != original[i];
            unplanned += image[i] != original[i] && !planned[i];
        }
        CHECK(changed > 0 && unplanned == 0 && planned_bytes <= 4 * 4 + 8 + 2 * 11 + 2 * 5 + 14);
        std::string why;
        CHECK(!Apply(image, set, &why) && why.find("unexpected original bytes") != std::string::npos);
        CHECK(!Plan(image, key, set) && set.count == 0);
    }
    CfbPatchSet unused;
    char error[128];
    CHECK(!cfb_resolution_plan(original.data(), original.size(), cfb_resolution_sites(kBuild), nullptr, kScreenRoutine,
                               &unused, error, sizeof(error)));
    const CfbResolution unlisted = {"4K", "4K", 3840, 2160};
    CHECK(!cfb_resolution_plan(original.data(), original.size(), cfb_resolution_sites(kBuild), &unlisted, kScreenRoutine,
                               &unused, error, sizeof(error)));
    CHECK(!cfb_resolution_plan(original.data(), original.size(), cfb_resolution_sites(kBuild), &Resolution("1440p"), 0,
                               &unused, error, sizeof(error)) &&
          unused.count == 0 && std::string(error) == "no UI canvas routine");
    CHECK(cfb_resolution_plan(original.data(), original.size(), cfb_resolution_sites(kBuild), &Resolution("native"), 0,
                              &unused, error, sizeof(error)) &&
          unused.count == 0);
}

// Any change to what the plan verifies refuses the whole preset: the image stays as it was and no change is planned.
void TestResolutionRefusals() {
    const std::vector<uint8_t> original = SupportedImage();
    struct Damage {
        const char* what;
        uint64_t at;
        uint8_t value;
        const char* reason;
    };
    const Damage damages[] = {
        {"settings copy", 0xe178d, 0x99, "settings copy differs"},
        {"settings address", 0xe17a4, 0xb9, "not where they are copied from"},
        {"native width", 0x5acd64, 0x00, "not 1920x1080"},
        {"frame rate", 0x5acd70, 0x3c, "not 1920x1080 at 30"},
        {"reflection size", 0x40a855, 0x00, "reflection target differs"},
        {"reflection name", 0x6cc31e, 'R', "not reflectionMap"},
        {"constructor call", 0x40a86d, 0x80, "render target constructor"},
        {"heap reader", 0x415c34, 0x8b, "GPU heap allocation differs"},
        {"heap reader address", 0x415c35, 0x20, "GPU heap allocation differs"},
        {"system heap reader", 0x4024e1, 0x83, "system heap allocation differs"},
        {"heap size", 0x97015b, 0x40, "GPU heap is not 2 GiB"},
        {"width getter field", 0x40cf09, 0x58, "screen size getters differ"},
        {"height getter globals", 0x40cf13, 0x7a, "screen size getters differ"},
        {"safe area globals", 0x40cf2a, 0x63, "screen size getters differ"},
        {"safe area query", 0x40cf35, 0x01, "screen size getters differ"},
        {"frame globals", 0x40bb11, 0x7c, "frame's 2D half size differs"},
        {"frame half width load", 0x40bb69, 0x58, "frame's 2D half size differs"},
        {"frame half size store", 0x40bb8c, 0x20, "frame's 2D half size differs"},
        {"frame 0.5", 0x6cc117, 0x40, "frame's 2D half size differs"},
        {"setter half size store", 0x417e12, 0x1c, "target-bind screen size differs"},
        {"setter dirty bit", 0x417e4e, 0x02, "target-bind screen size differs"},
        {"setter 0.5", 0x6cc3f3, 0x40, "target-bind screen size differs"},
        {"setter 1.0", 0x6cc3f7, 0x40, "target-bind screen size differs"},
    };
    for (const Damage& damage : damages) {
        std::vector<uint8_t> image = original;
        image[damage.at] = damage.value;
        CfbPatchSet set;
        std::string why;
        CHECK(!Plan(image, "4K", set, &why) && set.count == 0 && why.find(damage.reason) != std::string::npos);
        CHECK(Plan(image, "native", set) && set.count == 0);
    }
    std::vector<uint8_t> twice = original;
    std::copy_n(original.begin() + 0x40a84d, 36, twice.begin() + 0x800000);
    CfbPatchSet set;
    std::string why;
    CHECK(!Plan(twice, "1440p", set, &why) && why.find("reflection target differs") != std::string::npos);
    std::vector<uint8_t> getters_twice = original;
    std::copy_n(original.begin() + 0x40cf00, 54, getters_twice.begin() + 0x810000);
    CHECK(!Plan(getters_twice, "720p", set, &why) && set.count == 0 &&
          why.find("screen size getters differ") != std::string::npos);
    std::vector<uint8_t> setter_twice = original;
    std::copy_n(original.begin() + 0x417df0, 96, setter_twice.begin() + 0x820000);
    CHECK(!Plan(setter_twice, "4K", set, &why) && why.find("target-bind screen size differs") != std::string::npos);
    char error[128];
    CHECK(!cfb_resolution_plan(original.data(), original.size(), cfb_resolution_sites("CUSA00000-1.00"),
                               &Resolution("720p"), kScreenRoutine, &set, error, sizeof(error)) &&
          std::string(error) == "not a supported game build");
    CHECK(!cfb_resolution_plan(original.data(), 0x500000, cfb_resolution_sites(kBuild), &Resolution("720p"),
                               kScreenRoutine, &set, error, sizeof(error)) &&
          set.count == 0);
    CHECK(!cfb_resolution_plan(original.data(), 0xba3e90, cfb_resolution_sites(kBuild), &Resolution("1800p"),
                               kScreenRoutine, &set, error, sizeof(error)) &&
          set.count == 0);
    CHECK(!cfb_resolution_plan(original.data(), 0, cfb_resolution_sites(kBuild), &Resolution("4K"), kScreenRoutine, &set,
                               error, sizeof(error)));
}

// The opening logos and movie go; the attract movie and the rest of the title sequence stay.
void TestSkipIntro() {
    const std::vector<uint8_t> original = SupportedImage();
    std::vector<uint8_t> image = original;
    CfbPatchSet set;
    CHECK(PlanSkip(image, set) && set.count == 3);
    CHECK(Apply(image, set));
    CHECK(std::equal(image.begin() + 0x387970, image.begin() + 0x387975, Hex("0f 1f 44 00 00").begin()));
    CHECK(std::equal(image.begin() + 0x3879ca, image.begin() + 0x3879cf, Hex("0f 1f 44 00 00").begin()));
    CHECK(std::equal(image.begin() + 0x387a31, image.begin() + 0x387a36, Hex("31 c0 0f 1f 00").begin()));
    char error[128];
    CHECK(cfb_rel32_target(image.data(), image.size(), 0x387cfd, 5) == 0x388120 && image[0x387cdd] == 0x17);
    CHECK(cfb_rel32_target(image.data(), image.size(), 0x387a3f, 6) == 0x387b43);
    CHECK(std::equal(image.begin() + 0x387a36, image.begin() + 0x387a45, original.begin() + 0x387a36));
    std::size_t changed = 0;
    for (uint64_t i = 0; i < kImageSize; ++i) changed += image[i] != original[i];
    CHECK(changed > 0 && changed <= 15);
    std::string why;
    CHECK(!Apply(image, set, &why) && !PlanSkip(image, set));

    struct Damage {
        uint64_t at;
        uint8_t value;
        const char* reason;
    };
    const Damage damages[] = {
        {0x387f10, 0x90, "logo or movie player differs"},
        {0x38849e, 0x90, "movie player's result differs"},
        {0x388582, 0x8b, "movie player's result differs"},
        {0x65ce2e, 'a', "logo textures differ"},
        {0x65ce46, 'X', "logo textures differ"},
        {0x387971, 0x9c, "ATLUS logo call differs"},
        {0x387968, 0x88, "ATLUS logo call differs"},
        {0x3879cb, 0x42, "CRI logo call differs"},
        {0x387a08, 0x97, "opening movie call differs"},
        {0x387a32, 0xeb, "opening movie call differs"},
        {0x387a41, 0xff, "title sequence after the movie differs"},
        {0x387b52, 0x00, "title sequence after the movie differs"},
        {0x387cdd, 0x18, "attract movie call differs"},
        {0x387cfe, 0x1f, "attract movie call differs"},
    };
    for (const Damage& damage : damages) {
        std::vector<uint8_t> bad = original;
        bad[damage.at] = damage.value;
        CHECK(!PlanSkip(bad, set, &why) && set.count == 0 && why.find(damage.reason) != std::string::npos);
    }
    std::vector<uint8_t> twice = original;
    std::copy_n(original.begin() + 0x387967, 18, twice.begin() + 0x900000);
    CHECK(!PlanSkip(twice, set, &why) && why.find("ATLUS logo call differs") != std::string::npos);
    CHECK(!cfb_skip_intro_plan(original.data(), original.size(), nullptr, &set, error, sizeof(error)) &&
          std::string(error) == "not a supported game build");
    CHECK(!cfb_skip_intro_plan(original.data(), 0x388000, cfb_skip_intro_sites(kBuild), &set, error, sizeof(error)));
}

// Changes are checked whole: inside the image, on their original bytes, never overlapping; a refused set writes nothing.
void TestPatchSets() {
    std::vector<uint8_t> image(64, 0xaa);
    const uint8_t old4[4] = {0xaa, 0xaa, 0xaa, 0xaa}, new4[4] = {1, 2, 3, 4};
    char error[160];
    CfbPatchSet set{};
    CHECK(cfb_patch_add(&set, "a", 0, old4, new4, 4, error, sizeof(error)) &&
          cfb_patch_add(&set, "b", 8, old4, new4, 4, error, sizeof(error)));
    CfbPatchSet bad = set;
    const uint8_t wrong[4] = {0, 0, 0, 0};
    CHECK(cfb_patch_add(&bad, "c", 20, wrong, new4, 4, error, sizeof(error)));
    std::vector<uint8_t> before = image;
    CHECK(!cfb_patch_apply(image.data(), image.size(), &bad, error, sizeof(error)) && image == before &&
          std::string(error).find("c: unexpected original bytes") == 0);
    CfbPatchSet overlap = set;
    CHECK(cfb_patch_add(&overlap, "d", 10, old4, new4, 4, error, sizeof(error)));
    CHECK(!cfb_patch_check(image.data(), image.size(), &overlap, error, sizeof(error)) &&
          std::string(error).find("overlaps another change") != std::string::npos);
    CfbPatchSet outside{};
    CHECK(cfb_patch_add(&outside, "e", 62, old4, new4, 4, error, sizeof(error)));
    CHECK(!cfb_patch_apply(image.data(), image.size(), &outside, error, sizeof(error)) && image == before &&
          std::string(error).find("outside the image") != std::string::npos);
    CfbPatchSet far_outside{};
    CHECK(cfb_patch_add(&far_outside, "f", UINT64_MAX - 1, old4, new4, 4, error, sizeof(error)));
    CHECK(!cfb_patch_check(image.data(), image.size(), &far_outside, error, sizeof(error)));
    CHECK(cfb_patch_apply(image.data(), image.size(), &set, error, sizeof(error)) && image[0] == 1 && image[11] == 4 &&
          image[4] == 0xaa);
    uint8_t big[CFB_PATCH_MAX_BYTES + 1] = {};
    CHECK(!cfb_patch_add(&set, "too long", 30, big, big, sizeof(big), error, sizeof(error)) &&
          !cfb_patch_add(&set, "empty", 30, big, big, 0, error, sizeof(error)));
    CfbPatchSet full{};
    for (int i = 0; i < CFB_PATCH_SET_MAX; ++i) CHECK(cfb_patch_add(&full, "n", uint64_t(i) * 4, old4, new4, 4, error, sizeof(error)));
    CHECK(!cfb_patch_add(&full, "one more", 100, old4, new4, 4, error, sizeof(error)) && full.count == CFB_PATCH_SET_MAX);
    CfbPatchSet into = set, from{};
    CHECK(cfb_patch_add(&from, "g", 2, old4, new4, 4, error, sizeof(error)));
    CHECK(!cfb_patch_merge(&into, &from, error, sizeof(error)) && into.count == set.count);
    CHECK(!cfb_patch_merge(&into, &full, error, sizeof(error)) && into.count == set.count);

    const std::vector<uint8_t> supported = SupportedImage();
    CfbPatchSet all{}, resolution, skip;
    CHECK(Plan(supported, "4K", resolution) && PlanSkip(supported, skip));
    CHECK(cfb_patch_merge(&all, &resolution, error, sizeof(error)) && cfb_patch_merge(&all, &skip, error, sizeof(error)) &&
          all.count == 13 && cfb_patch_check(supported.data(), supported.size(), &all, error, sizeof(error)));
    CHECK(!cfb_patch_merge(&all, &skip, error, sizeof(error)) && all.count == 13);

    // A relocation that writes over a change refuses the set, one byte of overlap is enough; one next to it does not.
    const uint64_t clear[] = {0x5acd5c, 0x5acd6c, 0x417e00, 0x40cf20};
    CHECK(cfb_patch_check_relocations(&all, clear, std::size(clear), error, sizeof(error)) &&
          cfb_patch_check_relocations(&all, nullptr, 0, error, sizeof(error)));
    for (const uint64_t target : {uint64_t(0x5acd5d), uint64_t(0x5acd6b), uint64_t(0x417df8), uint64_t(0x40cf0a),
                                  uint64_t(0x970151), uint64_t(0x387a35)}) {
        const uint64_t targets[] = {0x100, target};
        CHECK(!cfb_patch_check_relocations(&all, targets, 2, error, sizeof(error)) &&
              std::string(error).find("is rewritten by a relocation") != std::string::npos);
    }

    const short pattern[] = {0x10, CFB_ANY, 0x30};
    const uint8_t bytes[] = {0x00, 0x10, 0x99, 0x30, 0x10, 0x20, 0x30};
    uint64_t first = 0;
    CHECK(cfb_pattern_count(bytes, sizeof(bytes), pattern, 3, 8, &first) == 2 && first == 1);
    CHECK(cfb_pattern_at(bytes, sizeof(bytes), 4, pattern, 3) && !cfb_pattern_at(bytes, sizeof(bytes), 5, pattern, 3));
    CHECK(cfb_rel32_target(bytes, sizeof(bytes), 5, 5) == UINT64_MAX);
}

std::vector<std::string> g_ui_lines;
void CaptureUi(const char* line) { g_ui_lines.emplace_back(line); }

struct ScreenConstants {
    uint8_t bytes[CFB_SCREEN_CONSTANTS];
    float At(std::size_t offset) const {
        float value;
        std::memcpy(&value, bytes + offset, sizeof(value));
        return value;
    }
};

ScreenConstants Bind(float width, float height) {
    ScreenConstants constants;
    std::memset(constants.bytes, 0xc8, sizeof(constants.bytes));
    cfb_ui_screen_size(constants.bytes, width, height);
    return constants;
}

// The game's 2D vertex shader (GFDPS4PRESET.GSC): clip = pixel / half - 1, y down; the viewport then spans the target.
struct Point {
    double x, y;
};
Point ToTarget(const ScreenConstants& c, double x, double y, double width, double height) {
    const double clip_x = x / c.At(CFB_SCREEN_HALF) - 1.0, clip_y = 1.0 - y / c.At(CFB_SCREEN_HALF + 4);
    return {(clip_x + 1.0) * 0.5 * width, (1.0 - clip_y) * 0.5 * height};
}

bool Near(double a, double b) { return std::abs(a - b) < 0.01; }

// A render-sized target draws the 2D layer from the 1920x1080 canvas at every preset, below and above native: logos stay
// centred, full-screen layers cover the picture, text and cursors keep their places. Other targets keep their own pixels,
// and the pixel shaders still see the target's real size.
void TestUiCanvas() {
    for (const CfbResolution& r : cfb_resolutions) {
        const double w = r.width, h = r.height, sx = w / 1920.0, sy = h / 1080.0;
        cfb_ui_canvas_start(r.width, r.height, nullptr);
        const ScreenConstants c = Bind(float(r.width), float(r.height));
        CHECK(c.At(CFB_SCREEN_SCALE) == 1.0f && c.At(CFB_SCREEN_SCALE + 4) == 0.5f);
        CHECK(c.At(CFB_SCREEN_HALF) == 960.0f && c.At(CFB_SCREEN_HALF + 4) == 540.0f);
        CHECK(c.At(CFB_SCREEN_SIZE) == float(r.width) && c.At(CFB_SCREEN_SIZE + 4) == float(r.height) &&
              c.At(CFB_SCREEN_SIZE + 8) == 1.0f / float(r.width) && c.At(CFB_SCREEN_SIZE + 12) == 1.0f / float(r.height));
        CHECK(c.bytes[CFB_SCREEN_DIRTY] == 0xc9 && c.bytes[CFB_SCREEN_DIRTY + 1] == 0xc8 && c.bytes[0x20] == 0xc8 &&
              c.bytes[0x35f] == 0xc8 && c.bytes[0x0f] == 0xc8);

        const Point top_left = ToTarget(c, 0, 0, w, h), bottom_right = ToTarget(c, 1920, 1080, w, h);
        CHECK(Near(top_left.x, 0) && Near(top_left.y, 0) && Near(bottom_right.x, w) && Near(bottom_right.y, h));
        const Point logo_a = ToTarget(c, (1920 - 512) / 2.0, (1080 - 256) / 2.0, w, h);
        const Point logo_b = ToTarget(c, (1920 + 512) / 2.0, (1080 + 256) / 2.0, w, h);
        CHECK(Near((logo_a.x + logo_b.x) / 2, w / 2) && Near((logo_a.y + logo_b.y) / 2, h / 2) &&
              Near(logo_b.x - logo_a.x, 512 * sx) && Near(logo_b.y - logo_a.y, 256 * sy));
        CHECK(Near(ToTarget(c, 1840, 0, w, h).x, 1840 * sx) && Near(ToTarget(c, 0, 960, w, h).y, 960 * sy));
        const Point item = ToTarget(c, 300, 400, w, h), cursor = ToTarget(c, 260, 400, w, h);
        CHECK(Near(item.x - cursor.x, 40 * sx) && Near(item.y, cursor.y));
        const Point small_movie = ToTarget(c, 1280, 720, w, h);
        CHECK(Near(small_movie.x / w, 1280.0 / 1920.0) && Near(small_movie.y / h, 720.0 / 1080.0));

        float half[2];
        const auto own = [&](float tw, float th) {
            const ScreenConstants t = Bind(tw, th);
            const int canvas = cfb_ui_half_size(tw, th, half);
            return t.At(CFB_SCREEN_HALF) == tw * 0.5f && t.At(CFB_SCREEN_HALF + 4) == th * 0.5f &&
                   t.At(CFB_SCREEN_SIZE) == tw && t.At(CFB_SCREEN_SIZE + 12) == 1.0f / th &&
                   canvas == (tw == 1920.0f && th == 1080.0f && r.width == 1920);
        };
        CHECK(own(float(r.width / 2), float(r.height / 2)) && own(float(r.width / 4), float(r.height / 4)) &&
              own(512, 512) && own(3072, 3072) && own(1, 1) && own(float(r.width), float(r.height) + 1.0f));
        CHECK(cfb_ui_half_size(float(r.width), float(r.height), half) && half[0] == 960.0f && half[1] == 540.0f);
    }

    cfb_ui_canvas_start(0, 0, nullptr);
    ScreenConstants off = Bind(2560, 1440);
    CHECK(off.At(CFB_SCREEN_HALF) == 1280.0f && off.At(CFB_SCREEN_HALF + 4) == 720.0f &&
          off.At(CFB_SCREEN_SIZE) == 2560.0f);
    for (const auto& [w, h] : {std::pair{-1, 1080}, {2560, 0}, {9000, 9000}}) {
        cfb_ui_canvas_start(w, h, nullptr);
        off = Bind(2560, 1440);
        CHECK(off.At(CFB_SCREEN_HALF) == 1280.0f);
    }

    g_ui_lines.clear();
    cfb_ui_canvas_start(2560, 1440, CaptureUi);
    for (int i = 0; i < 3; ++i) Bind(2560, 1440);
    Bind(640, 360);
    CHECK(g_ui_lines.size() == 2 && g_ui_lines[0].find("2560x1440") != std::string::npos &&
          g_ui_lines[0].find("1920x1080 canvas") != std::string::npos &&
          g_ui_lines[1].find("640x360") != std::string::npos && g_ui_lines[1].find("own pixels") != std::string::npos);
    for (int i = 0; i < 40; ++i) Bind(float(100 + i), 100);
    Bind(0, 0);
    Bind(20000, 10);
    CHECK(g_ui_lines.size() == 16);
    cfb_ui_canvas_start(2560, 1440, CaptureUi);
    Bind(2560, 1440);
    CHECK(g_ui_lines.size() == 17);
    cfb_ui_canvas_start(0, 0, nullptr);
}

// Every locator of both features is found exactly once in the supported image, at the offset its site names.
void TestLocators() {
    const std::vector<uint8_t> image = SupportedImage();
    std::size_t count = 0;
    const CfbLocator* locators = cfb_resolution_locators(&count);
    const uint64_t resolution_at[] = {0xe178c, 0x40a84d, 0x415c2b, 0x4024bb, 0x40cf00, 0x40bb0e, 0x417df0};
    CHECK(count == std::size(resolution_at));
    for (std::size_t i = 0; i < count && i < std::size(resolution_at); ++i) {
        uint64_t first = 0;
        CHECK(cfb_pattern_count(image.data(), image.size(), locators[i].pattern, locators[i].count, 2, &first) == 1 &&
              first == resolution_at[i] && locators[i].name && *locators[i].name);
    }
    locators = cfb_skip_intro_locators(&count);
    const uint64_t skip_at[] = {0x387967, 0x3879c4, 0x387a07, 0x387cdc};
    CHECK(count == std::size(skip_at));
    for (std::size_t i = 0; i < count && i < std::size(skip_at); ++i) {
        uint64_t first = 0;
        CHECK(cfb_pattern_count(image.data(), image.size(), locators[i].pattern, locators[i].count, 2, &first) == 1 &&
              first == skip_at[i]);
    }
}

constexpr const char* kRootPrefix = "cfb_game_patch_tests_";

bool SafeRoot(const fs::path& root) {
    std::error_code ec;
    const fs::path temp = fs::weakly_canonical(fs::temp_directory_path(ec), ec);
    if (ec || temp.empty() || root.parent_path() != temp || root.filename().string().rfind(kRootPrefix, 0) != 0) {
        return false;
    }
    const fs::path source = fs::weakly_canonical(CFB_SOURCE_DIR, ec);
    const auto inside = [](const fs::path& path, const fs::path& folder) {
        std::error_code error;
        const fs::path relative = fs::relative(path, folder, error);
        return !error && !relative.empty() && *relative.begin() != "..";
    };
    return !ec && !inside(root, source) && !inside(source, root);
}

// Saved, read back, validated and reset like every other setting; the loader reads the same values.
void TestSettings(const fs::path& base) {
    using namespace cfb;
    const fs::path file = base / "cfb.ini";
    const std::string path = Utf8(file);
    CHECK(cfb_render_resolution(path.c_str()) == 0 && cfb_skip_intro(path.c_str()) == 0);
    CHECK(cfb_render_resolution(nullptr) == 0 && cfb_skip_intro(nullptr) == 0 && cfb_skip_intro("") == 0);
    for (const auto& [key, value] : {std::pair{kRenderResolutionKey, kNativeResolution}, {kSkipIntroKey, "0"},
                                     {kTrophyNotificationsKey, "1"}}) {
        const auto all = ManagedSettings();
        CHECK(std::any_of(all.begin(), all.end(),
                          [&](const ManagedSetting& s) { return s.key == key && s.default_value == value; }));
    }
    for (const CfbResolution& r : cfb_resolutions) CHECK(IsValidSetting(kRenderResolutionKey, r.key));
    CHECK(!IsValidSetting(kRenderResolutionKey, "8K") && !IsValidSetting(kRenderResolutionKey, "") &&
          !IsValidSetting(kRenderResolutionKey, "4k") && !IsValidSetting(kSkipIntroKey, "maybe") &&
          !IsValidSetting(kTrophyNotificationsKey, "2") && IsValidSetting(kTrophyNotificationsKey, "off"));
    {
        LauncherSettings settings(file);
        settings.Set(kRenderResolutionKey, "4K");
        settings.Set(kSkipIntroKey, "1");
        settings.Set(kTrophyNotificationsKey, "0");
        CHECK(settings.Save());
    }
    {
        LauncherSettings settings(file);
        CHECK(settings.Get(kRenderResolutionKey) == "4K" && settings.GetBool(kSkipIntroKey, false) &&
              !settings.GetBool(kTrophyNotificationsKey, true));
    }
    CHECK(cfb_render_resolution(path.c_str()) == 5 && cfb_skip_intro(path.c_str()) == 1);
    std::ofstream(file, std::ios::app) << "render_resolution = 8K\nskip_intro = perhaps\n";
    CHECK(cfb_render_resolution(path.c_str()) == 0 && cfb_skip_intro(path.c_str()) == 0);
    {
        LauncherSettings settings(file);
        settings.Set(kRenderResolutionKey, "720p");
        settings.ResetToDefaults();
        CHECK(settings.Save());
    }
    CHECK(cfb_render_resolution(path.c_str()) == 0 && cfb_skip_intro(path.c_str()) == 0);
    LauncherSettings reset(file);
    CHECK(reset.Get(kRenderResolutionKey, kNativeResolution) == kNativeResolution &&
          reset.GetBool(kTrophyNotificationsKey, false));
}

std::string Source(const char* relative) {
    std::ifstream in(fs::path(CFB_SOURCE_DIR) / relative, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

bool InOrder(const std::string& text, std::initializer_list<const char*> parts) {
    std::size_t at = 0;
    for (const char* part : parts) {
        at = text.find(part, at);
        if (at == std::string::npos) return false;
        at += std::strlen(part);
    }
    return true;
}

// The loader plans on the image as read, grows direct memory before the pool exists, applies after the relocations and
// before the TCB rewrite, and falls back to the game as it was made; the readout is the game's own picture size.
void TestLoaderAndReadout() {
    const std::string loader = Source("src/loader.c");
    CHECK(InOrder(loader, {"static const CfbResolution *plan_game_patches(", "cfb_resolution_plan(",
                           "runtime_memory_set_direct_extra(growth)", "cfb_skip_intro(settings_file)",
                           "cfb_skip_intro_plan("}));
    CHECK(InOrder(loader, {"fail(\"incorrect memory image size\");", "plan_game_patches(image,size,",
                           "if (runtime_memory_prepare())", "memcpy(image + relocs[i].target, &value, 8);",
                           "cfb_patch_apply(image,size,&game_patches,", "patch_tcb_loads(segments, ns)",
                           "protect(image, round_page(size), 0);"}));
    CHECK(InOrder(loader, {"static const CfbResolution *plan_game_patches(", "cfb_resolution_plan(",
                           "(uint64_t)(uintptr_t)cfb_ui_screen_size", "cfb_patch_check_relocations(&set,targets,",
                           "cfb_patch_merge(patches,&set,", "cfb_skip_intro_plan(", "cfb_patch_check_relocations(&set,targets,",
                           "cfb_patch_merge(patches,&set,"}));
    CHECK(InOrder(loader, {"plan_game_patches(image,size,known_build ? game_build.key : NULL,settings_file,relocs,nr,",
                           "cfb_patch_apply(image,size,&game_patches,", "render=&cfb_resolutions[0];",
                           "runtime_memory_hide_direct_extra();",
                           "if (render!=&cfb_resolutions[0]) cfb_ui_canvas_start(render->width,render->height,log_ui);",
                           "patch_tcb_loads(segments, ns)"}));
    CHECK(loader.find("rendering at the native 1920x1080") != std::string::npos &&
          loader.find("the logos and the opening movie play") != std::string::npos);
    const std::string memory = Source("src/runtime_memory.c");
    CHECK(InOrder(memory, {"int runtime_memory_set_direct_extra(uint64_t bytes) {", "if (pool_size ||"}));
    CHECK(InOrder(memory, {"pool_size = mb * 1024 * 1024 + direct_extra;"}));
    CHECK(InOrder(memory, {"void runtime_memory_hide_direct_extra(void) { direct_hidden = direct_extra; }",
                           "static uint64_t direct_limit(void) { return POOL_SIZE - direct_hidden; }",
                           "static ABI uint64_t direct_size(void) { return direct_limit(); }",
                           "uint64_t end = (uint64_t)high < direct_limit() ? (uint64_t)high : direct_limit();",
                           "return direct_allocate(0,(int64_t)direct_limit(),",
                           "uint64_t end=(uint64_t)high<direct_limit() ? (uint64_t)high : direct_limit(),"}));
    const std::string presenter = Source("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    CHECK(InOrder(presenter, {"const vk::Extent2D image_size{image.info.size.width, image.info.size.height};",
                              "CfbSettings::Get().image_width = int(image_size.width);",
                              "CfbSettings::Get().image_height = int(image_size.height);"}));
    CHECK(CfbTitle::Compose({.base = "Catherine: Full Body", .show_resolution = true, .width = 3840, .height = 2160}) ==
          "Catherine: Full Body | 3840x2160");
    CHECK(CfbTitle::Compose({.base = "Catherine: Full Body", .show_resolution = true, .width = 854, .height = 480}) ==
          "Catherine: Full Body | 854x480");
    const std::string pages = Source("launcher/launcher_pages.cpp");
    CHECK(InOrder(pages, {"void GraphicsRows(", "ui.Combo(\"Render resolution\"", "ui.Toggle(\"Anti-aliasing\""}));
    CHECK(InOrder(pages, {"void GameplayRows(", "ui.Toggle(\"Frame counter\"", "ui.Toggle(\"Skip Intro\"",
                          "kSkipIntroKey, false", "ui.Toggle(\"Trophy notifications\"", "kTrophyNotificationsKey, true",
                          "\"Allow overlay programs\""}));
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
    TestPresets();
    TestHeapGrowth();
    TestResolutionPlans();
    TestResolutionRefusals();
    TestSkipIntro();
    TestPatchSets();
    TestUiCanvas();
    TestLocators();
    TestSettings(base);
    TestLoaderAndReadout();
    if (SafeRoot(base)) fs::remove_all(base, ec);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
