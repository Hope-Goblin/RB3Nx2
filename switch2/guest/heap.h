// SPDX-License-Identifier: GPL-2.0-only
#pragma once

namespace band3::nx2 {
inline constexpr unsigned kTitleHeapBase=0x40000000u;
inline constexpr unsigned kTitleHeapBytes=0x20000000u;
inline constexpr unsigned kTitleHeapEnd=kTitleHeapBase+kTitleHeapBytes;
namespace guestmem { class Arena; }
// Use on a reserved arena before guestmem::Bind. The CRT owns guest virtual
// [0x40000000, 0x60000000). Binding fails if any page is already in use.
// Shut down guest callers, then guestmem::Unbind, then UnbindHeap, then reset
// the arena. No arena page tables are modified by the four heap hooks.
bool BindHeap(guestmem::Arena& arena);
void UnbindHeap();
}
