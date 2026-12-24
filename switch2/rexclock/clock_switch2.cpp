// SPDX-License-Identifier: GPL-2.0-only
// Switch 2 host backend for the public ReXGlue clock interface.
#include <rex/chrono/clock.h>

#if defined(BAND3_NX2_CLOCK_TEST)
#include "tests/mock_counter.h"
#elif defined(__SWITCH2__)
#include <switch/arm/counter.h>
#include <sys/time.h>
#else
#error "clock_switch2.cpp requires libounce or the isolated host test"
#endif

namespace rex::chrono {

uint64_t Clock::host_tick_frequency_platform() {
    // Read the same architectural counter's frequency as the tick samples.
    return armGetSystemTickFreq();
}

uint64_t Clock::host_tick_count_platform() {
#if defined(__SWITCH2__) && !defined(BAND3_NX2_CLOCK_TEST)
    // Serialize the read against work preceding this timestamp.
    asm volatile("isb" ::: "memory");
#endif
    return armGetSystemTick();
}

uint64_t Clock::QueryHostUptimeMillis() {
    // CNTFRQ_EL0 is 32 bits. Even after long uptimes only the subsecond
    // remainder needs scaling, so no product of the full tick count by 1000.
    const uint64_t hz = host_tick_frequency_platform();
    if (!hz) return 0;
    const uint64_t ticks = host_tick_count_platform();
    return (ticks / hz) * 1000 + ((ticks % hz) * 1000) / hz;
}

uint64_t Clock::QueryHostSystemTime() {
    // Wall time is for timestamps. A system clock adjustment must never
    // change the counter used for controller repeat or audio timing.
#if defined(BAND3_NX2_CLOCK_TEST)
    const auto& sample = clock_test::sample;
    if (!sample.wall_available) return 0;
    const auto sec = sample.seconds;
    const auto us = sample.microseconds;
#else
    timeval wall{};
    if (gettimeofday(&wall, nullptr) != 0) return 0;
    const auto sec = wall.tv_sec;
    const auto us = wall.tv_usec;
#endif
    // FILETIME units are 100 ns from 1601-01-01 UTC. Avoid signed overflow
    // and reject wall timestamps outside its representable range.
    constexpr int64_t unix_delta = 11'644'473'600LL;
    constexpr uint64_t units = 10'000'000;
    if (sec < -unix_delta || us < 0 || us >= 1'000'000) return 0;
    const uint64_t seconds = static_cast<uint64_t>(sec) + unix_delta;
    const uint64_t fraction = static_cast<uint64_t>(us) * 10;
    if (seconds > (UINT64_MAX - fraction) / units) return 0;
    return seconds * units + fraction;
}

// In a complete SDK build these two selectors live in src/core/clock.cpp.
// The standalone launcher uses just the platform clock, without a cvar
// registry, the guest time domain or its global initializers.
#ifndef BAND3_NX2_REX_CLOCK_CORE
uint64_t Clock::QueryHostTickFrequency() { return host_tick_frequency_platform(); }
uint64_t Clock::QueryHostTickCount() { return host_tick_count_platform(); }
#endif

}  // namespace rex::chrono
