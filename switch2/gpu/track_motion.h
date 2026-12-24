// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <cstddef>

namespace band3::gpu {
// TU5 TrackDir::DrawShowing selects both stationary and scrolling camera
// matrices on the same camera object. Record the ranges, not just its ID.
struct TrackMotion {
    struct Range {
        std::size_t begin{},end{};
        uint32_t camera{};
        float speed{};
    };
    std::array<Range,16> ranges{};
    unsigned count{};
    bool invalid{};
    int32_t songMs{-1};
    float sourceSeconds{},correctionSeconds{};
    void dropPrefix(std::size_t prefix){
        for(unsigned i=0;i<count;++i){
            auto& r=ranges[i];
            if(r.begin<prefix){invalid=true;return;}
            r.begin-=prefix;r.end-=prefix;
        }
    }
    void add(std::size_t first,std::size_t last,uint32_t camera,float speed){
        if(first==last || !camera)return;
        if(first>last || count==ranges.size() || (count && first<ranges[count-1].end) ||
           !std::isfinite(speed) || speed<=0 || speed>10000.f){invalid=true;return;}
        ranges[count++]={first,last,camera,speed};
    }
    float speedAt(std::size_t index,uint32_t camera) const {
        if(!invalid)for(unsigned i=0;i<count;++i){
            const auto& r=ranges[i];
            if(index<r.begin)break;
            if(index<r.end)return r.camera==camera?r.speed:0;
        }
        return 0;
    }
};
struct TrackSelection {
    std::size_t first{};
    uint32_t camera{};
    float speed{};
    void select(TrackMotion& motion,uint32_t lr,uint32_t id,std::size_t index){
        if(camera)motion.add(first,index,camera,speed);
        // The two translated transforms live at stack offsets 352 and
        // 416. The four virtual Select calls follow their installation.
        camera=(lr==0x827dd8cc || lr==0x827dd90c || lr==0x827dd9cc || lr==0x827dd9f4)?id:0;
        first=index;
    }
};
}
