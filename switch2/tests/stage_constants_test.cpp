// SPDX-License-Identifier: GPL-2.0-only
// Standalone C++23 test. Link guestmem/arena.cpp.
#include "guest/stage_constants.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {
using namespace band3::nx2;
using U=uint32_t;
constexpr U mat=0x41000000,dev=0x42000000,mgr=0x43000000,vt=mgr+128;
constexpr U tex=0x44000000,tvt=tex+128,d3d=tex+256;
constexpr U devicePtr=0x82e04cfc,managerPtr=0x82c76ce0;
guestmem::Arena arena;

void check(bool ok,const char* why){
    if(ok)return;
    std::fprintf(stderr,"FAIL %s\n",why);
    std::exit(EXIT_FAILURE);
}
void put(U addr,U word){
    auto* p=arena.Translate(addr,4);
    check(p,"test fixture word");
    word=std::byteswap(word);
    std::memcpy(p,&word,4);
}
void vec(U addr,float x,float y,float z,float w){
    for(float f:{x,y,z,w}){
        put(addr,std::bit_cast<U>(f));
        addr+=4;
    }
}
void byte(U addr,uint8_t value){
    auto* p=arena.Translate(addr,1);
    check(p,"test fixture byte");
    *p=value;
}
void testSnapshot(){
    StageConstants s;
    check(!s.matches(0) && !s.ps(5) && !s.vs(20) && !s.compare(arena),"initially invalid");
    check(!s.capture(arena,mat,0) && !s.capture(arena,0xffffff80,0),"unmapped or wrapping object");
    check(arena.Commit(mat,4096),"map material");
    check(!s.capture(arena,mat+0xe10,0) && !s.capture(arena,mat+2,0),"short or misaligned object");
    put(mat+0x44,1);
    put(mat+0x188,2); // dirty bit is cleared later by SetupShader
    vec(mat+0xb4,1,2,3,0.25f);
    vec(mat+0x138,4,-0.25f,1,16);
    vec(mat+0x1b4,0.5f,-0.125f,0,0);
    vec(mat+0x1c4,0.125f,0.25f,0,0);
    vec(mat+0x1d4,0,0,1,0);
    vec(mat+0x1e4,0.15625f,0.515625f,0,1);
    check(s.capture(arena,mat,0) && s.matches(mat) && !s.matches(mat+4),"matching snapshot");
    check(!s.ps(0) && !s.ps(1) && !s.ps(5) && !s.ps(64) && !s.vs(24),"leave live lights untouched");
    check(s.ps(2)[3]==0.5f && s.ps(63)[1]==-0.25f && s.ps(63)[3]==16,"spec and rim");
    check(s.vs(20)[1]==0.125f && s.vs(21)[0]==-0.125f && s.vs(21)[3]==0.515625f,"matrix columns");
    check(!s.compare(arena) && !s.canSkip(arena),"missing device");
    check(arena.Commit(devicePtr,4) && arena.Commit(dev,0x4000),"map device");
    put(devicePtr,dev);
    vec(dev+0x17a0,1,2,3,0.5f);
    vec(dev+0x1b70,4,-0.25f,1,16);
    vec(dev+0x8c0,0.5f,0.125f,0,0.15625f);
    vec(dev+0x8d0,-0.125f,0.25f,0,0.515625f);
    vec(dev+0x17d0,9,8,7,6);
    check(s.compare(arena),"ignore untouched c5");
    byte(mat+0x98,1);
    put(mat+0xb0,std::bit_cast<U>(0.75f));
    check(s.capture(arena,mat,0) && s.ps(5)[1]==2 && !s.compare(arena),"intensify writes c5");
    vec(dev+0x17d0,0.75f,2,0,0);
    check(s.compare(arena),"exact TU5 fixture");
    for(U reg:{0x17a0u,0x17d0u,0x1b70u,0x8c0u,0x8d0u})for(unsigned lane=0;lane<4;++lane){
        auto* p=arena.Translate(dev+reg+4*lane+3,1);
        *p^=1;
        check(!s.compare(arena),"single bit difference");
        *p^=1;
    }
    vec(mat+0x138,10,11,12,-1);
    check(s.compare(arena) && s.ps(63)[3]==16,"no retained guest pointers");
    check(s.capture(arena,mat,0) && s.ps(63)[3]==0.5f,"rim power floor");
    byte(mat+0x98,0);
    put(mat+0xe8,tex);
    check(s.capture(arena,mat,0) && s.ps(5)[1]==1,"glow without intensify");
    put(mat+0xe8,0);
    s.clear();
    check(!s.matches(mat) && !s.ps(2) && !s.vs(20) && !s.canSkip(arena),"clear before real setter");
    std::puts("PASS TU5 register snapshot, all 20 lane comparisons, ownership and conditional c5");
}
void testFallbacks(){
    StageConstants s;
    for(U mode:{0u,1u,4u}){
        put(mat+0x44,mode);
        check(s.capture(arena,mat,0),"plain, centered or origin transform");
    }
    for(U mode:{2u,3u,5u,~0u}){
        put(mat+0x44,mode);
        check(!s.capture(arena,mat,0) && !s.matches(mat),"unsupported coordinate generation");
    }
    put(mat+0x44,4);
    byte(mat+0x121,1);
    check(!s.capture(arena,mat,0),"refraction");
    byte(mat+0x121,0);
    byte(mat+0x11d,1);
    put(mat+0xf4,tex);
    check(s.capture(arena,mat,1) && !s.capture(arena,mat,256) && !s.ps(2),"low byte scaling guard");
    put(mat+0xf4,0);
    byte(mat+0x11d,0);
    for(U off:{0xb4u,0x144u,0x1e8u}){
        auto* p=arena.Translate(mat+off,4);
        U old;
        std::memcpy(&old,p,4);
        put(mat+off,0x7fc00000);
        check(!s.capture(arena,mat,0),"nonfinite material");
        std::memcpy(p,&old,4);
    }
    byte(mat+0x98,1);
    put(mat+0xb0,0x7f800000);
    check(!s.capture(arena,mat,0),"nonfinite emissive");
    byte(mat+0x98,0);
    put(mat+0xb0,0);
    std::puts("PASS unsupported material paths, setup flag and finite bounds");
}
void testResources(){
    StageConstants s;
    check(s.capture(arena,mat,0) && !s.canSkip(arena),"missing shader manager");
    check(arena.Commit(managerPtr,4) && arena.Commit(mgr,4096) && arena.Commit(tex,4096),"map resources");
    put(managerPtr,mgr);put(mgr,vt);
    put(vt+24,0x82735cc0);put(vt+36,0x82735c68);put(vt+60,0x82736158);
    check(!s.canSkip(arena),"unknown virtual shader setter");
    put(vt+64,0x82735f00);
    check(s.canSkip(arena),"ordinary unbound material");
    put(tex,tvt);put(tvt+84,0x82733e60);put(tex+0x78,d3d);
    put(dev+0x31b0,d3d);
    check(!s.canSkip(arena),"explicit diffuse unbind");
    put(mat+0x94,tex);
    check(s.capture(arena,mat,0) && s.canSkip(arena),"stable direct diffuse");
    for(U off:{10908u,10912u}){
        put(dev+off,1);
        check(!s.canSkip(arena),"pending release bookkeeping");
        put(dev+off,0);
    }
    put(tex+0x48,24);
    check(!s.canSkip(arena),"special target resolve");
    put(tex+0x48,0);
    put(tvt+84,0);
    check(!s.canSkip(arena),"unexpected virtual texture selector");
    put(tvt+84,0x82733e60);
    for(U off:{0xdcu,0xe8u,0xf4u,0x100u,0x150u,0x154u,0x16cu}){
        put(mat+off,tex);
        check(s.capture(arena,mat,0) && !s.canSkip(arena),"other bindings or custom constants");
        put(mat+off,0);
    }
    std::puts("PASS conservative shader and resource side-effect gates");
}
}
int main(){
    check(arena.Reserve(),"reserve");
    testSnapshot();
    testFallbacks();
    testResources();
}
