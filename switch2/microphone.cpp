// SPDX-License-Identifier: GPL-2.0-only
#include "microphone.h"
#include "startup_log.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#ifdef __SWITCH2__
#include <switch.h>
#else
#include <chrono>
#include "src/Audio/usb_mic.h"
#endif

namespace band3::nx2 {
namespace {
std::atomic<bool> wanted{false}, recording{false};
std::atomic<int> peak{0};
std::mutex statusGate;
std::string status;
void SetStatus(std::string text) {
    std::lock_guard lock(statusGate);
    status = std::move(text);
}
MicQueue queue;
} // namespace

bool MicrophoneOn() { return wanted.load(std::memory_order_acquire); }
bool MicrophoneReady() { return MicrophoneOn() && recording.load(std::memory_order_acquire); }
int MicrophoneLevel() {
    // Six decibels per bar, from -48 up.
    const int p = peak.load(std::memory_order_relaxed);
    return p < 128 ? 0 : std::clamp(int(std::log2(float(p) / 128.f)) + 1, 1, 8);
}
std::string MicrophoneStatus() {
    std::lock_guard lock(statusGate);
    return status;
}

#ifndef __SWITCH2__
// The desktop runner sings one steady note: NX2_TEST_MIC=220
size_t ReadMicrophone(std::span<uint8_t> out) {
    static audio::usb_mic::ToneSource tone(std::atof(std::getenv("NX2_TEST_MIC")), std::chrono::steady_clock::now());
    return tone.Read(out, std::chrono::steady_clock::now());
}
void SetMicrophone(bool on) { wanted = on; recording = on && std::getenv("NX2_TEST_MIC"); }
bool StopMicrophone() { SetStatus({}); peak = 0; queue.clear(); return true; }
#else
size_t ReadMicrophone(std::span<uint8_t> out) { return queue.read(out); }
namespace {
constexpr unsigned kBlocks = 4, kFrames = 512, kPage = 0x1000;
constexpr s64 kMs = 1'000'000;
Thread worker{};
std::atomic<bool> running{false}, stopping{false}, finished{false};
struct alignas(kPage) Block { int16_t pcm[kPage / 2]; } blocks[kBlocks];
AudioInBuffer descriptors[kBlocks]{};
// The service may still write to the blocks. Do not start again.
bool broken = false;

bool Active() { return !stopping.load(std::memory_order_acquire) && MicrophoneOn(); }
void Note(const std::string& line) {
    try { startupLog.later("Microphone: " + line); } catch (...) {}
}
std::string Code(Result rc) {
    char text[40];
    std::snprintf(text, sizeof text, "0x%X (%04u-%04u)", unsigned(rc), unsigned(2000 + R_MODULE(rc)), unsigned(R_DESCRIPTION(rc)));
    return text;
}
void Inputs() {
    static char names[4][0x100];
    std::memset(names, 0, sizeof names);
    u32 count = 0;
    const Result rc = audinListAudioIns(names[0], 4, &count);
    std::string line = R_FAILED(rc) ? "the list of inputs failed, " + Code(rc) : std::to_string(count) + " inputs";
    if (R_SUCCEEDED(rc)) for (u32 i = 0; i < std::min(count, u32(4)); ++i) {
        names[i][0xff] = 0;
        line += std::string(i ? ", " : ": ") + names[i];
    }
    Note(line);
}
// One recording, until it is turned off or fails. Returns the failure.
Result Record(const char** step, bool first) {
    *step = "open";
    Result rc = audinInitialize();
    if (R_FAILED(rc)) return rc;
    const unsigned channels = audinGetChannelCount() & 0xffff;
    if (first) {
        Inputs();
        Note("open, " + std::to_string(audinGetSampleRate()) + " Hz, " + std::to_string(channels) +
             " channels, format " + std::to_string(int(audinGetPcmFormat())));
    }
    if (audinGetSampleRate() != 48000 || audinGetPcmFormat() != PcmFormat_Int16 || !channels || channels > 4) {
        *step = "format";
        rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    unsigned owned = 0;
    if (R_SUCCEEDED(rc)) { *step = "start"; rc = audinStartAudioIn(); }
    const bool started = R_SUCCEEDED(rc);
    for (unsigned i = 0; i < kBlocks && R_SUCCEEDED(rc); ++i) {
        *step = "queue";
        descriptors[i] = {nullptr, blocks[i].pcm, kPage, u64(kFrames) * channels * 2, 0};
        armDCacheFlush(blocks[i].pcm, kPage);
        rc = audinAppendAudioInBuffer(&descriptors[i]);
        owned += R_SUCCEEDED(rc);
    }
    unsigned silent = 0, reports = 0, seconds = 0;
    int loudest = 0, held = 0;
    u64 frames = 0;
    if (R_SUCCEEDED(rc)) queue.clear();
    while (R_SUCCEEDED(rc) && Active()) {
        *step = "record";
        AudioInBuffer* done = nullptr;
        u32 count = 0;
        rc = audinWaitCaptureFinish(&done, &count, 100 * kMs);
        if (R_FAILED(rc)) {
            // A timeout is normal once. Two seconds without sound is not.
            if (++silent < 20) { rc = 0; continue; }
            break;
        }
        while (R_SUCCEEDED(rc) && count && done) {
            silent = 0;
            const auto* pcm = static_cast<const int16_t*>(done->buffer);
            const size_t n = std::min<size_t>(done->data_size / (2 * channels), kFrames);
            armDCacheFlush(done->buffer, kPage);
            int16_t mono[kFrames];
            int top = 0;
            for (size_t i = 0; i < n; ++i) {
                int sum = 0;
                for (unsigned c = 0; c < channels; ++c) sum += pcm[i * channels + c];
                mono[i] = int16_t(sum / int(channels));
                top = std::max(top, std::abs(int(mono[i])));
            }
            queue.write({mono, n});
            recording.store(true, std::memory_order_release);
            loudest = std::max(loudest, top);
            held = std::max(top, held - held / 12);
            peak.store(held, std::memory_order_relaxed);
            frames += n;
            // Proof of a live input for the log, then once a minute.
            if (frames >= 48000 * 5) {
                frames = 0;
                ++seconds;
                if (reports < 3 || seconds % 12 == 0) {
                    ++reports;
                    Note(loudest ? "loudest sample in 5 s " + std::to_string(loudest) + " of 32768" : "only silence for 5 s");
                }
                SetStatus(loudest ? "Microphone on" : "Microphone on, but it only sends silence");
                loudest = 0;
            }
            done->data_size = u64(kFrames) * channels * 2;
            rc = audinAppendAudioInBuffer(done);
            if (R_FAILED(rc)) break;
            done = nullptr;
            rc = audinGetReleasedAudioInBuffer(&done, &count);
        }
    }
    recording.store(false, std::memory_order_release);
    peak.store(0, std::memory_order_relaxed);
    if (started && R_FAILED(audinStopAudioIn()) && owned) broken = true;
    audinExit();
    return rc;
}
void Main(void*) {
    Result before = 0;
    bool first = true;
    while (!stopping.load(std::memory_order_acquire)) {
        if (!MicrophoneOn() || broken) { svcSleepThread(100 * kMs); continue; }
        SetStatus("Microphone starting");
        const char* step = "";
        const Result rc = Record(&step, first);
        first = false;
        if (R_FAILED(rc)) {
            if (rc != before) Note(std::string("stopped at ") + step + ", " + Code(rc));
            SetStatus(std::string("No microphone. It stopped at ") + step + "  /  " + Code(rc));
            for (int i = 0; i < 50 && Active(); ++i) svcSleepThread(100 * kMs);
        } else SetStatus({});
        before = rc;
    }
    finished.store(true, std::memory_order_release);
}
} // namespace

void SetMicrophone(bool on) {
    wanted.store(on, std::memory_order_release);
    if (!on) { SetStatus({}); return; }
    if (running.load() || broken) return;
    stopping = finished = false;
    auto rc = threadCreate(&worker, Main, nullptr, nullptr, 96 * 1024, 0x2b, 3);
    if (R_FAILED(rc)) rc = threadCreate(&worker, Main, nullptr, nullptr, 96 * 1024, 0x2c, -2);
    if (R_SUCCEEDED(rc) && R_FAILED(rc = threadStart(&worker))) threadClose(&worker);
    if (R_FAILED(rc)) { SetStatus("No microphone thread  /  " + Code(rc)); return; }
    running = true;
}
bool StopMicrophone() {
    if (!running.load()) return true;
    stopping.store(true, std::memory_order_release);
    for (int i = 0; i < 400 && !finished.load(std::memory_order_acquire); ++i) svcSleepThread(10 * kMs);
    if (!finished.load(std::memory_order_acquire)) {
        startupLog.note("Microphone: the recording service never answered");
        return false;
    }
    threadWaitForExit(&worker);
    threadClose(&worker);
    running = false;
    return !broken;
}
#endif
} // namespace band3::nx2
