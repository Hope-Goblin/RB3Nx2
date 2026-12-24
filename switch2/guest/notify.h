// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"

namespace band3::nx2 {
// Bind after BindEvents, unbind before UnbindEvents. These listeners own
// manual-reset wait handles until NtClose or the end of the title session.
bool BindNotify(guestmem::Arena& arena);
void UnbindNotify();
bool CloseNotifyHandle(std::uint32_t handle);
// Publish a host change to every subscribed guest queue. A false result
// means the service is offline or a queue could not accept the change.
bool BroadcastNotify(std::uint32_t id,std::uint32_t value);
std::uint32_t NotifyPosition();
}
