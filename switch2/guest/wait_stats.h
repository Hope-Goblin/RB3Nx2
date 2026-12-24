// SPDX-License-Identifier: GPL-2.0-only
// Where the title thread stands still. All guest workers take turns with it,
// so their own work, wake-up latency and sleeps all add to a frame.
#pragma once
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

namespace band3::nx2 {
struct WaitStats {
    struct Entry { uint32_t start{}; uint64_t ns{}, turns{}; };
    std::array<Entry, 48> workers{};   // by worker slot, start address in the title
    uint64_t sleepNs{}, sleeps{};      // scheduler found nothing to run
    uint64_t vblankNs{}, vblanks{};    // waiting for the title's previous flip
    uint64_t frames{};
};
inline WaitStats waitStats;
// Totals since the previous call, per frame in microseconds.
inline std::string TakeWaitReport() {
    static WaitStats before;
    const auto now = waitStats;
    const auto frames = now.frames - before.frames;
    if (!frames) return {};
    auto us = [&](uint64_t a, uint64_t b) { return std::to_string((a - b) / 1000 / frames); };
    std::string text = "Title thread per frame, sleep " + us(now.sleepNs, before.sleepNs) + " us in " +
        std::to_string(now.sleeps - before.sleeps) + ", flip wait " + us(now.vblankNs, before.vblankNs) +
        " us in " + std::to_string(now.vblanks - before.vblanks) + ", workers";
    uint64_t total = 0;
    for (unsigned i = 0; i < now.workers.size(); ++i) {
        const auto ns = now.workers[i].ns - before.workers[i].ns;
        const auto turns = now.workers[i].turns - before.workers[i].turns;
        total += ns;
        if (ns / 1000 / frames < 20) continue;
        char part[80];
        std::snprintf(part, sizeof part, " %08x %llu us/%llu", unsigned(now.workers[i].start),
                      static_cast<unsigned long long>(ns / 1000 / frames),
                      static_cast<unsigned long long>(turns));
        text += part;
    }
    text += ", all " + std::to_string(total / 1000 / frames) + " us";
    before = now;
    return text;
}
}
