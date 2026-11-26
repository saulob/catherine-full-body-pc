// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include "common/types.h"

namespace VideoCore {

/// One collection over the samplers of `lru` last touched before `below_tick`, oldest first. A
/// sampler a recorded draw may still read (`in_flight(hash)`) stays; up to `budget` others go to
/// `retire(hash)`. Returns how many were retired.
template <typename Lru, typename InFlight, typename Retire>
size_t CollectSamplers(Lru& lru, u64 below_tick, size_t budget, InFlight&& in_flight,
                       Retire&& retire) {
    size_t retired = 0;
    lru.ForEachItemBelow(below_tick, [&](u64 hash) {
        if (retired == budget) {
            return true;
        }
        if (in_flight(hash)) {
            return false;
        }
        retire(hash);
        ++retired;
        return false;
    });
    return retired;
}

} // namespace VideoCore
