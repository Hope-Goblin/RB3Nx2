// SPDX-License-Identifier: GPL-2.0-only
// Text and shapes of the launcher. Glyphs sit on quarter pixels and are kerned.
#include "screen.h"
#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include <cmath>
#define STB_TRUETYPE_IMPLEMENTATION
#include "src/ThirdParty/stb/stb_truetype.h"

#ifdef __SWITCH2__
#define NX_FACE(name,file) ".balign 16\n.global " name "\n" name ":\n.incbin \"switch2/assets/font/" file "\"\n"
asm(".pushsection .rodata\n"
    NX_FACE("nxText","Archivo-Text.ttf") NX_FACE("nxStrong","Archivo-Strong.ttf")
    NX_FACE("nxTitle","Archivo-Title.ttf") ".popsection\n");
extern "C" const unsigned char nxText[],nxStrong[],nxTitle[];
#else
#include <fstream>
#endif

namespace band3::nx2 {
namespace {
struct Glyph {
    int dx,dy,w,h;
    std::vector<unsigned char> mask;
};
struct Fonts {
    stbtt_fontinfo f[3]{};
    std::map<uint64_t,Glyph> cache;
    std::map<uint64_t,float> steps;
#ifndef __SWITCH2__
    std::vector<unsigned char> src[3];
#endif
    Fonts() {
#ifdef __SWITCH2__
        const unsigned char* faces[]={nxText,nxStrong,nxTitle};
#else
        const char* names[]={"Text","Strong","Title"};
        const unsigned char* faces[3];
        for(int i=0;i<3;++i){
            std::ifstream in(std::string("switch2/assets/font/Archivo-")+names[i]+".ttf",std::ios::binary);
            src[i].assign(std::istreambuf_iterator<char>(in),{});
            if(src[i].empty()) std::abort();
            faces[i]=src[i].data();
        }
#endif
        for(int i=0;i<3;++i)if(!stbtt_InitFont(&f[i],faces[i],0)) std::abort();
    }
    static unsigned known(unsigned cp){
        // Keep the cache bounded even with hundreds of user song titles.
        return cp<32 || (cp>383 && cp!=0x2026 && cp!=0x2013 && cp!=0x2019)?'?':cp;
    }
    // How far the pen moves from one letter to the next.
    float step(int size,int face,unsigned cp,unsigned next){
        const uint64_t id=((uint64_t(size)*4+face)<<32)|(uint64_t(cp)<<16)|next;
        if(auto it=steps.find(id);it!=steps.end())return it->second;
        if(steps.size()>20000)steps.clear();
        int advance=0;stbtt_GetCodepointHMetrics(&f[face],int(cp),&advance,nullptr);
        if(next)advance+=stbtt_GetCodepointKernAdvance(&f[face],int(cp),int(next));
        return steps[id]=advance*stbtt_ScaleForMappingEmToPixels(&f[face],float(size));
    }
    const Glyph& get(int size,int face,unsigned cp,int quarter) {
        const uint64_t id=((uint64_t(size)*4+face)*4+quarter)*65536+cp;
        if(auto it=cache.find(id);it!=cache.end())return it->second;
        if(cache.size()>6000)cache.clear();
        const float scale=stbtt_ScaleForMappingEmToPixels(&f[face],float(size)),shift=quarter*.25f;
        Glyph g{};
        int x1,y1;
        stbtt_GetCodepointBitmapBoxSubpixel(&f[face],int(cp),scale,scale,shift,0,&g.dx,&g.dy,&x1,&y1);
        g.w=x1-g.dx;g.h=y1-g.dy;
        if(g.w>0&&g.h>0){
            g.mask.resize(g.w*g.h);
            stbtt_MakeCodepointBitmapSubpixel(&f[face],g.mask.data(),g.w,g.h,g.w,scale,scale,shift,0,int(cp));
        }
        return cache.emplace(id,std::move(g)).first->second;
    }
};
Fonts& fonts(){static Fonts f;return f;}
unsigned next_cp(std::string_view& v) {
    unsigned c=(unsigned char)v.front();v.remove_prefix(1);
    if(c<128)return c;
    if(c<194||c>=245)return '?';
    int n=c<224?1:c<240?2:3;
    c&=127u>>(n+1);
    while(n--){
        if(v.empty()||((unsigned char)v.front()&192)!=128)return '?';
        c=(c<<6)|(v.front()&63);v.remove_prefix(1);
    }
    return c;
}
unsigned letter(std::string_view& v){return Fonts::known(next_cp(v));}
unsigned peek(std::string_view v){return v.empty()?0:letter(v);}
float measure(int size,int face,std::string_view v){
    float w=0;
    while(!v.empty()){const unsigned cp=letter(v);w+=fonts().step(size,face,cp,peek(v));}
    return w;
}
Color blend(Color bg,Color fg,unsigned a){
    auto channel=[&](int n){return (((fg>>n)&255)*a+((bg>>n)&255)*(255-a)+127)/255;};
    return RGB(channel(0),channel(8),channel(16));
}
}  // namespace

void Canvas::fill(int x,int y,int w,int h,Color c)const {
    int a=std::max(0,x),b=std::min(1280,x+w);
    if(a>=b)return;
    for(int r=std::max(0,y);r<std::min(720,y+h);++r)std::fill(p+r*pitch+a,p+r*pitch+b,c);
}
int Canvas::width(int size,std::string_view v,bool strong)const {return int(std::ceil(measure(size,strong,v)));}
int Canvas::titleWidth(int size,std::string_view v)const {return int(std::ceil(measure(size,2,v)));}
void Canvas::text(int x,int y,int size,std::string_view v,Color c,bool strong,int maxw)const {
    write(x,y,size,strong,v,c,maxw);
}
void Canvas::title(int x,int y,int size,std::string_view v,Color c,int maxw)const {
    write(x,y,size,2,v,c,maxw);
}
void Canvas::write(int x,int y,int size,int face,std::string_view v,Color c,int maxw)const {
    const int bound=std::min(1280,x+maxw);
    float pen=float(x);
    while(!v.empty()){
        const unsigned cp=letter(v);
        const float step=fonts().step(size,face,cp,peek(v));
        if(pen+step>bound+.5f)break;
        const int quarters=int(std::floor(pen*4+.5f)),left=quarters>>2;
        const Glyph& g=fonts().get(size,face,cp,quarters&3);
        for(int row=0;row<g.h;++row){
            const int iy=y+g.dy+row;
            if(iy<0||iy>=720)continue;
            for(int col=0;col<g.w;++col){
                const int ix=left+g.dx+col;
                if(ix<0||ix>=bound)continue;
                unsigned a=g.mask[row*g.w+col];
                Color& b=p[iy*pitch+ix];
                if(a)b=a==255?c:blend(b,c,a);
            }
        }
        pen+=step;
    }
}
void Canvas::right(int x,int y,int size,std::string_view v,Color c,bool strong)const {
    text(x-width(size,v,strong),y,size,v,c,strong);
}
namespace {
// Calls edge(x,y) for the coverage, 0..1, of each pixel in the given area.
template<class Edge> void cover(const Canvas& c,float x,float y,float w,float h,Color color,float alpha,Edge edge){
    const int x0=std::max(0,int(x)-1),x1=std::min(1280,int(x+w)+2);
    const int y0=std::max(0,int(y)-1),y1=std::min(720,int(y+h)+2);
    for(int py=y0;py<y1;++py)for(int px=x0;px<x1;++px){
        const unsigned a=unsigned(std::clamp(edge(px+.5f,py+.5f),0.f,1.f)*alpha*255.f+.5f);
        if(!a)continue;
        Color& dst=c.p[py*c.pitch+px];
        dst=a==255?color:blend(dst,color,a);
    }
}
}  // namespace
void Canvas::box(float x,float y,float w,float h,float radius,Color color,float alpha)const {
    const float cx=x+w/2,cy=y+h/2,hx=w/2-radius,hy=h/2-radius;
    cover(*this,x,y,w,h,color,alpha,[&](float px,float py){
        const float dx=std::max(std::abs(px-cx)-hx,0.f),dy=std::max(std::abs(py-cy)-hy,0.f);
        return radius+.5f-(dx>0 && dy>0?std::sqrt(dx*dx+dy*dy):std::max(dx,dy));
    });
}
void Canvas::disc(float cx,float cy,float rx,float ry,Color color,float alpha)const {
    if(rx<=0 || ry<=0)return;
    cover(*this,cx-rx,cy-ry,rx*2,ry*2,color,alpha,[&](float px,float py){
        const float dx=(px-cx)/rx,dy=(py-cy)/ry;
        return (1-std::sqrt(dx*dx+dy*dy))*std::min(rx,ry)+.5f;
    });
}
void Canvas::picture(int x,int y,int w,int h,const uint32_t* rgba)const {
    for(int row=std::max(0,-y);row<std::min(h,720-y);++row)
        for(int col=std::max(0,-x);col<std::min(w,1280-x);++col){
            const Color c=rgba[row*w+col];
            if(const unsigned a=c>>24){
                Color& dst=p[(y+row)*pitch+x+col];
                dst=a==255?c:blend(dst,c,a);
            }
        }
}
}  // namespace band3::nx2
