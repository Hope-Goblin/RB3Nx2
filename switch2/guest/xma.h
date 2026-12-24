// SPDX-License-Identifier: GPL-2.0-only
#pragma once
namespace rex::runtime { class MMIOHandler; }
namespace band3::nx2 {
namespace guestmem { class Arena; }
// Reserve the physical context pages before guestmem::Bind. Stop guest
// workers and call guestmem::Unbind before releasing these pages.
bool BindXma(guestmem::Arena&,rex::runtime::MMIOHandler&);
void UnbindXma() noexcept;
}
