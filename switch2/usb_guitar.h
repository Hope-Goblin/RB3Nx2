// SPDX-License-Identifier: GPL-2.0-only
// USB Rock Band guitars, read straight from their receiver. The console's own
// controller service does not know them, so they never become an npad.
#pragma once
#include "pad_history.h"
#include "src/Input/hid_instrument_types.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace band3::nx2 {

inline constexpr size_t kUsbGuitars = 1;

struct UsbGuitarState {
    uint64_t connection = 0; // 0 while no guitar is answering
    input::HidInstrumentType type = input::HidInstrumentType::kPs5Guitar;
    const char* name = "USB guitar";
    input::Gamepad360 live{};
    // As the guitar measures it. live has the switch made from it.
    float tilt = 0, tiltRest = 0;
};

// Turns the reports of one receiver into Xbox 360 guitar state. Adds what the
// shared translator leaves out: the headstock stick for menus and the P1
// button (stick click or touchpad), which is the Riffmaster's overdrive key.
class GuitarReports {
    input::HidInstrumentTranslator translator;
    bool ps5;
public:
    explicit GuitarReports(input::HidInstrumentType type)
        : translator(type), ps5(type == input::HidInstrumentType::kPs5Guitar) {}
    std::optional<input::Gamepad360> translate(std::span<const uint8_t> report) {
        // A receiver whose guitar is off can answer with an empty report. Its
        // zero hat would read as a held strum.
        if (report.size() < 45 || report[0] != 1 ||
            std::all_of(report.begin() + 1, report.end(), [](uint8_t b) { return !b; })) return {};
        auto state = translator.Translate(report);
        if (!state) return {};
        using namespace input::xbox;
        const size_t buttons = ps5 ? 9 : 6;
        if ((report[buttons] & 0x80) || (report[buttons + 1] & 2)) state->buttons |= kBack;
        // Left and right only: up and down on the stick would strum.
        if (!(state->buttons & (kDpadLeft | kDpadRight))) {
            if (report[1] < 40) state->buttons |= kDpadLeft;
            if (report[1] > 215) state->buttons |= kDpadRight;
        }
        return state;
    }
};

// The game fires overdrive when the tilt axis stays above 93% for twelve
// frames, which suits guitars with a tilt switch. A Riffmaster measures the
// angle: about 65% as it is held to play and rarely 93% with the neck up. So
// compare with the way this player holds it, and send a clear on or off.
class TiltSwitch {
    float rest = 0;               // slow average while playing, 0 before the first reading
    uint64_t last = 0, since = 0; // time of the last reading, start of the raised one
    uint64_t until = 0;           // earliest end of a raise the game has to see
    bool on = false;
public:
    static constexpr float kRise = 40, kLowest = 185, kAlways = 232, kDrop = 18;
    static constexpr unsigned kSettleMs = 60, kHoldMs = 350;
    float resting() const { return rest; }
    // Where a raise starts from the present rest.
    float threshold() const { return std::clamp(rest + kRise, kLowest, kAlways); }
    bool update(uint64_t now, uint8_t raw) {
        const float value = raw;
        if (!raw && !on) return false;       // a receiver without its guitar
        if (!rest) rest = std::min(value, 180.f);
        const float limit = threshold() - (on ? kDrop : 0.f);
        const auto elapsed = std::min<uint64_t>(last ? now - last : 0, 100);
        last = now;
        if (value >= limit) {
            if (!since) since = now;
            if (!on && now - since >= kSettleMs) { on = true; until = now + kHoldMs; }
        } else {
            since = 0;
            if (on && now >= until) on = false;
            // Three seconds to follow a new way of holding it.
            if (!on) rest += (value - rest) * float(elapsed) / 3000.f;
        }
        return on;
    }
};

// Reports arrive on the USB thread at their own rate. Presses are queued like
// the pads' so a slow frame cannot lose a strum. Whammy and tilt stay live.
class GuitarFeed {
    PadHistory history;
    TiltSwitch lift;
    void settle(uint64_t now) {
        state.tilt = std::max(0.f, float(state.live.thumb_ry) / 32767.f);
        const bool raised = lift.update(now, uint8_t(state.tilt * 255.f + .5f));
        state.live.thumb_ry = raised ? 32767 : 0;
        state.tiltRest = lift.resting() / 255.f;
    }
public:
    UsbGuitarState state;
    // The solo flag says which fret row is held. Keep it beside the frets
    // instead of in the queue, where it would split a chord from its strum.
    static uint16_t queued(uint16_t bits) { return bits & ~input::xbox::kLeftThumb; }
    void connect(uint64_t id, input::HidInstrumentType type, const char* name, const input::Gamepad360& first, uint64_t now) {
        state = {id, type, name, first};
        lift = {};
        settle(now);
        history.connect(queued(first.buttons));
    }
    void report(uint64_t now, const input::Gamepad360& next) {
        history.observe(now, queued(next.buttons));
        state.live = next;
        settle(now);
    }
    void disconnect() { *this = {}; }
    void prime() { history.connect(queued(state.live.buttons)); }
    input::Gamepad360 poll(uint64_t now, bool stage) {
        using namespace input::xbox;
        auto out = state.live;
        out.buttons = history.poll(now, stage, false);
        constexpr auto frets = kButtonA | kButtonB | kButtonX | kButtonY | kLeftShoulder;
        if (out.buttons & frets) out.buttons |= state.live.buttons & kLeftThumb;
        return out;
    }
};

// Everything below is safe to call from the launcher and from the game.
void StartUsbGuitars();
// False if the USB service never answered. The process should then exit
// instead of returning to the menu that loaded it.
bool StopUsbGuitars();
UsbGuitarState UsbGuitar(size_t index);
input::Gamepad360 PollUsbGuitar(size_t index, uint64_t now, bool stage);
void PrimeUsbGuitar(size_t index);
// One line for the controller test page and the log.
std::string UsbGuitarStatus();

#ifndef __SWITCH2__
// Tests stand in for the receiver.
void TestUsbGuitar(size_t index, input::HidInstrumentType type, uint64_t now, std::span<const uint8_t> report);
void TestUsbUnplug(size_t index);
#endif

} // namespace band3::nx2
