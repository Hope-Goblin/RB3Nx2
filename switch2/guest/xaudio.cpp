// SPDX-License-Identifier: GPL-2.0-only
// NX2 implementation of the XAudio render-client ABI. Based on ReXGlue 0.10.1
// xboxkrnl_audio.cpp & audio_system.cpp, Ben Vanik (2022), Tom Clay (2026).
// Upstream BSD notices in ../vendor/rexglue/LICENSE.
#include "xaudio.h"
#include "progress.h"
#include "../audio.h"
#include "../startup_log.h"
#include "../xaudio_bridge.h"
#if defined(__SWITCH2__) || defined(BAND3_NX2_FULL_HOST)
#include "../guestmem/fold.h"
#endif
#include <rex/ppc/context.h>
#include <rex/system/xtypes.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <mutex>
#include <stdexcept>

namespace band3::nx2 {
namespace {
using namespace rex;
constexpr uint32_t kDriver = 0x41550000; // single hardware stream, client zero
constexpr unsigned kDepth = 8;          // SDK default, 8*256/48000 seconds
constexpr unsigned kMaxDepth = kAudioQueueBlocks;
static_assert(kDepth <= kMaxDepth);
using Clock=std::chrono::steady_clock;
constexpr uint32_t kGuard = 64 + 112;   // FunctionDispatcher::Execute stack padding
std::mutex guard;
constexpr size_t offset(uint32_t address) {
#if defined(__SWITCH2__) || defined(BAND3_NX2_FULL_HOST)
    return guestmem::Offset(address);
#else
    return address;
#endif
}
constexpr bool range(uint32_t address, size_t bytes) {
#if defined(__SWITCH2__) || defined(BAND3_NX2_FULL_HOST)
    return guestmem::ValidRange(address,bytes);
#else
    return address && bytes && bytes <= 0x100000000ull - address;
#endif
}
struct Session {
    uint8_t* base = nullptr;
    AudioRangeCheck valid = nullptr;
    uint32_t wrapper = 0;
    uint32_t speaker = 0x00010001; // SDK default
    PPCFunc* callback = nullptr;
    unsigned credits = 0, pending = 0, frames = 0;
    unsigned depth = kDepth, stable = 0, drains = 0;
    unsigned peakGapMs = 0, nextReport = 1875;
    Clock::time_point lastPump{};
    bool pumping = false;

    bool account(unsigned released) {
        const auto now=Clock::now();
        if(lastPump!=Clock::time_point{}){
            const auto gap=std::chrono::duration_cast<std::chrono::milliseconds>(now-lastPump);
            peakGapMs=std::max(peakGapMs,unsigned(gap.count()));
        }
        lastPump=now;
        if(!released)return false;
        // Account only for blocks audout really retired. Pending PPC
        // callbacks already own credits and may still submit asynchronously.
        const unsigned queued=depth-credits-pending;
        const bool drained=queued==0;
        if(drained)++drains;
        if(queued<=1){
            // A slow frame consumed almost all the lead. Reserve up to
            // four extra descriptors, bounded by the real device pool.
            const unsigned extra=std::min(4u,kMaxDepth-depth);
            depth+=extra;
            credits+=extra;
            stable=0;
        }else if(depth>kDepth){
            // Once service is healthy, retire one extra reservation per
            // second until normal latency is restored. Never drop PCM.
            if(credits+pending>kDepth/2)stable=0;
            else if((stable+=released)>=188){
                --credits;
                --depth;
                stable=0;
            }
        }
        return (drained && drains==1) || frames>=nextReport;
    }
    void report() {
        // Report after refilling. Logging each stall would itself stall SD
        // reads, especially during screen changes.
        startupLog.note("Audio blocks "+std::to_string(frames)+", queue drains "+
            std::to_string(drains)+", target "+std::to_string(depth)+
            ", longest pump gap "+std::to_string(peakGapMs)+" ms");
        peakGapMs=0;
        nextReport=frames+11250; // one minute of PCM
    }

    bool span(uint32_t addr, size_t n, bool write) const {
        return base && !(addr & 3) && range(addr,n)
            && valid(addr, n, write);
    }

    uint32_t read(uint32_t at) const {
        uint32_t value;
        std::memcpy(&value, base + offset(at), 4);
        if constexpr (std::endian::native == std::endian::little) value = std::byteswap(value);
        return value;
    }
    void write(uint32_t at, uint32_t value) {
        if constexpr (std::endian::native == std::endian::little) value = std::byteswap(value);
        std::memcpy(base + offset(at), &value, 4);
    }
    void stop() {
        if (callback) mix::Close();
        callback = nullptr;
        credits = pending = frames = stable = drains = peakGapMs = 0;
        depth=kDepth;
        requestMenuLead.store(false,std::memory_order_relaxed);
        nextReport=1875;
        lastPump={};
    }
} audio;

// Called synchronously by audout while the audio lock is already held.
void retired(void*, unsigned blocks) { audio.credits += blocks; }

uint32_t register_client(uint32_t pair, uint32_t driver_out) {
    if (audio.callback || audio.pumping) return X_STATUS_INSUFFICIENT_RESOURCES;
    if (!audio.span(pair, 8, false) || !audio.span(driver_out, 4, true)
        || !audio.span(audio.wrapper, 4, true) || offset(driver_out) == offset(audio.wrapper))
        return X_E_INVALIDARG;
    const auto address = audio.read(pair);
    const auto opaque = audio.read(pair + 4);
    if (!address || (address & 3)) return X_E_INVALIDARG;
    PPCFunc* fn = nullptr;
    try { fn = rex::runtime::ResolveIndirectFunction(address); }
    catch (const std::runtime_error&) { return X_E_INVALIDARG; }
    if (!fn) return X_E_INVALIDARG;
    if (!mix::Open(retired, nullptr)) return X_STATUS_UNSUCCESSFUL;
    audio.callback = fn;
    startupLog.note("Title registered its audio render callback");
    audio.credits = kDepth;
    audio.write(audio.wrapper, opaque);
    audio.write(driver_out, kDriver);
    return X_ERROR_SUCCESS;
}

uint32_t submit(uint32_t token, uint32_t samples) {
    if (!audio.callback || token != kDriver) return X_STATUS_INVALID_HANDLE;
    if (!audio.span(samples, mix::bytes, false)) {
        // A rejected block never reaches audout, so no retirement will
        // replenish its reservation. The next pump can request a retry.
        if (audio.pending) { --audio.pending; ++audio.credits; }
        return X_E_INVALIDARG;
    }
    if (audio.pending) --audio.pending;
    else if (audio.credits) --audio.credits;
    else return X_ERROR_BUSY;
    if (mix::Submit(audio.base + offset(samples))) {
        if(!audio.frames++)startupLog.note("Title submitted first 256-sample audio block");
        return X_ERROR_SUCCESS;
    }
    audio.stop();
    return X_STATUS_UNSUCCESSFUL;
}

uint32_t output(uint32_t offset, uint32_t value) {
    if (!audio.span(offset, 4, true)) return X_E_INVALIDARG;
    audio.write(offset, value);
    return X_ERROR_SUCCESS;
}
}

bool BindXAudio(uint8_t* base, AudioRangeCheck check, uint32_t wrapper) {
    std::lock_guard lock(guard);
    if (audio.base || !base || !check || !range(wrapper,4) || (wrapper & 3)
        || !check(wrapper, 4, true)) return false;
    audio.base = base;
    audio.valid = check;
    audio.wrapper = wrapper;
    return true;
}

bool AudioClientReady(){std::lock_guard lock(guard);return audio.callback!=nullptr;}
bool UnbindXAudio() {
    std::lock_guard lock(guard);
    if (audio.pumping) return false;
    audio.stop();
    audio = {};
    return true;
}

int PumpXAudio(PPCContext& worker) {
    std::unique_lock lock(guard);
    if (audio.pumping) return -1;
    if (!audio.callback) return 0;
    const unsigned available=audio.credits;
    if (!mix::Service()) { audio.stop(); return -1; }
    const bool report=audio.account(audio.credits-available);
    if(requestMenuLead.exchange(false,std::memory_order_relaxed)){
#ifdef BAND3_NX2_FULL_HOST
        if(!std::getenv("NX2_TEST_NO_MENU_LEAD"))
#endif
        {
            // Request only the extra device slots. Normal guest callbacks
            // supply the PCM, which still retires on the device clock.
            audio.credits+=kMaxDepth-audio.depth;
            audio.depth=kMaxDepth;
            audio.stable=0;
        }
    }
    const uint32_t stack = worker.r1.u32;
    if (stack <= kGuard || (stack & 15u) || !audio.span(stack - kGuard, kGuard, true)
        || !audio.span(audio.wrapper, 4, false)) return -1;
    int sent = 0;
    while (audio.callback && audio.credits && sent < int(audio.depth)) {
        auto* const fn = audio.callback;
        auto* const base = audio.base;
        const auto lr = worker.lr;
        const auto sp = worker.r1.u64;
        // The render client reads its callback argument through this guest
        // pointer. Release the lock while invoking the real PPC callback,
        // which normally submits a block by re-entering the import below.
        worker.r3.u64 = audio.wrapper;
        worker.r1.u64 = stack - kGuard;
        worker.lr = 0xBCBCBCBC;
        audio.pumping = true;
        --audio.credits;
        ++audio.pending;
        lock.unlock();
        try { fn(worker, base); }
        catch (...) {
            worker.lr = lr;
            worker.r1.u64 = sp;
            lock.lock();
            audio.pumping = false;
            audio.stop();
            throw;
        }
        worker.lr = lr;
        worker.r1.u64 = sp;
        lock.lock();
        audio.pumping = false;
        ++sent;
    }
    if(audio.callback && (sent || report || available!=audio.credits))
        RecordAudioProgress(audio.frames,audio.drains);
    if(report && audio.callback)audio.report();
    return sent;
}

extern "C" REX_FUNC(__imp__XAudioRegisterRenderDriverClient) {
    std::lock_guard lock(guard);
    ctx.r3.u64 = base && base == audio.base ? register_client(ctx.r3.u32,ctx.r4.u32) : X_E_INVALIDARG;
}
extern "C" REX_FUNC(__imp__XAudioUnregisterRenderDriverClient) {
    std::lock_guard lock(guard);
    if (base != audio.base || !audio.callback || ctx.r3.u32 != kDriver) {
        ctx.r3.u64 = X_STATUS_INVALID_HANDLE;
        return;
    }
    audio.stop();
    ctx.r3.u64 = X_ERROR_SUCCESS;
}
extern "C" REX_FUNC(__imp__XAudioSubmitRenderDriverFrame) {
    std::lock_guard lock(guard);
    ctx.r3.u64 = base && base == audio.base ? submit(ctx.r3.u32,ctx.r4.u32) : X_E_INVALIDARG;
}
extern "C" REX_FUNC(__imp__XAudioGetSpeakerConfig) {
    std::lock_guard lock(guard);
    ctx.r3.u64 = base && base == audio.base ? output(ctx.r3.u32,audio.speaker) : X_E_INVALIDARG;
}
extern "C" REX_FUNC(__imp__XAudioOverrideSpeakerConfig) {
    std::lock_guard lock(guard);
    if (!base || base != audio.base) { ctx.r3.u64 = X_E_INVALIDARG; return; }
    // The guest chooses the advertised speaker mask. Its final mixer still
    // supplies six 256-sample planes, downmixed by the host audout backend.
    audio.speaker = ctx.r3.u32;
    ctx.r3.u64 = X_ERROR_SUCCESS;
}
extern "C" REX_FUNC(__imp__XAudioGetVoiceCategoryVolume) {
    std::lock_guard lock(guard);
    // ReXGlue reports unity for category gain. The user's master volume
    // is applied once, when the final six-channel mix leaves the guest.
    ctx.r3.u64 = base && base == audio.base
        ? output(ctx.r4.u32,std::bit_cast<uint32_t>(1.f)) : X_E_INVALIDARG;
}
}
