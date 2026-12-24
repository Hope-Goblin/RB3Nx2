// SPDX-License-Identifier: GPL-2.0-only
#pragma once

namespace band3::nx2 {
namespace guestmem { class Arena; }

// One instance per running module. Bind after BindHeap, then unbind before
// UnbindHeap once guest callers have stopped. No additional arena commits.
bool BindSystemAlloc(guestmem::Arena& arena);
void UnbindSystemAlloc();
}
