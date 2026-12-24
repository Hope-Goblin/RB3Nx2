// SPDX-License-Identifier: GPL-2.0-only
// Standalone C++23 test. Link guestmem/arena.cpp only.
#include "guest/stage_light.h"
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {
using namespace band3::render;
using namespace band3::render::shader_opt;
using band3::nx2::StageLight;
using U=uint32_t;
constexpr U devicePtr=0x82e04cfc,device=0x40010000,cam=0x40020000,mat=0x40030000;
constexpr uint64_t real=1ull<<16,approx=1ull<<17,texgen=1ull<<10;
constexpr float nanValue=std::numeric_limits<float>::quiet_NaN();
band3::nx2::guestmem::Arena arena;

void check(bool ok,const char* message){
    if(ok)return;
    std::fprintf(stderr,"FAIL %s\n",message);
    std::exit(EXIT_FAILURE);
}
void word(U addr,U value){
    auto* p=arena.Translate(addr,4);
    check(p,"fixture address");
    for(unsigned i=0;i<4;++i)p[i]=uint8_t(value>>(24-i*8));
}
void reg(U addr,float x,float y=0,float z=0,float w=0){
    for(float f:{x,y,z,w}){
        word(addr,std::bit_cast<U>(f));
        addr+=4;
    }
}
FrameCapture mesh(){
    FrameCapture frame{};
    auto& draw=frame.draws.emplace_back();
    draw.geom=std::make_shared<Geometry>();
    draw.cam=cam;
    draw.color[0]=0.75f;
    draw.color[1]=0.5f;
    draw.color[2]=0.25f;
    draw.color[3]=1;
    return frame;
}
void skip(StageLight& light,FrameCapture& frame,const char* why,U material=mat){
    light.capture(arena,frame,0,material);
    check(frame.shades.empty() && frame.draws[0].shade==-1,why);
}

void testGuards(){
    StageLight light{18,mat,real};
    auto f=mesh();
    skip(light,f,"unmapped device pointer");
    check(arena.Commit(devicePtr,4),"map device pointer");
    skip(light,f,"null device");
    word(devicePtr,0xffffffe0);
    skip(light,f,"wrapped device");
    word(devicePtr,device);
    check(arena.Commit(device,4096),"partial device");
    skip(light,f,"truncated register file");
    check(arena.Commit(device,0x2000) && arena.Commit(cam,0xc0),"map constants and camera");
    reg(device+0x1790,0.5f,0.25f,1,1);
    light.enabled=false;skip(light,f,"disabled capture");light.enabled=true;
    light.capture(arena,f,1,mat);
    light.capture(arena,f,size_t(-1),mat);
    f.post_boundary=0;skip(light,f,"post pass");f.post_boundary=FrameCapture::kNoPost;
    auto& d=f.draws.front();
    d.target=1;skip(light,f,"offscreen target");d.target=0;
    d.draw_mode=3;skip(light,f,"shadow pass");d.draw_mode=0;
    d.rect_shader=6;skip(light,f,"screen rectangle");d.rect_shader=-1;
    skip(light,f,"wrong material",mat+4);
    skip(light,f,"null material",0);
    light.type=14;skip(light,f,"particle shader");light.type=18;
    light.options=0;skip(light,f,"unlit mesh without texgen");
    light.options=texgen;skip(light,f,"texgen without texture");
    light.options=real;d.geom.reset();skip(light,f,"absent geometry");
    std::puts("PASS capture boundaries, device range, draw and shader guards");
}

void testRegisters(){
    // TU5 VS c20, c21, c24 and PS c0, c1, c2, c5, c63, c64-65,
    // c67-68 and c80-85. Literal offsets avoid mirroring the capture code.
    reg(device+0x8c0,2,0,0,-0.25f);
    reg(device+0x8d0,0,3,0,0.5f);
    reg(device+0x900,0.125f);
    reg(device+0x1780,9,9,9,9);
    reg(device+0x1790,0.25f,0.5f,0.75f,1);
    reg(device+0x17a0,1,2,3,64);
    reg(device+0x17d0,0,1.5f);
    reg(device+0x1b70,3,2,1,0.5f);
    reg(device+0x1b80,-12,9,8,0.25f);
    reg(device+0x1b90,32,33,34,0.125f);
    reg(device+0x1bb0,0,0.5f,1,2);
    reg(device+0x1bc0,1,0.25f,0,4);
    for(U i=0;i<6;++i)reg(device+0x1c80+i*16,float(i+1),-0.5f,0,1);
    reg(cam+0x8c,8,-4,2);
    reg(cam+0xb0,12,12,12); // Different camera data beyond WorldXfm.
    StageLight light{18,mat,real|approx|texgen|(2ull<<40)|(1ull<<38)|(1ull<<37)|
                            (1ull<<53)|(1ull<<2)|(1ull<<4)};
    auto f=mesh();
    auto draw=f.draws.front();
    draw.tex=std::make_shared<Texture>();
    draw.prelit=true;
    f.draws.push_back(draw);
    f.draws.push_back(draw);
    light.capture(arena,f,1,mat);
    check(f.shades.size()==1 && f.draws[0].shade==-1 && f.draws[1].shade==0 &&
          f.draws[2].shade==0,"one shade for the captured batch only");
    const auto& s=f.shades[0];
    check(s.shader_type==18 && s.mat==mat && s.Option(kPrelit),"material and draw prelight");
    check(s.Ps(0)[0]==0.75f && s.Ps(0)[3]==1 && s.Ps(1)[2]==0.75f,"tint and ambient");
    check(s.eye[0]==8 && s.eye[1]==-4 && s.eye[2]==2,"camera position");
    check(s.Vs(20)[3]==-0.25f && s.Vs(21)[1]==3 && s.Vs(21)[3]==0.5f,"UV transform");
    check(s.Option(kEnableAO) && s.Vs(24)[0]==0.125f && s.Option(kSpecular) &&
          s.Ps(2)[3]==64 && s.Option(kRimLight) && s.Ps(63)[0]==3 &&
          !s.Option(kIntensify),"optional lighting constants");
    check(s.OptionBits(kNumPoint,2)==2 && s.Ps(64)[0]==-12 && s.Ps(65)[2]==34 &&
          s.Ps(67)[1]==0.5f && s.Ps(68)[3]==4,"point positions and colors");
    for(int i=0;i<6;++i)check(s.Ps(80+i)[0]==i+1,"box coefficients");
    check(light.lights==1 && light.points==1 && light.boxes==1 &&
          light.uvs==1 && !light.rejected,"accepted light counters");
    reg(device+0x1790,1);
    reg(cam+0x8c,16);
    f.draws.push_back(draw);
    light.capture(arena,f,3,mat);
    check(f.shades.size()==2 && f.draws[3].shade==1 && s.Ps(1)[0]==0.25f && s.eye[0]==8 &&
          f.shades[1].Ps(1)[0]==1 && f.shades[1].eye[0]==16,"owned shade snapshots");
    std::puts("PASS TU5 big-endian constants, point and box lights, batch and snapshot lifetime");
}

void testFallbacks(){
    StageLight light{12,mat,texgen};
    auto f=mesh();
    f.draws[0].tex=std::make_shared<Texture>();
    reg(device+0x1790,nanValue);
    light.capture(arena,f,0,mat);
    check(f.shades.size()==1 && f.shades[0].shader_type==12 && light.uvs==1 &&
          !light.lights && f.shades[0].Vs(20)[0]==2,"unlit multimesh UV-only capture");
    f.shades.clear();f.draws[0].shade=-1;
    reg(device+0x8d0,1);
    skip(light,f,"singular texgen without lighting");
    light.options=real;
    skip(light,f,"nonfinite ambient");
    reg(device+0x1790,0);
    skip(light,f,"empty lighting");
    light.options=real|(1ull<<40);
    reg(device+0x1bb0,0,0,1025);
    skip(light,f,"excessive point color");
    light.options=approx;
    reg(device+0x1cd0,0,0,0,nanValue);
    skip(light,f,"invalid final box component");
    check(light.rejected==4,"required register rejection count");

    reg(device+0x1790,0.5f);
    reg(device+0x900,nanValue);
    reg(device+0x17a0,4097);
    reg(device+0x17d0,1,5);
    reg(device+0x1b70,129);
    f.draws[0].cam=0xfffffff0;
    light.options=real|texgen|(1ull<<8)|(1ull<<38)|(1ull<<37)|(1ull<<53)|(1ull<<2);
    light.capture(arena,f,0,mat);
    check(f.shades.size()==1,"invalid optional constants preserve ambient");
    const auto& s=f.shades[0];
    check(!s.Option(kPrelit) && !s.Option(kSpecular) && !s.Option(kEnableAO) &&
          !s.Option(kIntensify) && !s.Option(kRimLight),"optional feature filtering");
    check(s.Vs(20)[0]==1 && !s.Vs(20)[3] && !s.Vs(21)[0] && s.Vs(21)[1]==1 &&
          !s.Vs(21)[3] && !s.eye[0],"identity UV and unavailable camera fallback");
    std::puts("PASS UV-only materials, invalid light rejection and optional feature filtering");
}

void testUnsupportedOptions(){
    reg(device+0x900,0.5f);
    StageLight light{18,mat,real|(1ull<<38)|(1ull<<25)|(1ull<<19)|(1ull<<5)|(1ull<<1)};
    auto f=mesh();
    light.capture(arena,f,0,mat);
    check(f.shades.size()==1,"ambient remains usable");
    const auto& s=f.shades[0];
    check(s.Option(kRealLights) && !s.Option(kBillboard),"no absent billboard transform");
    check(!s.Option(kEnableAO) && !light.occlusion && light.casters==1,
          "billboard AO excluded and input shadow requests counted");
    check(!s.Option(kShadowBuffer) && !s.Option(kNormalMap) && !s.Option(kSpecularMap),
          "uncaptured shadow and material maps must be disabled");
    std::puts("PASS unsupported map and billboard options disabled");
}

void testMaterialUv(){
    // NgMat::RefreshState calls MakeTex3 with this cache as output.
    // An unrelated valid VS transform must not leak into the mesh.
    check(arena.Commit(mat,4096),"map material");
    reg(device+0x8c0,3,0,0,7);
    reg(device+0x8d0,0,4,0,-8);
    StageLight light{18,mat,1ull<<4}; // diffuse, no shader texgen bits
    auto f=mesh();
    word(mat+0x44,4);
    reg(mat+0x1b4,0.5f,-0.125f);
    reg(mat+0x1c4,0.125f,0.25f);
    reg(mat+0x1d4,0,0,1);
    reg(mat+0x1e4,0.125f,0.25f,0,1);
    skip(light,f,"cache without diffuse texture");
    f.draws[0].tex=std::make_shared<Texture>();
    for(auto mode:{0u,2u,3u,5u}){
        word(mat+0x44,mode);
        skip(light,f,"ordinary or projected UVs without shader texgen");
    }
    word(mat+0x44,4);
    light.capture(arena,f,0,mat);
    check(f.shades.size()==1 && light.uvs==1,"origin UV from cached matrix");
    const auto& origin=f.shades[0];
    check(origin.Vs(20)[0]==0.5f && origin.Vs(20)[1]==0.125f && origin.Vs(20)[3]==0.125f &&
          origin.Vs(21)[0]==-0.125f && origin.Vs(21)[1]==0.25f && origin.Vs(21)[3]==0.25f,
          "row-vector transform transposed to VS constants");
    // Center offset and signs must not be applied a second time.
    light.type=12;
    word(mat+0x44,1);
    reg(mat+0x1e4,0.15625f,0.515625f,0,1);
    auto batch=mesh();
    batch.draws[0].tex=f.draws[0].tex;
    auto instance=batch.draws[0];
    batch.draws.push_back(instance);
    light.capture(arena,batch,0,mat);
    check(batch.shades.size()==1 && batch.draws[1].shade==0 && light.uvs==2 &&
          batch.shades[0].Vs(20)[3]==0.15625f && batch.shades[0].Vs(21)[3]==0.515625f &&
          origin.Vs(21)[3]==0.25f,"centered UV snapshot shared by one batch");
    auto bad=mesh();
    bad.draws[0].tex=f.draws[0].tex;
    word(mat+0x188,2);
    skip(light,bad,"dirty UV cache");
    word(mat+0x188,0);
    reg(mat+0x1e4,nanValue);
    skip(light,bad,"nonfinite translation");
    reg(mat+0x1e4,0,129);
    skip(light,bad,"excessive translation");
    reg(mat+0x1e4,0,0,0,1);
    reg(mat+0x1b4,1);
    reg(mat+0x1c4,1);
    skip(light,bad,"singular UV cache");
    reg(mat+0x1c4,0,1);
    skip(light,bad,"identity UV without lighting");
    light.material=mat+0xf00;
    word(light.material+0x44,4);
    skip(light,bad,"truncated material cache",light.material);
    light.material=mat;
    light.options=real;
    reg(mat+0x1b4,nanValue);
    light.capture(arena,bad,0,mat);
    check(bad.shades.size()==1 && light.uvs==2 && light.lights==1 &&
          bad.shades[0].Vs(20)[0]==1 && bad.shades[0].Vs(21)[1]==1 &&
          bad.shades[0].Vs(20)[3]==0 && bad.shades[0].Vs(21)[3]==0,
          "invalid cached transform preserves lighting and identity UVs");
    std::puts("PASS TU5 origin and centered UVs, shared snapshots, dirty and invalid caches");
}
void testAddress(){
    constexpr U table=0x82075240u;
    StageLight light{18,mat,1ull<<4};
    auto f=mesh();
    f.draws[0].tex=std::make_shared<Texture>();
    word(mat+0x44,0);word(mat+0x48,2);
    skip(light,f,"no clamp table");
    check(arena.Commit(table,16),"map clamp table");
    for(U mode:{1,2,6}){
        word(table+8,mode);
        const auto previous=f.shades.size();
        light.capture(arena,f,0,mat);
        check(f.shades.size()==previous+1,"address-only capture");
        const auto& s=f.shades[previous].diffuse_sampler;
        check(s.filtered && s.clamp_x==mode && s.clamp_y==mode,"U/V sampler mismatch");
    }
    check(f.shades[0].diffuse_sampler.clamp_x==1 && light.addressed==3,"independent sampler snapshots");
    f.shades.clear();f.draws[0].shade=-1;
    word(table+8,99);skip(light,f,"invalid clamp table entry");
    word(mat+0x48,4);word(table+16,2);skip(light,f,"out-of-range mode");
    word(mat+0x48,0);skip(light,f,"default wrap");
    std::puts("PASS TU5 diffuse sampler table, per-draw addressing and default wrapping");
}
}

int main(){
    check(arena.Reserve(),"arena reserve");
    testGuards();
    testRegisters();
    testFallbacks();
    testUnsupportedOptions();
    testMaterialUv();
    testAddress();
}
