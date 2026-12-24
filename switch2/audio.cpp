// SPDX-License-Identifier: GPL-2.0-only
#include "audio.h"
#include "downmix.h"
#include "guest_entry.h"
#include "rex_memory.h"
#include <rex/memory/utils.h>
#include "../src/Audio/master_volume.h"
#include <rex/audio/audio_driver.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <numbers>
#include <switch.h>

namespace band3::nx2 {
namespace {

constexpr int kRate = 48000;
constexpr int kPage = 4096;
constexpr int kPreviewFrames = kRate * 4;
constexpr int kPeriod = kRate / 2;
int previewPeriod = kPeriod;
constexpr int kPing = kRate / 50;
static_assert(kAudioBlockFrames * 2 * sizeof(int16_t) <= kPage);
static_assert(kPreviewFrames % kAudioBlockFrames == 0);

// Never move a page, change a submitted descriptor or reuse an unretired slot.
struct alignas(kPage) Page { int16_t pcm[kPage / sizeof(int16_t)]; };
std::array<Page, kAudioQueueBlocks> pages{};
std::array<AudioOutBuffer, kAudioQueueBlocks> descriptors{};
std::array<bool, kAudioQueueBlocks> busy{};
std::array<uint32_t, 6 * kAudioBlockFrames> preview_block{};
static_assert(sizeof(preview_block) == kAudioPlanarBytes);

class AudoutDriver final : public rex::audio::AudioDriver {
public:
    AudoutDriver() : AudioDriver(nullptr) {}
    void SubmitFrame(uint32_t samples_ptr) override;
};

struct Stream {
    bool open = false, started = false, finishing = false;
    int level = 100;
    AudioStats stats;
    rex::audio::AudioDriver* driver = nullptr;
    MemoryWindows memory;
    AudioCredits release = nullptr;
    void* context = nullptr;
    unsigned credits = 0;
    u64 last_progress_tick = 0;
    bool preview = false, use_counter = true;
    int next_frame = 0, last_ms = 0;
} stream;
Result error = 0;

void ReturnCredits(unsigned blocks) {
    if (stream.release && blocks) {
        stream.stats.returned_credits += blocks;
        stream.release(stream.context, blocks);
    }
}

void CloseDevice() {
    if (stream.started) {
        const Result rc = audoutStopAudioOut();
        if (R_SUCCEEDED(error)) error = rc;
    }
    if (stream.open) audoutExit();
    stream.started = stream.open = false;
    busy.fill(false);
    ReturnCredits(stream.stats.queued_blocks);
    stream.memory.Clear();
    stream.driver = nullptr;
    stream.release = nullptr;
    stream.context = nullptr;
    stream.stats.queued_frames = stream.stats.queued_blocks = 0;
}

bool Fail(Result reason) {
    error = reason;
    CloseDevice();
    stream.preview = false;
    return false;
}

void Complete() {
    CloseDevice();
    stream.stats.drained = R_SUCCEEDED(error);
    if (error) stream.preview = false;
}

void PreviewReleased(void*, unsigned count) {
    stream.credits += count;
}

// Feed the SDK with a synthetic, bounded, big-endian planar sample block.
// The driver consumes the block synchronously and retains only its PCM copy.
bool FillPreview() {
    while (stream.credits && stream.next_frame < kPreviewFrames) {
        preview_block.fill(0);
        const float amp = 0.16f * audio::MasterGain();
        for (int i = 0; i < kAudioBlockFrames; ++i) {
            const int phase = (stream.next_frame + i) % previewPeriod;
            if (phase >= kPing) continue;
            const float gate = phase < 48 ? float(phase) / 48 : float(kPing - 1 - phase) / (kPing - 49);
            const float ping = amp * gate * std::sin(2 * std::numbers::pi_v<float> * 1000 * phase / kRate);
            auto bits = std::bit_cast<uint32_t>(ping);
            if constexpr (std::endian::native == std::endian::little) bits = std::byteswap(bits);
            for (int ch : {0, 1, 2, 4, 5}) preview_block[ch * kAudioBlockFrames + i] = bits;
        }
        --stream.credits;
        stream.driver->SubmitFrame(0);
        if (error || stream.stats.rejected_blocks) return false;
        stream.next_frame += kAudioBlockFrames;
    }
    if (stream.next_frame == kPreviewFrames) FinishAudio();
    return true;
}

}  // namespace

unsigned AudioError() { return error; }
AudioStats GetAudioStats() { return stream.stats; }

void StopAudio() {
    CloseDevice();
    stream = {};
}

bool StartAudioStream(int volume_percent) {
    StopAudio();
    error = audoutInitialize();
    if (R_FAILED(error)) return false;
    stream.open = true;
    stream.level = std::clamp(volume_percent, 0, 200);
    if (audoutGetSampleRate() != kRate || audoutGetChannelCount() != 2 ||
        audoutGetPcmFormat() != PcmFormat_Int16) {
        return Fail(MAKERESULT(Module_Libnx, LibnxError_BadInput));
    }
    const Result rc = audoutStartAudioOut();
    if (R_FAILED(rc)) return Fail(rc);
    stream.started = true;
    return true;
}

rex::audio::AudioDriver* StartAudioDriver(std::span<const std::byte> pool, AudioCredits release,
                                        void* context, int volume_percent, uint32_t physical_base) {
    if (!release || pool.size() < kAudioPlanarBytes) {
        StopAudio();
        error = MAKERESULT(Module_Libnx, LibnxError_BadInput);
        return nullptr;
    }
    if (!StartAudioStream(volume_percent)) return nullptr;
    static AudoutDriver driver;
    stream.driver = &driver;
    if(!stream.memory.BindPhysical(physical_base,pool)){
        Fail(MAKERESULT(Module_Libnx, LibnxError_BadInput));
        return nullptr;
    }
    stream.release = release;
    stream.context = context;
    return stream.driver;
}

namespace {

bool AppendStereo(const int16_t* pcm, int frames) {
    if (!stream.started || stream.finishing || !pcm || frames < 1 || frames > kAudioBlockFrames)
        return false;
    const auto slot = std::find(busy.begin(), busy.end(), false);
    if (slot == busy.end()) {
        ++stream.stats.backpressure;
        return false;
    }
    const auto index = slot - busy.begin();
    auto& page = pages[index];
    auto& desc = descriptors[index];
    for (int i = 0; i < frames * 2; ++i) {
        const int scaled = pcm[i] * stream.level / 100;
        page.pcm[i] = static_cast<int16_t>(std::clamp(scaled, -32768, 32767));
    }
    desc = {};
    desc.buffer = page.pcm;
    desc.buffer_size = sizeof(page);
    desc.data_size = frames * 2 * sizeof(int16_t);
    const Result rc = audoutAppendAudioOutBuffer(&desc);
    if (R_FAILED(rc)) return Fail(rc);
    *slot = true;
    if (!stream.stats.queued_blocks) stream.last_progress_tick = armGetSystemTick();
    ++stream.stats.queued_blocks;
    ++stream.stats.submitted_blocks;
    stream.stats.queued_frames += frames;
    return true;
}

bool AppendPlanar(const void* planes, bool big_endian) {
    if (!planes || !stream.started || stream.finishing) return false;
    // Use the SDK's NEON conversion on Switch 2. Also handles unaligned data.
    alignas(16) std::array<uint32_t, kAudioBlockFrames * 6> native;
    if(big_endian && std::endian::native==std::endian::little){
        rex::memory::copy_and_swap_32_unaligned(native.data(),planes,native.size());
        planes=native.data();
        big_endian=false;
    }
    StereoBlock pcm;
    Downmix51(planes, big_endian, pcm);
    return AppendStereo(pcm.data(), kAudioBlockFrames);
}

void AudoutDriver::SubmitFrame(uint32_t samples_ptr) {
    if (stream.driver != this) return;
    // Capture the credit sink even when an append failure closes the session
    // and returns all *previously* queued blocks. This block is still owed.
    const auto release = stream.release;
    void* const context = stream.context;
    const auto bytes=stream.memory.Physical(samples_ptr,kAudioPlanarBytes);
    if (!bytes.empty() && AppendPlanar(bytes.data(), true)) return;
    ++stream.stats.rejected_blocks;
    ++stream.stats.returned_credits;
    release(context, 1);
}

}  // namespace

// Manual and driver-managed submissions cannot share a session: only the
// latter have credits which must be paid back on a device release.
bool QueueStereoPcm(const int16_t* pcm, int frames) {
    return !stream.driver && AppendStereo(pcm, frames);
}

bool QueuePlanar51(const void* planes, bool big_endian) {
    return !stream.driver && AppendPlanar(planes, big_endian);
}

void FinishAudio() {
    if (!stream.started) return;
    stream.finishing = true;
    if (!stream.stats.queued_blocks) Complete();
}

int PumpAudio() {
    if (!stream.started) return error ? -1 : 0;
    auto& stats = stream.stats;
    int released = 0;
    // Bounded by the number in flight. No event waits or spin loops.
    while (stats.queued_blocks) {
        AudioOutBuffer* desc = nullptr;
        u32 count = 0;
        const Result rc = audoutGetReleasedAudioOutBuffer(&desc, &count);
        if (R_FAILED(rc)) {
            Fail(rc);
            return -1;
        }
        if (!count) break;
        int slot = 0;
        while (slot < kAudioQueueBlocks && &descriptors[slot] != desc) ++slot;
        if (count != 1 || slot == kAudioQueueBlocks || !busy[slot]) {
            Fail(MAKERESULT(Module_Libnx, LibnxError_BadInput));
            return -1;
        }
        busy[slot] = false;
        const unsigned frames = desc->data_size / (2 * sizeof(int16_t));
        --stats.queued_blocks;
        stats.queued_frames -= frames;
        ++stats.released_blocks;
        stats.released_frames += frames;
        ReturnCredits(1);
        ++released;
    }
    if (released) stream.last_progress_tick = armGetSystemTick();
    if (!stats.queued_blocks) {
        if (stream.finishing) {
            Complete();
            return error ? -1 : released;
        }
        if (released) ++stats.underruns;
    } else if (armTicksToNs(armGetSystemTick() - stream.last_progress_tick) > 2000000000ULL) {
        // Even a full queue represents less than 86 ms of sound.
        Fail(MAKERESULT(Module_Libnx, LibnxError_Timeout));
        return -1;
    }
    if (stream.preview && !stream.finishing && !FillPreview()) return -1;
    return released;
}

bool StartAudio(int volume_percent) {
    previewPeriod=kPeriod;
    if(module){
        const double beat=module->tickToTime(480.,120.);
        if(!std::isfinite(beat) || beat<499.9 || beat>500.1) return false;
        previewPeriod=static_cast<int>(std::round(beat*kRate/1000.));
    }
    if (!StartAudioDriver(std::as_bytes(std::span(preview_block)), PreviewReleased, nullptr))
        return false;
    audio::SetLevel(volume_percent);
    stream.preview = true;
    stream.credits = kAudioQueueBlocks;
    return FillPreview();
}

int PlayedMs() {
    if (!stream.preview || PumpAudio() < 0) return -1;
    if (stream.stats.drained) return 4000;
    // Retired blocks bound progress to about 5.3 ms even with no hardware clock.
    // Ignore device counters that advance while a starved device plays silence.
    u64 frames = stream.stats.released_frames;
    if (stream.use_counter) {
        u64 count = 0;
        if (R_FAILED(audoutGetAudioOutPlayedSampleCount(&count))) stream.use_counter = false;
        else if (count > frames && count < frames + kAudioBlockFrames) frames = count;
    }
    stream.last_ms = std::max(stream.last_ms, static_cast<int>(frames / (kRate / 1000)));
    return stream.last_ms;
}

}  // namespace band3::nx2
