// The foreign-call register probe: a well-behaved call and (Windows x64) calls that break the callee-saved contract,
// which the probe reports and puts back.
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "cfb_abi_probe.h"

namespace {

int g_failures = 0;
#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

std::uint64_t Polite(std::uint64_t a, std::uint64_t b, std::uint64_t c) { return a * 100 + b * 10 + c; }

std::string ReadSource(const char* path) {
    std::ifstream file(std::string(CFB_SOURCE_DIR) + "/" + path, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

std::size_t Count(const std::string& text, const std::string& needle) {
    std::size_t count = 0;
    for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) ++count;
    return count;
}

} // namespace

#if defined(_WIN64)
asm(R"(
.text
.globl cfb_test_clobber_rdi
.def cfb_test_clobber_rdi; .scl 2; .type 32; .endef
cfb_test_clobber_rdi:
  leaq (%rcx,%rdx), %rax
  addq %r8, %rax
  movabsq $0x7ff700000000, %rdi
  xorl %ebx, %ebx
  incq %r15
  ret
.globl cfb_test_clobber_none
.def cfb_test_clobber_none; .scl 2; .type 32; .endef
cfb_test_clobber_none:
  pushq %rdi
  movabsq $0x7ff700000000, %rdi
  popq %rdi
  movl $7, %eax
  ret
)");
extern "C" std::uint64_t cfb_test_clobber_rdi(std::uint64_t, std::uint64_t, std::uint64_t);
extern "C" std::uint64_t cfb_test_clobber_none(std::uint64_t, std::uint64_t, std::uint64_t);
#endif

int main() {
    cfb::AbiProbeResult result;
    CHECK(cfb::AbiProbeCall3(reinterpret_cast<const void*>(&Polite), 1, 2, 3, result) == 123 && result.changed == 0);
#if defined(_WIN64)
    CHECK(cfb::AbiProbeCall3(reinterpret_cast<const void*>(&cfb_test_clobber_none), 0, 0, 0, result) == 7 &&
          result.changed == 0);
    const std::uint64_t seen = cfb::AbiProbeCall3(reinterpret_cast<const void*>(&cfb_test_clobber_rdi), 4, 5, 6, result);
    CHECK(seen == 15);
    CHECK((result.changed & 0x04) && result.after[2] == 0x7ff700000000ull); // rdi
    CHECK(result.before[2] != result.after[2]);
    CHECK(result.changed & 0x80); // r15
    CHECK(result.before[7] + 1 == result.after[7]);
    CHECK(!(result.changed & 0x02)); // rbp untouched
    CHECK(cfb::AbiProbeCall3(reinterpret_cast<const void*>(&Polite), 9, 9, 9, result) == 999 && result.changed == 0);
#endif

    // The pipeline binary key is queried only through the probe, and a changed register turns the cache off.
    const std::string instance = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp");
    CHECK(!instance.empty());
    CHECK(Count(instance, "getPipelineKeyKHR(") == 0);
    CHECK(Count(instance, "cfb::AbiProbeCall3(reinterpret_cast<const void*>(dispatch.vkGetPipelineKeyKHR)") == 1);
    const std::size_t changed = instance.find("if (probe.changed) {");
    CHECK(changed != std::string::npos && instance.find("return false;", changed) < instance.find("Pipeline binary disk cache enabled"));

    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "abi probe tests OK", g_failures);
    return g_failures ? 1 : 0;
}
