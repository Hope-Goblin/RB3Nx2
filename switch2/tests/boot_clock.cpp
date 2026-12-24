// SPDX-License-Identifier: GPL-2.0-only
// Real host samples for the Switch 2 port's common guest clock and time imports.
// Only the backend uses the Windows standard C++ implementation in this test.
#include <rex/chrono/clock.h>
#include <chrono>

namespace rex::chrono {
uint64_t Clock::host_tick_frequency_platform() { return 1'000'000'000; }
uint64_t Clock::host_tick_count_platform() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}
uint64_t Clock::QueryHostUptimeMillis() { return host_tick_count_platform()/1'000'000; }
uint64_t Clock::QueryHostSystemTime() {
    using namespace std::chrono;
    using interval=duration<int64_t,std::ratio<1,10'000'000>>;
    constexpr auto epoch=sys_days{year(1601)/1/1};
    return duration_cast<interval>(system_clock::now().time_since_epoch()).count()
         - duration_cast<interval>(epoch.time_since_epoch()).count();
}
}
