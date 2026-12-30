// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <atomic>

namespace VwDisplay {
// Only the rate crosses threads. No other state is published with it.
inline std::atomic<unsigned> refresh{60};

inline void update(float rate) {
    // Reject invalid modes before converting to unsigned, including NaN and infinity.
    refresh.store(rate >= 60 && rate <= 1000 ? unsigned(rate + 0.5f) : 60,
                  std::memory_order_relaxed);
}

inline unsigned hz() {
    return refresh.load(std::memory_order_relaxed);
}

inline unsigned preset_limit(bool uncapped, unsigned rate) {
    return uncapped ? (rate < 120 ? rate : 120) : 0;
}
}
