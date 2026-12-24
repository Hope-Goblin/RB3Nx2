// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

namespace band3::render { struct FrameCapture; }
namespace band3::gpu {
struct TrackMotion;
// Switch 2 uses a single GPU client for both the launcher and the game.
// Desktop tests read back the same 720p target without creating a window.
class Renderer {
    struct Impl;
    std::unique_ptr<Impl> p;
    void fail(const char* message);
public:
    Renderer();
    ~Renderer();
    bool start(void (*log)(const char*),void (*checkpoint)());
    bool active() const;
    void checkpoint(void (*fn)());
    void close();
#ifdef __SWITCH2__
    // Null pixels present the last completed native GPU target.
    bool present(const uint32_t* pixels,uint32_t w,uint32_t h,
                 uint32_t left,uint32_t top,uint32_t width,uint32_t height);
#endif
    // Retain an immutable snapshot until the next complete overlay. Both
    // passes share a submission, with no CPU readback of the venue.
    bool world(const render::FrameCapture&);
    bool overlay(const render::FrameCapture&,const std::vector<uint32_t>& background,
                 std::vector<uint32_t>& output,bool direct=false,bool staticMenu=false,
                 const TrackMotion* motion=nullptr);
    // Exclusive access until the next capture. Offsets always refer to
    // the same rebased camera. The owner handles any driver exception.
    bool canRedrawTrack() const;
    bool redrawTrack(float seconds,std::vector<uint32_t>* readback=nullptr);
    void resetWorld();
};
}
