// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>

struct PPCContext;

namespace band3::nx2 {
// Provide a stable guest virtual base and check committed permissions on
// each access. CheckRange must not re-enter XAudio. Reserve a 4-byte guest
// slot for the callback argument wrapper. Stop the launcher's audio service
// before binding and retain the mappings until UnbindXAudio succeeds.
using AudioRangeCheck = bool (*)(std::uint32_t address, std::size_t bytes, bool write);
bool BindXAudio(std::uint8_t* base, AudioRangeCheck check, std::uint32_t wrapper);
// Call at least every 5 ms from the bound guest audio thread with its own
// stack and TLS. Returns callbacks dispatched, zero when idle or -1 on
// invalid context, overlapping pump or device error. Exceptions in a guest
// callback propagate after restoring the stack and link register.
int PumpXAudio(PPCContext& worker);
// False while a guest callback is active. Join the worker before shutdown.
bool AudioClientReady();
bool UnbindXAudio();
}
