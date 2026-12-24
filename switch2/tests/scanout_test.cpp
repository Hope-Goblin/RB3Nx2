// SPDX-License-Identifier: GPL-2.0-only
#include "../scanout.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
#ifndef __SWITCH2__
#include <chrono>
#endif

namespace {
using namespace band3::nx2;
using U=std::uint32_t;
constexpr U w=1280,h=720,guard=0x12345678;
constexpr DisplayRect initial{32,18,1216,684};

// Reference path before direct scanout, including the intermediate image.
[[gnu::noinline]] void reference(const U* src,DisplayRect r,U* dst,U pitch,std::vector<U>& temp){
    temp.assign(w*h,0xff000000u);
    for(U y=0;y<r.height;++y){
        auto* line=temp.data()+(r.y+y)*w+r.x;
        const auto* input=src+((2*y+1)*h/(2*r.height))*w;
        for(U x=0;x<r.width;++x)line[x]=input[(2*x+1)*w/(2*r.width)];
    }
    for(U y=0;y<h;++y)std::copy_n(temp.data()+y*w,w,dst+y*pitch);
}
void check(bool ok,int line){
    if(!ok){
        std::fprintf(stderr,"scanout test failed at line %d\n",line);
        std::exit(1);
    }
}
#define CHECK(expr) check((expr),__LINE__)
}

int main(){
    ScanoutHistory history;
    CHECK(!history.advance(initial,true,true)); // first swap always displayed
    CHECK(history.advance(initial,true,true));
    CHECK(!history.advance(initial,true,true)); // never skip twice in a row
    CHECK(!history.advance(initial,true,false)); // new overlay
    CHECK(!history.advance({},true,true)); // output rectangle changed
    CHECK(!history.advance({},false,true)); // clear, movie or status hint
    CHECK(!history.advance({},true,true));
    CHECK(history.advance({},true,true));
    history={};
    CHECK(!history.advance({},true,true));
    ScanoutBlit blit;
    std::vector<U> src(w*h),temp;
    for(U i=0;i<w*h;++i)src[i]=i*2654435761u;
    for(U pitch:{w,w+17}){
        std::vector<U> actual(pitch*h+2,guard),expected(actual);
        for(auto r:{DisplayRect{},initial,DisplayRect{0,36,1216,684},initial,
                    DisplayRect{63,3,1216,699},DisplayRect{0,16,w,703},
                    DisplayRect{1,0,1279,h},DisplayRect{200,124,723,483},
                    DisplayRect{w-1,h-1,1,1},DisplayRect{0,0,1,1},initial}){
            for(auto& pixel:src)pixel+=1;
            std::fill(actual.begin(),actual.end(),guard);
            reference(src.data(),r,expected.data()+1,pitch,temp);
            CHECK(blit.write(src.data(),w,h,r,actual.data()+1,pitch));
            CHECK(actual==expected);
        }
        for(auto r:{DisplayRect{},initial,DisplayRect{1,0,w-1,h},DisplayRect{w-1,h-1,1,1}}){
            for(U div:{2u,1u,2u}){
                std::fill(expected.begin(),expected.end(),guard);
                std::fill(actual.begin(),actual.end(),guard);
                for(U row=0;row<h;++row){
                    auto* dst=expected.data()+1+row*pitch;
                    std::fill_n(dst,w,0xff000000u);
                    if(row<r.y || row>=r.y+r.height)continue;
                    U sy=((row-r.y)*2+1)*(h/div)/(r.height*2);
                    for(U x=0;x<r.width;++x)
                        dst[r.x+x]=src[sy*(w/div)+(x*2+1)*(w/div)/(r.width*2)];
                }
                CHECK(blit.write(src.data(),w/div,h/div,r,actual.data()+1,pitch));
                CHECK(actual==expected);
            }
        }
        CHECK(!blit.write(src.data(),w/2,h/2,initial,actual.data()+1,w/2));
        for(auto r:{DisplayRect{0,0,0,h},DisplayRect{0,0,w,0},DisplayRect{1,0,w,h},
                    DisplayRect{0,1,w,h},DisplayRect{~0u,0,1,1},DisplayRect{0,~0u,1,1},
                    DisplayRect{1,0,~0u,h},DisplayRect{0,1,w,~0u}}){
            CHECK(!blit.write(src.data(),w,h,r,actual.data()+1,pitch));
        }
        CHECK(!blit.write(nullptr,w,h,initial,actual.data()+1,pitch));
        CHECK(!blit.write(src.data(),w,h,initial,nullptr,pitch));
        CHECK(!blit.write(src.data(),w,h,initial,actual.data()+1,w-1));
        CHECK(!blit.write(src.data(),w-1,h,initial,actual.data()+1,pitch));
        CHECK(!blit.write(src.data(),w,h-1,initial,actual.data()+1,pitch));
        CHECK(actual==expected);
    }
    std::puts("Direct scanout matches nearest-neighbor reference, borders and padding");
#ifndef __SWITCH2__
    std::vector<U> oldFrame(w*h),newFrame(w*h);
    auto measure=[&](auto draw){
        using Clock=std::chrono::steady_clock;
        constexpr U count=64;
        const auto start=Clock::now();
        for(U i=0;i<count;++i){
            src[0]=i;
            draw();
        }
        return std::chrono::duration<double,std::milli>(Clock::now()-start).count()/count;
    };
    const auto before=measure([&]{reference(src.data(),initial,oldFrame.data(),w,temp);});
    const auto after=measure([&]{CHECK(blit.write(src.data(),w,h,initial,newFrame.data(),w));});
    CHECK(oldFrame==newFrame);
    std::printf("Host CPU overscan, mean of 64 frames (ms): old %.3f, direct %.3f\n",before,after);
#endif
}
