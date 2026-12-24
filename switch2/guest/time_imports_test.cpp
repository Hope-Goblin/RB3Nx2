// SPDX-License-Identifier: BSD-3-Clause
// Host test. Compile this file, ../rexclock/clock_switch2.cpp and
// ../vendor/rexglue/src/core/clock.cpp with BAND3_NX2_SDK, BAND3_NX2_CLOCK_TEST,
// BAND3_NX2_REX_CLOCK_CORE, ../vendor/rexglue/include then SDK 0.10.1 include.
#include "time_imports.cpp"
#include "../rexclock/tests/mock_counter.h"
#include <cassert>
#include <cstdio>

int main(){
    alignas(64) uint8_t ram[512]{};
    PPCContext ctx{};
    auto call=[&](PPCFunc* fn,uint32_t a=0,uint32_t b=0,uint32_t c=0,uint32_t d=0,uint32_t e=0){
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;ctx.r7.u64=e;
        fn(ctx,ram);
        return ctx.r3.u64;
    };
    auto& counter=rex::chrono::clock_test::sample;
    counter.frequency=19200000;
    Clock::set_guest_tick_frequency(50000000);
    assert(call(__imp__KeQueryPerformanceFrequency)==50000000);
    Clock::SetGuestSystemTime(0);
    counter.ticks+=1920000;
    call(__imp__KeQuerySystemTime,17);
    assert(load<uint64_t>(ram+17)==1000000);
    assert(Clock::QueryGuestTickCount()==5000000);
    call(__imp__KeQuerySystemTime,0xfffffffa);
    auto date=[&](uint64_t ft){
        put<uint64_t>(ram+16,ft);
        call(__imp__RtlTimeToTimeFields,16,32);
    };
    date(0);
    assert(load<uint16_t>(ram+32)==1601 && load<uint16_t>(ram+46)==1);
    date(116444736000000000ull);
    assert(load<uint16_t>(ram+32)==1970 && load<uint16_t>(ram+46)==4);
    for(uint64_t day=0;day<146097;++day){
        auto ft=(day*86400000+86399999)*10000;
        date(ft+9999);
        assert(load<uint16_t>(ram+46)==(day+1)%7);
        assert(load<uint16_t>(ram+44)==999);
        assert(call(__imp__RtlTimeFieldsToTime,32,64)==1);
        assert(load<uint64_t>(ram+64)==ft);
    }
    // 1900 is not a leap year, 2000 is.
    put<uint16_t>(ram+32,1900);put<uint16_t>(ram+34,2);put<uint16_t>(ram+36,29);
    put<uint64_t>(ram+64,1234);
    assert(!call(__imp__RtlTimeFieldsToTime,32,64) && load<uint64_t>(ram+64)==1234);
    put<uint16_t>(ram+32,2000);
    assert(call(__imp__RtlTimeFieldsToTime,32,64));
    put<uint16_t>(ram+32,32767);
    assert(!call(__imp__RtlTimeFieldsToTime,32,64));
    put<uint16_t>(ram+32,2000);put<uint16_t>(ram+34,258);
    assert(!call(__imp__RtlTimeFieldsToTime,32,64));
    call(__imp__RtlFillMemoryUlong,96,15,0x1234abcd);
    assert(ram[96]==0x12 && ram[99]==0xcd && ram[108]==0);
    ram[100]=0;
    assert(call(__imp__RtlCompareMemoryUlong,96,12,0x1234abcd)==2);
    assert(!call(__imp__RtlCompareMemoryUlong,97,12,0x1234abcd));
    assert(call(__imp__RtlNtStatusToDosError,0xC0000022)==5);
    assert(call(__imp__RtlNtStatusToDosError,0x80070057)==87);
    assert(call(__imp__RtlNtStatusToDosError,0x12345678)==317);
    std::memcpy(ram+128,"aB\xdf",4);
    std::memcpy(ram+144,"Ab\xdf",4);
    assert(!call(__imp__RtlCompareStringN,128,3,144,3,1));
    assert(call(__imp__RtlCompareStringN,128,3,144,3,0));
    call(__imp__RtlInitAnsiString,160,128);
    assert(load<uint16_t>(ram+160)==3 && load<uint16_t>(ram+162)==4 &&
           load<uint32_t>(ram+164)==128);
    call(__imp__RtlInitAnsiString,160,0);
    assert(!load<uint64_t>(ram+160));
    assert(!call(__imp__RtlMultiByteToUnicodeN,128,11,180,128,4));
    assert(load<uint32_t>(ram+180)==8 && !std::memcmp(ram+128,"\0a\0B\0\xdf\0\0",8));
    call(__imp__RtlInitUnicodeString,160,128);
    assert(load<uint16_t>(ram+160)==6 && load<uint16_t>(ram+162)==8 &&
           load<uint32_t>(ram+164)==128);
    put<uint16_t>(ram+132,0x10A0);
    assert(!call(__imp__RtlUnicodeToMultiByteN,130,4,180,128,7));
    assert(load<uint32_t>(ram+180)==3 && !std::memcmp(ram+130,"aB?",3));
    assert(call(__imp__RtlMultiByteToUnicodeN,0xfffffffe,8,180,128,4)==0xc000000d);
    assert(call(__imp__RtlUnicodeToMultiByteN,0,4,180,128,8)==0xc000000d);
    std::puts("PASS 12 PPC time and utility imports, 146097 calendar days, BE buffers, range checks");
}
