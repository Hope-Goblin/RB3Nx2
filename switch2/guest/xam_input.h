// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>

// The full SDK used by the PowerPC wrappers and the host SDK subset expose
// different classes. Pass only the guest's big-endian wire bytes across.
enum class Band3InputOp : uint32_t { State, Caps, Vibration, Keystroke };
extern "C" uint32_t band3_nx2_xam_input(Band3InputOp operation,
    uint32_t user, uint32_t flags, uint8_t* buffer, size_t length) noexcept;
