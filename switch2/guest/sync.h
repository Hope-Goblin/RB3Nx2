// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"

namespace band3::nx2 {
// One guest process. The caller owns the arena and commits all startup
// regions before binding. Reserve KPROCESS 0x60, KPCR >=0x104, KTHREAD
// 0xab0 and a 4*slots byte dynamic TLS area, disjoint and word aligned.
// Launch a single host worker per registered guest thread with r13 = pcr.
// Keep each worker's PCR, KTHREAD and TLS mapped until it stops. Static
// (compiler) TLS at PCR+0 is configured separately by the bootstrap.
bool BindSync(guestmem::Arena& arena, std::uint32_t process, std::uint32_t slots=256);
bool RegisterSyncThread(std::uint32_t pcr, std::uint32_t kthread, std::uint32_t dynamic_tls);
// Stop the corresponding workers first. Registration removal fails while
// the thread owns a critical section, is waiting or has APCs disabled.
bool UnregisterSyncThread(std::uint32_t pcr);
// Stop all guest workers before unbinding and unbind before Arena::Reset.
bool UnbindSync();
// Only after the single startup thread has unwound completely.
bool DiscardStartupSync(std::uint32_t pcr);
// After joining all workers, including forced shutdown.
void DiscardStoppedThreads();
}
