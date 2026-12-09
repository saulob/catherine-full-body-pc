// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

namespace cfb {

// Callee-saved registers a foreign call changed. Order of before/after: rbx, rbp, rdi, rsi, r12-r15.
struct AbiProbeResult {
    std::uint32_t changed = 0; // bit i: after[i] differs from before[i]
    std::uint64_t after[8] = {};
    std::uint64_t before[8] = {};
};

inline constexpr const char* kAbiProbeRegisters[8] = {"rbx", "rbp", "rdi", "rsi", "r12", "r13", "r14", "r15"};

// Calls function(a, b, c) and returns its result. On Windows x64 the caller's callee-saved registers are restored
// whatever the callee did, and `result` reports what it changed; elsewhere the call is plain and `changed` is 0.
std::uint64_t AbiProbeCall3(const void* function, std::uint64_t a, std::uint64_t b, std::uint64_t c,
                            AbiProbeResult& result);

} // namespace cfb
