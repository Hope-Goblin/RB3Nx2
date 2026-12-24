// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Back-buffer counterpart of src/Render/scene_capture.cpp's CaptureParticles.
#include "draw_rect.h"
#include "../guestmem/arena.h"
#include "../image/xex.h"
#include "src/Render/guest_formats.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <new>
#include <utility>

namespace band3::nx2 {
namespace particle_detail {
// DxParticleSys::DrawShowing puts camera * inverse(mRelativeXfm) in
// c47/c48. The track rotates its emitters, so using world-space camera
// axes directly when those registers are missing can turn a flash edge-on.
inline void cameraAxes(const render::Mat4& world,const std::uint8_t* camera,
                       float verticalScale,float right[3],float up[3]){
    using render::guest_format::BeF32;
    float columns[3][3];
    for(int i=0;i<3;++i){
        const auto* a=world.m[(i+1)%3];
        const auto* b=world.m[(i+2)%3];
        columns[i][0]=a[1]*b[2]-a[2]*b[1];
        columns[i][1]=a[2]*b[0]-a[0]*b[2];
        columns[i][2]=a[0]*b[1]-a[1]*b[0];
    }
    auto dot=[](const float* a,const float* b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];};
    const float det=dot(world.m[0],columns[0]);
    const float halfInverse=det!=0?0.5f/det:0.f;
    float r[3],u[3];
    for(int i=0;i<3;++i){
        r[i]=BeF32(camera+0x5c+4*i);
        u[i]=BeF32(camera+0x7c+4*i);
    }
    for(int i=0;i<3;++i){
        right[i]=dot(r,columns[i])*halfInverse;
        up[i]=dot(u,columns[i])*halfInverse*verticalScale;
    }
}

// VS c20/c21 transform the four UVs independently of the billboard spin.
// Resolve once per system, so an animated atlas keeps the selected cell
// even when the guest updates the device for its next draw.
struct SpriteUV {
    float corners[4][2]{{0,0},{0,1},{1,1},{1,0}};

    bool resolve(const std::uint8_t* mat,const std::uint8_t* vs){
        using render::guest_format::Be32;
        using render::guest_format::BeF32;
        const auto mode=Be32(mat+0x44);
        if(!mode || !Be32(mat+0x94))return true;
        float xx,xy,yx,yy,tx,ty;
        if(vs){
            const auto* u=vs+20*16;
            const auto* v=vs+21*16;
            xx=BeF32(u);xy=BeF32(u+4);tx=BeF32(u+12);
            yx=BeF32(v);yy=BeF32(v+4);ty=BeF32(v+12);
        }else if(mode==1 || mode==4){
            // TU5 MakeTex3, for captures without a device. Mode 1 rotates
            // around the texture center, mode 4 around the origin.
            const auto* xfm=mat+0x4c;
            xx=BeF32(xfm);xy=-BeF32(xfm+16);
            yx=-BeF32(xfm+4);yy=BeF32(xfm+20);
            tx=BeF32(xfm+48);ty=BeF32(xfm+52);
            if(mode==1){
                const float x=-tx-0.5f,y=ty-0.5f;
                tx=x*xx+y*xy+0.5f;
                ty=x*yx+y*yy+0.5f;
            }
        }else return true;
        for(auto& uv:corners){
            const float u=uv[0],v=uv[1];
            uv[0]=xx*u+xy*v+tx;
            uv[1]=yx*u+yy*v+ty;
            for(float value:uv)if(!std::isfinite(value) || std::abs(value)>65536.f)return false;
        }
        return true;
    }
};
} // namespace particle_detail

// Call on the capture thread after DxParticleSys::DrawParticles, with the
// original r3 (the full system, not its drawable subobject). Empty systems
// and other render passes are successful no-ops. Publish only complete lists.
inline bool CaptureParticles(guestmem::Arena& arena,render::FrameCapture& frame,
                             uint32_t sys,uint32_t camera) try {
    using render::guest_format::Be32;
    using render::guest_format::BeF32;
    using U=std::uint32_t;
    constexpr U rndHolder=0x82c76b68,deviceHolder=0x82e04cfc;
    constexpr U maxParticles=16000; // frame budget, and four vertices per 16-bit index base
    constexpr U vsBase=0x780,vsRight=vsBase+47*16,vsUp=vsRight+16;
    auto read=[&](U address,std::size_t size)->const std::uint8_t*{
        // Exclude the host dispatch table through both aliases of the image.
        constexpr std::size_t table=image::kImageBase+image::kImageSize;
        constexpr std::size_t end=table+2ull*(image::kCodeSize+65536);
        const auto off=guestmem::Offset(address);
        if((address&3) || (off<end && off+size>table))return nullptr;
        return arena.Translate(address,size);
    };
    auto valid=[](float value){return std::isfinite(value) && std::abs(value)<=1.e9f;};
    const auto* system=read(sys,0x224);
    if(!system)return false;
    const U count=Be32(system+0x104);
    if(!count)return true;
    if(count>maxParticles || frame.particles>maxParticles-count || frame.draws.size()>=4096)return false;
    render::DrawItem draw{};
    if(const auto* ptr=read(rndHolder,4);ptr && Be32(ptr)){
        const auto* rnd=read(Be32(ptr),0x100);
        if(!rnd)return false;
        const U mode=Be32(rnd+0xfc);
        if(mode!=render::kDrawModeNormal && mode!=7)return true;
        draw.draw_mode=std::uint8_t(mode);
    }
    const auto* cam=read(camera,0x32c);
    if(!cam)return false;
    if(Be32(cam+0x2e4))return true;
    const auto* mat=read(Be32(system+0x1dc),0xa4);
    if(!mat)return false;
    draw.mesh=sys;
    draw.cam=camera;
    draw.blend=int(Be32(mat+0x28));
    draw.z_mode=int(Be32(mat+0x3c));
    if(draw.blend<0 || draw.blend>7 || draw.z_mode<0 || draw.z_mode>4)return false;
    draw.alpha_cut=mat[0x9b]!=0;
    draw.alpha_threshold=int(Be32(mat+0xa0));
    draw.prelit=true;
    // Shader axes and particle positions both live in mRelativeXfm space.
    // Its fourth column is padding. The camera projection is a full matrix.
    for(U i=0;i<4;++i){
        draw.color[i]=BeF32(mat+0x2c+i*4);
        if(!valid(draw.color[i]))return false;
        for(U j=0;j<4;++j){
            const U offset=i*16+j*4;
            const float world=j==3?float(i==3):BeF32(system+0x1e4+offset);
            const float vp=BeF32(cam+0x2ec+offset);
            if(!valid(world) || !valid(vp))return false;
            draw.world.m[i][j]=world;
            draw.view_proj.m[i][j]=vp;
        }
    }
    const std::uint8_t* dev=nullptr;
    if(const auto* ptr=read(deviceHolder,4);ptr && Be32(ptr)){
        dev=read(Be32(ptr),vsUp+12);
        if(!dev)return false;
    }
    // Match NgMat::SetRegularShaderConst (VS c0, PS c5.y) and SetupAmbient
    // (VS c1). Fold their product into the existing float tint. Intensify
    // scales alpha too, before alpha test and additive blending. Only the
    // material RGB is premultiplied for blend 7. Leave the packed particle
    // color alone so bright flashes don't wrap a second time.
    const float intensity=1.f+mat[0x98];
    const float alpha=draw.color[3];
    for(U i=0;i<4;++i){
        const float ambient=dev && mat[0x99]?BeF32(dev+vsBase+16+4*i):1.f;
        if(draw.blend==7 && i<3)draw.color[i]*=alpha;
        draw.color[i]*=ambient*intensity;
        if(!valid(ambient) || !valid(draw.color[i]))return false;
    }
    particle_detail::SpriteUV sprite;
    if(!sprite.resolve(mat,dev?dev+vsBase:nullptr))return false;
    float right[3]{},up[3]{},normal[3];
    bool haveAxes=false;
    if(dev)for(U i=0;i<3;++i){
        right[i]=BeF32(dev+vsRight+4*i);
        up[i]=BeF32(dev+vsUp+4*i);
        haveAxes|=right[i]!=0 || up[i]!=0;
    }
    if(!haveAxes){
        const auto* full=read(sys,0x2c4);
        if(!full || !valid(BeF32(full+0x2c0)))return false;
        particle_detail::cameraAxes(draw.world,cam,BeF32(full+0x2c0),right,up);
    }
    for(U i=0;i<3;++i){
        normal[i]=-BeF32(cam+0x6c+4*i);
        if(!valid(right[i]) || !valid(up[i]) || !valid(normal[i]))return false;
    }
    U next=Be32(system+0x100);
    constexpr auto quadBytes=4*sizeof(render::Vertex)+6*sizeof(std::uint16_t);
    if(!next || !FitsMeshBudget(frame,count*quadBytes))return false;
    auto geom=std::make_shared<render::Geometry>();
    geom->verts.reserve(4*count);
    geom->indices.reserve(6*count);
    for(U n=0;n<count;++n){
        const auto* p=read(next,0x60);
        if(!p)return false;
        next=Be32(p+0x5c);
        // Require a null terminator exactly at NumActive. This also bounds
        // malformed cycles without a per-system set of visited addresses.
        if(bool(next)!=(n+1<count))return false;
        float pos[3],color[4];
        for(U i=0;i<3;++i)pos[i]=BeF32(p+0x20+4*i);
        for(U i=0;i<4;++i)color[i]=BeF32(p+4*i);
        const float size=BeF32(p+0x48),angle=BeF32(p+0x50),swing=BeF32(p+0x54);
        if(!valid(size) || !valid(angle) || !valid(swing))return false;
        // The title packs the low byte of each channel. A fade integrated
        // over an uneven frame can end just below zero, which would show the
        // hit ripple opaque and at full size for its last picture.
        for(float& value:color){
            if(!valid(value))return false;
            value=std::clamp(value,0.f,1.f);
        }
        const U rgba=render::ParticleColor(color);
        // Match render::ParticleCorner. InitParticle leaves the angle zero
        // for non-spinning emitters. Otherwise compute one pair per quad.
        float sn=0.f,cs=1.f;
        if(angle!=0.f){sn=std::sin(angle);cs=std::cos(angle);}
        for(int k=0;k<4;++k){
            auto& vertex=geom->verts.emplace_back();
            const float x=k>=2?size:-size,y=(k==1 || k==2)?size:-size;
            const float alongR=2*swing*sn+x*cs-y*sn;
            const float alongU=2*swing*cs-(x*sn+y*cs);
            for(U i=0;i<3;++i){
                vertex.pos[i]=pos[i]+alongR*right[i]+alongU*up[i];
                if(!valid(vertex.pos[i]))return false;
                vertex.nrm[i]=normal[i];
            }
            vertex.uv[0]=sprite.corners[k][0];
            vertex.uv[1]=sprite.corners[k][1];
            vertex.color=rgba;
        }
        for(U k:{0u,1u,2u,0u,2u,3u})geom->indices.push_back(std::uint16_t(n*4+k));
    }
    const U diffuse=Be32(mat+0x94);
    draw.geom=std::move(geom);
    if((diffuse&3) || !AttachDiffuse(arena,frame,diffuse,draw))return false;
    frame.draws.push_back(std::move(draw));
    frame.particles+=count;
    if(frame.draws.back().tex)++frame.textured;
    return true;
}catch(const std::bad_alloc&){return false;}
} // namespace band3::nx2
