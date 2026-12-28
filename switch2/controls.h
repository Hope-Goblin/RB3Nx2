// SPDX-License-Identifier: GPL-2.0-only
// Which button of a controller plays which part. The launcher edits it and the
// pads apply it to every sample before the game sees it.
#pragma once
#include "pad_history.h"
#include <array>
#include <bit>
#include <cstdint>
#include <string>
#include <string_view>

namespace band3::nx2 {

// A button as its one bit in a GamepadSample, which has all 16 in use.
using ControlBit = uint16_t;
struct ControlName { ControlBit bit; const char* name; };
inline constexpr std::array<ControlName, 16> controlNames{{
    {input::xbox::kButtonA, "A"}, {input::xbox::kButtonB, "B"},
    {input::xbox::kButtonX, "X"}, {input::xbox::kButtonY, "Y"},
    {input::xbox::kDpadUp, "Up"}, {input::xbox::kDpadDown, "Down"},
    {input::xbox::kDpadLeft, "Left"}, {input::xbox::kDpadRight, "Right"},
    {input::xbox::kStart, "Plus"}, {input::xbox::kBack, "Minus"},
    {input::xbox::kLeftShoulder, "L"}, {input::xbox::kRightShoulder, "R"},
    {kSampleZL, "ZL"}, {kSampleZR, "ZR"},
    {input::xbox::kLeftThumb, "LS"}, {input::xbox::kRightThumb, "RS"}}};
inline std::string_view ControlText(ControlBit bit) {
    for (const auto& c : controlNames) if (c.bit == bit) return c.name;
    return {};
}

// Always a permutation: a button that takes over a part gives its own to the
// one that had it. So no part can get lost, and two never share a button.
class ControlMap {
    std::array<ControlBit, 16> plays{}; // by the bit number of the pressed button
    static int at(ControlBit bit) { return std::countr_zero(bit); }
public:
    ControlMap() { for (int i = 0; i < 16; ++i) plays[i] = ControlBit(1u << i); }
    bool operator==(const ControlMap&) const = default;
    bool standard() const { return *this == ControlMap{}; }
    uint16_t apply(uint16_t held) const {
        uint16_t out = 0;
        for (; held; held &= held - 1) out |= plays[std::countr_zero(held)];
        return out;
    }
    // The button that plays a part.
    ControlBit button(ControlBit part) const {
        for (int i = 0; i < 16; ++i) if (plays[i] == part) return ControlBit(1u << i);
        return part;
    }
    void assign(ControlBit part, ControlBit pressed) {
        if (!std::has_single_bit(part) || !std::has_single_bit(pressed)) return;
        std::swap(plays[at(button(part))], plays[at(pressed)]);
    }
    void swap(ControlBit a, ControlBit b) { assign(a, button(b)); }
    // "X=Y,Y=X": the pressed button, then the one it stands for.
    std::string text() const {
        std::string out;
        for (const auto& c : controlNames) {
            const auto part = plays[at(c.bit)];
            if (part == c.bit) continue;
            if (!out.empty()) out += ',';
            out += std::string(c.name) + '=' + std::string(ControlText(part));
        }
        return out;
    }
    // The standard controls for anything that is not a complete exchange.
    static ControlMap parse(std::string_view text) {
        const auto find = [](std::string_view name) -> ControlBit {
            for (const auto& c : controlNames) if (name == c.name) return c.bit;
            return 0;
        };
        ControlMap map;
        while (!text.empty()) {
            const auto comma = text.find(',');
            const auto pair = text.substr(0, comma);
            text = comma == text.npos ? std::string_view{} : text.substr(comma + 1);
            const auto eq = pair.find('=');
            if (eq == pair.npos) return {};
            const auto pressed = find(pair.substr(0, eq)), part = find(pair.substr(eq + 1));
            if (!pressed || !part) return {};
            map.plays[at(pressed)] = part;
        }
        uint16_t all = 0;
        for (const auto part : map.plays) all |= part;
        return all == 0xffff ? map : ControlMap{};
    }
};

} // namespace band3::nx2
