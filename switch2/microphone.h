// SPDX-License-Identifier: GPL-2.0-only
// The console's microphone (or the one of a headset, whichever the console's
// Input Microphone setting picks), as 48 kHz mono for the game's first singer.
// Off until the player turns it on in the launcher.
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace band3::nx2 {

// One recording thread writes and the game's microphone thread reads. When
// the game is not listening, the oldest sound makes room, so the pitch arrow
// never runs behind the singer.
class MicQueue {
public:
    static constexpr size_t kSamples = 16384;      // a power of two, 341 ms
    static constexpr size_t kBacklog = 12000;      // 250 ms at 48 kHz
private:
    std::array<int16_t, kSamples> ring{};
    std::atomic<size_t> head{0}, tail{0};          // written, read
public:
    void write(std::span<const int16_t> in) {
        auto h = head.load(std::memory_order_relaxed);
        for (const auto s : in) std::atomic_ref(ring[h++ % kSamples]).store(s, std::memory_order_relaxed);
        head.store(h, std::memory_order_release);
    }
    // Big-endian samples, as the game takes them. Returns the bytes written.
    size_t read(std::span<uint8_t> out) {
        const auto h = head.load(std::memory_order_acquire);
        auto t = tail.load(std::memory_order_relaxed);
        if (h - t > kBacklog) t = h - kBacklog / 4;
        size_t n = 0;
        for (; t != h && n + 1 < out.size(); ++t, n += 2) {
            const auto s = uint16_t(std::atomic_ref(ring[t % kSamples]).load(std::memory_order_relaxed));
            out[n] = uint8_t(s >> 8);
            out[n + 1] = uint8_t(s);
        }
        tail.store(t, std::memory_order_relaxed);
        return n;
    }
    void clear() { tail.store(head.load(std::memory_order_acquire), std::memory_order_relaxed); }
};

void SetMicrophone(bool on);
bool MicrophoneOn();            // the player's choice
bool MicrophoneReady();         // and it is recording
size_t ReadMicrophone(std::span<uint8_t> out);
int MicrophoneLevel();          // 0 to 8 for the launcher's meter
std::string MicrophoneStatus(); // one line, empty while off
// False if the recording service never answered. Its thread is then still
// inside this code.
bool StopMicrophone();
} // namespace band3::nx2
