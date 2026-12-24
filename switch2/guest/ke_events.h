// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"

namespace band3::nx2 {
// Dispatcher events are 16-byte objects resident in guest memory. All calls
// run on the same host worker, including across cooperative context switches.
bool BindKeEvents(guestmem::Arena& arena);
void UnbindKeEvents();

// Called only after a wait could not complete immediately. A parked worker
// may run the scheduler until KeWaitReady(pcr) or the deadline. Return true
// to recheck, false for a timeout. UINT64_MAX indicates an infinite wait.
using KeEventPump=bool (*)(std::uint32_t pcr,std::uint32_t first_address,
                           std::uint64_t remaining_ns);
void SetKeEventPump(KeEventPump pump);
bool KeWaitReady(std::uint32_t pcr);

// Between handoffs, checking several parked workers needs only one probe
// of the guest event headers. Start a new scan whenever guest code runs.
class KeWaitScan {
    bool settled=false;
public:
    bool ready(std::uint32_t pcr);
};

// A wake belongs to the waiting worker even after manual reset. Prefer
// KeWaitReady to polling this state when a worker is already waiting.
bool KeEventSignaled(std::uint32_t address);
bool SignalKeEvent(std::uint32_t address,bool set=true); // returns previous state
} // namespace band3::nx2
