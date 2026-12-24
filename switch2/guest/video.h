// SPDX-License-Identifier: GPL-2.0-only
#pragma once

namespace band3::nx2 {
namespace guestmem { class Arena; }
// Bind once after the window and guest arena are ready. Zero queries the
// nominal VI2 mode on NX2, falling back to 60 Hz when unavailable.
// Stop guest threads before unbinding or releasing the arena.
bool BindVideo(guestmem::Arena& arena, float nominal_hz=0) noexcept;
void UnbindVideo() noexcept;
} // namespace band3::nx2
