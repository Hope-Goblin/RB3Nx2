// SPDX-License-Identifier: GPL-2.0-only
// Synthetic TU5 particle lists with the real memory, texture and raster paths.
// Link guest/draw_rect.cpp, guestmem/arena.cpp and the five Render sources.
// For desktop GPU readback, define BAND3_TEST_PARTICLE_VULKAN and also link
// gpu/scene_data.cpp, gpu/vulkan.cpp and the Vulkan loader.
#include "guest/draw_particles.h"
#include "src/Render/soft_raster.h"
#ifdef BAND3_TEST_PARTICLE_VULKAN
#include "gpu/vulkan.h"
#endif
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>

#ifdef NDEBUG
#error Enable assertions for the particle capture test
#endif

int main(){
    using namespace band3;
    using U=std::uint32_t;
    constexpr U sys=0x10000,cam=0x10400,mat=0x10800,first=0x10900,last=0x10980;
    constexpr U rnd=0x10a00,tex=0x10b00,fetch=0x10c1c,dev=0x11000;
    constexpr U rndPtr=0x82c76b68,devPtr=0x82e04cfc;
    nx2::guestmem::Arena arena;
    assert(arena.Reserve() && arena.Commit(sys,8192));
    auto put=[&](U addr,U value){
        auto* p=arena.Translate(addr,4);
        assert(p);
        value=std::byteswap(value);
        std::memcpy(p,&value,4);
    };
    auto fl=[&](U addr,float n){put(addr,std::bit_cast<U>(n));};
    render::FrameCapture frame{};
    auto capture=[&](){return nx2::CaptureParticles(arena,frame,sys,cam);};
    assert(capture() && frame.draws.empty());
    put(sys+0x1dc,mat);
    put(sys+0x100,first);put(sys+0x104,2);put(first+0x5c,last);
    for(U i=0;i<4;++i){
        fl(sys+0x1e4+20*i,1);fl(cam+0x2ec+20*i,1);fl(mat+0x2c+4*i,1);
    }
    fl(sys+0x1e4+48,0.25f);fl(cam+0x2ec+48,-0.125f);
    fl(sys+0x2c0,1); // default particle vertical scale
    // Milo camera right +X, up +Y, forward -Z.
    fl(cam+0x5c,1);fl(cam+0x5c+24,-1);fl(cam+0x5c+36,1);
    put(mat+0x28,1);
    for(U node:{first,last}){
        fl(node+(node==first?0:4),1);fl(node+12,1);
        fl(node+0x20,node==first?-0.5f:0.5f);
        fl(node+0x28,0.5f);fl(node+0x48,0.25f);
    }
    assert(capture() && frame.draws.size()==1 && frame.particles==2);
    const auto& draw=frame.draws.front();
    const auto geom=draw.geom;
    assert(draw.mesh==sys && draw.cam==cam && draw.prelit && !draw.cull);
    assert(draw.world.m[3][0]==0.25f && draw.view_proj.m[3][0]==-0.125f);
    assert(geom->verts.size()==8 && geom->indices.size()==12 && geom->indices.back()==7);
    assert(geom->verts[0].pos[0]==-0.625f && geom->verts[0].pos[1]==0.125f);
    assert(geom->verts[0].nrm[2]==1 && geom->verts[2].uv[0]==1 && geom->verts[2].uv[1]==1);
    // Source mutations after capture must leave the queued frame untouched.
    fl(first+0x20,0);fl(first+12,-0.004f);
    render::RasterOptions options{};
    options.width=options.height=64;
    options.msaa=1;options.gamma=options.post=options.lighting=false;
    std::vector<U> pixels;
    const auto stats=render::Rasterize(frame,options,pixels);
    assert(stats.draws==1 && stats.triangles==4 && stats.pixels>0);
    assert((pixels.at(32*64+20)&0xffffff)==0xff);
    assert((pixels.at(32*64+52)&0xffffff)==0xff00);
    std::puts("PASS particle capture, relative transforms, two independent quads and raster colors");

    assert(arena.Commit(rndPtr,4) && arena.Commit(devPtr,4));
    put(rndPtr,rnd);put(devPtr,dev);
    fl(dev+0x780+47*16,0.5f);fl(dev+0x780+48*16+4,0.25f);
    fl(first+0x50,1.57079633f);fl(first+0x54,0.125f);
    put(mat+0x28,3);put(mat+0x3c,2);put(mat+0x94,tex);
    *arena.Translate(mat+0x9b,1)=1;put(mat+0xa0,42);
    assert(arena.CommitPhysical(0x71000,8192));
    put(tex+0x78,fetch-0x1c);put(fetch,1u<<22);
    put(fetch+4,0x71000|6);put(fetch+8,1|(1u<<13));
    put(fetch+12,render::guest_format::kIdentitySwizzle<<1);put(fetch+20,1u<<9);
    put(0xc0071000,0x5588aaff);
    put(0xc0071004,0xee3311ff);
    assert(capture() && frame.particles==4 && frame.textured==1);
    const auto& tilted=frame.draws.back();
    assert(tilted.blend==3 && tilted.z_mode==2 && tilted.alpha_cut && tilted.alpha_threshold==42);
    assert(tilted.tex && tilted.tex->rgba.front()==0xffaa8855);
    const auto& corner=tilted.geom->verts.front();
    assert(std::abs(corner.pos[0]-0.25f)<1.e-5f && std::abs(corner.pos[1]-0.0625f)<1.e-5f);
    // A fade that ends just below zero is gone, not opaque.
    assert(corner.color==0x000000ff && geom->verts[0].pos[0]==-0.625f);
    std::puts("PASS device axes, angle, swing arm, packed alpha, diffuse sampling and blend state");

    auto snapshot=[&](){
        render::FrameCapture out{};
        out.has_clear_color=1; // black for additive pixel comparisons
        assert(nx2::CaptureParticles(arena,out,sys,cam));
        assert(out.particles==2 && out.draws.size()==1);
        return out;
    };
#ifdef BAND3_TEST_PARTICLE_VULKAN
    gpu::Renderer renderer;
    assert(renderer.start([](const char* line){std::puts(line);},[]{}));
    std::vector<U> background(640*360,0xff000000),result;
#endif
    auto red=[&](const render::FrameCapture& captured){
        render::Rasterize(captured,options,pixels);
        const auto value=pixels.at(32*64+20)&255u;
#ifdef BAND3_TEST_PARTICLE_VULKAN
        auto hud=captured;
        hud.game_frame=2;
        hud.post_boundary=0;
        hud.passes.emplace_back().draw_count=U(hud.draws.size());
        assert(renderer.overlay(hud,background,result) && result.size()==1280*720);
        const auto actual=result.at(360*1280+400)&255u;
        std::printf("Particle red reference=%u Vulkan=%u\n",value,actual);
        assert(std::abs(int(value)-int(actual))<=1);
#endif
        return value;
    };
    // Compare every spun corner with the desktop shader translation. Rotation
    // must keep using the full sprite extents even with a cropped atlas.
    constexpr U ambient=dev+0x780+16,u=dev+0x780+20*16,v=u+16;
    const float pos[]{0,0,0.5f},right[]{0.5f,0,0},up[]{0,0.25f,0};
    put(mat+0x44,4);
    fl(u,0.5f);fl(u+4,0.125f);fl(u+12,0.125f);
    fl(v,-0.125f);fl(v+4,0.25f);fl(v+12,0.25f);
    for(int i=-8;i<=8;++i){
        const float angle=i*0.43f,swing=i*0.125f;
        fl(first+0x50,angle);fl(first+0x54,swing);
        const auto shot=snapshot();
        for(int k=0;k<4;++k){
            const auto& vertex=shot.draws[0].geom->verts[k];
            float xyz[3],uv[2];
            render::ParticleCorner(pos,right,up,0.25f,angle,swing,k,xyz,uv);
            for(int j=0;j<3;++j)assert(std::abs(vertex.pos[j]-xyz[j])<1.e-6f);
            assert(vertex.uv[0]==0.5f*uv[0]+0.125f*uv[1]+0.125f);
            assert(vertex.uv[1]==-0.125f*uv[0]+0.25f*uv[1]+0.25f);
        }
    }
    fl(first+0x20,-0.5f);fl(first+0x50,0);fl(first+0x54,0);fl(first+12,1);
    put(mat+0x28,1);put(mat+0x3c,0);
    fl(u,0);fl(u+4,0);fl(u+12,0.25f);fl(v,0);fl(v+4,0);
    const auto cellA=snapshot();
    fl(u+12,0.75f);
    const auto cellB=snapshot();
    assert(red(cellA)==0x55 && red(cellB)==0xee);
    put(devPtr,0);
    fl(mat+0x4c,0.5f);fl(mat+0x50,0.125f);
    fl(mat+0x5c,-0.125f);fl(mat+0x60,0.25f);
    fl(mat+0x7c,0.125f);fl(mat+0x80,0.25f);
    const auto origin=snapshot();
    assert(origin.draws[0].geom->verts[2].uv[0]==0.75f);
    assert(origin.draws[0].geom->verts[2].uv[1]==0.375f);
    put(mat+0x44,1);
    const auto center=snapshot();
    assert(center.draws[0].geom->verts[0].uv[0]==0.15625f);
    assert(center.draws[0].geom->verts[0].uv[1]==0.515625f);
    put(devPtr,dev);
    std::puts("PASS 68 spun reference corners, two rendered atlas cells, center and origin UV fallbacks");

    // A track-relative emitter turned 90 degrees with nonuniform scale.
    // Blank VS axes and an absent device must agree with DrawShowing.
    constexpr U world=sys+0x1e4,axisR=dev+0x780+47*16,axisU=axisR+16;
    fl(world,0);fl(world+4,2);fl(world+16,-4);fl(world+20,0);
    fl(sys+0x2c0,2);fl(axisR,0);fl(axisU+4,0);
    const auto blank=snapshot();
    put(devPtr,0);
    const auto absent=snapshot();
    put(devPtr,dev);fl(axisR+4,-0.125f);fl(axisU,0.5f);
    const auto restored=snapshot();
    assert(blank.draws[0].geom->verts.front().pos[0]==-0.375f);
    assert(blank.draws[0].geom->verts.front().pos[1]==0.03125f);
    for(int k=0;k<8;++k)for(int i=0;i<3;++i){
        const auto expected=restored.draws[0].geom->verts[k].pos[i];
        assert(blank.draws[0].geom->verts[k].pos[i]==expected);
        assert(absent.draws[0].geom->verts[k].pos[i]==expected);
    }
    fl(world,1);fl(world+4,0);fl(world+16,0);fl(world+20,1);fl(sys+0x2c0,1);
    fl(axisR,0.5f);fl(axisR+4,0);fl(axisU,0);fl(axisU+4,0.25f);
    std::puts("PASS missing device axes reconstructed in rotated, scaled track space");

    // A short additive flash with alpha below the cut must become visible
    // when the material enables intensify (both RGB and alpha are doubled).
    put(mat+0x44,0);put(mat+0x94,0);put(mat+0x28,4);put(mat+0xa0,100);
    fl(mat+0x2c,0.5f);fl(mat+0x38,0.25f);
    assert(red(snapshot())==0);
    *arena.Translate(mat+0x98,1)=1;
    const auto flash=snapshot();
    assert(red(flash)==128 && flash.draws[0].geom->verts[0].color==0xff0000ff);
    *arena.Translate(mat+0x99,1)=1;
    fl(ambient,0.5f);fl(ambient+4,0.125f);fl(ambient+8,1);fl(ambient+12,1);
    assert(red(snapshot())==64);
    put(mat+0x28,7);
    const auto premul=snapshot();
    assert(premul.draws[0].color[0]==0.125f && premul.draws[0].color[1]==0.0625f);
    assert(premul.draws[0].color[2]==0.5f && premul.draws[0].color[3]==0.5f);
    assert(red(premul)==32 && red(flash)==128);
    std::puts("PASS additive flash alpha cut, environment tint, premultiplied RGB and retained frames");

    put(cam+0x2e4,tex);assert(capture() && frame.draws.size()==2);put(cam+0x2e4,0);
    put(rnd+0xfc,6);assert(capture() && frame.draws.size()==2);put(rnd+0xfc,0);
    auto reject=[&](U address,U bad){
        const U saved=render::guest_format::Be32(arena.Translate(address,4));
        put(address,bad);
        assert(!capture() && frame.draws.size()==2 && frame.particles==4 && frame.textured==1);
        put(address,saved);
    };
    reject(sys+0x104,1);reject(sys+0x104,3);reject(sys+0x104,16000);reject(sys+0x104,~0u);
    reject(first+0x5c,0);reject(first+0x5c,last+1);reject(last+0x5c,first);
    reject(first+0x5c,0x11ffc);reject(sys+0x1dc,0xfffffff0);reject(mat+0x94,0x30000);
    reject(sys+0x1e4,0x7fc00000);reject(cam+0x2ec,0x7f800000);
    reject(devPtr,0x11ffc);reject(dev+0x780+47*16,0x7fc00000);
    put(devPtr,0);reject(sys+0x2c0,0x7fc00000);put(devPtr,dev);
    reject(ambient,0x7fc00000);
    put(mat+0x44,4);put(mat+0x94,tex);
    reject(u+12,0x7f800000);reject(v,0x7fc00000);
    // Identity texgen and unlit materials must ignore stale shader registers.
    put(mat+0x44,0);*arena.Translate(mat+0x99,1)=0;
    put(ambient,0x7fc00000);put(v,0x7fc00000);
    assert(snapshot().draws[0].geom->verts[2].uv[1]==1);
    reject(last+0x20,0x7fc00000);reject(first+0x50,0xff800000);reject(first+12,0x7fc00000);
    constexpr U table=nx2::image::kImageBase+nx2::image::kImageSize;
    assert(arena.Commit(table,0x60));
    std::memcpy(arena.Translate(table,0x60),arena.Translate(last,0x60),0x60);
    reject(first+0x5c,table);reject(first+0x5c,table+0x10000000);
    render::FrameCapture full{};
    auto large=std::make_shared<render::Geometry>();
    large->verts.resize(8192);
    full.draws.resize(64);
    for(auto& item:full.draws)item.geom=large;
    assert(!nx2::CaptureParticles(arena,full,sys,cam) && full.draws.size()==64 && !full.particles);
    frame.draws.resize(4096);
    assert(!capture() && frame.draws.size()==4096 && frame.particles==4);
    std::puts("PASS pass filtering, exact lists, malformed guest ranges, draw and particle limits");
}
