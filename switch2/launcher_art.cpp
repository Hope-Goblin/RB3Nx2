// SPDX-License-Identifier: GPL-2.0-only
#include "launcher_art.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "src/ThirdParty/stb/stb_image.h"

#ifdef __SWITCH2__
#define NX_ART(name,file) ".balign 16\n.global " name "\n" name ":\n.incbin \"switch2/assets/" file "\"\n.global " name "End\n" name "End:\n"
asm(".pushsection .rodata\n"
    NX_ART("nxStageA","stage_a.jpg") NX_ART("nxStageB","stage_b.jpg") NX_ART("nxLogo","logo.png")
    NX_ART("nxFret0","fret_0.jpg") NX_ART("nxFret1","fret_1.jpg") NX_ART("nxFret2","fret_2.jpg")
    NX_ART("nxFret3","fret_3.jpg") NX_ART("nxFret4","fret_4.jpg") ".popsection\n");
#define NX_BYTES(name) extern "C" const unsigned char name[],name##End[];
NX_BYTES(nxStageA) NX_BYTES(nxStageB) NX_BYTES(nxLogo)
NX_BYTES(nxFret0) NX_BYTES(nxFret1) NX_BYTES(nxFret2) NX_BYTES(nxFret3) NX_BYTES(nxFret4)
#else
#include <fstream>
#include <iterator>
#endif

namespace band3::nx2 {
namespace {
struct Picture {
    int w=0,h=0;
    std::vector<uint32_t> rgba;
};
struct Art {
    Picture stage[2],dark,logo,fret[5];
};
// Where launcher_art.py cut the lights out of the picture.
constexpr int fretAt[5][2]={{1048,40},{960,88},{824,168},{688,224},{512,344}};
Art* art=nullptr;

Picture decode(int which){
    int channels=0;
    Picture out;
#ifdef __SWITCH2__
    const unsigned char* from[]={nxStageA,nxStageB,nxLogo,nxFret0,nxFret1,nxFret2,nxFret3,nxFret4};
    const unsigned char* to[]={nxStageAEnd,nxStageBEnd,nxLogoEnd,nxFret0End,nxFret1End,nxFret2End,nxFret3End,nxFret4End};
    const auto* bytes=from[which];
    const int size=int(to[which]-bytes);
#else
    const char* names[]={"stage_a.jpg","stage_b.jpg","logo.png","fret_0.jpg","fret_1.jpg","fret_2.jpg","fret_3.jpg","fret_4.jpg"};
    std::ifstream in(std::string("switch2/assets/")+names[which],std::ios::binary);
    const std::vector<char> file((std::istreambuf_iterator<char>(in)),{});
    const auto* bytes=reinterpret_cast<const unsigned char*>(file.data());
    const int size=int(file.size());
#endif
    if(auto* p=stbi_load_from_memory(bytes,size,&out.w,&out.h,&channels,4)){
        out.rgba.resize(std::size_t(out.w)*out.h);
        std::memcpy(out.rgba.data(),p,out.rgba.size()*4);
        stbi_image_free(p);
    }
    return out;
}
const Art& get(){
    if(!art){
        auto fresh=std::make_unique<Art>();
        for(int i=0;i<2;++i)fresh->stage[i]=decode(i);
        fresh->logo=decode(2);
        for(int i=0;i<5;++i){
            auto& f=fresh->fret[i]=decode(3+i);
            if(f.w+fretAt[i][0]>1280 || f.h+fretAt[i][1]>720)f={};
        }
        // A stage that didn't decode is black, not a reason to stop.
        for(auto& s:fresh->stage)if(s.w!=1280 || s.h!=720)s={1280,720,std::vector<uint32_t>(1280*720,page)};
        fresh->dark=fresh->stage[0];
        for(auto& c:fresh->dark.rgba){
            auto part=[&](int n,int floor){return int((c>>n)&255)*34/255+floor;};
            c=RGB(part(0,11),part(8,10),part(16,10));
        }
        art=fresh.release();
    }
    return *art;
}
}  // namespace

void DrawStage(const Canvas& c,double now,const std::array<float,5>& levels){
    const auto& a=get();
    // The studio lights move slowly from one place to the other and back.
    const unsigned mix=unsigned(128+127*std::sin(now*.45));
    for(int y=0;y<720;++y){
        const auto* one=reinterpret_cast<const uint8_t*>(a.stage[0].rgba.data()+y*1280);
        const auto* two=reinterpret_cast<const uint8_t*>(a.stage[1].rgba.data()+y*1280);
        auto* out=reinterpret_cast<uint8_t*>(c.p+y*c.pitch);
        for(int x=0;x<1280*4;++x)out[x]=uint8_t((one[x]*(256-mix)+two[x]*mix)>>8);
        // 255 stays below full after the shift. Alpha has to be exact.
        for(int x=3;x<1280*4;x+=4)out[x]=255;
    }
    for(int i=0;i<5;++i){
        const auto& f=a.fret[i];
        const float level=std::clamp(levels[i],0.f,1.f);
        // A dim light keeps its color: weaker channels fade first.
        std::array<uint8_t,256> part;
        for(int v=0;v<256;++v)part[v]=uint8_t(v*level*(level+(1-level)*v/255.f)+.5f);
        for(int y=0;level>0 && y<f.h;++y){
            const auto* in=reinterpret_cast<const uint8_t*>(f.rgba.data()+y*f.w);
            auto* out=reinterpret_cast<uint8_t*>(c.p+(fretAt[i][1]+y)*c.pitch+fretAt[i][0]);
            for(int x=0;x<f.w*4;++x)out[x]=uint8_t(std::min(255,out[x]+part[in[x]]));
        }
    }
}
void DrawStageDark(const Canvas& c){
    const auto& dark=get().dark.rgba;
    for(int y=0;y<720;++y)std::copy_n(dark.data()+y*1280,1280,c.p+y*c.pitch);
}
void DrawLogo(const Canvas& c,int x,int y){
    const auto& logo=get().logo;
    c.picture(x,y,logo.w,logo.h,logo.rgba.data());
}
void ReleaseLauncherArt() noexcept {delete art;art=nullptr;}
}  // namespace band3::nx2
