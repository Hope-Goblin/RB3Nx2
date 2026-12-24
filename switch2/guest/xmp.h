// SPDX-License-Identifier: GPL-2.0-only
#pragma once

namespace band3::nx2 {
namespace guestmem { class Arena; }
// One title per arena. Bind before starting guest workers and unbind after
// they have stopped. This service controls local background music policy.
bool BindXmp(guestmem::Arena& arena);
void UnbindXmp();
} // namespace band3::nx2
