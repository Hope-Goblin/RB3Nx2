// SPDX-License-Identifier: GPL-2.0-only
#include "presenter.h"
#include <algorithm>
#include <utility>

namespace band3::nx2 {
bool Presenter::Render(const render::FrameCapture& scene, const render::RasterOptions& options){
    width=height=0;
    stats={};
    if(!options.width || !options.height || options.width>1280 || options.height>720)return false;
    stats=render::Rasterize(scene,options,rgba);
    if(rgba.size()!=size_t(options.width)*options.height)return false;
    width=int(options.width);
    height=int(options.height);
    return true;
}
bool Presenter::Present(const Canvas& dest,int x,int y)const{
    if(!dest.p || dest.pitch<1280 || !width || !height ||
       x<0 || y<0 || x>1280-width || y>720-height)return false;
    for(int i=0;i<height;++i){
        std::copy_n(rgba.data()+i*width,width,dest.p+size_t(y+i)*dest.pitch+x);
    }
    return true;
}
// Five keys in the frets' colors. Drums use the same colors in pad order.
void DrawKeys(const Canvas& dest,int x,int y,bool drums,const std::array<bool,5>& held){
    for(int i=0;i<5;++i){
        const Color color=colors[drums && i!=4?(i+1)%4:i];
        const float left=float(x+75*i+2),top=float(y+6);
        dest.box(left,top,62,40,4,held[i]?color:RGB(40,37,35));
        if(!held[i])dest.box(left,top+36,62,4,2,color);
    }
}
} // namespace band3::nx2
