// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <string_view>

namespace band3::nx2 {
using Color = uint32_t;
constexpr Color RGB(int r,int g,int b) {return 0xff000000u|(b<<16)|(g<<8)|r;}
constexpr Color page=RGB(12,11,11), panel=RGB(28,26,25), rule=RGB(58,54,51),
    ink=RGB(18,16,14), white=RGB(244,240,232), muted=RGB(168,161,152),
    gold=RGB(255,184,28), coral=RGB(255,140,102), green=RGB(92,214,120);
// The five frets, from green to orange.
constexpr Color colors[]={RGB(47,211,84),RGB(255,62,66),gold,RGB(58,134,255),RGB(255,126,30)};
class Canvas {
public:
    uint32_t* p;
    int pitch;
    void fill(int x,int y,int w,int h,Color c) const;
    void text(int x,int baseline,int size,std::string_view value,Color c=white,
              bool strong=false,int maxw=1200) const;
    int width(int size,std::string_view value,bool strong=false) const;
    void right(int x,int y,int size,std::string_view value,Color c=white, bool strong=false) const;
    // Heavy, narrow face for page titles.
    void title(int x,int baseline,int size,std::string_view value,Color c=white,int maxw=1200) const;
    int titleWidth(int size,std::string_view value) const;
    // Antialiased shapes. alpha is 0..1.
    void box(float x,float y,float w,float h,float radius,Color c,float alpha=1) const;
    void disc(float cx,float cy,float rx,float ry,Color c,float alpha=1) const;
    void picture(int x,int y,int w,int h,const uint32_t* rgba) const;
private:
    void write(int x,int y,int size,int face,std::string_view value,Color c,int maxw) const;
};
}  // namespace band3::nx2
