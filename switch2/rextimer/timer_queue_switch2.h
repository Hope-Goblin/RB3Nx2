// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <rex/thread/timer_queue.h>

namespace rex::thread {

// Terminal, idempotent shutdown. From the worker this only requests stop.
// Call from the application thread before releasing audio and app resources.
// Release any lock a callback may acquire before shutdown or Disarm().
void ShutdownTimerQueue();

}  // namespace rex::thread
