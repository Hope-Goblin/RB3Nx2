// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"
namespace band3::nx2 {
bool BindChecksums(guestmem::Arena&);
void UnbindChecksums();
}
