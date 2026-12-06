// Focused tests of the timing corrections above 30 FPS (src/game_timing.c): the verified sites on a synthetic
// image and, when the prepared boot image is present, on the real executable (read only); each correction group on
// its own; every supported rate, 60 Hz byte for byte the approved plan; the SYNC bytes run by a tiny interpreter; the
// DEBUG_SAULO telemetry on a model of guest memory. No game, no window, no device.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <sstream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "frame_timing.h"
#include "game_timing.h"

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

bool IsMatrixRate(int hz) { return std::find(std::begin(kMatrixRates), std::end(kMatrixRates), hz) != std::end(kMatrixRates); }
constexpr uint64_t kImageSize = 0xd50000;
constexpr uint64_t kFallDelays[5] = {0x22a2ea, 0x22a344, 0x22a3a4, 0x22a404, 0x22a464};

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
// last being the SYNC call.
constexpr size_t kImageStandIn = 0x340000;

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
    CHECK(Plan(image, set, CFB_TIMING_DEFAULT, &why) && set.count == 36);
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
    CHECK(changed <= 8 + 4 + 4 + 7 * 4 + 5 + 9 + 2 * 4 + 21 + 6 + 2 + 4 + 3 * 2 + 2 + 14 + 5 + 15);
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
          "puzzle-frames");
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
          cfb_patch_merge(&all, &flip, error, sizeof(error)) && Plan(original, set) &&
          cfb_patch_merge(&all, &set, error, sizeof(error)) && all.count == 37);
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
    CHECK(Plan(image, set, CFB_TIMING_DEFAULT, &why) && set.count == 36);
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
    CHECK(Has(line, "DEBUG_SAULO Timing (10.0 s): groups step+easing+counter+script-waits+player-actions+script-timers+"
                    "native-60+event-frames+player-ticks+input-repeat+puzzle-frames; engine 60.0 frames/s") &&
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
    std::printf("game timing tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
