// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"
#include <rex/ppc/context.h>
namespace band3::nx2 {
bool BindWorkers(guestmem::Arena&);
void UnbindWorkers() noexcept;
PPCContext* WorkerContext() noexcept;
void SetWorkerVblank(bool (*fn)());
void StartMixer(PPCFunc* body);
void YieldMixer(uint32_t pcr);
void PumpWorkers();
// Let the audio, movie and archive workers run on other cores.
// Call before the first worker exists.
void AllowParallelWorkers(bool);
}
