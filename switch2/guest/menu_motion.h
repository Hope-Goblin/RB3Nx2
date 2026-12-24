// SPDX-License-Identifier: GPL-2.0-only
#pragma once

namespace band3::nx2 {
// Some character combinations contain unsupported secondary draws on
// every tick. Ignore one-off failures, but let a sustained, mostly
// captured scene move. Never expose a bare or incomplete menu panel.
struct MenuMotion {
    bool partial{};
    bool background(unsigned draws,unsigned missing){
        const bool usable=draws>=32 && missing && missing<=draws/3;
        const bool show=!missing || (partial && usable);
        partial=usable;
        return show;
    }
    static constexpr bool panel(unsigned prior,unsigned hud,unsigned missing){
        return !missing && prior>=8 && hud>=8 && hud*5ull>=prior*4ull;
    }
};
}
