// SPDX-License-Identifier: GPL-2.0-only
#include "switch.h"
#include "../../audio.h"
#include "../../audio_service.h"
#include "../../rextimer/timer_queue_switch2.h"
#include <thread>
#include "../../../src/Audio/master_volume.h"
#include <rex/audio/audio_driver.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <limits>

using namespace band3::nx2;

static void CheckAudition() {
    assert(PlayedMs() == -1);
    for (int volume : {-1, 100, 160, 200, 300, 0}) {
        assert(StartAudio(volume));
        const int level = std::clamp(volume, 0, 200);
        assert(band3::audio::Level() == level);
        assert(mock::pending.size() == kAudioQueueBlocks);
        int last = 0;
        // 60 Hz UI. Four complete seconds through recycled device pages.
        for (int i = 0; i < 240; ++i) {
            mock::advance(800);
            const int played = PlayedMs();
            assert(played >= last && played == (i + 1) * 800 / 48);
            last = played;
        }
        const auto stats = GetAudioStats();
        assert(stats.drained && !stats.queued_blocks && !stats.queued_frames);
        assert(!stats.underruns && !stats.backpressure && !mock::running && !mock::opened);
        assert(stats.released_blocks == 750 && stats.released_frames == 192000);
        assert(stats.submitted_blocks == 750 && stats.returned_credits == 750 && !stats.rejected_blocks);
        assert(PlayedMs() == 4000 && mock::capture.size() == 384000);
        int beats = 0;
        for (int i = 0; i < 192000; ++i) {
            const int sample = mock::capture[i * 2];
            const int phase = i % 24000;
            assert(sample == mock::capture[i * 2 + 1] && std::abs(sample) < 10500);
            if (!level || phase == 0 || phase >= 959) assert(sample == 0);
            if (phase == 60 && level) {
                const double expected = 32767 * 0.16 * level / 100 * 899 / 911;
                assert(std::abs(sample - expected) < 2);
                ++beats;
            }
        }
        assert(beats == (level ? 8 : 0));
    }
    StopAudio();
}

static void CheckQueue() {
    std::array<int16_t, 512> pcm{};
    assert(!QueueStereoPcm(pcm.data()) && StartAudioStream(200));
    assert(!QueueStereoPcm(nullptr) && !QueueStereoPcm(pcm.data(), 0));
    assert(!QueueStereoPcm(pcm.data(), 257) && !QueuePlanar51(nullptr));
    for (int i = 0; i < kAudioQueueBlocks; ++i) {
        pcm.fill(int16_t(i + 1));
        assert(QueueStereoPcm(pcm.data()));
    }
    assert(!QueueStereoPcm(pcm.data()) && GetAudioStats().backpressure == 1);
    assert(GetAudioStats().queued_frames == kAudioQueueBlocks * 256);
    mock::advance(512);
    assert(!QueueStereoPcm(pcm.data()));  // Service still owns retired pages.
    assert(PumpAudio() == 2 && PumpAudio() == 0);
    pcm[0] = 30000;
    pcm[1] = -30000;
    assert(QueueStereoPcm(pcm.data(), 1));
    FinishAudio();
    assert(!QueueStereoPcm(pcm.data()) && !GetAudioStats().drained);
    mock::advance(5000);
    assert(PumpAudio() == kAudioQueueBlocks - 1);
    const auto stats = GetAudioStats();
    assert(stats.drained && !stats.underruns && stats.backpressure == 2);
    assert(stats.released_frames == kAudioQueueBlocks * 256 + 1);
    assert(mock::capture.size() == 2 * stats.released_frames);
    for (int i = 0; i < kAudioQueueBlocks; ++i) assert(mock::capture[512 * i] == (i + 1) * 2);
    assert(mock::capture[mock::capture.size() - 2] == 32767 && mock::capture.back() == -32768);
    assert(StartAudioStream());
    assert(!GetAudioStats().released_blocks && !GetAudioStats().backpressure);
    assert(QueueStereoPcm(pcm.data()));
    mock::advance(768);
    assert(PumpAudio() == 1 && GetAudioStats().underruns == 1);
    assert(PumpAudio() == 0 && GetAudioStats().underruns == 1);
    assert(QueueStereoPcm(pcm.data()));
    StopAudio();
    assert(!GetAudioStats().underruns && mock::pending.empty() && !mock::opened);
    assert(StartAudioStream());
    FinishAudio();
    assert(GetAudioStats().drained && !mock::opened);
}

static void CheckChannels() {
    std::array<float, 6 * 256> input{};
    for (int i = 0; i < 6; ++i) input[i * 256 + i] = 1.0f;
    input[6] = std::numeric_limits<float>::quiet_NaN();
    input[7] = std::numeric_limits<float>::infinity();
    input[8] = 10.0f;
    input[9 + 256] = -10.0f;
    std::array<uint32_t, 6 * 256> big{};
    for (size_t i = 0; i < input.size(); ++i) {
        const auto b = std::bit_cast<uint32_t>(input[i]);
        big[i] = std::endian::native == std::endian::little ? std::byteswap(b) : b;
    }
    assert(StartAudioStream());
    assert(QueuePlanar51(big.data()) && QueuePlanar51(input.data(), false));
    FinishAudio();
    mock::advance(512);
    assert(PumpAudio() == 2 && GetAudioStats().drained);
    assert(mock::capture.size() == 1024);
    assert(std::equal(mock::capture.begin(), mock::capture.begin() + 512, mock::capture.begin() + 512));
    constexpr int16_t expected[] = {
        13106,0, 0,13106, 6553,6553, 0,0, 13106,0, 0,13106, 0,0, 0,0, 32767,0, 0,-32768
    };
    assert(std::equal(std::begin(expected), std::end(expected), mock::capture.begin()));
}

static void CheckSdkDriver() {
    // Deliberately unaligned span, with the only valid nonzero block ending
    // exactly at its upper bound. Offsets are relative bytes, never pointers.
    std::array<std::byte, kAudioPlanarBytes + 1> pool{};
    unsigned credits = 0;
    const auto release = [](void* context, unsigned n) { *static_cast<unsigned*>(context) += n; };
    assert(!StartAudioDriver({}, release, &credits) && AudioError());
    assert(!StartAudioDriver(pool, nullptr, &credits) && AudioError());
    rex::audio::AudioDriver* driver = StartAudioDriver(pool, release, &credits);
    assert(driver && !AudioError() && !QueuePlanar51(pool.data()));
    driver->SubmitFrame(UINT32_MAX);
    driver->SubmitFrame(2);
    assert(GetAudioStats().rejected_blocks == 2 && mock::pending.empty() && credits == 2);
    pool[1] = std::byte{0x3f};
    pool[2] = std::byte{0x80};  // FL at index zero = 1.0, big endian.
    driver->SubmitFrame(1);
    pool.fill(std::byte{});
    for (int i = 1; i < kAudioQueueBlocks; ++i) driver->SubmitFrame(1);
    assert(credits == 2 && GetAudioStats().queued_blocks == kAudioQueueBlocks);
    driver->SubmitFrame(1);
    assert(credits == 3 && GetAudioStats().backpressure == 1);
    mock::advance(512);
    assert(credits == 3 && PumpAudio() == 2 && credits == 5);
    assert(mock::capture[0] == 13106 && mock::capture[1] == 0 && mock::capture[512] == 0);
    driver->SubmitFrame(1);
    FinishAudio();
    driver->SubmitFrame(1); // Rejected after end-of-stream.
    assert(credits == 6);
    mock::advance(5000);
    assert(PumpAudio() == kAudioQueueBlocks - 1);
    const auto stats = GetAudioStats();
    assert(stats.drained && stats.returned_credits == credits && stats.rejected_blocks == 4);
    assert(credits == stats.submitted_blocks + stats.rejected_blocks);
    StopAudio();
    credits = 0;
    driver = StartAudioDriver(pool, release, &credits);
    assert(driver);
    driver->SubmitFrame(0);
    driver->SubmitFrame(0);
    StopAudio();
    StopAudio();
    assert(credits == 2 && !mock::opened);
    credits = 0;
    driver = StartAudioDriver(pool, release, &credits);
    assert(driver);
    driver->SubmitFrame(1);
    mock::failures = mock::Append;
    driver->SubmitFrame(1);
    assert(AudioError() == mock::Append && !mock::opened);
    assert(credits == 2 && GetAudioStats().returned_credits == 2);
    assert(GetAudioStats().submitted_blocks == 1 && GetAudioStats().rejected_blocks == 1);
    StopAudio();
    mock::failures = 0;
}

static void CheckRecovery() {
    assert(StartAudio(100));
    mock::advance(1920);
    assert(StartAudio(80) && PlayedMs() == 0); // Replay while in flight.
    mock::failures = mock::Counter;
    mock::advance(800);
    assert(PlayedMs() == 16 && !AudioError()); // Three complete blocks.
    mock::advance(5000);
    assert(PlayedMs() == 101 && GetAudioStats().underruns == 1);
    StopAudio();
    for (unsigned fault : {mock::Init, mock::Format, mock::Start, mock::Append}) {
        mock::failures = fault;
        assert(!StartAudio(100));
        assert(AudioError() == (fault == mock::Format ? MAKERESULT(Module_Libnx, LibnxError_BadInput) : fault));
        assert(!mock::running && !mock::opened && PlayedMs() == -1);
    }
    for (unsigned fault : {mock::Release, mock::BadPointer, mock::Append}) {
        mock::failures = 0;
        assert(StartAudio(100));
        mock::advance(800);
        mock::failures = fault;
        assert(PlayedMs() == -1 && AudioError() && !mock::opened);
    }
    mock::failures = mock::Stop;
    assert(StartAudio(100));
    StopAudio();
    assert(AudioError() == mock::Stop);
    mock::failures = mock::Append | mock::Stop;
    assert(!StartAudio(100) && AudioError() == mock::Append);
    mock::failures = 0;
    assert(StartAudio(100));
    mock::ticks += 48000 * 3; // No device completions at all.
    assert(PumpAudio() == -1 && AudioError() && !mock::opened);
    assert(StartAudio(100));
    StopAudio();
    StopAudio();
    assert(!AudioError() && !mock::running && !mock::opened);
}

int main() {
    CheckAudition();
    CheckQueue();
    CheckChannels();
    CheckSdkDriver();
    CheckRecovery();
    {
        std::array<std::byte,kAudioPlanarBytes> data{};
        unsigned returned=0;
        auto credit=[](void* ctx,unsigned n){*static_cast<unsigned*>(ctx)+=n;};
        auto* driver=StartAudioDriver(data,credit,&returned,100,0x14000);
        assert(driver);
        driver->SubmitFrame(0xc0014000);
        driver->SubmitFrame(0x00014001);
        assert(returned==1 && mock::pending.size()==1);
        StopAudio();assert(returned==2);
    }
    // An independent ReXGlue timer must refill playback without a draw call.
    {
        AudioService svc;
        mock::autotick=true;
        assert(svc.Start(75) && svc.Scheduled());
        for(int n=0;n<200 && svc.Stats().released_blocks<10;++n)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        assert(svc.Stats().released_blocks>=10 && svc.Stats().queued_blocks>0);
        svc.Stop();assert(!mock::opened);
        mock::autotick=false;
        for(int i=0;i<20;++i){assert(svc.Start(50));svc.Stop();}
        rex::thread::ShutdownTimerQueue();
        assert(svc.Start(50) && !svc.Scheduled());
        mock::advance(256);
        assert(svc.Position()>0);
        svc.Stop();
    }
    std::puts("PASS ReXGlue AudioDriver (mock audout): 750-block preview, bounded input, stereo/5.1, credits, drain and recovery");
}
