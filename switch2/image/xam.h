// SPDX-License-Identifier: GPL-2.0-only
#pragma once

namespace band3::nx2::guestmem { class Arena; }
namespace band3::nx2::image {
// Bind the already staged main module after BindMetadata. Stop guest
// callers and unbind before releasing the image metadata or its arena.
bool BindXam(guestmem::Arena& arena) noexcept;
void UnbindXam() noexcept;
} // namespace band3::nx2::image
