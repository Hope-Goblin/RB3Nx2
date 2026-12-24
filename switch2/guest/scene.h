// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "ring.h"
namespace band3::nx2 {
// The current renderer captures guest back-buffer draws synchronously.
// It binds only for the lifetime of the single startup worker.
bool BindScene(guestmem::Arena&);
bool SceneGpuActive() noexcept;
void UnbindScene() noexcept;
bool PresentScene(const render::sync_gpu::SwapPacket&);
}
