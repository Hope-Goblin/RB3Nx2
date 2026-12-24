// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"

namespace band3::nx2 {
// Bind on the startup worker. Each guest caller needs a registered KPCR,
// KTHREAD and TLS area in the same Arena, held mapped during execution.
// No worker creation or thread handles are implied by this binding.
bool BindThreads(guestmem::Arena& arena);
// Stop guest execution first. Call on the binding worker before UnbindSync
// and Arena::Reset. Restores the host worker's original base priority.
bool UnbindThreads();
}
