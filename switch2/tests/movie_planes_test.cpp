// SPDX-License-Identifier: GPL-2.0-only
// C++23 host test. Link guest/draw_rect.cpp and guestmem/arena.cpp,
// and the five Render objects in switch2/sources.txt. Use -ffp-contract=off
// and enable assertions.
#include "guest/draw_rect.h"
#include "guest/movie.h"
#include "guestmem/arena.h"
#include "src/Render/guest_formats.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>

using namespace band3;
using U = std::uint32_t;
namespace gf = render::guest_format;
#if defined(__GNUC__) || defined(__clang__)
// Neutral chroma runs include their interpolation halo. Exercise both
// directions of a color transition and the final short, non-neutral run.
static void checkNeutralRuns() {
    using B = std::uint8_t;
    constexpr U width=392, height=8, yPitch=width+8, cPitch=width/2+4;
    std::array<B,yPitch*height> y{};
    std::array<B,cPitch*(height/2)> cr{},cb{};
    for(U row=0;row<height;++row) {
        for(U x=0;x<width;++x)y[row*yPitch+x]=row?B(row*33+x):16;
        if(row&1)continue;
        std::fill_n(cr.data()+row/2*cPitch,width/2,128);
        std::fill_n(cb.data()+row/2*cPitch,width/2,128);
    }
    auto plane=[](auto& raw,U pitch,U w,U h) {
        auto tex=std::make_shared<render::Texture>();
        tex->width=w;tex->height=h;
        for(U row=0;row<h;++row)
            tex->rgba.insert(tex->rgba.end(),raw.data()+row*pitch,raw.data()+row*pitch+w);
        return tex;
    };
    auto check=[&] {
        render::DrawItem d{};
        d.rect_shader=render::kMovieShader;
        d.tex=plane(y,yPitch,width,height);
        assert(nx2::DecodeMovie(d,*plane(cr,cPitch,width/2,height/2),*plane(cb,cPitch,width/2,height/2)));
        std::vector<U> out(width*height);
        nx2::movie_detail::convert420({y.data(),yPitch},{cr.data(),cPitch},{cb.data(),cPitch},
                                     width,height,out.data());
        assert(out==d.tex->rgba);
    };
    check();
    for(auto* p:{&cr,&cb})for(U x:{0u,63u,64u,65u,126u,127u,128u,192u,195u}){
        (*p)[cPitch+x]=251;
        check();
        (*p)[cPitch+x]=128;
    }
    std::puts("PASS neutral runs, full luma range, constant fill, colored edges and padded rows");
}
#endif
int main(int argc, char**) {
#if defined(__GNUC__) || defined(__clang__)
    checkNeutralRuns();
#endif
    nx2::guestmem::Arena memory;
    constexpr U y=0x10000, cr=y+0x100, cb=y+0x200;
    assert(memory.Reserve() && memory.Commit(y,4096));
    auto put=[&](U address,U value){
        auto* p=memory.Translate(address,4);
        assert(p);
        for(U i=0;i<4;++i)p[i]=std::uint8_t(value>>(24-i*8));
    };
    U seed=0xa431bb77;
    auto source=[&](U tex,U address,U width,U height,bool tiled,U swizzle){
        put(tex+0x78,tex+0x80);
        U pitch=(width+31)/32;
        U fetch[6]{(U(tiled)<<31)|(pitch<<22),address|2,(width-1)|((height-1)<<13),
                   swizzle<<1,0,1<<9};
        for(U i=0;i<6;++i) put(tex+0x9c+4*i,fetch[i]);
        const auto size=gf::BaseLevelBytes(fetch);
        assert(size && size<=0x200000 && memory.CommitPhysical(address,size));
        auto* p=memory.TranslatePhysical(address,size);
        assert(p);
        for(U i=0;i<size;++i){seed=seed*1664525u+1013904223u;p[i]=std::uint8_t(seed>>24);}
    };
    render::FrameCapture frame{};
    auto reference=[&](){
        render::DrawItem d{},r{},b{};
        d.rect_shader=render::kMovieShader;
        assert(nx2::AttachDiffuse(memory,frame,y,d));
        assert(nx2::AttachDiffuse(memory,frame,cr,r));
        assert(nx2::AttachDiffuse(memory,frame,cb,b));
        assert(nx2::DecodeMovie(d,*r.tex,*b.tex));
        return d.tex;
    };
    auto current=[&](){
        render::DrawItem d{};
        d.rect_shader=render::kMovieShader;
        assert(nx2::DecodeMoviePlanes(memory,frame,y,cr,cb,d));
        assert(d.rect_shader==6 && d.tex && d.tex->format==6);
        assert(!nx2::DecodeMoviePlanes(memory,frame,y,cr,cb,d));
        return d.tex;
    };
    U total=0;
    auto check=[&](U width,U height,U planes,U swizzle=0){
        source(y,0x200000,width,height,planes&1,swizzle);
        source(cr,0x400000,width/2,height/2,planes&2,0x688);
        source(cb,0x600000,width/2,height/2,planes&4,0x800);
        auto expected=reference(), result=current();
        // The same bytes give the same picture back, without a new upload.
        if(width%8==0 && !swizzle)assert(current()==result);
        assert(result->width==width && result->height==height && expected->rgba==result->rgba);
        total+=width*height;
        // Repeated use of the same descriptor must not alter a queued picture.
        auto* raw=memory.TranslatePhysical(0x200000,1);
        *raw^=0xff;
        auto changed=current();
        assert(expected->rgba==result->rgba && result!=changed);
        assert(reference()->rgba==changed->rgba);
        // Any chroma byte counts too.
        auto* tint=memory.TranslatePhysical(0x600000,1);
        *tint^=0xff;
        assert(reference()->rgba==current()->rgba);
        total+=width*height;
    };
    check(8,2,0);
    check(32,6,0,3);   // red swizzle forces the generic conversion
    check(42,24,0);    // non-vector width
    for(U planes=0;planes<8;++planes)check(136,74,planes);
    check(1280,720,7);
    check(1280,720,0);
    render::DrawItem failed{};
    failed.rect_shader=render::kMovieShader;
    assert(!nx2::DecodeMoviePlanes(memory,frame,y,cr,0,failed));
    assert(!nx2::DecodeMoviePlanes(memory,frame,y,cr,0x71234000,failed));
    assert(!nx2::DecodeMoviePlanes(memory,frame,cr,y,cb,failed));
    assert(!failed.tex && render::IsMovie(failed));
    std::printf("PASS %u identical 4:2:0 pixels, stride, tiled, swizzle, edge, fallback and ownership checks\n",total);
    if(argc>1){
        auto benchmark=[](auto fn){
            using Clock=std::chrono::steady_clock;
            double times[17]{};
            for(auto& ms:times){
                nx2::ClearDiffuseCache(); // measure actual conversion on every iteration
                const auto start=Clock::now();
                auto texture=fn();
                ms=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
                assert(texture->rgba.size()==1280u*720);
            }
            std::sort(times,times+17);
            return times[8];
        };
        const auto before=benchmark(reference), after=benchmark(current);
        std::printf("Median 1280x720 plane conversion, 17 runs, %.3f ms before, %.3f ms after\n",before,after);
    }
}
