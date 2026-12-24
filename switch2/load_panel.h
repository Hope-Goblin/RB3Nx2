// SPDX-License-Identifier: GPL-2.0-only
// Loading and hint panel drawn over the finished picture, never into the
// title's own frame history.
#pragma once
#include "screen.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace band3::nx2 {
struct LoadPanel {
    const Canvas& screen;
    void box(float x,float y,float w,float h,float radius,Color color,float alpha) const {
        screen.box(x,y,w,h,radius,color,alpha);
    }
    // phase is seconds on any steady clock. It only moves the activity bar.
    void draw(std::string_view label,bool busy,unsigned long long seconds,double phase) const {
        char elapsed[24]{};
        if(busy && seconds>=2)std::snprintf(elapsed,sizeof elapsed,"%llu s",seconds);
        const int text=screen.width(25,label,true),time=elapsed[0]?screen.width(19,elapsed):0;
        const int inner=std::max(busy?340:0,text+(busy?72:0));
        const int w=inner+(busy?56:84),h=busy?74:54,x=(1280-w)/2,y=busy?552:562;
        box(float(x)-1,float(y)+3,float(w)+2,float(h)+2,7,RGB(0,0,0),.30f);
        box(float(x)-1,float(y)-1,float(w)+2,float(h)+2,7,rule,.8f);
        box(float(x),float(y),float(w),float(h),6,page,.93f);
        if(!busy){
            box(float(x)+24,float(y)+21,12,12,6,green,1);
            screen.text(x+52,y+35,25,label,white,true);
            return;
        }
        screen.text(x+28,y+36,25,label,white,true);
        if(time)screen.text(x+w-28-time,y+35,19,elapsed,muted);
        // Show activity without inventing a percentage. The title reports
        // which panels are ready, not how much of the load remains.
        const float bx=float(x)+28,by=float(y)+51,bw=float(inner),bh=6;
        box(bx,by,bw,bh,3,rule,1);
        const double cycle=phase/1.35-std::floor(phase/1.35);
        const double eased=cycle<.5?4*cycle*cycle*cycle:1-std::pow(-2*cycle+2,3)/2;
        const float span=bw*.32f,at=bx-span+float(eased)*(bw+span);
        const float left=std::max(bx,at),right=std::min(bx+bw,at+span);
        if(right-left>=2)box(left,by,right-left,bh,std::min(3.f,(right-left)/2),gold,1);
    }
};
}
