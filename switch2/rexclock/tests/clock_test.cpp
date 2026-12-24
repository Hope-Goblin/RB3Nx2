// SPDX-License-Identifier: GPL-2.0-only
#include <rex/chrono/clock.h>
#include "mock_counter.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <thread>

#ifdef NDEBUG
#error "Clock tests must be built with assertions enabled"
#endif

using rex::chrono::Clock;
using rex::chrono::clock_test::sample;

int main() {
    sample = {31'250'000, 31'250'000};
    assert(Clock::QueryHostTickFrequency() == 31'250'000);
    assert(Clock::QueryHostTickCount() == 31'250'000);
    assert(Clock::QueryHostUptimeMillis() == 1000);
    sample.ticks--;
    assert(Clock::QueryHostUptimeMillis() == 999);
    sample.ticks = 31'249;
    assert(Clock::QueryHostUptimeMillis() == 0);
    sample.ticks++;
    assert(Clock::QueryHostUptimeMillis() == 1);
    sample.frequency = 0;
    assert(Clock::QueryHostUptimeMillis() == 0);

    // The 32-bit frequency can be unusual. Check exact integer rounding
    // even at the limit where a direct conversion would overflow.
    for (auto hz : {19'200'000u, 31'250'000u, 10'003u, UINT32_MAX}) {
        sample.frequency = hz;
        for (uint64_t ticks : std::array<uint64_t, 5>{0, 1, hz - 1, hz, UINT64_MAX}) {
            sample.ticks = ticks;
            const auto ref = static_cast<__uint128_t>(ticks) * 1000 / hz;
            assert(Clock::QueryHostUptimeMillis() == ref);
        }
    }
    constexpr uint64_t epoch = 116'444'736'000'000'000ULL;
    sample = {500, 31'250'000};
    assert(Clock::QueryHostSystemTime() == epoch);
    sample.seconds = 1;
    sample.microseconds = 234'567;
    assert(Clock::QueryHostSystemTime() == epoch + 12'345'670);
    sample.seconds = -1;
    sample.microseconds = 999'999;
    assert(Clock::QueryHostSystemTime() == epoch - 10);
    assert(Clock::QueryHostTickCount() == 500);
    sample.seconds = -11'644'473'601LL;
    assert(Clock::QueryHostSystemTime() == 0);
    sample.seconds = INT64_MAX;
    assert(Clock::QueryHostSystemTime() == 0);
    sample.seconds = 12;
    sample.wall_available = false;
    assert(Clock::QueryHostSystemTime() == 0);
    assert(Clock::QueryHostTickCount() == 500);

    std::array<std::thread, 4> workers;
    for (unsigned i = 0; i < workers.size(); ++i) {
        workers[i] = std::thread([i] {
            sample = {0, 31'250'000u + i, i, 0, true};
            for (uint64_t n = 0; n < 10'000; ++n) {
                sample.ticks = n * sample.frequency;
                assert(Clock::QueryHostTickCount() == sample.ticks);
                assert(Clock::QueryHostUptimeMillis() == n * 1000);
                assert(Clock::QueryHostSystemTime() == epoch + i * 10'000'000ull);
            }
        });
    }
    for (auto& worker : workers) worker.join();

#if defined(BAND3_NX2_REX_CLOCK_CORE)
    sample = {0, 31'250'000};
    assert(Clock::guest_tick_frequency() == sample.frequency);
    assert(Clock::guest_system_time_base() == epoch);
    assert(Clock::QueryGuestTickCount() == 0);
    Clock::set_guest_tick_frequency(48'000);
    const auto [num, den] = Clock::guest_tick_ratio();
    assert(num == 24 && den == 15625);
    // A single hardware tick is only 0.001536 audio samples. Truncating
    // every delta would lose the entire interval in this loop.
    for (uint64_t i = 1; i <= 1'000'000; ++i) {
        sample.ticks = i;
        assert(Clock::QueryGuestTickCount() == i * 48'000 / sample.frequency);
    }
    assert(Clock::QueryGuestTickCount() == 1536);
    assert(Clock::QueryGuestSystemTime() == epoch + 320'000);
    assert(Clock::QueryGuestUptimeMillis() == 32);
    sample.ticks = sample.frequency;
    Clock::set_guest_time_scalar(1.25);
    assert(Clock::QueryGuestTickCount() == 48'000);
    sample.ticks += sample.frequency;
    assert(Clock::QueryGuestTickCount() == 108'000);
    assert(Clock::QueryGuestUptimeMillis() == 2250);
    Clock::set_guest_tick_frequency(1'000'000'000);
    Clock::set_guest_time_scalar(0.5);
    sample.ticks += sample.frequency;
    assert(Clock::QueryGuestTickCount() == 500'108'000);
    assert(Clock::QueryGuestUptimeMillis() == 2750);
    assert(Clock::ScaleGuestDurationMillis(10) == 5);
    assert(Clock::ScaleGuestDurationMillis(UINT32_MAX) == UINT32_MAX);
    assert(Clock::ScaleGuestDurationFileTime(-10) == -5);
    const int64_t wall = static_cast<int64_t>(Clock::QueryGuestSystemTime());
    assert(Clock::ScaleGuestDurationFileTime(wall + 20) == wall + 10);
    int32_t sec = 3, usec = 500'000;
    Clock::ScaleGuestDurationTimeval(&sec, &usec);
    assert(sec == 1 && usec == 750'000);
    Clock::SetGuestSystemTime(epoch);
    assert(Clock::QueryGuestSystemTime() == epoch);
    Clock::set_guest_time_scalar(0);
    Clock::set_guest_tick_frequency(0);
    assert(Clock::guest_time_scalar() == 0.5);
    assert(Clock::guest_tick_frequency() == 1'000'000'000);
    Clock::set_guest_time_scalar(1);
    const uint64_t start = sample.ticks;
    const uint64_t before = Clock::QueryGuestTickCount();
    for (auto& worker : workers) {
        worker = std::thread([start, before] {
            sample = {start, 31'250'000};
            uint64_t prev = before;
            for (unsigned i = 1; i <= 20'000; ++i) {
                sample.ticks = start + i;
                const auto ticks = Clock::QueryGuestTickCount();
                assert(ticks >= prev);
                prev = ticks;
            }
        });
    }
    for (auto& worker : workers) worker.join();
    sample.ticks = start + 20'000;
    assert(Clock::QueryGuestTickCount() == before + 20'000 * 32);
    std::puts("ReXGlue scaled clock tests passed");
#endif
    std::puts("ReXGlue host clock tests passed");
}
