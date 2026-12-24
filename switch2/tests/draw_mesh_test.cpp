// SPDX-License-Identifier: GPL-2.0-only
// Synthetic Xbox DxMesh, real guest memory and slopband3 CPU renderer.
// Link draw_mesh.cpp, draw_rect.cpp, arena.cpp and the five Render objects
// listed by switch2/sources.txt. Include switch2 and the repository root.
#include "guest/draw_mesh.h"
#include "guest/draw_rect.h"
#include "guestmem/arena.h"
#include "image/xex.h"
#include "src/Render/frame_compose.h"
#include "src/Render/guest_formats.h"
#include "src/Render/soft_raster.h"
#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace band3;
using U=std::uint32_t;
constexpr U mesh=0x10000,owner=0x10400,mat=0x10800,cam=0x10c00,vb=0x11000,ib=0x11100;
constexpr U bones=0x11200,trans=0x11400,rnd=0x11600;
constexpr U phys=0x50000,vertices=0xa0050000,indices=0xc0051000;
constexpr U holder=0x82c76b68;

int main(){
    nx2::guestmem::Arena a;
    assert(a.Reserve() && a.Commit(mesh,8192) && a.CommitPhysical(phys,8192));
    auto put=[&](U at,U value){
        auto* p=a.Translate(at,4); assert(p);
        value=std::byteswap(value);
        std::memcpy(p,&value,4);
    };
    auto fl=[&](U at,float value){put(at,std::bit_cast<U>(value));};
    auto identity=[&](U at){for(U i=0;i<4;++i)fl(at+20*i,1);};
    identity(mesh+0x80);identity(cam+0x2ec);
    fl(mesh+0xb0,0.125f);fl(cam+0x2ec+48,-0.125f);
    put(mesh+0x110,owner);
    put(owner+0x160,1);put(owner+0x164,vb);put(owner+0x168,108);put(owner+0x16c,ib);
    put(vb+0x18,phys|3);put(vb+0x1c,108|2);
    put(ib+0x18,indices);put(ib+0x1c,6);
    put(mat+0x28,1);
    for(U i=0;i<4;++i)fl(mat+0x2c+i*4,1);
    *a.Translate(mat+0x9a,1)=1;
    for(U i=0;i<3;++i){
        const U v=vertices+36*i;
        fl(v,i==0?-0.75f:i==1?0.75f:0);
        fl(v+4,i==2?0.75f:-0.75f);
        fl(v+8,0.5f);
        put(v+12,0xffff0000); // Xbox ARGB red
        put(v+16,0x3c003800); // half(1), half(0.5)
        put(v+20,0x1ff00000);
    }
    put(indices,1);put(indices+4,2u<<16);
    render::FrameCapture frame{};
    auto capture=[&](U material=mat){return nx2::CaptureMesh(a,frame,mesh,material,cam);};
    assert(capture() && frame.draws.size()==1);
    const auto& draw=frame.draws.front();
    assert(draw.mesh==mesh && draw.cam==cam && draw.prelit && draw.blend==1);
    assert(draw.world.m[3][0]==0.125f && draw.view_proj.m[3][0]==-0.125f);
    assert(draw.geom->indices.size()==3 && draw.geom->verts.size()==3);
    const auto& v=draw.geom->verts.front();
    assert(v.color==0xff0000ff && v.uv[0]==1 && v.uv[1]==0.5f);
    // Captured geometry survives later changes to guest storage.
    put(vertices+12,0xff00ff00);assert(v.color==0xff0000ff);
    render::RasterOptions options{};
    options.width=64;options.height=64;options.lighting=false;
    std::vector<U> pixels;
    auto stats=render::Rasterize(frame,options,pixels);
    assert(stats.draws==1 && stats.triangles==1 && stats.pixels>500);
    assert((pixels.at(32*64+32)&0xffffff)==0xff);
    std::printf("PASS CPU raster of guest DxMesh, %u pixels, red center, folded buffers\n",stats.pixels);

    const auto tintBase=nx2::GetPackedMeshCacheStats();
    {
        // c0 times c1 as NgMat sets them up: premultiplied blend, ambient
        // colour and alpha of the current environment, intensify.
        constexpr U current=0x82cc0280,env=0x11800,amb=env+0x200;
        render::FrameCapture probe{};
        auto tint=[&]{
            assert(nx2::CaptureMesh(a,probe,mesh,mat,cam));
            return std::to_array(probe.draws.back().color);
        };
        using Color=std::array<float,4>;
        fl(mat+0x2c,0.5f);fl(mat+0x38,0.25f);
        assert((tint()==Color{0.5f,1,1,0.25f}));
        *a.Translate(mat+0x99,1)=1; // no environment selected yet
        assert((tint()==Color{0.5f,1,1,0.25f}));
        assert(a.Commit(current,4));put(current,env);put(env+124,amb);
        fl(amb+100,1);fl(amb+104,0.5f);fl(amb+108,0.25f);fl(amb+112,0);
        assert((tint()==Color{0.5f,0.5f,0.25f,0}));
        fl(amb+112,0.5f);
        put(env+440,1); // lights add colour, the alpha still fades
        assert((tint()==Color{0.5f,1,1,0.125f}));
        put(env+440,0);*a.Translate(mat+0x99,1)=0;
        put(mat+0x28,7);
        assert((tint()==Color{0.125f,0.25f,0.25f,0.25f}));
        *a.Translate(mat+0x98,1)=1;
        assert((tint()==Color{0.25f,0.5f,0.5f,0.5f}));
        *a.Translate(mat+0x98,1)=0;put(mat+0x28,1);fl(mat+0x2c,1);fl(mat+0x38,1);
        std::puts("PASS premultiplied, environment, faded and intensified material colours");
    }
    const auto tintHits=nx2::GetPackedMeshCacheStats().hits-tintBase.hits;
    const auto tintMisses=nx2::GetPackedMeshCacheStats().misses-tintBase.misses;
    assert(a.Commit(holder,4));put(holder,rnd);put(rnd+0x94,mat);
    put(mesh+0x114,bones);put(mesh+0x118,bones+0x4c);
    put(bones+8,trans);identity(bones+12);identity(trans+0x5c);
    fl(bones+12+48,1);fl(trans+0x5c+48,2);
    assert(capture(0) && frame.draws.back().bones.size()==1);
    assert(frame.draws.back().bones[0].m[3][0]==3);
    assert(frame.draws.back().geom->verts.front().color==0xff00ff00);
    assert(frame.draws.front().geom!=frame.draws.back().geom);
    {
        render::FrameCapture probe{};
        auto sample=[&](){return nx2::CaptureMesh(a,probe,mesh,mat,cam);};
        const auto prior=frame.draws.back().geom;
        fl(trans+0x5c+48,4);fl(cam+0x2ec+48,0.5f);fl(mesh+0xb0,-0.25f);
        assert(sample() && probe.draws.back().geom==prior);
        const auto& moved=probe.draws.back();
        assert(moved.bones[0].m[3][0]==5 && frame.draws.back().bones[0].m[3][0]==3);
        assert(moved.view_proj.m[3][0]==0.5f && moved.world.m[3][0]==-0.25f);
        fl(trans+0x5c+48,2);fl(cam+0x2ec+48,-0.125f);fl(mesh+0xb0,0.125f);
        auto cache=nx2::GetPackedMeshCacheStats();
        assert(cache.entries==1 && cache.hits==2+tintHits && cache.misses==1+tintMisses && cache.bytes>=114);
        // Swap just the triangle ordering. The retained source changes
        // and a draw submitted earlier still owns its original indices.
        put(indices,2);put(indices+4,1u<<16);
        assert(sample() && probe.draws.back().geom!=prior);
        assert(probe.draws.back().geom->indices[2]==1 && prior->indices[2]==2);
        put(indices,1);put(indices+4,2u<<16);
        // Cache a rigid draw with a nonzero weighted bone in its final
        // vertex. A later skinned draw must validate its own palette.
        put(mesh+0x118,bones);put(vertices+104,7u<<24);
        assert(sample() && sample());
        put(mesh+0x118,bones+0x4c);
        assert(!sample());
        put(vertices+104,0);
        assert(sample());
        // An exact hit must still check that storage is mapped.
        assert(a.Decommit(indices,4096) && !sample());
        assert(a.CommitPhysical(phys+4096,4096));
        put(indices,1);put(indices+4,2u<<16);
        assert(sample());
        // Compare every palette component to the scalar row-vector
        // product. The fourth column of an affine guest transform is
        // padding, unlike the projection where all 16 values are live.
        for(int t=0;t<32;++t){
            render::Mat4 offset{},world{},expected{};
            for(int i=0;i<4;++i)for(int j=0;j<4;++j){
                auto& x=offset.m[i][j];
                auto& y=world.m[i][j];
                x=j==3?float(i==3):float((i*7+j*3+t*5)%31-15)/13.f;
                y=j==3?float(i==3):float((i*9+j*4+t*3)%29-14)/11.f;
                const U at=U(16*i+4*j);
                if(j==3){
                    put(bones+12+at,0xffc00000);
                    put(trans+0x5c+at,0x7f800000);
                }else{
                    fl(bones+12+at,x);
                    fl(trans+0x5c+at,y);
                }
            }
            for(int i=0;i<4;++i)for(int j=0;j<4;++j)for(int k=0;k<4;++k)
                expected.m[i][j]+=offset.m[i][k]*world.m[k][j];
            assert(sample());
            assert(!std::memcmp(&probe.draws.back().bones[0],&expected,sizeof(expected)));
        }
        for(U at=0;at<64;at+=4){
            fl(bones+12+at,float(at%20==0));
            fl(trans+0x5c+at,float(at%20==0));
        }
        fl(bones+12+48,1);fl(trans+0x5c+48,2);
        fl(cam+0x2ec+60,-1.e9f);
        assert(sample() && probe.draws.back().view_proj.m[3][3]==-1.e9f);
        fl(cam+0x2ec+60,-1.1e9f);
        assert(!sample());
        put(cam+0x2ec+60,0x7fc00000);
        assert(!sample());
        fl(cam+0x2ec+60,1);
        nx2::ClearPackedMeshCache();
        cache=nx2::GetPackedMeshCacheStats();
        assert(!cache.entries && !cache.hits && !cache.misses && !cache.bytes);
        assert(prior->indices[2]==2 && prior->verts[0].color==0xff00ff00);
        std::puts("PASS packed geometry reload, changed indices, live bones and cameras, remap and teardown");
    }
    auto bad=[&](U at,U value,U original){
        put(at,value);assert(!capture() && frame.draws.size()==2);put(at,original);
    };
    bad(mesh+0x110,0xfffffff0,owner);
    bad(owner+0x160,0xffffffff,1);bad(owner+0x164,0x30000,vb);
    bad(vb+0x18,phys|2,phys|3);bad(vb+0x18,0x30000003,phys|3);
    bad(vb+0x1c,72,110);bad(ib+0x1c,5,6);
    bad(indices+4,3u<<16,2u<<16);
    bad(vertices+16,0x7c000000,0x3c003800);
    bad(vertices+16,0x8000ffff,0x3c003800);
    bad(bones+12+20,0x7fc00000,0x3f800000);
    bad(trans+0x5c+40,0xff800000,0x3f800000);
    bad(mesh+0x118,bones+0x4d,bones+0x4c);bad(bones+8,0x30000,trans);
    bad(mat+0x10c,1,0);bad(mat+0x94,0x30000,0);
    bad(cam+0x2e4,1,0);bad(cam+0x2ec,0x7fc00000,0x3f800000);
    bad(rnd+0xfc,5,0);
    constexpr U table=nx2::image::kImageBase+nx2::image::kImageSize;
    assert(a.Commit(table,0x170));
    std::memcpy(a.Translate(table,0x170),a.Translate(owner,0x170),0x170);
    bad(mesh+0x110,table,owner);
    bad(mesh+0x110,table+0x10000000,owner);

    // Diffuse 2x2 RGBA on a separate physical page. Changes to either the
    // descriptor or its contents must not affect the captured draw.
    constexpr U tex=0x11800,d3d=0x11900,fetch=d3d+0x1c,pixelsAddr=0x71000;
    assert(a.CommitPhysical(pixelsAddr,8192));
    put(mat+0x94,tex);put(tex+0x78,d3d);
    put(fetch,1u<<22);put(fetch+4,pixelsAddr|6);put(fetch+8,1|(1u<<13));
    put(fetch+12,render::guest_format::kIdentitySwizzle<<1);put(fetch+20,1u<<9);
    put(0xc0071000,0x5588aaff);
    assert(capture() && frame.textured==1 && frame.draws.back().tex);
    // A packed multimesh shares one surface and skips the source mesh's
    // world and bone palette. Rasterize two instances at distinct centres.
    constexpr U multi=0x12000,head=multi+0x30,first=0x12100,last=0x12200;
    assert(a.Commit(multi,4096));
    put(multi+0x2c,mesh);put(head,first);put(head+4,last);
    put(first,last);put(first+4,head);put(last,head);put(last+4,first);
    for(U node:{first,last}){
        identity(node+8);
        fl(node+8,0.4f);fl(node+8+20,0.4f);
        fl(node+8+48,node==first?-0.375f:0.625f);
    }
    for(U off:{0u,4u,256u,260u})put(0xc0071000+off,0xffffffff);
    for(U i=0;i<3;++i)put(vertices+36*i+12,0xff00ff00);
    render::FrameCapture batch{};
    auto instances=[&](U material=mat){return nx2::CaptureMultiMesh(a,batch,multi,material,cam);};
    assert(instances(0) && batch.multimesh_instances==2 && batch.draws.size()==2);
    assert(batch.textured==1 && batch.draws[0].tex==batch.draws[1].tex);
    assert(batch.draws[0].geom==batch.draws[1].geom && batch.draws[0].bones.empty());
    assert(batch.draws[0].mesh==mesh && batch.draws[1].cam==cam);
    assert(batch.draws[0].world.m[3][0]==-0.375f && batch.draws[1].world.m[3][0]==0.625f);
    stats=render::Rasterize(batch,options,pixels);
    assert(stats.draws==2 && stats.triangles==2);
    for(U x:{16u,48u})assert((pixels.at(32*64+x)&0xffffff)==0x00ff00);
    assert((pixels.at(32*64+32)&0xffffff)!=0x00ff00);
    {
        // Emissive map: a second, additive draw over a lit surface, and the
        // whole of a black additive one such as the light of a held fret.
        render::FrameCapture lit{};
        assert(nx2::CaptureMesh(a,lit,mesh,mat,cam));
        assert(!nx2::CaptureGlow(a,lit,mat,0) && !nx2::CaptureGlow(a,lit,0,0) && !nx2::CaptureGlow(a,lit,mat,5));
        put(mat+0xe8,tex);
        assert(!nx2::CaptureGlow(a,lit,mat,0) && lit.draws.size()==1); // no strength
        fl(mat+0xb0,0.5f);lit.draws[0].shade=3;
        assert(nx2::CaptureGlow(a,lit,mat,0)==1 && lit.draws.size()==2);
        const auto& glow=lit.draws[1];
        assert(glow.blend==2 && glow.shade==-1 && !glow.prelit && glow.color[0]==0.5f && glow.tex);
        assert(glow.geom==lit.draws[0].geom && glow.z_mode!=1 && lit.draws[0].blend==1 && lit.draws[0].shade==3);
        put(mat+0x28,3);fl(mat+0x38,0.5f); // fades with its surface
        lit={};assert(nx2::CaptureMesh(a,lit,mesh,mat,cam) && nx2::CaptureGlow(a,lit,mat,0)==1);
        assert(lit.draws[1].color[0]==0.25f);
        put(mat+0x28,6);                   // multiplies what is behind it
        lit={};assert(nx2::CaptureMesh(a,lit,mesh,mat,cam) && !nx2::CaptureGlow(a,lit,mat,0));
        put(mat+0x28,2);fl(mat+0x38,1);put(mat+0x94,0);
        for(U i=0;i<3;++i)fl(mat+0x2c+4*i,0);
        lit={};assert(nx2::CaptureMultiMesh(a,lit,multi,mat,cam) && nx2::CaptureGlow(a,lit,mat,0)==2);
        assert(lit.draws.size()==2 && lit.draws[1].tex && lit.draws[1].color[2]==0.5f);
        assert(lit.draws[0].world.m[3][0]==-0.375f && lit.draws[1].world.m[3][0]==0.625f);
        options.lighting=false;
        render::Rasterize(lit,options,pixels);
        assert((pixels.at(32*64+16)&0xff)>0x70); // white map at half strength
        for(U i=0;i<3;++i)fl(mat+0x2c+4*i,1);
        put(mat+0x28,1);put(mat+0x94,tex);put(mat+0xe8,0);fl(mat+0xb0,0);
        std::puts("PASS emissive maps and glow-only surfaces");
    }
    auto reject=[&](U addr,U value,U saved){
        put(addr,value);
        assert(!instances() && batch.draws.size()==2 && batch.multimesh_instances==2);
        put(addr,saved);
    };
    reject(first,0,last);reject(first,0x30000,last);reject(first,table,last);
    reject(last,first,head);reject(last+4,head,first);reject(head+4,first,last);
    reject(last+8+48,0x7fc00000,0x3f200000);reject(multi+0x2c,0,mesh);
    assert(!nx2::CaptureMultiMesh(a,batch,0xfffffff0,mat,cam));
    batch.draws.resize(4095);
    assert(!instances() && batch.draws.size()==4095 && batch.multimesh_instances==2);
    put(head,head);put(head+4,head);
    assert(instances() && batch.draws.size()==4095 && batch.multimesh_instances==2);
    {
        // Spill the local instance list, then fail on the final transform.
        render::FrameCapture many;
        constexpr U count=21,step=0x50;
        put(head,first);put(head+4,first+step*(count-1));
        for(U j=0;j<count;++j){
            const U at=first+step*j;
            put(at,j+1<count?at+step:head);put(at+4,j?at-step:head);
            identity(at+8);fl(at+56,float(j)+0.25f);
        }
        assert(nx2::CaptureMultiMesh(a,many,multi,mat,cam));
        assert(many.multimesh_instances==count && many.draws.size()==count);
        for(U j=0;j<count;++j)assert(many.draws[j].world.m[3][0]==float(j)+0.25f);
        put(first+(count-1)*step+56,0x7fc00000);
        assert(!nx2::CaptureMultiMesh(a,many,multi,mat,cam));
        assert(many.multimesh_instances==count && many.draws.size()==count);
        put(head,head);put(head+4,head);
    }
    std::puts("PASS batched mesh transforms, raster positions, shared geometry, malformed lists and cap");
    put(0xc0071000,0);put(mat+0x94,0);
    assert(frame.draws.back().tex->rgba[0]==0xffaa8855);

    // A no-Z MatSwap target has a blank Xbox allocation. Use the actual
    // draw colours, a sampled alpha layer and a patch instead. Keep the
    // back buffer and its viewport out of this pass.
    constexpr U rect=0x11a00,layer=0x11a40;
    put(tex+0x48,0x22);put(tex+0x4c,512);put(tex+0x50,256);
    put(rnd+0x3c,1280);put(rnd+0x40,720);
    fl(rect+8,512);fl(rect+12,256);
    fl(layer,1);fl(layer+12,1);
    nx2::BeginDiffuseTarget(a,tex);
    auto* target=nx2::PendingDiffuseTarget();
    assert(target && target->draws.empty());
    assert(nx2::CaptureRect(a,*target,rnd,rect,0,6,layer,0,0));
    assert(target->draws.back().target==tex && target->draws.back().geom->verts[2].pos[0]==1);
    // Blend a green 1x1 diffuse layer over just the right half.
    constexpr U patchTex=0x11b00,patchD3d=0x11b80,patchFetch=patchD3d+0x1c;
    put(patchTex+0x78,patchD3d);put(patchFetch,1u<<22);put(patchFetch+4,(pixelsAddr+4096)|6);
    put(patchFetch+12,render::guest_format::kIdentitySwizzle<<1);put(patchFetch+20,1u<<9);
    put(0xc0072000,0x00ff0080);put(mat+0x94,patchTex);put(mat+0x28,3);
    fl(rect,256);fl(rect+8,256);
    assert(nx2::CaptureRect(a,*target,rnd,rect,mat,6,0,0,0));
    assert(!nx2::CaptureMesh(a,*target,mesh,mat,cam)); // wrong camera
    put(cam+0x2e4,tex);
    assert(nx2::CaptureMesh(a,*target,mesh,mat,cam) && target->draws.back().target==tex);
    put(cam+0x2e4,0);put(mat+0x28,1);put(mat+0x94,tex);
    assert(nx2::EndDiffuseTarget(a,tex) && !nx2::PendingDiffuseTarget());
    assert(capture());
    const auto outfit=frame.draws.back().tex;
    assert(outfit && outfit->width==256 && outfit->height==128 && outfit->rgba.size()==32768);
    assert((outfit->rgba.front()&0xffffff)==0x0000ff);
    assert((outfit->rgba.back()&0xffffff)==0x00807f);
    assert(capture() && frame.draws.back().tex==outfit);
    // Reallocated surface, no captured version. The opaque skin uses
    // material colour, while the old draw still owns the captured pixels.
    put(fetch+4,(pixelsAddr+4096)|6);
    assert(capture() && !frame.draws.back().tex);
    put(fetch+4,pixelsAddr|6);
    nx2::BeginDiffuseTarget(a,tex);
    assert(!nx2::EndDiffuseTarget(a,tex) && capture() && !frame.draws.back().tex);
    const auto cache=nx2::GetDiffuseCacheStats();
    assert(cache.resolvedTargets==1 && cache.targetHits==2 && cache.materialFallbacks==2);
    for(U type:{2u,0x42u,0xa2u,0x122u,0x1000u}){
        put(tex+0x48,type);nx2::BeginDiffuseTarget(a,tex);
        assert(!nx2::PendingDiffuseTarget() && !nx2::EndDiffuseTarget(a,tex));
    }
    nx2::ClearDiffuseCache();
    assert((outfit->rgba.back()&0xffffff)==0x00807f);
    // A 512-wide cutout alternates opaque red with transparent green.
    // Sampling every other column loses the entire mask or makes it solid.
    put(tex+0x48,0x22);put(tex+0x50,2);
    put(patchFetch,16u<<22);put(patchFetch+8,511|(1u<<13));
    for(U i=0;i<1024;++i)put(0xc0072000+4*i,i%2?0x00ff0000:0xff0000ff);
    fl(rect,0);fl(rect+8,512);fl(rect+12,2);
    fl(layer,0);fl(layer+8,1);fl(layer+12,0); // transparent blue behind it
    put(mat+0x94,patchTex);put(mat+0xa0,128);
    *a.Translate(mat+0x9b,1)=1;
    nx2::BeginDiffuseTarget(a,tex);
    target=nx2::PendingDiffuseTarget();
    assert(target && nx2::CaptureRect(a,*target,rnd,rect,0,6,layer,0,0));
    assert(nx2::CaptureRect(a,*target,rnd,rect,mat,6,0,0,0));
    assert(nx2::EndDiffuseTarget(a,tex));
    put(mat+0x94,tex);
    assert(capture());
    const auto mask=frame.draws.back().tex;
    assert(mask && mask->width==256 && mask->height==1);
    for(U p:mask->rgba)assert(p==0x800000ff);
    put(mat+0xa0,0);*a.Translate(mat+0x9b,1)=0;
    nx2::ClearDiffuseCache();
    std::puts("PASS outfit cutout coverage and no colour bleed through transparent texels");
    put(mat+0x94,0);
    std::puts("PASS layered outfit resolve, camera checks, reuse, reallocation and material fallback");
    auto large=std::make_shared<render::Geometry>();
    large->verts.resize(65536);
    {
        // Simulate a growing back buffer. Alternate naked meshes, external
        // batches, empty particles and skinned draws across vector growth.
        constexpr std::size_t limit=32u<<20;
        render::FrameCapture buffer{};
        nx2::TrackCaptureFrame(buffer);
        const auto& small=frame.draws.front().geom;
        for(U i=0;i<150;++i){
            if(i==22)buffer.multimesh_instances=3;
            for(U j=0;j<1+i%4;++j){
                auto& d=buffer.draws.emplace_back();
                if(i<10)d.geom=large;
                else if(i%3)d.geom=small;
                d.bones.resize((i+j)%5);
            }
            std::size_t used=0;
            const render::Geometry* previous=nullptr;
            for(const auto& d:buffer.draws){
                if(d.geom && (!buffer.multimesh_instances || previous!=d.geom.get()))
                    used+=d.geom->verts.size()*sizeof(render::Vertex)+d.geom->indices.size()*2;
                used+=d.bones.size()*sizeof(render::Mat4);
                previous=d.geom.get();
            }
            if(used>limit)assert(!nx2::FitsMeshBudget(buffer,0));
            else{
                assert(nx2::FitsMeshBudget(buffer,limit-used));
                assert(!nx2::FitsMeshBudget(buffer,limit-used+1));
            }
        }
        // A borrowed scratch table may inspect a different frame, and
        // a same-length replacement must not inherit the previous totals.
        assert(nx2::FitsMeshBudget(frame,0));
        assert(!nx2::FitsMeshBudget(buffer,limit));
        const auto count=buffer.draws.size();
        buffer={};
        nx2::TrackCaptureFrame(buffer);
        buffer.draws.resize(count);
        assert(nx2::FitsMeshBudget(buffer,limit));
        nx2::ClearDiffuseCache();
        buffer.draws.back().geom=large;
        assert(!nx2::FitsMeshBudget(buffer,limit));
        std::puts("PASS incremental mesh accounting, instance runs, bone charges, resets and teardown");
    }
    {
        // Nonconsecutive materials of the same immutable geometry share
        // one GPU upload per pass. Each actor still needs its own palette.
        render::FrameCapture venue;
        nx2::expandedCaptureCaches=true;
        nx2::TrackCaptureFrame(venue);
        constexpr std::size_t MiB=1u<<20;
        constexpr std::size_t actors=12;
        const auto bytes=large->verts.size()*sizeof(render::Vertex);
        for(std::size_t i=0;i<actors;++i){
            auto& d=venue.draws.emplace_back();
            d.geom=large;
            d.bones.resize(2);
            venue.draws.emplace_back();
        }
        const auto palettes=2*actors*sizeof(render::Mat4);
        assert(nx2::FitsSharedMeshBudget(venue,*large,32*MiB));
        assert(nx2::GetDiffuseCacheStats().worldMeshBorrows==1);
        assert(!nx2::FitsMeshBudget(venue,32*MiB+1)); // single allocation cap
        const auto perPass=64*MiB-bytes-palettes;
        auto other=std::make_shared<render::Geometry>();
        other->indices.resize(24*MiB);
        venue.draws.emplace_back().geom=other;
        assert(nx2::FitsSharedMeshBudget(venue,*large,perPass-48*MiB));
        assert(!nx2::FitsSharedMeshBudget(venue,*large,perPass-48*MiB+1));
        venue.proc_cmds=render::kProcWorld;
        venue.post_boundary=U(venue.draws.size());
        nx2::BeginTrackOverlay(venue);
        venue.draws.emplace_back().geom=large;
        // Put the texture side near its cap to distinguish a second
        // upload from a free cross-pass reuse.
        auto atlas=std::make_shared<render::Texture>();
        atlas->rgba.resize(8*MiB);
        venue.draws.emplace_back().tex=atlas;
        assert(nx2::FitsSharedMeshBudget(venue,*large,32*MiB-2*bytes-palettes));
        assert(!nx2::FitsSharedMeshBudget(venue,*large,32*MiB-2*bytes-palettes+1));
        nx2::ClearDiffuseCache();
        std::puts("PASS Fast shared geometry, separate overlays, bone palette and exact byte caps");
    }
    frame.draws.resize(16);
    for(auto& d:frame.draws)d.geom=large;
    assert(!capture());
    frame.draws.clear();
    frame.draws.resize(4096);
    assert(!capture());
    std::puts("PASS bone palette, default material, texture, bounds, unsupported passes and frame caps");

    // Exercise both cache bounds with independent guest allocations.
    {
        nx2::ClearPackedMeshCache();
        frame={};
        constexpr U pool=0x200000, span=2u<<20;
        assert(a.CommitPhysical(pool,3*span));
        for(U i=0;i<520;++i){
            put(vb+0x18,(pool+i*128)|3);
            assert(capture());
            frame.draws.clear();
        }
        assert(nx2::GetPackedMeshCacheStats().entries==512);
        nx2::ClearPackedMeshCache();
        constexpr U bytes=45000*render::guest_format::kPackedVertSize;
        put(vb+0x1c,bytes);put(owner+0x168,bytes);
        for(U i=0;i<3;++i){
            put(vb+0x18,(pool+i*span)|3);
            assert(capture());
            frame.draws.clear();
        }
        auto cache=nx2::GetPackedMeshCacheStats();
        assert(cache.entries==2 && cache.bytes<=(12u<<20));
        // A cyclic draw order larger than the budget should not evict
        // the next mesh on each draw. Still admit new geometry over time.
        for(U i=0;i<24;++i){
            put(vb+0x18,(pool+(i%3)*span)|3);
            assert(capture());
            frame.draws.clear();
        }
        cache=nx2::GetPackedMeshCacheStats();
        assert(cache.entries==2 && cache.hits>=12 && cache.bytes<=(12u<<20));
        // A large single draw still renders without displacing the cache.
        constexpr U largeBytes=65536*render::guest_format::kPackedVertSize;
        put(vb+0x18,pool|3);put(vb+0x1c,largeBytes);put(owner+0x168,largeBytes);
        // Use a distinct buffer pair, so the previous key is not replaced.
        put(ib+0x18,phys+4096);
        assert(capture() && frame.draws.back().geom->verts.size()==65536);
        assert(nx2::GetPackedMeshCacheStats().bytes==cache.bytes);
        put(ib+0x18,indices);
        nx2::ClearPackedMeshCache();
        // The same three models fit in Fast mode, even without a GPU.
        nx2::expandedCaptureCaches=true;
        put(vb+0x1c,bytes);put(owner+0x168,bytes);
        for(U i=0;i<6;++i){
            put(vb+0x18,(pool+(i%3)*span)|3);
            assert(capture());
            frame.draws.clear();
        }
        cache=nx2::GetPackedMeshCacheStats();
        assert(cache.entries==3 && cache.misses==3 && cache.hits==3);
        assert(cache.bytes>(12u<<20) && cache.bytes<=(24u<<20));
        nx2::ClearPackedMeshCache();
        nx2::ClearDiffuseCache();
        put(vb+0x18,phys|3);put(vb+0x1c,110);put(owner+0x168,108);
        std::puts("PASS packed geometry cache entry and byte eviction");
    }

    // Exercise every finite half bit pattern, signed zeros and clamped
    // 10-bit normals, tangents, weights and arbitrary bone byte order.
    {
        constexpr U base=0x900000,n=0x7c00,bytes=n*render::guest_format::kPackedVertSize;
        assert(a.CommitPhysical(base,bytes));
        put(mesh+0x118,bones);
        put(vb+0x18,base|3);put(owner+0x168,bytes);put(vb+0x1c,bytes);
        auto* raw=a.TranslatePhysical(base,bytes);
        assert(raw);
        for(U i=0;i<n;++i){
            const U p=(0xa0000000u|base)+i*render::guest_format::kPackedVertSize;
            fl(p,0.25f*i);fl(p+4,-0.5f*i);fl(p+8,1.f);
            put(p+12,i*0xb97a23u);put(p+16,(i<<16)|0x8000u|i);
            put(p+20,i*0x6ac1d5u);put(p+24,i*0x54f012bdu);
            put(p+28,i*0x19834bbu);put(p+32,i*0x15141311u);
        }
        frame={};
        assert(capture());
        const auto& decoded=frame.draws.front().geom->verts;
        assert(decoded.size()==n);
        for(U i=0;i<n;++i){
            auto expected=render::guest_format::DecodePacked(raw+i*render::guest_format::kPackedVertSize);
            assert(!std::memcmp(&decoded[i],&expected,sizeof(expected)));
        }
        nx2::ClearPackedMeshCache();
        put(vb+0x18,phys|3);put(vb+0x1c,110);put(owner+0x168,108);
        std::puts("PASS exact packed vertex agreement with scalar reference across all finite half UVs");
    }

    // Mutable text mesh. The packed face count is zero and the RndMesh
    // owns a 0x60-stride vertex array and a 16-bit triangle vector.
    constexpr U cpu=0x11c00,faces=0x11e02;
    frame={};
    put(mesh+0x118,bones);
    put(owner+0x124,1);put(owner+0x160,0);
    put(owner+0xd8,cpu);put(owner+0xdc,3);put(owner+0xe0,3);
    put(owner+0xe4,faces);put(owner+0xe8,faces+6);put(owner+0xec,faces+6);
    put(faces,1);put(faces+4,2u<<16);
    for(U i=0;i<3;++i){
        const U p=cpu+i*0x60;
        fl(p,i==0?-0.75f:i==1?0.75f:0);
        fl(p+4,i==2?0.75f:-0.75f);fl(p+8,0.5f);
        fl(p+0x18,1);fl(p+0x20,1);fl(p+0x34,1);fl(p+0x3c,1);
        fl(p+0x40,0.25f);fl(p+0x44,0.75f);fl(p+0x50,1);fl(p+0x5c,-0.9f);
    }
    assert(capture() && frame.mutable_meshes==1 && frame.draws.size()==1);
    const auto& g=*frame.draws.front().geom;
    assert(g.tangents && g.indices.size()==3 && g.indices[2]==2 && g.verts.size()==3);
    const auto& vertex=g.verts.front();
    assert(vertex.color==0xff00ff00 && vertex.uv[0]==0.25f && vertex.uv[1]==0.75f);
    assert(vertex.nrm[2]==1 && vertex.weight[0]==1 && vertex.tan[3]==-1);
    fl(cpu+0x34,0);put(faces,0);
    assert(g.indices[1]==1 && vertex.color==0xff00ff00);
    stats=render::Rasterize(frame,options,pixels);
    assert(stats.draws==1 && stats.triangles==1 && stats.pixels>500);
    assert((pixels.at(32*64+32)&0xffffff)==0xff00);
    fl(cpu+0x34,1);put(faces,1);
    put(owner+0x160,1);put(owner+0x164,0);
    assert(capture() && frame.mutable_meshes==2);
    bad(owner+0x124,0,1);bad(owner+0xd8,table, cpu);
    bad(owner+0xdc,65537,3);bad(owner+0xdc,0,3);
    bad(owner+0xe8,faces-6,faces+6);bad(owner+0xe8,faces+5,faces+6);
    bad(owner+0xe8,faces+6*(1+(1u<<18)),faces+6);
    bad(faces+4,3u<<16,2u<<16);bad(cpu+0x34,0x7fc00000,0x3f800000);
    bad(cpu+0x40,0x7f800000,0x3e800000);
    bad(cpu+0x08,0x7f7fffff,0x3f000000);
    bad(cpu+0x14,0x7f800000,0);
    bad(cpu+0x2c,0xff800000,0);
    bad(cpu+0x5c,0x7fc00000,std::bit_cast<U>(-0.9f));
    // Unaligned nine-index list, including a one-element scalar tail.
    {
        put(owner+0xe8,faces+18);put(owner+0xec,faces+18);
        auto* bytes=a.Translate(faces,18);
        assert(bytes);
        for(U i=0;i<9;++i)bytes[i*2+1]=std::uint8_t(i%3);
        render::FrameCapture probe{};
        auto sample=[&](){return nx2::CaptureMesh(a,probe,mesh,mat,cam);};
        assert(sample());
        for(U i=0;i<9;++i){
            assert(probe.draws.front().geom->indices[i]==i%3);
            bytes[i*2]=1;
            assert(!sample());
            bytes[i*2]=0;
        }
        put(owner+0xe8,faces+6);put(owner+0xec,faces+6);
    }
    // Test all four joint lanes, including the high 8 bits used only
    // for validating a future skinned draw. Padding never contributes.
    {
        render::FrameCapture probe{};
        auto sample=[&](){return nx2::CaptureMesh(a,probe,mesh,mat,cam);};
        put(cpu+0x0c,0x7fc00000);put(cpu+0x1c,0x7fc00000);
        put(cpu+0x48,0x01230245);put(cpu+0x4c,0x03670489);
        const float channels[]{-1.f,0.25f,0.5f,1.5f};
        for(U i=0;i<4;++i)fl(cpu+0x30+i*4,channels[i]);
        for(float t:{-1.5f,-0.5f,-0.49f,-0.f,0.f,0.499f,0.5f,1.5f}){
            fl(cpu+0x5c,t);
            assert(sample());
            const auto& v=probe.draws.back().geom->verts[0];
            assert(v.color==0xff804000u);
            assert(v.bone[0]==0x23 && v.bone[1]==0x45 && v.bone[2]==0x67 && v.bone[3]==0x89);
            const auto expected=std::clamp(std::round(t),-1.f,1.f);
            assert(std::bit_cast<U>(v.tan[3])==std::bit_cast<U>(expected));
        }
        put(mesh+0x118,bones+0x4c);fl(cpu+0x20,0);
        assert(sample());
        for(U i=0;i<4;++i){
            fl(cpu+0x20+i*4,1);
            assert(!sample());
            fl(cpu+0x20+i*4,0);
        }
        fl(cpu+0x20,1);put(cpu+0x48,0);put(cpu+0x4c,0);
    }
    bad(owner+0x164,0x30000,0); // malformed packed data must not trigger fallback
    put(mesh+0x118,bones+0x4c);
    bad(cpu+0x48,256u<<16,0);
    assert(frame.mutable_meshes==2);
    assert(!nx2::GetPackedMeshCacheStats().entries);
    frame.draws.resize(16);
    for(auto& d:frame.draws)d.geom=large;
    assert(!capture());
    std::puts("PASS mutable text mesh CPU capture, green raster, snapshot and bounds");
    // Reuse a multi-glyph string until its bytes change. A rigid draw
    // keeps the full 16-bit bone requirement for a later skinned draw.
    constexpr U letters=0x44000,links=0x45002;
    assert(a.Commit(letters,8192));
    put(mesh+0x118,bones);put(owner+0xd8,letters);put(owner+0xdc,12);
    put(owner+0xe4,links);put(owner+0xe8,links+6);
    put(links,1);put(links+4,11u<<16);
    fl(letters+11*0x60+0x20,1);put(letters+11*0x60+0x48,256u<<16);
    nx2::expandedCaptureCaches=true;
    frame={};assert(capture());
    const auto text=frame.draws.back().geom;
    frame={};assert(capture() && frame.draws.back().geom==text);
    assert(capture() && frame.draws.back().geom!=text); // preserve frame accounting
    put(mesh+0x118,bones+0x4c);assert(!capture());
    put(mesh+0x118,bones);
    assert(a.Decommit(letters,4096) && !capture());
    assert(a.Commit(letters,4096));
    fl(letters+11*0x60+0x5c,1);
    assert(capture() && frame.draws.back().geom->verts.back().tan[3]==1);
    assert(text->verts.back().tan[3]==0);
    for(int i=0;i<26;++i){frame={};assert(capture());}
    auto stable=frame.draws.back().geom;
    frame={};assert(capture() && frame.draws.back().geom==stable);
    put(links+4,7u<<16);assert(capture() && frame.draws.back().geom->indices[2]==7);
    assert(stable->indices[2]==11);
    nx2::ClearPackedMeshCache();nx2::ClearDiffuseCache();
    assert(!nx2::GetPackedMeshCacheStats().entries);
    std::puts("PASS mutable glyph reuse, remap, index mutation, palette validation and instance spill");
}
