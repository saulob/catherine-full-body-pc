// Focused tests of the timing corrections above 30 FPS (src/game_timing.c): the verified sites on a synthetic
// image and, when the prepared boot image is present, on the real executable (read only); each correction group on
// its own; every supported rate, 60 Hz byte for byte the approved plan; the SYNC bytes run by a tiny interpreter; the
// Timing telemetry on a model of guest memory. No game, no window, no device.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "frame_timing.h"
#include "game_timing.h"
#include "interface_probe.h"
#include "support/interface_sites.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++g_checks;                                             \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

constexpr char kBuild[] = "CUSA14836-1.00";
constexpr int kMatrixRates[] = {60, 90, 120, 144, 165, 240};

// One cell of the timing matrix that tools\test.ps1 collects: PASS only when no check failed since `before`.
void Cell(int fps, const char* category, const char* kind, const char* detail, int before) {
    std::printf("MATRIX %d %s %s %s %s\n", fps, category, g_failures == before ? "PASS" : "FAIL", kind, detail);
}

// The interface's matrix categories: menu input, menu animations, dialog timing and puzzle icon timing.
void InterfaceCells(int fps, const char* kind, const char* detail, int before) {
    for (const char* category : {"input", "menu", "dialog", "puzzle"}) Cell(fps, category, kind, detail, before);
}
bool IsMatrixRate(int hz) { return std::find(std::begin(kMatrixRates), std::end(kMatrixRates), hz) != std::end(kMatrixRates); }
constexpr uint64_t kImageSize = 0xd50000;
constexpr uint64_t kFallDelays[5] = {0x22a2ea, 0x22a344, 0x22a3a4, 0x22a404, 0x22a464};
constexpr size_t kWidgetPatches = 86 + CFB_TIMING_STEP_WINDOWS + CFB_TIMING_COUNTER_TESTS + 4;
// The other groups, the menu input, the tween and the widgets, the gates with the fade and the slides.
constexpr size_t kDefaultPatches = 36 + 4 + 1 + kWidgetPatches + CFB_TIMING_FRAME_GATES + 3;

std::vector<uint8_t> Hex(const char* text) {
    std::vector<uint8_t> bytes;
    std::istringstream in(text);
    for (std::string byte; in >> byte;) bytes.push_back(uint8_t(std::stoul(byte, nullptr, 16)));
    return bytes;
}

void Put(std::vector<uint8_t>& image, uint64_t at, const std::vector<uint8_t>& bytes) {
    std::copy(bytes.begin(), bytes.end(), image.begin() + std::ptrdiff_t(at));
}

std::string ReadSource(const char* relative) {
    std::ifstream in(std::filesystem::path(CFB_SOURCE_DIR) / relative, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

bool InOrder(const std::string& text, std::initializer_list<const char*> parts) {
    size_t at = 0;
    for (const char* part : parts) {
        at = text.find(part, at);
        if (at == std::string::npos) return false;
        at += std::strlen(part);
    }
    return true;
}

// The supported build's instructions at the timing sites, the original frame timing, and the script process, VM,
// WaitFrame and padding the removed hooks used, which must stay untouched; everything else is zero.
std::vector<uint8_t> SupportedImage() {
    std::vector<uint8_t> image(kImageSize, 0);
    Put(image, 0x335b52, Hex("4c 8d 15 f7 16 00 00 48 8d 05 70 16 00 00 48 8d 7d c8 be 00 00 00 00 41 b8 01 00 00 00 41 b9 "
                             "01 00 00 00"));
    Put(image, 0x3371d0, Hex("55 48 89 e5 41 57 41 56 53 48 83 ec 18 4c 8b 3d a4 84 50 00 48 8d 0d 55 89 4f 00 4c 8d 75 d0 "
                             "49 8b 07 48 83 c1 10 48 89 45 e0 48 89 4d d0 48 8b 47 08 4c 89 f7 48 89 45 d8 e8 32 9f da "
                             "ff 48 89 c7 e8 da 00 00 00"));
    Put(image, 0x337331, Hex("83 f8 01 74 da 83 f8 02 74 15 85 c0 75 db c7 83 14 02 00 00 00 00 00 00 b8 02 00 00 00 eb 11 "
                             "ff 83 14 02 00 00 ff 83 10 02 00 00 b8 01 00 00 00"));
    Put(image, 0xdebf0, Hex("55 48 89 e5 41 56 53 e8 b4 b1 2c 00 41 89 c6 90 e8 eb 29 35 00 e8 a6 b1 2c 00 89 c3 44 39 f3 "
                            "75 0d bf c8 00 00 00 e8 25 3e 35 00 44 89 f3 e8 4d 2c 35 00 41 89 de 84 c0 74 d6 5b 41 5e 5d "
                            "c3"));
    Put(image, 0x431870, Hex("48 8d 05 c9 3e 91 00 8a 00 c0 e8 04 24 01 c3"));
    Put(image, 0x41842b, Hex("e8 a0 b6 16 00 90 90 90 90 90 90 90 90 90 90 90 90 90 90 90 90"));
    Put(image, 0x16b6b, Hex("e8 60 cf 56 00 90 90 90 90 90 90 90 90 90 90 90 90 90 90 90 90"));
    // The flow-script SYNC command and the reader of its frame count.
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
    // The character update's action loop.
    Put(image, 0x19e7e3, Hex("e8 d8 cd 00 00 48 8d 75 cf 4c 89 f7 88 45 cf e8 49 2f 01 00 41 8b 9e 40 02 00 00 85 db 7e 1d "
                             "4c 8d 7d cf 66 2e 0f 1f 84 00 00 00 00 00 4c 89 f7 4c 89 fe e8 a5 01 00 00 ff cb 75 f1 4c 89 "
                             "f7 e8 29 30 01 00 41 83 be f0 06 00 00 00 78 04 c6 45 cf 01"));
    // The original frame timing (src/frame_timing.c), which the corrections require.
    Put(image, 0xe17b6, Hex("48 b8 00 00 00 04 1e 00 00 00 c4 e1 f9 6e c9"));
    Put(image, 0x40a058, Hex("41 8b 46 0c 48 8d 1d dd b6 93 00 b9 1e 00 00 00 ba 18 00 00 00 4c 89 e6 85 c0 48 8d 7b 14 0f "
                             "45 c8 89 4b 2c"));
    Put(image, 0x40ce0c, Hex("48 8d 0d 2d 89 93 00 8b 71 2c e8 85 89 00 00"));
    Put(image, 0x4157a0, Hex("8b 7f 20 31 c0 83 fe 1e 0f 94 c0 83 fe 0f be 02 00 00 00 0f 45 f0 e9 65 fc 16 00"));
    Put(image, 0x585420, Hex("ff 25 7a b4 2b 00"));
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
    Put(image, 0xdff6e, Hex("48 8b 4f 48 48 8b 81 50 01 00 00 48 85 c0 0f 84 b5 00 00 00 f6 81 20 01 00 00 01 0f 85 a8 00 "
                            "00 00"));
    // The block move step, its commit compare and constants; the board's stage timer and unsupported-block delays.
    Put(image, 0x1c1ae6, Hex("8b 83 d0 01 00 00 c5 fa 10 05 6c 3e 46 00 48 89 df ff c0 89 83 d0 01 00 00 c5 fa 5e 85 20 ff "
                             "ff ff f6 83 ef 00 00 00 10 c5 fa 59 05 4e 3e 46 00 c5 7a 2c f0 c4 e1 da 2a c0 44 89 f6 75 07 "
                             "e8 d7 60 ff ff eb 05 e8 70 60 ff ff"));
    Put(image, 0x1c1b67, Hex("44 39 b3 d0 01 00 00 73 17"));
    Put(image, 0x625960, Hex("00 00 20 41 00 00 70 41"));
    Put(image, 0x22a0f6, Hex("41 ff 86 d4 81 07 00 4c 89 f7 e8 8b 8d ff ff c5 fa 2a c0 c4 c1 72 2a 8e dc 81 07 00 41 8b 46 "
                             "30 a8 04 c5 fa 58 c1 c5 fa 2c c8 75 72 41 8b 96 d4 81 07 00 39 ca 7f 78"));
    Put(image, 0x22a194, Hex("31 d2 41 c7 86 d4 81 07 00 00 00 00 00 39 ca 7e 88"));
    for (unsigned slot = 0; slot < 5; ++slot) {
        std::vector<uint8_t> code = Hex("41 8b 86 68 80 07 00 8d 48 01 83 f8 18 41 89 8e 68 80 07 00 7c");
        code[3] = code[16] = uint8_t(0x68 + 4 * slot);
        if (slot == 4) code[12] = 0x3c;
        Put(image, kFallDelays[slot], code);
    }
    for (const auto& site : cfb_test::kInterfaceSites) Put(image, site.at, Hex(site.bytes));
    return image;
}

constexpr uint64_t kTickThunk = 0x7ff000;

bool Plan(const std::vector<uint8_t>& image, CfbPatchSet& set, unsigned groups = CFB_TIMING_DEFAULT,
          std::string* why = nullptr) {
    char error[256] = "";
    const int ok = cfb_timing_plan_with(image.data(), image.size(), cfb_timing_sites(kBuild), groups, kTickThunk, &set,
                                        error, sizeof(error));
    if (why) *why = error;
    return ok != 0;
}

bool Apply(std::vector<uint8_t>& image, const CfbPatchSet& set) {
    char error[256] = "";
    return cfb_patch_apply(image.data(), image.size(), &set, error, sizeof(error)) != 0;
}

bool Same(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, uint64_t from, uint64_t to) {
    return std::equal(a.begin() + std::ptrdiff_t(from), a.begin() + std::ptrdiff_t(to), b.begin() + std::ptrdiff_t(from));
}

float FloatAt(const std::vector<uint8_t>& image, uint64_t at) {
    float value = 0.0f;
    std::memcpy(&value, image.data() + at, 4);
    return value;
}

// SYNC's comparison, from its argument in eax and the frame count in ebx to the jump that returns eax; only the
// instructions the original and the corrected bytes use. -1 for anything else.
int64_t RunSyncCompare(const std::vector<uint8_t>& image, uint64_t at, uint32_t argument, uint32_t frames) {
    uint32_t eax = argument, ebx = frames, ecx = 0;
    bool cf = false, sf = false, of = false;
    auto compare = [&](uint32_t a, uint32_t b) {
        const uint32_t r = a - b;
        cf = a < b;
        sf = (r >> 31) != 0;
        of = (((a ^ b) & (a ^ r)) >> 31) != 0;
    };
    for (int steps = 0; steps < 16; ++steps) {
        const uint8_t* p = image.data() + at;
        if (p[0] == 0x89 && p[1] == 0xc1) {
            ecx = eax;
            at += 2;
        } else if (p[0] == 0x31 && p[1] == 0xc0) {
            eax = 0;
            cf = of = sf = false;
            at += 2;
        } else if (p[0] == 0x39 && p[1] == 0xcb) {
            compare(ebx, ecx);
            at += 2;
        } else if (p[0] == 0x39 && p[1] == 0xc3) {
            compare(ebx, eax);
            at += 2;
        } else if (p[0] == 0x0f && p[1] == 0x9d && p[2] == 0xc0) {
            eax = (eax & ~0xffu) | (sf == of ? 1u : 0u);
            at += 3;
        } else if (p[0] == 0x01 && p[1] == 0xc0) {
            eax += eax;
            at += 2;
        } else if (p[0] == 0x8d && p[1] == 0x04 && (p[2] == 0x40 || p[2] == 0x80)) {
            eax *= p[2] == 0x40 ? 3u : 5u;
            at += 3;
        } else if (p[0] == 0xc1 && p[1] == 0xe0 && (p[2] == 2 || p[2] == 3)) {
            eax <<= p[2];
            at += 3;
        } else if (p[0] == 0x19 && p[1] == 0xc0) {
            eax = cf ? 0xffffffffu : 0u;
            at += 2;
        } else if (p[0] == 0xff && p[1] == 0xc0) {
            eax += 1;
            at += 2;
        } else if (p[0] == 0x90) {
            at += 1;
        } else if (p[0] == 0xeb) {
            return eax;
        } else {
            return -1;
        }
    }
    return -1;
}

constexpr uint64_t kSyncCompare = 0x33496f;
const uint64_t kGains[] = {0x2044fc, 0x2cafe4, 0x2cb3d2, 0x2d9848, 0x2dfd32, 0x2fb29d};

// The action counter comparisons: site, cmp length, branch offset, threshold, jcc condition.
struct ActionCompare {
    uint64_t at;
    int length, branch_at, threshold, condition;
};
const ActionCompare kCompares[] = {
    {0x18ee6d, 7, 7, 2, 0xf}, {0x18eedd, 7, 7, 2, 0xf}, {0x18ef19, 7, 7, 4, 0xf}, {0x18efde, 7, 7, 6, 0xc},
    {0x18f0f3, 7, 7, 8, 0xc}, {0x18f173, 7, 7, 4, 0xc}, {0x18f22e, 7, 7, 8, 0xc}, {0x18f2c2, 7, 7, 5, 0xc},
    {0x194b1b, 7, 9, 3, 0xc}, {0x194b2b, 7, 9, 7, 0xc}, {0x194b3b, 7, 9, 7, 0xc}, {0x194b4b, 7, 9, 3, 0xc},
    {0x194b5b, 7, 9, 5, 0xc}, {0x194b9f, 7, 7, 2, 0xf}, {0x194bad, 7, 7, 6, 0xf}, {0x194bbb, 7, 7, 6, 0xf},
    {0x194bc9, 7, 7, 2, 0xf}, {0x194bd7, 7, 7, 5, 0xc}, {0x19f276, 8, 8, 8, 0xc}, {0x1a0b5d, 8, 8, 5, 0x5},
    {0x1a7308, 8, 8, 3, 0xf},
};

// The condition the image's own cmp and jcc bytes test for a counter value; -1 for bytes it does not know.
int Taken(const std::vector<uint8_t>& image, const ActionCompare& c, int32_t counter) {
    const uint8_t* p = image.data() + c.at;
    const int32_t threshold = int8_t(p[c.length - 1]);
    const uint8_t* b = p + c.branch_at;
    const int condition = b[0] == 0x0f ? b[1] - 0x80 : b[0] - 0x70;
    switch (condition) {
    case 0x4: return counter == threshold;
    case 0x5: return counter != threshold;
    case 0xc: return counter < threshold;
    case 0xd: return counter >= threshold;
    case 0xe: return counter <= threshold;
    case 0xf: return counter > threshold;
    default: return -1;
    }
}

// The rip-relative scale a completion routine multiplies the motion length by.
float ScaleAt(const std::vector<uint8_t>& image, uint64_t instruction) {
    return FloatAt(image, cfb_rel32_target(image.data(), image.size(), instruction, 8));
}

// What each group writes, and that a group left out keeps the original bytes.
void CheckGroupBytes(const std::vector<uint8_t>& image, const std::vector<uint8_t>& original, unsigned groups) {
    const bool step = groups & CFB_TIMING_STEP, easing = groups & CFB_TIMING_EASING;
    const bool counter = groups & CFB_TIMING_COUNTER, waits = groups & CFB_TIMING_SCRIPT_WAITS;
    const float base = step ? 1.0f / 60.0f : FloatAt(original, 0xddd34);
    CHECK(FloatAt(image, 0xddd34) == base && FloatAt(image, 0xddd38) == base && FloatAt(image, 0xddd42) == base &&
          FloatAt(image, 0xddd48) == base);
    const float gain = easing ? 1.0f - std::sqrt(0.9f) : 0.1f;
    CHECK(std::fabs(FloatAt(image, 0xddd4c) - gain) < 1e-6f);
    for (const uint64_t at : kGains) CHECK(FloatAt(image, at + 3) == FloatAt(image, 0xddd4c) && image[at] == 0xc7);
    CHECK(counter ? image[0xde6bd] == 0xb0 && image[0xde6be] == 0x01 : Same(image, original, 0xde6bd, 0xde6c2));
    CHECK(waits ? image[kSyncCompare] == 0x01 : Same(image, original, kSyncCompare, kSyncCompare + 9));
    // player-ticks: the action loop jumps to its thunk; nothing else of the character update changes.
    const bool ticks = groups & CFB_TIMING_PLAYER_TICKS;
    uint64_t thunk = 0;
    std::memcpy(&thunk, image.data() + 0x19e7f7 + 6, 8);
    CHECK(ticks ? image[0x19e7f7] == 0xff && image[0x19e7f8] == 0x25 && thunk == kTickThunk
                : Same(image, original, 0x19e7f7, 0x19e805));
    std::memcpy(&thunk, image.data() + 0x2bf88f, 8);
    CHECK(ticks ? image[0x2bf889] == 0xff && thunk == kTickThunk + CFB_TIMING_PBD_THUNK_OFFSET
                : Same(image, original, 0x2bf889, 0x2bf898));
    CHECK(Same(image, original, 0x19e7e3, 0x19e7f7) && Same(image, original, 0x19e805, 0x19e835));
    const bool actions = groups & CFB_TIMING_PLAYER_ACTIONS, timers = groups & CFB_TIMING_SCRIPT_TIMERS;
    CHECK(ScaleAt(image, 0x234f35) == (actions ? 60.0f : 30.0f) && ScaleAt(image, 0x235046) == (actions ? 60.0f : 30.0f));
    for (const ActionCompare& c : kCompares) {
        const uint8_t expected = uint8_t(actions ? (c.condition == 0xf ? 2 * c.threshold + 1 : 2 * c.threshold) : c.threshold);
        CHECK(image[c.at + c.length - 1] == expected && Same(image, original, c.at, c.at + c.length - 1) &&
              Same(image, original, c.at + c.length, c.at + c.branch_at + 2));
    }
    for (const uint64_t at : {uint64_t(0xab5bb), uint64_t(0xaba4b), uint64_t(0x129fde)})
        CHECK(image[at] == (timers ? 4 : 2));
    for (const uint64_t at : {uint64_t(0xab5d7), uint64_t(0xaba67), uint64_t(0x12a00b)})
        CHECK(image[at] == (timers ? 22 : 11));
    // The native-60 tables' own values: the fade divides by 40 on both paths, the spin steps a 60th of its speed.
    const bool native = groups & CFB_TIMING_NATIVE_60;
    CHECK(image[0x8061a] == (native ? 0x95 : 0x94) && image[0xd29bf] == (native ? 0x95 : 0x94));
    CHECK(FloatAt(image, cfb_rel32_target(image.data(), image.size(), 0x80623, 8)) == (native ? 40.0f : 20.0f));
    CHECK(Same(image, original, 0x805f0, 0x8061a) && Same(image, original, 0x8061b, 0x80627) &&
          Same(image, original, 0x8062b, 0x8063b) && Same(image, original, 0xd29a6, 0xd29bf) &&
          Same(image, original, 0xd29c0, 0xd29f0));
    // The event actor: its durations doubled after every write, its sway at the table's 0.45 a frame.
    const bool event = groups & CFB_TIMING_EVENT_FRAMES;
    for (const uint64_t at : {uint64_t(0xa1fe5), uint64_t(0xa22a9), uint64_t(0xa27d6)})
        CHECK(event ? image[at + 7] == 0x66 && image[at + 8] == 0x90 && image[at + 9] == 0x41
                    : Same(image, original, at, at + 14));
    CHECK(image[0xa2cf5] == (event ? 0x95 : 0x94) && Same(image, original, 0xa1a61, 0xa1aa3));
    CHECK(image[0x18ea18] == (groups & CFB_TIMING_INPUT_REPEAT ? 6 : 3) &&
          Same(image, original, 0x18ea03, 0x18ea18) && Same(image, original, 0x18ea19, 0x18ea27) && Same(image, original, 0x18ea36, 0x18ea52));
    std::memcpy(&thunk, image.data() + 0x18ea2d, 8);
    CHECK(ticks && (groups & CFB_TIMING_INPUT_REPEAT) ? thunk == kTickThunk + CFB_TIMING_RELEASE_THUNK_OFFSET
          : Same(image, original, 0x18ea27, 0x18ea36));
    // puzzle-frames: the move total and the stage timer jump to their thunks; the fall delays read 2N + 1.
    const bool puzzle = groups & CFB_TIMING_PUZZLE_FRAMES;
    std::memcpy(&thunk, image.data() + 0x1c1b16 + 6, 8);
    CHECK(puzzle ? image[0x1c1b16] == 0xff && image[0x1c1b17] == 0x25 && thunk == kTickThunk + CFB_TIMING_BLOCK_THUNK_OFFSET
                 : Same(image, original, 0x1c1b16, 0x1c1b24));
    std::memcpy(&thunk, image.data() + 0x22a11c + 6, 8);
    CHECK(puzzle ? image[0x22a11c] == 0xff && image[0x22a12a] == 0x90 && thunk == kTickThunk + CFB_TIMING_STAGE_THUNK_OFFSET
                 : Same(image, original, 0x22a11c, 0x22a12b));
    CHECK(Same(image, original, 0x1c1ae6, 0x1c1b16) && Same(image, original, 0x1c1b24, 0x1c1b30) &&
          Same(image, original, 0x1c1b67, 0x1c1b70) && Same(image, original, 0x22a0f6, 0x22a11c) &&
          Same(image, original, 0x22a12b, 0x22a12d) && Same(image, original, 0x22a194, 0x22a1a5) &&
          Same(image, original, 0x625960, 0x625968));
    for (const uint64_t at : kFallDelays)
        CHECK(image[at + 12] == (puzzle ? 2 * original[at + 12] + 1 : original[at + 12]) &&
              Same(image, original, at, at + 12) && Same(image, original, at + 13, at + 21));
}

// A code page standing in for the image when the thunks are built: it must reach every site the builder reads, the
// last being the title filter's delay.
constexpr size_t kImageStandIn = 0x3a0000;

uint8_t* AllocateCode(size_t size) {
#ifdef _WIN32
    return static_cast<uint8_t*>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
#else
    void* memory = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return memory == MAP_FAILED ? nullptr : static_cast<uint8_t*>(memory);
#endif
}

bool MakeExecutable(uint8_t* memory, size_t size) {
#ifdef _WIN32
    DWORD old;
    return VirtualProtect(memory, size, PAGE_EXECUTE_READ, &old) && FlushInstructionCache(GetCurrentProcess(), memory, size);
#else
    return mprotect(memory, size, PROT_READ | PROT_EXEC) == 0;
#endif
}

bool FreeCode(uint8_t* memory, size_t size) {
#ifdef _WIN32
    (void)size;
    return VirtualFree(memory, 0, MEM_RELEASE);
#else
    return munmap(memory, size) == 0;
#endif
}

void TestReleaseWindow(const std::vector<uint8_t>& image, unsigned rate, uint8_t* actor) {
    std::vector<uint8_t> code(image.begin() + 0x18df20, image.begin() + 0x18df34);
    const auto setup = Hex("48 89 cb 89 f9 41 89 f7 b8 07 00 00 00 48 89 95 58 ff ff ff c7 45 bc 00 00 00 00");
    code.insert(code.end(), setup.begin(), setup.end());
    const size_t start = 0x18ea27 - code.size();
    code.insert(code.end(), image.begin() + 0x18ea27, image.begin() + 0x18ea3d);
    const auto finish = Hex("48 3d 56 04 00 00 8b 45 bc b9 ff ff ff ff 0f 45 c1 48 81 c4 88 00 00 00 5b 41 5c 41 5d 41 5e 41 5f 5d c3");
    code.insert(code.end(), finish.begin(), finish.end());
    constexpr size_t span = kImageStandIn;
    auto* page = AllocateCode(span);
    CHECK(page);
    if (!page) return;
    std::memcpy(page + start, code.data(), code.size());
    if (image[0x18ea27] == 0xff) {
        CHECK(cfb_timing_build_tick_thunk(page, uintptr_t(page), page, cfb_timing_sites(kBuild), 0));
        const uintptr_t target = uintptr_t(page + CFB_TIMING_RELEASE_THUNK_OFFSET);
        std::memcpy(page + 0x18ea2d, &target, sizeof(target));
    }
    const bool ready = MakeExecutable(page, span);
    CHECK(ready);
    if (ready) {
        using Release = unsigned (CFB_GUEST_ABI *)(unsigned, unsigned, uintptr_t, uint8_t*);
        const auto release = reinterpret_cast<Release>(page + start);
        for (unsigned count : {0u,1u,2u,3u,4u,5u,6u,7u,0xffffffffu}) {
            unsigned logical = count / (rate / 30);
            CHECK(release(count, 0, 0x456, actor) == (logical == 1 || logical == 2 ? 7u : 0u));
            CHECK(release(count, 1, 0x456, actor) == 0);
        }
    }
    CHECK(FreeCode(page, span));
}

struct MoveOut {
    int32_t total, esi;
    uint8_t eased, pad[3];
    float counter;
};
using MoveFn = void(CFB_GUEST_ABI*)(MoveOut*, uint32_t counter, uint32_t flags, float frames);
using BoardFn = int(CFB_GUEST_ABI*)(uint8_t* board, int32_t threshold, uint32_t flags);
using FallFn = int(CFB_GUEST_ABI*)(uint8_t* board);

void PutCode(uint8_t* page, uint64_t at, const std::vector<uint8_t>& bytes) {
    std::memcpy(page + at, bytes.data(), bytes.size());
}

// The image's block move step, stage timer and fall delays between stand-in entries and exits, with the built thunks
// when the image jumps to them.
constexpr size_t kBoardSpan = kImageStandIn;
uint8_t* LoadBoardCode(const std::vector<uint8_t>& image) {
    uint8_t* page = AllocateCode(kBoardSpan);
    CHECK(page);
    if (!page) return nullptr;
    // move: push r14; mov eax, esi; test dl, 0x10 | 0x1c1b16.. | linear: mov cl, 0; jmp out | eased: mov cl, 1 | out:
    // the total, esi, branch and counter as converted; pop r14; ret
    PutCode(page, 0x1c1b0f, Hex("41 56 89 f0 f6 c2 10"));
    PutCode(page, 0x1c1b16, std::vector<uint8_t>(image.begin() + 0x1c1b16, image.begin() + 0x1c1b24));
    PutCode(page, 0x1c1b24, Hex("b1 00 eb 05"));
    PutCode(page, 0x1c1b2b, Hex("b1 01 44 89 37 89 77 04 88 4f 08 c5 fa 11 47 0c 41 5e c3"));
    // stage timer: push r14; mov r14, rdi; vcvtsi2ss xmm0, xmm0, esi; test dl, 4 | 0x22a11c..0x22a12d | 0 | reset path | 1
    PutCode(page, 0x22a110, Hex("41 56 49 89 fe c5 fa 2a c6 f6 c2 04"));
    PutCode(page, 0x22a11c, std::vector<uint8_t>(image.begin() + 0x22a11c, image.begin() + 0x22a12d));
    PutCode(page, 0x22a12d, Hex("31 c0 41 5e c3"));
    PutCode(page, 0x22a194, std::vector<uint8_t>(image.begin() + 0x22a194, image.begin() + 0x22a1a5));
    PutCode(page, 0x22a1a5, Hex("b8 01 00 00 00 41 5e c3"));
    // fall delays: push r14; mov r14, rdi | the counter update and compare | setge al; movzx eax, al; pop r14; ret
    for (const uint64_t at : kFallDelays) {
        PutCode(page, at - 5, Hex("41 56 49 89 fe"));
        PutCode(page, at, std::vector<uint8_t>(image.begin() + std::ptrdiff_t(at), image.begin() + std::ptrdiff_t(at + 20)));
        PutCode(page, at + 20, Hex("0f 9d c0 0f b6 c0 41 5e c3"));
    }
    if (image[0x1c1b16] == 0xff) {
        CHECK(cfb_timing_build_tick_thunk(page, uintptr_t(page), page, cfb_timing_sites(kBuild), 0));
        const uintptr_t block = uintptr_t(page + CFB_TIMING_BLOCK_THUNK_OFFSET);
        const uintptr_t stage = uintptr_t(page + CFB_TIMING_STAGE_THUNK_OFFSET);
        std::memcpy(page + 0x1c1b16 + 6, &block, 8);
        std::memcpy(page + 0x22a11c + 6, &stage, 8);
    }
    const bool ready = MakeExecutable(page, kBoardSpan);
    CHECK(ready);
    if (ready) return page;
    FreeCode(page, kBoardSpan);
    return nullptr;
}

// Original at 30 board updates a second, corrected at 60: a block move commits, and the stage timer and a fall delay
// fire, at the same elapsed time; at every shared instant the move's eased fraction is the same.
void TestPuzzleFrames() {
    const std::vector<uint8_t> original = SupportedImage();
    std::vector<uint8_t> corrected = original;
    CfbPatchSet set{};
    CHECK(Plan(corrected, set, CFB_TIMING_PUZZLE_FRAMES) && set.count == 7 && Apply(corrected, set));
    uint8_t* const before = LoadBoardCode(original);
    uint8_t* const after = LoadBoardCode(corrected);
    if (!before || !after) {
        if (before) FreeCode(before, kBoardSpan);
        if (after) FreeCode(after, kBoardSpan);
        return;
    }
    const auto move30 = reinterpret_cast<MoveFn>(before + 0x1c1b0f), move60 = reinterpret_cast<MoveFn>(after + 0x1c1b0f);
    int move_mismatches = 0;
    // Pull and push speeds around the fraction boundaries, the fall's 15.0 and the extremes of a frame count.
    for (const float speed : {150.0f / 14.25f, 150.0f / 14.75f, 150.0f / 14.5f, 15.0f, 10.0f, 7.5f, 30.0f, 150.0f, 1.0f}) {
        const float frames = 10.0f / speed * 15.0f;
        for (const uint32_t flags : {0u, 0x10u}) {
            int commit30 = 0, commit60 = 0, total30 = 0;
            for (uint32_t tick = 1; tick <= 4000 && !commit30; ++tick) {
                MoveOut a{};
                move30(&a, tick, flags, frames);
                total30 = a.total;
                move_mismatches += a.esi != a.total || a.counter != float(tick) || a.eased != (flags ? 1 : 0) ||
                                   a.total != int32_t(frames);
                for (uint32_t frame = 2 * tick - 1; frame <= 2 * tick; ++frame) {
                    MoveOut b{};
                    move60(&b, frame, flags, frames);
                    move_mismatches += b.esi != b.total || b.counter != float(frame) || b.eased != a.eased ||
                                       b.total != 2 * a.total;
                    if (frame == 2 * tick)
                        move_mismatches += b.counter / float(b.total) != a.counter / float(a.total);
                    if (!commit60 && frame >= uint32_t(b.total)) commit60 = int(frame);
                }
                if (tick >= uint32_t(a.total)) commit30 = int(tick);
            }
            move_mismatches += commit30 != total30 || commit60 != 2 * commit30;
        }
    }
    CHECK(move_mismatches == 0);

    const auto stage30 = reinterpret_cast<BoardFn>(before + 0x22a110), stage60 = reinterpret_cast<BoardFn>(after + 0x22a110);
    std::vector<uint8_t> board(0x78200, 0);
    int stage_mismatches = 0;
    for (const int32_t threshold : {0, 1, 2, 5, 90, 899, 2700}) {
        int fire30 = 0, fire60 = 0;
        for (int32_t tick = 1; tick <= 6000 && !fire30; ++tick) {
            std::memcpy(board.data() + 0x781d4, &tick, 4);
            if (stage30(board.data(), threshold, 0)) fire30 = tick;
        }
        for (int32_t frame = 1; frame <= 12000 && !fire60; ++frame) {
            std::memcpy(board.data() + 0x781d4, &frame, 4);
            if (stage60(board.data(), threshold, 0)) fire60 = frame;
        }
        stage_mismatches += fire30 != threshold + 1 || fire60 != 2 * fire30;
        // The timer held off (flag 4) restarts the count and fires only on a negative threshold, as before.
        for (const auto run : {stage30, stage60}) {
            int32_t count = 77;
            std::memcpy(board.data() + 0x781d4, &count, 4);
            stage_mismatches += run(board.data(), threshold, 4) != 0;
            std::memcpy(&count, board.data() + 0x781d4, 4);
            stage_mismatches += count != 0;
            stage_mismatches += run(board.data(), -1 - threshold, 4) != 1;
        }
    }
    CHECK(stage_mismatches == 0);

    int fall_mismatches = 0;
    for (size_t slot = 0; slot < 5; ++slot) {
        const auto fall30 = reinterpret_cast<FallFn>(before + kFallDelays[slot] - 5);
        const auto fall60 = reinterpret_cast<FallFn>(after + kFallDelays[slot] - 5);
        const uint64_t counter = 0x78068 + 4 * slot;
        int fire30 = 0, fire60 = 0;
        std::memset(board.data() + counter, 0, 4);
        for (int update = 1; update <= 200 && !fire30; ++update)
            if (fall30(board.data())) fire30 = update;
        std::memset(board.data() + counter, 0, 4);
        for (int update = 1; update <= 400 && !fire60; ++update)
            if (fall60(board.data())) fire60 = update;
        fall_mismatches += fire30 != (slot == 4 ? 61 : 25) || fire60 != 2 * fire30;
    }
    CHECK(fall_mismatches == 0);
    CHECK(FreeCode(before, kBoardSpan) && FreeCode(after, kBoardSpan));
}

void TestSitesAndPlan() {
    CHECK(uint64_t(cfb_timing_sites(kBuild)->script_sync) + 0x20 <= kImageStandIn);
    const CfbTimingSites* sites = cfb_timing_sites(kBuild);
    CHECK(sites && !cfb_timing_sites("CUSA14836-1.01") && !cfb_timing_sites(nullptr));
    CHECK(sites->framework == cfb_frame_timing_sites(kBuild)->framework);
    const std::vector<uint8_t> original = SupportedImage();
    size_t count = 0;
    const CfbLocator* locators = cfb_timing_locators(&count);
    CHECK(count == 18);
    for (size_t i = 0; i < count; ++i) {
        uint64_t first = 0;
        CHECK(cfb_pattern_count(original.data(), original.size(), locators[i].pattern, locators[i].count, 2, &first) == 1);
    }
    std::vector<uint8_t> image = original;
    CfbPatchSet set{};
    std::string why;
    CHECK(Plan(image, set, CFB_TIMING_DEFAULT, &why) && set.count == kDefaultPatches);
    if (!why.empty()) std::printf("  plan: %s\n", why.c_str());
    CHECK(Apply(image, set));
    CheckGroupBytes(image, original, CFB_TIMING_DEFAULT);
    for (unsigned frame60 = 0; frame60 < 120; ++frame60)
        CHECK((frame60 >= image[0x18ea18]) == (frame60 / 2 >= original[0x18ea18]));
    // The app clock keeps adding the step each frame; the native-60 getter itself is not written.
    CHECK(Same(image, original, 0xde9b3, 0xde9f1) && Same(image, original, 0x149540, 0x149547));
    // Original execution: the script process creation, its step, the VM's frame accounting, WaitFrame with its yield
    // and flag check, the flag itself and both padding runs keep the original bytes.
    CHECK(Same(image, original, 0x335b52, 0x335b75) && Same(image, original, 0x3371d0, 0x33721a) &&
          Same(image, original, 0x337331, 0x337361) && Same(image, original, 0xdebf0, 0xdec2f) &&
          Same(image, original, 0x431870, 0x43187f) && Same(image, original, 0x41842b, 0x418440) &&
          Same(image, original, 0x16b6b, 0x16b80));
    CHECK(image[0xdec00] == 0xe8 && cfb_rel32_target(image.data(), image.size(), 0xdec1e, 5) == 0x431870 &&
          cfb_rel32_target(image.data(), image.size(), 0x335b59, 7) == 0x3371d0);
    size_t changed = 0;
    for (uint64_t i = 0; i < kImageSize; ++i) changed += image[i] != original[i];
    CHECK(changed <= 8 + 4 + 4 + 7 * 4 + 5 + 9 + 2 * 4 + 21 + 6 + 2 + 4 + 3 * 2 + 2 + 14 + 5 + 15 + 4 * 14 + 14 + (CFB_TIMING_FRAME_GATES + 3) * 14 +
                     86 * 4 + (CFB_TIMING_STEP_WINDOWS + CFB_TIMING_COUNTER_TESTS + 4) * 14);
    CHECK(!Plan(image, set) && set.count == 0); // a patched image is not the verified one

    // SYNC: the original waits `argument` script frames, the corrected one twice as many, for every count it meets.
    int mismatches = 0;
    for (uint32_t argument = 1; argument <= 300; argument += 7)
        for (uint32_t frames = 0; frames <= 700; ++frames) {
            mismatches += RunSyncCompare(original, kSyncCompare, argument, frames) != (frames >= argument ? 1 : 0);
            mismatches += RunSyncCompare(image, kSyncCompare, argument, frames) != (frames >= 2 * argument ? 1 : 0);
        }
    CHECK(mismatches == 0);
    CHECK(RunSyncCompare(image, kSyncCompare, 0x3fffffff, 0x7ffffffd) == 0 &&
          RunSyncCompare(image, kSyncCompare, 0x3fffffff, 0x7ffffffe) == 1);

    // player-actions (not in the default; it excludes player-ticks): every action window, run from its own bytes, at 30
    // counts a second in the original and 60 corrected, agrees at every 60 Hz frame and an equality fires on one frame.
    std::vector<uint8_t> doubled = original;
    CfbPatchSet actions{};
    CHECK(Plan(doubled, actions, CFB_TIMING_PLAYER_ACTIONS) && actions.count == 23 && Apply(doubled, actions));
    int window_mismatches = 0, unknown = 0;
    for (const ActionCompare& c : kCompares) {
        int fired = 0;
        for (int32_t frame60 = 0; frame60 < 64; ++frame60) {
            const int before = Taken(original, c, frame60 / 2), after = Taken(doubled, c, frame60);
            unknown += before < 0 || after < 0;
            if (c.condition == 0x5) fired += !after;
            else window_mismatches += before != after;
        }
        if (c.condition == 0x5) window_mismatches += fired != 1 || Taken(doubled, c, 2 * c.threshold) != 0;
    }
    CHECK(window_mismatches == 0 && unknown == 0);
    // The completion threshold is the motion's length at 60 frames a second, and nothing else in the routines changed.
    CHECK(ScaleAt(original, 0x234f35) == 30.0f && ScaleAt(doubled, 0x234f35) == 60.0f &&
          ScaleAt(doubled, 0x235046) == 60.0f && Same(doubled, original, 0x234e70, 0x234f39) &&
          Same(doubled, original, 0x234f3d, 0x234f58) && Same(doubled, original, 0x234f80, 0x23504a) &&
          Same(doubled, original, 0x23504e, 0x235066));
    // The default keeps every action threshold and the 30.0 scale: its actions run on 30 Hz ticks instead.
    CHECK(ScaleAt(image, 0x234f35) == 30.0f && ScaleAt(image, 0x235046) == 30.0f);
    for (const ActionCompare& c : kCompares) CHECK(Same(image, original, c.at, c.at + c.length));
    // The counter itself still counts one an update and resets to 0.
    CHECK(Same(image, original, 0x195210, 0x195237));
    // A script command that acted at frame 2 acts at frame 4 and checks its fade from frame 22.
    CHECK(image[0xab5bb] == 4 && image[0xab5d7] == 22 && image[0xaba4b] == 4 && image[0xaba67] == 22 &&
          image[0x129fde] == 4 && image[0x12a00b] == 22);
}

void TestGroups() {
    const std::vector<uint8_t> original = SupportedImage();
    char error[160];
    size_t planned_sets = 0;
    CfbPatchSet flip{};
    CHECK(cfb_frame_timing_plan_every_vblank(original.data(), original.size(), cfb_frame_timing_sites(kBuild), &flip,
                                             error, sizeof(error)) &&
          flip.count == 1);
    // Every combination of the other groups once; puzzle-frames joins those with an odd count, so it meets each group
    // both on and off at the same cost.
    for (unsigned others = 0; others < CFB_TIMING_PUZZLE_FRAMES; ++others) {
        unsigned parity = 0;
        for (unsigned bits = others; bits; bits &= bits - 1) parity ^= 1;
        const unsigned groups = others | (parity ? unsigned(CFB_TIMING_PUZZLE_FRAMES) : 0u);
        std::vector<uint8_t> image = original;
        CfbPatchSet set{}, all{};
        std::string why;
        const bool both = (groups & CFB_TIMING_PLAYER_ACTIONS) && (groups & CFB_TIMING_PLAYER_TICKS);
        if (both) {
            // Doubled action thresholds with 30 Hz action steps would double the actions' length: refused.
            CHECK(!Plan(image, set, groups, &why) && set.count == 0 && Has(why, "both time the actions"));
            continue;
        }
        const bool planned = Plan(image, set, groups, &why);
        CHECK(planned);
        if (!planned) std::printf("  groups 0x%x: %s\n", groups, why.c_str());
        const size_t expected = (groups & CFB_TIMING_STEP ? 3 : 0) + (groups & CFB_TIMING_EASING ? 7 : 0) +
                                (groups & CFB_TIMING_COUNTER ? 1 : 0) + (groups & CFB_TIMING_SCRIPT_WAITS ? 1 : 0) +
                                (groups & CFB_TIMING_PLAYER_ACTIONS ? 23 : 0) +
                                (groups & CFB_TIMING_SCRIPT_TIMERS ? 6 : 0) + (groups & CFB_TIMING_NATIVE_60 ? 3 : 0) +
                                (groups & CFB_TIMING_EVENT_FRAMES ? 4 : 0) + (groups & CFB_TIMING_PLAYER_TICKS ? 2 : 0) +
                                (groups & CFB_TIMING_INPUT_REPEAT ? 1 + !!(groups & CFB_TIMING_PLAYER_TICKS) : 0) +
                                (groups & CFB_TIMING_PUZZLE_FRAMES ? 7 : 0);
        CHECK(set.count == expected);
        planned_sets++;
        // Every combination fits with the flip rate, which stays the one change the engine loop gets.
        CHECK(cfb_patch_merge(&all, &flip, error, sizeof(error)) && cfb_patch_merge(&all, &set, error, sizeof(error)) &&
              all.count == expected + 1);
        CHECK(Apply(image, all) && image[0x4157a7] == 0x1f);
        CheckGroupBytes(image, original, groups);
    }
    CHECK(planned_sets == 768);
    // player-ticks and puzzle-frames need their thunk.
    CfbPatchSet unthunked{};
    CHECK(!cfb_timing_plan(original.data(), original.size(), cfb_timing_sites(kBuild), CFB_TIMING_PLAYER_TICKS,
                           &unthunked, error, sizeof(error)) &&
          Has(error, "player-ticks has no thunk"));
    CHECK(!cfb_timing_plan(original.data(), original.size(), cfb_timing_sites(kBuild), CFB_TIMING_PUZZLE_FRAMES,
                           &unthunked, error, sizeof(error)) &&
          Has(error, "puzzle-frames has no thunk"));
    CfbPatchSet set{};
    CHECK(!Plan(original, set, CFB_TIMING_ALL + 1) && set.count == 0);
    char text[64];
    char wide[160];
    CHECK(std::string(cfb_timing_groups_text(CFB_TIMING_ALL, wide, sizeof(wide))) ==
          "step+easing+counter+script-waits+player-actions+script-timers+native-60+event-frames+player-ticks+input-repeat+"
          "puzzle-frames+menu-input+tweens+ui-frames");
    CHECK(std::string(cfb_timing_groups_text(0, text, sizeof(text))) == "none");
    CHECK(std::string(cfb_timing_groups_text(CFB_TIMING_COUNTER, text, sizeof(text))) == "counter");
    unsigned groups = 99;
    CHECK(cfb_timing_groups_parse("input-repeat", &groups) && groups == CFB_TIMING_INPUT_REPEAT);
    CHECK(cfb_timing_groups_parse("all", &groups) && groups == CFB_TIMING_DEFAULT);
    CHECK(cfb_timing_groups_parse("default", &groups) && groups == CFB_TIMING_DEFAULT &&
          !(groups & CFB_TIMING_PLAYER_ACTIONS) && (groups & CFB_TIMING_PLAYER_TICKS) &&
          (groups & CFB_TIMING_PUZZLE_FRAMES));
    CHECK(cfb_timing_groups_parse("puzzle-frames", &groups) && groups == CFB_TIMING_PUZZLE_FRAMES);
    CHECK(cfb_timing_groups_parse("none", &groups) && groups == 0);
    CHECK(cfb_timing_groups_parse("step+script-waits", &groups) &&
          groups == (CFB_TIMING_STEP | CFB_TIMING_SCRIPT_WAITS));
    CHECK(cfb_timing_groups_parse("counter,easing", &groups) && groups == (CFB_TIMING_COUNTER | CFB_TIMING_EASING));
    CHECK(cfb_timing_groups_parse("player-actions+script-timers", &groups) &&
          groups == (CFB_TIMING_PLAYER_ACTIONS | CFB_TIMING_SCRIPT_TIMERS));
    groups = 7;
    CHECK(!cfb_timing_groups_parse("step+fast", &groups) && !cfb_timing_groups_parse("", &groups) &&
          !cfb_timing_groups_parse("ste", &groups) && !cfb_timing_groups_parse(nullptr, &groups) && groups == 7);
}

void TestRefusals() {
    const std::vector<uint8_t> original = SupportedImage();
    CfbPatchSet set{};
    std::string why;
    // Every verified instruction refuses all of it, whichever groups are asked for.
    for (const uint64_t at : {uint64_t(0x4157a7), uint64_t(0xddd36), uint64_t(0xddd5b), uint64_t(0xde9e5),
                              uint64_t(0x2d984b), uint64_t(0xde6c6), uint64_t(0x149542), uint64_t(0xdde5a),
                              uint64_t(0x334955), uint64_t(0x33495f), uint64_t(0x334975), uint64_t(0x334980),
                              uint64_t(0x337538), uint64_t(0x234e75), uint64_t(0x234f4b), uint64_t(0x234f85),
                              uint64_t(0x195232), uint64_t(0x195219), uint64_t(0x194b24), uint64_t(0x194bde),
                              uint64_t(0x18ee73), uint64_t(0x18ee75), uint64_t(0x1a0b65), uint64_t(0x1a730f),
                              uint64_t(0x629096), uint64_t(0x6294ea), uint64_t(0x6294f2), uint64_t(0xab5bb),
                              uint64_t(0xaba67), uint64_t(0x12a00b), uint64_t(0x8061a), uint64_t(0x80626),
                              uint64_t(0x5966e4 + 2), uint64_t(0xd29bf), uint64_t(0x5ab302)}) {
        for (const unsigned groups : {unsigned(CFB_TIMING_DEFAULT), unsigned(CFB_TIMING_STEP), 0u}) {
            std::vector<uint8_t> bad = original;
            bad[at] ^= 0x01;
            const bool refused = !Plan(bad, set, groups, &why) && set.count == 0 && !why.empty();
            CHECK(refused);
            if (!refused) std::printf("  damage at 0x%llx accepted\n", (unsigned long long)at);
        }
    }
    // A SYNC that no longer reads the script frame count, or a reader of another script, is refused.
    std::vector<uint8_t> moved = original;
    moved[0x334962] ^= 0x10;
    CHECK(!Plan(moved, set, CFB_TIMING_DEFAULT, &why) && Has(why, "script SYNC"));
    moved = original;
    moved[0x337534] ^= 0x10;
    CHECK(!Plan(moved, set, CFB_TIMING_DEFAULT, &why) && Has(why, "script frame count"));
    // A seventh write of the 0.1 gain would keep a 30 Hz easing somewhere: refused.
    moved = original;
    Put(moved, 0x300000, Hex("c7 40 78 cd cc cc 3d"));
    CHECK(!Plan(moved, set, CFB_TIMING_DEFAULT, &why) && Has(why, "slow-motion gain"));
    moved = original;
    moved[0x19e7fa] ^= 0x01;
    CHECK(!Plan(moved, set, CFB_TIMING_DEFAULT, &why) && Has(why, "character action loop"));
    for (size_t at : {0x41482du, 0x414b72u, 0x414b76u, 0x414b78u, 0x414b85u}) {
        moved = original;
        moved[at] ^= 1;
        CHECK(!Plan(moved, set, CFB_TIMING_DEFAULT, &why) && set.count == 0 && Has(why, "counter or yield"));
        CHECK(Plan(moved, set, CFB_TIMING_STEP));
    }
    moved = original;
    moved[0x18ea1f] ^= 1;
    CHECK(!Plan(moved, set, CFB_TIMING_DEFAULT, &why) && set.count == 0 && Has(why, "puzzle input repeat"));
    CHECK(Plan(moved, set, CFB_TIMING_STEP));
    for (const uint64_t offset : {0x18ea2eu, 0x1993ceu, 0x19ea39u, 0x19e97eu, 0x2bf49fu, 0x2bf898u, 0x2bf4c2u}) {
        moved = original;
        moved[offset] ^= 1;
        CHECK(!Plan(moved, set, CFB_TIMING_DEFAULT, &why) && !set.count);
        CHECK(Plan(moved, set, CFB_TIMING_STEP));
    }
    // The block move step, its commit, constants and easing calls, the stage timer and each fall delay.
    for (const uint64_t offset : {0x1c1ae8u, 0x1c1afau, 0x1c1b0eu, 0x1c1b18u, 0x1c1b23u, 0x1c1b25u, 0x1c1b2cu,
                                  0x1c1b69u, 0x1c1b6eu, 0x625962u, 0x625966u, 0x22a0f9u, 0x22a101u, 0x22a11eu,
                                  0x22a121u, 0x22a12bu, 0x22a196u, 0x22a1a3u, 0x22a2edu, 0x22a2f6u, 0x22a353u,
                                  0x22a3b3u, 0x22a413u, 0x22a470u, 0x22a476u}) {
        moved = original;
        moved[offset] ^= 1;
        CHECK(!Plan(moved, set, CFB_TIMING_DEFAULT, &why) && !set.count && Has(why, "board frame counters"));
        CHECK(Plan(moved, set, CFB_TIMING_DEFAULT & ~CFB_TIMING_PUZZLE_FRAMES));
    }
    char error[128];
    CHECK(!cfb_timing_plan(original.data(), original.size(), nullptr, CFB_TIMING_STEP, &set, error, sizeof(error)));
    CHECK(!cfb_timing_plan(original.data(), 0x300000, cfb_timing_sites(kBuild), CFB_TIMING_STEP, &set, error,
                           sizeof(error)));

    // With the flip rate: one set, no overlap; a relocation over a changed byte refuses it.
    CfbPatchSet all{}, flip{};
    CHECK(cfb_frame_timing_plan_every_vblank(original.data(), original.size(), cfb_frame_timing_sites(kBuild), &flip,
                                             error, sizeof(error)) &&
          flip.count == 1);
    CHECK(cfb_patch_merge(&all, &flip, error, sizeof(error)));
    CHECK(Plan(original, set) && set.count == kDefaultPatches);
    CHECK(cfb_patch_merge(&all, &set, error, sizeof(error)));
    CHECK(all.count == kDefaultPatches + 1);
    for (const uint64_t over : {uint64_t(0xddd30), uint64_t(0xddd48), uint64_t(0x2cafe7), uint64_t(0xde6bb),
                                uint64_t(0x334970), uint64_t(0x19e7f8), uint64_t(0xa1fec), uint64_t(0xab5b8),
                                uint64_t(0x18ea18), uint64_t(0x18ea30), uint64_t(0x2bf895)}) {
        const uint64_t targets[] = {over};
        CHECK(!cfb_patch_check_relocations(&all, targets, 1, error, sizeof(error)));
    }
    const uint64_t clear[] = {0xddd60, 0x334950, 0xdec1b, 0x335b58};
    CHECK(cfb_patch_check_relocations(&all, clear, 4, error, sizeof(error)));
}

void TestRealImage() {
    const auto path = std::filesystem::path(CFB_SOURCE_DIR) / "build" / "image" / kBuild / "boot.bin";
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::printf("real image: not present, skipped\n");
        for (const int hz : kMatrixRates)
            std::printf("MATRIX %d patches SKIP native boot image of %s unavailable\n", hz, kBuild);
        return;
    }
    char magic[8];
    uint64_t size = 0;
    in.read(magic, 8);
    in.read(reinterpret_cast<char*>(&size), 8);
    in.seekg(0, std::ios::end);
    const auto total = uint64_t(in.tellg());
    std::vector<uint8_t> image(size);
    in.seekg(std::streamoff(total - size));
    in.read(reinterpret_cast<char*>(image.data()), std::streamsize(size));
    const std::vector<uint8_t> original = image;
    CfbPatchSet set{};
    std::string why;
    CHECK(Plan(image, set, CFB_TIMING_DEFAULT, &why) && set.count == kDefaultPatches);
    if (!why.empty()) std::printf("  real image: %s\n", why.c_str());
    CHECK(cfb_timing_online_state_rva(image.data(), image.size(), kBuild) == 0xb5d0e0);
    CHECK(cfb_timing_online_state_rva(image.data(), image.size(), "CUSA15036-1.00") == 0);
    for (size_t at : {0x22e463u, 0x22e679u, 0x22e6d6u, 0x22eaf6u, 0x22eb09u, 0x22fbe0u, 0x22fbfau}) {
        image[at] ^= 1;
        CHECK(cfb_timing_online_state_rva(image.data(), image.size(), kBuild) == 0);
        image[at] ^= 1;
    }
    CHECK(Apply(image, set));
    CheckGroupBytes(image, original, CFB_TIMING_DEFAULT);
    int mismatches = 0;
    for (uint32_t argument = 1; argument <= 120; ++argument)
        for (const uint32_t frames : {0u, argument - 1, argument, 2 * argument - 1, 2 * argument, 3 * argument})
            mismatches += RunSyncCompare(image, kSyncCompare, argument, frames) != (frames >= 2 * argument ? 1 : 0);
    CHECK(mismatches == 0);
    // WaitFrame and the script process keep the game's own code in the real executable too.
    CHECK(Same(image, original, 0xdebf0, 0xdec2f) && Same(image, original, 0x335b52, 0x335b75) &&
          Same(image, original, 0x3371d0, 0x33721a));
    for (const int hz : kMatrixRates) {
        const int before = g_failures;
        std::vector<uint8_t> rated = original, replay = original, thunk(CFB_TIMING_TICK_THUNK_BYTES);
        CfbPatchSet plan{}, again{};
        char error[256] = "";
        const uint64_t constants = rated.size() - CFB_TIMING_CONSTANT_BYTES;
        const CfbTimingTarget target{hz, kTickThunk, constants};
        CHECK(cfb_timing_build_thunks(thunk.data(), kTickThunk, rated.data(), cfb_timing_sites(kBuild), 0x1000, hz));
        CHECK(cfb_timing_plan_target(rated.data(), rated.size(), cfb_timing_sites(kBuild), CFB_TIMING_DEFAULT, &target,
                                     &plan, error, sizeof(error)) && Apply(rated, plan));
        CHECK(cfb_timing_plan_target(replay.data(), replay.size(), cfb_timing_sites(kBuild), CFB_TIMING_DEFAULT, &target,
                                     &again, error, sizeof(error)) && again.count == plan.count && Apply(replay, again) &&
              replay == rated);
        for (size_t k = 0; k < plan.count; ++k) {
            const CfbPatch& p = plan.items[k];
            CHECK(std::equal(p.original, p.original + p.length, original.begin() + std::ptrdiff_t(p.offset)));
            for (size_t j = k + 1; j < plan.count; ++j) {
                const CfbPatch& q = plan.items[j];
                CHECK(p.offset + p.length <= q.offset || q.offset + q.length <= p.offset);
            }
        }
        CHECK(FloatAt(rated, 0xddd34) == float(1.0 / hz));
        Cell(hz, "patches", "native", "planned, applied and replayed on the real boot image, no overlap", before);
    }
    std::printf("real image: timing sites verified\n");
}

// A model of the guest memory the telemetry reads: the engine's frame state, the app and the current script.
struct Guest {
    alignas(16) uint8_t framework[0x40]{};
    alignas(16) uint8_t app[0x100]{};
    alignas(16) uint8_t script[0x230]{};
    uint64_t app_pointer = 0, script_pointer = 0;
    bool unreadable = false;
    uint64_t switches = 0;
};
Guest g_guest;

int ReadModel(uint64_t address, void* out, size_t size, void*) {
    if (g_guest.unreadable || !address) return 0;
    std::memcpy(out, reinterpret_cast<const void*>(uintptr_t(address)), size);
    return 1;
}
uint64_t Switches() { return g_guest.switches; }

template <typename T> void Store(uint8_t* base, size_t at, T value) { std::memcpy(base + at, &value, sizeof(value)); }
template <typename T> T Load(const uint8_t* base, size_t at) {
    T value{};
    std::memcpy(&value, base + at, sizeof(value));
    return value;
}

void TestOnlineTimingSample() {
    uint8_t state[0x1130]{};
    uint64_t state_pointer = uint64_t(uintptr_t(state));
    const uint64_t state_slot = uint64_t(uintptr_t(&state_pointer));
    CfbOnlineTimingSample sample{};
    Store(state, 0x107d, uint8_t{1});
    Store(state, 0x1088, uint8_t{2});
    Store(state, 0x10c0, 1234u);
    Store(state, 0x1110, 5678u);
    Store(state, 0x1124, 66666u);
    Store(state, 0x112c, 2u);
    CHECK(cfb_timing_online_sample(state_slot, ReadModel, nullptr, &sample) &&
          sample.fault == 1 && sample.position_checks == 2 && sample.pad_stamp[0] == 1234 && sample.pad_stamp[1] == 5678 &&
          sample.delay_records == 2 && sample.delay_us == 66666);
    state_pointer = 0;
    CHECK(!cfb_timing_online_sample(state_slot, ReadModel, nullptr, &sample));
    state_pointer = UINT64_MAX;
    CHECK(!cfb_timing_online_sample(state_slot, ReadModel, nullptr, &sample));
    CHECK(!cfb_timing_online_sample(0, ReadModel, nullptr, &sample));
}

// One engine frame as the game runs it: frame time, total and count, the clock by the step, the play counter, the
// script's frames and the fibers' yields.
void GuestFrame(float dt, uint32_t counter_step = 1, uint32_t script_frames = 1, uint64_t switches = 3) {
    Store(g_guest.framework, 8, dt);
    Store(g_guest.framework, 4, Load<float>(g_guest.framework, 4) + dt);
    Store(g_guest.framework, 0xc, Load<uint32_t>(g_guest.framework, 0xc) + 1);
    const uint32_t flags = Load<uint32_t>(g_guest.app, 0x10);
    const float step = Load<float>(g_guest.app, (flags & 1) ? 0x70 : 0x68);
    Store(g_guest.app, 0x6c, Load<float>(g_guest.app, 0x6c) + step);
    Store(g_guest.app, 0x7c, Load<uint32_t>(g_guest.app, 0x7c) + counter_step);
    Store(g_guest.script, 0x210, Load<uint32_t>(g_guest.script, 0x210) + script_frames);
    g_guest.switches += switches;
}

void Frames(int count, uint32_t counter_step = 1, uint32_t script_frames = 1, uint64_t switches = 3) {
    for (int i = 0; i < count; ++i) GuestFrame(1.0f / 60.0f, counter_step, script_frames, switches);
}

void TestTelemetry() {
    g_guest = Guest{};
    g_guest.app_pointer = uint64_t(uintptr_t(g_guest.app));
    g_guest.script_pointer = uint64_t(uintptr_t(g_guest.script));
    const float sixtieth = 1.0f / 60.0f;
    for (const size_t at : {size_t(0x64), size_t(0x68), size_t(0x70), size_t(0x74)}) Store(g_guest.app, at, sixtieth);
    char line[1024];
    CHECK(!cfb_timing_report(10.0, line, sizeof(line))); // not started
    CfbTimingProbe probe{uint64_t(uintptr_t(g_guest.framework)), uint64_t(uintptr_t(&g_guest.app_pointer)),
                         uint64_t(uintptr_t(&g_guest.script_pointer)), CFB_TIMING_ALL, ReadModel, nullptr,
                         Switches};
    cfb_timing_start(&probe);
    CHECK(cfb_timing_active());
    CHECK(!cfb_timing_report(10.0, line, sizeof(line))); // the first call is the baseline
    // Ten seconds at 60 with every correction: the game clock follows engine time, the play counter steps once a frame.
    Frames(600);
    Store(g_guest.script, 0x214, 12u);
    Store(g_guest.script, 0x18, 0x31u);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)));
    const int reported = g_failures;
    CHECK(Has(line, "Timing (10.0 s): groups step+easing+counter+script-waits+player-actions+script-timers+"
                    "native-60+event-frames+player-ticks+input-repeat+puzzle-frames+menu-input+tweens+ui-frames; "
                    "engine 60.0 frames/s") &&
          Has(line, "game clock +10.00 s over 10.00 s of engine time (1.00x; 1.00x its 600 stepped frames), step 16.67 "
                    "ms (base 16.67 ms)") &&
          Has(line, "play counter 60.0/s (1.00 a frame, 1.00 expected)") && Has(line, "script frames 60.0/s (1.00 a frame)") &&
          Has(line, "current command at 0x31 has waited 12 VM steps") &&
          Has(line, "fiber switches 180.0/s (3.00 a frame)") && Has(line, "anomaly: none"));
    if (g_failures != reported) std::printf("  %s\n", line);
    // Session 016's hang: the fibers keep switching with no engine frame.
    g_guest.switches += 17558;
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "engine 0.0 frames/s") &&
          Has(line, "anomaly: fibers switch without engine frames (a fiber is spinning)"));
    CHECK(cfb_timing_report(1.0, line, sizeof(line)) && Has(line, "anomaly: no engine frame"));
    // The game clock at twice engine time: the 30 Hz step at 60 frames a second.
    Store(g_guest.app, 0x68, 1.0f / 30.0f);
    Frames(600);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "(2.00x; 2.00x its 600 stepped frames)") &&
          Has(line, "anomaly: the game clock runs ahead of its frames"));
    // Frames that took longer than a 60th (a hitch, a load) leave the fixed-step clock behind real time: no anomaly.
    Store(g_guest.app, 0x68, sixtieth);
    for (int i = 0; i < 500; ++i) GuestFrame(1.0f / 50.0f);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "(0.83x; 1.00x its 500 stepped frames)") &&
          Has(line, "anomaly: none"));
    Store(g_guest.app, 0x68, 1.0f / 30.0f);
    // A slow-motion effect eases the step on purpose: no clock anomaly while it lasts.
    Store(g_guest.app, 0x10, 1u);
    Store(g_guest.app, 0x70, sixtieth * 0.25f);
    Frames(600);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, ", slow motion; ") && Has(line, "step 4.17 ms") &&
          Has(line, "anomaly: none"));
    Store(g_guest.app, 0x10, 0u);
    Store(g_guest.app, 0x68, sixtieth);
    Frames(60);
    cfb_timing_report(1.0, line, sizeof(line));
    // The play counter at the 30 FPS increment while the counter correction is on.
    Frames(600, 2);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "play counter 120.0/s (2.00 a frame, 1.00 expected)") &&
          Has(line, "anomaly: the play counter steps differ from the expected"));
    // Session 017: a save sets the play counter outright, once; that window is named and the next one is normal.
    Store(g_guest.app, 0x7c, Load<uint32_t>(g_guest.app, 0x7c) - 7024080u);
    Frames(600);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "play counter set by the game (") &&
          !Has(line, "428794321") && Has(line, "anomaly: none"));
    Store(g_guest.app, 0x7c, Load<uint32_t>(g_guest.app, 0x7c) + 9000000u);
    Frames(600);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "play counter set by the game (") &&
          Has(line, "anomaly: none"));
    Frames(600);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "play counter 60.0/s (1.00 a frame, 1.00 expected)"));
    // A script stepped more than once per engine frame.
    Frames(600, 1, 2);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "anomaly: more script frames than engine frames"));
    // Session 029: leaving a stage restarts the script frame count and the game clock; no rate, no anomaly.
    cfb_timing_report(1.0, line, sizeof(line));
    Store(g_guest.script, 0x210, Load<uint32_t>(g_guest.script, 0x210) - 5000u);
    Store(g_guest.app, 0x6c, Load<float>(g_guest.app, 0x6c) - 140.0f);
    Frames(600);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "game clock +0.00 s") &&
          Has(line, "reset by the game; ") && Has(line, "script frames 0.0/s (0.00 a frame, reset by the game)") &&
          !Has(line, "-1") && Has(line, "anomaly: none"));
    Store(g_guest.script, 0x210, Load<uint32_t>(g_guest.script, 0x210) + 7146364u * 600u);
    Frames(600);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "(0.00 a frame, reset by the game)") &&
          Has(line, "anomaly: none"));
    Frames(600);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "script frames 60.0/s (1.00 a frame)"));
    // A new script is not compared with the previous one; fibers yielding many times a frame are named.
    g_guest.script_pointer += 0x10;
    Frames(600, 1, 1, 9);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) &&
          Has(line, "script frames 0.0/s (0.00 a frame, script changed or none)") &&
          Has(line, "anomaly: more than 6 fiber switches per engine frame"));
    g_guest.script_pointer -= 0x10;
    cfb_timing_report(1.0, line, sizeof(line));
    // Without the counter correction the 30 FPS increment of two is the expected one.
    probe.groups = CFB_TIMING_STEP;
    cfb_timing_start(&probe);
    cfb_timing_report(1.0, line, sizeof(line));
    Frames(600, 2);
    CHECK(cfb_timing_report(10.0, line, sizeof(line)) && Has(line, "groups step;") &&
          Has(line, "(2.00 a frame, 2.00 expected)") && Has(line, "anomaly: none"));
    // Unreadable memory reports nothing; a short buffer is truncated, never overrun.
    g_guest.unreadable = true;
    CHECK(!cfb_timing_report(10.0, line, sizeof(line)));
    g_guest.unreadable = false;
    cfb_timing_report(1.0, line, sizeof(line));
    char small[16];
    Frames(60, 2);
    CHECK(cfb_timing_report(1.0, small, sizeof(small)) && std::strlen(small) < sizeof(small));
}

// The shared 30 Hz tick and the hold decision, on a model of the engine's frame state.
void TestTicks() {
    CfbTimingClock clock{};
    int ticks = 0;
    for (int i = 0; i < 6000; ++i) ticks += cfb_timing_clock_tick(&clock, 1.0f / 60.0f);
    CHECK(std::abs(ticks - 3000) <= 1);
    clock = CfbTimingClock{};
    ticks = 0;
    for (int i = 0; i < 3000; ++i) ticks += cfb_timing_clock_tick(&clock, 1.0f / 30.0f);
    CHECK(ticks == 3000);
    clock = CfbTimingClock{};
    ticks = 0;
    for (int i = 0; i < 1440; ++i) ticks += cfb_timing_clock_tick(&clock, 1.0f / 144.0f);
    CHECK(std::abs(ticks - 300) <= 1);
    CHECK(cfb_timing_clock_tick(&clock, 2.0f) && cfb_timing_clock_tick(&clock, NAN)); // a stall is one tick

    alignas(16) uint8_t framework[0x20] = {};
    alignas(16) uint8_t vincent[0x300] = {}, sheep[0x300] = {};
    int32_t one = 1, two = 2;
    std::memcpy(vincent + 0x240, &one, 4);
    std::memcpy(sheep + 0x240, &one, 4);
    CHECK(cfb_timing_hold_action_step(vincent) == 0); // before the start the loop always runs
    cfb_timing_ticks_start(framework, nullptr);
    uint64_t run0, held0, other0;
    cfb_timing_ticks_counts(&run0, &held0, &other0);
    // 60 engine frames a second: every character runs its step on the same 30 of them, held on the others, and
    // asking twice in one engine frame gives the same answer.
    int ran = 0, disagreements = 0;
    auto frame_at = [&](float dt) {
        Store(framework, 4, Load<float>(framework, 4) + dt);
        Store(framework, 8, dt);
        Store(framework, 0xc, Load<uint32_t>(framework, 0xc) + 1);
    };
    for (int frame = 0; frame < 600; ++frame) {
        frame_at(1.0f / 60.0f);
        const int a = cfb_timing_hold_action_step(vincent), b = cfb_timing_hold_action_step(sheep),
                  c = cfb_timing_hold_action_step(vincent);
        disagreements += a != b || a != c;
        ran += !a;
    }
    CHECK(ran == 300 && disagreements == 0);
    // 30 frames a second on the 60 Hz engine, a host at half the rate: the clock runs every frame until the slowdown is
    // sustained, then the step follows the frames as the frame-counted board does, every other frame.
    int clock_holds = 0, locked_frames = 0, locked_runs = 0;
    for (int frame = 0; frame < 300; ++frame) {
        frame_at(1.0f / 30.0f);
        const bool held = cfb_timing_hold_action_step(vincent);
        if (cfb_timing_frame_locked()) {
            ++locked_frames;
            locked_runs += !held;
        } else {
            clock_holds += held;
        }
    }
    CHECK(clock_holds == 0 && locked_frames >= 280 && std::abs(2 * locked_runs - locked_frames) <= 1);
    // A character stepping more than once an update (+0x240 = 2) is never held.
    std::memcpy(sheep + 0x240, &two, 4);
    frame_at(1.0f / 60.0f);
    CHECK(!cfb_timing_hold_action_step(sheep));
    uint64_t run, held, other;
    cfb_timing_ticks_counts(&run, &held, &other);
    CHECK(run - run0 == uint64_t(900 + 300 - locked_frames + locked_runs) &&
          held - held0 == uint64_t(900 + locked_frames - locked_runs) && other - other0 == 1);
    std::memcpy(sheep + 0x240, &one, 4);

    // Online versus: two consoles step the same simulated frames with their own frame times and stalls. In lockstep the
    // holds follow each character's steps, so both consoles agree frame by frame; their clocks alone do not.
    auto peer = [&](float jitter, int stall_at, bool lockstep) {
        cfb_timing_set_lockstep(lockstep ? 1 : 0);
        cfb_timing_ticks_start(framework, nullptr);
        std::vector<int> holds;
        for (int frame = 0; frame < 240; ++frame) {
            const float dt = frame == stall_at ? 0.4f : (frame % 2 ? 1.0f / 60.0f + jitter : 1.0f / 60.0f - jitter);
            frame_at(dt);
            const int v = cfb_timing_hold_action_step(vincent), s = cfb_timing_hold_action_step(sheep);
            CHECK(v == cfb_timing_hold_action_step(vincent)); // once an engine frame
            holds.push_back(v * 2 + s);
        }
        return holds;
    };
    const std::vector<int> host = peer(0.0f, -1, true), client = peer(0.003f, 101, true);
    CHECK(host == client);
    CHECK(std::count(host.begin(), host.end(), 0) == 120 && std::count(host.begin(), host.end(), 3) == 120);
    CHECK(peer(0.0f, -1, false) != peer(0.003f, 101, false));
    // A pause or hitch on one console alone (Retry screens, a slow shader) keeps each character's phase; a new
    // character object starts from a run on both.
    cfb_timing_set_lockstep(1);
    cfb_timing_ticks_start(framework, nullptr);
    std::vector<int> steady, paused;
    for (int pass = 0; pass < 2; ++pass) {
        cfb_timing_set_lockstep(0);
        cfb_timing_set_lockstep(1);
        std::vector<int>& out = pass ? paused : steady;
        for (int frame = 0; frame < 9; ++frame) {
            frame_at(pass && frame == 4 ? 2.0f : 1.0f / 60.0f);
            out.push_back(cfb_timing_hold_action_step(vincent));
        }
    }
    CHECK(steady == paused && steady == std::vector<int>({0, 1, 0, 1, 0, 1, 0, 1, 0}));
    // One console stepped the character once more before play was in step (an intro, a reused object): both agree
    // from the first action the game starts, whose step is followed by a hold as at 30 FPS.
    auto from_action = [&](int early_steps) {
        cfb_timing_set_lockstep(0);
        cfb_timing_set_lockstep(1);
        uint32_t action = 0x2001, counter = 5;
        std::memcpy(vincent + 0x178, &action, 4);
        std::memcpy(vincent + 0x17c, &counter, 4);
        for (int i = 0; i < early_steps; ++i) {
            frame_at(1.0f / 60.0f);
            cfb_timing_hold_action_step(vincent);
        }
        action = 0xd;
        counter = 0;
        std::memcpy(vincent + 0x178, &action, 4);
        std::memcpy(vincent + 0x17c, &counter, 4);
        std::vector<int> after;
        for (int frame = 0; frame < 8; ++frame) {
            frame_at(1.0f / 60.0f);
            after.push_back(cfb_timing_hold_action_step(vincent));
        }
        return after;
    };
    const uint64_t realigned = cfb_timing_lockstep_realigned();
    CHECK(from_action(3) == from_action(4));
    CHECK(from_action(3) == std::vector<int>({1, 0, 1, 0, 1, 0, 1, 0}));
    CHECK(cfb_timing_lockstep_realigned() - realigned == 3);
    alignas(16) uint8_t catherine[0x300] = {};
    std::memcpy(catherine + 0x240, &one, 4);
    frame_at(1.0f / 60.0f);
    CHECK(cfb_timing_hold_action_step(catherine) == 0);
    cfb_timing_set_lockstep(0);
}

CFB_GUEST_ABI int MockPuzzleCommand(uintptr_t object, int command, uintptr_t data, int a, int b, uintptr_t tail) {
    return object == 123 && command == -3 && data == 0x456 && !a && !b && tail == 0x789 ? 7 : -1;
}

void TestPuzzleCommand(uint8_t* framework, uint8_t* stage, uint8_t* player, const CfbPuzzleTiming& puzzle) {
    constexpr size_t size = kImageStandIn;
    auto* code = AllocateCode(size);
    CHECK(code);
    if (!code) return;
    auto emit = [&](size_t offset, const char* hex) {
        const auto bytes = Hex(hex);
        std::memcpy(code + offset, bytes.data(), bytes.size());
        return offset + bytes.size();
    };
    auto jump = [&](size_t offset, uintptr_t target) {
        const auto slot = emit(offset,"ff 25 00 00 00 00");
        std::memcpy(code + slot, &target, sizeof(target));
    };
    const size_t entry = emit(0, "55 48 89 e5 41 57 48 81 ec 88 00 00 00 49 89 ff 66 c7 85 7c ff ff ff fd ff "
                                 "ba 56 04 00 00 41 b9 89 07 00 00");
    jump(entry, uintptr_t(code + 0x2bf889));
    emit(0x100, "48 81 c4 88 00 00 00 41 5f 5d c3");
    jump(0x2bf889, uintptr_t(code + 0x200 + CFB_TIMING_PBD_THUNK_OFFSET));
    emit(0x2bf898, "e8 53 03 00 00");
    jump(0x2bfbf0, uintptr_t(MockPuzzleCommand));
    jump(0x2bf89d, uintptr_t(code + 0x100));
    jump(emit(0x2bf4c1,"b8 09 00 00 00"), uintptr_t(code + 0x100));
    CHECK(cfb_timing_build_tick_thunk(code + 0x200, uintptr_t(code + 0x200), code, cfb_timing_sites(kBuild), 0));
    const bool ready = MakeExecutable(code, size);
    CHECK(ready);
    if (ready) {
        const auto command = reinterpret_cast<int(CFB_GUEST_ABI *)(uintptr_t)>(code);
        Store(framework, 8, 1.0f / 60);
        cfb_timing_ticks_start(framework, &puzzle);
        Store(framework, 0xc, 1u);
        CHECK(command(123) == 7);
        CHECK(!cfb_timing_hold_action_step(player));
        Store(framework, 0xc, 2u);
        CHECK(command(123) == 9 && command(123) == 9);
        Store(stage, 0x1c, 2u);
        CHECK(command(123) == 9);
        Store(stage, 0x18, 7u);
        CHECK(command(123) == 9);
        Store(stage, 0x18, 1u);
        Store(stage, 0x1c, 1u);
        uint64_t run, held, without_clock, run_after, held_after, without_after;
        cfb_timing_puzzle_commands(&run, &held, &without_clock);
        const CfbPuzzleTiming none{0, puzzle.player_vtable, puzzle.read, puzzle.context};
        cfb_timing_ticks_start(framework, &none);
        CHECK(command(123) == 7);
        cfb_timing_puzzle_commands(&run_after, &held_after, &without_after);
        CHECK(run_after == run && held_after == held && without_after == without_clock);
        cfb_timing_ticks_start(framework, &puzzle);
        CHECK(!cfb_timing_hold_action_step(player));
        Store(framework, 0xc, 4u);
        CHECK(command(123) == 9);
        cfb_timing_set_lockstep(1);
        CHECK(command(123) == 7);
        cfb_timing_set_lockstep(0);
        Store(framework, 0xc, 3u);
        CHECK(command(123) == 7);
    }
    CHECK(FreeCode(code, size));
}

void TestPuzzleStage() {
    uint8_t framework[0x20]{}, player[0x88e0]{}, queue[16]{}, manager[0x670]{}, stage[0x20]{};
    uint64_t manager_ptr = uintptr_t(manager);
    const CfbPuzzleTiming puzzle{uintptr_t(&manager_ptr), 123, ReadModel, nullptr};
    Store(manager, 0x668, uintptr_t(stage));
    Store(stage, 0x18, 1u);
    Store(stage, 0x1c, 1u);
    Store(player, 0, puzzle.player_vtable);
    Store(player, 0x88d8, uintptr_t(queue));
    Store(player, 0x240, 1);
    TestPuzzleCommand(framework, stage, player, puzzle);
    auto image = SupportedImage();
    CfbPatchSet set{};
    TestReleaseWindow(image, 30, player);
    CHECK(Plan(image, set) && Apply(image, set));
    TestReleaseWindow(image, 60, player);
    Store(stage, 0x1c, 2u);
    TestReleaseWindow(image, 60, player);
    Store(stage, 0x1c, 1u);
    manager_ptr = 0;
    TestReleaseWindow(image, 30, player);
    manager_ptr = uintptr_t(manager);
    Store(framework, 8, 1.0f / 60);
    auto intermediate = [&] {
        cfb_timing_ticks_start(framework, &puzzle);
        Store(framework, 0xc, 1u);
        CHECK(!cfb_timing_hold_action_step(player));
        Store(framework, 0xc, 2u);
        return cfb_timing_hold_action_step(player);
    };
    CHECK(intermediate());
    Store(player, 0x18c, 2u);
    CHECK(intermediate());
    Store(player, 0x178, 1u);
    CHECK(!intermediate());
    for (uint32_t state : {0x11u, 0x21u, 0x2001u, 0x801u, 0x8081u}) {
        Store(player, 0x18c, state);
        CHECK(intermediate());
    }
    Store(player, 0x18c, 2u);
    Store(player, 0x190, 0x40000000u);
    CHECK(intermediate());
    Store(player, 0x190, 0u);
    Store(queue, 8, uint64_t{1});
    CHECK(intermediate());
    Store(queue, 8, uint64_t{0});
    Store(player, 0xe0, 1u);
    CHECK(intermediate());
    Store(player, 0xe0, 0u);
    Store(stage, 0x1c, 2u);
    CHECK(!intermediate());
    Store(stage, 0x1c, 1u);
    manager_ptr = 0;
    CHECK(intermediate());
    cfb_timing_ticks_start(nullptr, nullptr);
}

void TestFrameKey() {
    uint8_t framework[0x20]{}, character[0x300]{};
    Store(character, 0x240, 1);
    Store(framework, 4, 1048576.0f);
    Store(framework, 8, 1.0f / 60.0f);
    Store(framework, 0xc, UINT32_MAX);
    cfb_timing_ticks_start(framework, nullptr);
    CHECK(!cfb_timing_hold_action_step(character));
    Store(framework, 0, 0x10u);
    Store(framework, 0xc, 0u);
    CHECK(!cfb_timing_hold_action_step(character));
    Store(framework, 0, 0u);
    CHECK(cfb_timing_hold_action_step(character));
    Store(framework, 0, 0x10u);
    Store(framework, 0xc, 1u);
    CHECK(cfb_timing_hold_action_step(character));
    Store(framework, 0, 0u);
    CHECK(!cfb_timing_hold_action_step(character));
    cfb_timing_ticks_start(nullptr, nullptr);
}

void TestClockCadence() {
    constexpr int seconds = 3600;
    for (int rate : {30, 48, 60, 90, 120, 144, 165, 240}) {
        CfbTimingClock clock{};
        int ticks = 0;
        for (int frame = 0; frame < rate * seconds; ++frame) ticks += cfb_timing_clock_tick(&clock, 1.0f / rate);
        CHECK(std::abs(ticks - CFB_TIMING_HZ * seconds) <= 1);
    }
    CfbTimingClock clock{};
    int ticks = 0;
    for (int frame = 0; frame < 90 * seconds; ++frame) {
        ticks += cfb_timing_clock_tick(&clock, 1.0f / 720.0f);
        ticks += cfb_timing_clock_tick(&clock, 1.0f / 240.0f);
        ticks += cfb_timing_clock_tick(&clock, 1.0f / 180.0f);
    }
    CHECK(std::abs(ticks - CFB_TIMING_HZ * seconds) <= 1);
}

// The engine frames of authored time at every supported rate: frames_ge(n) the fewest frames that last at least n 30 Hz
// ticks, frames_gt(n) the most that last less than n + 1; at a whole ratio R they are R n and R (n + 1) - 1.
void TestRateFormulas() {
    for (const int hz : {0, 30, 59, 241, -60})
        CHECK(!cfb_timing_rate_supported(hz) && cfb_timing_frames_ge(hz, 5) == 0 && cfb_timing_frames_gt(hz, 5) == 0);
    long long wrong = 0;
    for (int hz = CFB_TIMING_MIN_HZ; hz <= CFB_TIMING_MAX_HZ; ++hz) {
        wrong += !cfb_timing_rate_supported(hz);
        for (uint64_t n = 0; n <= 400; ++n) {
            const uint64_t ge = cfb_timing_frames_ge(hz, uint32_t(n)), gt = cfb_timing_frames_gt(hz, uint32_t(n));
            wrong += !(ge * 30 >= n * hz && (ge == 0 || (ge - 1) * 30 < n * hz));
            wrong += !(gt * 30 < (n + 1) * hz && (gt + 1) * 30 >= (n + 1) * hz);
            if (hz % 30 == 0) wrong += ge != n * (hz / 30) || gt != (hz / 30) * (n + 1) - 1;
        }
    }
    CHECK(wrong == 0);
    CHECK(cfb_timing_frames_ge(60, 7) == 14 && cfb_timing_frames_gt(60, 7) == 15);
    CHECK(cfb_timing_frames_ge(144, 1) == 5 && cfb_timing_frames_ge(144, 5) == 24 && cfb_timing_frames_ge(165, 2) == 11 &&
          cfb_timing_frames_gt(165, 24) == 137 && cfb_timing_frames_gt(240, 60) == 487);
}

// The per-frame factors the game's two-entry tables read above 60 Hz: the fade divisor 20 per 30 Hz frame, the spin step
// and the sway phase of one engine frame. Both entries are equal, so the game's own flag select reads the rate's value.
// The Autoplay slides read none: their thunks answer the offset (TestInterfaceNative).
void TestRateConstants() {
    for (const int hz : {60, 90, 120, 144, 165, 240}) {
        uint8_t bytes[CFB_TIMING_CONSTANT_BYTES];
        cfb_timing_build_constants(bytes, hz);
        float f[CFB_TIMING_CONSTANT_BYTES / 4];
        std::memcpy(f, bytes, sizeof(f));
        CHECK(f[0] == f[1] && f[0] == float(20.0 * hz / 30.0) && f[2] == f[3] && f[2] == float(1.0 / hz) &&
              f[4] == f[5] && f[4] == float(0.9 * 30.0 / hz) && f[6] == 0.0f && f[7] == 0.0f);
    }
    uint8_t none[CFB_TIMING_CONSTANT_BYTES];
    cfb_timing_build_constants(none, 30);
    CHECK(std::all_of(std::begin(none), std::end(none), [](uint8_t b) { return b == 0; }));
}

uint64_t JumpTarget(const std::vector<uint8_t>& image, uint64_t at) {
    uint64_t target = 0;
    if (image[at] != 0xff || image[at + 1] != 0x25 || image[at + 2] || image[at + 3] || image[at + 4] || image[at + 5])
        return 0;
    std::memcpy(&target, image.data() + at + 6, 8);
    return target;
}

uint32_t U32At(const uint8_t* p) {
    uint32_t value = 0;
    std::memcpy(&value, p, 4);
    return value;
}

// Every rate plans the same groups from the same verified image: 60 Hz through the general entry is byte for byte the
// approved plan; above it each correction is the rate's frames, in place when the original instruction holds them and
// through a thunk otherwise.
void TestEveryRatePlan() {
    const CfbTimingSites* sites = cfb_timing_sites(kBuild);
    const std::vector<uint8_t> original = SupportedImage();
    constexpr uint64_t kConstants = kImageSize - CFB_TIMING_CONSTANT_BYTES;
    char error[256] = "";
    {
        const int approved_start = g_failures;
        std::vector<uint8_t> approved = original, general = original;
        CfbPatchSet a{}, g{};
        const CfbTimingTarget target{60, kTickThunk, kConstants};
        CHECK(Plan(approved, a) && Apply(approved, a));
        CHECK(cfb_timing_plan_target(general.data(), general.size(), sites, CFB_TIMING_DEFAULT, &target, &g, error,
                                     sizeof(error)) && Apply(general, g));
        // Both jump to the same Autoplay slide thunks: the general entry is the approved plan byte for byte.
        CHECK(JumpTarget(general, 0x2f6e0d) == kTickThunk + CFB_TIMING_SLIDE_THUNK_OFFSET + CFB_TIMING_UI_CALL_BYTES &&
              JumpTarget(general, 0x2f70de) ==
                  kTickThunk + CFB_TIMING_SLIDE_THUNK_OFFSET + CFB_TIMING_UI_CALL_BYTES + CFB_TIMING_SLIDE_THUNK_BYTES);
        CHECK(a.count == g.count && approved == general);
        const CfbTimingTarget missing{120, 0, kConstants}, no_table{120, kTickThunk, 0}, slow{30, kTickThunk, kConstants};
        CHECK(!cfb_timing_plan_target(original.data(), original.size(), sites, CFB_TIMING_DEFAULT, &missing, &g, error,
                                      sizeof(error)) && g.count == 0);
        CHECK(!cfb_timing_plan_target(original.data(), original.size(), sites, CFB_TIMING_DEFAULT, &no_table, &g, error,
                                      sizeof(error)));
        CHECK(!cfb_timing_plan_target(original.data(), original.size(), sites, CFB_TIMING_DEFAULT, &slow, &g, error,
                                      sizeof(error)) && Has(error, "unsupported engine rate"));
        const CfbTimingTarget actions{120, kTickThunk, kConstants};
        CHECK(!cfb_timing_plan_target(original.data(), original.size(), sites, CFB_TIMING_PLAYER_ACTIONS, &actions, &g,
                                      error, sizeof(error)) && Has(error, "60 Hz only"));
        Cell(60, "patches", "synthetic", "the general entry is byte for byte the approved 60 FPS plan", approved_start);
    }
    for (const int hz : {61, 90, 120, 144, 150, 165, 240}) {
        int mark = g_failures;
        const int rate_start = mark;
        std::vector<uint8_t> image = original;
        std::vector<uint8_t> thunk(CFB_TIMING_TICK_THUNK_BYTES);
        CHECK(cfb_timing_build_thunks(thunk.data(), kTickThunk, image.data(), sites, 0x1000, hz));
        CfbPatchSet set{};
        const CfbTimingTarget target{hz, kTickThunk, kConstants};
        const bool planned = cfb_timing_plan_target(image.data(), image.size(), sites, CFB_TIMING_DEFAULT, &target, &set,
                                                    error, sizeof(error)) != 0;
        CHECK(planned && Apply(image, set));
        if (!planned) {
            std::printf("  %d Hz: %s\n", hz, error);
            Cell(hz, "patches", "synthetic", "every group planned and applied from the verified image", rate_start);
            continue;
        }
        const int ratio = hz % 30 ? 0 : hz / 30;
        // Step and easing: one engine frame of time, and the 30 Hz gain of 0.1 spread over the frames of a tick.
        const float step = float(1.0 / hz);
        CHECK(FloatAt(image, 0xddd34) == step && FloatAt(image, 0xddd38) == step && FloatAt(image, 0xddd42) == step &&
              FloatAt(image, 0xddd48) == step);
        CHECK(FloatAt(image, 0xddd4c) == float(1.0 - std::pow(0.9, 30.0 / hz)));
        for (const uint64_t at : kGains) CHECK(FloatAt(image, at + 3) == FloatAt(image, 0xddd4c));
        // Play counter: its thunk adds 60 to an accumulator each frame and counts once for every hz of it.
        const uint8_t* counter = thunk.data() + CFB_TIMING_COUNTER_THUNK_OFFSET;
        CHECK(JumpTarget(image, 0xde6bd) == kTickThunk + CFB_TIMING_COUNTER_THUNK_OFFSET && image[0xde6cb] == 0x66 &&
              image[0xde6cc] == 0x90);
        CHECK(counter[11] == 0x3c && U32At(counter + 14) == uint32_t(hz) && U32At(counter + 22) == uint32_t(hz) &&
              U32At(counter + 56) == 0);
        Cell(hz, "cadence", "synthetic", "step, easing and play-counter bytes and thunk", mark);
        mark = g_failures;
        // SYNC: in place for 2, 3, 4, 5 and 8 frames a tick, else the thunk computes frames_ge(argument).
        if (ratio == 3 || ratio == 4 || ratio == 5 || ratio == 8) {
            int mismatches = 0;
            for (uint32_t argument = 1; argument <= 300; argument += 7)
                for (uint32_t frames = 0; frames <= 8 * 300 + 10; frames += 3)
                    mismatches += RunSyncCompare(image, kSyncCompare, argument, frames) != (frames >= ratio * argument);
            CHECK(mismatches == 0);
        } else {
            const uint8_t* sync = thunk.data() + CFB_TIMING_SYNC_THUNK_OFFSET;
            CHECK(JumpTarget(image, sites->script_sync + 0x11) == kTickThunk + CFB_TIMING_SYNC_THUNK_OFFSET &&
                  Same(image, original, kSyncCompare, kSyncCompare + 9));
            CHECK(sync[28] == 0x69 && sync[29] == 0xc0 && U32At(sync + 30) == uint32_t(hz) && sync[34] == 0x83 &&
                  sync[36] == 0x1d && U32At(sync + 39) == 30 && sync[45] == 0x31 && sync[49] == 0x0f && sync[51] == 0xc1);
        }
        // Script frame checks and the puzzle input repeat: the engine frames of the same authored ticks.
        for (const uint64_t at : {0xab5bbull, 0xab5d7ull, 0xaba4bull, 0xaba67ull, 0x129fdeull, 0x12a00bull, 0x18ea18ull})
            CHECK(image[at] == cfb_timing_frames_ge(hz, original[at]));
        // Event durations: a shift for 4 and 8 frames a tick, else the thunk scales the duration it reads.
        for (size_t i = 0; i < 3; ++i) {
            const uint64_t site = sites->event_doublings[i];
            if (ratio == 4 || ratio == 8) {
                CHECK(image[site + 7] == 0x41 && image[site + 8] == 0xc1 && image[site + 12] == (ratio == 4 ? 2 : 3) &&
                      image[site + 13] == 0x90);
            } else {
                const uint8_t* event = thunk.data() + CFB_TIMING_EVENT_THUNK_OFFSET + i * CFB_TIMING_EVENT_THUNK_BYTES;
                CHECK(JumpTarget(image, site) == kTickThunk + CFB_TIMING_EVENT_THUNK_OFFSET + i * CFB_TIMING_EVENT_THUNK_BYTES);
                CHECK(event[7] == 0x7e && event[9] == 0x69 && U32At(event + 11) == uint32_t(hz));
            }
        }
        // The native-60 tables and the sway read the rate's constants; the game's own flag selects stay as they are.
        CHECK(cfb_rel32_target(image.data(), image.size(), sites->event_fade + 0x29 - 7, 7) == kConstants &&
              cfb_rel32_target(image.data(), image.size(), sites->frame_spin + 0x36, 7) == kConstants + 8 &&
              cfb_rel32_target(image.data(), image.size(), sites->event_sway + 0x1f, 7) == kConstants + 16);
        CHECK(Same(image, original, sites->event_fade + 0x29, sites->event_fade + 0x2c) &&
              Same(image, original, sites->frame_spin + 0x18, sites->frame_spin + 0x1b) &&
              Same(image, original, sites->event_sway + 0x26, sites->event_sway + 0x29));
        Cell(hz, "script", "synthetic", "SYNC, script frame checks, input repeat, event durations and constants", mark);
        mark = g_failures;
        // Block falls: frames_gt of each delay, in the compare's signed byte when it fits, else in its thunk.
        for (size_t k = 0; k < set.count; ++k) {
            const CfbPatch& p = set.items[k];
            if (std::string(p.what) != "timing: unsupported block fall delay") continue;
            if (p.length == 1) {
                CHECK(p.replacement[0] == cfb_timing_frames_gt(hz, p.original[0]) && p.replacement[0] <= 127);
            } else {
                const uint64_t i = (JumpTarget(image, p.offset) - kTickThunk - CFB_TIMING_FALL_THUNK_OFFSET) /
                                   CFB_TIMING_FALL_THUNK_BYTES;
                CHECK(p.length == 14 && i < 5);
                const uint8_t* fall = thunk.data() + CFB_TIMING_FALL_THUNK_OFFSET + i * CFB_TIMING_FALL_THUNK_BYTES;
                CHECK(fall[17] == 0x3d && U32At(fall + 18) == cfb_timing_frames_gt(hz, original[p.offset + 12]) &&
                      U32At(fall + 18) > 127);
            }
        }
        CHECK(JumpTarget(image, 0x1c1b16) == kTickThunk + CFB_TIMING_BLOCK_THUNK_OFFSET &&
              JumpTarget(image, 0x22a11c) == kTickThunk + CFB_TIMING_STAGE_THUNK_OFFSET);
        Cell(hz, "block", "synthetic", "block move, stage timer and unsupported-block fall delay patches", mark);
        Cell(hz, "patches", "synthetic", "every group planned and applied from the verified image", rate_start);
    }
}

// Online lockstep at any rate: a character's step runs on the engine frames that reach a new 30 Hz tick, 30 of every
// hz frames, spread so that no two run closer than the rate allows.
void TestLockstepAtEveryRate() {
    alignas(16) uint8_t framework[0x20] = {};
    alignas(16) uint8_t vincent[0x300] = {};
    int32_t one = 1;
    std::memcpy(vincent + 0x240, &one, 4);
    for (const int hz : {60, 90, 120, 144, 165, 240}) {
        cfb_timing_set_engine_hz(hz);
        cfb_timing_set_lockstep(0);
        cfb_timing_set_lockstep(1);
        cfb_timing_ticks_start(framework, nullptr);
        int ran = 0, last = -1, shortest = 1 << 30, longest = 0;
        for (int frame = 0; frame < hz * 4; ++frame) {
            Store(framework, 4, Load<float>(framework, 4) + 1.0f / hz);
            Store(framework, 8, 1.0f / hz);
            Store(framework, 0xc, Load<uint32_t>(framework, 0xc) + 1);
            if (!cfb_timing_hold_action_step(vincent)) {
                ++ran;
                if (last >= 0) {
                    shortest = std::min(shortest, frame - last);
                    longest = std::max(longest, frame - last);
                }
                last = frame;
            }
        }
        CHECK(ran == 120 && shortest == hz / 30 && longest == (hz + 29) / 30);
    }
    cfb_timing_set_lockstep(0);
    cfb_timing_set_engine_hz(60);
    cfb_timing_ticks_start(nullptr, nullptr);
}

// ---- Fractional cadence, thresholds, refusals and a host under the rate ----

constexpr double kTickPeriod = 1.0 / CFB_TIMING_HZ;

struct Ticks {
    std::vector<int> frames;
    long long count = 0;
};

Ticks RunClock(int hz, double seconds, double phase) {
    Ticks out;
    CfbTimingClock clock{phase, 1};
    const long long frames = std::llround(hz * seconds);
    for (long long frame = 0; frame < frames; ++frame) {
        if (cfb_timing_clock_tick(&clock, 1.0f / float(hz))) {
            ++out.count;
            if (out.frames.size() < 4096) out.frames.push_back(int(frame));
        }
    }
    return out;
}

// Whole windows of one second of frames starting at a tick hold exactly 30 ticks, and the gaps are the two the rate allows.
bool SteadyCadence(const std::vector<int>& frames, int hz, size_t first_gap, int total_frames) {
    const int low = hz / CFB_TIMING_HZ, high = (hz + CFB_TIMING_HZ - 1) / CFB_TIMING_HZ;
    for (size_t i = std::max<size_t>(first_gap, 1); i + 1 < frames.size(); ++i) {
        const int gap = frames[i + 1] - frames[i];
        if (gap != low && gap != high) return false;
    }
    for (size_t i = 1; i < frames.size() && i < 30; ++i) {
        if (frames[i] + hz > total_frames) break;
        long long in_window = 0;
        for (const int f : frames) in_window += f >= frames[i] && f < frames[i] + hz;
        if (in_window != CFB_TIMING_HZ) return false;
    }
    return true;
}

void TestFractionalCadence() {
    alignas(16) uint8_t framework[0x20] = {};
    alignas(16) uint8_t vincent[0x300] = {};
    int32_t one = 1;
    std::memcpy(vincent + 0x240, &one, 4);
    for (const int hz : kMatrixRates) {
        const int before = g_failures;
        cfb_timing_set_engine_hz(hz);
        // The clock path from every phase of the 30 Hz period: 300 or 301 ticks in 10 s (the first may come early),
        // then the steady cadence, and no drift over an hour.
        for (int p = 0; p < hz; ++p) {
            const Ticks t = RunClock(hz, 10.0, p * kTickPeriod / hz);
            CHECK(t.count == 300 || t.count == 301);
            CHECK(SteadyCadence(t.frames, hz, 1, hz * 10));
        }
        for (const int p : {0, 1, hz / 3, hz / 2, hz - 1}) {
            const Ticks t = RunClock(hz, 3600.0, p * kTickPeriod / hz);
            CHECK(std::llabs(t.count - 30 * 3600) <= 1);
        }
        // A stall, a pause and a bad delta each restart the clock with one tick and no catch-up: a pause of an hour
        // adds a single tick, then the cadence is the steady one.
        for (const float pause : {5.0f, 3600.0f, 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN()}) {
            CfbTimingClock clock{};
            std::vector<int> frames;
            for (int frame = 0; frame < hz * 3; ++frame) {
                const float dt = frame == hz / 2 ? pause : 1.0f / float(hz);
                if (cfb_timing_clock_tick(&clock, dt)) frames.push_back(frame);
            }
            CHECK(std::count(frames.begin(), frames.end(), hz / 2) == 1);
            const auto restart = std::find(frames.begin(), frames.end(), hz / 2);
            std::vector<int> after(restart, frames.end());
            CHECK(SteadyCadence(after, hz, 0, hz * 3));
            CHECK(std::llabs(std::ptrdiff_t(frames.size()) - 90) <= 3);
        }
        // The engine's own lockstep from every starting step: any hz consecutive frames hold exactly 30 ticks, so none
        // is skipped or doubled, whatever frame the character starts on.
        const int low = hz / CFB_TIMING_HZ, high = (hz + CFB_TIMING_HZ - 1) / CFB_TIMING_HZ;
        for (int start = 0; start < hz; ++start) {
            cfb_timing_set_lockstep(0);
            cfb_timing_set_lockstep(1);
            std::memset(framework, 0, sizeof(framework));
            cfb_timing_ticks_start(framework, nullptr);
            std::vector<uint8_t> ran;
            for (int frame = 0; frame < start + hz * 10; ++frame) {
                Store(framework, 4, Load<float>(framework, 4) + 1.0f / float(hz));
                Store(framework, 8, 1.0f / float(hz));
                Store(framework, 0xc, Load<uint32_t>(framework, 0xc) + 1);
                const bool run = !cfb_timing_hold_action_step(vincent);
                if (frame >= start) ran.push_back(run);
            }
            int window = 0, last = -1;
            bool gaps_ok = true;
            for (size_t f = 0; f < ran.size(); ++f) {
                window += ran[f];
                if (f >= size_t(hz)) window -= ran[f - size_t(hz)];
                if (f + 1 >= size_t(hz) && window != CFB_TIMING_HZ) gaps_ok = false;
                if (ran[f]) {
                    if (last >= 0 && (int(f) - last != low && int(f) - last != high)) gaps_ok = false;
                    last = int(f);
                }
            }
            CHECK(gaps_ok);
        }
        cfb_timing_set_lockstep(0);
        // The play counter's whole-second rate is the thunk's: 60 units of accumulator per frame against hz.
        long long units = 0, accumulator = 0;
        for (int frame = 0; frame < hz * 3600; ++frame) {
            accumulator += 60;
            if (accumulator >= hz) {
                accumulator -= hz;
                ++units;
            }
        }
        CHECK(units == 60LL * 3600 && accumulator == 0);
        Cell(hz, "cadence", "synthetic", "every start phase: 30 ticks a second, no drift over an hour, stall and reset", before);
    }
    cfb_timing_set_engine_hz(60);
    cfb_timing_ticks_start(nullptr, nullptr);
}

// The original semantics at every rate for every threshold the patches convert: a count above n ticks is a frame
// count that reaches (n + 1) ticks of time, and a count of at least n ticks the one that reaches n.
void TestStrictThresholds() {
    for (int hz = CFB_TIMING_MIN_HZ; hz <= CFB_TIMING_MAX_HZ; ++hz) {
        const int before = g_failures;
        long long wrong = 0;
        for (uint32_t n = 0; n < 128; ++n) {
            const uint32_t ge = cfb_timing_frames_ge(hz, n), gt = cfb_timing_frames_gt(hz, n);
            for (uint32_t frames = 0; frames <= uint32_t(hz) * 5; ++frames) {
                const bool reached = uint64_t(frames) * CFB_TIMING_HZ >= uint64_t(n) * hz;
                const bool above = uint64_t(frames) * CFB_TIMING_HZ >= uint64_t(n + 1) * hz;
                wrong += (frames >= ge) != reached;
                wrong += (frames > gt) != above;
            }
        }
        CHECK(wrong == 0);
        if (IsMatrixRate(hz))
            Cell(hz, "script", "synthetic", "frame thresholds equal the original ticks for every count to 127", before);
    }
}

// In the engine's lockstep the block's frame count and the player's tick count share one time base: the frame of the
// player's Nth tick is the first frame of the block's frames_ge(N), so a commit is never early.
void TestBlockCommitFollowsPlayer() {
    alignas(16) uint8_t framework[0x20] = {};
    alignas(16) uint8_t vincent[0x300] = {};
    int32_t one = 1;
    std::memcpy(vincent + 0x240, &one, 4);
    for (const int hz : kMatrixRates) {
        const int before = g_failures;
        cfb_timing_set_engine_hz(hz);
        cfb_timing_set_lockstep(0);
        cfb_timing_set_lockstep(1);
        cfb_timing_ticks_start(framework, nullptr);
        std::vector<int> ticks;
        for (int frame = 0; frame < hz * 12; ++frame) {
            Store(framework, 4, Load<float>(framework, 4) + 1.0f / float(hz));
            Store(framework, 8, 1.0f / float(hz));
            Store(framework, 0xc, Load<uint32_t>(framework, 0xc) + 1);
            if (!cfb_timing_hold_action_step(vincent)) ticks.push_back(frame);
        }
        for (uint32_t n = 1; n <= 300 && n < ticks.size(); ++n) {
            CHECK(uint32_t(ticks[n] - ticks[0]) == cfb_timing_frames_ge(hz, n));
            for (const uint32_t start : {7u, 31u, 101u})
                if (start + n < ticks.size()) {
                    const uint32_t d = uint32_t(ticks[start + n] - ticks[start]);
                    CHECK(d == n * hz / 30 || d == (n * hz + 29) / 30);
                    CHECK(cfb_timing_frames_ge(hz, n) >= d && cfb_timing_frames_ge(hz, n) - d <= 1);
                }
        }
        Cell(hz, "block", "synthetic", "the commit's frame count never precedes the player's Nth tick", before);
        cfb_timing_set_lockstep(0);
    }
    cfb_timing_set_engine_hz(60);
    cfb_timing_ticks_start(nullptr, nullptr);
}

// A host that cannot sustain the rate: the frame-counted timers slow with it, so the 30 Hz ticks follow the frames
// (the player and the block slow together, as the original under 30 FPS); on rate or just under it they follow the clock.
void TestHostBelowRate() {
    alignas(16) uint8_t framework[0x20] = {};
    alignas(16) uint8_t vincent[0x300] = {};
    int32_t one = 1;
    std::memcpy(vincent + 0x240, &one, 4);
    for (const int hz : kMatrixRates) {
        const int before = g_failures;
        cfb_timing_set_engine_hz(hz);
        cfb_timing_set_lockstep(0);
        const auto play = [&](double host_fraction, double seconds, std::vector<int>* ticks, int* total_frames) {
            const float dt = float(1.0 / (hz * host_fraction));
            for (int frame = 0, frames = int(seconds * hz * host_fraction); frame < frames; ++frame, ++*total_frames) {
                Store(framework, 4, Load<float>(framework, 4) + dt);
                Store(framework, 8, dt);
                Store(framework, 0xc, Load<uint32_t>(framework, 0xc) + 1);
                if (!cfb_timing_hold_action_step(vincent) && ticks) ticks->push_back(*total_frames);
            }
        };
        std::memset(framework, 0, sizeof(framework));
        cfb_timing_ticks_start(framework, nullptr);
        int frames = 0;
        std::vector<int> ticks;
        play(1.0, 4.0, &ticks, &frames);
        CHECK(!cfb_timing_frame_locked() && std::llabs(std::ptrdiff_t(ticks.size()) - 120) <= 2);
        ticks.clear();
        play(0.92, 4.0, &ticks, &frames);
        CHECK(!cfb_timing_frame_locked() && std::llabs(std::ptrdiff_t(ticks.size()) - 120) <= 2);
        ticks.clear();
        play(0.70, 2.0, nullptr, &frames);
        CHECK(cfb_timing_frame_locked());
        play(0.70, 4.0, &ticks, &frames);
        const double expected = 30.0 * 0.70 * 4.0;
        CHECK(cfb_timing_frame_locked() && std::abs(double(ticks.size()) - expected) <= 2.0);
        const int low = hz / CFB_TIMING_HZ, high = (hz + CFB_TIMING_HZ - 1) / CFB_TIMING_HZ;
        for (size_t i = 0; i + 1 < ticks.size(); ++i) CHECK(ticks[i + 1] - ticks[i] == low || ticks[i + 1] - ticks[i] == high);
        for (uint32_t n = 1; n <= 40 && n < ticks.size(); ++n) {
            const uint32_t d = uint32_t(ticks[n] - ticks[0]);
            CHECK(cfb_timing_frames_ge(hz, n) >= d && cfb_timing_frames_ge(hz, n) - d <= 1);
        }
        ticks.clear();
        play(1.0, 6.0, &ticks, &frames);
        CHECK(!cfb_timing_frame_locked());
        cfb_timing_ticks_start(nullptr, nullptr);
        std::printf("LIMIT %d FPS: under the rate the player follows the frame-counted board at reduced speed; synchronized %s\n",
                    hz, g_failures == before ? "yes" : "NO");
    }
    cfb_timing_set_engine_hz(60);
    cfb_timing_ticks_start(nullptr, nullptr);
}

// Every verified instruction refuses the whole plan at every rate, an executable of another build gets no plan, and a
// set that no longer finds its original bytes writes nothing.
void TestPatchSafetyEveryRate() {
    const CfbTimingSites* sites = cfb_timing_sites(kBuild);
    const std::vector<uint8_t> original = SupportedImage();
    constexpr uint64_t kConstants = kImageSize - CFB_TIMING_CONSTANT_BYTES;
    char error[256] = "";
    for (const int hz : kMatrixRates) {
        const int before = g_failures;
        const CfbTimingTarget target{hz, kTickThunk, kConstants};
        for (const uint64_t at : {uint64_t(0xddd36), uint64_t(0xde9e5), uint64_t(0xde6c6), uint64_t(0x334955),
                                  uint64_t(0x33495f), uint64_t(0x334975), uint64_t(0xab5bb), uint64_t(0x8061a),
                                  uint64_t(0xd29bf), uint64_t(0x19e7fa), uint64_t(0x18ea1f), uint64_t(0x1c1b18),
                                  uint64_t(0x22a11e), uint64_t(0x22a2ed), uint64_t(0x22a476)}) {
            std::vector<uint8_t> bad = original;
            bad[at] ^= 0x01;
            CfbPatchSet set{};
            CHECK(!cfb_timing_plan_target(bad.data(), bad.size(), sites, CFB_TIMING_DEFAULT, &target, &set, error,
                                          sizeof(error)) && set.count == 0);
        }
        CfbPatchSet none{};
        CHECK(!cfb_timing_plan_target(original.data(), original.size(), cfb_timing_sites("CUSA15036-1.00"),
                                      CFB_TIMING_DEFAULT, &target, &none, error, sizeof(error)) && none.count == 0);
        std::vector<uint8_t> image = original;
        CfbPatchSet plan{};
        CHECK(cfb_timing_plan_target(image.data(), image.size(), sites, CFB_TIMING_DEFAULT, &target, &plan, error,
                                     sizeof(error)) && plan.count > 1);
        std::vector<uint8_t> drifted = original;
        const CfbPatch& last = plan.items[plan.count - 1];
        drifted[last.offset] ^= 0x01;
        const std::vector<uint8_t> untouched = drifted;
        CHECK(!Apply(drifted, plan) && drifted == untouched);
        CHECK(Apply(image, plan));
        Cell(hz, "patches", "synthetic", "damaged site refused, another build refused, a drifted image left untouched",
             before);
    }
    for (const char* build : {"CUSA15036-1.00", "CUSA15036-1.01"}) {
        CfbPatchSet none{};
        const CfbTimingTarget target{120, kTickThunk, kConstants};
        const bool refused = !cfb_timing_sites(build) &&
                             !cfb_timing_plan_target(original.data(), original.size(), cfb_timing_sites(build),
                                                     CFB_TIMING_DEFAULT, &target, &none, error, sizeof(error)) &&
                             Has(error, "not a supported game build");
        CHECK(refused);
        std::printf("BUILD %s %s no timing sites: the frame rates above 30 FPS are refused and the game runs at 30 FPS\n",
                    build, refused ? "REFUSED" : "FAIL");
    }
    std::printf("BUILD %s SUPPORTED timing sites verified on the synthetic image%s\n", kBuild,
                std::filesystem::exists(std::filesystem::path(CFB_SOURCE_DIR) / "build" / "image" / kBuild / "boot.bin")
                    ? " and the real boot image"
                    : "; the real boot image is unavailable");
}

// 30 FPS is the original: no timing plan exists for it and every frame is an authored tick.
void TestOriginalRate() {
    const int before = g_failures;
    const std::vector<uint8_t> original = SupportedImage();
    CfbPatchSet set{};
    char error[256] = "";
    const CfbTimingTarget target{30, kTickThunk, kImageSize - CFB_TIMING_CONSTANT_BYTES};
    CHECK(!cfb_timing_plan_target(original.data(), original.size(), cfb_timing_sites(kBuild), CFB_TIMING_DEFAULT, &target,
                                  &set, error, sizeof(error)) && set.count == 0);
    CHECK(!cfb_timing_rate_supported(30) && cfb_timing_frames_ge(30, 14) == 0);
    long long ticks = 0;
    CfbTimingClock clock{};
    for (int frame = 0; frame < 30 * 3600; ++frame) ticks += cfb_timing_clock_tick(&clock, 1.0f / 30.0f);
    CHECK(ticks == 30 * 3600);
    Cell(30, "patches", "synthetic", "no timing or flip-rate plan exists at 30 FPS", before);
    Cell(30, "cadence", "synthetic", "every frame is one authored tick for an hour", before);
}

void TestWiring() {
    const std::string loader = ReadSource("src/loader.c");
    CHECK(InOrder(loader, {"} else if (requested!=30) {", "timing_groups=dev_timing_groups();",
                           "cfb_frame_timing_plan_every_vblank(image,size,cfb_frame_timing_sites(build),&set,",
                           "plan_timing((unsigned char *)image,size,build,requested,&timing,error,sizeof(error))",
                           "cfb_patch_merge(&set,&timing,", "cfb_patch_check_relocations(&set,targets,",
                           "cfb_patch_merge(patches,&set,", "the game runs at the original 30 FPS",
                           "*engine_hz=requested;", "timing corrections: %s"}));
    // The thunks and the rate's constants are built from the image as read, the constants in the last bytes of the
    // pool after it, which the native text pool leaves alone.
    CHECK(InOrder(loader, {"static int plan_timing(", "cfb_timing_build_thunks(page,(uint64_t)(uintptr_t)page,image,sites,",
                           "cfb_timing_build_constants(image+constants,engine_hz);",
                           "const CfbTimingTarget target={engine_hz,(uint64_t)(uintptr_t)page,constants};",
                           "cfb_timing_plan_target(image,size,sites,timing_groups,&target,timing,"}));
    // The slides read no constant: their thunks share the page with the interface clock and the probe's observers.
    CHECK(!Has(loader, "cfb_timing_ui_constants") && !Has(ReadSource("src/game_timing.h"), "cfb_timing_ui_constants"));
    CHECK(InOrder(loader, {"static void plan_interface_probe(", "cfb_timing_build_observers(page,image)",
                           "cfb_timing_plan_observers(image,size,(uint64_t)(uintptr_t)page,tween,gates,&set,",
                           "cfb_patch_check_relocations(&set,targets,", "cfb_patch_merge(patches,&set,",
                           "static void plan_gameplay_probe(", "plan_interface_probe(image,size,engine_hz,targets,nr,patches);",
                           "cfb_probe_start(&context);", "cfb_interface_probe_start(&ui);",
                           "cfb_timing_set_ui_observer(cfb_interface_observed);"}));
    // Screen tracking needs the menu hooks offline too; everything that acts online stays behind an active session.
    CHECK(InOrder(loader, {"if (runtime_online_active() || interface_planned) {", "online_menu(game_build.key);",
                           "if (runtime_online_active()) {"}));
    const std::string menu_hooks = ReadSource("src/runtime_online_menu.cpp");
    // Offline the hooks only identify screens: the title observer runs after the game's own selection, and the
    // invitation's join mode and the overlay answer only with Online play on.
    CHECK(Has(loader, "runtime_online_native_set_title_observer(cfb_interface_title_menu);"));
    CHECK(InOrder(menu_hooks, {"const int accepted = RunTitleSelect(", "if (g_title_observer)",
                               "g_title_observer(ActivityToken(activity)", "return accepted;"}));
    const std::string native_join = "runtime_online_native_join_mode()";
    CHECK(Has(menu_hooks, "int JoinMode() { return runtime_online_active() ? cfb::online::" + native_join + " : -1; }"));
    CHECK(menu_hooks.find(native_join) == menu_hooks.rfind(native_join));
    for (const char* kept :
         {"const int join_mode = JoinMode();", "JoinMode() == committed_mode", "if (JoinMode() >= 0) {",
          "runtime_online_native_join_begin(committed_mode)", "if (!runtime_online_active()) return buttons;",
          "if (!runtime_online_active()) return 0;", "if (!view || !runtime_online_active()) return 0;"})
        CHECK(Has(menu_hooks, kept));
    CHECK(Has(loader, "#define THUNK_PAGE_BYTES 32768") &&
          Has(loader, "at+=cfb_timing_ui_report(executable_thunks(),seconds,line+at,size-at);"));
    CHECK(Has(loader, "round_page((size_t)size)+CFB_NATIVE_TEXT_POOL-CFB_TIMING_CONSTANT_BYTES") &&
          Has(loader, "CFB_NATIVE_TEXT_POOL-CFB_TIMING_CONSTANT_BYTES,game_build.key,"));
    CHECK(InOrder(loader, {"if (cfb_patch_apply(image,size,&game_patches,error,sizeof(error))) {",
                           "cfb_timing_set_engine_hz(engine_hz);", "if (probe_planned || engine_hz!=30) {",
                           "engine_hz!=30 ? timing_groups : 0", "cfb_timing_start(&probe);",
                           "cfbgpu_set_timing_report(debug_report);", "if (engine_hz!=30) {",
                           "cfbgpu_set_engine_rate(engine_hz);", "timing corrections: %s", "} else {",
                           "Game patches: none applied"}));
    // The developer control is read once at start-up and offered nowhere in the launcher.
    CHECK(Has(loader, "getenv(\"CFB_DEV_TIMING_GROUPS\")"));
    for (const char* other : {"launcher/settings.cpp", "launcher/launcher_pages.cpp", "launcher/settings.h",
                              "src/cfb_frame_rate.h"})
        CHECK(!Has(ReadSource(other), "CFB_DEV_TIMING") && !Has(ReadSource(other), "timing_groups"));
    const std::string timing = ReadSource("src/game_timing.c") + ReadSource("src/game_timing.h");
    CHECK(Has(timing, "cfb_rel32_target(image, size, 0x414b77, 5) == 0x4315f0"));
    for (const char* gone : {"wait_frame", "script_step", "0xdec1e", "0x335b59", "0x418430", "0x16b70",
                             "0xdff50", "0x3a9ab0", "trampoline"}) {
        CHECK(!Has(timing, gone) && !Has(loader, std::string("cfb_timing_") + gone));
        if (Has(timing, gone)) std::printf("  src/game_timing still names %s\n", gone);
    }
    // The Timing line and the gameplay probe share the one report callback.
    CHECK(Has(loader, "static int debug_report(double seconds, char *line, size_t size) {") &&
          !Has(loader, "cfbgpu_set_timing_report(cfb_timing_report)"));
    CHECK(InOrder(ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp"),
                  {"timeline_.Report(now, seconds)", "Engine().timing_report.load(", "timing(seconds, line, sizeof(line))"}));
}

// The interface groups: the game pad's repeat counts, the shared tween, the frame gates and the banner fade's reader.
constexpr uint64_t kPadSites[4][2] = {{0x169ca8, 16}, {0x169cd9, 19}, {0x169d4c, 16}, {0x169d7f, 19}};
constexpr uint64_t kTweenUpdateAt = 0x80a40, kTweenInitAt = 0x809c0, kBannerFadeAt = 0xf123a;
// Each gate's window: its start and length; only its first 14 bytes change.
constexpr uint64_t kGateSites[CFB_TIMING_FRAME_GATES][2] = {
    {0xa3bd8, 20}, {0xa3f95, 19}, {0xa44b3, 23}, {0xa4445, 22}, {0x2f6dfa, 19}, {0x2f6e6b, 15}, {0x2f70c7, 23},
    {0x2f7126, 19}, {0x2f6a66, 14}, {0x46392, 18}, {0x463ea, 17}, {0x46fca, 18}, {0x47018, 17}, {0x45ed0, 14},
    {0x45ef4, 14}, {0x45f1b, 15}, {0xa4399, 14}, {0xa6583, 20}, {0x3d1d0, 16}, {0x14cc4c, 22}, {0x17a869, 14},
    {0x17a8c2, 14}, {0x2755ba, 23}, {0x2754bd, 17}, {0x276234, 16}, {0x27713a, 16}, {0x277c6f, 16}, {0x2f7cf9, 16},
    {0x2f8014, 17}, {0x334187, 15}, {0x40d5f, 15}, {0x40dbd, 21}, {0x40ddf, 16}, {0x40dfe, 18}, {0x40b85, 18},
    {0x40bbd, 19}, {0xf19b4, 15}, {0xf1a22, 15}, {0xf1a59, 17}, {0xea776, 17}, {0xeaa1d, 46}, {0xf107d, 18},
    {0xf10b4, 22}, {0xf117d, 25}, {0xf12ba, 33}, {0xf12fe, 33}, {0xf1387, 20}, {0xf13f7, 33}, {0xf149d, 33},
    {0xf1544, 20}, {0x285103, 16}, {0x284869, 14}, {0x2aa10, 34}, {0x2c2d9, 18},
    {0x17f1f, 14}, {0x25104, 18}, {0x12b0a5, 16}, {0x12b103, 21}, {0x138ca9, 14}, {0x27ce10, 16}, {0x389fa5, 19},
    {0x11da2, 18}, {0x791e1, 17}, {0x12b164, 42}, {0x12f474, 18}, {0x137421, 16}, {0x137456, 14}, {0x13b053, 14},
    {0x13b213, 15}, {0x13b421, 16}, {0x13b4f4, 14}, {0x13b537, 22}, {0x13b651, 17}, {0x13b6fc, 14}, {0x13b77b, 14},
    {0x13b806, 15}, {0x13ec53, 16}, {0x13ed0e, 17}, {0x13ed34, 14}, {0x13edba, 14}, {0x13ee97, 14}, {0x13f6b2, 15},
    {0x13f705, 18}, {0x13ff73, 17}, {0x1402a1, 16}, {0x140321, 16}, {0x14036c, 16}, {0x1403dd, 16}, {0x140426, 14},
    {0x140510, 14}, {0x140577, 14}, {0x1405b1, 14}, {0x140667, 14}, {0x140702, 14}, {0x140743, 14}, {0x140842, 15},
    {0x14093f, 26}, {0x141444, 15}, {0x30e719, 18}, {0x31380a, 19}, {0x313f28, 17}, {0x314224, 17}, {0x314604, 17},
    {0x3147d5, 21}, {0x31488d, 27}};
// The pad module's entry, the tween's update, the dialog and Autoplay panel windows where r15 holds the object, the
// fade's entry, the save list, then the gated counters' windows.
constexpr uint64_t kObservedSites[CFB_UI_OBSERVED][2] = {
    {0x169c20, 17}, {0x80a40, 17}, {0xa3ad5, 17}, {0x2f6cad, 14}, {0x45eb0, 23}, {0x33b470, 17}, {0x32e5a5, 16},
    {0x46392, 18},  {0x46fca, 18}, {0x17a869, 14}, {0x17a8c2, 14}, {0x14cc4c, 22}, {0xa6583, 20}, {0xf1a22, 15},
    {0x13b4f4, 14}};
// The Autoplay slides' windows (load and step, before the original's clamp) and their thunks.
constexpr uint64_t kSlideInAt = 0x2f6e0d, kSlideOutAt = 0x2f70de;
uint64_t SlideThunk(int out, uint64_t thunk = kTickThunk) {
    return thunk + CFB_TIMING_SLIDE_THUNK_OFFSET + CFB_TIMING_UI_CALL_BYTES + uint64_t(out) * CFB_TIMING_SLIDE_THUNK_BYTES;
}
constexpr unsigned kGatedObserved = CFB_UI_OBSERVED - CFB_UI_FIRST_GATED;

bool JumpsTo(const std::vector<uint8_t>& image, const std::vector<uint8_t>& original, uint64_t at, uint64_t length,
             uint64_t target) {
    return JumpTarget(image, at) == target && Same(image, original, at + 14, at + length);
}

void TestInterfaceGroups() {
    const std::vector<uint8_t> original = SupportedImage();
    const CfbTimingSites* sites = cfb_timing_sites(kBuild);
    constexpr uint64_t kConstants = kImageSize - CFB_TIMING_CONSTANT_BYTES;
    char error[256] = "";
    for (const int hz : kMatrixRates) {
        const int before = g_failures;
        const CfbTimingTarget target{hz, kTickThunk, kConstants};
        const unsigned groups[] = {CFB_TIMING_MENU_INPUT, CFB_TIMING_TWEENS, CFB_TIMING_UI_FRAMES};
        // The tween's jump, then the widget steps, windows, counter tests, base counters, widget tween and clock.
        const size_t counts[] = {4, 1 + kWidgetPatches, CFB_TIMING_FRAME_GATES + 3};
        for (size_t g = 0; g < 3; ++g) {
            std::vector<uint8_t> image = original;
            CfbPatchSet set{};
            CHECK(cfb_timing_plan_target(image.data(), image.size(), sites, groups[g], &target, &set, error,
                                         sizeof(error)) && set.count == counts[g] && Apply(image, set));
            size_t changed = 0;
            for (uint64_t i = 0; i < kImageSize; ++i) changed += image[i] != original[i];
            std::vector<std::pair<uint64_t, uint64_t>> allowed;
            if (groups[g] == CFB_TIMING_UI_FRAMES) {
                for (const auto& gate : kGateSites) allowed.push_back({gate[0], gate[0] + 14});
                // The banner fade's jump and the two slides' jumps.
                allowed.insert(allowed.end(), {{kBannerFadeAt, kBannerFadeAt + 14}, {kSlideInAt, kSlideInAt + 14},
                                               {kSlideOutAt, kSlideOutAt + 14}});
            }
            if (groups[g] == CFB_TIMING_MENU_INPUT) {
                for (size_t i = 0; i < 4; ++i)
                    CHECK(JumpsTo(image, original, kPadSites[i][0], kPadSites[i][1],
                                  kTickThunk + CFB_TIMING_PAD_THUNK_OFFSET + i * CFB_TIMING_PAD_THUNK_BYTES));
                // The delay and interval stay the game's 7 and 3 frames: the thunks scale what they read.
                CHECK(U32At(image.data() + 0x97014c) == 7 && U32At(image.data() + 0x970150) == 3 && changed <= 4 * 14);
            } else if (groups[g] == CFB_TIMING_TWEENS) {
                CHECK(JumpsTo(image, original, kTweenUpdateAt, 17, kTickThunk + CFB_TIMING_TWEEN_THUNK_OFFSET));
                CHECK(JumpsTo(image, original, 0x10300, 17, kTickThunk + CFB_TIMING_STEP_THUNK_OFFSET));
                CHECK(JumpsTo(image, original, 0x169c20, 17, kTickThunk + CFB_TIMING_STEP_THUNK_OFFSET + 128));
                CHECK(Same(image, original, kTweenInitAt, kTweenUpdateAt) && Same(image, original, 0x80a4e, 0x80bf0));
            } else {
                for (size_t i = 0; i < CFB_TIMING_FRAME_GATES; ++i)
                    CHECK(JumpsTo(image, original, kGateSites[i][0], kGateSites[i][1],
                                  kTickThunk + CFB_TIMING_GATE_THUNK_OFFSET + i * CFB_TIMING_GATE_THUNK_BYTES));
                CHECK(JumpsTo(image, original, kBannerFadeAt, 14, kTickThunk + CFB_TIMING_READER_THUNK_OFFSET));
                CHECK(JumpsTo(image, original, kSlideInAt, 14, SlideThunk(0)) &&
                      JumpsTo(image, original, kSlideOutAt, 14, SlideThunk(1)));
                size_t stray = 0;
                for (uint64_t i = 0; i < kImageSize; ++i)
                    stray += image[i] != original[i] && std::none_of(allowed.begin(), allowed.end(), [i](const auto& range) {
                        return i >= range.first && i < range.second;
                    });
                CHECK(stray == 0 && changed <= (CFB_TIMING_FRAME_GATES + 3) * 14);
            }
        }
        InterfaceCells(hz, "synthetic", "pad repeat, tweens, widget steps, 105 frame gates, banner fade and slide sites",
                       before);
    }
    // The approved 60 Hz plan, without constants, jumps to the same slide thunks; any other rate needs constants.
    CfbPatchSet set{};
    std::vector<uint8_t> sixty = original;
    CHECK(Plan(sixty, set, CFB_TIMING_UI_FRAMES) && Apply(sixty, set) &&
          JumpsTo(sixty, original, kSlideInAt, 14, SlideThunk(0)) &&
          JumpsTo(sixty, original, kSlideOutAt, 14, SlideThunk(1)));
    for (const unsigned groups : {unsigned(CFB_TIMING_MENU_INPUT), unsigned(CFB_TIMING_TWEENS), unsigned(CFB_TIMING_UI_FRAMES)})
        CHECK(!cfb_timing_plan(original.data(), original.size(), sites, groups, &set, error, sizeof(error)) &&
              set.count == 0 && Has(error, "menu-input, tweens and ui-frames have no thunk"));
    const CfbTimingTarget slow{120, kTickThunk, 0};
    CHECK(!cfb_timing_plan_target(original.data(), original.size(), sites, CFB_TIMING_UI_FRAMES, &slow, &set, error,
                                  sizeof(error)) && set.count == 0 && Has(error, "needs its thunks and constants"));
    // The builders run before verification: a window that differs keeps its slot unwritten, and nothing is written
    // past the thunk area.
    std::vector<uint8_t> blank(kImageSize, 0), branchless = original;
    branchless[0x45f24] = 0;
    const size_t options = size_t(std::find_if(std::begin(kGateSites), std::end(kGateSites),
                                               [](const auto& site) { return site[0] == 0x45f1b; }) - std::begin(kGateSites));
    for (const std::vector<uint8_t>* image : {&blank, &branchless}) {
        std::vector<uint8_t> area(CFB_TIMING_TICK_THUNK_BYTES + 4096, 0x5a);
        auto untouched = [&area](size_t from, size_t to, uint8_t fill) {
            return std::all_of(area.begin() + std::ptrdiff_t(from), area.begin() + std::ptrdiff_t(to),
                               [fill](uint8_t byte) { return byte == fill; });
        };
        CHECK(cfb_timing_build_thunks(area.data(), kTickThunk, image->data(), sites, 0x1000, 120));
        const size_t slot = CFB_TIMING_GATE_THUNK_OFFSET + options * CFB_TIMING_GATE_THUNK_BYTES;
        CHECK(untouched(slot, slot + CFB_TIMING_GATE_THUNK_BYTES, 0xcc));
        CHECK(untouched(CFB_TIMING_TICK_THUNK_BYTES, area.size(), 0x5a));
        CHECK(cfb_timing_build_observers(area.data(), image->data()));
        CHECK(untouched(CFB_TIMING_TICK_THUNK_BYTES, area.size(), 0x5a));
    }
    const CfbTimingTarget rated{120, kTickThunk, kConstants};
    CHECK(!cfb_timing_plan_target(branchless.data(), branchless.size(), sites, CFB_TIMING_UI_FRAMES, &rated, &set,
                                  error, sizeof(error)) && set.count == 0);
    // A changed byte at any verified site refuses its group, and only the group that reads it.
    struct Damage {
        uint64_t at;
        unsigned group;
        const char* why;
    };
    const Damage damages[] = {
        {0x169c3d, CFB_TIMING_MENU_INPUT, "game pad"}, {0x169cb0, CFB_TIMING_MENU_INPUT, "game pad"},
        {0x169cdc, CFB_TIMING_MENU_INPUT, "game pad"}, {0x169d58, CFB_TIMING_MENU_INPUT, "game pad"},
        {0x169d0d, CFB_TIMING_MENU_INPUT, "game pad"}, {0x169da2, CFB_TIMING_MENU_INPUT, "game pad"},
        {0x97014c, CFB_TIMING_MENU_INPUT, "game pad"}, {0x970150, CFB_TIMING_MENU_INPUT, "game pad"},
        {0x80a42, CFB_TIMING_TWEENS, "shared tween"}, {0x80a49, CFB_TIMING_TWEENS, "shared tween"},
        {0x80bd8, CFB_TIMING_TWEENS, "shared tween"}, {0x7ac2a, CFB_TIMING_TWEENS, "shared tween"},
        {0x38f6b4, CFB_TIMING_TWEENS, "shared tween"}, {0x5968ee, CFB_TIMING_TWEENS, "shared tween"},
        {0xa6580, CFB_TIMING_UI_FRAMES, "frame counters"}, {0x64b14e, CFB_TIMING_UI_FRAMES, "frame counters"},
        {0x45eb8, CFB_TIMING_UI_FRAMES, "frame counters"}, {0x45f72, CFB_TIMING_UI_FRAMES, "frame counters"},
        {0x2f6b39, CFB_TIMING_UI_FRAMES, "frame counters"}, {0x2f6d09, CFB_TIMING_UI_FRAMES, "frame counters"},
        {0xa44ae, CFB_TIMING_UI_FRAMES, "frame counters"}, {0x64b1b0, CFB_TIMING_UI_FRAMES, "frame counters"},
        {0x2f6e10, CFB_TIMING_UI_FRAMES, "frame counters"}, {0x2f70e2, CFB_TIMING_UI_FRAMES, "frame counters"},
        {0x2f6e1d, CFB_TIMING_UI_FRAMES, "frame counters"}, {0x2f70f2, CFB_TIMING_UI_FRAMES, "frame counters"},
        {0x64b152, CFB_TIMING_UI_FRAMES, "frame counters"}, {0xf1259, CFB_TIMING_UI_FRAMES, "frame counters"},
        {0xf123d, CFB_TIMING_UI_FRAMES, "frame counters"},
        {0x10306, CFB_TIMING_TWEENS, "widget animation"}, {0xd22e, CFB_TIMING_TWEENS, "widget animation"},
        {0x60e0, CFB_TIMING_TWEENS, "widget animation"}, {0x30fe5, CFB_TIMING_TWEENS, "widget animation"},
        {0xf7, CFB_TIMING_TWEENS, "widget animation"}, {0x14c, CFB_TIMING_TWEENS, "widget animation"}};
    std::vector<Damage> all(std::begin(damages), std::end(damages));
    // One byte inside every gate's window, after its first: the window copy would run something else.
    for (const auto& gate : kGateSites) all.push_back({gate[0] + gate[1] - 1, CFB_TIMING_UI_FRAMES, "frame counters"});
    const CfbTimingTarget target{120, kTickThunk, kConstants};
    for (const Damage& d : all) {
        std::vector<uint8_t> bad = original;
        bad[d.at] ^= 0x01;
        std::string why;
        const bool refused = !Plan(bad, set, d.group, &why) && set.count == 0 && Has(why, d.why) &&
                             !cfb_timing_plan_target(bad.data(), bad.size(), sites, CFB_TIMING_DEFAULT, &target, &set,
                                                     error, sizeof(error)) && set.count == 0;
        CHECK(refused);
        if (!refused) std::printf("  interface damage at 0x%llx accepted\n", (unsigned long long)d.at);
        const unsigned others = (CFB_TIMING_MENU_INPUT | CFB_TIMING_TWEENS | CFB_TIMING_UI_FRAMES) & ~d.group;
        CHECK(Plan(bad, set, others) && Plan(bad, set, CFB_TIMING_STEP));
    }
    // A twelfth caller of the update would advance a tween the gate does not see: refused.
    std::vector<uint8_t> extra = original;
    Put(extra, 0x300000, Hex("e8 3b 0a d8 ff"));
    CHECK(cfb_rel32_target(extra.data(), extra.size(), 0x300000, 5) == kTweenUpdateAt);
    CHECK(!Plan(extra, set, CFB_TIMING_TWEENS) && set.count == 0);
    // The probe's observers: one jump at each site, the tween's only when the tweens group is off and the gated
    // counters' only when the ui-frames gates (which observe them) are off; with every correction they share no
    // byte, and a changed site refuses them all.
    CfbPatchSet observers{}, timing{}, merged{};
    uint32_t site_at = 0, site_length = 0;
    for (uint32_t kind = 0; kind < CFB_UI_OBSERVED; ++kind)
        CHECK(cfb_timing_observer_site(kind, &site_at, &site_length) && site_at == kObservedSites[kind][0] &&
              site_length == kObservedSites[kind][1]);
    CHECK(!cfb_timing_observer_site(CFB_UI_OBSERVED, &site_at, &site_length));
    CHECK(cfb_timing_plan_observers(original.data(), original.size(), kTickThunk, 1, 0, &observers, error,
                                    sizeof(error)) &&
          observers.count == CFB_UI_OBSERVED);
    std::vector<uint8_t> observed = original;
    CHECK(Apply(observed, observers));
    for (uint32_t kind = 0; kind < CFB_UI_OBSERVED; ++kind)
        CHECK(JumpsTo(observed, original, kObservedSites[kind][0], kObservedSites[kind][1],
                      kTickThunk + CFB_TIMING_OBSERVER_OFFSET + CFB_TIMING_UI_CALL_BYTES + kind * CFB_TIMING_OBSERVER_BYTES));
    CHECK(cfb_timing_plan_target(original.data(), original.size(), sites, CFB_TIMING_DEFAULT, &target, &timing, error,
                                 sizeof(error)));
    CHECK(cfb_timing_plan_observers(original.data(), original.size(), kTickThunk, 0, 1, &observers, error,
                                    sizeof(error)) &&
          observers.count == CFB_UI_OBSERVED - 2 - kGatedObserved &&
          cfb_patch_merge(&merged, &timing, error, sizeof(error)) &&
          cfb_patch_merge(&merged, &observers, error, sizeof(error)));
    for (const auto& [with_tween_flag, gates_flag] : {std::pair{1, 1}, std::pair{0, 0}}) {
        CfbPatchSet extra_observers{}, clash{};
        CHECK(cfb_timing_plan_observers(original.data(), original.size(), kTickThunk, with_tween_flag, gates_flag,
                                        &extra_observers, error, sizeof(error)) &&
              cfb_patch_merge(&clash, &timing, error, sizeof(error)) &&
              !cfb_patch_merge(&clash, &extra_observers, error, sizeof(error)));
    }
    for (const auto& site : kObservedSites) {
        std::vector<uint8_t> bad = original;
        bad[site[0] + site[1] - 1] ^= 0x01;
        CHECK(!cfb_timing_plan_observers(bad.data(), bad.size(), kTickThunk, 1, 0, &observers, error, sizeof(error)) &&
              Has(error, "interface site"));
    }
    // The observer thunks keep the window's own bytes after the call and return behind it.
    std::vector<uint8_t> page(16384, 0);
    CHECK(cfb_timing_build_observers(page.data(), original.data()));
    for (uint32_t kind = 0; kind < CFB_UI_OBSERVED; ++kind) {
        const uint8_t* slot = page.data() + CFB_TIMING_OBSERVER_OFFSET + CFB_TIMING_UI_CALL_BYTES +
                              kind * CFB_TIMING_OBSERVER_BYTES;
        CHECK(slot[0] == 0x48 && slot[1] == 0x8d && slot[2] == 0x64 && slot[3] == 0x24 && slot[4] == 0x80);
    }
}

// The interface clock alone: the frame times it is given, the ticks and fractions it answers.
struct ClockRun {
    std::vector<int> firsts, lasts;
    std::vector<double> times;   // each frame's time since the start
    std::vector<float> alphas;
    std::vector<int32_t> steps;
    CfbUiClock clock{};
};

ClockRun RunClock(int hz, const std::vector<float>& frame_seconds) {
    ClockRun run;
    run.clock.key = UINT32_MAX;
    run.clock.hz = hz;
    double now = 0.0;
    for (size_t i = 0; i < frame_seconds.size(); ++i) {
        if (i) now += frame_seconds[i];
        cfb_timing_ui_advance(&run.clock, uint32_t(i), frame_seconds[i]);
        // The same frame again (a fiber's pass) changes nothing.
        const CfbUiClock again = run.clock;
        cfb_timing_ui_advance(&run.clock, uint32_t(i), 0.5f);
        CHECK(std::memcmp(&again, &run.clock, sizeof(again)) == 0);
        if (run.clock.first) run.firsts.push_back(int(i));
        if (run.clock.last) run.lasts.push_back(int(i));
        run.times.push_back(now);
        run.alphas.push_back(run.clock.alpha);
        run.steps.push_back(run.clock.pad_step);
    }
    return run;
}

double Tolerance(int hz) { return std::min(0.25 / hz, 0.004); }

void TestInterfaceClock() {
    for (const int hz : {60, 61, 90, 120, 144, 150, 165, 240}) {
        const int before = g_failures;
        // Steady frames: 300 ticks in 10 s, each at its 30 Hz instant or after it, at most a quarter frame early to
        // keep a jittered cadence even; the last-frame tick on the frame before each tick.
        const ClockRun steady = RunClock(hz, std::vector<float>(size_t(10 * hz), 1.0f / float(hz)));
        CHECK(steady.firsts.size() == 300);
        for (size_t k = 0; k < steady.firsts.size(); ++k) {
            const double late = steady.times[size_t(steady.firsts[k])] - double(k) / 30.0;
            CHECK(late >= -Tolerance(hz) - 1e-6 && late < 1.0 / hz + 1e-6);
            if (k) CHECK(steady.firsts[k] - steady.firsts[k - 1] <= (hz + 29) / 30);
        }
        for (size_t k = 0; k + 1 < steady.firsts.size(); ++k) CHECK(steady.lasts[k] == steady.firsts[k + 1] - 1);
        // The fraction since the tick: 0 on its frame at a whole multiple of 30, never 1 between ticks.
        for (size_t i = 0; i < steady.alphas.size(); ++i) {
            CHECK(steady.alphas[i] >= 0.0f && steady.alphas[i] < 1.0f);
            if (hz % 30 == 0 && std::find(steady.firsts.begin(), steady.firsts.end(), int(i)) != steady.firsts.end())
                CHECK(steady.alphas[i] < 1e-4f);
        }
        // The pad's steps count the frames' time without drift: 30 units a frame on average, never more than a
        // quarter frame of slack.
        int64_t units = 0;
        for (size_t i = 1; i < steady.steps.size(); ++i) units += steady.steps[i];
        CHECK(std::abs(units - 30 * int64_t(steady.steps.size() - 1)) <= 1);
        CHECK(steady.clock.pad_fire == steady.clock.pad_step + int32_t(std::floor(Tolerance(hz) * 30 * hz)));
        // Jittered frames between half and one and a half frames: no drift, never two ticks in a frame.
        std::vector<float> jitter;
        uint32_t seed = 12345u;
        double total = 0.0;
        while (total < 10.0) {
            seed = seed * 1664525u + 1013904223u;
            const float dt = float((0.5 + double(seed >> 8) / double(1u << 24)) / hz);
            jitter.push_back(jitter.empty() ? 1.0f / float(hz) : dt);
            total += jitter.size() > 1 ? dt : 0.0;
        }
        const ClockRun jittered = RunClock(hz, jitter);
        for (size_t k = 0; k < jittered.firsts.size(); ++k) {
            const double late = jittered.times[size_t(jittered.firsts[k])] - double(k) / 30.0;
            CHECK(late >= -Tolerance(hz) - 1e-6 && late <= 1.5 / hz + 1e-6);
        }
        CHECK(std::abs(double(jittered.firsts.size()) - 30.0 * jittered.times.back()) <= 1.5);
        CHECK(jittered.lasts.size() <= jittered.firsts.size() && jittered.lasts.size() + 1 >= jittered.firsts.size());
        // Below the rate but above 30 FPS (40 FPS): still 30 ticks a second. Under 30 FPS (20): one a frame, as the
        // original under 30 FPS.
        const ClockRun forty = RunClock(hz, std::vector<float>(400, 1.0f / 40.0f));
        CHECK(std::abs(int(forty.firsts.size()) - 300) <= 1);
        const ClockRun twenty = RunClock(hz, std::vector<float>(200, 1.0f / 20.0f));
        CHECK(twenty.firsts.size() == 200 && twenty.clock.pad_step == hz);
        // A pause or a stall (2 s in one frame): one tick on it, no catch-up after it, counted as a stall.
        std::vector<float> stall(size_t(2 * hz), 1.0f / float(hz));
        stall[size_t(hz)] = 2.0f;
        const ClockRun stalled = RunClock(hz, stall);
        CHECK(stalled.clock.stalls == 1 &&
              std::find(stalled.firsts.begin(), stalled.firsts.end(), hz) != stalled.firsts.end() &&
              std::find(stalled.firsts.begin(), stalled.firsts.end(), hz + 1) == stalled.firsts.end());
        CHECK(std::abs(int(stalled.firsts.size()) - 61) <= 1 && stalled.steps[size_t(hz)] == hz);
        if (IsMatrixRate(hz)) InterfaceCells(hz, "native", "interface clock: steady, jittered, below 30, stall", before);
    }
    // The frame's key is the framework's count, one less while its fibers run; the slides' share of an update follows
    // its time, at most one update.
    alignas(16) uint8_t framework[16] = {};
    std::vector<uint8_t> page(size_t(CFB_TIMING_TICK_THUNK_BYTES), 0);
    CfbUiClock* clock = reinterpret_cast<CfbUiClock*>(page.data() + CFB_TIMING_UI_CLOCK_OFFSET);
    clock->key = UINT32_MAX;
    clock->hz = 120;
    CHECK(cfb_timing_ui_clock(page.data()) == clock);
    auto frame = [&](uint32_t count, uint32_t flags, float dt) {
        std::memcpy(framework, &flags, 4);
        std::memcpy(framework + 8, &dt, 4);
        std::memcpy(framework + 12, &count, 4);
        cfb_timing_ui_frame(clock, framework);
    };
    frame(5, 0, 1.0f / 120.0f);
    frame(6, 0x10, 0.25f);
    CHECK(clock->key == 5 && clock->frames == 1);
    frame(6, 0, 1.0f / 60.0f);
    CHECK(clock->key == 6 && clock->pad_step == 60 && std::fabs(clock->slide_ticks - 0.5) < 1e-6);
    frame(7, 0, 0.2f);
    CHECK(clock->slide_ticks == 1.0);
}

// The interface's thunks run natively: a stand-in image whose code range is executable, its data (the framework,
// the pad's delay and interval, the rate constants) writable, the game's bytes at the sites and stubs where the
// windows continue; the thunk page is writable and executable, as the loader's.
using GateFn = int(CFB_GUEST_ABI*)(uint8_t* object, uint32_t bits);
using TweenFn = float(CFB_GUEST_ABI*)(uint8_t* tween);
using TweenInitFn = void(CFB_GUEST_ABI*)(uint8_t* tween, uint32_t mode, float frames);
constexpr uint64_t kWrappers = 0x332000, kGuards = 0x331000;

uint8_t* AllocateRwx(size_t size) {
#ifdef _WIN32
    return static_cast<uint8_t*>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
#else
    void* memory = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return memory == MAP_FAILED ? nullptr : static_cast<uint8_t*>(memory);
#endif
}

// A window may write any register its function saved, so each entry is called through a guard: it keeps the registers
// the ABI preserves and adds the ones the entry changed to g_lost_registers.
uint64_t g_lost_registers;

// push rbx, rbp, r12-r15; sub rsp, 8; call `entry`; mov r10, &g_lost_registers; for each register: mov r11, [rsp+saved];
// xor r11, register; or [r10], r11; then add rsp, 8; pop r15-r12, rbp, rbx; ret
uint64_t PutRegisterGuard(uint8_t* page, uint64_t at, uint64_t entry) {
    auto code = Hex("53 55 41 54 41 55 41 56 41 57 48 83 ec 08 e8 00 00 00 00 49 ba 00 00 00 00 00 00 00 00 "
                    "4c 8b 5c 24 30 49 31 db 4d 09 1a 4c 8b 5c 24 28 49 31 eb 4d 09 1a 4c 8b 5c 24 20 4d 31 e3 4d 09 1a "
                    "4c 8b 5c 24 18 4d 31 eb 4d 09 1a 4c 8b 5c 24 10 4d 31 f3 4d 09 1a 4c 8b 5c 24 08 4d 31 fb 4d 09 1a "
                    "48 83 c4 08 41 5f 41 5e 41 5d 41 5c 5d 5b c3");
    const int32_t rel = int32_t(int64_t(entry) - int64_t(at + 19));
    const uint64_t* lost = &g_lost_registers;
    std::memcpy(code.data() + 15, &rel, 4);
    std::memcpy(code.data() + 21, &lost, 8);
    std::memcpy(page + at, code.data(), code.size());
    return at;
}

// `code`; jmp `site`. The entry to call: its guard.
uint64_t PutEntry(uint8_t* page, uint64_t at, std::vector<uint8_t> code, uint64_t site) {
    code.push_back(0xe9);
    const int32_t rel = int32_t(int64_t(site) - int64_t(at + code.size() + 4));
    code.resize(code.size() + 4);
    std::memcpy(code.data() + code.size() - 4, &rel, 4);
    std::memcpy(page + at, code.data(), code.size());
    const uint64_t guard = kGuards + 2 * (at - kWrappers);
    CHECK(std::all_of(page + guard, page + guard + 0x80, [](uint8_t byte) { return byte == 0; }));
    return PutRegisterGuard(page, guard, at);
}

void TestRegisterGuard() {
    uint8_t* page = AllocateRwx(0x1000);
    CHECK(page);
    if (!page) return;
    const auto plain = Hex("b8 05 00 00 00 c3"), changing = Hex("49 ff c6 b8 06 00 00 00 c3"); // inc r14
    std::memcpy(page, plain.data(), plain.size());
    std::memcpy(page + 0x40, changing.data(), changing.size());
    using Entry = int(CFB_GUEST_ABI*)();
    const auto keeps = reinterpret_cast<Entry>(page + PutRegisterGuard(page, 0x100, 0));
    const auto loses = reinterpret_cast<Entry>(page + PutRegisterGuard(page, 0x200, 0x40));
    g_lost_registers = 0;
    CHECK(keeps() == 5 && g_lost_registers == 0);
    CHECK(loses() == 6 && g_lost_registers != 0);
    g_lost_registers = 0;
    CHECK(FreeCode(page, 0x1000));
}

// push rbx; push r15; mov r15, rdi; mov rbx, rdi; mov eax, esi; mov edx, esi; jmp `site`: the object in r15, rbx and
// rdi. For the pad, r15 holds the player states, rbx the player's offset 0 and its bits are in eax, edx (and edi).
uint64_t PutWrapper(uint8_t* page, uint64_t at, uint64_t site, bool pad = false, bool bits_in_edi = false) {
    auto code = Hex(pad ? "53 41 57 49 89 ff 31 db 89 f0 89 f2" : "53 41 57 49 89 ff 48 89 fb 89 f0 89 f2");
    if (bits_in_edi) code.insert(code.end(), {0x89, 0xf7});
    return PutEntry(page, at, std::move(code), site);
}

// mov eax, code; pop r15; pop rbx; ret
void PutStub(uint8_t* page, uint64_t at, uint8_t code) {
    const uint8_t stub[] = {0xb8, code, 0, 0, 0, 0x41, 0x5f, 0x5b, 0xc3};
    std::memcpy(page + at, stub, sizeof(stub));
}

// The ranking's windows keep the object in r12, test cl and write r14: push rbx; push r12; push r14; mov r12, rdi;
// mov ecx, esi; xor eax, eax; jmp `site`. Its stubs answer mov eax, code; pop r14; pop r12; pop rbx; ret.
uint64_t PutRankingWrapper(uint8_t* page, uint64_t at, uint64_t site) {
    return PutEntry(page, at, Hex("53 41 54 41 56 49 89 fc 89 f1 31 c0"), site);
}

void PutRankingStub(uint8_t* page, uint64_t at, uint8_t code) {
    const uint8_t stub[] = {0xb8, code, 0, 0, 0, 0x41, 0x5e, 0x41, 0x5c, 0x5b, 0xc3};
    std::memcpy(page + at, stub, sizeof(stub));
}

// The Rapunzel map, game over and ranking windows: push rbx; push r14; push r15; the object in rbx, r14 and r15, the
// time object (bit 4 of its +0x11 pauses) in rax and the walk count in ecx; jmp `site`.
using MapGateFn = uint32_t(CFB_GUEST_ABI*)(uint8_t* object, const uint8_t* time, uint32_t count);
uint64_t PutMapWrapper(uint8_t* page, uint64_t at, uint64_t site) {
    return PutEntry(page, at, Hex("53 41 56 41 57 48 89 fb 49 89 fe 49 89 ff 48 89 f0 89 d1"), site);
}

// `answer`, which leaves the result in eax; pop r15; pop r14; pop rbx; ret
void PutMapStub(uint8_t* page, uint64_t at, const char* answer) {
    std::vector<uint8_t> stub = Hex(answer);
    stub.insert(stub.end(), {0x41, 0x5f, 0x41, 0x5e, 0x5b, 0xc3});
    std::memcpy(page + at, stub.data(), stub.size());
}

// The original tween at 30 FPS: each update's value, from its init.
std::vector<float> OriginalTween(uint8_t* pristine, uint32_t mode, float frames, int updates) {
    const auto init = reinterpret_cast<TweenInitFn>(pristine + kTweenInitAt);
    const auto update = reinterpret_cast<TweenFn>(pristine + kTweenUpdateAt);
    alignas(16) uint8_t tween[0x20] = {};
    init(tween, mode, frames);
    std::vector<float> values;
    for (int i = 0; i < updates; ++i) values.push_back(update(tween));
    return values;
}

void TestInterfaceNative() {
    const std::vector<uint8_t> original = SupportedImage();
    const CfbTimingSites* sites = cfb_timing_sites(kBuild);
    uint8_t* pristine = AllocateCode(kImageSize);
    CHECK(pristine);
    if (!pristine) return;
    std::memcpy(pristine, original.data(), kImageSize);
    if (!MakeExecutable(pristine, kImageStandIn)) {
        CHECK(false);
        FreeCode(pristine, kImageSize);
        return;
    }
    for (const int hz : {60, 90, 120, 144, 150, 165, 240, 61}) {
        const int before = g_failures;
        uint8_t* page = AllocateCode(kImageSize);
        uint8_t* thunks = AllocateRwx(CFB_TIMING_TICK_THUNK_BYTES);
        CHECK(page && thunks);
        if (!page || !thunks) break;
        std::memcpy(page, original.data(), kImageSize);
        char error[256] = "";
        const uint64_t thunk = uint64_t(uintptr_t(thunks)), constants = kImageSize - CFB_TIMING_CONSTANT_BYTES;
        CfbPatchSet set{};
        const CfbTimingTarget target{hz, thunk, constants};
        CHECK(cfb_timing_build_thunks(thunks, thunk, page, sites, 0x1000, hz));
        // The saving pulse counts on ticks, so its thunk must hold the game's 2 pi unscaled.
        const auto saving = std::find_if(std::begin(kGateSites), std::end(kGateSites),
                                         [](const auto& site) { return site[0] == 0xa6583; });
        const size_t slot = size_t(saving - std::begin(kGateSites));
        const uint8_t* turn = thunks + CFB_TIMING_GATE_THUNK_OFFSET + (slot + 1) * CFB_TIMING_GATE_THUNK_BYTES - 8;
        CHECK(saving != std::end(kGateSites) &&
              !std::memcmp(turn, page + cfb_rel32_target(page, kImageSize, 0xa6588, 8), 4));
        cfb_timing_build_constants(page + constants, hz);
        CHECK(cfb_timing_plan_target(page, kImageSize, sites,
                                     CFB_TIMING_MENU_INPUT | CFB_TIMING_TWEENS | CFB_TIMING_UI_FRAMES, &target, &set,
                                     error, sizeof(error)) &&
              cfb_patch_apply(page, kImageSize, &set, error, sizeof(error)));
        // Stubs: 1 where a window continues, 2 at its hold, 3 at the fade's branch, 4 and 5 after the pad's repeat.
        PutStub(page, 0x2f6a74, 1);
        PutStub(page, 0x2f6b38, 2);
        PutStub(page, 0xa44ca, 1);
        PutStub(page, 0x46fdc, 1);
        PutStub(page, 0x45f2a, 1);
        PutStub(page, 0x45f63, 2);
        PutStub(page, 0x45f46, 3);
        PutStub(page, 0x169ccf, 4);
        PutStub(page, 0x169d09, 1);
        PutStub(page, 0x169cec, 5);
        PutStub(page, 0x169d73, 4);
        PutStub(page, 0x169d9e, 1);
        PutStub(page, 0x169d92, 5);
        PutStub(page, 0xa43a7, 1); // the dialog takes the input
        PutStub(page, 0xa44a5, 2); // it does not
        PutStub(page, 0xf10ca, 1); // the banner's spin continues
        PutStub(page, 0x2f7104, 1); // the Autoplay slide continues, or the slide out arrived
        PutStub(page, 0x2f6e3c, 2); // the slide in arrived
        const auto banner = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers, 0x2f6a66));
        const auto frames = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0x40, 0xa44b3));
        const auto fade = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0x80, 0x45f1b));
        const auto count = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0xc0, 0x169ca8, true));
        const auto press = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0x100, 0x169cd9, true, true));
        const auto stick_count = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0x140, 0x169d4c, true));
        const auto stick_press = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0x180, 0x169d7f, true));
        const auto input = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0x1c0, 0xa4399));
        const auto spin = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0x200, 0xf10b4));
        const auto glow = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0x240, 0x46fca));
        const auto slide_in = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0x280, 0x2f6dfa));
        const auto slide_out = reinterpret_cast<GateFn>(page + PutWrapper(page, kWrappers + 0x2c0, 0x2f70c7));
        PutRankingStub(page, 0x285113, 1); // the held initial changes
        PutRankingStub(page, 0x2851b7, 2); // it waits
        PutRankingStub(page, 0x285145, 1);
        PutRankingStub(page, 0x284a74, 2);
        PutRankingStub(page, 0x284877, 3); // no long hold: the window runs on
        const auto rank_up = reinterpret_cast<GateFn>(page + PutRankingWrapper(page, kWrappers + 0x300, 0x285103));
        const auto rank_down = reinterpret_cast<GateFn>(page + PutRankingWrapper(page, kWrappers + 0x340, 0x284869));
        const auto tween = reinterpret_cast<TweenFn>(page + kTweenUpdateAt);
        const auto tween_init = reinterpret_cast<TweenInitFn>(page + kTweenInitAt);
        PutMapStub(page, 0x13b502, "89 c8");                                     // the walk's count
        PutMapStub(page, 0x13b54d, "0f b6 c0");                                  // the trail point flag
        PutMapStub(page, 0x12b18e, "c5 f9 7e c0 c5 f9 7e c9 c1 e0 0c 01 c8");    // xmm0 << 12 + xmm1
        std::memcpy(page + 0x30e72b, Hex("b8 01 00 00 00 eb 05").data(), 7);     // the delay waits
        PutMapStub(page, 0x30e732, "b8 02 00 00 00");                            // it ended
        PutMapStub(page, 0x31381d, "b8 01 00 00 00");                            // the window counted
        PutMapStub(page, 0x31382a, "b8 02 00 00 00");                            // it held
        PutMapStub(page, 0x3147ea, "8b 43 18");                                  // the background's position
        PutMapStub(page, 0x13f717, "89 c8");                                     // the sparkle's random value
        PutMapStub(page, 0x13f74c, "b8 02 00 00 00");                            // no sparkle this frame
        std::memcpy(page + 0x3f2eb0, Hex("41 ff 87 00 01 00 00 b8 45 23 01 00 c3").data(), 13); // rand: counts calls
        const auto walk = reinterpret_cast<MapGateFn>(page + PutMapWrapper(page, kWrappers + 0x380, 0x13b4f4));
        const auto trail = reinterpret_cast<MapGateFn>(page + PutMapWrapper(page, kWrappers + 0x3c0, 0x13b537));
        const auto letters = reinterpret_cast<MapGateFn>(page + PutMapWrapper(page, kWrappers + 0x400, 0x12b164));
        const auto delay = reinterpret_cast<MapGateFn>(page + PutMapWrapper(page, kWrappers + 0x440, 0x30e719));
        const auto window = reinterpret_cast<MapGateFn>(page + PutMapWrapper(page, kWrappers + 0x480, 0x31380a));
        const auto backdrop = reinterpret_cast<MapGateFn>(page + PutMapWrapper(page, kWrappers + 0x4c0, 0x3147d5));
        const auto sparkle = reinterpret_cast<MapGateFn>(page + PutMapWrapper(page, kWrappers + 0x500, 0x13f705));
        const bool ready = MakeExecutable(page, kImageStandIn) && MakeExecutable(page + 0x3f2000, 0x1000);
        CHECK(ready);
        if (!ready) {
            FreeCode(page, kImageSize);
            FreeCode(thunks, CFB_TIMING_TICK_THUNK_BYTES);
            break;
        }
        const CfbUiClock* clock = cfb_timing_ui_clock(thunks);
        uint8_t* framework = page + sites->framework;
        auto put32 = [](uint8_t* at, uint32_t value) { std::memcpy(at, &value, 4); };
        auto get32 = [](const uint8_t* at) { return U32At(at); };
        auto next_frame = [&](uint32_t frame, float dt) {
            put32(framework, 0);
            put32(framework + 0xc, frame);
            std::memcpy(framework + 8, &dt, 4);
        };
        std::vector<uint8_t> object(0x400, 0), pad(0x44, 0), stick(0x44, 0);
        int wrong = 0;
        std::vector<int> fires, stick_fires, first_frames;
        CHECK(press(pad.data(), 0x4000) == 5 && get32(pad.data() + 8) == 0x4000 && get32(pad.data() + 0xc) == 7u * hz);
        CHECK(stick_press(stick.data(), 0x40) == 5 && get32(stick.data() + 0x18) == 0x40 &&
              get32(stick.data() + 0x1c) == 7u * hz);
        const float step = FloatAt(original, 0x5ad420);
        for (int frame = 0; frame < 10 * hz; ++frame) {
            next_frame(uint32_t(frame), 1.0f / float(hz));
            const uint32_t shown = get32(object.data() + 0x54), counted = get32(object.data() + 0xe8);
            const uint32_t glowing = get32(object.data() + 0x148);
            float angle = 0;
            std::memcpy(&angle, object.data() + 0x28, 4);
            const int answer = banner(object.data(), 0);
            const bool first = clock->first & 1, last = clock->last & 1;
            if (first) first_frames.push_back(frame);
            wrong += answer != (first ? 1 : 2);
            wrong += get32(object.data() + 0x54) != shown + (first ? 1 : 0);
            wrong += frames(object.data(), 0) != 1;
            wrong += get32(object.data() + 0xe8) != counted + (first ? 1 : 0);
            wrong += rank_up(object.data(), 0) != (first ? 1 : 2);
            wrong += rank_down(object.data(), 2) != (first ? 1 : 2);
            wrong += rank_down(object.data(), 0) != 3;
            wrong += glow(object.data(), 0) != 1;
            wrong += get32(object.data() + 0x148) != glowing + (last ? 1 : 0);
            wrong += spin(object.data(), 0) != 1;
            float spun = 0;
            std::memcpy(&spun, object.data() + 0x28, 4);
            wrong += spun != (first ? angle + step : angle);
            put32(object.data() + 0x134, uint32_t(frame % 7));
            wrong += fade(object.data(), 0) != (!first ? 2 : (frame % 7 > 4 ? 3 : 1));
            // The dialog takes input from 15 of its frames: between ticks the stored count is one ahead.
            const uint32_t keep = get32(object.data() + 0xe8);
            for (const uint32_t c : {14u, 15u, 16u}) {
                put32(object.data() + 0xe8, c);
                wrong += input(object.data(), 0) != ((first ? c >= 15 : c >= 16) ? 1 : 2);
            }
            put32(object.data() + 0xe8, keep);
            if (frame > 0 && count(pad.data(), 0x4000) == 4) fires.push_back(frame);
            if (frame > 0 && stick_count(stick.data(), 0x40) == 4) stick_fires.push_back(frame);
        }
        CHECK(wrong == 0);
        if (wrong) std::printf("  %d Hz: %d interface frames differ from the 30 Hz ticks\n", hz, wrong);
        CHECK(first_frames.size() == 300 && get32(object.data() + 0x54) == 300 && get32(object.data() + 0xe8) == 300 &&
              get32(object.data() + 0x148) >= 299 && get32(object.data() + 0x148) <= 300);
        CHECK(clock->gate_ticks[8] == 300 && clock->gate_held[8] == uint64_t(10 * hz - 300));
        // The repeat falls on the first frame at 7 and then 7 + 3n frames of 30 Hz, or within a quarter frame (and the
        // counter's 1/(30 hz) s) before it.
        auto on_time = [&](const std::vector<int>& at) {
            size_t expected = 0;
            while ((7.0 + 3.0 * double(expected)) / 30.0 - Tolerance(hz) <= double(10 * hz - 1) / hz) ++expected;
            bool ok = at.size() + 1 >= expected && at.size() <= expected;
            for (size_t k = 0; k < at.size() && ok; ++k) {
                const double instant = (7.0 + 3.0 * double(k)) / 30.0, t = double(at[k]) / hz;
                ok = t >= instant - Tolerance(hz) - 1.0 / (30.0 * hz) - 1e-9 && t < instant + 1.0 / hz + 1e-9;
            }
            return ok;
        };
        CHECK(on_time(fires) && on_time(stick_fires));
        // The Autoplay slides: the original moves 32 units an update and its last update the rest, arriving on update
        // ceil(distance / 32) (13 from -400). Every frame moves its share of an update along that path, at most one
        // update a frame, and the panel arrives within a frame of the original and never earlier than the tolerance.
        int slide_wrong = 0;
        uint32_t slide_frame = 300000;
        auto run_slide = [&](bool out, float from, int fps, bool twice) {
            std::vector<uint8_t> panel(0x100, 0);
            std::memcpy(panel.data() + 0x38, &from, 4);
            const double distance = out ? double(from) + 400.0 : -double(from);
            const int n = int(std::ceil(distance / 32.0 - 1e-9));
            const double last = distance - 32.0 * (n - 1), share = std::min(30.0 / fps, 1.0);
            const double snap = last * Tolerance(hz) * 30.0;
            const GateFn run = out ? slide_out : slide_in;
            float previous = from;
            int arrived = 0, bad = 0;
            for (int frame = 1; !arrived && frame <= 2 * n * std::max(fps, 30) / 30 + 4; ++frame) {
                next_frame(slide_frame++, 1.0f / float(fps));
                put32(panel.data() + 0x1c, out ? 3u : 1u);
                const int answer = run(panel.data(), 0);
                float now = 0;
                std::memcpy(&now, panel.data() + 0x38, 4);
                if (twice) {
                    const int again = run(panel.data(), 0);
                    float repeated = 0;
                    std::memcpy(&repeated, panel.data() + 0x38, 4);
                    bad += again != answer || repeated != now;
                }
                const double t = frame * share;
                double moved = t <= n - 1 ? 32.0 * t : 32.0 * (n - 1) + last * (t - (n - 1));
                if (distance - moved <= snap) moved = distance;
                const double expected = out ? double(from) - moved : double(from) + moved;
                const bool done = get32(panel.data() + 0x1c) == (out ? 4u : 2u);
                bad += std::fabs(double(now) - expected) > 1e-2;
                bad += now == previous;
                bad += done != (moved == distance);
                bad += answer != (done && !out ? 2 : 1);
                if (done) arrived = frame;
                previous = now;
            }
            const double at = double(arrived) / fps, due = n / 30.0;
            bad += !arrived;
            bad += fps < 30 ? arrived != n : (at < due - Tolerance(hz) - 1e-9 || at >= due + 1.0 / fps + 1e-9);
            if (bad)
                std::printf("  %d Hz: Autoplay slide %s from %.0f at %d FPS: %d frames differ, arrived on frame %d\n",
                            hz, out ? "out" : "in", double(from), fps, bad, arrived);
            slide_wrong += bad;
        };
        run_slide(false, -400.0f, hz, false);
        run_slide(true, 0.0f, hz, false);
        run_slide(false, -200.0f, hz, false); // the slide out interrupted
        run_slide(true, -176.0f, hz, false);  // the slide in interrupted
        run_slide(false, -400.0f, hz, true);  // the panel drawn twice a frame
        if (hz > 40) run_slide(false, -400.0f, 40, false);
        run_slide(true, 0.0f, 20, false);
        CHECK(slide_wrong == 0);
        // The tween: its committed value is the original's after as many updates; between ticks it answers the value
        // moved toward the next update's by the time since the tick, and 1.0 only once the original has reached it.
        int tween_wrong = 0;
        for (uint32_t mode = 0; mode < 4; ++mode) {
            for (const float span : {9.0f, 12.0f, 17.0f}) {
                const std::vector<float> a = OriginalTween(pristine, mode, span, 40);
                alignas(16) uint8_t value[0x20] = {};
                next_frame(0, 1.0f / float(hz));
                tween_init(value, mode, span);
                int updates = 0, moved = 0, held_frames = 0;
                float previous = -1.0f;
                for (int frame = 0; updates < 36; ++frame) {
                    next_frame(uint32_t(100000 + frame), 1.0f / float(hz));
                    const float answered = tween(value);
                    updates += clock->first & 1;
                    float committed = 0;
                    std::memcpy(&committed, value + 4, 4);
                    const float now = updates ? a[size_t(updates - 1)] : 0.0f, next = a[size_t(updates)];
                    const float lerp = now + (next - now) * clock->alpha;
                    const float low = std::min(now, next), high = std::max(now, next);
                    tween_wrong += std::min(1.0f, std::max(0.0f, committed)) != now;
                    tween_wrong += answered < low - 1e-6f || answered > high + 1e-6f;
                    tween_wrong += std::fabs(answered - std::min(lerp, now < 1.0f ? 0x1.fffffep-1f : 1.0f)) > 1e-5f;
                    tween_wrong += answered >= 1.0f && now < 1.0f;
                    if (!(clock->first & 1) && now < 1.0f && next > now) {
                        ++held_frames;
                        moved += answered != previous;
                    }
                    previous = answered;
                }
                // Smooth: between ticks the answer keeps moving while the curve does.
                if (hz % 30 == 0 && hz > 30 && mode == 3) tween_wrong += moved * 2 < held_frames;
            }
        }
        CHECK(tween_wrong == 0);
        if (tween_wrong) std::printf("  %d Hz: %d tween answers differ\n", hz, tween_wrong);
        // A tick at 30 frames a second when the host only reaches 40 (below the rate): the pad keeps its instants.
        if (hz > 40) {
            std::vector<uint8_t> slow(0x44, 0);
            CHECK(press(slow.data(), 0x4000) == 5);
            std::vector<int> slow_fires;
            for (int frame = 1; frame < 200; ++frame) {
                next_frame(uint32_t(200000 + frame), 1.0f / 40.0f);
                if (count(slow.data(), 0x4000) == 4) slow_fires.push_back(frame);
            }
            // 40 frames a second: (7 + 3k) / 30 s is frame ceil(40 (7 + 3k) / 30) or within a quarter frame before it.
            bool slow_on_time = !slow_fires.empty();
            for (size_t k = 0; k < slow_fires.size(); ++k) {
                const double instant = (7.0 + 3.0 * double(k)) / 30.0, at = slow_fires[k] / 40.0;
                slow_on_time = slow_on_time && at >= instant - Tolerance(hz) - 1.0 / (30.0 * hz) - 1e-6 &&
                          at < instant + 1.0 / 40.0 + 1e-6;
            }
            CHECK(slow_on_time);
        }
        // The Rapunzel map, the game over letters and the rankings step on the 30 Hz ticks alone, under variable frame
        // times and below the rate; a held frame draws what the last tick left and a paused map never steps.
        {
            std::vector<uint8_t> map(0x1a8200, 0), ranking(0x1000, 0), panel(0x100, 0), time(0x20, 0);
            put32(ranking.data() + 0xb48, 5);
            put32(map.data() + 0x1a819c, 3);
            for (const uint32_t at : {0x8cu, 0x90u, 0x94u, 0x98u, 0x9cu, 0xa0u, 0xa4u}) put32(panel.data() + at, 5);
            int map_wrong = 0, ticks = 0, trail_points = 0, ended_held = 0;
            double seconds = 0, ended_at = -1, first_end = -1;
            const int frames = 4 * hz;
            for (int frame = 0; frame < frames; ++frame) {
                const float dt = frame >= 3 * hz ? 1.0f / 40.0f : (frame % 2 ? 0.6f : 1.4f) / float(hz);
                next_frame(uint32_t(300000 + frame), dt);
                seconds += dt;
                const uint32_t count = get32(map.data() + 0x1a6450);
                const uint32_t walked = walk(map.data(), time.data(), count);
                const int first = clock->first & 1;
                ticks += first;
                map_wrong += walked != count + uint32_t(first) || get32(map.data() + 0x1a6450) != walked;
                const uint32_t left = get32(map.data() + 0x1a819c);
                const uint32_t point = trail(map.data(), time.data(), walked);
                map_wrong += point != uint32_t(first && left == 1) || get32(map.data() + 0x1a819c) != left - first;
                if (point) {
                    ++trail_points;
                    put32(map.data() + 0x1a819c, 3);
                }
                const uint32_t drawn = letters(panel.data(), time.data(), 0);
                const uint32_t stored = get32(panel.data() + 0x8c);
                map_wrong += stored != 5u + uint32_t(ticks) || (drawn >> 12) != stored || (drawn & 0xfff) != stored - 1;
                for (const uint32_t at : {0x90u, 0x94u, 0x98u, 0x9cu, 0xa0u, 0xa4u})
                    map_wrong += get32(panel.data() + at) != stored;
                // The delay counts on each interval's last frame, so it ends on the frame of the original's 30 Hz
                // instant and every frame after it takes the ended path.
                const int last = clock->last & 1;
                const int32_t wait = int32_t(get32(ranking.data() + 0xb48));
                const uint32_t ended = delay(ranking.data(), time.data(), 0);
                map_wrong += ended != (wait <= 0 ? 2u : 1u) ||
                             int32_t(get32(ranking.data() + 0xb48)) != wait - (wait > 0 && last);
                ended_held += ended == 2 && !last;
                if (wait == 1 && last) ended_at = seconds;
                if (ended == 2 && wait == 0 && first_end < 0) first_end = seconds;
                const uint32_t opened = get32(ranking.data() + 0x4b8);
                map_wrong += window(ranking.data(), time.data(), 0) != (first ? 1u : 2u) ||
                             get32(ranking.data() + 0x4b8) != opened + uint32_t(first);
                const uint32_t row = get32(ranking.data() + 0x18);
                map_wrong += backdrop(ranking.data(), time.data(), 0) != (first ? (row + 1 > 0x19c ? 0 : row + 1) : row);
                map_wrong += sparkle(map.data(), time.data(), 0) != (first ? 0x12345u : 2u) ||
                             get32(map.data() + 0x100) != uint32_t(ticks);
            }
            // The original counts once a frame at 30 FPS: here a tick is a 30th of a second, whatever the frames.
            CHECK(map_wrong == 0 && std::fabs(ticks - 30.0 * seconds) <= 2.0 && ticks < frames * 3 / 4);
            CHECK(get32(map.data() + 0x1a6450) == uint32_t(ticks) && trail_points == ticks / 3 && ended_held > 0);
            // The original ends on its sixth frame, 5/30 s after the first: here the first frame after the fifth
            // count, which falls on the last frame before that instant.
            CHECK(ended_at > 0 && first_end > ended_at && first_end - ended_at < 1.5 / hz + 1e-6);
            time[0x11] = 4;
            const uint32_t count = get32(map.data() + 0x1a6450), sparks = get32(map.data() + 0x100);
            for (int frame = 0; frame < hz; ++frame) {
                next_frame(uint32_t(400000 + frame), 1.0f / float(hz));
                map_wrong += walk(map.data(), time.data(), count) != count || sparkle(map.data(), time.data(), 0) != 2;
            }
            CHECK(map_wrong == 0 && get32(map.data() + 0x1a6450) == count && get32(map.data() + 0x100) == sparks);
            if (map_wrong) std::printf("  %d Hz: %d Rapunzel map, game over or ranking steps differ\n", hz, map_wrong);
        }
        CHECK(g_lost_registers == 0);
        CHECK(FreeCode(page, kImageSize) && FreeCode(thunks, CFB_TIMING_TICK_THUNK_BYTES));
        if (IsMatrixRate(hz))
            InterfaceCells(hz, "native",
                           "clock, gates, dialog input, pad repeat, interpolated tween, Autoplay slides, Rapunzel map, "
                           "game over letters and ranking windows run natively",
                           before);
    }
    CHECK(FreeCode(pristine, kImageSize));
}

// The interface probe's samples from observations as the thunks make them: the same times at 30 FPS and at a higher
// rate, a gap rejected, and each element's comparison with the 30 FPS run classified, with the defects it must catch.
std::vector<CfbActionSample> g_ui_samples;
unsigned g_ui_rejected;
uint64_t g_ui_now, g_ui_ticks;
uint32_t g_ui_sources;
const char* g_ui_activity;
std::vector<uint8_t> g_ui_memory;
// The options' static row records lie below the fake memory's start.
constexpr uint64_t kUiRowsAt = 0x30000 - 0xb54b40ull + 0x593fc0;
std::vector<uint8_t> g_ui_rows;

int ReadUi(uint64_t address, void* out, size_t size, void*) {
    if (size == 1 && address - kUiRowsAt < g_ui_rows.size()) {
        std::memcpy(out, g_ui_rows.data() + (address - kUiRowsAt), 1);
        return 1;
    }
    if (address < 0x1000 || address - 0x1000 > g_ui_memory.size() || size > g_ui_memory.size() - (address - 0x1000))
        return 0;
    std::memcpy(out, g_ui_memory.data() + (address - 0x1000), size);
    return 1;
}
uint64_t NowUi() { return g_ui_now; }
uint64_t TicksUi() { return g_ui_ticks; }
uint32_t SourcesUi() { return g_ui_sources; }
const char* ActivityUi() { return g_ui_activity; }
CfbSampleReason RecordUi(const CfbActionSample* sample) {
    g_ui_samples.push_back(*sample);
    return CFB_SAMPLE_COMPLETE;
}
void RejectUi(CfbTimingBehavior, CfbSampleReason) { ++g_ui_rejected; }

double SampleMs(const CfbActionSample& s) { return double(s.last.ns - s.first.ns) * 1e-6; }

// The image base puts the pad module's player 0 at 0x30000 and the task manager pointer at 0x182c8.
constexpr uint64_t kUiBase = 0x30000 - 0xb54b40ull, kUiTween = 0x2000, kUiDialog = 0x2100, kUiPanel = 0x2300,
                   kUiFade = 0x2400, kUiOptions = 0x2600, kUiTutorial = 0x2a00, kUiSaving = 0x2b00,
                   kUiTitle = 0x2c00, kUiTitleExit = 0x3300, kUiPopup = 0x3800, kUiFramework = 0x3900, kUiSaveList = 0x4000,
                   kUiMap = 0x5000;

void PutUi(uint64_t at, const void* value, size_t size) { std::memcpy(g_ui_memory.data() + (at - 0x1000), value, size); }
void PutUi32(uint64_t at, uint32_t v) { PutUi(at, &v, 4); }
void PutUiF(uint64_t at, float v) { PutUi(at, &v, 4); }
void PutUi8(uint64_t at, uint8_t v) { PutUi(at, &v, 1); }

void StartUi(bool clocked) {
    g_ui_memory.assign(0x230000, 0);
    g_ui_rows.assign(13 * 0x14, 0);
    g_ui_samples.clear();
    g_ui_rejected = 0;
    g_ui_now = 1000000000ull;
    g_ui_ticks = 0;
    g_ui_sources = 0;
    g_ui_activity = nullptr;
    const CfbInterfaceProbe probe{kUiBase, ReadUi, nullptr, NowUi, nullptr, RecordUi, RejectUi, kUiFramework,
                                  clocked ? TicksUi : nullptr, SourcesUi, ActivityUi};
    cfb_interface_probe_start(&probe);
}

struct UiOptions {
    int hz = 30;
    double speed = 1.0;    // the game's updates per 30 Hz tick
    int lit = 10;          // ticks of the 20-tick blink drawn lit
    float alpha_scale = 1; // the fade's alpha against the original's
    bool curved = false;   // the tween eases instead of running linearly
    bool clocked = false;  // the interface clock counts the 30 Hz ticks
    bool smooth = false;   // the Autoplay slides move every engine frame, as the slide thunks draw them
};
// Above 30 FPS the interface clock counts the ticks, as the loader gives it.
UiOptions AtRate(int hz) {
    UiOptions options;
    options.hz = hz;
    options.clocked = hz != 30;
    return options;
}
struct UiRun {
    std::vector<CfbActionSample> samples;
    unsigned rejected = 0;
    std::string report;
};

const std::vector<std::pair<uint32_t, uint32_t>> kUiMetrics = {
    {CFB_UI_METRIC_TWEEN + 2, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_TITLE_INTRO, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_TITLE_EXIT, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_FADE_IN, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_FADE_OUT, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_OPTIONS_PULSE, CFB_NAMED_CYCLE | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_OPTIONS_GLOW, CFB_NAMED_CYCLE | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_SAVING, CFB_NAMED_CYCLE | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_DIALOG_OPEN, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_DIALOG_CLOSE, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_DIALOG_INPUT, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_POPUP_OPEN, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_SAVE_ROW, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_AUTOPLAY_PULSE, CFB_NAMED_CYCLE | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_AUTOPLAY_BLINK, CFB_NAMED_CYCLE | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_AUTOPLAY_SLIDE_IN, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_AUTOPLAY_SLIDE_OUT, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_AUTOPLAY_BANNER, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_TUTORIAL, CFB_NAMED_CYCLE | CFB_NAMED_SHAPE},
    {CFB_UI_METRIC_MAP_WALK, CFB_NAMED_DURATION | CFB_NAMED_SHAPE},
};

// One game update u of every observed element, as the game's code computes it; the tween is observed as it commits.
void UpdateUi(const UiOptions& o, uint64_t u) {
    const int c = int(u % 14);
    PutUi32(kUiPanel + 0x30, uint32_t(c));
    PutUiF(kUiPanel + 0x34, c <= 10 ? 1.0f - 0.02f * float(c) : 0.8f + 0.04f * float(c - 10));
    PutUi8(kUiPanel + 0x22, 1);
    const int p = int(u % 20);
    PutUi32(kUiPanel + 0x50, uint32_t(p < o.lit ? p * 10 / o.lit : 10 + (p - o.lit) * 10 / (20 - o.lit)));
    const int s = int(u % 60);
    PutUi32(kUiPanel + 0x1c, s < 13 ? 1 : s < 40 ? 2 : s < 53 ? 3 : 4);
    PutUiF(kUiPanel + 0x38, s < 13 ? -400.0f + 32.0f * float(s) : s < 40 ? 0.0f : s < 53 ? -32.0f * float(s - 40)
                                                                                         : -400.0f);
    const int b = int(u % 50);
    PutUi32(kUiPanel + 0x2c, b < 45 ? 3 : 0);
    PutUi32(kUiPanel + 0x54, uint32_t(b < 45 ? b : 0));
    PutUi8(kUiPanel + 0x58, uint8_t(std::min(255, 7 * b)));
    const int d = int(u % 30);
    PutUi32(kUiDialog + 0xe8, uint32_t(d + 1));
    PutUi32(kUiDialog + 0xf0, d < 12 ? 0 : d < 21 ? 2 : 1);
    PutUi32(kUiDialog + 0xf4, uint32_t(d < 12 ? std::min(d + 1, 9) : d < 21 ? std::min(d - 11, 7) : 0));
    const int f = int(u % 40), fade = f < 20 ? std::min(f + 1, 15) : std::min(f - 19, 15);
    PutUi32(kUiFade + 0x130, f < 20 ? 0 : 1);
    PutUi32(kUiFade + 0x134, uint32_t(fade));
    PutUi8(kUiFade + 0x138, uint8_t(float(f < 20 ? 17 * fade : 255 - 17 * fade) * o.alpha_scale));
    PutUi32(kUiOptions + 0x200, uint32_t(u % 16));
    PutUiF(kUiOptions + 0x204, 1.0f + 0.01f * float(u % 16));
    PutUi32(kUiOptions + 0x148, uint32_t(u % 31));
    PutUi8(kUiOptions + 0x14c, uint8_t(8 * (u % 31)));
    PutUi32(kUiTutorial + 0x54, uint32_t(u % 3));
    PutUi32(kUiSaving + 0x28, uint32_t(u));
    PutUi32(kUiTitle + 0x3f8, uint32_t(u % 50));
    PutUi8(kUiTitle + 0x400, uint8_t(std::min<uint64_t>(255, 64 * (u % 50))));
    PutUi32(kUiTitleExit + 0x3f8, uint32_t(u % 8));
    PutUiF(kUiTitleExit + 0x3fc, 0.25f * float(u % 8));
    PutUi32(kUiPopup + 0x1c, uint32_t(u % 10));
    PutUiF(kUiPopup + 0x20, 0.1f * float(u % 10));
    const int row = int(u % 20); // the first row of the save list: its state and its y
    PutUi8(kUiSaveList + 0x618, row < 6 ? 1 : 2);
    PutUiF(kUiSaveList + 0x638, 10.0f * float(std::min(row, 6)));
    PutUi32(kUiMap + 0x1a6450, uint32_t(u % 75)); // the walk between two stages, past its 70 to the arrival
    const float x = std::min(1.0f, float(u % 20) / 12.0f);
    PutUiF(kUiTween + 4, o.curved ? x * x : x);
    cfb_interface_observed(kUiTween, CFB_UI_TWEEN, kUiBase + 0x7ae59 + 5);
}

UiRun RunUi(const UiOptions& o) {
    StartUi(o.clocked);
    PutUi32(kUiTween, 3);
    PutUiF(kUiTween + 8, 12.0f);
    const int frames = 10 * o.hz;
    uint64_t updates = 0;
    for (int frame = 0; frame < frames; ++frame) {
        g_ui_now = 1000000000ull + uint64_t(frame) * 1000000000ull / uint64_t(o.hz);
        g_ui_ticks = uint64_t(frame) * 30 / uint64_t(o.hz) + 1;
        PutUi32(kUiFramework + 0xc, uint32_t(frame + 1));
        const uint64_t due = uint64_t(std::floor(double(frame) * 30.0 * o.speed / o.hz + 1e-9)) + 1;
        for (; updates < due; ++updates) UpdateUi(o, updates);
        if (o.smooth && updates) {
            // The share of the next update since the latest one; the original's last update moves the final 16 units.
            const int s = int((updates - 1) % 60);
            const double share = double(frame) * 30.0 / o.hz - double(updates - 1);
            if (s < 13) {
                const double t = s + share;
                PutUiF(kUiPanel + 0x38, float(t <= 12 ? -400.0 + 32.0 * t : -16.0 + 16.0 * (t - 12)));
            } else if (s >= 40 && s < 53) {
                const double t = s - 40 + share;
                PutUiF(kUiPanel + 0x38, float(t <= 12 ? -32.0 * t : -384.0 - 16.0 * (t - 12)));
            }
        }
        cfb_interface_observed(kUiDialog, CFB_UI_DIALOG, 0);
        cfb_interface_observed(kUiPanel, CFB_UI_AUTOPLAY, 0);
        cfb_interface_observed(kUiFade, CFB_UI_FADE, 0);
        cfb_interface_observed(kUiOptions, CFB_UI_OPTIONS_PULSE, 0);
        cfb_interface_observed(kUiOptions, CFB_UI_OPTIONS_GLOW, 0);
        cfb_interface_observed(kUiTutorial, CFB_UI_TUTORIAL, 0);
        cfb_interface_observed(kUiSaving, CFB_UI_SAVING, 0);
        cfb_interface_observed(kUiTitle, CFB_UI_TITLE_INTRO, 0);
        cfb_interface_observed(kUiTitleExit, CFB_UI_TITLE_EXIT, 0);
        cfb_interface_observed(kUiPopup, CFB_UI_POPUP, 0);
        cfb_interface_observed(kUiSaveList, CFB_UI_SAVE_LIST, 0);
        cfb_interface_observed(kUiMap, CFB_UI_MAP, 0);
    }
    UiRun run;
    run.samples = g_ui_samples;
    run.rejected = g_ui_rejected;
    static char report[16384];
    cfb_interface_probe_report(10.0, report, sizeof(report));
    run.report = report;
    return run;
}

double MedianOf(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return (v[(v.size() - 1) / 2] + v[v.size() / 2]) * 0.5;
}

double MedianMs(const std::vector<CfbActionSample>& samples, uint32_t metric) {
    std::vector<double> ms;
    for (const auto& s : samples)
        if (s.action == metric) ms.push_back(SampleMs(s));
    return MedianOf(ms);
}

// The comparison timing_validation makes of one group: medians, ranges, ticks and the shape.
void MeasureUi(const std::vector<CfbActionSample>& samples, uint32_t metric, double& ms, double& range,
               double& ticks, unsigned& count, double* shape, bool& shaped) {
    std::vector<double> d, t, k[3];
    shaped = true;
    for (const auto& s : samples) {
        if (s.action != metric) continue;
        d.push_back(SampleMs(s));
        t.push_back(s.authored_ticks);
        shaped = shaped && s.has_shape;
        for (int i = 0; i < 3; ++i) k[i].push_back(s.shape[i]);
    }
    count = unsigned(d.size());
    ms = MedianOf(d);
    range = d.empty() ? 0 : *std::max_element(d.begin(), d.end()) - *std::min_element(d.begin(), d.end());
    ticks = MedianOf(t);
    shaped = shaped && count;
    for (int i = 0; i < 3; ++i) shape[i] = MedianOf(k[i]);
}

CfbTimingComparison CompareUi(const std::vector<CfbActionSample>& original, const std::vector<CfbActionSample>& current,
                              uint32_t metric) {
    CfbTimingComparison c{};
    bool a = false, b = false;
    MeasureUi(original, metric, c.original_ms, c.original_range_ms, c.original_ticks, c.original_count,
              c.original_shape, a);
    MeasureUi(current, metric, c.current_ms, c.current_range_ms, c.current_ticks, c.current_count, c.current_shape, b);
    c.shaped = a && b;
    return c;
}

struct PadRun {
    std::vector<double> delays, intervals;
    bool devices_ok = true, duplicates_ignored = false;
};

// The direction bits as the pad layer attributes them to one device.
uint32_t SourceBits(int device, uint32_t bits) {
    return bits << (device == CFB_UI_INPUT_KEYBOARD ? CFB_PAD_SOURCE_KEYBOARD
                    : device == CFB_UI_INPUT_STICK ? CFB_PAD_SOURCE_STICK : CFB_PAD_SOURCE_DPAD);
}

void PutUi64(uint64_t at, uint64_t v) { PutUi(at, &v, 8); }

// The game's task list holding these tasks and their user objects.
constexpr uint64_t kUiTasks = 0x20000, kUiOptionsMenu = 0x21000, kUiPauseMenu = 0x22000;
void PutTasks(const std::vector<std::pair<const char*, uint64_t>>& tasks) {
    PutUi64(kUiBase + 0xb3ce08, kUiTasks);
    PutUi64(kUiTasks + 0x18, tasks.empty() ? 0 : kUiTasks + 0x100);
    for (size_t i = 0; i < tasks.size(); ++i) {
        const uint64_t node = kUiTasks + 0x100 + 0x100 * i, holder = node + 0x40, task = node + 0x80;
        PutUi64(node + 0x18, holder);
        PutUi64(node + 0x30, i + 1 < tasks.size() ? node + 0x100 : 0);
        PutUi64(holder + 8, task);
        PutUi64(task + 0x10, tasks[i].second);
        char name[32] = {};
        std::strncpy(name, tasks[i].first, sizeof(name) - 1);
        PutUi(task + 0x18, name, sizeof(name));
    }
}

// The options menu shown and idle, on row `row` of its five-row category.
void PutOptions(int row) {
    PutUi32(kUiOptionsMenu + 0x8, 3);
    PutUi32(kUiOptionsMenu + 0xc, 4);
    PutUi32(kUiOptionsMenu + 0x10, uint32_t(row));
}

// Four presses of down held for 30 ticks: the game's combined state as each update leaves it, observed twice a frame.
PadRun RunPad(int hz, int device, int first) {
    StartUi(false);
    g_ui_sources = SourceBits(device, 0x40);
    PutUi32(kUiBase + 0xd45738, device == CFB_UI_INPUT_STICK ? 0 : 0x40);
    const uint64_t state = kUiBase + 0xb54b40;
    uint64_t updates = 0;
    for (int frame = 0; frame < 4 * 40 * hz / 30; ++frame) {
        g_ui_now = 5000000000ull + uint64_t(frame) * 1000000000ull / uint64_t(hz);
        PutUi32(kUiFramework + 0xc, uint32_t(frame + 1));
        const uint64_t due = uint64_t(frame) * 30 / uint64_t(hz) + 1;
        uint32_t edge = 0, repeat = 0, held = 0;
        bool updated = false;
        for (; updates < due; ++updates) {
            const int k = int(updates % 40);
            held = k < 30 ? 0x40 : 0;
            edge = k == 0 ? 0x40 : 0;
            repeat = k < 30 && (k == 0 || k == first || (k > first && (k - first) % 3 == 0)) ? 0x40 : 0;
            updated = true;
        }
        if (!updated) {
            const int k = int((updates - 1) % 40);
            held = k < 30 ? 0x40 : 0;
        }
        PutUi32(state + 0x00, device == CFB_UI_INPUT_STICK ? 0 : held);
        PutUi32(state + 0x10, held);
        PutUi32(state + 0x14, edge);
        PutUi32(state + 0x18, repeat);
        cfb_interface_observed(0, CFB_UI_PAD, 0);
        cfb_interface_observed(0, CFB_UI_PAD, 0);
    }
    PadRun run;
    for (const auto& s : g_ui_samples) {
        (s.action == CFB_UI_METRIC_PAD_DELAY ? run.delays : run.intervals).push_back(SampleMs(s));
        run.devices_ok = run.devices_ok && s.variant == uint32_t(device) &&
                         s.behavior == CFB_TIMING_INPUT_REPEAT_BEHAVIOR && s.condition == CFB_UI_SCHEMA_REVISED;
    }
    run.duplicates_ignored = run.delays.size() == 4 && g_ui_rejected == 0;
    return run;
}

CfbTimingComparison ComparePad(const std::vector<double>& original, const std::vector<double>& current) {
    CfbTimingComparison c{};
    c.original_ms = MedianOf(original);
    c.current_ms = MedianOf(current);
    c.original_count = unsigned(original.size());
    c.current_count = unsigned(current.size());
    if (!original.empty())
        c.original_range_ms = *std::max_element(original.begin(), original.end()) -
                              *std::min_element(original.begin(), original.end());
    if (!current.empty())
        c.current_range_ms = *std::max_element(current.begin(), current.end()) -
                             *std::min_element(current.begin(), current.end());
    c.original_ticks = c.current_ticks = 7;
    return c;
}

// The metric the probe gives a tween committed from the call site behind `caller`.
uint32_t TweenMetric(uint64_t caller) {
    StartUi(false);
    PutUi32(kUiTween, 3);
    PutUiF(kUiTween + 8, 12.0f);
    for (int k = 0; k <= 12; ++k) {
        g_ui_now += 33333333ull;
        PutUiF(kUiTween + 4, float(k) / 12.0f);
        cfb_interface_observed(kUiTween, CFB_UI_TWEEN, caller);
    }
    return g_ui_samples.size() == 1 ? g_ui_samples[0].action : 0;
}

// A catalog entry by name, and what the session showed of it.
size_t EntryNamed(const char* name) {
    size_t count = 0;
    const CfbNamedTiming* catalog = cfb_interface_catalog(&count);
    for (size_t i = 0; i < count; ++i)
        if (std::string(catalog[i].name) == name) return i;
    return count;
}
CfbNamedActivity ActivityOf(const char* name) {
    CfbNamedActivity a{};
    cfb_interface_probe_activity(EntryNamed(name), &a);
    return a;
}

// The number after `label` in the periodic line that starts with `line`; -1 without one.
long ReportNumber(const std::string& report, const std::string& line, const std::string& label) {
    const size_t at = report.find("Interface telemetry | " + line);
    if (at == std::string::npos) return -1;
    const size_t end = report.find('\n', at), found = report.find(label, at);
    return found == std::string::npos || found > end ? -1 : std::atol(report.c_str() + found + label.size());
}

struct Press {
    int held = 30;         // ticks the direction stays down
    int gap = 10;          // ticks released after it; 0: the next press replaces it
    int first = 7;         // the update of the first repeat after the press
    uint32_t bits = 0x40;  // the direction
};
struct PressRun {
    CfbNamedActivity delay{}, interval{}, stick{};
    std::string report;
    std::vector<CfbActionSample> samples;
};

// The pad module as the game runs it: the observer at the module's entry sees what the previous frame's run left,
// the frame's update (if any) produces the press and its repeats, and the menu plays the cursor sound for each step
// 1 ms later in the same frame. Between ticks the module runs without producing a step.
PressRun RunPresses(int hz, int device, const std::vector<Press>& presses, bool sounds = true, int passes = 1,
                    bool moves = true) {
    struct Update {
        uint32_t held, edge, repeat;
    };
    std::vector<Update> timeline;
    for (const Press& press : presses) {
        for (int k = 0; k < press.held; ++k) {
            const bool repeat = k == 0 || k == press.first || (k > press.first && (k - press.first) % 3 == 0);
            timeline.push_back({press.bits, k == 0 ? press.bits : 0u, repeat ? press.bits : 0u});
        }
        for (int k = 0; k < press.gap; ++k) timeline.push_back({0, 0, 0});
    }
    for (int k = 0; k < 10; ++k) timeline.push_back({0, 0, 0});
    StartUi(hz != 30);
    PutTasks({{"ConfigMenuFB", kUiOptionsMenu}});
    int row = 0;
    PutOptions(row);
    const uint64_t state = kUiBase + 0xb54b40;
    size_t updates = 0;
    const int frames = int(timeline.size()) * hz / 30;
    for (int frame = 0; frame < frames; ++frame) {
        g_ui_now = 5000000000ull + uint64_t(frame) * 1000000000ull / uint64_t(hz);
        g_ui_ticks = uint64_t(frame) * 30 / uint64_t(hz) + 1;
        PutUi32(kUiFramework + 0xc, uint32_t(frame + 1));
        for (int pass = 0; pass < passes; ++pass) cfb_interface_observed(0, CFB_UI_PAD, 0);
        const size_t due = std::min(timeline.size(), size_t(uint64_t(frame) * 30 / uint64_t(hz) + 1));
        uint32_t edge = 0, repeat = 0;
        for (; updates < due; ++updates) {
            const Update& u = timeline[updates];
            PutUi32(state + 0x00, device == CFB_UI_INPUT_STICK ? 0 : u.held);
            PutUi32(state + 0x10, u.held);
            g_ui_sources = SourceBits(device, u.held);
            edge = u.edge;
            repeat = u.repeat;
        }
        PutUi32(state + 0x14, edge);
        PutUi32(state + 0x18, repeat);
        if (moves && repeat) PutOptions(row = (row + (repeat == 0x40 ? 1 : 4)) % 5);
        if (sounds && repeat) {
            g_ui_now += 1000000;
            cfb_interface_observed(CFB_UI_SOUND_CURSOR, CFB_UI_SOUND, kUiBase + 0x1234);
        }
    }
    PressRun run;
    const char* const names[CFB_UI_INPUTS][2] = {{"D-pad initial repeat", "D-pad repeat interval"},
                                                 {"Analog stick initial repeat", "Analog stick repeat interval"},
                                                 {"Keyboard initial repeat", "Keyboard repeat interval"}};
    run.delay = ActivityOf(names[device][0]);
    run.interval = ActivityOf(names[device][1]);
    run.stick = ActivityOf("Analog stick initial repeat");
    run.samples = g_ui_samples;
    static char report[16384];
    cfb_interface_probe_report(10.0, report, sizeof(report));
    run.report = report;
    return run;
}

// Each telemetry status the menu input entries report, from the presses that produce it, at one rate.
void TestPressStatuses(int hz) {
    const auto starts = [](const CfbNamedActivity& a, const std::string& text) {
        return std::string(a.detail).rfind(text, 0) == 0;
    };
    // Short presses only: nothing could repeat.
    const PressRun taps = RunPresses(hz, CFB_UI_INPUT_STICK, {{5, 10}, {5, 10}, {4, 10}});
    CHECK(taps.delay.state == CFB_ACTIVITY_INSUFFICIENT && taps.interval.state == CFB_ACTIVITY_INSUFFICIENT &&
          starts(taps.delay, "3 short presses, 0 held presses eligible for repeat") &&
          Has(taps.delay.detail, "cursor moves 3 (input to move 1.0 ms average") && taps.samples.empty());
    // Held presses with the original's repeats: observed, every step a cursor move, samples of the revised schema.
    const PressRun held = RunPresses(hz, CFB_UI_INPUT_STICK, {{30, 10}, {30, 10}});
    unsigned delays = 0, intervals = 0;
    bool revised = true;
    for (const auto& sample : held.samples) {
        delays += sample.action == CFB_UI_METRIC_PAD_DELAY;
        intervals += sample.action == CFB_UI_METRIC_PAD_INTERVAL;
        revised = revised && sample.condition == CFB_UI_SCHEMA_REVISED && sample.variant == CFB_UI_INPUT_STICK;
    }
    CHECK(held.delay.state == CFB_ACTIVITY_OBSERVED && held.interval.state == CFB_ACTIVITY_OBSERVED &&
          starts(held.delay, "0 short presses, 2 held presses eligible for repeat") &&
          Has(held.delay.detail, "repeats 16 (") && Has(held.delay.detail, "cursor moves 18 (input to move") &&
          !Has(held.delay.detail, "MISSED") && !Has(held.delay.detail, "PREMATURE"));
    CHECK(delays == 2 && intervals == 14 && revised);
    CHECK(ReportNumber(held.report, "Menu navigation", "presses ") == 2 &&
          ReportNumber(held.report, "Menu navigation", "cursor moves ") == 18 &&
          ReportNumber(held.report, "Menu navigation", "extra pad passes ") == 0);
    // Held long enough without the game repeating: a missed repeat, the device's defect.
    const PressRun missed = RunPresses(hz, CFB_UI_INPUT_DPAD, {{30, 10, 1000}});
    CHECK(missed.delay.state == CFB_ACTIVITY_DEFECT && Has(missed.delay.detail, "MISSED 1") &&
          missed.interval.state != CFB_ACTIVITY_DEFECT);
    // The first repeat after 3 updates: premature.
    const PressRun early = RunPresses(hz, CFB_UI_INPUT_KEYBOARD, {{30, 10, 3}});
    CHECK(early.delay.state == CFB_ACTIVITY_DEFECT && Has(early.delay.detail, "PREMATURE 1"));
    // Another direction pressed before the first is released: a direction change ends the first press.
    const PressRun turn = RunPresses(hz, CFB_UI_INPUT_DPAD, {{10, 0, 7, 0x40}, {30, 10, 7, 0x10}});
    CHECK(Has(turn.delay.detail, "presses 2") && Has(turn.delay.detail, "direction changes 1") &&
          turn.delay.state == CFB_ACTIVITY_OBSERVED);
    // The observer reached twice a frame: one press, the extra pass counted.
    const PressRun twice = RunPresses(hz, CFB_UI_INPUT_DPAD, {{30, 10}}, true, 2);
    CHECK(Has(twice.delay.detail, "presses 1,") && ReportNumber(twice.report, "Menu navigation", "extra pad passes ") > 0);
    // Steps with neither sound nor a changed selection: no cursor moved, and nothing explains why.
    const PressRun silent = RunPresses(hz, CFB_UI_INPUT_DPAD, {{30, 10}}, false, 1, false);
    CHECK(Has(silent.delay.detail, "cursor moves 0") &&
          Has(silent.delay.detail, "9 steps without a cursor move (0 legitimately blocked, 9 unexplained)"));
    // The cursor sound alone is no move.
    const PressRun noise = RunPresses(hz, CFB_UI_INPUT_DPAD, {{30, 10}}, true, 1, false);
    CfbMenuCounters counted{};
    cfb_menu_probe_totals(CFB_UI_INPUT_DPAD, &counted);
    CHECK(Has(noise.delay.detail, "cursor moves 0") && counted.sound_only == 9 && counted.moves == 0);
    // A changed selection without its sound is a move.
    const PressRun mute = RunPresses(hz, CFB_UI_INPUT_DPAD, {{30, 10}}, false);
    cfb_menu_probe_totals(CFB_UI_INPUT_DPAD, &counted);
    CHECK(Has(mute.delay.detail, "cursor moves 9") && counted.silent == 9 && counted.repeat_moves == 8);
    // No stick navigation while the D-pad moved the cursor.
    CHECK(held.stick.state == CFB_ACTIVITY_OBSERVED && silent.stick.state == CFB_ACTIVITY_NONE &&
          starts(silent.stick, "no analog stick navigation this session"));
    // The pad states unreadable: an instrumentation failure, not an absence of input.
    StartUi(hz != 30);
    g_ui_memory.resize(0x8000);
    for (uint32_t frame = 1; frame <= 4; ++frame) {
        PutUi32(kUiFramework + 0xc, frame);
        g_ui_now += 1000000000ull / unsigned(hz);
        cfb_interface_observed(0, CFB_UI_PAD, 0);
    }
    const CfbNamedActivity broken = ActivityOf("Analog stick initial repeat");
    CHECK(broken.state == CFB_ACTIVITY_INVALID && Has(broken.detail, "4 unreadable pad states"));
}

// Only dialog type 0x30 closes itself, counting to 300; another type leaves the field unused (the sentinel 0x55555580
// of the sessions, or anything else), which is no sample and no drawn step.
void TestDialogAutoClose() {
    StartUi(false);
    PutUi32(kUiDialog + 0x174, 0x55555580u);
    for (uint32_t frame = 1; frame <= 40; ++frame) {
        g_ui_now += 33333333ull;
        PutUi32(kUiFramework + 0xc, frame);
        PutUi32(kUiDialog + 0xe8, frame);
        cfb_interface_observed(kUiDialog, CFB_UI_DIALOG, 0);
    }
    static char report[16384];
    cfb_interface_probe_report(10.0, report, sizeof(report));
    const CfbNamedActivity sentinel = ActivityOf("Dialog automatic close");
    CHECK(sentinel.state == CFB_ACTIVITY_NONE && Has(sentinel.detail, "40 dialog updates without one") &&
          !Has(report, "Dialog automatic close") && Has(report, "Dialog input acceptance"));
    for (const uint32_t type : {4u, 0x30u}) {
        StartUi(false);
        PutUi32(kUiDialog + 0xc, type);
        for (uint32_t frame = 1; frame <= 302; ++frame) {
            g_ui_now += 33333333ull;
            PutUi32(kUiFramework + 0xc, frame);
            PutUi32(kUiDialog + 0x174, std::min(frame, 300u));
            cfb_interface_observed(kUiDialog, CFB_UI_DIALOG, 0);
        }
        unsigned closes = 0;
        for (const auto& sample : g_ui_samples)
            closes += sample.action == CFB_UI_METRIC_DIALOG_AUTO_CLOSE && sample.condition == CFB_UI_SCHEMA_REVISED &&
                      sample.variant == type && sample.authored_ticks == 299;
        const CfbActivityState state = ActivityOf("Dialog automatic close").state;
        CHECK(type == 0x30 ? closes == 1 && state == CFB_ACTIVITY_OBSERVED
                           : closes == 0 && state == CFB_ACTIVITY_NONE);
    }
}

// A slide the game stalls while updating it keeps the stall, so it reads slow; one the game leaves (not updated) loses
// only that time; one left for most of its length is no sample.
void TestSlideHeld() {
    StartUi(true);
    uint32_t frame = 1;
    auto show = [&](uint32_t state, float offset) {
        g_ui_now += 33333333ull;
        ++g_ui_ticks;
        PutUi32(kUiFramework + 0xc, frame++);
        PutUi32(kUiPanel + 0x1c, state);
        PutUiF(kUiPanel + 0x38, offset);
        cfb_interface_observed(kUiPanel, CFB_UI_AUTOPLAY, 0);
    };
    auto away = [&](int ticks) {
        g_ui_now += 33333333ull * uint64_t(ticks);
        g_ui_ticks += uint64_t(ticks);
        frame += uint32_t(ticks);
    };
    auto slides = [&](uint32_t ticks) {
        std::vector<double> ms;
        for (const auto& sample : g_ui_samples)
            if (sample.action == CFB_UI_METRIC_AUTOPLAY_SLIDE_IN && sample.authored_ticks == ticks)
                ms.push_back(SampleMs(sample));
        return ms;
    };
    for (int k = 0; k < 15; ++k) show(1, -400.0f + 32.0f * float(k < 3 ? k : k < 5 ? 2 : k - 2));
    show(2, 0.0f);
    const std::vector<double> stalled = slides(15);
    CHECK(stalled.size() == 1 && std::fabs(stalled[0] - 15000.0 / 30.0) < 1.0);
    CfbTimingComparison c{};
    c.original_ms = 13000.0 / 30.0;
    c.current_ms = stalled.empty() ? 0 : stalled[0];
    c.original_count = c.current_count = 3;
    c.original_ticks = 13;
    c.current_ticks = 15;
    CHECK(cfb_validation_classify_named(&c, CFB_NAMED_DURATION) == CFB_VALIDATION_SLOW);
    for (int k = 0; k < 7; ++k) show(1, -400.0f + 32.0f * float(k));
    away(2);
    for (int k = 7; k < 13; ++k) show(1, -400.0f + 32.0f * float(k));
    show(2, 0.0f);
    const std::vector<double> resumed = slides(13);
    CHECK(resumed.size() == 1 && std::fabs(resumed[0] - 13000.0 / 30.0) < 1.0 && g_ui_rejected == 0);
    show(1, -400.0f);
    show(1, -368.0f);
    away(5);
    show(2, 0.0f);
    const CfbNamedActivity slide = ActivityOf("Autoplay panel slide in");
    CHECK(g_ui_rejected == 1 && slide.state == CFB_ACTIVITY_OBSERVED &&
          Has(slide.detail, "started 3, completed 2, left by the game for most of it 1, suspended ticks excluded 7, "
                            "frozen ticks kept 2"));
}

// The pad module and a menu at `hz`: each 30 Hz update is produced in its first frame, which the menu answers in.
struct MenuDriver {
    int hz;
    uint64_t frame = 0, tick = 0;
    const char* title = nullptr; // the title menu's token while its routine runs
    uint32_t table = 0x83b000;
    int rows = 4, row = 0;
    bool every_frame = false; // the action runs on each of the update's frames, not only its first

    explicit MenuDriver(int rate) : hz(rate) {
        StartUi(rate != 30);
        PutTasks({});
    }

    template <typename Action>
    void Tick(uint32_t held, uint32_t edge, uint32_t repeat, uint32_t sources, Action&& action) {
        bool first = true;
        for (; frame * 30 / uint64_t(hz) == tick; ++frame, first = false) {
            g_ui_now = 5000000000ull + frame * 1000000000ull / uint64_t(hz);
            g_ui_ticks = tick + 1;
            PutUi32(kUiFramework + 0xc, uint32_t(frame + 1));
            cfb_interface_observed(0, CFB_UI_PAD, 0);
            PutUi32(kUiBase + 0xb54b40 + 0x00, sources >> CFB_PAD_SOURCE_STICK & held ? 0 : held);
            PutUi32(kUiBase + 0xb54b40 + 0x10, held);
            PutUi32(kUiBase + 0xb54b40 + 0x14, first ? edge : 0);
            PutUi32(kUiBase + 0xb54b40 + 0x18, first ? repeat : 0);
            g_ui_sources = sources;
            if (first || every_frame) action();
            if (title) cfb_interface_title_menu(title, table, rows, row);
        }
        ++tick;
    }
    void Idle(int ticks = 5) {
        for (int i = 0; i < ticks; ++i) Tick(0, 0, 0, 0, [] {});
    }
    // One direction step of the D-pad (a fresh press, or a held repeat) and what the menu does with it.
    template <typename Action>
    void Step(uint32_t bit, bool repeat, Action&& action) {
        Tick(bit, repeat ? 0 : bit, bit, bit, action);
        Idle(4);
    }
    // A confirm or cancel press, then the screen changing 8 updates later.
    template <typename Action>
    void Leave(uint32_t button, Action&& change) {
        Tick(button, button, 0, 0, [] {});
        Idle(7);
        Tick(0, 0, 0, 0, change);
        Idle(8);
    }
};

CfbMenuCounters DpadCounters() {
    CfbMenuCounters n{};
    cfb_menu_probe_totals(CFB_UI_INPUT_DPAD, &n);
    return n;
}

std::string MenuReport() {
    static char report[16384];
    cfb_interface_probe_navigation(report, sizeof(report));
    return report;
}

// Offline screen identification, the selection's answer to each kind of step and the changes of screen, at `hz`.
void TestMenuNavigation(int hz) {
    constexpr uint32_t kUp = 0x10, kDown = 0x40;
    // The title routine's menu, its own rules: a press wraps, a held repeat stops at the ends.
    MenuDriver d(hz);
    d.title = "main_menu";
    d.Idle();
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_MAIN_MENU);
    const auto sound = [] { cfb_interface_observed(CFB_UI_SOUND_CURSOR, CFB_UI_SOUND, kUiBase + 0x1234); };
    d.Step(kDown, false, [&] { d.row = 1; sound(); });
    d.Step(kUp, false, [&] { d.row = 0; sound(); });
    d.Step(kUp, true, [] {});                             // held at the first row: blocked
    d.Step(kUp, false, [&] { d.row = 3; sound(); });      // pressed there: wraps
    d.Step(kDown, true, [] {});                           // held at the last row: blocked
    d.Step(kDown, false, [&] { d.row = 0; sound(); });    // wraps
    CfbMenuCounters n = DpadCounters();
    CHECK(n.steps == 6 && n.repeats == 2 && n.moves == 4 && n.wrapped == 2 && n.limit == 2 && n.repeat_blocked == 2 &&
          n.unexplained == 0 && n.doubled + n.opposite + n.jumped == 0);
    // Defects: the wrong way, two rows at once and two moves for one step.
    d.Step(kDown, false, [&] { d.row = 3; sound(); }); // from 0: neither one row down nor a wrap
    n = DpadCounters();
    CHECK(n.jumped == 1);
    d.row = 2;
    d.Idle();
    d.Step(kDown, false, [&] { d.row = 1; sound(); });
    n = DpadCounters();
    CHECK(n.opposite == 1);
    d.Tick(kDown, kDown, kDown, kDown, [&] { d.row = 2; });
    d.Tick(0, 0, 0, 0, [&] { d.row = 3; });
    d.Idle();
    n = DpadCounters();
    CHECK(n.doubled == 1 && ActivityOf("D-pad initial repeat").state == CFB_ACTIVITY_DEFECT);
    CHECK(Has(MenuReport(), "[main_menu] D-pad: steps 9 (repeats 2)"));

    // Options are a ring over the shown rows, on a repeat too: two rows at once is a jump; a busy menu moves nothing.
    MenuDriver o(hz);
    PutOptions(3);
    PutTasks({{"ConfigMenuFB", kUiOptionsMenu}});
    o.Idle();
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_OPTIONS);
    o.Step(kDown, false, [] { PutOptions(4); });
    o.Step(kDown, true, [] { PutOptions(0); });
    o.Step(kUp, true, [] { PutOptions(4); });
    o.Step(0x80, false, [] {}); // left changes a value, not the selection
    PutUi32(kUiOptionsMenu + 0xc, 2);
    o.Step(kDown, false, [] {});
    n = DpadCounters();
    CHECK(n.wrapped == 2 && n.moves == 3 && n.sideways == 1 && n.menu_state == 1 && n.unexplained == 0 &&
          n.skipped == 0 && n.doubled + n.opposite + n.jumped == 0);
    // The report names the submenu and the latest change of selection.
    CHECK(Has(MenuReport(), "latest selection 0 -> 4, changes 3"));
    PutOptions(0);
    o.Idle();
    o.Step(kDown, false, [] { PutOptions(2); });
    o.Step(kDown, true, [] {});
    n = DpadCounters();
    CHECK(n.jumped == 1 && n.unexplained == 1 && n.limit == 0);
    // A hidden record shortens the ring; the rows unreadable, a block is not judged.
    g_ui_rows[8 * 0x14 + 0xc] = 2;
    PutOptions(3);
    o.Idle();
    o.Step(kDown, true, [] { PutOptions(0); });
    n = DpadCounters();
    CHECK(n.wrapped == 3 && n.jumped == 1);
    g_ui_rows.clear();
    o.Idle();
    o.Step(kDown, false, [] {});
    n = DpadCounters();
    CHECK(n.unverified == 1 && n.unexplained == 1 && n.limit == 0);

    // The pause menu counts only while its state shows it; its held repeat stops at the first row.
    MenuDriver p(hz);
    PutTasks({{"PauseMenu", kUiPauseMenu}});
    p.Idle();
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_UNKNOWN);
    PutUi8(kUiPauseMenu + 0x34c, 3);
    PutUi8(kUiPauseMenu + 0x34d, 1);
    p.Idle();
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_PAUSE);
    p.Step(kUp, true, [] {});
    p.Step(kDown, false, [] { PutUi8(kUiPauseMenu + 0x18, 1); });
    n = DpadCounters();
    CHECK(n.limit == 1 && n.moves == 1 && n.unexplained == 0);
    // Five rows without the game's flag 0x202: a held direction stopped on the fourth is a defect, not a limit.
    constexpr uint64_t kUiFlags = 0x25000;
    PutUi64(kUiBase + 0xb3cce8, kUiFlags);
    PutUi8(kUiPauseMenu + 0x18, 3);
    p.Idle();
    p.Step(kDown, true, [] {});
    n = DpadCounters();
    CHECK(n.unexplained == 1 && n.limit == 1 && n.unverified == 0 && n.repeat_blocked == 1);
    PutUi32(kUiFlags + 0x9858, 4); // four rows: the fourth is the last
    p.Idle();
    p.Step(kDown, true, [] {});
    n = DpadCounters();
    CHECK(n.limit == 2 && n.unexplained == 1 && n.repeat_blocked == 2);
    PutUi8(kUiPauseMenu + 0x11, 1); // the mode byte keeps five rows whatever the flag says
    p.Idle();
    p.Step(kDown, true, [] {});
    n = DpadCounters();
    CHECK(n.limit == 2 && n.unexplained == 2);
    PutUi8(kUiPauseMenu + 0x11, 0);
    PutUi64(kUiBase + 0xb3cce8, 0); // the flag unreadable: the fourth row may or may not be the last
    p.Idle();
    p.Step(kDown, true, [] {});
    n = DpadCounters();
    CHECK(n.unverified == 1 && n.limit == 2 && n.unexplained == 2 && n.repeat_blocked == 2);
    // A later state: two choices, moved by a press only.
    PutUi8(kUiPauseMenu + 0x340, 1);
    p.Idle();
    p.Step(kDown, false, [] { PutUi32(kUiPauseMenu + 0x344, 1); });
    p.Step(kDown, false, [] {});
    p.Step(kDown, true, [] {});
    n = DpadCounters();
    CHECK(n.moves == 2 && n.limit == 3 && n.sideways == 1 && n.unexplained == 2);

    // A list box: a ring on the D-pad's repeat word, which the stick does not reach.
    constexpr uint64_t kUiList = 0x23000, kUiWidget = 0x23100, kUiItems = 0x23200;
    const auto list = [](int index) { PutUi32(kUiWidget + 0x28, uint32_t(index)); };
    const auto build = [&] {
        PutUi32(kUiList + 0x8, 1);
        PutUi64(kUiList + 0x18, kUiWidget);
        PutUi8(kUiWidget + 0x10, 1);
        PutUi32(kUiWidget + 0x58, 3);
        PutUi64(kUiWidget + 0x48, kUiItems);
        for (uint64_t i = 0; i < 3; ++i) {
            const uint64_t node = kUiItems + 0x40 * i;
            PutUi64(node + 0x18, node + 0x20);
            PutUi32(node + 0x2c, 1);
            PutUi64(node + 0x30, i < 2 ? node + 0x40 : 0);
        }
    };
    MenuDriver l(hz);
    build();
    PutTasks({{"Default List Box", kUiList}});
    l.Idle();
    l.Step(kUp, true, [&] { list(2); });
    l.Step(kDown, false, [&] { list(0); });
    l.Step(kDown, false, [] {});
    PutUi8(kUiList + 0xc, 4); // input disabled
    l.Step(kDown, false, [] {});
    PutUi8(kUiList + 0xc, 0);
    l.Tick(kDown, kDown, kDown, SourceBits(CFB_UI_INPUT_STICK, kDown), [] {});
    l.Idle();
    n = DpadCounters();
    CfbMenuCounters stick{};
    cfb_menu_probe_totals(CFB_UI_INPUT_STICK, &stick);
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_LIST_BOX && n.moves == 2 && n.wrapped == 2 && n.unexplained == 1 &&
          n.menu_state == 1 && stick.steps == 1 && stick.sideways == 1 && stick.unexplained == 0);
    // A Yes/No list passes over a disabled item; with one enabled item a block is its limit.
    MenuDriver y(hz);
    build();
    PutUi8(kUiList + 0x46, 1);
    PutUi32(kUiItems + 0x40 + 0x2c, 0);
    PutTasks({{"Yes/No List Box", kUiList}, {"ConfigMenuFB", kUiOptionsMenu}});
    y.Idle();
    y.Step(kDown, false, [&] { list(2); });
    PutUi32(kUiItems + 0x80 + 0x2c, 0);
    list(0);
    y.Idle();
    y.Step(kDown, false, [] {});
    n = DpadCounters();
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_YES_NO && n.moves == 1 && n.skipped == 1 && n.limit == 1 &&
          n.unexplained == 0);

    // Save/load: twenty slots, five shown; a held repeat stops at the ends, a press wraps, left and right page.
    constexpr uint64_t kUiSave = 0x26000;
    const auto slot = [](int scroll, int row) {
        PutUi8(kUiSave + 0xb74, uint8_t(scroll));
        PutUi8(kUiSave + 0xa0c, uint8_t(row));
    };
    MenuDriver sv(hz);
    PutUi64(kUiSave, kUiBase + 0x83a730);
    PutUi8(kUiSave + 0x10, 7);
    PutUi8(kUiSave + 0x11, 1);
    PutTasks({{"SaveLoadMenu", kUiSave}});
    sv.Idle();
    sv.Step(kUp, true, [] {});
    sv.Step(kDown, false, [&] { slot(0, 1); });
    slot(15, 4);
    sv.Idle();
    sv.Step(kDown, true, [] {});
    sv.Step(kDown, false, [&] { slot(0, 0); });
    sv.Step(0x20, false, [&] { slot(5, 0); });
    PutUi8(kUiSave + 0x618, 1); // a row animating
    sv.Step(kDown, false, [] {});
    PutUi8(kUiSave + 0x618, 0);
    PutUi8(kUiSave + 0x11, 2); // a state not proven to take input
    sv.Step(kDown, false, [] {});
    n = DpadCounters();
    CHECK(n.moves == 3 && n.wrapped == 1 && n.paged == 1 && n.limit == 2 && n.menu_state == 1 && n.unverified == 1 &&
          n.unexplained == 0 && n.doubled + n.opposite + n.jumped == 0);

    // The ranking's name entry: up raises the initial round the alphabet, left and right change the initial; held, it
    // changes once a 30 Hz update.
    constexpr uint64_t kUiRank = 0x28000, kUiTables = 0x29000;
    static int letter;
    const auto initial = [](int value) { PutUi8(kUiRank + 0x44, uint8_t(letter = value)); };
    MenuDriver r(hz);
    PutUi64(kUiBase + 0xb5e0f8, kUiTables);
    PutUi64(kUiTables + 0x420, kUiTables + 0x500);
    PutUi64(kUiTables + 0x570, kUiTables + 0x600);
    PutUi32(kUiTables + 0x620, 27); // 26 letters
    PutUi32(kUiRank + 0x1c, 6);
    letter = 0;
    PutTasks({{"rpzl_ranking", kUiRank}});
    r.Idle();
    r.Step(kUp, false, [&] { initial(1); });
    r.Step(kDown, false, [&] { initial(0); });
    r.Step(kDown, false, [&] { initial(25); });
    PutUi8(kUiRank + 0x38, 2);
    for (int i = 0; i < 6; ++i) r.Tick(0, 0, 0, 0, [&] { initial(letter - 1); });
    r.Idle();
    n = DpadCounters();
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_RANKING && n.moves == 3 && n.wrapped == 1 && n.held_moves == 6 &&
          n.doubled == 0 && n.unexplained == 0);
    r.every_frame = true; // as the uncorrected game at a high rate
    for (int i = 0; i < 2; ++i) r.Tick(0, 0, 0, 0, [&] { initial(letter - 1); });
    r.every_frame = false;
    r.Idle();
    n = DpadCounters();
    CHECK(hz == 30 ? n.doubled == 0 : n.doubled > 0);
    PutUi8(kUiRank + 0x38, 0);
    r.Idle();
    r.Step(0x20, false, [] { PutUi8(kUiRank + 0x48, 4); });
    r.Step(kUp, false, [] {});
    PutUi8(kUiRank + 0x48, 0);
    PutUi32(kUiRank + 0x1c, 7);
    r.Idle();
    r.Step(kUp, false, [] {});
    n = DpadCounters();
    CHECK(n.sideways == 2 && n.menu_state == 1 && n.unexplained == 0 && n.unverified == 0);

    // A generic cursor that may not wrap on a held repeat, and a selection nothing can read.
    MenuDriver g(hz);
    const uint32_t component[11] = {3, 0, 2, 0, 0, 0, 3, kDown, kUp, 0, 0};
    PutUi(kUiPauseMenu + 4, component, sizeof(component));
    PutTasks({{"rpzl_menu", kUiPauseMenu}});
    g.Idle();
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_PUZZLE_MENU);
    g.Step(kDown, true, [] {});
    g.Step(kDown, false, [] { PutUi32(kUiPauseMenu + 4 + 8, 0); });
    n = DpadCounters();
    CHECK(n.limit == 1 && n.wrapped == 1 && n.unobserved == 0);
    PutTasks({{"SaveLoadMenu", kUiPauseMenu}});
    g.Idle();
    g.Step(kDown, false, sound);
    n = DpadCounters();
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_SAVE_LOAD && n.unobserved == 1 && n.unobserved_sounded == 1 &&
          n.moves == 1 && Has(MenuReport(), "selection not readable 1 (with cursor sound 1): movement UNVERIFIED"));

    // Changes of screen: timed from the press that caused them, each pair its own samples.
    MenuDriver t(hz);
    t.title = "main_menu";
    t.Idle();
    const auto open = [&] {
        t.title = nullptr;
        PutOptions(0);
        PutTasks({{"ConfigMenuFB", kUiOptionsMenu}});
    };
    const auto close = [&] {
        t.title = "main_menu";
        PutTasks({});
    };
    t.Leave(0x4000, open);
    t.Leave(0x2000, close);
    std::vector<CfbActionSample> screens;
    for (const auto& s : g_ui_samples)
        if (s.action == CFB_UI_METRIC_TRANSITION) screens.push_back(s);
    CHECK(screens.size() == 2);
    if (screens.size() == 2) {
        CHECK(screens[0].first.stage == CFB_SCREEN_MAIN_MENU && screens[0].first.floor == CFB_SCREEN_OPTIONS &&
              screens[1].first.stage == CFB_SCREEN_OPTIONS && screens[1].first.floor == CFB_SCREEN_MAIN_MENU);
        for (const auto& s : screens)
            CHECK(s.condition == CFB_UI_SCHEMA_SCREENS && s.behavior == CFB_TIMING_ANIMATION &&
                  s.authored_ticks == 8 && s.last.stage == s.first.stage && s.last.floor == s.first.floor &&
                  std::fabs(SampleMs(s) - 8000.0 / 30.0) < 1000.0 / hz + 0.5);
    }
    CHECK(Has(MenuReport(), "Transition main_menu -> options: 1 (timed from its press 1, through a load 0") &&
          Has(MenuReport(), "Transition options -> main_menu: 1 (timed from its press 1"));
    // A change without a press is listed, never timed; one through a load is no sample.
    g_ui_samples.clear();
    open();
    t.Idle(8);
    t.Leave(0x2000, [&] {
        PutTasks({});
        g_ui_activity = "loading";
    });
    t.title = "main_menu";
    g_ui_activity = nullptr;
    t.Idle(8);
    for (const auto& s : g_ui_samples) CHECK(s.action != CFB_UI_METRIC_TRANSITION);
    CHECK(Has(MenuReport(), "Transition main_menu -> options: 2 (timed from its press 1") &&
          Has(MenuReport(), "Transition options -> main_menu: 2 (timed from its press 2, through a load 1") &&
          Has(MenuReport(), "interrupted 0, automatic 1") && Has(MenuReport(), "last automatic ") &&
          Has(MenuReport(), "load to arrival "));

    // The online tracking's token names a screen with no task or title menu; gameplay counts no menu step.
    MenuDriver a(hz);
    g_ui_activity = "colosseum";
    a.Idle();
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_COLOSSEUM);
    PutTasks({{"pzl_panel", kUiPauseMenu}});
    a.Idle();
    a.Step(kDown, false, [] {});
    n = DpadCounters();
    CHECK(cfb_menu_probe_screen() == CFB_SCREEN_PUZZLE && n.steps == 0);
}

// A direction is a device's only when the pad's buttons and the physical source agree.
void TestDirectionSources() {
    struct Case {
        uint32_t buttons, sources;
        const char* entry;
    };
    constexpr uint32_t kDown = 0x40;
    for (const Case& c : {Case{kDown, kDown, "D-pad initial repeat"},
                          Case{0, kDown << CFB_PAD_SOURCE_STICK, "Analog stick initial repeat"},
                          Case{kDown, kDown << CFB_PAD_SOURCE_KEYBOARD, "Keyboard initial repeat"},
                          Case{0, kDown << CFB_PAD_SOURCE_KEYBOARD, "Keyboard initial repeat"},
                          Case{kDown, kDown << CFB_PAD_SOURCE_STICK, nullptr},
                          Case{0, kDown, nullptr}, Case{kDown, kDown << CFB_PAD_SOURCE_SCRIPT, nullptr}}) {
        StartUi(false);
        g_ui_sources = c.sources;
        for (uint32_t frame = 1; frame <= 3; ++frame) {
            g_ui_now += 33333333ull;
            PutUi32(kUiFramework + 0xc, frame);
            PutUi32(kUiBase + 0xb54b40 + 0x00, c.buttons);
            PutUi32(kUiBase + 0xb54b40 + 0x10, kDown);
            PutUi32(kUiBase + 0xb54b40 + 0x14, frame == 2 ? kDown : 0);
            cfb_interface_observed(0, CFB_UI_PAD, 0);
        }
        for (const char* name : {"D-pad initial repeat", "Analog stick initial repeat", "Keyboard initial repeat"})
            CHECK((ActivityOf(name).state != CFB_ACTIVITY_NONE) == (c.entry && std::string(c.entry) == name));
    }
}

constexpr uint64_t kWidgetTweenAt = 0x10300, kSineAt = 0x583b00, kWidgetCode = 0x590000;
using WidgetTweenFn = uint32_t(CFB_GUEST_ABI*)(uint8_t* tween);
using ObjectFn = uint32_t(CFB_GUEST_ABI*)(uint8_t* object);
using EntryFn = void(CFB_GUEST_ABI*)();

CFB_GUEST_ABI float GuestSine(float x) { return std::sin(x); }

// jmp qword [rip+0]
void PutFarJump(uint8_t* at, const void* target) {
    const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
    std::memcpy(at, jump, sizeof(jump));
    std::memcpy(at + sizeof(jump), &target, sizeof(target));
}

// push rbx; mov rbx, rdi; jmp `site`
ObjectFn PutObjectEntry(uint8_t* page, uint64_t at, uint64_t site) {
    return reinterpret_cast<ObjectFn>(page + PutEntry(page, at, Hex("53 48 89 fb"), site));
}

// mov eax, code; pop rbx; ret
void PutObjectExit(uint8_t* page, uint64_t at, uint8_t code) {
    const uint8_t stub[] = {0xb8, code, 0, 0, 0, 0x5b, 0xc3};
    std::memcpy(page + at, stub, sizeof(stub));
}

struct WidgetTween {
    alignas(16) uint8_t bytes[0x20] = {};
    void Start(uint8_t mode, uint16_t length, uint16_t delay, float from, float to) {
        const uint16_t frame = 0;
        bytes[0] = mode;
        std::memcpy(bytes + 2, &length, 2);
        std::memcpy(bytes + 4, &frame, 2);
        std::memcpy(bytes + 6, &delay, 2);
        const float inputs[4] = {from, mode == 3 ? to : -from, to, -to};
        std::memcpy(bytes + 8, inputs, sizeof(inputs));
    }
    uint16_t Frame() const { return uint16_t(bytes[4] | bytes[5] << 8); }
    float Output(int which) const {
        float value;
        std::memcpy(&value, bytes + 0x18 + 4 * which, 4);
        return value;
    }
};

void TestWidgetNative() {
    const std::vector<uint8_t> original = SupportedImage();
    const CfbTimingSites* sites = cfb_timing_sites(kBuild);
    uint8_t* pristine = AllocateCode(kImageSize);
    CHECK(pristine);
    if (!pristine) return;
    std::memcpy(pristine, original.data(), kImageSize);
    PutFarJump(pristine + kSineAt, reinterpret_cast<const void*>(&GuestSine));
    if (!MakeExecutable(pristine, kWidgetCode)) {
        CHECK(false);
        FreeCode(pristine, kImageSize);
        return;
    }
    const auto reference = reinterpret_cast<WidgetTweenFn>(pristine + kWidgetTweenAt);
    for (const int hz : {60, 90, 120, 144, 150, 165, 240, 61}) {
        const int before = g_failures;
        uint8_t* page = AllocateCode(kImageSize);
        uint8_t* thunks = AllocateRwx(CFB_TIMING_TICK_THUNK_BYTES);
        CHECK(page && thunks);
        if (!page || !thunks) break;
        std::memcpy(page, original.data(), kImageSize);
        char error[256] = "";
        const uint64_t thunk = uint64_t(uintptr_t(thunks)), constants = kImageSize - CFB_TIMING_CONSTANT_BYTES;
        float* cells = reinterpret_cast<float*>(page + constants + CFB_TIMING_RATE_BYTES);
        CfbPatchSet set{};
        const CfbTimingTarget target{hz, thunk, constants};
        CHECK(cfb_timing_build_thunks(thunks, thunk, page, sites, 0x1000, hz));
        // A page built away from where it runs, as the Unicorn exporter does, is the same bytes.
        std::vector<uint8_t> staged(CFB_TIMING_TICK_THUNK_BYTES);
        CHECK(cfb_timing_build_thunks(staged.data(), thunk, page, sites, 0x1000, hz));
        CHECK(std::memcmp(staged.data(), thunks, staged.size()) == 0);
        cfb_timing_build_constants(page + constants, hz);
        cfb_timing_ui_cells(thunks, cells);
        CHECK(cfb_timing_plan_target(page, kImageSize, sites, CFB_TIMING_TWEENS | CFB_TIMING_UI_FRAMES, &target, &set,
                                     error, sizeof(error)) &&
              cfb_patch_apply(page, kImageSize, &set, error, sizeof(error)));
        std::vector<std::pair<uint64_t, float>> steps; // each patched step's cell and the game's own constant
        for (size_t i = 0; i < set.count; ++i) {
            const CfbPatch& patch = set.items[i];
            if (std::strcmp(patch.what, "timing: widget step")) continue;
            const uint64_t cell = cfb_rel32_target(page, kImageSize, patch.offset - 4, 8);
            CHECK(cell >= constants + CFB_TIMING_RATE_BYTES && cell + 4 <= kImageSize);
            steps.push_back({cell, FloatAt(original, cfb_rel32_target(original.data(), kImageSize, patch.offset - 4, 8))});
        }
        CHECK(steps.size() == 86);

        uint8_t flags[0x20] = {};
        auto time_stub = Hex("48 b8 00 00 00 00 00 00 00 00 c3");
        const uint8_t* flags_at = flags;
        std::memcpy(time_stub.data() + 2, &flags_at, 8);
        std::memcpy(page + 0xdde50, time_stub.data(), time_stub.size());
        PutFarJump(page + kSineAt, reinterpret_cast<const void*>(&GuestSine));
        const auto pad_exit = Hex("48 83 c4 08 5b 41 5e 41 5f 5d c3");
        std::memcpy(page + 0x169c31, pad_exit.data(), pad_exit.size());
        PutObjectExit(page, 0x103, 0);
        PutObjectExit(page, 0x159, 0);
        PutObjectExit(page, 0x60f2, 0);
        PutObjectExit(page, 0x36985, 1);
        PutObjectExit(page, 0x36993, 2);
        PutObjectExit(page, 0x32ec57, 1);
        PutObjectExit(page, 0x32ecd9, 2);
        PutObjectExit(page, 0x32ebe9, 3);
        PutObjectExit(page, 0x17f2d, 0);
        PutObjectExit(page, 0x25116, 1);
        PutObjectExit(page, 0x25185, 2);
        PutObjectExit(page, 0x11d9a, 1);
        PutObjectExit(page, 0x11db4, 2);
        const auto frame_counter = PutObjectEntry(page, kWrappers, 0xf5);
        const auto state_counter = PutObjectEntry(page, kWrappers + 0x40, 0x14b);
        const auto grow = PutObjectEntry(page, kWrappers + 0x80, 0x60db);
        const auto at_eighty = PutObjectEntry(page, kWrappers + 0xc0, 0x36a05);
        const auto at_five = PutObjectEntry(page, kWrappers + 0x100, 0x32ebd9);
        const auto selector = PutObjectEntry(page, kWrappers + 0x140, 0x17f1f);
        const auto blink = PutObjectEntry(page, kWrappers + 0x180, 0x25104);
        const auto delayed = PutObjectEntry(page, kWrappers + 0x1c0, 0x11da2);
        const auto pad_entry = reinterpret_cast<EntryFn>(page + 0x169c20);
        const auto tween = reinterpret_cast<WidgetTweenFn>(page + kWidgetTweenAt);
        const bool ready = MakeExecutable(page, kWidgetCode);
        CHECK(ready);
        if (!ready) {
            FreeCode(page, kImageSize);
            FreeCode(thunks, CFB_TIMING_TICK_THUNK_BYTES);
            break;
        }
        const CfbUiClock* clock = cfb_timing_ui_clock(thunks);
        uint8_t* framework = page + sites->framework;
        uint32_t frame = 0;
        auto next_frame = [&](float dt) {
            const uint32_t no_flags = 0;
            ++frame;
            std::memcpy(framework, &no_flags, 4);
            std::memcpy(framework + 0xc, &frame, 4);
            std::memcpy(framework + 8, &dt, 4);
        };
        const float dt = 1.0f / float(hz);

        // The pad module's entry advances the clock and its cells once a frame.
        for (int i = 0; i < 3; ++i) {
            next_frame(dt);
            pad_entry();
        }
        int wrong = 0;
        for (const auto& [cell, value] : steps) {
            float scaled;
            std::memcpy(&scaled, page + cell, 4);
            wrong += std::fabs(scaled - value * 30.0f / float(hz)) > std::fabs(value) * 1e-5f;
        }
        CHECK(wrong == 0);

        // The shared tween: the original's values on the 30 Hz ticks, its curve between them, no earlier end.
        WidgetTween shown, expected;
        for (const uint8_t mode : {uint8_t(1), uint8_t(2), uint8_t(3)}) {
            for (const uint16_t length : {uint16_t(1), uint16_t(10), uint16_t(17)}) {
                for (const uint16_t delay : {uint16_t(0), uint16_t(3)}) {
                    const float from = 20.0f, to = 120.0f;
                    shown.Start(mode, length, delay, from, to);
                    expected.Start(mode, length, delay, from, to);
                    auto curve = [&](float at) {
                        const float t = at / float(length);
                        return from + (to - from) * (mode == 2 ? t : std::sin(t * 1.57079637f));
                    };
                    wrong = 0;
                    int ticks = 0, frames = 0;
                    uint8_t answer = 1;
                    bool advanced = false;
                    float previous = from;
                    auto expect = [&](const char* term, double want, double seen, double tolerance = 0.0) {
                        if (std::fabs(want - seen) <= tolerance || wrong++) return;
                        std::printf("  widget tween 0x%llx at %d FPS, mode %u length %u delay %u, frame %d: "
                                    "%s expected %g, got %g\n", static_cast<unsigned long long>(kWidgetTweenAt), hz,
                                    unsigned(mode), unsigned(length), unsigned(delay), frames, term, want, seen);
                    };
                    // The answer is al: above it the original leaves pointer bits, and every caller tests al alone.
                    while (answer && frames < 1000) {
                        next_frame(dt);
                        ++frames;
                        const uint16_t was = shown.Frame();
                        const uint8_t got = uint8_t(tween(shown.bytes));
                        if (clock->first & 1) {
                            answer = uint8_t(reference(expected.bytes));
                            ++ticks;
                            expect("tick answer", answer, got);
                            expect("tick frame", expected.Frame(), shown.Frame());
                            expect("tick output 0", expected.Output(0), shown.Output(0));
                            if (mode != 3) expect("tick output 1", expected.Output(1), shown.Output(1));
                            advanced = shown.Frame() != was;
                        } else {
                            const float at = advanced ? float(shown.Frame() - 1) + clock->alpha : float(shown.Frame());
                            const float once = shown.Output(0);
                            expect("answer between ticks", answer, got);
                            expect("frame between ticks", was, shown.Frame());
                            expect("output between ticks", curve(at), once, 0.05);
                            expect("second pass answer", got, uint8_t(tween(shown.bytes)));
                            expect("second pass output", once, shown.Output(0));
                            expect("second pass frame", was, shown.Frame());
                        }
                        if (ticks) {
                            expect("output going back", std::max(previous, shown.Output(0)), shown.Output(0), 0.01);
                            previous = shown.Output(0);
                        }
                    }
                    CHECK(wrong == 0);
                    CHECK(!answer && ticks == delay + length + 1 && std::fabs(shown.Output(0) - to) < 0.01f);
                    // The same seconds as the original at 30 FPS, to within the phase of one tick.
                    CHECK(std::fabs(double(frames) / hz - double(delay + length + 1) / 30.0) <= 1.0 / 30.0 + 1.0 / hz);
                    // Without the correction, one call a frame ends it in as many frames as at 30 FPS.
                    WidgetTween fast;
                    fast.Start(mode, length, delay, from, to);
                    int calls = 1;
                    while (uint8_t(reference(fast.bytes)) && calls < 1000) ++calls;
                    CHECK(calls == delay + length + 1 && calls < frames);
                }
            }
        }

        // The widget base counters: one for entering, then one a 30 Hz tick, none while paused.
        for (const auto& [counter, offset] : {std::pair{frame_counter, 0xc}, std::pair{state_counter, 0x8}}) {
            std::vector<uint8_t> object(0x40, 0);
            next_frame(dt);
            counter(object.data());
            CHECK(U32At(object.data() + offset) == 1);
            uint32_t expected_count = 1;
            for (int i = 0; i < hz; ++i) {
                next_frame(dt);
                counter(object.data());
                expected_count += clock->first & 1;
                const uint32_t counted = U32At(object.data() + offset);
                counter(object.data()); // a second pass of the same frame counts as the original's does
                CHECK(U32At(object.data() + offset) == counted + (clock->first & 1));
                expected_count += clock->first & 1;
            }
            CHECK(U32At(object.data() + offset) == expected_count && expected_count >= 59 && expected_count <= 63);
            flags[0x11] = 4;
            for (int i = 0; i < hz / 4; ++i) {
                next_frame(dt);
                counter(object.data());
            }
            flags[0x11] = 0;
            CHECK(U32At(object.data() + offset) == expected_count);
        }

        // A step read from a field moves the original's distance a second, whatever the frame time.
        std::vector<uint8_t> box(0x40, 0);
        const float velocity = 3.0f;
        std::memcpy(box.data() + 0x1c, &velocity, 4);
        for (int i = 0; i < hz; ++i) {
            next_frame(dt);
            pad_entry();
            grow(box.data());
        }
        CHECK(std::fabs(FloatAt(box, 0x14) - 90.0f) < 0.2f);
        for (int i = 0; i < 30; ++i) {
            next_frame(1.0f / 30.0f);
            pad_entry();
            grow(box.data());
        }
        CHECK(std::fabs(FloatAt(box, 0x14) - 180.0f) < 0.3f);

        // A frames-in-state equality acts once, on its tick.
        std::vector<uint8_t> state(0x40, 0);
        for (int i = 0; i < hz; ++i) {
            next_frame(dt);
            pad_entry();
            const bool tick = clock->first & 1;
            state[8] = 0x50;
            CHECK(at_eighty(state.data()) == (tick ? 1u : 2u));
            state[8] = 0x4f;
            CHECK(at_eighty(state.data()) == 2u);
            state[8] = 5;
            CHECK(at_five(state.data()) == (tick ? 1u : 2u));
            state[8] = 0;
            CHECK(at_five(state.data()) == 3u);
            state[8] = 7;
            CHECK(at_five(state.data()) == 2u);
        }
        // The blinks and the cellphone's delay count the original's 30 a second, drawing by the stored count between.
        std::vector<uint8_t> counters(0x400, 0);
        uint32_t ticked[3] = {};
        wrong = 0;
        for (int i = 0; i < hz; ++i) {
            next_frame(dt);
            selector(counters.data());
            ticked[0] += clock->first & 1;
            const uint32_t drawn = blink(counters.data());
            ticked[1] += clock->first & 1;
            const uint32_t pulsed = delayed(counters.data());
            ticked[2] += clock->first & 1;
            wrong += counters[0x17] != ticked[0] % 20;
            wrong += counters[0x29a] != ticked[1] || drawn != (ticked[1] <= 9 ? 1u : 2u);
            wrong += U32At(counters.data() + 0x5c) != ticked[2] || pulsed != (ticked[2] < 14 ? 1u : 2u);
        }
        CHECK(wrong == 0 && ticked[0] >= 29 && ticked[0] <= 31);
        CHECK(g_lost_registers == 0);
        if (IsMatrixRate(hz)) InterfaceCells(hz, "native", "widget tween, float steps and frame counters", before);
        FreeCode(page, kImageSize);
        FreeCode(thunks, CFB_TIMING_TICK_THUNK_BYTES);
    }
    FreeCode(pristine, kImageSize);
}

void TestInterfaceProbe() {
    for (const int hz : {30, 60, 90, 120, 144, 165, 240}) {
        const int before = g_failures;
        const UiRun reference = RunUi(UiOptions());
        const UiRun run = RunUi(AtRate(hz));
        const double frame_ms = 1000.0 / hz + 0.5;
        // Every named element at every rate passes against the 30 FPS run, and keeps the original's timing.
        for (const auto& [metric, flags] : kUiMetrics) {
            const auto c = CompareUi(reference.samples, run.samples, metric);
            const auto status = cfb_validation_classify_named(&c, flags);
            CHECK(status == CFB_VALIDATION_PASS);
            if (status != CFB_VALIDATION_PASS)
                std::printf("  %d FPS metric 0x%x: status %d, %.2f ms against %.2f ms (n=%u/%u)\n", hz, metric,
                            int(status), c.current_ms, c.original_ms, c.current_count, c.original_count);
        }
        CHECK(std::fabs(MedianMs(run.samples, CFB_UI_METRIC_AUTOPLAY_PULSE) - 14000.0 / 30.0) < frame_ms);
        CHECK(std::fabs(MedianMs(run.samples, CFB_UI_METRIC_AUTOPLAY_BLINK) - 20000.0 / 30.0) < frame_ms);
        CHECK(std::fabs(MedianMs(run.samples, CFB_UI_METRIC_AUTOPLAY_SLIDE_IN) - 13000.0 / 30.0) < frame_ms);
        CHECK(std::fabs(MedianMs(run.samples, CFB_UI_METRIC_DIALOG_OPEN) - 8000.0 / 30.0) < frame_ms);
        CHECK(std::fabs(MedianMs(run.samples, CFB_UI_METRIC_TWEEN + 2) - 12000.0 / 30.0) < frame_ms);
        CHECK(std::fabs(MedianMs(run.samples, CFB_UI_METRIC_MAP_WALK) - 69000.0 / 30.0) < frame_ms);
        const auto blink = CompareUi(reference.samples, run.samples, CFB_UI_METRIC_AUTOPLAY_BLINK);
        CHECK(blink.shaped && std::fabs(blink.current_shape[0] - 0.5) < 0.06 && blink.current_shape[1] == 0.0 &&
              blink.current_shape[2] == 1.0);
        CHECK(run.rejected == 0 && Has(run.report, "Interface telemetry | Autoplay warning icon pulse: ") &&
              Has(run.report, "duplicate logical updates 0 | scale 0.800..1.000") &&
              !Has(run.report, "Autoplay blink: 0"));
        // Every element was observed and completed samples; the slide reports its path.
        const CfbNamedActivity slide_in = ActivityOf("Autoplay panel slide in");
        CHECK(slide_in.state == CFB_ACTIVITY_OBSERVED && Has(slide_in.detail, "13 updates (30 Hz)") &&
              Has(slide_in.detail, "offset -400.00 -> 0.00 (400.00"));
        // Twice, three times and half the original rate: fast, fast and slow.
        for (const auto& [speed, expected] : {std::pair{2.0, CFB_VALIDATION_FAST}, std::pair{3.0, CFB_VALIDATION_FAST},
                                              std::pair{0.5, CFB_VALIDATION_SLOW}}) {
            UiOptions options = AtRate(hz);
            options.speed = speed;
            const auto c = CompareUi(reference.samples, RunUi(options).samples, CFB_UI_METRIC_AUTOPLAY_PULSE);
            CHECK(cfb_validation_classify_named(&c, CFB_NAMED_CYCLE | CFB_NAMED_SHAPE) == expected);
        }
        // The map walk stepped every engine frame, as without its gates: too fast at any rate above 30 FPS.
        UiOptions ungated = AtRate(hz);
        ungated.speed = std::max(2.0, hz / 30.0);
        const auto walk = CompareUi(reference.samples, RunUi(ungated).samples, CFB_UI_METRIC_MAP_WALK);
        CHECK(cfb_validation_classify_named(&walk, CFB_NAMED_DURATION | CFB_NAMED_SHAPE) == CFB_VALIDATION_FAST);
        // The right period with the wrong lit share, alpha range or curve: a mismatch.
        UiOptions duty = AtRate(hz), alpha = AtRate(hz), curve = AtRate(hz);
        duty.lit = 15;
        alpha.alpha_scale = 0.5f;
        curve.curved = true;
        const auto wrong_duty = CompareUi(reference.samples, RunUi(duty).samples, CFB_UI_METRIC_AUTOPLAY_BLINK);
        const auto wrong_alpha = CompareUi(reference.samples, RunUi(alpha).samples, CFB_UI_METRIC_FADE_IN);
        const auto wrong_curve = CompareUi(reference.samples, RunUi(curve).samples, CFB_UI_METRIC_TWEEN + 2);
        CHECK(std::fabs(wrong_duty.current_ms - wrong_duty.original_ms) < frame_ms &&
              cfb_validation_classify_named(&wrong_duty, CFB_NAMED_CYCLE | CFB_NAMED_SHAPE) == CFB_VALIDATION_MISMATCH);
        CHECK(cfb_validation_classify_named(&wrong_alpha, CFB_NAMED_DURATION | CFB_NAMED_SHAPE) ==
              CFB_VALIDATION_MISMATCH);
        CHECK(cfb_validation_classify_named(&wrong_curve, CFB_NAMED_DURATION | CFB_NAMED_SHAPE) ==
              CFB_VALIDATION_MISMATCH);
        if (hz >= 60) {
            // The panel updated twice in one 30 Hz tick: counted as duplicates, and faster than the original.
            UiOptions twice = AtRate(hz);
            twice.speed = 2.0;
            twice.clocked = true;
            const UiRun doubled = RunUi(twice);
            const auto c = CompareUi(reference.samples, doubled.samples, CFB_UI_METRIC_AUTOPLAY_PULSE);
            CHECK(cfb_validation_classify_named(&c, CFB_NAMED_CYCLE | CFB_NAMED_SHAPE) == CFB_VALIDATION_FAST);
            const size_t at = doubled.report.find("Autoplay warning icon pulse: ");
            const size_t dup = at == std::string::npos ? at : doubled.report.find("duplicate logical updates ", at);
            CHECK(dup != std::string::npos && std::atoi(doubled.report.c_str() + dup + 26) > 0);
            // The slides drawn every engine frame: the same duration, curve and ends as the original's 30 Hz steps,
            // more visual changes and no duplicate logical update.
            UiOptions smooth = AtRate(hz);
            smooth.smooth = true;
            const UiRun drawn = RunUi(smooth);
            for (const uint32_t metric : {CFB_UI_METRIC_AUTOPLAY_SLIDE_IN, CFB_UI_METRIC_AUTOPLAY_SLIDE_OUT}) {
                const auto slide = CompareUi(reference.samples, drawn.samples, metric);
                CHECK(cfb_validation_classify_named(&slide, CFB_NAMED_DURATION | CFB_NAMED_SHAPE) ==
                      CFB_VALIDATION_PASS);
                CHECK(std::fabs(slide.current_ms - 13000.0 / 30.0) < frame_ms && slide.current_ticks == 13);
            }
            CHECK(ReportNumber(drawn.report, "Autoplay panel slide in", "visual changes ") >
                      ReportNumber(run.report, "Autoplay panel slide in", "visual changes ") &&
                  ReportNumber(drawn.report, "Autoplay panel slide in", "duplicate logical updates ") == 0 &&
                  ReportNumber(drawn.report, "Autoplay panel slide out", "duplicate logical updates ") == 0);
        }
        // Menu input: each device's initial repeat after 7 ticks and its interval of 3 at every rate; a first repeat
        // after 3 ticks or right after the press is too early.
        const PadRun pad30 = RunPad(30, CFB_UI_INPUT_DPAD, 7), pad = RunPad(hz, CFB_UI_INPUT_DPAD, 7);
        for (const int device : {CFB_UI_INPUT_DPAD, CFB_UI_INPUT_STICK, CFB_UI_INPUT_KEYBOARD}) {
            const PadRun one = RunPad(hz, device, 7);
            CHECK(one.delays.size() == 4 && one.intervals.size() == 28 && one.devices_ok);
            for (const double ms : one.delays) CHECK(std::fabs(ms - 7000.0 / 30.0) < frame_ms);
            for (const double ms : one.intervals) CHECK(std::fabs(ms - 100.0) < frame_ms);
        }
        const auto delay = ComparePad(pad30.delays, pad.delays);
        CHECK(cfb_validation_classify_named(&delay, 0) == CFB_VALIDATION_PASS);
        for (const int first : {3, 1}) {
            const auto early = ComparePad(pad30.delays, RunPad(hz, CFB_UI_INPUT_DPAD, first).delays);
            CHECK(cfb_validation_classify_named(&early, 0) == CFB_VALIDATION_FAST);
        }
        CHECK(pad.duplicates_ignored);
        TestPressStatuses(hz);
        TestMenuNavigation(hz);
        Cell(hz, "telemetry", "native", "every named element's samples, shape and periodic line; 2x, 3x, 0.5x, duty, "
             "alpha, curve, duplicate logical updates, smooth slides, early repeats and each input status caught; "
             "offline screens, cursor answers and screen changes",
             before);
    }
    TestDialogAutoClose();
    TestSlideHeld();
    TestDirectionSources();
    // A pause longer than 250 ms between two observations of the dialog: its count is no sample.
    StartUi(false);
    g_ui_samples.clear();
    PutUi32(kUiDialog + 0xe8, 1);
    cfb_interface_observed(kUiDialog, CFB_UI_DIALOG, 0);
    g_ui_now += 400000000ull;
    PutUi32(kUiDialog + 0xe8, 20);
    cfb_interface_observed(kUiDialog, CFB_UI_DIALOG, 0);
    CHECK(g_ui_samples.empty() && g_ui_rejected >= 1);
    // The tween's caller from the return address the thunk passes: a known call site names its index.
    CHECK(TweenMetric(kUiBase + 0x88d53 + 5) == CFB_UI_METRIC_TWEEN + 7 && TweenMetric(kUiBase + 0x1234) ==
          CFB_UI_METRIC_TWEEN_OTHER && TweenMetric(0) == CFB_UI_METRIC_TWEEN_OTHER);
    // The catalog names every metric the probe records, each once, in the four report sections.
    size_t count = 0;
    const CfbNamedTiming* catalog = cfb_interface_catalog(&count);
    CHECK(catalog && count == 28);
    for (const auto& [metric, flags] : kUiMetrics) {
        unsigned named = 0;
        for (size_t i = 0; i < count; ++i)
            named += catalog[i].behavior == CFB_TIMING_ANIMATION && metric >= catalog[i].action &&
                     metric <= catalog[i].action_last &&
                     (catalog[i].flags & ~uint32_t(CFB_NAMED_SCREENS)) == flags;
        CHECK(named == 1);
    }
    // Keyed by the screens they ran between: what a change of screen draws, and the change itself.
    for (size_t i = 0; i < count; ++i) {
        const std::string name = catalog[i].name;
        const bool between = name == "Menu and screen transitions" || name == "Screen changes (press to next screen)" ||
                             name == "Options fade in" || name == "Options fade out" || name == "Dialog opening" ||
                             name == "Dialog closing" || name == "Popup opening";
        CHECK(((catalog[i].flags & CFB_NAMED_SCREENS) != 0) == between &&
              (!between || catalog[i].condition == CFB_UI_SCHEMA_SCREENS));
    }
    for (size_t i = 0; i < count; ++i)
        CHECK(std::string(catalog[i].section) == "MENU INPUT VALIDATION" ||
              std::string(catalog[i].section) == "MENU ANIMATION VALIDATION" ||
              std::string(catalog[i].section) == "DIALOG TIMING VALIDATION" ||
              std::string(catalog[i].section) == "PUZZLE ICON TIMING VALIDATION" ||
              std::string(catalog[i].section) == "RAPUNZEL MAP TIMING VALIDATION");
    // The comparison against a 30 FPS baseline: equal times pass, half the time is too fast, too few is insufficient.
    CfbTimingComparison c{};
    c.original_ms = c.current_ms = 400.0;
    c.original_count = c.current_count = 3;
    c.original_ticks = c.current_ticks = 13;
    CHECK(cfb_validation_classify(&c) == CFB_VALIDATION_PASS);
    c.current_ms = 200.0;
    CHECK(cfb_validation_classify(&c) == CFB_VALIDATION_FAST);
    c.current_ms = 400.0;
    c.current_count = 2;
    CHECK(cfb_validation_classify(&c) == CFB_VALIDATION_INSUFFICIENT);
    cfb_interface_probe_start(nullptr);
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestSitesAndPlan();
    TestGroups();
    TestPuzzleFrames();
    TestRefusals();
    TestRealImage();
    TestOnlineTimingSample();
    TestTelemetry();
    TestTicks();
    TestFrameKey();
    TestPuzzleStage();
    TestClockCadence();
    TestRateFormulas();
    TestRateConstants();
    TestEveryRatePlan();
    TestLockstepAtEveryRate();
    TestOriginalRate();
    TestFractionalCadence();
    TestStrictThresholds();
    TestBlockCommitFollowsPlayer();
    TestHostBelowRate();
    TestPatchSafetyEveryRate();
    TestWiring();
    TestInterfaceGroups();
    TestInterfaceClock();
    TestRegisterGuard();
    TestInterfaceNative();
    TestWidgetNative();
    TestInterfaceProbe();
    std::printf("game timing tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
