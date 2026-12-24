// The in-memory changes to the supported executable (src/game_patch.c, src/render_resolution.c, src/skip_intro.c,
// src/cutscene_borders.c) on a synthetic image holding the verified instructions at their offsets, their settings in an
// isolated temporary folder, and how the loader and the presenter use them. --export-cutscene-borders IMAGE prints the
// production changes of an executable image for tests/unicorn_cutscene_borders.py.
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#define _getpid getpid
#endif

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
#include <string_view>
#include <utility>
#include <vector>

#include "cfb_frame_rate.h"
#include "cfb_launcher.h"
#include "cfb_title.h"
#include "cutscene_borders.h"
#include "frame_timing.h"
#include "game_timing.h"
#include "gameplay_probe.h"
#include "game_patch.h"
#include "native_text_ptbr.h"
#include "online_sites.h"
#include "render_resolution.h"
#include "settings.h"
#include "skip_intro.h"
#include "utf8.h"
#include "support/interface_sites.h"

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
constexpr uint64_t kImageSize = 0xd50000;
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
    // Frame timing: the rest of the start-up request after the settings copy, the engine's default, the per-frame flip
    // rate request, the setter and its import stub, and the game process step.
    Put(image, 0xe17c0, Hex("c4 e1 f9 6e c9"));
    Put(image, 0x40a058, Hex("41 8b 46 0c 48 8d 1d dd b6 93 00 b9 1e 00 00 00 ba 18 00 00 00 4c 89 e6 85 c0 48 8d 7b 14 0f "
                             "45 c8 89 4b 2c"));
    Put(image, 0x40ce0c, Hex("48 8d 0d 2d 89 93 00 8b 71 2c e8 85 89 00 00"));
    Put(image, 0x4157a0, Hex("8b 7f 20 31 c0 83 fe 1e 0f 94 c0 83 fe 0f be 02 00 00 00 0f 45 f0 e9 65 fc 16 00"));
    Put(image, 0x585420, Hex("ff 25 7a b4 2b 00"));
    Put(image, 0xdff6e, Hex("48 8b 4f 48 48 8b 81 50 01 00 00 48 85 c0 0f 84 b5 00 00 00 f6 81 20 01 00 00 01 0f 85 a8 00 "
                            "00 00"));
    // Timing corrections above 30 FPS: the flow-script SYNC command and its frame-count reader.
    Put(image, 0x334950, Hex("55 48 89 e5 53 50 31 ff e8 33 2a 00 00 85 c0 7e 19 e8 ca 2b 00 00 31 ff 89 c3 e8 21 2a 00 00 "
                             "89 c1 31 c0 39 cb 0f 9d c0 eb 05 b8 01 00 00 00 48 83 c4 08 5b 5d c3"));
    Put(image, 0x337530, Hex("48 8b 05 c1 01 84 00 8b 80 14 02 00 00 c3"));
    // The app's step fields, its clock update, the six slow-motion gain writes, its 60 Hz counter, the native-60 flag
    // getter and the app getter.
    Put(image, 0xddd32, Hex("48 b8 89 88 08 3d 89 88 08 3d 48 ba 00 00 00 00 89 88 08 3d 48 b9 89 88 08 3d cd cc cc 3d 48 "
                            "89 43 64 48 89 53 6c 48 89 4b 74"));
    Put(image, 0xde9b3, Hex("48 8b 03 f6 40 10 01 75 07 c5 fa 10 40 68 eb 24 c5 fa 10 40 70 c5 fa 10 48 74 c5 f8 2e c1 75 "
                            "02 7b 12 c5 f2 5c c8 c5 f2 59 48 78 c5 fa 58 c1 c5 fa 11 40 70 c5 fa 58 40 6c c5 fa 11 40 6c"));
    for (const uint64_t at : {uint64_t(0x2044fc), uint64_t(0x2cafe4), uint64_t(0x2cb3d2), uint64_t(0x2d9848),
                              uint64_t(0x2dfd32), uint64_t(0x2fb29d)}) {
        Put(image, at, Hex("c7 40 78 cd cc cc 3d"));
    }
    Put(image, 0xde6ba, Hex("48 89 fb e8 7e ae 06 00 3c 01 8b 4b 7c 8b 43 10 83 d1 00"));
    Put(image, 0x149540, Hex("8a 05 3a 63 9f 00 c3"));
    Put(image, 0xdde50, Hex("48 8d 05 d1 ee a5 00 48 8b 00 c3"));
    // The puzzle character's action completion, motion length, counter and its comparisons, the three script
    // commands with frame checks and the 30.0 and 60.0 constants they use.
    Put(image, 0x234e70, Hex("55 48 89 e5 41 57 41 56 41 54 53 48 89 fb 41 89 d6 41 89 f7 48 8b 7b 20 48 85 ff 0f 84 bc 00 "
                             "00 00 e8 4a e0 e8 ff 85 c0 7e 11 48 8b 7b 20 44 89 fe e8 fa e0 e8 ff 4c 63 e0 eb 03 45 31 e4 "
                             "48 8b 7b 20 44 89 fe e8 86 e2 e8 ff c5 f0 57 c9 c5 f8 2e c1 76 38 c5 fa 10 0d 18 46 3f 00 c5 "
                             "f2 5e c0 c5 fa 5a c0 c5 fb 59 05 1c 46 3f 00 c5 fb 58 05 1c 46 3f 00 c5 fb 2c c0 c5 ea 2a c0 "
                             "c5 fa 5a c0 c5 fb 59 05 10 46 3f 00 c5 fb 5a c8 48 8b 83 d8 00 00 00 c4 a1 72 59 04 a0 c5 fa "
                             "5a c0 c5 fb 59 05 e3 45 3f 00 c5 fb 58 05 e3 45 3f 00 c5 fb 2c c0 c5 ea 2a c0 c5 fa 5a c0 c5 "
                             "fb 59 05 d7 45 3f 00 c5 fb 5a c0 c5 fa 59 05 ab 45 3f 00 e8 2e f5 34 00 c5 fa 2c c8 b0 01 44 "
                             "39 f1 7e 02 31 c0 5b 41 5c 41 5e 41 5f 5d c3"));
    Put(image, 0x234f80, Hex("55 48 89 e5 41 57 41 56 53 50 48 89 fb 41 89 f6 48 8b 7b 20 48 85 ff 74 1a e8 42 df e8 ff 85 "
                             "c0 7e 1a 48 8b 7b 20 44 89 f6 e8 f2 df e8 ff 4c 63 f8 eb 0c c5 f8 57 c0 e9 9f 00 00 00 45 31 "
                             "ff 48 8b 7b 20 44 89 f6 e8 75 e1 e8 ff c5 f0 57 c9 c5 f8 2e c1 76 38 c5 fa 10 0d 0f 45 3f 00 "
                             "c5 f2 5e c0 c5 fa 5a c0 c5 fb 59 05 23 45 3f 00 c5 fb 58 05 23 45 3f 00 c5 fb 2c c0 c5 ea 2a "
                             "c0 c5 fa 5a c0 c5 fb 59 05 17 45 3f 00 c5 fb 5a c8 48 8b 83 d8 00 00 00 c4 a1 72 59 04 b8 c5 "
                             "fa 5a c0 c5 fb 59 05 ea 44 3f 00 c5 fb 58 05 ea 44 3f 00 c5 fb 2c c0 c5 ea 2a c0 c5 fa 5a c0 "
                             "c5 fb 59 05 de 44 3f 00 c5 fb 5a c0 c5 fa 59 05 a2 44 3f 00 e8 1d f4 34 00 c5 fa 2c c0 c5 ea "
                             "2a c0 48 83 c4 08 5b 41 5e 41 5f 5d c3"));
    Put(image, 0x195210, Hex("c7 87 7c 01 00 00 00 00 00 00 89 b7 78 01 00 00 c3 90 90 90 90 90 90 90 90 90 90 90 90 90 90 "
                             "90 ff 87 7c 01 00 00 c3"));
    Put(image, 0x194b10, Hex("8b 8f 8c 01 00 00 f6 c5 20 74 0b 83 bf 7c 01 00 00 03 b0 01 7c 42 f6 c5 40 74 0b 83 bf 7c 01 "
                             "00 00 07 b0 01 7c 32 66 85 c9 79 0b 83 bf 7c 01 00 00 07 b0 01 7c 22 f6 c1 20 74 0b 83 bf 7c "
                             "01 00 00 03 b0 01 7c 12 f6 c1 10 74 0b 83 bf 7c 01 00 00 05 b0 01 7c 02 31 c0 c3"));
    Put(image, 0x194b70, Hex("55 48 89 e5 41 57 41 56 41 54 53 45 31 c0 49 89 cc 49 89 d6 49 89 f7 48 89 fb e8 11 fd ff ff "
                             "8b 8b 8c 01 00 00 f6 c1 08 75 46 f6 c5 20 74 09 83 bb 7c 01 00 00 02 7f 38 f6 c5 40 74 09 83 "
                             "bb 7c 01 00 00 06 7f 2a 66 85 c9 79 09 83 bb 7c 01 00 00 06 7f 1c f6 c1 20 74 09 83 bb 7c 01 "
                             "00 00 02 7f 0e f6 c1 10 74 66 83 bb 7c 01 00 00 05 7c 5d"));
    Put(image, 0xab5b0, Hex("55 48 89 e5 e8 77 bf 28 00 83 f8 02 75 17 bf 0b 00 00 00 31 f6 31 d2 b9 02 00 00 00 e8 9f 3b "
                             "03 00 31 c0 5d c3 83 f8 0b 7c 0a e8 e1 3f 03 00 83 f8 ff 74 04 31 c0 5d c3 b8 01 00 00 00 5d "
                             "c3"));
    Put(image, 0xaba40, Hex("55 48 89 e5 e8 e7 ba 28 00 83 f8 02 75 17 bf 0c 00 00 00 31 f6 31 d2 b9 02 00 00 00 e8 0f 37 "
                             "03 00 31 c0 5d c3 83 f8 0b 7c 0a e8 51 3b 03 00 83 f8 ff 74 04 31 c0 5d c3 b8 01 00 00 00 5d "
                             "c3"));
    Put(image, 0x129fd7, Hex("e8 54 d5 20 00 83 f8 02 75 28 48 b8 0a 00 00 00 06 00 00 00 48 8d 75 e0 bf 0e 00 00 00 ba 0c "
                             "00 00 00 b9 02 00 00 00 48 89 45 e0 e8 69 51 fb ff eb 0f 83 f8 0b 7c 0a e8 ad 55 fb ff 83 f8 "
                             "ff 74 12"));
    Put(image, 0x629094, Hex("00 00 70 42"));
    Put(image, 0x6294e8, Hex("00 00 f0 41"));
    Put(image, 0x6294f0, Hex("00 00 f0 41"));
    Put(image, 0x18ee6d, Hex("83 bb 7c 01 00 00 02 0f 8f 43 01"));
    Put(image, 0x18eedd, Hex("83 bb 7c 01 00 00 02 0f 8f d3 00"));
    Put(image, 0x18ef19, Hex("83 bb 7c 01 00 00 04 0f 8f 97 00"));
    Put(image, 0x18efde, Hex("83 bb 7c 01 00 00 06 0f 8c f5 00"));
    Put(image, 0x18f0f3, Hex("83 bb 7c 01 00 00 08 0f 8c c0 00"));
    Put(image, 0x18f173, Hex("83 bb 7c 01 00 00 04 7c 44 48 8d"));
    Put(image, 0x18f22e, Hex("83 bb 7c 01 00 00 08 7c 93 8b b3"));
    Put(image, 0x18f2c2, Hex("83 bb 7c 01 00 00 05 0f 8c fb fe"));
    Put(image, 0x19f276, Hex("41 83 bd 7c 01 00 00 08 0f 8c 6a"));
    Put(image, 0x1a0b5d, Hex("41 83 bd 7c 01 00 00 05 75 20 41"));
    Put(image, 0x1a7308, Hex("41 83 bd 7c 01 00 00 03 0f 8f 0d"));
    // The event overlay fade and the per-frame spin step that read the native-60 flag, and their tables.
    Put(image, 0x805f0, Hex("55 48 89 e5 53 50 48 8d 1d f3 aa ab 00 ff 03 e8 bc ef 05 00 83 f8 0d 75 1a e8 32 8f 0c 00 31 "
                             "c9 84 c0 48 8d 05 cb 60 51 00 0f 94 c1 c5 fa 10 04 88 eb 08 c5 fa 10 05 95 60 51 00 c5 f2 2a "
                             "0b c5 f2 5e c0 c5 fa 10 0d 89 60 51 00"));
    Put(image, 0x5966c0, Hex("00 00 a0 41 00 00 80 3f"));
    Put(image, 0x5966e4, Hex("00 00 20 42 00 00 a0 41"));
    Put(image, 0xd29a6, Hex("e8 a5 b4 00 00 f6 40 11 04 c5 d8 57 e4 75 33 e8 86 6b 07 00 31 c9 84 c0 0f 94 c0 41 80 bf eb "
                             "2c 00 00 00 74 06 c5 d8 57 e4 eb 17 c4 c1 7a 10 87 f0 2c 00 00 88 c1 48 8d 05 1d 89 4d 00 c5 "
                             "fa 59 24 88 c4 c1 5a 58 97 b8 2c 00"));
    Put(image, 0x5ab300, Hex("89 88 88 3c 89 88 08 3d"));
    // The event actor's frame counter, its three native-60 duration doublings and its sway with the table.
    Put(image, 0xa1a61, Hex("41 8b 4c 24 3c 41 8b 44 24 38 ff c1 41 89 84 24 88 00 00 00 c4 c1 7a 11 8c 24 c0 00 00 00 c4 "
                             "c1 7a 11 84 24 c4 00 00 00 41 89 84 24 c8 00 00 00 41 89 4c 24 3c 41 3b 4c 24 40 0f 8c 18 09 "
                             "00 00 41 c7"));
    Put(image, 0xa1fe5, Hex("e8 56 75 0a 00 84 c0 74 05 41 d1 64 24 40"));
    Put(image, 0xa22a9, Hex("e8 92 72 0a 00 84 c0 74 05 41 d1 64 24 40"));
    Put(image, 0xa27d6, Hex("e8 65 6d 0a 00 84 c0 74 05 41 d1 64 24 40"));
    Put(image, 0xa2cce, Hex("c4 c1 62 2a 46 3c c5 fa 11 85 6c fd ff ff e8 5f 68 0a 00 31 c9 84 c0 c5 fa 10 85 6c fd ff ff "
                             "48 8d 05 10 56 4f 00 0f 94 c1"));
    Put(image, 0x598304, Hex("66 66 e6 3e 66 66 66 3f"));
    // The gameplay probe's helpers and entries.
    Put(image, 0x195237, Hex("90 90 90 90 90 90 90 90 90"));
    Put(image, 0x199310, Hex("55 48 89 e5 41 57 41 56 41 55 41 54 53 48 83 ec 18 4c 8b 2d 60 63 6a 00 49 89 fe 49 8b 45 00 "
                             "48 89 45 d0 e8 88 54 00 00 41 b7 01 84 c0 74 20"));
    Put(image, 0x19e9c0, Hex("55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 78 0c 00 00 48 8b 05 ad 0c 6a 00 4c 8d 25 0e "
                             "f3 9b 00 4c 8d 3d f7 49 69 00 49 89 fd 49 89 f6 48 8b 00 49 83 c7 10 48 89 45 d0"));
    // The character update's action loop.
    Put(image, 0x19e7e3, Hex("e8 d8 cd 00 00 48 8d 75 cf 4c 89 f7 88 45 cf e8 49 2f 01 00 41 8b 9e 40 02 00 00 85 db 7e 1d "
                             "4c 8d 7d cf 66 2e 0f 1f 84 00 00 00 00 00 4c 89 f7 4c 89 fe e8 a5 01 00 00 ff cb 75 f1 4c 89 "
                             "f7 e8 29 30 01 00 41 83 be f0 06 00 00 00 78 04 c6 45 cf 01"));
    Put(image, 0x41482a, Hex("4c 8d 35 0f 0f 93 00"));
    Put(image, 0x414b6f, Hex("41 ff 46 0c 41 80 0e 10 e8 74 ca 01 00 41 8b 06 4d 89 fd 89 c1 83 e1 ef a8 02 41 89 0e"));
    Put(image, 0x18ea03, Hex("8b 83 28 89 00 00 8b 8b 2c 89 00 00 41 39 c7 75 13 ff c1 83 f9 03 89 8b 2c 89 00 00 "
                             "72 31 44 89 7d b4"));
    Put(image, 0x18ea25, Hex("eb 2b 45 85 ff 75 0a ff c9 83 f9 01 77 03 89 45 bc 48 8b 85 58 ff ff ff"));
    Put(image, 0x18df20, Hex("55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 88 00 00 00"));
    Put(image, 0x1993cb, Hex("49 8b 86 d8 88 00 00 48 8b 58 08 48 85 db 74 3c"));
    Put(image, 0x19e9db, Hex("4c 8d 25 0e f3 9b 00"));
    Put(image, 0x19e97b, Hex("48 8b 80 68 06 00 00 83 78 18 04"));
    Put(image, 0x2bf49f, Hex("f6 40 39 20 75 1c 80 78 48 00 78 16 49 8b 47 68 48 8b 88 d8 88 00 00 48 83 79 08 00"));
    Put(image, 0x2bf4c1, Hex("e8 ea 26 f6 ff b3 01 49 8b 45 00"));
    Put(image, 0x2bf86b, Hex("84 db 74 1a 41 8b 04 24 89 c1 81 e1 00 08 00 00 75 0c"));
    Put(image, 0x2bf889, Hex("0f bf b5 7c ff ff ff 31 c9 45 31 c0 4c 89 ff e8 53 03 00 00 84 c0 74 2f"));
    Put(image, 0x19ea19, Hex("41 8b 85 8c 01 00 00 a9 00 00 00 08"));
    Put(image, 0x19ea36, Hex("41 8b 8d 90 01 00 00 f6 c5 40"));
    Put(image, 0x3f22f0, Hex("55 48 89 e5 41 57 41 56 41 55 41 54 53 48 83 ec 18 4c 8d 25 38 34 95 00 "
                             "c5 fa 11 45 c4 41 80 8c 24 a0 1d 00 00 01"));
    Put(image, 0xdff50, Hex("55 48 89 e5 41 57 41 56 41 54 53 48 83 ec 20 4c 8b 25 22 f7 75 00 "
                            "49 8b 04 24 48 89 45 d8 48 8b 4f 48 48 8b 81 50 01 00 00"));
    Put(image, 0x3a9ad0, Hex("55 48 89 e5 41 57 41 56 41 54 53 48 83 ec 50 4c 8b 3d a2 5b 49 00 "
                             "4c 8d 25 53 bc 99 00 49 8b 07 48 89 45 d8"));
    Put(image, 0x3e3460, Hex("55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec f8 00 00 00 48 8b 1d 0d c2 45 00 "
                             "49 89 fc 48 8b 03 48 89 45 d0 41 8b 44 24 04"));
    Put(image, 0x39cea0, Hex("55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 28 01 00 00 48 8b 05 cd 27 4a 00 "
                             "c5 fa 11 85 c4 fe ff ff 49 89 f8"));
    Put(image, 0x430cc0, Hex("55 48 89 e5 41 57 41 56 41 54 53 4c 8b 37 48 8b 5f 08 44 89 f7 45 89 f7 "
                            "e8 f3 ab fd ff 44 89 f7"));
    // The probe's climb support check (board owner 0xb5ca48) and the cell lookup it calls (0x228310).
    Put(image, 0x1a023c, Hex("48 8d 3d 05 c8 9b 00 0d 00 00 01 00 4c 8d 85 b0 f5 ff ff 41 89 45 10 41 8b 95 3c 01 00 00 "
                             "41 8b b5 38 01 00 00 41 8b 8d 40 01 00 00 48 8b 07 ff ca 48 8b b8 60 82 07 00 c6 85 b0 f5 "
                             "ff ff 00 e8 90 80 08 00 f6 40 10 01"));
    Put(image, 0x228310, Hex("89 f0 c1 f8 1f c4 62 78 f2 d6 41 83 c2 0f 41 29 f2 41 83 e2 f0"));
    Put(image, 0x228310 + 0x4b, Hex("89 d0 be ab aa aa aa 45 88 08 c1 f8 1f c4 e2 78 f2 c2 83 c0 2f 29 d0 48 0f af c6 48 "
                                    "c1 e8 25 44 8d 04 40 b8 d0 ff ff ff 41 c1 e0 04 41 01 d0 44 89 c2 f7 d2 83 fa cf 0f "
                                    "4f c2 42 8d 44 00 30 48 0f af f0 41 89 c1 48 c1 ee 25 c1 e6 04 8d 14 76 41 29 d1 ba "
                                    "f0 ff ff ff 41 29 c1 89 c8 c1 f8 1f 45 01 c1 c4 e2 78 f2 c1 83 c0 0f 29 c8 83 e0 f0 "
                                    "01 c8 89 c1 f7 d1 83 f9 ef 0f 4f d1 8d 4c 02 10 49 63 d2 83 e1 f0 29 c8 49 63 c9 48 "
                                    "98"));
    Put(image, 0x228310 + 0xd8, Hex("48 8d 0c 89 48 8d 04 80 48 c1 e1 0b 48 01 cf 48 c1 e0 07 48 8d 0c 92 48 01 f8 48 8d "
                                    "44 c8 38 c3"));
    // The block move step, the board's stage timer and unsupported-block fall delays (60 FPS puzzle frames).
    Put(image, 0x1c1ae6, Hex("8b 83 d0 01 00 00 c5 fa 10 05 6c 3e 46 00 48 89 df ff c0 89 83 d0 01 00 00 c5 fa 5e 85 20 ff "
                             "ff ff f6 83 ef 00 00 00 10 c5 fa 59 05 4e 3e 46 00 c5 7a 2c f0 c4 e1 da 2a c0 44 89 f6 75 07 "
                             "e8 d7 60 ff ff eb 05 e8 70 60 ff ff"));
    Put(image, 0x1c1b67, Hex("44 39 b3 d0 01 00 00 73 17"));
    Put(image, 0x625960, Hex("00 00 20 41 00 00 70 41"));
    Put(image, 0x22a0f6, Hex("41 ff 86 d4 81 07 00 4c 89 f7 e8 8b 8d ff ff c5 fa 2a c0 c4 c1 72 2a 8e dc 81 07 00 41 8b 46 "
                             "30 a8 04 c5 fa 58 c1 c5 fa 2c c8 75 72 41 8b 96 d4 81 07 00 39 ca 7f 78"));
    Put(image, 0x22a194, Hex("31 d2 41 c7 86 d4 81 07 00 00 00 00 00 39 ca 7e 88"));
    const uint64_t delays[5] = {0x22a2ea, 0x22a344, 0x22a3a4, 0x22a404, 0x22a464};
    for (unsigned slot = 0; slot < 5; ++slot) {
        std::vector<uint8_t> code = Hex("41 8b 86 68 80 07 00 8d 48 01 83 f8 18 41 89 8e 68 80 07 00 7c");
        code[3] = code[16] = uint8_t(0x68 + 4 * slot);
        if (slot == 4) code[12] = 0x3c;
        Put(image, delays[slot], code);
    }
    // Remove Cutscene Borders: the two bars, the fade's rectangle and its draw call, and the heights they load.
    Put(image, 0x7f771, Hex("48 8d 05 b8 d5 ab 00 48 8d 0d b5 d5 ab 00 c5 fa 11 55 b0 c5 e2 2a 00 8b 19 c5 fa 11 45 "
                            "b4 e8 ec d9 05 00 be 04 00 00 00 48 89 c7 e8 0f c3 05 00 c5 fa 10 55 b0 84 c0 75 6b c5 "
                            "ea 59 1d 96 6e 51 00 c5 fa 10 55 b4 c5 da 2a c3 c5 f0 57 c9 c5 d8 57 e4 bf ff 00 00 00 "
                            "be 01 00 00 00 31 d2 31 c9 c5 fa 11 45 ac c5 f8 57 c0 e8 21 19 03 00 c5 fa 10 45 b0 c5 "
                            "fa 10 55 b4 c5 d8 57 e4 bf ff 00 00 00 be 01 00 00 00 31 d2 31 c9 c5 fa 59 1d 49 6e 51 "
                            "00 c5 fa 10 45 ac c5 fa 5c cb c5 f8 57 c0 e8 eb 18 03 00"));
    Put(image, 0xc785b, Hex("48 8d 05 82 38 a7 00 c5 fa 10 00 48 8d 05 c3 54 a7 00 c5 fa 11 45 bc c5 da 2a 00 48 8d "
                            "05 b7 54 a7 00 c5 fa 11 45 c0 c5 da 2a 00 c5 fa 11 45 c4 e8 f0 58 01 00 be 04 00 00 00 "
                            "48 89 c7 e8 13 42 01 00 84 c0 74 4c c5 fa 10 05 7f 30 4e 00 8b 73 08 c5 fa 10 55 c0 c5 "
                            "fa 10 5d c4 c5 d8 57 e4 31 d2 c5 fa 59 4b 58 c5 fa 2c c1 c5 fa 59 4b 5c c1 e0 18 c5 fa "
                            "2c c9 c5 fa 59 4b 60 c5 fa 59 43 64 0f b6 c9 c1 e1 10 09 c1 c5 fa 2c c1 c5 f0 57 c9 eb "
                            "5b"));
    Put(image, 0xc7900, Hex("c5 fa 59 0d 1c 30 4e 00"));
    Put(image, 0xc795f, Hex("e8 9c 97 fe ff"));
    Put(image, 0x596648, Hex("00 00 03 43 00 00 04 43"));
    Put(image, 0x5aa924, Hex("00 00 03 43"));
    for (const auto& site : cfb_test::kInterfaceSites) Put(image, site.at, Hex(site.bytes));
    return image;
}

bool CheckTiming(const std::vector<uint8_t>& image, std::string* why = nullptr) {
    char error[256] = "";
    const int ok = cfb_frame_timing_check(image.data(), image.size(), cfb_frame_timing_sites(kBuild), error, sizeof(error));
    if (why) *why = error;
    return ok != 0;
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

bool PlanBorders(const std::vector<uint8_t>& image, CfbPatchSet& set, std::string* why = nullptr) {
    char error[256] = "";
    const int ok = cfb_cutscene_borders_plan(image.data(), image.size(), cfb_cutscene_borders_sites(kBuild), &set, error,
                                             sizeof(error));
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
    CHECK(cfb_frame_timing_sites(kBuild) && !cfb_frame_timing_sites("CUSA14836-1.01") && !cfb_frame_timing_sites(nullptr));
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

// The original 30 FPS timing every Frame rate keeps: checked, never written, each verified instruction refusing it.
void TestCutsceneBorders() {
    const std::vector<uint8_t> original = SupportedImage();
    std::vector<uint8_t> image = original;
    CfbPatchSet set;
    CHECK(PlanBorders(image, set) && set.count == 2 && Apply(image, set));
    std::vector<uint64_t> changed;
    for (uint64_t i = 0; i < kImageSize; ++i) {
        if (image[i] != original[i]) changed.push_back(i);
    }
    CHECK((changed == std::vector<uint64_t>{0x7f7a8, 0xc789f, 0xc78a0}));
    CHECK(Bytes(image, 0x7f7a8, "eb 6b") && Bytes(image, 0xc789f, "66 90"));
    std::string why;
    CHECK(!PlanBorders(image, set, &why) && set.count == 0);

    struct Damage {
        uint64_t at;
        const char* reason;
    };
    // Every code byte, call target, address and height the plan reads.
    const Damage damages[] = {
        {0x7f774, "cutscene bars differ"}, {0x7f77b, "cutscene bars differ"}, {0x7f790, "cutscene bars differ"},
        {0x7f795, "cutscene bars differ"}, {0x7f79d, "cutscene bars differ"}, {0x7f7a8, "cutscene bars differ"},
        {0x7f7a9, "cutscene bars differ"}, {0x7f7ae, "cutscene bars differ"}, {0x7f7c4, "cutscene bars differ"},
        {0x7f7db, "cutscene bars differ"}, {0x7f811, "cutscene bars differ"}, {0x59664b, "cutscene bars differ"},
        {0x59664e, "cutscene bars differ"}, {0xc785e, "screen fade differs"}, {0xc7869, "screen fade differs"},
        {0xc7879, "screen fade differs"}, {0xc788c, "screen fade differs"}, {0xc7891, "screen fade differs"},
        {0xc7899, "screen fade differs"}, {0xc789f, "screen fade differs"}, {0xc78a0, "screen fade differs"},
        {0xc78ec, "screen fade differs"}, {0xc7904, "screen fade differs"}, {0xc7960, "screen fade differs"}, {0x5aa926, "screen fade differs"},
    };
    for (const Damage& damage : damages) {
        std::vector<uint8_t> bad = original;
        bad[damage.at] ^= 0x01;
        const bool refused = !PlanBorders(bad, set, &why) && set.count == 0 && why.find(damage.reason) != std::string::npos;
        CHECK(refused);
        if (!refused) std::printf("  %llx: %s\n", static_cast<unsigned long long>(damage.at), why.c_str());
    }
    for (const auto& [at, length] : {std::pair<uint64_t, size_t>{0x7f771, 164}, {0xc785b, 146}}) {
        std::vector<uint8_t> twice = original;
        std::copy_n(original.begin() + std::ptrdiff_t(at), length, twice.begin() + 0x900000);
        CHECK(!PlanBorders(twice, set) && set.count == 0);
    }
    char error[256];
    CHECK(!cfb_cutscene_borders_sites("CUSA00000-1.00") && !cfb_cutscene_borders_sites(nullptr));
    CHECK(!cfb_cutscene_borders_plan(original.data(), original.size(), nullptr, &set, error, sizeof(error)) &&
          std::string(error) == "not a supported game build");
    CHECK(!cfb_cutscene_borders_plan(original.data(), 0xc7000, cfb_cutscene_borders_sites(kBuild), &set, error, sizeof(error)));

    // A relocation over either change refuses the set.
    CHECK(PlanBorders(original, set));
    for (const uint64_t target : {uint64_t(0x7f7a1), uint64_t(0xc78a0)}) {
        CHECK(!cfb_patch_check_relocations(&set, &target, 1, error, sizeof(error)));
    }
    const uint64_t beside[] = {0x7f7a0, 0x7f7aa, 0xc7897, 0xc78a1};
    CHECK(cfb_patch_check_relocations(&set, beside, std::size(beside), error, sizeof(error)));
}

void TestFrameTiming() {
    const std::vector<uint8_t> original = SupportedImage();
    std::vector<uint8_t> image = original;
    std::string why;
    CHECK(CheckTiming(image, &why) && why.empty());
    CHECK(image == original);
    const CfbFrameTimingSites* sites = cfb_frame_timing_sites(kBuild);
    CHECK(cfb_rel32_target(image.data(), image.size(), sites->flip_rate_request + 10, 5) == sites->flip_rate_setter &&
          cfb_rel32_target(image.data(), image.size(), sites->engine_default + 4, 7) == sites->framework &&
          image[sites->startup_request + 6] == 30 && image[sites->engine_default + 12] == 30);

    struct Damage {
        uint64_t at;
        uint8_t value;
        const char* reason;
    };
    const Damage damages[] = {
        {0xe17bc, 0x3c, "start-up frame rate request differs"},
        {0xe17c2, 0x00, "start-up frame rate request differs"},
        {0x40a064, 0x3c, "engine's frame rate default differs"},
        {0x40a07b, 0x30, "engine's frame rate default differs"},
        {0x40a05f, 0xde, "engine's frame rate default differs"},
        {0x40ce0f, 0x2e, "per-frame flip rate request differs"},
        {0x40ce15, 0x30, "per-frame flip rate request differs"},
        {0x40ce17, 0x86, "per-frame flip rate request differs"},
        {0x4157a7, 0x3c, "flip rate setter differs"},
        {0x4157ad, 0x0e, "flip rate setter differs"},
        {0x585420, 0x90, "flip rate setter differs"},
        {0xdff75, 0x58, "game process step differs"},
    };
    for (const Damage& damage : damages) {
        std::vector<uint8_t> bad = original;
        bad[damage.at] = damage.value;
        const bool refused = !CheckTiming(bad, &why) && why.find(damage.reason) != std::string::npos;
        CHECK(refused);
        if (!refused) std::printf("  damage at 0x%llx: %s\n", (unsigned long long)damage.at, why.c_str());
    }
    std::vector<uint8_t> twice = original;
    std::copy_n(original.begin() + 0x4157a0, 27, twice.begin() + 0x900000);
    CHECK(!CheckTiming(twice, &why) && why.find("flip rate setter differs") != std::string::npos);
    char error[128];
    CHECK(!cfb_frame_timing_check(original.data(), original.size(), nullptr, error, sizeof(error)) &&
          std::string(error) == "not a supported game build");
    CHECK(!cfb_frame_timing_check(original.data(), 0xd00000, sites, error, sizeof(error)));

    // No preset of Render resolution, with Skip Intro on or off, writes a byte of the timing it relies on.
    for (const CfbResolution& preset : cfb_resolutions) {
        for (const bool skip : {false, true}) {
            std::vector<uint8_t> patched = original;
            CfbPatchSet all{}, set;
            CHECK(Plan(patched, preset.key, set) && cfb_patch_merge(&all, &set, error, sizeof(error)));
            if (skip) CHECK(PlanSkip(patched, set) && cfb_patch_merge(&all, &set, error, sizeof(error)));
            CHECK(Apply(patched, all) && CheckTiming(patched, &why));
        }
    }
}

// Above 30 FPS: one byte of the flip rate setter, so 30 asks for flip rate 0 and 15 still for 2; the engine
// loop, its tasks, the app callback and the fibers are left as they are. It merges with every Render resolution preset
// and Skip Intro, a relocation over its byte refuses it, and a changed setter keeps the original 30 FPS.
bool PlanEveryVblank(const std::vector<uint8_t>& image, CfbPatchSet& set, std::string* why = nullptr) {
    char error[256] = "";
    const int ok = cfb_frame_timing_plan_every_vblank(image.data(), image.size(), cfb_frame_timing_sites(kBuild), &set,
                                                      error, sizeof(error));
    if (why) *why = error;
    return ok != 0;
}

void TestEveryVblank() {
    const std::vector<uint8_t> original = SupportedImage();
    std::vector<uint8_t> image = original;
    CfbPatchSet set;
    std::string why;
    CHECK(PlanEveryVblank(image, set, &why) && set.count == 1);
    CHECK(Apply(image, set, &why));
    CHECK(image[0x4157a7] == 0x1f && image[0x4157ad] == 0x0f && image[0x4157af] == 0x02);
    std::size_t changed = 0;
    for (uint64_t i = 0; i < kImageSize; ++i) changed += image[i] != original[i];
    CHECK(changed == 1);
    CHECK(!PlanEveryVblank(image, set, &why) && set.count == 0); // a patched image is not the verified one
    for (const uint64_t at : {uint64_t(0x4157a7), uint64_t(0x40a064), uint64_t(0x40ce16), uint64_t(0xdff70)}) {
        std::vector<uint8_t> bad = original;
        bad[at] ^= 0x01;
        CHECK(!PlanEveryVblank(bad, set, &why) && set.count == 0 && !why.empty());
    }
    char error[128];
    for (const CfbResolution& preset : cfb_resolutions) {
        for (const bool skip : {false, true}) {
            std::vector<uint8_t> patched = original;
            CfbPatchSet all{}, part;
            CHECK(Plan(patched, preset.key, part) && cfb_patch_merge(&all, &part, error, sizeof(error)));
            if (skip) CHECK(PlanSkip(patched, part) && cfb_patch_merge(&all, &part, error, sizeof(error)));
            CHECK(PlanEveryVblank(patched, part) && cfb_patch_merge(&all, &part, error, sizeof(error)));
            CHECK(cfb_timing_plan_with(patched.data(), patched.size(), cfb_timing_sites(kBuild), CFB_TIMING_DEFAULT,
                                       0x7ff000, &part, error, sizeof(error)) &&
                  cfb_patch_merge(&all, &part, error, sizeof(error)));
            // The gameplay probe fits beside every preset, Skip Intro and every timing correction.
            const CfbProbeHooks probe{0x1111222233334444, 0x5555666677778888, 0x10000, 0};
            error[0] = 0;
            const bool probed = cfb_probe_plan(patched.data(), patched.size(), cfb_probe_sites(kBuild), &probe, &part,
                                               error, sizeof(error)) &&
                                part.count == CFB_PROBE_ENTRIES + 2 && cfb_patch_merge(&all, &part, error, sizeof(error));
            CHECK(probed);
            if (!probed) std::printf("  %s, skip %d: %s (%zu changes)\n", preset.key, skip, error, part.count);
            CHECK(all.count <= CFB_PATCH_SET_MAX && Apply(patched, all) && patched[0x4157a7] == 0x1f);
        }
    }
    CHECK(PlanEveryVblank(original, set));
    const uint64_t over[] = {0x4157a0}, beside[] = {0x4157a8, 0x41579f - 7};
    CHECK(!cfb_patch_check_relocations(&set, over, 1, error, sizeof(error)));
    CHECK(cfb_patch_check_relocations(&set, beside, 2, error, sizeof(error)));
}

// Changes are checked whole: inside the image, on their original bytes, never overlapping; a refused set writes nothing.
// The changes of `image` with every Render resolution and every frame rate above 30 FPS, as the loader merges them.
bool PlanCutsceneMatrix(const std::vector<uint8_t>& image, CfbPatchSet& borders, std::vector<CfbPatchSet>& resolutions,
                        std::string& why) {
    char error[256] = "";
    why.clear();
    if (!PlanBorders(image, borders, &why)) return false;
    for (const CfbResolution& preset : cfb_resolutions) {
        CfbPatchSet all = borders, part{};
        if (!Plan(image, preset.key, part) || !cfb_patch_merge(&all, &part, error, sizeof(error))) {
            why = std::string(preset.key) + ": " + error;
            return false;
        }
        resolutions.push_back(part);
        if (!PlanSkip(image, part) || !cfb_patch_merge(&all, &part, error, sizeof(error))) {
            why = std::string("Skip Intro: ") + error;
            return false;
        }
        for (const int hz : {60, 90, 120, 144, 165, 240}) {
            constexpr uint64_t kThunk = 0x7ff000;
            const uint64_t constants =
                ((image.size() + 4095) & ~uint64_t(4095)) + CFB_NATIVE_TEXT_POOL - CFB_TIMING_CONSTANT_BYTES;
            const CfbTimingTarget target{hz, kThunk, constants};
            CfbPatchSet rate = all;
            if (!PlanEveryVblank(image, part) || !cfb_patch_merge(&rate, &part, error, sizeof(error)) ||
                !cfb_timing_plan_target(image.data(), image.size(), cfb_timing_sites(kBuild), CFB_TIMING_DEFAULT, &target,
                                        &part, error, sizeof(error)) ||
                !cfb_patch_merge(&rate, &part, error, sizeof(error)) ||
                !cfb_patch_check(image.data(), image.size(), &rate, error, sizeof(error))) {
                why = std::to_string(hz) + " FPS: " + error;
                return false;
            }
        }
    }
    return true;
}

void TestCutsceneBordersMatrix() {
    CfbPatchSet borders;
    std::vector<CfbPatchSet> resolutions;
    std::string why;
    const bool planned = PlanCutsceneMatrix(SupportedImage(), borders, resolutions, why);
    CHECK(planned && resolutions.size() == std::size(cfb_resolutions));
    if (!planned) std::printf("  %s\n", why.c_str());
}

int ExportCutsceneBorders(const char* path) {
    std::ifstream file(cfb::PathFromUtf8(path), std::ios::binary);
    const std::vector<uint8_t> image((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    CfbPatchSet borders;
    std::vector<CfbPatchSet> resolutions;
    std::string why;
    if (!PlanCutsceneMatrix(image, borders, resolutions, why)) {
        std::fprintf(stderr, "Remove Cutscene Borders: %s\n", why.c_str());
        return 1;
    }
    const auto emit = [](const std::string& kind, const CfbPatchSet& set) {
        for (size_t i = 0; i < set.count; ++i) {
            std::printf("%s %llx ", kind.c_str(), static_cast<unsigned long long>(set.items[i].offset));
            for (size_t b = 0; b < set.items[i].length; ++b) std::printf("%02x", unsigned(set.items[i].replacement[b]));
            std::printf("\n");
        }
    };
    emit("cutscene-patch", borders);
    for (size_t i = 0; i < resolutions.size(); ++i) {
        std::printf("cutscene-with %s\n", cfb_resolutions[i].key);
        emit(std::string("cutscene-resolution ") + cfb_resolutions[i].key, resolutions[i]);
    }
    for (const int hz : {60, 90, 120, 144, 165, 240}) std::printf("cutscene-rate %d\n", hz);
    return 0;
}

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
    locators = cfb_cutscene_borders_locators(&count);
    const uint64_t borders_at[] = {0x7f771, 0xc785b};
    CHECK(count == std::size(borders_at));
    for (std::size_t i = 0; i < count && i < std::size(borders_at); ++i) {
        uint64_t first = 0;
        CHECK(cfb_pattern_count(image.data(), image.size(), locators[i].pattern, locators[i].count, 2, &first) == 1 &&
              first == borders_at[i] && locators[i].name && *locators[i].name);
    }
    locators = cfb_frame_timing_locators(&count);
    const uint64_t timing_at[] = {0xe17b6, 0x40a058, 0x40ce0c, 0x4157a0, 0xdff6e};
    CHECK(count == std::size(timing_at));
    for (std::size_t i = 0; i < count && i < std::size(timing_at); ++i) {
        uint64_t first = 0;
        CHECK(cfb_pattern_count(image.data(), image.size(), locators[i].pattern, locators[i].count, 2, &first) == 1 &&
              first == timing_at[i] && locators[i].name && *locators[i].name);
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
void TestCutsceneBordersSetting(const fs::path& base) {
    using namespace cfb;
    const fs::path file = base / "cutscene.ini";
    const std::string path = Utf8(file);
    const auto all = ManagedSettings();
    CHECK(std::any_of(all.begin(), all.end(), [](const ManagedSetting& s) {
        return s.key == kRemoveCutsceneBordersKey && s.default_value == "0";
    }));
    CHECK(std::string(kRemoveCutsceneBordersKey) == "remove_cutscene_borders");
    CHECK(IsValidSetting(kRemoveCutsceneBordersKey, "1") && !IsValidSetting(kRemoveCutsceneBordersKey, "maybe"));
    CHECK(cfb_remove_cutscene_borders(nullptr) == 0 && cfb_remove_cutscene_borders("") == 0 &&
          cfb_remove_cutscene_borders(path.c_str()) == 0);

    // A file from before the option: off, its other values kept through a change of the option.
    std::ofstream(file) << "skip_intro = 1\nframe_rate = 60\nrender_resolution = 4K\n";
    CHECK(cfb_remove_cutscene_borders(path.c_str()) == 0);
    for (const bool on : {true, false}) {
        LauncherSettings settings(file);
        settings.Set(kRemoveCutsceneBordersKey, on ? "1" : "0");
        CHECK(settings.Save());
        CHECK(cfb_remove_cutscene_borders(path.c_str()) == int(on) && cfb_skip_intro(path.c_str()) == 1 &&
              cfb_frame_rate_requested(path.c_str()) == 60 && cfb_render_resolution(path.c_str()) == 5);
    }
    std::ofstream(file) << "remove_cutscene_borders = perhaps\n";
    CHECK(cfb_remove_cutscene_borders(path.c_str()) == 0);
    std::ofstream(file) << "remove_cutscene_borders = 1\n";
    CHECK(cfb_remove_cutscene_borders(path.c_str()) == 1);
    LauncherSettings settings(file);
    settings.ResetToDefaults();
    CHECK(settings.Save() && cfb_remove_cutscene_borders(path.c_str()) == 0);
}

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

// The Frame rate: one key, every choice saved and read back by the launcher and the game start; anything else is the
// original 30 FPS, as is a missing file or key and Reset.
void TestFrameRateSetting(const fs::path& base) {
    using namespace cfb;
    const fs::path file = base / "frame_rate.ini";
    const std::string path = Utf8(file);
    const std::string original = frame_rate::kDefault.label;
    CHECK(original == "30 FPS (Original)" && frame_rate::kDefault.fps == 30);
    CHECK(cfb_frame_rate_label(path.c_str()) == original && cfb_frame_rate_label(nullptr) == original &&
          cfb_frame_rate_label("") == original);
    const auto all = ManagedSettings();
    CHECK(std::count_if(all.begin(), all.end(), [](const ManagedSetting& s) {
              return s.key == kFrameRateKey && s.default_value == "30";
          }) == 1);
    for (const frame_rate::Choice& choice : frame_rate::kChoices) {
        CHECK(IsValidSetting(kFrameRateKey, choice.id) && std::to_string(choice.fps) == choice.id);
        {
            LauncherSettings settings(file);
            settings.Set(kFrameRateKey, choice.id);
            CHECK(settings.Save());
        }
        const LauncherSettings reloaded(file);
        CHECK(reloaded.Get(kFrameRateKey, "") == choice.id && cfb_frame_rate_label(path.c_str()) == std::string(choice.label));
        CHECK(cfb_frame_rate_requested(path.c_str()) == choice.fps &&
              cfb_frame_rate_engine_hz(path.c_str()) == (choice.available ? choice.fps : 0));
    }
    CHECK(cfb_frame_rate_engine_hz(nullptr) == 30 && cfb_frame_rate_engine_hz("") == 30 &&
          cfb_frame_rate_requested(nullptr) == 30);
    for (const char* invalid : {"", "59", "15", "45", "30.0", " 30", "unlimited", "Unlimited", "-1", "1000", "30 FPS"}) {
        CHECK(!IsValidSetting(kFrameRateKey, invalid));
        std::ofstream(file, std::ios::trunc) << "frame_rate = " << invalid << "\r\n";
        const LauncherSettings settings(file);
        CHECK(settings.Get(kFrameRateKey, frame_rate::kDefault.id) == "30" && cfb_frame_rate_label(path.c_str()) == original);
    }
    // A file from before the setting, then a choice, then Reset.
    std::ofstream(file, std::ios::trunc) << "# older file\nskip_intro = 1\r\n";
    CHECK(cfb_frame_rate_label(path.c_str()) == original);
    {
        LauncherSettings settings(file);
        settings.Set(kFrameRateKey, "144");
        CHECK(settings.Save());
    }
    CHECK(cfb_frame_rate_label(path.c_str()) == std::string("144 FPS") && cfb_skip_intro(path.c_str()) &&
          cfb_frame_rate_engine_hz(path.c_str()) == 144);
    {
        LauncherSettings settings(file);
        settings.ResetToDefaults();
        CHECK(settings.Save());
    }
    CHECK(LauncherSettings(file).Get(kFrameRateKey, "") == "30" && cfb_frame_rate_label(path.c_str()) == original);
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
    CHECK(InOrder(loader, {"static const CfbResolution *plan_game_patches(", "if (cfb_remove_cutscene_borders(settings_file)) {",
                           "cfb_cutscene_borders_plan(image,size,cfb_cutscene_borders_sites(build),",
                           "cfb_patch_check_relocations(&set,targets,", "cfb_patch_merge(patches,&set,",
                           "cutscenes keep their black bars", "free(targets);"}));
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
    CHECK(InOrder(pages, {"void GameplayRows(", "ui.Toggle(\"Skip Intro\"", "ui.Toggle(\"Remove Cutscene Borders\"",
                          "kRemoveCutsceneBordersKey, false, \"Off\", \"On\"", "ui.Toggle(\"Enable DLC Content\""}));
    // Frame rate is the Gameplay page's first row; the rows that were there keep their order.
    CHECK(InOrder(pages, {"void GameplayRows(", "ui.Combo(\"Frame rate\", frame_rate::kHelp, kFrameRateKey,",
                          "ui.Combo(\"Text Language\"", "ui.Toggle(\"Frame rate in title\"",
                          "ui.Toggle(\"Render resolution in title\"", "ui.Toggle(\"Frame counter\"",
                          "ui.Toggle(\"Skip Intro\"", "ui.Toggle(\"Trophy notifications\"", "\"Allow overlay programs\""}));
    CHECK(pages.find("Voice Language") == std::string::npos);
    // The game start names the Frame rate and checks the timing after the game patches are planned; nothing is written.
    CHECK(InOrder(loader, {"static const CfbResolution *plan_game_patches(", "cfb_skip_intro_plan(",
                           "cfb_frame_rate_label(settings_file)", "cfb_frame_timing_check(image,size,"
                           "cfb_frame_timing_sites(build),", "free(targets);"}));
    CHECK(loader.find("cfb_frame_timing_check") < loader.find("cfb_patch_apply(image,size,&game_patches,"));
    // A rate above 30 FPS is planned only when chosen and supported, with the relocation check and merged into the one
    // set, so a refused or failed set leaves the original 30 FPS; Unlimited says it is unavailable and runs 30 FPS.
    CHECK(InOrder(loader, {"const int requested=cfb_frame_rate_requested(settings_file);", "*engine_hz=30;",
                           "if (!requested) {", "Unlimited is not available", "} else if (requested!=30) {",
                           "if (!cfb_timing_rate_supported(requested) ||",
                           "cfb_frame_timing_plan_every_vblank(image,size,cfb_frame_timing_sites(build),&set,",
                           "plan_timing((unsigned char *)image,size,build,requested,&timing,",
                           "cfb_patch_check_relocations(&set,targets,", "cfb_patch_merge(patches,&set,",
                           "the game runs at the original 30 FPS", "*engine_hz=requested;", "free(targets);"}));
    CHECK(InOrder(loader, {"if (cfb_patch_apply(image,size,&game_patches,error,sizeof(error))) {",
                           "cfb_timing_set_engine_hz(engine_hz);", "if (probe_planned || engine_hz!=30) {",
                           "cfb_timing_start(&probe);", "if (engine_hz!=30) {",
                           "if (gpu_enabled) cfbgpu_set_engine_rate(engine_hz);", "} else {",
                           "Game patches: none applied", "engine_hz=30;"}));
    CHECK(CfbTitle::Compose({.base = "Catherine: Full Body", .show_fps = true, .fps = 60.0, .simulation_fps = 30.0}) ==
          "Catherine: Full Body | FPS: 60.00 (simulation 30.00)");
    CHECK(CfbTitle::Compose({.base = "Catherine: Full Body", .show_fps = true, .fps = 60.0, .presented_fps = 144.0,
                             .simulation_fps = 30.0}) == "Catherine: Full Body | FPS: 60.00 (simulation 30.00, presented 144.00)");
    CHECK(CfbTitle::Compose({.base = "Catherine: Full Body", .show_fps = true, .fps = 30.0}) ==
          "Catherine: Full Body | FPS: 30.00");
    CHECK(CfbTitle::Compose({.base = "Catherine: Full Body", .show_fps = true, .fps = 30.0, .presented_fps = 144.0}) ==
          "Catherine: Full Body | FPS: 30.00 (presented 144.00)");
    CHECK(CfbTitle::Compose({.base = "Catherine: Full Body", .show_resolution = true, .width = 2560, .height = 1440,
                             .show_fps = true, .fps = 29.97, .presented_fps = 30.2}) ==
          "Catherine: Full Body | 2560x1440 | FPS: 29.97");
}

} // namespace

// The online hooks' routines: every byte of every range counts, a range that differs refuses only its own groups, and the
// installers ask for the executable family, so the regional builds of one family are treated alike.
void TestOnlineSites() {
    constexpr unsigned kGroups[] = {CFB_ONLINE_FRIEND_ROOM, CFB_ONLINE_SCREENS, CFB_ONLINE_RANKED};
    std::vector<uint8_t> image(kImageSize, 0);
    unsigned group = 0, seen = 0;
    uint64_t at = 0;
    const uint8_t* bytes = nullptr;
    size_t length = 0, count = 0;
    std::vector<std::pair<uint64_t, uint64_t>> spans;
    for (; cfb_online_range(count, &group, &at, &bytes, &length); ++count) {
        CHECK(length > 0 && at + length <= kImageSize);
        CHECK(std::none_of(spans.begin(), spans.end(),
                           [&](const auto& span) { return span.first < at + length && span.second > at; }));
        spans.emplace_back(at, at + length);
        std::copy_n(bytes, length, image.begin() + std::ptrdiff_t(at));
        seen |= group;
    }
    CHECK(count > 0 && seen == (CFB_ONLINE_FRIEND_ROOM | CFB_ONLINE_SCREENS | CFB_ONLINE_RANKED));
    const CfbOnlineSites* sites = cfb_online_sites(kBuild);
    CHECK(sites && !cfb_online_sites("CUSA99999-1.00") && !cfb_online_sites("") && !cfb_online_sites(nullptr));
    if (!sites) {
        return;
    }
    char error[256] = "";
    for (const unsigned wanted : kGroups) {
        CHECK(cfb_online_check(image.data(), image.size(), sites, wanted, error, sizeof(error)) && !error[0]);
    }
    CHECK(!cfb_online_check(image.data(), image.size(), nullptr, seen, error, sizeof(error)) &&
          std::strstr(error, "not a supported game build"));
    CHECK(!cfb_online_check(nullptr, image.size(), sites, seen, error, sizeof(error)));
    CHECK(!cfb_online_check(image.data(), 0x1000, sites, CFB_ONLINE_SCREENS, error, sizeof(error)));
    CHECK(!cfb_online_check(image.data(), sites->game_pointer + 7, sites, CFB_ONLINE_RANKED, nullptr, 0));
    for (size_t i = 0; cfb_online_range(i, &group, &at, &bytes, &length); ++i) {
        for (const uint64_t damaged : {at, at + length - 1}) {
            image[damaged] ^= 0xff;
            for (const unsigned wanted : kGroups) {
                CHECK((cfb_online_check(image.data(), image.size(), sites, wanted, error, sizeof(error)) != 0) ==
                      !(wanted & group));
            }
            image[damaged] ^= 0xff;
        }
    }
    const std::string menu = Source("src/runtime_online_menu.cpp"), score = Source("src/runtime_score.cpp"),
                      loader = Source("src/loader.c");
    CHECK(loader.find("online_menu(game_build.key)") != std::string::npos);
    CHECK(loader.find("online_score(game_build.key)") != std::string::npos);
    CHECK(menu.find("CUSA1") == std::string::npos && score.find("CUSA1") == std::string::npos);
    CHECK(menu.find("cfb_online_check(") != std::string::npos && score.find("CFB_ONLINE_RANKED") != std::string::npos);
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--export-cutscene-borders") return ExportCutsceneBorders(argv[2]);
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
    TestCutsceneBorders();
    TestCutsceneBordersMatrix();
    TestFrameTiming();
    TestEveryVblank();
    TestPatchSets();
    TestUiCanvas();
    TestLocators();
    TestOnlineSites();
    TestCutsceneBordersSetting(base);
    TestSettings(base);
    TestFrameRateSetting(base);
    TestLoaderAndReadout();
    if (SafeRoot(base)) fs::remove_all(base, ec);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
