// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>

namespace band3 {
namespace render { struct DrawItem; struct FrameCapture; struct Geometry; }
namespace nx2 {
namespace guestmem { class Arena; }

// Set for the lifetime of a Fast scene, on either renderer. Alternating
// world and HUD passes both need their immutable textures and geometry.
inline bool expandedCaptureCaches=false;

// The guest draws outfits once and samples them over many swaps. Capture
// their no-depth layers separately from the visible frame. Finish before
// the title emits its mip downsamples. Unsupported passes have no sink.
void BeginDiffuseTarget(guestmem::Arena&, std::uint32_t target) noexcept;
render::FrameCapture* PendingDiffuseTarget() noexcept;
bool EndDiffuseTarget(guestmem::Arena&, std::uint32_t target) noexcept;

// Register the serialized back buffer at bind and after each move/reset.
// Until then only append draws, keeping earlier geometry, textures and
// bone counts immutable. Other frames are always measured from scratch.
// ClearDiffuseCache also ends registration.
void TrackCaptureFrame(const render::FrameCapture&) noexcept;
// Once a live venue has finished, let its foreground borrow unused space
// from the other half of the same fixed geometry + texture budget.
void BeginTrackOverlay(const render::FrameCapture&) noexcept;
// Changes with every registered picture. 0 while none is registered.
std::uint32_t CaptureSerial() noexcept;
bool FitsMeshBudget(const render::FrameCapture&, std::size_t addedBytes) noexcept;
// Only for cache hits whose full source bytes have already been validated.
bool FitsSharedMeshBudget(const render::FrameCapture&, const render::Geometry&,
                          std::size_t boneBytes) noexcept;

// Caller serializes writes to the frame and keeps the referenced pages mapped.
// The resulting frame owns all decoded pixels and vertices.
bool CaptureRect(guestmem::Arena&, render::FrameCapture&, std::uint32_t rnd,
                 std::uint32_t rect, std::uint32_t mat, std::int32_t shader,
                 std::uint32_t color, std::uint32_t color1, std::uint32_t color2,
                 const render::DrawItem* resolvedMovie=nullptr);

// Shared by back-buffer rectangle and mesh capture. The texture argument is a
// DxTex guest address, or zero for an untextured material. No frame mutation.
bool AttachDiffuse(guestmem::Arena&, const render::FrameCapture&, std::uint32_t texture,
                   render::DrawItem&);

// Owned by the serialized scene capture. Clearing releases cache references
// only. Queued draws retain their own immutable copies.
struct DiffuseCacheStats {
    std::uint64_t hits{}, misses{};
    std::size_t bytes{}, entries{};
    std::uint64_t resolvedTargets{}, targetHits{}, materialFallbacks{};
    std::uint64_t trackTextureBorrows{}, trackMeshBorrows{}, trackBudgetMisses{};
    std::uint64_t worldTextureBorrows{}, worldMeshBorrows{}, worldBudgetMisses{};
    std::uint64_t comparedBytes{}, sampled{}, movieReuses{};
};
DiffuseCacheStats GetDiffuseCacheStats() noexcept;
void ClearDiffuseCache() noexcept;

// Read three DxTex objects and produce one owned immutable RGBA snapshot.
bool DecodeMoviePlanes(guestmem::Arena&, const render::FrameCapture&,
                       std::uint32_t y, std::uint32_t cr, std::uint32_t cb, render::DrawItem&);
} // namespace nx2
} // namespace band3
