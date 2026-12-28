// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "src/Input/instruments.h"
#include <array>
#include <cstdlib>

namespace band3::nx2 {

// ZL/ZR are digital on these pads. Reserve the two unused XInput bits
// inside the sample queue only and publish them on the trigger axes.
inline constexpr uint16_t kSampleZL=0x0400, kSampleZR=0x0800;
inline uint16_t GamepadSample(uint16_t buttons, bool zl, bool zr) {
    return buttons | (zl?kSampleZL:0) | (zr?kSampleZR:0);
}
template<class P> inline void ReadGamepadSample(P& pad, uint16_t bits) {
    pad.zl=(bits&kSampleZL)!=0;
    pad.zr=(bits&kSampleZR)!=0;
    pad.buttons=bits&~(kSampleZL|kSampleZR);
}

// Instruments have digital navigation. Keep a physical strum/direction
// authoritative and map the dominant stick axis on every controller style.
inline uint16_t InstrumentButtons(uint16_t buttons, int16_t x, int16_t y) {
    using namespace input::xbox;
    if (buttons & (kDpadUp | kDpadDown | kDpadLeft | kDpadRight)) return buttons;
    constexpr int threshold = (7849 + 32767) / 2;
    if (std::abs(int(y)) >= std::abs(int(x))) {
        if (y > threshold) buttons |= kDpadUp;
        if (y < -threshold) buttons |= kDpadDown;
    } else {
        if (x > threshold) buttons |= kDpadRight;
        if (x < -threshold) buttons |= kDpadLeft;
    }
    return buttons;
}

// One latch per physical stick, before sampling edges. A held flick can
// drift across the press threshold or the diagonal without a second strum.
class StickDirection {
    uint16_t held{};
public:
    uint16_t sample(uint16_t buttons, int16_t x, int16_t y) {
        using namespace input::xbox;
        if (buttons & (kDpadUp | kDpadDown | kDpadLeft | kDpadRight)) {
            held = 0;
            return buttons;
        }
        const auto candidate = InstrumentButtons(0, x, y);
        if (held && candidate != held) {
            constexpr int release = 16000, axisMargin = 2048;
            const bool vertical = held & (kDpadUp | kDpadDown);
            int along = vertical ? y : x;
            if (held & (kDpadDown | kDpadLeft)) along = -along;
            const int across = std::abs(vertical ? int(x) : int(y));
            // A reversal or a firmly dominant perpendicular axis switches
            // immediately, without inserting a synthetic neutral sample.
            if (along >= release && (!candidate || across <= along + axisMargin))
                return buttons | held;
        }
        held = candidate;
        return buttons | held;
    }
};

// Guitars send their whammy bar on the right stick, to the left. One made for
// the Switch rests in the centre. An Xbox 360 guitar behind an adapter rests at
// the far left instead, which would read as a whammy bar that is always down
// and as a menu direction that is always held. Learn which one this is, and
// give both as centre to left.
class WhammyRest {
    uint64_t since{};
    int8_t zone{};      // 1 far left, 2 centre, 0 anywhere else
    bool left{}, known{};
public:
    static constexpr uint64_t kFirstMs = 300, kLaterMs = 4000;
    bool restsLeft() const { return left; }
    int16_t sample(uint64_t now, int16_t x) {
        const int8_t at = x < -30000 ? 1 : std::abs(int(x)) < 4000 ? 2 : 0;
        if (at != zone) { zone = at; since = now; }
        const auto held = now - since;
        // A whammy bar is not held down for seconds, and a report can come
        // late. So the first choice is quick and can still be corrected.
        if (zone == 2 && held >= kFirstMs) { left = false; known = true; }
        if (zone == 1 && held >= (known && !left ? kLaterMs : kFirstMs)) { left = true; known = true; }
        return left ? int16_t(-(int(x) + 32768) / 2) : x;
    }
};

// Collect changes independently of the guest's frame rate. Present and input
// polling can run several times in different orders on a single game frame.
// Only an actual title poll advances this queue. Never replay a long backlog.
class PadHistory {
    struct Change {
        uint64_t ms;
        uint16_t bits;
    };
    std::array<Change,16> changes{};
    unsigned head{}, count{};
    uint16_t ignored{}, physical{}, delivered{};
    // Keep a generated direction out of the physical edge queue. It must
    // disappear when the sustain is held and never turn into menu input.
    uint16_t pulse{};
    uint64_t next{};
public:
    void connect(uint16_t held) {
        head = count = physical = delivered = pulse = 0;
        next = 0;
        ignored = held; // wait for release of controls held at launch or plug-in
    }
    void observe(uint64_t ms, uint16_t bits) {
        ignored &= bits;
        bits &= ~ignored;
        if (bits == physical) return;
        physical = bits;
        if (count == changes.size()) {
            // On overflow resync with the live state instead of replaying
            // arbitrary presses from the middle of an old sequence.
            head = count = 0;
        }
        changes[(head + count++) % changes.size()] = {ms, bits};
    }
    uint16_t poll(uint64_t ms, bool stageGuitar = false, bool tap = false) {
        using namespace input::xbox;
        constexpr auto frets = kButtonA | kButtonB | kButtonX | kButtonY | kLeftShoulder;
        constexpr auto strums = kDpadUp | kDpadDown;
        tap = tap && stageGuitar;
        if (!tap) pulse = 0;
        if (ms < next) return delivered | pulse;
        const auto previous = delivered | pulse;
        pulse = 0;
        while (count) {
            auto change = changes[head];
            head = (head + 1) % changes.size();
            --count;
            if (ms - change.ms > 1000 || change.bits == delivered) continue;
            // The sampler may see the frets and the strum of a single chord
            // several reports apart. If they are already waiting, present
            // them in one guitar state. Never wait for additional reports.
            // Keep opposite edges, distinct strums and menu inputs separate.
            if (stageGuitar && count) {
                const bool rising = (change.bits & ~delivered) != 0;
                uint16_t prev = delivered;
                unsigned consume = 0;
                for (unsigned i = 0; i <= count; ++i) {
                    const auto c = i ? changes[(head + i - 1) % changes.size()] : change;
                    if (c.ms - change.ms > 16 || (rising ? prev & ~c.bits : c.bits & ~prev)) break;
                    const auto diff = delivered ^ c.bits;
                    if ((diff & ~(frets | strums)) || (diff & strums) == strums) break;
                    if ((diff & frets) && ((diff & strums) || tap)) consume = i;
                    prev = c.bits;
                }
                if (consume) {
                    head = (head + consume) % changes.size();
                    count -= consume;
                    change.bits = prev;
                }
            }
            const bool pressed = (change.bits & ~delivered) != 0;
            next = ms + (pressed ? 28 : 12);
            // A real strum takes priority. Use a new edge for successive
            // frets with no neutral report between them. Releasing a fret
            // or holding it through a sustain never generates a hit.
            if (tap && (change.bits & ~delivered & frets) &&
                !(change.bits & (strums | kDpadLeft | kDpadRight | kStart | kBack)))
                pulse = (previous & kDpadDown) ? kDpadUp : kDpadDown;
            delivered = change.bits;
            return delivered | pulse;
        }
        return delivered = physical;
    }
};
} // namespace band3::nx2
