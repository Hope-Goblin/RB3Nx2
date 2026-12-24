// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <algorithm>
#include <cstdint>
namespace band3::nx2 {
// Most guest threads take turns with the title. The audio mixer, its XAudio
// producer and the song decoder run beside it on other cores, as they did on
// the Xbox. Set only in those native threads. They never enter the scheduler.
inline thread_local bool parallelGuest=false;
// Throws in a parallel worker when the session ends. Call while blocked.
inline void (*parallelCheck)()=nullptr;
// Longest native sleep between two such checks.
constexpr uint64_t parallelSlice=2'000'000;
// Installed while the guest scheduler owns all guest calls. The original
// host-only unit tests retain independent blocking and priority behavior.
struct WorkerHooks {
    void (*delay)(uint32_t,uint64_t){};
    void (*waitHandle)(uint32_t,const uint32_t*,uint64_t){};
    void (*waitUnlock)(uint32_t,const uint32_t*){};
    bool (*close)(uint32_t){};
    bool (*priority)(uint32_t,bool,uint32_t,uint32_t&){};
    uint32_t (*affinity)(uint32_t,uint32_t,uint32_t){};
};
inline WorkerHooks workerHooks{};

// Long native draw passes can span several audio blocks. Installed only
// while the guest scheduler owns the calling thread. Also usable by the
// standalone renderer, where there is no active mixer.
inline void (*mixerPoll)(){};
// Only the owner of the cooperative scheduler may grant a guest callback.
// The native renderer consumes immutable snapshots on a separate stack.
inline thread_local bool nativeRasterThread=false;
inline void MixerCheckpoint(){ if(!nativeRasterThread && !parallelGuest && mixerPoll)mixerPoll(); }
}
