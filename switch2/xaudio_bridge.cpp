// SPDX-License-Identifier: GPL-2.0-only
#include "xaudio_bridge.h"
#include "audio.h"
#include "../src/Audio/master_volume.h"
#include <rex/audio/audio_driver.h>
#include <array>
#include <cstring>

namespace band3::nx2::mix {
namespace {
static_assert(bytes == kAudioPlanarBytes);
alignas(16) std::array<std::uint8_t, bytes> input;
rex::audio::AudioDriver* driver = nullptr;
}

bool Open(Release release, void* context) {
    if (driver) return false;
    driver = StartAudioDriver(std::as_bytes(std::span(input)), release, context);
    return driver != nullptr;
}

bool Submit(const std::uint8_t* source) {
    if (!driver || !source) return false;
    // Source is a guest virtual address translated by the PPC side. Preserve
    // the game's mix, applying slopband3's master gain to our own copy.
    std::memcpy(input.data(), source, bytes);
    audio::NoteMixPeak(audio::ScaleBigEndianFloats(input.data(), bytes / sizeof(float),
                                                  audio::MasterGain()));
    auto before = GetAudioStats().submitted_blocks;
    // This host-owned single-block pool is registered at physical offset zero.
    // AudoutDriver copies the downmix before this call returns.
    driver->SubmitFrame(0);
    return !AudioError() && GetAudioStats().submitted_blocks == before + 1;
}

bool Service() { return driver && PumpAudio() >= 0; }
void Close() {
    if (driver) StopAudio();
    driver = nullptr;
}
}
