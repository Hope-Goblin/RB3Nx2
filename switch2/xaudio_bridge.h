// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>

// Guest and host are compiled against different subsets of the SDK. Only
// byte pointers and primitive types cross this audio boundary.
namespace band3::nx2::mix {
inline constexpr std::size_t bytes = 6 * 256 * sizeof(float);
using Release = void (*)(void*, unsigned);
// Serialize all four methods. Release runs synchronously under the caller's
// lock on retirement, rejection, or cancellation, never on a device thread.
bool Open(Release release, void* context);
bool Submit(const std::uint8_t* source);
bool Service();
void Close();
}
