// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"

namespace band3::nx2 {
// Anonymous events, semaphores and recursive mutexes. Bind after reserving the arena and keep it
// alive until all guest workers stop. Unbinding releases outstanding handles.
bool BindEvents(guestmem::Arena& arena);
bool UnbindEvents();
void PumpEventTimers();
void AbandonMutants(std::uint32_t pcr);
// Allocate a manual-reset wait handle for an in-process service. Zero on
// failure. The service releases it with CloseEventHandle before unbinding.
std::uint32_t CreateManualEvent(guestmem::Arena& arena,bool initial);
// Called by the shared NtClose dispatcher. Other handle types return false.
bool CloseEventHandle(std::uint32_t handle);
// Synchronous file operations use the same validated event object and
// waiter queue as the guest's NtClearEvent / NtSetEvent imports.
bool SetReadEvent(guestmem::Arena& arena,std::uint32_t handle,bool signaled);
}
