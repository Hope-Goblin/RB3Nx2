// SPDX-License-Identifier: GPL-2.0-only
// The sound report against a pretend console. Built natively:
// g++ -std=c++23 -D__SWITCH2__ -Iswitch2/tests/mock_usb -Iswitch2 -I. switch2/tests/audio_route_test.cpp
#undef NDEBUG
#include "audio_route.cpp"
#include <cassert>
#include <cstring>
#include <functional>
#include <vector>
using namespace band3::nx2;
static u32 active = 4; static Result allowed = 0; static int opened = 0; static uint64_t ms = 0, limit = 0;
static std::vector<std::pair<uint64_t, std::function<void()>>> script;
static Service audctl{};
Result threadCreate(Thread*, void(*)(void*), void*, void*, size_t, int, int) { return 0; }
Result threadStart(Thread*) { return 0; } Result threadClose(Thread*) { return 0; } Result threadWaitForExit(Thread*) { return 0; }
void svcSleepThread(s64 ns) {
    ms += uint64_t(ns / 1'000'000);
    while (!script.empty() && script.front().first <= ms) { script.front().second(); script.erase(script.begin()); }
    if (ms >= limit) stopping = true;
}
Result audctlInitialize() { if (!allowed) ++opened; return allowed; }
void audctlExit() { --opened; }
Service* audctlGetServiceSession() { return &audctl; }
// Reading is all this may do. No other command is declared or accepted.
Result mockDispatch(Service* s, u32 command, void* out, size_t size) {
    assert(s == &audctl && command == 32 && size == 4 && opened == 1);
    std::memcpy(out, &active, 4); return 0;
}
static std::string Run(uint64_t until) {
    ms = 0; limit = until; stopping = false; guitar = false;
    std::filesystem::remove(startupLog.path);
    Main(nullptr);
    assert(!opened && AudioRouteTarget().empty() && !AudioRouteOnGuitar() && script.empty());
    std::ifstream f(startupLog.path); return {std::istreambuf_iterator<char>(f), {}};
}
int main() {
    startupLog.path = std::filesystem::temp_directory_path() / "nx2-audio-route-test.log";
    script = {{1000, [] { assert(AudioRouteTarget().empty()); AudioRouteGuitar(true); }},
              {2000, [] { assert(AudioRouteOnGuitar() && AudioRouteTarget() == "USB headset"); active = 1; }},
              {3000, [] { assert(!AudioRouteOnGuitar() && AudioRouteTarget() == "Console speakers"); active = 9; }},
              {4000, [] { assert(AudioRouteTarget() == "Unknown"); active = 3; }},
              {5000, [] { assert(AudioRouteTarget() == "TV"); AudioRouteGuitar(false); }},
              {6000, [] { assert(AudioRouteTarget().empty()); }}};
    auto log = Run(7000); std::printf("%s", log.c_str());
    assert(log.find("plays on: USB headset") < log.find("plays on: Console speakers"));
    allowed = 0x1015; script = {{0, [] { AudioRouteGuitar(true); }}};
    log = Run(9000); assert(log.find("0x1015 (2021-0008)") != log.npos && log.find("0x1015") == log.rfind("0x1015"));
    allowed = 0; assert(Run(3000).empty());
    std::puts("audio route ok");
}
