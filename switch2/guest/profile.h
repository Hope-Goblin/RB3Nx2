// SPDX-License-Identifier: GPL-2.0-only
#pragma once

namespace band3::nx2 {
namespace guestmem { class Arena; }
// All local input slots start signed out. No profile storage or online account
// is mounted. Voice accessories report absent. Bind before guest workers
// start and unbind after stopping them.
bool BindProfile(guestmem::Arena& arena);
void UnbindProfile();
} // namespace band3::nx2
