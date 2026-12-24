// SPDX-License-Identifier: GPL-2.0-only
#include "audio_route.h"
#include "startup_log.h"
#include <atomic>
#include <iterator>
#ifdef __SWITCH2__
#include <switch.h>
#endif

namespace band3::nx2 {
namespace {
constexpr unsigned kUsb = 4;
constexpr const char* kNames[] = {"None", "Console speakers", "Headphones", "TV", "USB headset", "Bluetooth"};
std::atomic<bool> guitar{false};
std::atomic<unsigned> target{0};
const char* Name(unsigned t) { return t < std::size(kNames) ? kNames[t] : "Unknown"; }
} // namespace
void AudioRouteGuitar(bool present) { guitar.store(present, std::memory_order_release); }
std::string AudioRouteTarget() {
    const auto now = target.load(std::memory_order_acquire);
    return now ? Name(now) : "";
}
bool AudioRouteOnGuitar() { return target.load(std::memory_order_acquire) == kUsb; }

#ifndef __SWITCH2__
void StartAudioRoute() {}
bool StopAudioRoute() { return true; }
void TestAudioRoute(unsigned now) { target = now; }
#else
namespace {
Thread worker{};
std::atomic<bool> running{false}, stopping{false}, finished{false};

void Note(const std::string& line) {
    try { startupLog.note("Audio route: " + line); } catch (...) {}
}
std::string Code(Result rc) {
    char text[40];
    std::snprintf(text, sizeof text, "0x%X (%04u-%04u)", unsigned(rc), unsigned(2000 + R_MODULE(rc)), unsigned(R_DESCRIPTION(rc)));
    return text;
}
// GetActiveOutputTarget. libounce refuses its own call when it was not told
// the system version.
Result Active(u32* out) {
    struct { u32 target; } reply{};
    const Result rc = serviceDispatchOut(audctlGetServiceSession(), 32, reply);
    *out = R_SUCCEEDED(rc) ? reply.target : 0;
    return rc;
}
void Main(void*) {
    bool open = false;
    u32 shown = 0;
    Result problem = 0;
    while (!stopping.load(std::memory_order_acquire)) {
        u32 now = 0;
        if (guitar.load(std::memory_order_acquire)) {
            Result rc = open ? 0 : audctlInitialize();
            if (R_SUCCEEDED(rc)) { open = true; rc = Active(&now); }
            if (R_FAILED(rc) && rc != problem) Note("the console does not tell, " + Code(rc));
            problem = rc;
            if (now && now != shown) Note(std::string("guitar plugged in, the console plays on: ") + Name(now));
        }
        shown = now;
        target.store(now, std::memory_order_release);
        svcSleepThread(500'000'000);
    }
    if (open) audctlExit();
    target.store(0, std::memory_order_release);
    finished.store(true, std::memory_order_release);
}
} // namespace

void StartAudioRoute() {
    if (running.load()) return;
    stopping = finished = false;
    auto rc = threadCreate(&worker, Main, nullptr, nullptr, 96 * 1024, 0x2c, 3);
    if (R_FAILED(rc)) rc = threadCreate(&worker, Main, nullptr, nullptr, 96 * 1024, 0x2c, -2);
    if (R_FAILED(rc)) { Note("no thread, " + Code(rc)); return; }
    if (R_FAILED(rc = threadStart(&worker))) { threadClose(&worker); Note("no thread, " + Code(rc)); return; }
    running = true;
}
bool StopAudioRoute() {
    if (!running.load()) return true;
    stopping.store(true, std::memory_order_release);
    for (int i = 0; i < 400 && !finished.load(std::memory_order_acquire); ++i) svcSleepThread(10'000'000);
    if (!finished.load(std::memory_order_acquire)) {
        Note("audio control never answered");
        return false;
    }
    threadWaitForExit(&worker);
    threadClose(&worker);
    running = false;
    return true;
}
#endif
} // namespace band3::nx2
