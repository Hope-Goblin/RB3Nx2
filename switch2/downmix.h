// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "audio.h"
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

namespace band3::nx2 {
using StereoBlock = std::array<int16_t, kAudioBlockFrames * 2>;
// The console normally passes pre-swapped floats. The Windows sink can
// exercise the same conversion directly on a big-endian guest block.
inline void Downmix51(const void* planes, bool big_endian, StereoBlock& pcm) {
    auto convert = [](float sample) -> int16_t {
        if (sample <= -1) return -32768;
        if (sample >= 1) return 32767;
        return std::isfinite(sample) ? static_cast<int16_t>(sample * 32767) : 0;
    };
    for (int i = 0; i < kAudioBlockFrames; ++i) {
        const auto read = [=](int ch) {
            uint32_t bits;
            const auto index = ch * kAudioBlockFrames + i;
            std::memcpy(&bits, static_cast<const uint8_t*>(planes) + index * sizeof(bits), sizeof(bits));
            if (big_endian != (std::endian::native == std::endian::big)) bits = std::byteswap(bits);
            const float sample = std::bit_cast<float>(bits);
            return std::isfinite(sample) ? sample : 0.0f;
        };
        // Front + matching surround + half the center. Leave out LFE.
        const float center = 0.5f * read(2);
        pcm[2 * i] = convert((read(0) + read(4) + center) * 0.4f);
        pcm[2 * i + 1] = convert((read(1) + read(5) + center) * 0.4f);
    }
}
} // namespace band3::nx2
