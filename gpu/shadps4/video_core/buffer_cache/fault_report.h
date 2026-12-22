// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <cstdint>

namespace VideoCore {

// Entry 0 of a report is the request counter, so a report holds one address less than its entries.
inline constexpr std::uint32_t MaxPageFaults = 1024;
inline constexpr std::uint32_t MaxReportedFaults = MaxPageFaults - 1;

/// Calls `on_address` for each stored fault and returns how many were requested: the shader also counts the requests
/// it had no room to store.
template <typename F>
std::uint32_t ReadFaultReport(const std::uint64_t* report, F&& on_address) {
    const auto requested = static_cast<std::uint32_t>(report[0]);
    const std::uint32_t stored = std::min(requested, MaxReportedFaults);
    for (std::uint32_t i = 1; i <= stored; ++i) {
        on_address(report[i]);
    }
    return requested;
}

} // namespace VideoCore
