// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"
#include "src/Render/scene_capture.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>

namespace band3::nx2 {
// Read the TU5 constant shadow at the draw boundary, after the game has
// selected its lights. Only copy data used by this material. No GPU job
// may retain a pointer to an Xbox allocation.
struct StageLight {
    uint32_t type{},material{};
    uint64_t options{};
    bool enabled=true;
    uint64_t sampled{},matched{},lights{},points{},boxes{},uvs{},rejected{},occlusion{},casters{},addressed{};
    uint64_t overlays{},pendingUvs{};
    static uint32_t word(const uint8_t* p){
        uint32_t v;
        std::memcpy(&v,p,4);
        return std::byteswap(v);
    }
    static float number(const uint8_t* p){return std::bit_cast<float>(word(p));}
    // Texture transform of an unlit overlay material. RndMat keeps the
    // matrix NgMat::RefreshState built for the vertex shader, so this needs
    // no device constants. The overdrive meter, streak and other wipes use
    // it to uncover their fill.
    void transform(const guestmem::Arena& arena,render::FrameCapture& frame,std::size_t first,uint32_t mat){
        using namespace render;
        if(!mat || first>=frame.draws.size())return;
        const auto& draw=frame.draws[first];
        if(!draw.tex || draw.target || draw.rect_shader>=0 || !draw.geom || draw.shade>=0)return;
        const auto* m=arena.Translate(mat,0x1f4);
        const auto mode=m?word(m+0x44):0u;
        if(mode!=1 && mode!=4)return;
        if(word(m+0x188)&2){++pendingUvs;return;}
        const auto* t=m+0x1b4;
        const float u[4]={number(t),number(t+16),0,number(t+48)};
        const float v[4]={number(t+4),number(t+20),0,number(t+52)};
        for(float x:{u[0],u[1],u[3],v[0],v[1],v[3]})
            if(!std::isfinite(x) || std::abs(x)>128.f)return;
        if(u[0]==1 && u[1]==0 && u[3]==0 && v[0]==0 && v[1]==1 && v[3]==0)return;
        auto state=std::make_shared<ShadeState>();
        auto& s=*state;
        s.mat=mat;
        s.shader_type=18;
        std::copy_n(u,4,s.vs[ShadeRegIndex(20)]);
        std::copy_n(v,4,s.vs[ShadeRegIndex(21)]);
        std::copy_n(draw.color,4,s.ps[ShadeRegIndex(0)]);
        s.options=draw.prelit?uint64_t(1)<<shader_opt::kPrelit:0;
        // The same table entry decides whether the uncovered part repeats,
        // holds its edge or ends in the border.
        const auto index=word(m+0x48);
        if(index<4)if(const auto* entry=arena.Translate(0x82075240u+4*index,4)){
            const auto address=word(entry);
            if(address==1 || address==2 || address==6){
                s.diffuse_sampler.clamp_x=s.diffuse_sampler.clamp_y=uint8_t(address);
                s.diffuse_sampler.filtered=1;
            }
        }
        const auto id=int32_t(frame.shades.size());
        frame.shades.push_back(std::move(state));
        for(auto i=first;i<frame.draws.size();++i)frame.draws[i].shade=id;
        ++overlays;
    }
    void capture(const guestmem::Arena& arena,render::FrameCapture& frame,
                 std::size_t first,uint32_t mat){
        using namespace render;
        using namespace render::shader_opt;
        if(!enabled || first>=frame.draws.size() || frame.post_boundary!=FrameCapture::kNoPost)return;
        auto& draw=frame.draws[first];
        if(draw.draw_mode || draw.target || draw.rect_shader>=0 || !draw.geom)return;
        ++sampled;
        if(!mat || mat!=material || (type!=12 && type!=18))return;
        ++matched;
        const auto has=[&](unsigned bit){return (options>>bit)&1;};
        const bool lit=has(kRealLights) || has(kApproxLights);
        const bool texgen=draw.tex && ((options>>kTexGen)&3);
        // TU5 NgMat::RefreshState also builds affine transforms for
        // ordinary textured draws without a generated-coordinate shader.
        // The device may still hold the previous draw's constants.
        const auto* materialData=draw.tex?arena.Translate(mat,0x1f4):nullptr;
        const auto mode=materialData?word(materialData+0x44):0u;
        const bool affine=mode==1 || mode==4;
        // NgMat::SetBasicState indexes a TU5 table, not an Xenos mode
        // directly. The original setter can be skipped by the fast path.
        // The same material supplies U and V for this diffuse sampler.
        uint32_t addressMode=0;
        if(materialData){
            const auto index=word(materialData+0x48);
            if(index<4)if(const auto* entry=arena.Translate(0x82075240u+4*index,4)){
                const auto value=word(entry);
                if(value==1 || value==2 || value==6)addressMode=value;
            }
        }
        if(!lit && !texgen && !affine && !addressMode)return;
        const auto* address=arena.Translate(0x82e04cfcu,4);
        if(!address || !word(address))return;
        const auto* device=arena.Translate(word(address),0x1780+109*16);
        if(!device)return;
        auto state=std::make_shared<ShadeState>();
        auto& s=*state;
        s.mat=material;
        s.shader_type=int32_t(type);
        // Do not advertise shadow texture passes, maps or billboard
        // transforms which the compact GPU backend has not captured.
        constexpr auto bit=[](int index){return uint64_t(1)<<index;};
        constexpr auto used=bit(kRealLights)|bit(kApproxLights)|bit(kPerPixel)|bit(kPrelit)|
            bit(kDiffuseMap)|bit(kSpecular)|bit(kRimLight)|bit(kRimLightUnder)|
            bit(kEnableAO)|(3*bit(kNumPoint))|(3*bit(kCustomVariation))|(3*bit(kTexGen));
        s.options=options & used;
        if(has(kBillboard))s.options&=~bit(kEnableAO);
        auto read=[&](auto& dest,uint32_t base,int n,float maxValue){
            auto& v=dest[ShadeRegIndex(n)];
            const auto* reg=device+base+n*16;
            for(int j=0;j<4;++j){
                float x=number(reg+j*4);
                if(!std::isfinite(x) || std::abs(x)>maxValue)return false;
                v[j]=x;
            }
            return true;
        };
        auto ps=[&](int n,float limit=128.f){return read(s.ps,0x1780,n,limit);};
        auto vs=[&](int n,float limit=128.f){return read(s.vs,0x780,n,limit);};
        auto& u=s.vs[ShadeRegIndex(20)];auto& v=s.vs[ShadeRegIndex(21)];
        bool validUv=false;
        if(affine){
            // MakeTex3 writes the row-vector matrix uploaded at VS c20.
            // Its off-diagonal signs and centered (mode 1) translation
            // are already baked in. Never reuse a pending, dirty matrix.
            if(!(word(materialData+0x188)&2)){
                const auto* m=materialData+0x1b4;
                u[0]=number(m);   u[1]=number(m+16);u[3]=number(m+48);
                v[0]=number(m+4); v[1]=number(m+20);v[3]=number(m+52);
                validUv=true;
                for(float x:{u[0],u[1],u[3],v[0],v[1],v[3]})
                    if(!std::isfinite(x) || std::abs(x)>128.f)validUv=false;
            }
        }else if(texgen){
            validUv=vs(20) && vs(21);
        }
        if(validUv && std::abs(u[0]*v[1]-u[1]*v[0])>1e-7f &&
           (u[0]!=1 || u[1]!=0 || u[3]!=0 || v[0]!=0 || v[1]!=1 || v[3]!=0)){
            ++uvs;
        }else{
            if(!lit && !addressMode)return;
            u[0]=v[1]=1;u[1]=u[2]=u[3]=v[0]=v[2]=v[3]=0;
        }
        // The capture has already multiplied in the intensify factor.
        std::memcpy(s.ps[ShadeRegIndex(0)],draw.color,sizeof(draw.color));
        if(draw.prelit)s.options|=uint64_t(1)<<kPrelit;
        else s.options&=~(uint64_t(1)<<kPrelit);
        if(lit){
            if(!ps(1,16)){++rejected;return;}
            const auto* cam=draw.cam?arena.Translate(draw.cam,0x98):nullptr;
            if(cam)for(unsigned i=0;i<3;++i){
                const auto x=number(cam+0x8c+i*4);
                if(std::isfinite(x) && std::abs(x)<1e6f)s.eye[i]=x;
            }
            if(has(kSpecular) && !ps(2,4096))s.options&=~(uint64_t(1)<<kSpecular);
            if(has(kRimLight) && !ps(63,128))s.options&=~(uint64_t(1)<<kRimLight);
            if(has(kEnableAO) && !vs(24))s.options&=~(uint64_t(1)<<kEnableAO);
            const unsigned count=has(kRealLights)?std::min(2u,unsigned((options>>kNumPoint)&3)):0;
            for(unsigned i=0;i<count;++i){
                if(!ps(64+i,1e6f) || !ps(67+i,1024)){++rejected;return;}
            }
            bool box=false;
            if(has(kApproxLights)){
                for(int r=80;r<=85;++r){
                    if(!ps(r,64)){++rejected;return;}
                    box|=s.Ps(r)[0]>0 || s.Ps(r)[1]>0 || s.Ps(r)[2]>0;
                }
            }
            if(!count && !box && std::max({s.Ps(1)[0],s.Ps(1)[1],s.Ps(1)[2]})<=0.001f){
                ++rejected;return;
            }
            ++lights;
            points+=count!=0;boxes+=box;occlusion+=s.Option(kEnableAO);
            casters+=has(kShadowBuffer);
        }
        if(addressMode){
            auto& sampler=s.diffuse_sampler;
            sampler.clamp_x=sampler.clamp_y=uint8_t(addressMode);
            sampler.filtered=1;
            ++addressed;
        }
        const auto id=int32_t(frame.shades.size());
        frame.shades.push_back(std::move(state));
        for(auto i=first;i<frame.draws.size();++i)frame.draws[i].shade=id;
    }
};
} // namespace band3::nx2
