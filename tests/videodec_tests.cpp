// Videodec2 ABI sizes and the NV12 frame buffer layout, with synthetic frames: no decoder, no game files.
#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
}

#include "core/libraries/videodec/video_utils.h"
#include "core/libraries/videodec/videodec2.h"
#include "core/libraries/videodec/videodec_error.h"

namespace {

int failures = 0;
int checks = 0;

void Check(bool condition, const char* what, int line) {
    ++checks;
    if (!condition) {
        ++failures;
        std::printf("FAIL line %d: %s\n", line, what);
    }
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

using namespace Libraries::Videodec2;

struct Planes {
    std::vector<u8> luma, chroma;
    AVFrame frame{};
    Planes(int width, int height, int luma_stride, int chroma_stride) {
        luma.resize(size_t(luma_stride) * height);
        chroma.resize(size_t(chroma_stride) * ((height + 1) / 2));
        for (size_t i = 0; i < luma.size(); ++i) luma[i] = u8(1 + i % 200);
        for (size_t i = 0; i < chroma.size(); ++i) chroma[i] = u8(100 + i % 100);
        frame.width = width;
        frame.height = height;
        frame.format = AV_PIX_FMT_NV12;
        frame.data[0] = luma.data();
        frame.data[1] = chroma.data();
        frame.linesize[0] = luma_stride;
        frame.linesize[1] = chroma_stride;
    }
};

void TestAbi() {
    CHECK(sizeof(OrbisVideodec2DecoderConfigInfo) == 0x48);
    CHECK(sizeof(OrbisVideodec2DecoderMemoryInfo) == 0x48);
    CHECK(sizeof(OrbisVideodec2InputData) == 0x30);
    CHECK(sizeof(OrbisVideodec2OutputInfo) == 0x38);
    CHECK(sizeof(OrbisVideodec2FrameBuffer) == 0x20);
    CHECK(sizeof(OrbisVideodec2ComputeMemoryInfo) == 0x18);
    CHECK(sizeof(OrbisVideodec2ComputeConfigInfo) == 0x10);
    CHECK(sizeof(OrbisVideodec2AvcPictureInfo) == 0x78);
    CHECK(sizeof(OrbisVideodec2HevcPictureInfo) == 0xB8);
    CHECK(offsetof(OrbisVideodec2OutputInfo, frame_buffer) == 0x20);
    CHECK(offsetof(OrbisVideodec2OutputInfo, frame_format) == 0x30);
    CHECK((0x30 | 8) == sizeof(OrbisVideodec2OutputInfo) && (0x38 | 8) == sizeof(OrbisVideodec2OutputInfo));
    CHECK(ORBIS_VIDEODEC2_ERROR_STRUCT_SIZE == 0x811D0101 && ORBIS_VIDEODEC2_ERROR_FRAME_BUFFER_SIZE == 0x811D0106);
}

void TestCopyPadsAndReplicates() {
    constexpr int width = 100, height = 70;
    Planes planes(width, height, 128, 128);
    const u32 pitch = 128, aligned_height = 80;
    std::vector<u8> out(pitch * aligned_height * 3 / 2, 0xEE);
    CHECK(Libraries::Videodec::CopyNV12Data(out.data(), out.size(), planes.frame));
    const u8* luma = out.data();
    const u8* chroma = out.data() + pitch * aligned_height;
    CHECK(!std::memcmp(luma, planes.luma.data(), width));
    CHECK(!std::memcmp(luma + 69 * pitch, planes.luma.data() + 69 * 128, width));
    for (u32 y = height; y < aligned_height; ++y) CHECK(!std::memcmp(luma + y * pitch, luma + 69 * pitch, width));
    CHECK(luma[width] == 0xEE);
    CHECK(!std::memcmp(chroma, planes.chroma.data(), width));
    CHECK(!std::memcmp(chroma + 34 * pitch, planes.chroma.data() + 34 * 128, width));
    for (u32 y = 35; y < aligned_height / 2; ++y) CHECK(!std::memcmp(chroma + y * pitch, chroma + 34 * pitch, width));
}

void TestCopyWithPaddedSource() {
    Planes planes(64, 16, 96, 96);
    std::vector<u8> out(64 * 16 * 3 / 2);
    CHECK(Libraries::Videodec::CopyNV12Data(out.data(), out.size(), planes.frame));
    for (int y = 0; y < 16; ++y) CHECK(!std::memcmp(out.data() + y * 64, planes.luma.data() + y * 96, 64));
    for (int y = 0; y < 8; ++y) CHECK(!std::memcmp(out.data() + 64 * 16 + y * 64, planes.chroma.data() + y * 96, 64));
}

void TestCopyRejectsSmallBuffer() {
    Planes planes(64, 16, 64, 64);
    std::vector<u8> out(64 * 16 * 3 / 2);
    CHECK(!Libraries::Videodec::CopyNV12Data(out.data(), out.size() - 1, planes.frame));
    Planes empty(0, 0, 0, 0);
    CHECK(!Libraries::Videodec::CopyNV12Data(out.data(), out.size(), empty.frame));
}

} // namespace

int main() {
    TestAbi();
    TestCopyPadsAndReplicates();
    TestCopyWithPaddedSource();
    TestCopyRejectsSmallBuffer();
    std::printf("%s (%d checks, %d failures)\n", failures ? "FAILED" : "OK", checks, failures);
    return failures != 0;
}
