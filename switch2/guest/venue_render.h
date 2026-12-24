// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "src/Render/soft_raster.h"
#include "src/Render/frame_compose.h"
#include <algorithm>
#include <chrono>
#include <iterator>
#include <vector>

namespace band3::nx2 {
// Single, independent, owned snapshot of the pre-postprocess back buffer.
// Populated and consumed only by the guest owner. operator() is the one
// operation allowed on the renderer. No guest memory or live HUD state.
struct VenueRender {
    static constexpr unsigned width=640,height=360;
    render::FrameCapture scene;
    std::vector<uint32_t> image;
    uint64_t elapsedUs{};
    static bool canSplit(const render::FrameCapture& raw){
        const auto end=raw.post_boundary;
        return render::KindOf(raw)==render::FrameKind::kWorld && end && end<=raw.draws.size() &&
               raw.passes.size()==1 && !raw.passes[0].tex_obj && !raw.passes[0].first_draw &&
               raw.passes[0].draw_count==raw.draws.size();
    }
    bool split(render::FrameCapture& raw){
        if(!canSplit(raw))return false;
        const auto end=raw.post_boundary;
        // Transfer the already transformed meshes, bone vectors and texture
        // owners. Only the UI remains in the submitted frame on this thread.
        scene.frame=raw.frame;
        scene.game_frame=raw.game_frame;
        scene.proc_cmds=render::kProcWorld;
        scene.post_boundary=end;
        scene.has_clear_color=raw.has_clear_color;
        std::copy_n(raw.clear_color,4,scene.clear_color);
        scene.shades=raw.shades;
        scene.cameras=raw.cameras;
        scene.passes=raw.passes;
        scene.passes[0].draw_count=end;
        auto boundary=raw.draws.begin()+end;
        scene.draws.assign(std::make_move_iterator(raw.draws.begin()),std::make_move_iterator(boundary));
        raw.draws.erase(raw.draws.begin(),boundary);
        raw.post_boundary=0;
        raw.passes[0].draw_count=uint32_t(raw.draws.size());
        return true;
    }
    void operator()(){
        using Clock=std::chrono::steady_clock;
        auto start=Clock::now();
        render::RasterOptions opts{};
        opts.width=width;opts.height=height;opts.msaa=1;
        opts.texture_passes=opts.normal_maps=opts.self_shadow=opts.lighting=false;
        // Gamma belongs to the finished picture, after drawing the notes.
        opts.gamma=opts.post=opts.post_buffer=opts.pre_buffer=opts.trails=false;
        render::Rasterize(scene,opts,image);
        elapsedUs=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
    }
    bool resolve(std::vector<uint32_t>& picture) {
        if(image.size()!=width*height || picture.size()!=width*height)return false;
        // The compositor and the worker use the same extent. Exchange the
        // two allocations at completion. A black transition stays private.
        for(size_t i=0;i<image.size();i+=17){
            if(image[i]&0x00f8f8f8){
                picture.swap(image);
                return true;
            }
        }
        return false;
    }
};
}
