/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

// Extracted from ReXGlue v0.10.1 include/rex/thread.h. The complete
// desktop thread API and its timer-queue dependencies are not needed here.
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <rex/assert.h>

namespace rex::thread {

// This is more like an Event with self-reset when returning from Wait()
class Fence {
 public:
  Fence() : signal_state_(0) {}

  void Signal() {
    std::unique_lock<std::mutex> lock(mutex_);
    signal_state_.store(signal_state_.load() | SIGMASK_, std::memory_order_release);
    cond_.notify_all();
  }

  // Wait for the Fence to be signaled. Clears the signal on return.
  void Wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    assert_true((signal_state_.load() & ~SIGMASK_) < (SIGMASK_ - 1) && "Too many threads?");

    // keep local copy to minimize loads
    auto signal_state = signal_state_.fetch_add(1) + 1;
    for (; !(signal_state & SIGMASK_); signal_state = signal_state_.load()) {
      cond_.wait(lock);
    }

    // We can't just clear the signal as other threads may not have read it yet
    assert_true((signal_state & ~SIGMASK_) > 0);  // wait_count > 0
    if (signal_state == (1 | SIGMASK_)) {         // wait_count == 1
      // Last one out turn off the lights
      signal_state_.store(0, std::memory_order_release);
    } else {
      // Oops, another thread is still waiting, set the new count and keep the
      // signal.
      signal_state_.store(--signal_state, std::memory_order_release);
    }
  }

 private:
  using state_t_ = uint_fast32_t;
  static constexpr state_t_ SIGMASK_ = state_t_(1) << (sizeof(state_t_) * 8 - 1);

  std::mutex mutex_;
  std::condition_variable cond_;
  // Use the highest bit (sign bit) as the signal flag and the rest to count
  // waiting threads.
  std::atomic<state_t_> signal_state_;
};

}  // namespace rex::thread
