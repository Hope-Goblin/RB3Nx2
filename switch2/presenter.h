// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "screen.h"
#include <array>
#include <vector>
#include "src/Render/soft_raster.h"

namespace band3::nx2 {
// One in-memory slopband3 frame, with an explicit destination pitch in pixels.
// Framebuffer storage is owned by libounce and is valid for one presentation only.
class Presenter {
public:
    bool Render(const render::FrameCapture& scene, const render::RasterOptions& options);
    bool Present(const Canvas& dest, int x=0, int y=0) const;
    const render::RasterStats& Stats() const {return stats;}
private:
    int width=0, height=0;
    std::vector<uint32_t> rgba;
    render::RasterStats stats{};
};
void DrawKeys(const Canvas& dest,int x,int y,bool drums,const std::array<bool,5>& held);
}
