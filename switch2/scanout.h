// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "guest/display_rect.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace band3::nx2 {
// A held world swap can leave the compositor displaying the last overlay.
// Never assume two draws with the same pixel pointer contain the same data.
// Only the scene owner knows the pixels were actually held, and at most
// one consecutive display submission may be elided.
class ScanoutHistory {
    DisplayRect previous{};
    bool ready=false;
public:
    bool advance(DisplayRect rect,bool eligible,bool held) noexcept {
        const bool repeat=ready && eligible && held &&
            rect.x==previous.x && rect.y==previous.y &&
            rect.width==previous.width && rect.height==previous.height;
        previous=rect;
        ready=eligible && !repeat;
        return repeat;
    }
};

// A 720p movie or a 360p software scene feeds a 720p RGBA8 display. Destination
// pitch is in pixels. Cache source coordinates, never a framebuffer pointer.
class ScanoutBlit {
    using U=std::uint32_t;
    static constexpr U width=1280,height=720,black=0xff000000u;
    std::array<std::uint16_t,width> columns{};
    std::array<U,height> rows{};
    U cachedWidth{},cachedHeight{},sourceWidth{},sourceHeight{};
public:
    static constexpr bool valid(U w,U h,DisplayRect r) noexcept {
        return ((w==width && h==height) || (w==width/2 && h==height/2)) &&
               r.width && r.height && r.width<=width && r.x<=width-r.width &&
               r.height<=height && r.y<=height-r.height;
    }
    bool write(const U* src,U w,U h,DisplayRect r,U* dst,U pitch) noexcept {
        if(!src || !dst || pitch<width || !valid(w,h,r))return false;
        if(w==width && r.width==width && r.height==height && pitch==width){
            std::copy_n(src,width*height,dst);
            return true;
        }
        if(w==width/2 && r.width==width && r.height==height){
            for(U y=0;y<h;++y){
                auto* line=dst+std::size_t(y)*2*pitch;
                for(U x=0;x<w;++x)line[2*x]=line[2*x+1]=src[y*w+x];
                std::copy_n(line,width,line+pitch);
            }
            return true;
        }
        if(cachedWidth!=r.width || sourceWidth!=w){
            for(U x=0;x<r.width;++x)
                columns[x]=std::uint16_t((2*x+1)*w/(2*r.width));
            cachedWidth=r.width;
            sourceWidth=w;
        }
        if(cachedHeight!=r.height || sourceHeight!=h){
            for(U y=0;y<r.height;++y)
                rows[y]=((2*y+1)*h/(2*r.height))*w;
            cachedHeight=r.height;
            sourceHeight=h;
        }
        // The display can return a different image on every swap. Redraw
        // just the edge bands and leave any pitch padding untouched.
        auto line=[&](U y){return dst+std::size_t(y)*pitch;};
        for(U y=0;y<r.y;++y)std::fill_n(line(y),width,black);
        for(U y=0;y<r.height;++y){
            const U* input=src+rows[y];
            U* output=line(y+r.y);
            std::fill_n(output,r.x,black);
            std::fill(output+r.x+r.width,output+width,black);
            output+=r.x;
            if(r.width==w)std::copy_n(input,w,output);
            else if(r.width==1216 && w==width){
                // 5% overscan maps every 20 input pixels to 19. The same
                // center-sample rule as columns[] skips index 9 each time.
                for(U i=0;i<64;++i){
                    std::copy_n(input+20*i,9,output+19*i);
                    std::copy_n(input+20*i+10,10,output+19*i+9);
                }
            }else{
                for(U x=0;x<r.width;++x)output[x]=input[columns[x]];
            }
        }
        for(U y=r.y+r.height;y<height;++y)std::fill_n(line(y),width,black);
        return true;
    }
};
} // namespace band3::nx2
