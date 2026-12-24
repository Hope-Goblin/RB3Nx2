// SPDX-License-Identifier: GPL-2.0-only
// The vector products against the title's scalar order, bit for bit, with the
// aliasing its callers use.
#include "../guest/matrix_math.h"
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <random>
using namespace band3::nx2::matrix_math;
namespace {
struct M { float m[4][4]; };
float mul(float a,float b){return float(double(a)*b);}
float add(float a,float b,float c){return float(std::fma(double(a),double(b),double(c)));}
void put(uint8_t* p,const float* v,int n){for(int i=0;i<n;++i){auto w=std::byteswap(std::bit_cast<uint32_t>(v[i]));std::memcpy(p+i*4,&w,4);}}
void get(const uint8_t* p,float* v,int n){for(int i=0;i<n;++i){uint32_t w;std::memcpy(&w,p+i*4,4);v[i]=std::bit_cast<float>(std::byteswap(w));}}
// order lists the row index of each of the three terms.
float sum(const float* v,const M& b,int c,int x,int y,int z){
    return add(v[z],b.m[z][c],add(v[y],b.m[y][c],mul(v[x],b.m[x][c])));
}
void rotateScalar(const M& a,const M& b,M& d,bool alias){
    const M s=a;
    if(!alias){
        const int top[3][3]={{1,2,0},{2,1,0},{1,0,2}},rest[3][3]={{0,1,2},{0,2,1},{1,0,2}};
        for(int r=0;r<3;++r)for(int c=0;c<3;++c){const auto* o=(r?rest:top)[c];d.m[r][c]=sum(s.m[r],b,c,o[0],o[1],o[2]);}
    }else{
        const M t=b;
        for(int r=0;r<3;++r)for(int c=0;c<3;++c)
            d.m[r][c]=r && !c?sum(s.m[r],t,c,1,0,2):sum(s.m[r],t,c,2,1,0);
    }
}
}
int main(){
    std::mt19937 random(7);
    auto number=[&]{
        const auto bits=random();
        const float wide=std::ldexp(float(int32_t(random()))*0x1p-31f,int(bits%24)-12);
        return bits%37==0?0.f:bits%41==0?-0.f:bits%43==0?1.f:wide;
    };
    for(int step=0;step<400000;++step){
        alignas(16) uint8_t memory[3][64],before[3][64];
        M v[3];
        for(auto& m:v)for(auto& r:m.m)for(float& x:r)x=number();
        for(int i=0;i<3;++i)put(memory[i],v[i].m[0],16);
        // Which object each of a, b and d names.
        const int ia=0,ib=step&1,id=(step>>1)%3;
        std::memcpy(before,memory,sizeof(memory));
        M want=v[id];
        const M a=v[ia],b=v[ib];
        if(step%3==0){
            rotate(memory[ia],memory[ib],memory[id]);
            rotateScalar(a,b,want,ib==id);
        }else if(step%3==1){
            transform(memory[ia],memory[ib],memory[id]);
            float t[3];
            for(int c=0;c<3;++c)t[c]=(c?sum(a.m[3],b,c,1,0,2):sum(a.m[3],b,c,2,1,0))+b.m[3][c];
            rotateScalar(a,b,want,ib==id);
            for(int c=0;c<3;++c)want.m[3][c]=t[c];
        }else{
            // The result may replace the transform's own offset.
            const bool offset=step%5==0;
            uint8_t* out=offset?memory[1]+48:memory[2];
            apply(memory[0],memory[1],out);
            float got[3],expect[3];
            const float* p=a.m[0];
            for(int c=0;c<3;++c)expect[c]=(c && !offset?sum(p,v[1],c,1,0,2):sum(p,v[1],c,2,1,0))+v[1].m[3][c];
            get(out,got,3);
            assert(!std::memcmp(got,expect,12));
            assert(!std::memcmp(out+12,(offset?before[1]+48:before[2])+12,4));
            continue;
        }
        M got;get(memory[id],got.m[0],16);
        assert(!std::memcmp(&got,&want,sizeof(M)));
        for(int i=0;i<3;++i)if(i!=id)assert(!std::memcmp(memory[i],before[i],64));
    }
    std::puts("PASS 400000 matrix, transform and point products with every alias and untouched padding");
}
