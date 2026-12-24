// SPDX-License-Identifier: GPL-2.0-only
#include "usb_guitar.h"
#include "audio_route.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#ifdef __SWITCH2__
#include <cstdlib>
#include <filesystem>
#include <malloc.h>
#include <switch.h>
#include "startup_log.h"
#include "usb_host.h"
#endif

namespace band3::nx2 {
namespace {
std::mutex gate; // feeds and status
std::array<GuitarFeed, kUsbGuitars> feeds;
std::string status = "USB guitar: not started";
uint64_t connections = 0;

void SetStatus(std::string text) {
    std::lock_guard lock(gate);
    status = std::move(text);
}
void Feed(size_t index, input::HidInstrumentType type, const char* name, uint64_t now, const input::Gamepad360& state) {
    std::lock_guard lock(gate);
    auto& feed = feeds[index];
    if (!feed.state.connection) feed.connect(++connections, type, name, state, now);
    else feed.report(now, state);
}
void Unplug(size_t index) {
    std::lock_guard lock(gate);
    feeds[index].disconnect();
}
} // namespace

UsbGuitarState UsbGuitar(size_t index) {
    std::lock_guard lock(gate);
    return feeds[index].state;
}
input::Gamepad360 PollUsbGuitar(size_t index, uint64_t now, bool stage) {
    std::lock_guard lock(gate);
    return feeds[index].poll(now, stage);
}
void PrimeUsbGuitar(size_t index) {
    std::lock_guard lock(gate);
    feeds[index].prime();
}
std::string UsbGuitarStatus() {
    std::lock_guard lock(gate);
    return status;
}

#ifndef __SWITCH2__
void StartUsbGuitars() {}
bool StopUsbGuitars() { return true; }
void TestUsbGuitar(size_t index, input::HidInstrumentType type, uint64_t now, std::span<const uint8_t> report) {
    if (const auto state = GuitarReports(type).translate(report)) Feed(index, type, "PDP Riffmaster (PS5)", now, *state);
}
void TestUsbUnplug(size_t index) { Unplug(index); }
#else
namespace {
using Clock = std::chrono::steady_clock;
constexpr u64 kMs = 1'000'000;
constexpr u16 kPdp = 0x0E6F;
constexpr uint32_t kMinimumReport = 45; // up to the solo frets of a PS5 guitar
constexpr u32 kUrbs = 4, kSlot = 0x18;  // report slots of an endpoint
constexpr int kMaxFailures = 5;

Thread worker{};
std::atomic<bool> running{false}, stopping{false}, finished{false};
// Set when the console may still hold a transfer or an endpoint did not bind.
// A second bind can end its USB service, so USB is not used again.
bool broken = false;

uint64_t Millis() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(Clock::now().time_since_epoch()).count();
}
bool Stop() { return stopping.load(std::memory_order_acquire); }
void Note(const std::string& line) {
    try { startupLog.note("USB guitar: " + line); } catch (...) {}
}
std::string Code(Result rc) {
    char text[40];
    std::snprintf(text, sizeof text, "0x%X (%04u-%04u)", unsigned(rc), unsigned(2000 + R_MODULE(rc)), unsigned(R_DESCRIPTION(rc)));
    return text;
}
std::string Hex(const uint8_t* data, size_t size) {
    std::string out;
    char byte[4];
    for (size_t i = 0; i < size; ++i) {
        std::snprintf(byte, sizeof byte, "%02X", data[i]);
        if (i && i % 8 == 0) out += ' ';
        out += byte;
    }
    return out;
}
const char* Title(uint16_t vendor, uint16_t product) {
    for (const auto& known : input::KnownHidInstruments())
        if (known.vendor == vendor && known.product == product) return known.name;
    return "USB guitar";
}
u16 Word(const u8* p) { return u16(p[0] | p[1] << 8); }

// What the log says about one receiver while it is read.
class Monitor {
    input::HidInstrumentType type{};
    const char* name = "";
    uint64_t received = 0, translated = 0, started = 0, last = 0, summary = 0;
    uint32_t widest = 0;
    unsigned samples = 0, blanks = 0, raises = 0;
    uint8_t peak = 0;
    bool raised = false;
    uint8_t previous[5]{};
    uint8_t tilt[2]{255, 0}, whammy[2]{255, 0};
    std::optional<GuitarReports> reports;
public:
    void begin(input::HidInstrumentType kind, const char* title) {
        *this = {};
        type = kind;
        name = title;
        reports.emplace(kind);
        started = last = summary = Millis();
    }
    bool live() const { return translated != 0; }
    void accept(std::span<const uint8_t> data) {
        const auto now = Millis();
        if (received++) widest = std::max(widest, uint32_t(now - last));
        last = now;
        const auto state = reports->translate(data);
        if (state) {
            Feed(0, type, name, now, *state);
            ++translated;
        }
        if (state ? translated == 1 : ++blanks <= 2)
            Note(std::string(state ? "first report " : "report not used ") + std::to_string(data.size()) + " bytes " + Hex(data.data(), data.size()));
        if (now >= summary + 1000) {
            summary = now;
            SetStatus(live() ? std::string(name) + ": connected, " + rate() : std::string(name) + ": receiver found, turn the guitar on");
        }
        if (!state) return;
        const bool ps5 = type == input::HidInstrumentType::kPs5Guitar;
        const auto hold = [](uint8_t (&range)[2], uint8_t v) { range[0] = std::min(range[0], v); range[1] = std::max(range[1], v); };
        hold(whammy, data[ps5 ? 41 : 44]);
        const uint8_t angle = data[ps5 ? 42 : 45];
        hold(tilt, angle);
        // How far this guitar goes, and when it counts as raised.
        const auto guitar = UsbGuitar(0);
        const bool now_raised = guitar.live.thumb_ry > 16384;
        if (now_raised) peak = std::max(peak, angle);
        if (now_raised != raised && raises < 24) {
            ++raises;
            char text[80];
            if (now_raised) std::snprintf(text, sizeof text, "tilt raised at %u, held at %u", unsigned(angle), unsigned(guitar.tiltRest * 255.f + .5f));
            else std::snprintf(text, sizeof text, "tilt lowered at %u, highest %u", unsigned(angle), unsigned(peak));
            Note(text);
        }
        if (now_raised != raised) { raised = now_raised; if (!raised) peak = 0; }
        // A few raw samples of each new press document the layout. Later
        // ones would only cost card writes while a song plays.
        const size_t first = ps5 ? 8 : 5;
        const uint8_t press[5]{data[first], data[first + 1], data[first + 2], data[ps5 ? 43 : 46], data[ps5 ? 44 : 47]};
        if (translated > 1 && samples < 32 && std::memcmp(press, previous, sizeof press)) {
            ++samples;
            Note("press " + Hex(press, 5) + ", stick " + Hex(&data[1], 2) + ", pickup whammy tilt " + Hex(&data[ps5 ? 40 : 43], 3));
        }
        std::memcpy(previous, press, sizeof press);
    }
    std::string rate() const {
        const auto ms = std::max<uint64_t>(last - started, 1);
        return std::to_string(received * 1000 / ms) + " reports/s";
    }
    void end(const char* reason) const {
        char text[220];
        std::snprintf(text, sizeof text, "%s closed (%s), %llu reports, %s, longest gap %u ms, tilt %u-%u, whammy %u-%u",
            name, reason, static_cast<unsigned long long>(received), rate().c_str(), unsigned(widest),
            unsigned(tilt[0]), unsigned(tilt[1]), unsigned(whammy[0]), unsigned(whammy[1]));
        Note(text);
    }
};

// One receiver, in the order and with the limits of USB Pad:
// the filter names a brand and never all HID devices, which could take the
// console's own controllers. An endpoint is bound once. A transfer still
// under way is cancelled before its endpoint closes, and its memory is kept
// when the cancel is not confirmed.
class Receiver {
    Service root{}, client{}, interface{}, endpoint{};
    Handle state = INVALID_HANDLE, ready = INVALID_HANDLE;
    TransferMemory memory{};
    bool shared = false, pending = false;
    u8 *data = nullptr, *ring = nullptr;
    u32 id = 0;
    u16 packet = 0;
    u8 address = 0;
    u8 profile[usb::kProfileBytes]{};

    int reap(u32* bad, u64* moved) {
        int found = 0;
        *bad = 0;
        *moved = 0;
        for (u32 i = 0; i < kUrbs; ++i) {
            auto* slot = ring + i * kSlot;
            auto* key = reinterpret_cast<volatile u32*>(slot); // written last by the system
            if (!*key) continue;
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (const u32 result = *reinterpret_cast<volatile u32*>(slot + 4)) *bad = result;
            *moved += *reinterpret_cast<volatile u64*>(slot + 0x10);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            *key = 0;
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            ++found;
        }
        return found;
    }
public:
    u16 vendor = 0, product = 0, release = 0;
    const char* step = "";

    Result open(bool hidOnly) {
        usb::Filter filter{};
        filter.vendor = {1, 0, kPdp};
        if (hidOnly) filter.interfaceClass = {1, 3};
        step = "service";
        Result rc = usb::Open(&root);
        if (R_SUCCEEDED(rc)) { step = "domain"; rc = usb::ToDomain(&root); }
        if (R_SUCCEEDED(rc)) { step = "client"; rc = usb::OpenClient(&root, filter, &client); }
        if (R_SUCCEEDED(rc)) { step = "event"; rc = usb::StateEvent(&client, &state); }
        return rc;
    }
    // kNothingOffered until something is plugged in.
    Result look(u64 waitMs) {
        if (R_SUCCEEDED(svcWaitSynchronizationSingle(state, waitMs * kMs))) svcResetSignal(state);
        std::memset(profile, 0, sizeof profile);
        const Result rc = usb::Profile(&client, profile);
        if (R_FAILED(rc)) return rc;
        const u8* device = profile + 0x18;
        vendor = Word(device + 8);
        product = Word(device + 10);
        release = Word(device + 12);
        address = 0;
        packet = 0;
        for (int n = 0; n < 30; ++n) {
            const u8* e = profile + 0x36 + 8 * n;
            if (!e[0] || e[2] != 5 || (e[4] & 3) != 3 || !(e[3] & 0x80)) continue;
            const u16 bytes = Word(e + 5) & 0x7ff;
            if (bytes < kMinimumReport || bytes > 0x400) continue;
            address = e[3];
            packet = bytes;
            break;
        }
        return 0;
    }
    u32 offer() const { u32 v; std::memcpy(&v, profile, 4); return v; }
    bool usable() const { return offer() && address; }
    std::string describe() const {
        const u8* face = profile + 0x2a;
        char text[160];
        std::snprintf(text, sizeof text, "offered %04X:%04X release %04X, interface %u class %02X/%02X/%02X",
            unsigned(vendor), unsigned(product), unsigned(release), unsigned(face[2]), unsigned(face[5]), unsigned(face[6]), unsigned(face[7]));
        std::string out = text;
        for (int n = 0; n < 30; ++n) {
            const u8* e = profile + 0x36 + 8 * n;
            if (!e[0] || e[2] != 5) continue;
            std::snprintf(text, sizeof text, ", endpoint %02X type %u %u bytes interval %u",
                unsigned(e[3]), unsigned(e[4] & 3), unsigned(Word(e + 5) & 0x7ff), unsigned(e[7]));
            out += text;
        }
        return out;
    }
    Result start() {
        step = "acquire";
        Result rc = usb::Acquire(&client, offer(), &interface);
        if (R_FAILED(rc)) return rc;
        step = "endpoint";
        rc = usb::OpenEndpoint(&interface, address, kUrbs, &endpoint);
        if (R_FAILED(rc)) return rc;
        step = "memory";
        data = static_cast<u8*>(memalign(usb::kPage, usb::kPage));
        ring = static_cast<u8*>(memalign(usb::kPage, usb::kPage));
        if (!data || !ring) return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        std::memset(data, 0, usb::kPage);
        std::memset(ring, 0, usb::kPage);
        rc = tmemCreateFromMemory(&memory, ring, usb::kPage, Perm_Rw);
        if (R_FAILED(rc)) return rc;
        shared = true;
        step = "bind";
        rc = usb::Bind(&endpoint, data, usb::kPage, usb::kPage, memory.handle);
        if (R_FAILED(rc)) { broken = true; return rc; }
        step = "report event";
        return usb::EndpointEvent(&endpoint, &ready);
    }
    // 1: a report. 0: nothing yet. -1: the receiver is gone.
    int read(std::span<const uint8_t>* report, u64 waitMs) {
        if (!pending) {
            armDCacheFlush(data, usb::kPage);
            svcResetSignal(ready);
            if (R_FAILED(usb::Submit(&endpoint, 0, packet, &id))) return -1;
            pending = true;
        }
        if (R_FAILED(svcWaitSynchronizationSingle(ready, waitMs * kMs))) return 0;
        svcResetSignal(ready);
        u32 bad;
        u64 moved;
        if (!reap(&bad, &moved)) return 0;
        pending = false;
        if (bad) return -1;
        armDCacheFlush(data, usb::kPage);
        *report = {data, size_t(std::min<u64>(moved, packet))};
        return 1;
    }
    void close() {
        if (pending) {
            const Result rc = usb::Cancel(&endpoint, id);
            const auto end = Millis() + 2000;
            while (R_SUCCEEDED(rc) && pending && Millis() < end) {
                u32 bad;
                u64 moved;
                svcWaitSynchronizationSingle(ready, 100 * kMs);
                svcResetSignal(ready);
                if (reap(&bad, &moved)) pending = false;
            }
            if (pending) { broken = true; Note("a transfer did not end, " + Code(rc)); }
        }
        usb::Close(&endpoint);
        if (shared) tmemClose(&memory);
        if (ready != INVALID_HANDLE) svcCloseHandle(ready);
        if (!pending) { std::free(data); std::free(ring); }
        usb::Close(&interface);
        if (state != INVALID_HANDLE) svcCloseHandle(state);
        usb::Close(&client);
        usb::Close(&root);
        *this = {};
    }
};

void Rest(int ms) {
    for (; ms > 0 && !Stop(); ms -= 50) svcSleepThread(50 * kMs);
}

// Nothing but the guitar's own controller interface is of use. When the
// console offers none, say what else it knows from the same maker: that tells
// a missing receiver from one the console keeps for itself.
void Survey() {
    Receiver any;
    const Result rc = any.open(false);
    if (R_FAILED(rc)) Note("survey stopped at the " + std::string(any.step) + ", " + Code(rc));
    else {
        const auto until = Millis() + 1000;
        Result found = usb::kNothingOffered;
        while (!Stop() && R_FAILED(found) && Millis() < until) found = any.look(100);
        Note(R_SUCCEEDED(found) ? "no controller interface is free, but " + any.describe() : "no PDP device is on offer, " + Code(found));
    }
    any.close();
}

void Serve() {
    static Monitor monitor;
    int failures = 0, surveys = 0;
    u32 noted = 0;
    std::string problem;
    SetStatus("USB guitar: opening the USB service");
    while (!Stop() && failures < kMaxFailures && !broken) {
        Receiver receiver;
        Result rc = receiver.open(true);
        if (R_FAILED(rc)) {
            const auto text = std::string(receiver.step) + ", " + Code(rc);
            receiver.close();
            if (text != problem) Note("the USB service failed at the " + text);
            problem = text;
            SetStatus("USB guitar: USB service failed at the " + text);
            ++failures;
            Rest(3000);
            continue;
        }
        if (!surveys && !noted) Note("USB service ready");
        SetStatus("USB guitar: no receiver found");
        const auto since = Millis();
        bool offered = false, survey = false;
        while (!Stop() && !offered && !survey) {
            rc = receiver.look(100);
            if (R_SUCCEEDED(rc)) {
                if (receiver.offer() != noted) Note(receiver.describe());
                noted = receiver.offer();
                const auto type = input::IdentifyHidInstrument(receiver.vendor, receiver.product, receiver.release);
                offered = receiver.usable() && (type == input::HidInstrumentType::kPs5Guitar || type == input::HidInstrumentType::kPs4Guitar);
                if (offered) monitor.begin(*type, Title(receiver.vendor, receiver.product));
                else {
                    SetStatus("USB guitar: a PDP device is plugged in, but not a known guitar");
                    Rest(1000);
                }
            } else if (rc != usb::kNothingOffered) {
                const auto text = "look, " + Code(rc);
                if (text != problem) Note("the USB service failed at the " + text);
                problem = text;
                ++failures;
                break;
            } else survey = surveys < 2 && Millis() - since > 8000;
        }
        if (offered) {
            rc = receiver.start();
            if (R_FAILED(rc)) {
                const auto text = std::string(receiver.step) + ", " + Code(rc);
                Note("the receiver did not open, " + text);
                SetStatus("USB guitar: the receiver did not open  /  " + text);
                ++failures;
            } else {
                Note("receiver opened");
                AudioRouteGuitar(true);
                SetStatus("USB guitar: receiver found, turn the guitar on");
                const char* reason = "exit";
                while (!Stop()) {
                    std::span<const uint8_t> report;
                    const int got = receiver.read(&report, 100);
                    if (got < 0) { reason = "unplugged or asleep"; break; }
                    if (got) monitor.accept(report);
                }
                failures = monitor.live() ? 0 : failures + 1;
                Unplug(0);
                AudioRouteGuitar(false);
                monitor.end(reason);
            }
        }
        receiver.close();
        if (survey) { ++surveys; Survey(); }
        else Rest(500);
    }
    if (!Stop()) {
        Note(broken ? "stopped to keep the console's USB service safe" : "gave up after repeated failures");
        if (broken) SetStatus("USB guitar: stopped, restart the game to try again");
    }
}
void Main(void*) {
    try { Serve(); } catch (const std::exception& e) { Note(std::string("stopped, ") + e.what()); } catch (...) {}
    finished.store(true, std::memory_order_release);
}
} // namespace

void StartUsbGuitars() {
    if (running.load()) return;
    std::error_code ec;
    if (std::filesystem::exists(startupLog.path.parent_path() / "no-usb-guitar.flag", ec)) {
        Note("off, no-usb-guitar.flag is present");
        SetStatus("USB guitar: off (no-usb-guitar.flag)");
        return;
    }
    stopping = finished = false;
    // Its own core, away from the title. A report costs a few microseconds
    // and must not wait for a music or movie worker.
    auto rc = threadCreate(&worker, Main, nullptr, nullptr, 96 * 1024, 0x2c, 3);
    if (R_FAILED(rc)) rc = threadCreate(&worker, Main, nullptr, nullptr, 96 * 1024, 0x2c, -2);
    if (R_SUCCEEDED(rc)) {
        rc = threadStart(&worker);
        if (R_FAILED(rc)) threadClose(&worker);
    }
    if (R_FAILED(rc)) {
        Note("no thread, " + Code(rc));
        SetStatus("USB guitar: could not start  /  " + Code(rc));
        return;
    }
    running = true;
}
bool StopUsbGuitars() {
    if (!running.load()) return true;
    stopping.store(true, std::memory_order_release);
    for (int i = 0; i < 400 && !finished.load(std::memory_order_acquire); ++i) svcSleepThread(10'000'000);
    if (!finished.load(std::memory_order_acquire)) {
        Note("the USB service never answered");
        return false;
    }
    threadWaitForExit(&worker);
    threadClose(&worker);
    running = false;
    return !broken;
}
#endif
} // namespace band3::nx2
