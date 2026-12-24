// SPDX-License-Identifier: GPL-2.0-only
// The console's USB guitar thread against a pretend usb:hs. After every run
// nothing may stay open, bound or pressed. Built natively with -D__SWITCH2__:
// g++ -std=c++23 -D__SWITCH2__ -Iswitch2/tests/mock_usb -Iswitch2 -I. -Isrc
//     switch2/tests/usb_guitar_test.cpp src/Input/{hid_instrument_types,gip_instruments,ps3_instruments,ps4_instruments,instruments}.cpp
#undef NDEBUG
#include <cassert>
#include <chrono>
#include <fstream>
#include <filesystem>
#include <string>
#include <thread>
#include <mutex>
static uint64_t clockNs = 1'000'000'000;
namespace std::chrono {
struct fake_clock {
    using duration = nanoseconds; using rep = duration::rep; using period = duration::period;
    using time_point = chrono::time_point<fake_clock>; static constexpr bool is_steady = true;
    static time_point now() { return time_point(duration(clockNs += 700)); }
};
}
#define steady_clock fake_clock
#include "../usb_guitar.cpp"
// The sound follows the receiver, and never stays behind it.
static bool routed = false; static int routes = 0;
void band3::nx2::AudioRouteGuitar(bool on) { assert(on != routed); routed = on; routes += on; }
#undef steady_clock
#include <cassert>
#include <cstdlib>
#include <functional>
#include <vector>

using namespace band3::nx2;
namespace xb = band3::input::xbox;
namespace {
struct Plug { int from, to; };
std::vector<Plug> plugs;
int guitarOn = 0, stopAt = 0, calls = 0, failAt = 0, failLength = 0;
int opened = 0, handles = 0, memories = 0, transfers = 0;
u16 product = 0x0249;
bool cancelDead = false, onlyAudio = false;
const char* failed = nullptr;
uint64_t t0 = 0;
struct { bool on, pending; int binds; u32 id, plug; u64 due; u8 *data, *ring; } ep;
std::function<void(std::array<u8, 64>&, int)> play;
int ms() { return int((clockNs - t0) / 1'000'000); }
int plugged() { for (size_t i = 0; i < plugs.size(); ++i) if (ms() >= plugs[i].from && ms() < plugs[i].to) return int(i) + 1; return 0; }
void advance(u64 ns) { clockNs += ns; if (ms() >= stopAt) stopping = true; }
bool fail(const char* name) {
    ++calls;
    if (!failAt || calls < failAt || calls >= failAt + failLength) return false;
    if (!failed) failed = name;
    return true;
}
Result make(Service* s) { assert(!s->open); s->open = 1; ++opened; return 0; }
void finish(u32 result, u64 bytes) {
    std::memcpy(ep.ring + 4, &result, 4); std::memcpy(ep.ring + 16, &bytes, 8); std::memcpy(ep.ring, &ep.id, 4);
    ep.pending = false;
}
u8* lastRing = nullptr;
}
#define MAY_FAIL(n) do { if (fail(n)) return 0x1015; } while (0)
Result threadCreate(Thread*, void(*)(void*), void*, void*, size_t, int, int) { return 1; }
Result threadStart(Thread*) { return 0; } Result threadClose(Thread*) { return 0; } Result threadWaitForExit(Thread*) { return 0; }
void svcSleepThread(s64 ns) { advance(u64(ns)); }
void armDCacheFlush(void*, size_t) {}
Result svcResetSignal(Handle h) { assert(h); return 0; }
Result svcCloseHandle(Handle h) { assert(h); --handles; return 0; }
Result tmemCreateFromMemory(TransferMemory* t, void* p, size_t n, u32) { MAY_FAIL("memory"); assert(!(uintptr_t(p) & 0xfff) && n == 0x1000); lastRing = static_cast<u8*>(p); t->handle = 99; ++memories; return 0; }
Result tmemClose(TransferMemory* t) { assert(t->handle == 99); --memories; return 0; }
Result svcWaitSynchronizationSingle(Handle h, u64 ns) {
    assert(h == 10 || h == 20);
    if (h == 10 || !ep.pending) { advance(ns); return 0xEA01; }
    if (plugged() != int(ep.plug)) {
        advance(5'000'000);
        if (cancelDead) { advance(ns); return 0xEA01; }
        finish(0x8C, 0); return 0;
    }
    if (ep.due > clockNs + ns) { advance(ns); return 0xEA01; }
    if (ep.due > clockNs) advance(ep.due - clockNs);
    if (fail("transfer")) { finish(0x1234, 0); return 0; }
    std::array<u8, 64> r{};
    if (ms() >= guitarOn) {
        const bool ps5 = product == 0x0249;
        r[0] = 1; r[1] = r[2] = r[3] = r[4] = 128; r[ps5 ? 8 : 5] = ps5 ? 15 : 8;
        if (play) play(r, ms());
    }
    std::memcpy(ep.data, r.data(), 64);
    ++transfers;
    finish(0, 64);
    return 0;
}
namespace band3::nx2::usb {
Result Open(Service* s) { MAY_FAIL("open"); return make(s); }
Result ToDomain(Service* s) { assert(s->open); MAY_FAIL("domain"); return 0; }
static bool wide = false;
Result OpenClient(Service* r, const Filter& f, Service* c) {
    // Never every HID device: that could take the console's own controllers.
    assert(r->open && f.vendor.present && f.vendor.value == 0x0E6F);
    MAY_FAIL("client"); wide = !f.interfaceClass.present; assert(wide || f.interfaceClass.value == 3); return make(c);
}
Result StateEvent(Service* c, Handle* h) { assert(c->open); MAY_FAIL("event"); *h = 10; ++handles; return 0; }
Result Profile(Service* c, u8 (&p)[kProfileBytes]) {
    assert(c->open); MAY_FAIL("profile");
    const int n = plugged();
    if (!n || (onlyAudio && !wide)) return kNothingOffered;
    p[0] = u8(n); p[0x20] = 0x6F; p[0x21] = 0x0E; p[0x22] = u8(product); p[0x23] = u8(product >> 8);
    p[0x2a] = 9; p[0x2c] = 3; p[0x2f] = onlyAudio ? 1 : 3;
    u8* e = p + 0x36; // The OUT endpoint first.
    const u8 in[8] = {1, 7, 5, 0x84, 3, 64, 0, 4}, out[8] = {1, 7, 5, 0x03, 3, 64, 0, 4};
    std::memcpy(e, out, 8); std::memcpy(e + 8 * 15, in, 8);
    return 0;
}
Result Acquire(Service* c, u32 id, Service* i) { assert(c->open && id && !wide); MAY_FAIL("acquire"); ep.plug = id; return make(i); }
Result OpenEndpoint(Service* i, u8 a, u32 urbs, Service* e) { assert(i->open && a == 0x84 && urbs == 4 && !ep.on); MAY_FAIL("endpoint"); ep.on = true; ep.binds = 0; ep.pending = false; return make(e); }
Result Bind(Service* e, void* d, u32 a, u32 b, Handle m) { assert(e->open && m == 99 && a == 0x1000 && b == 0x1000 && !ep.binds++); MAY_FAIL("bind"); ep.data = static_cast<u8*>(d); ep.ring = lastRing; return 0; }
Result EndpointEvent(Service* e, Handle* h) { assert(e->open); MAY_FAIL("report event"); *h = 20; ++handles; return 0; }
Result Submit(Service* e, u32 offset, u32 bytes, u32* id) { static u32 next = 0; assert(e->open && !ep.pending && !offset && bytes == 64); MAY_FAIL("submit"); ep.pending = true; ep.id = *id = ++next; ep.due = clockNs + 4'000'000; return 0; }
Result Cancel(Service* e, u32 id) { assert(e->open && ep.pending && ep.id == id); MAY_FAIL("cancel"); if (!cancelDead) { const auto keep = ep.id; finish(0x99, 0); ep.id = keep; ep.pending = true; ep.due = clockNs; } return 0; }
void Close(Service* s) { if (!s->open) return; s->open = 0; --opened; if (opened <= 3) ep.on = false; }
}
static void Run(int until, int at = 0, int length = 0) {
    t0 = clockNs; stopAt = until; calls = 0; failAt = at; failLength = length; failed = nullptr;
    opened = handles = memories = transfers = 0; ep = {}; stopping = false; broken = false;
    Main(nullptr);
    if (opened || handles || memories) { std::printf("LEFT OPEN after %s, stop %d: %d %d %d\n", failed ? failed : "-", until, opened, handles, memories); std::exit(1); }
    assert(!UsbGuitar(0).connection && !UsbGuitar(0).live.buttons && !routed);
}
int main() {
    const auto folder = std::filesystem::temp_directory_path() / "nx2-usb-guitar-test";
    std::filesystem::create_directories(folder);
    const auto text = [&] { std::ifstream f(startupLog.path); return std::string(std::istreambuf_iterator<char>(f), {}); };
    const auto fresh = [&](const char* name) { startupLog.path = folder / name; std::filesystem::remove(startupLog.path); };
    const auto has = [&](const char* s) { return text().find(s) != std::string::npos; };

    // Plugged in at 2 s, guitar on at 5 s, pulled out and back, and a chord.
    fresh("play.log"); plugs = {{2000, 12000}, {15000, 30000}}; guitarOn = 5000;
    uint16_t seen = 0; std::string shown; uint64_t first = 0, second = 0;
    play = [&](std::array<u8, 64>& r, int t) {
        const auto g = UsbGuitar(0); seen |= g.live.buttons;
        if (g.connection) { if (!first) first = g.connection; else if (g.connection != first) second = g.connection; }
        if (t > 8000 && t < 9000) { r[43] = 5; if (t > 8500) r[8] = 4; }
        if (t == 11000 || t == 11001 || t == 11002) shown = UsbGuitarStatus();
        r[41] = u8(t / 100); r[42] = 90;
    };
    Run(20000);
    assert(seen == (xb::kButtonA | xb::kButtonY | xb::kDpadDown) && first && second && second != first && routes == 2);
    assert(shown.find("PDP Riffmaster (PS5): connected") == 0 || shown.empty());
    assert(has("USB service ready") && has("offered 0E6F:0249") && has("receiver opened") && has("first report 64 bytes 01") && has("unplugged or asleep") && has("(exit)"));
    std::printf("%s", text().c_str());

    fresh("ps4.log"); product = 0x024A; play = nullptr; guitarOn = 0; plugs = {{0, 99999}};
    Run(5000); assert(has("PDP Riffmaster (PS4)") && transfers > 500); product = 0x0249;

    fresh("drums.log"); product = 0x0174; Run(6000); assert(!transfers && has("offered 0E6F:0174") && !has("receiver opened")); product = 0x0249;

    // The console keeps the controller interface: the log has to say so.
    fresh("audio.log"); onlyAudio = true; Run(30000); onlyAudio = false;
    assert(!transfers && has("no controller interface is free, but offered 0E6F:0249"));
    fresh("none.log"); plugs = {}; Run(40000); assert(has("no PDP device is on offer") && UsbGuitarStatus() == "USB guitar: no receiver found");

    // Refused for good: five tries, one log line, and the thread ends itself.
    fresh("refused.log"); Run(120000, 1, 1 << 30);
    assert(calls == 5 && has("service, 0x1015 (2021-0008)") && has("gave up") && text().find("failed at") == text().rfind("failed at"));
    assert(UsbGuitarStatus().find("0x1015") != std::string::npos);

    // A transfer that never ends keeps its memory and stops USB for good.
    fresh("dead.log"); plugs = {{500, 3000}}; cancelDead = true; Run(20000); cancelDead = false;
    assert(broken && has("a transfer did not end")); broken = false;
    // Nor is a failed bind repeated.
    fresh("bind.log"); plugs = {{0, 99999}}; Run(9000); int bind = 0;
    for (int i = 1; i < 40 && !bind; ++i) { Run(9000, i, 1); if (failed && !std::strcmp(failed, "bind")) bind = i; }
    assert(bind && broken);

    // Every call fails in turn, once or for long, and every moment to stop.
    startupLog.path.clear(); plugs = {{600, 1400}, {2600, 9999}}; int runs = 0;
    Run(3200); const int total = calls;
    for (int i = 1; i <= total; ++i) for (int n = 1; n <= 1000; n *= 10) { Run(3200, i, n); ++runs; }
    for (int stop = 0; stop <= 4000; stop += 7) { Run(stop); ++runs; }
    std::printf("PASS USB guitar service, %d runs with a failure or an early stop, all closed\n", runs);
}
