// SPDX-License-Identifier: GPL-2.0-only
#pragma once
namespace band3::nx2 {
namespace guestmem { class Arena; }
// Bind with the other guest services. Only the current guest can use
// the hooks, and all title workers must be stopped before unbinding.
void BindSongIds(guestmem::Arena& arena);
void UnbindSongIds() noexcept;
}
