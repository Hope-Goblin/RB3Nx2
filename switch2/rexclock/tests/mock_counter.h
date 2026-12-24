// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>

namespace rex::chrono::clock_test {
struct Sample {
    uint64_t ticks{};
    uint32_t frequency{};
    int64_t seconds{};
    int32_t microseconds{};
    bool wall_available = true;
};
inline thread_local Sample sample{};
}  // namespace rex::chrono::clock_test

inline uint64_t armGetSystemTickFreq() { return rex::chrono::clock_test::sample.frequency; }
inline uint64_t armGetSystemTick() { return rex::chrono::clock_test::sample.ticks; }
