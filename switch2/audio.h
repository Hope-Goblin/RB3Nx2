// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

namespace rex::audio { class AudioDriver; }

namespace band3::nx2 {

// One 48 kHz stereo device. Serialize all calls on one audio owner. Each
// queued block stays with audout until that exact descriptor is released.
inline constexpr int kAudioBlockFrames = 256;
inline constexpr int kAudioQueueBlocks = 16;
inline constexpr size_t kAudioPlanarBytes = kAudioBlockFrames * 6 * sizeof(float);
struct AudioStats {
    unsigned queued_blocks = 0, queued_frames = 0;
    std::uint64_t released_blocks = 0, released_frames = 0;
    unsigned underruns = 0, backpressure = 0;
    std::uint64_t submitted_blocks = 0, rejected_blocks = 0, returned_credits = 0;
    bool drained = false;
};

// Stream level is an output multiplier, 0..200%. Leave at 100 for a source
// already scaled by the game's master-volume hook. Starting cancels any preview.
bool StartAudioStream(int volume_percent = 100);
// A driver stream takes bounded physical addresses via rex::audio::AudioDriver::
// SubmitFrame. Each address selects one big-endian 5.1 block.
// The pool starts at physical_base. Address masking follows the SDK.
// Pool and callback context are borrowed until StopAudio or drain. Each
// submission spends one producer credit. The callback returns it on device
// retirement, rejection, or cancellation. Do not re-enter audio from callbacks.
// The returned driver belongs to this module. Use it only in this session.
using AudioCredits = void (*)(void* context, unsigned blocks);
rex::audio::AudioDriver* StartAudioDriver(std::span<const std::byte> pool,
                                        AudioCredits release, void* context,
                                        int volume_percent = 100,
                                        std::uint32_t physical_base = 0);
// Six contiguous planes of 256 floats in FL FR FC LFE BL BR order. Pass false
// for native-endian floats, true for the ReXGlue big-endian input layout.
bool QueuePlanar51(const void* planes, bool big_endian = true);
// Interleaved native signed 16-bit stereo. Both Queue calls copy on success.
// False means no block accepted. If full, pump and retry the same block.
bool QueueStereoPcm(const std::int16_t* pcm, int frames = kAudioBlockFrames);
// Nonblocking. Returns newly retired blocks or -1 on a device failure. For
// StartAudioDriver the returned count is informational; credits go through
// the callback. Pump regularly even when the producer is blocked.
int PumpAudio();
AudioStats GetAudioStats();
// Reject further submissions, keep pumping to drained. Stop cancels instead
// and clears stats. A new start clears AudioError from a previous session.
void FinishAudio();
void StopAudio();
unsigned AudioError();

// Eight synthesized beats at 120 BPM, submitted through the same stream.
// PlayedMs() pumps the preview. Call each UI frame until 4000, then StopAudio.
// -1 outside the preview. This estimates progress, not speaker latency.
bool StartAudio(int volume_percent);
int PlayedMs();

}  // namespace band3::nx2
