// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>

namespace band3 {
namespace render { struct FrameCapture; }
namespace nx2 {
namespace guestmem { class Arena; }

// Owned by the serialized scene producer. Fast mode includes byte-validated
// glyph snapshots in the same limits and counters as packed geometry.
// Queued draws keep immutable geometry alive after eviction or teardown.
struct PackedMeshCacheStats {
    std::uint64_t hits{},misses{};
    std::size_t bytes{},entries{};
};
PackedMeshCacheStats GetPackedMeshCacheStats() noexcept;
void ClearPackedMeshCache() noexcept;

// Call once per DrawFaces inside DxMesh::DrawShowing. The caller owns frame
// synchronization and keeps guest pages stable for the duration of the copy.
// Fur materials are refused unless the caller takes one layer on purpose.
bool CaptureMesh(guestmem::Arena&,render::FrameCapture&,std::uint32_t mesh,
                 std::uint32_t mat,std::uint32_t camera,bool fur=false);
// The emissive map of the draws from `first` on, all with this material, as
// additive draws behind them, or in the place of black ones. Returns how many. Call it after the
// base draws have their shade state, which must not cover these.
std::size_t CaptureGlow(guestmem::Arena&,render::FrameCapture&,std::uint32_t mat,std::size_t first);
// One DxMultiMesh::DrawShowing material pass. Each rigid instance gets
// its own world transform, sharing immutable geometry and texture data.
// An empty list succeeds. Invalid lists leave the output frame untouched.
bool CaptureMultiMesh(guestmem::Arena&,render::FrameCapture&,std::uint32_t multimesh,
                      std::uint32_t mat,std::uint32_t camera);
} // namespace nx2
} // namespace band3
