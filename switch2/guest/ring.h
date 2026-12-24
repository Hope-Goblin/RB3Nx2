// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>

namespace rex::runtime { class MMIOHandler; }
namespace band3::render::sync_gpu { struct SwapPacket; }
namespace band3::nx2 {
namespace guestmem { class Arena; }

struct RingHooks {
    // Synchronous callbacks on the guest worker. The packet and its span
    // expire when the callback returns. False stops the submission.
    bool (*swap)(const render::sync_gpu::SwapPacket& packet){};
    bool (*interrupt)(uint32_t source,uint32_t cpu){};
};

// One startup worker, with the MMIO handler already installed. Stop all
// guest callers before unbinding and releasing the MMIO handler or arena.
bool BindRing(guestmem::Arena& arena,rex::runtime::MMIOHandler& mmio,RingHooks hooks={});
// The title supplies the D3D device as its graphics interrupt callback
// context. Clear it on callback removal. The command pool can change on reset.
void SetRingDevice(uint32_t address);
// Called by the cooperative scheduler on the active guest thread. One
// interrupt at most per call, never while a GPU interrupt is active.
bool ServiceVblank();
void UnbindRing() noexcept;
} // namespace band3::nx2
