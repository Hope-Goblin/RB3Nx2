// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#ifdef __aarch64__
#include <arm_neon.h>
#endif

// The title's three transform products, four lanes at a time. Each lane adds
// its three terms in the order of the TU5 code, so every result has the same
// bits as the scalar translation. Rows are x, y, z and one unused word.
namespace band3::nx2::matrix_math {
using Row=float __attribute__((vector_size(16)));
inline Row load(const uint8_t* p){
    using Bytes=uint8_t __attribute__((vector_size(16)));
    Bytes b;
    std::memcpy(&b,p,16);
    return std::bit_cast<Row>(__builtin_shufflevector(b,b,3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12));
}
// Leaves the fourth word alone, like the title.
inline void store(uint8_t* p,Row v){
    using Bytes=uint8_t __attribute__((vector_size(16)));
    auto b=std::bit_cast<Bytes>(v);
    b=__builtin_shufflevector(b,b,3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12);
    std::memcpy(p,&b,12);
}
inline Row fma(Row a,Row b,Row c){
#ifdef __aarch64__
    return std::bit_cast<Row>(vfmaq_f32(std::bit_cast<float32x4_t>(c),std::bit_cast<float32x4_t>(a),std::bit_cast<float32x4_t>(b)));
#else
    for(int i=0;i<4;++i)c[i]=float(std::fma(double(a[i]),double(b[i]),double(c[i])));
    return c;
#endif
}
// xyz picks from lanes 0 to 2 of a and 4 to 6 of b.
#define NX2_PICK(a,b,x,y,z) __builtin_shufflevector(a,b,x,y,z,z)
struct Terms { Row first,second,third; };
inline Row product(Row a1,Row a2,Row a3,const Terms& t){
    return fma(a3,t.third,fma(a2,t.second,a1*t.first));
}
// d=a*b with three rows of 16 bytes. Rows of d may be a or b themselves.
inline void rotate(const uint8_t* a,const uint8_t* b,uint8_t* d){
    const Row b0=load(b),b1=load(b+16),b2=load(b+32);
    const Row r0=load(a),r1=load(a+16),r2=load(a+32);
    if(b!=d){
        const Terms top{NX2_PICK(b1,b2,0,5,2),NX2_PICK(NX2_PICK(b2,b1,0,5,5),b0,0,1,6),NX2_PICK(b0,b2,0,1,6)};
        const Terms rest{NX2_PICK(b0,b1,0,1,6),NX2_PICK(NX2_PICK(b1,b2,0,5,5),b0,0,1,6),NX2_PICK(b2,b1,0,5,2)};
        store(d,product(NX2_PICK(r0,r0,1,2,1),NX2_PICK(r0,r0,2,1,0),NX2_PICK(r0,r0,0,0,2),top));
        store(d+16,product(NX2_PICK(r1,r1,0,0,1),NX2_PICK(r1,r1,1,2,0),NX2_PICK(r1,r1,2,1,2),rest));
        store(d+32,product(NX2_PICK(r2,r2,0,0,1),NX2_PICK(r2,r2,1,2,0),NX2_PICK(r2,r2,2,1,2),rest));
    }else{
        const Row o0=product(NX2_PICK(r0,r0,2,2,2),NX2_PICK(r0,r0,1,1,1),NX2_PICK(r0,r0,0,0,0),{b2,b1,b0});
        const Terms t{NX2_PICK(b1,b2,0,5,6),NX2_PICK(b0,b1,0,5,6),NX2_PICK(b2,b0,0,5,6)};
        const Row o1=product(NX2_PICK(r1,r1,1,2,2),NX2_PICK(r1,r1,0,1,1),NX2_PICK(r1,r1,2,0,0),t);
        const Row o2=product(NX2_PICK(r2,r2,1,2,2),NX2_PICK(r2,r2,0,1,1),NX2_PICK(r2,r2,2,0,0),t);
        store(d,o0);store(d+16,o1);store(d+32,o2);
    }
}
// d=v*b+offset, the point order of a full transform product.
inline Row point(Row v,Row b0,Row b1,Row b2,Row offset){
    const Terms t{NX2_PICK(b2,b1,0,5,6),NX2_PICK(b1,b0,0,5,6),NX2_PICK(b0,b2,0,5,6)};
    return offset+product(NX2_PICK(v,v,2,1,1),NX2_PICK(v,v,1,0,0),NX2_PICK(v,v,0,2,2),t);
}
// d=a*b with four rows.
inline void transform(const uint8_t* a,const uint8_t* b,uint8_t* d){
    store(d+48,point(load(a+48),load(b),load(b+16),load(b+32),load(b+48)));
    rotate(a,b,d);
}
// A single point through a transform. The title has a second order for a
// result that replaces the offset.
inline void apply(const uint8_t* v,const uint8_t* b,uint8_t* d){
    const Row p=load(v),b0=load(b),b1=load(b+16),b2=load(b+32),offset=load(b+48);
    store(d,d!=b+48?point(p,b0,b1,b2,offset):
        offset+product(NX2_PICK(p,p,2,2,2),NX2_PICK(p,p,1,1,1),NX2_PICK(p,p,0,0,0),{b2,b1,b0}));
}
} // namespace band3::nx2::matrix_math
