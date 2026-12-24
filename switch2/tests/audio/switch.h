// SPDX-License-Identifier: GPL-2.0-only
#pragma once

// Minimal host device with explicit sample consumption and retirement.
// A submitted page must not be touched until the host takes it back.
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <deque>
#include <vector>

using u64 = std::uint64_t;
using u32 = std::uint32_t;
using Result = unsigned;
constexpr bool R_SUCCEEDED(Result r) { return r == 0; }
constexpr bool R_FAILED(Result r) { return r != 0; }
constexpr int Module_Libnx = 345, LibnxError_BadInput = 11, LibnxError_Timeout = 42;
constexpr Result MAKERESULT(int mod, int code) { return mod | (code << 9); }
constexpr int PcmFormat_Int16 = 2;
struct AudioOutBuffer {
    void* buffer;
    u64 buffer_size;
    u64 data_size;
};

namespace mock {
enum Error : unsigned {
    Init = 1, Format = 2, Start = 4, Append = 8, Stop = 16, Counter = 32,
    Release = 64, BadPointer = 128
};
struct Held {
    AudioOutBuffer* desc;
    const std::int16_t* page;
    std::vector<std::int16_t> snapshot;
    unsigned consumed = 0;
    void check() const {
        assert(desc->buffer == page && desc->data_size == snapshot.size() * sizeof(int16_t));
        assert(std::equal(snapshot.begin(), snapshot.end(), page));
    }
};

inline unsigned failures = 0;
inline bool autotick=false;
inline bool opened = false, running = false;
inline u64 frames = 0, ticks = 0;
inline std::deque<Held> pending, retired;
inline std::vector<std::int16_t> capture;
inline void advance(unsigned samples) {
    ticks += samples;
    while (samples && !pending.empty()) {
        auto& b = pending.front();
        const unsigned size = static_cast<unsigned>(b.snapshot.size() / 2);
        const unsigned count = std::min(samples, size - b.consumed);
        b.consumed += count;
        samples -= count;
        frames += count;
        if (b.consumed == size) {
            b.check();
            capture.insert(capture.end(), b.snapshot.begin(), b.snapshot.end());
            retired.push_back(b);
            pending.pop_front();
        }
    }
}
}  // namespace mock

inline u64 armGetSystemTick() { return mock::ticks; }
inline u64 armTicksToNs(u64 ticks) { return ticks * 1000000 / 48; }

inline Result audoutInitialize() {
    assert(!mock::opened && mock::pending.empty() && mock::retired.empty());
    if (mock::failures & mock::Init) return mock::Init;
    mock::opened = true;
    mock::frames = 0;
    mock::capture.clear();
    return 0;
}

inline int audoutGetSampleRate() { return mock::failures & mock::Format ? 44100 : 48000; }
inline int audoutGetChannelCount() { return 2; }
inline int audoutGetPcmFormat() { return PcmFormat_Int16; }
inline Result audoutStartAudioOut() {
    assert(mock::opened && !mock::running);
    if (mock::failures & mock::Start) return mock::Start;
    mock::running = true;
    return 0;
}

inline Result audoutAppendAudioOutBuffer(AudioOutBuffer* b) {
    assert(mock::running && b && b->buffer);
    assert(reinterpret_cast<std::uintptr_t>(b->buffer) % 4096 == 0);
    assert(b->buffer_size % 4096 == 0 && b->buffer_size >= b->data_size);
    assert(b->data_size && b->data_size <= 256 * 4 && !(b->data_size % 4));
    if (mock::failures & mock::Append) return mock::Append;
    const auto* page = static_cast<const std::int16_t*>(b->buffer);
    for (const auto* q : {&mock::pending, &mock::retired}) {
        for (auto& held : *q) assert(held.page != page && held.desc != b);
    }
    mock::pending.push_back({b, page, {page, page + b->data_size / sizeof(int16_t)}});
    return 0;
}

inline Result audoutGetReleasedAudioOutBuffer(AudioOutBuffer** desc, u32* count) {
    assert(mock::running);
    if(mock::autotick && mock::retired.empty() && mock::pending.size()==16)mock::advance(256);
    if (mock::failures & mock::Release) return mock::Release;
    *count = 0;
    if (!mock::retired.empty()) {
        auto& b = mock::retired.front();
        b.check();
        *desc = mock::failures & mock::BadPointer ? nullptr : b.desc;
        *count = 1;
        mock::retired.pop_front();
    }
    return 0;
}

inline Result audoutGetAudioOutPlayedSampleCount(u64* frames) {
    assert(mock::running);
    *frames = mock::frames;
    return mock::failures & mock::Counter;
}

inline Result audoutStopAudioOut() {
    assert(mock::running);
    mock::running = false;
    return mock::failures & mock::Stop;
}

inline void audoutExit() {
    assert(mock::opened && !mock::running);
    for (auto* q : {&mock::pending, &mock::retired}) {
        for (auto& b : *q) b.check();
        q->clear();
    }
    mock::opened = false;
}
