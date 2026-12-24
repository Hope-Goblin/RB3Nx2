// SPDX-License-Identifier: GPL-2.0-only
// Packed and mutable DxMesh draws, following src/Render/scene_capture.cpp.
// Back-buffer colour and outfit patches. No frame borrows guest data.
#include <map>
#include <string>
#include <cstdio>
#include "draw_mesh.h"
#include "draw_rect.h"
#include "capture_equal.h"
#include "../guestmem/arena.h"
#include "../image/xex.h"
#include "src/Render/guest_formats.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <list>
#include <memory>
#include <new>
#include <unordered_map>
#include <utility>
#include <vector>

namespace band3::nx2 {
namespace {
using U=std::uint32_t;
using B=std::uint8_t;
using guestmem::Arena;
using render::DrawItem;
using render::FrameCapture;
using render::Mat4;
namespace fmt=render::guest_format;
using fmt::Be32;
using fmt::BeF32;

constexpr U kTheRnd=0x82c76b68,kDevice=0x82e04cfc;
constexpr U kBoneSize=0x4c,kMaxBones=256;
constexpr U kMaxDraws=4096,kMaxFaces=1u<<18;

const B* read(Arena& a,U addr,std::size_t n,U alignment=4){
    if(!addr || (addr&(alignment-1)))return nullptr;
    // Never interpret the host dispatch table as a title object. Compare
    // folded addresses so the image's second view is rejected too.
    constexpr std::size_t table=image::kImageBase+image::kImageSize;
    constexpr std::size_t end=table+2ull*(image::kCodeSize+65536);
    const auto off=guestmem::Offset(addr);
    if(off<end && off+n>table)return nullptr;
    return a.Translate(addr,n);
}
const B* gpu(Arena& a,U addr,U n){
    if(!addr || (addr&1))return nullptr;
    if(addr>=0xa0000000)return a.Translate(addr,n);
    return addr<guestmem::kPhysicalBytes?a.TranslatePhysical(addr,n):nullptr;
}
#if (defined(__GNUC__) || defined(__clang__)) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define BAND3_VECTOR_MESH 1
using Bytes=B __attribute__((vector_size(16)));
using Words=U __attribute__((vector_size(16)));
using Row=float __attribute__((vector_size(16)));
using Mask=decltype(Words{}>Words{});
inline Words read4(const B* p){
    Bytes bytes;
    std::memcpy(&bytes,p,16);
    bytes=__builtin_shufflevector(bytes,bytes,3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12);
    return std::bit_cast<Words>(bytes);
}
inline bool any(Mask invalid){
#if defined(__aarch64__) && defined(__ARM_NEON)
    return vmaxvq_u32(std::bit_cast<Words>(invalid))!=0;
#else
    return invalid[0]|invalid[1]|invalid[2]|invalid[3];
#endif
}
inline Mask decodeMatrix(const B* p,Mat4& m,bool affine){
    // All callers validate a full 64-byte matrix. Byte-swap an unaligned
    // row at once and ignore the affine padding before checking magnitudes.
    // IEEE-754 magnitudes above the limit include both infinities and NaNs.
    Mask invalid{};
    for(U i=0;i<4;++i){
        Words row=read4(p+i*16);
        if(affine)row[3]=std::bit_cast<U>(float(i==3));
        invalid|=(row&0x7fffffffu)>std::bit_cast<U>(1.e9f);
        std::memcpy(m.m[i],&row,16);
    }
    return invalid;
}
#endif
bool matrix(const B* p,Mat4& m,bool affine){
#ifdef BAND3_VECTOR_MESH
    return !any(decodeMatrix(p,m,affine));
#else
    for(U i=0;i<4;++i)for(U j=0;j<4;++j){
        float v=affine && j==3?float(i==3):BeF32(p+i*16+j*4);
        if(!std::isfinite(v) || std::abs(v)>1.e9f)return false;
        m.m[i][j]=v;
    }
    return true;
#endif
}
bool bones(Arena& a,const B* mesh,DrawItem& d){
    const U begin=Be32(mesh+0x114),end=Be32(mesh+0x118);
    if(begin==end)return true;
    if(end<begin || (end-begin)%kBoneSize || end-begin>kMaxBones*kBoneSize)return false;
    const auto* src=read(a,begin,end-begin);
    if(!src)return false;
    d.bones.resize((end-begin)/kBoneSize);
    for(auto& b:d.bones){
        const U trans=Be32(src+8);
        if(trans){
            const auto* obj=read(a,trans,0x9c);
            if(!obj)return false;
            Mat4 offset,world;
#ifdef BAND3_VECTOR_MESH
            // Reduce one mask for both validated transforms.
            if(any(decodeMatrix(src+12,offset,true)|decodeMatrix(obj+0x5c,world,true)))return false;
            // Work across columns, retaining the scalar accumulation
            // order for every component of the live palette.
            Row rows[4];
            std::memcpy(rows,world.m,sizeof(rows));
            for(int i=0;i<4;++i){
                Row sum{};
                for(int k=0;k<4;++k)sum+=rows[k]*offset.m[i][k];
                std::memcpy(b.m[i],&sum,sizeof(sum));
            }
#else
            if(!matrix(src+12,offset,true) || !matrix(obj+0x5c,world,true))return false;
            b={};
            for(int i=0;i<4;++i)for(int j=0;j<4;++j)for(int k=0;k<4;++k)
                b.m[i][j]+=offset.m[i][k]*world.m[k][j];
#endif
        }else{
            b={};
            for(int i=0;i<4;++i)b.m[i][i]=1;
        }
        src+=kBoneSize;
    }
    return true;
}
bool space(const FrameCapture& f,U verts,U indices,std::size_t bones){
    return FitsMeshBudget(f,verts*sizeof(render::Vertex)+indices*sizeof(std::uint16_t)+
                            bones*sizeof(Mat4));
}
// A character's transforms and bone palette change on every draw, while
// the packed vertices and indices usually stay unchanged. The addresses
// are just a lookup hint. Recheck the mappings and compare all source
// bytes before sharing geometry, including the last index and weights.
constexpr std::size_t kPackedEntries=512;
using Key=std::uint64_t;
struct PackedSnapshot {
    Key key;
    std::size_t bytes;
    U requiredBones;
    std::unique_ptr<B[]> source;
    std::shared_ptr<const render::Geometry> geometry;
    U matches=0,sampledFrame=0;
};
// The title rewrites labels and other small meshes in place, but fills a large
// skinned mesh once when it loads. Eight identical draws prove that. After
// them read blocks spread over the buffer, and all of it at every eighth draw.
// Large parts of a venue get the same after a second without a change. One
// look per picture is enough for a mesh that several passes draw.
bool unchanged(PackedSnapshot& snap,const B* vertices,U vertexBytes,const B* triangles,U indexBytes,bool skinned){
    const auto* old=snap.source.get();
    const bool settled=vertexBytes>=16384 && snap.matches>=(skinned?8u:64u);
    const U frame=settled && expandedCaptureCaches?CaptureSerial():0;
    if(frame && snap.sampledFrame==frame)return true;
    const bool sampled=settled && (snap.matches&7);
    const bool same=sampled?CaptureSampleEqual(vertices,old,vertexBytes,snap.matches):
        CaptureBytesEqual(vertices,old,vertexBytes) && CaptureBytesEqual(triangles,old+vertexBytes,indexBytes);
    if(same){++snap.matches;snap.sampledFrame=frame;}
    return same;
}
using Snapshots=std::list<PackedSnapshot>;
Snapshots recent;
std::unordered_map<Key,Snapshots::iterator> lookup;
PackedMeshCacheStats packed;
unsigned pressureMisses=0;
// Frequently rewritten text buffers should not evict static glyphs or
// allocate a fresh raw snapshot on every draw. Throttle admission only,
// never use this hint to validate a hit.
std::array<B,128> mutableCooldown{};

void evict(Snapshots::iterator it){
    packed.bytes-=it->bytes;
    lookup.erase(it->key);
    recent.erase(it);
}
void remember(Key key,const B* vertices,const B* triangles,U requiredBones,
              const std::shared_ptr<const render::Geometry>& geometry,
              U stride=fmt::kPackedVertSize) try {
    const auto vb=geometry->verts.size()*stride,ib=geometry->indices.size()*2;
    const auto bytes=vb+ib+geometry->verts.capacity()*sizeof(render::Vertex)+
                     geometry->indices.capacity()*sizeof(std::uint16_t);
    // A repeating draw order just over budget otherwise evicts the next
    // mesh at every miss. Admit one in eight eviction candidates to let
    // live meshes return to the front, while still adapting to scene cuts.
    const std::size_t kPackedBudget=(expandedCaptureCaches?64u:12u)<<20;
    if(bytes>kPackedBudget/2)return;
    if((recent.size()>=kPackedEntries || packed.bytes>kPackedBudget-bytes) &&
       (++pressureMisses%8)!=0)return;
    while(recent.size()>=kPackedEntries || packed.bytes>kPackedBudget-bytes)
        evict(std::prev(recent.end()));
    auto raw=std::make_unique_for_overwrite<B[]>(vb+ib);
    std::memcpy(raw.get(),vertices,vb);
    std::memcpy(raw.get()+vb,triangles,ib);
    recent.push_front({key,bytes,requiredBones,std::move(raw),geometry});
    try{
        if(!lookup.emplace(key,recent.begin()).second){recent.pop_front();return;}
        packed.bytes+=bytes;
    }catch(const std::bad_alloc&){
        recent.pop_front();
    }
}catch(const std::bad_alloc&){/* Caching is optional. The draw is already valid. */}

#ifdef BAND3_VECTOR_MESH
// Decode the exact Xbox packed format, including subnormal UVs. A
// normalized half has the same significand bits after the exponent bias
// changes. For exponent 31 keep the standard decoder's nonfinite result.
inline float unpackHalf(U h){
    const U magnitude=h&0x7fffu;
    if(magnitude>=0x7c00)return fmt::HalfToFloat(std::uint16_t(h));
    if(magnitude<0x400){
        const float value=float(magnitude)*0x1p-24f;
        return h&0x8000u?-value:value;
    }
    constexpr U biasDelta=(127u-15u)<<10;
    return std::bit_cast<float>(((h&0x8000u)<<16)|((magnitude+biasDelta)<<13));
}
// Keep this lane-wise implementation byte-identical to fmt::DecodePacked.
inline render::Vertex unpackVertex(const B* p){
    render::Vertex v;
    const auto position=read4(p);
    std::memcpy(v.pos,&position,sizeof(v.pos));
    const U argb=position[3];
    v.color=(argb&0xff00ff00u)|((argb>>16)&0xffu)|((argb&0xffu)<<16);
    const U uv=Be32(p+16);
    v.uv[0]=unpackHalf(uv>>16);v.uv[1]=unpackHalf(uv);
    // Signed normal and tangent components share the same divisor.
    auto snorm=[](U bits){
        const Mask s{int(bits&1023u),int((bits>>10)&1023u),int((bits>>20)&1023u),0};
        Row n=__builtin_convertvector((s^512)-512,Row)/511.f;
        return n < -1.f ? Row{-1.f,-1.f,-1.f,-1.f} : n;
    };
    const U t=Be32(p+24),w=Be32(p+28);
    const auto nrm=snorm(Be32(p+20)),tan=snorm(t);
    std::memcpy(v.nrm,&nrm,sizeof(v.nrm));
    std::memcpy(v.tan,&tan,sizeof(v.tan));
    v.tan[3]=fmt::Snorm(t>>30,2);
    const Mask weights{int(w&1023u),int((w>>10)&1023u),int((w>>20)&1023u),0};
    const auto decoded=__builtin_convertvector(weights,Row)/1023.f;
    std::memcpy(v.weight,&decoded,sizeof(v.weight));
    v.weight[3]=std::max(0.f,1.f-(v.weight[0]+v.weight[1]+v.weight[2]));
    const U bi=Be32(p+32);
    std::memcpy(v.bone,&bi,4);
    return v;
}
#else
inline render::Vertex unpackVertex(const B* p){return fmt::DecodePacked(p);}
#endif

// Both packed and mutable meshes store a contiguous big-endian u16
// triangle list. Unaligned starts and partial final vectors are allowed.
bool unpackIndices(const B* src,U count,std::vector<std::uint16_t>& out){
    std::size_t i=0;
#ifdef BAND3_VECTOR_MESH
    using Indices=std::uint16_t __attribute__((vector_size(16)));
    decltype(Indices{}>Indices{}) bad{};
    const auto limit=std::uint16_t(count-1);
    for(;i+8<=out.size();i+=8){
        Bytes b;
        std::memcpy(&b,src+i*2,16);
        b=__builtin_shufflevector(b,b,1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14);
        bad|=std::bit_cast<Indices>(b)>limit;
        std::memcpy(out.data()+i,&b,16);
    }
    if(any(std::bit_cast<Mask>(bad)))return false;
#endif
    for(;i<out.size();++i){
        auto idx=fmt::Be16(src+i*2);
        if(idx>=count)return false;
        out[i]=idx;
    }
    return true;
}

bool validVertex(const render::Vertex& v){
    for(float x:v.pos)if(!std::isfinite(x) || std::abs(x)>1.e9f)return false;
    for(float x:v.uv)if(!std::isfinite(x))return false;
    return true;
}
bool packedGeometry(Arena& a,const FrameCapture& f,const B* g,DrawItem& d){
    const U faces=Be32(g+0x160);
    if(!faces || faces>kMaxFaces)return false;
    const auto* vb=read(a,Be32(g+0x164),0x20);
    const auto* ib=read(a,Be32(g+0x16c),0x20);
    if(!vb || !ib)return false;
    const U fetch=Be32(vb+0x18);
    if((fetch&3)!=3)return false; // Xenos kVertex fetch
    U bytes=Be32(vb+0x1c)&0x03fffffcu;
    if(U declared=Be32(g+0x168))bytes=std::min(bytes,declared);
    const U n=bytes/fmt::kPackedVertSize,indices=faces*3;
    if(n<3 || n>65536 || Be32(ib+0x1c)<indices*2)
        return false;
    const U vbBytes=n*fmt::kPackedVertSize,ibBytes=indices*2;
    const U vertexBase=fetch&~3u,indexBase=Be32(ib+0x18);
    const auto* vertices=gpu(a,vertexBase,vbBytes);
    const auto* triangles=gpu(a,indexBase,ibBytes);
    if(!vertices || !triangles)return false;
    const Key key=(Key(vertexBase)<<32)|indexBase;
    if(auto found=lookup.find(key);found!=lookup.end()){
        const auto it=found->second;
        if(it->geometry->verts.size()==n && it->geometry->indices.size()==indices &&
           unchanged(*it,vertices,vbBytes,triangles,ibBytes,!d.bones.empty())){
            if(!d.bones.empty() && it->requiredBones>d.bones.size())return false;
            if(!FitsSharedMeshBudget(f,*it->geometry,d.bones.size()*sizeof(Mat4)))return false;
            recent.splice(recent.begin(),recent,it);
            ++packed.hits;
            d.geom=it->geometry;
            return true;
        }
        evict(it);
    }
    if(!space(f,n,indices,d.bones.size()))return false;
    ++packed.misses;
    auto result=std::make_shared<render::Geometry>();
    // Desktop DecodeGeometryBytes may drop invalid triangles. This path
    // rejects any dropped index, so size the output once instead of doing
    // an insertion per triangle. Validate vertices as they are decoded.
    result->indices.resize(indices);
    if(!unpackIndices(triangles,n,result->indices))return false;
    result->verts.reserve(n);
    result->tangents=true;
    U requiredBones=0;
    for(U i=0;i<n;++i){
        const auto v=unpackVertex(vertices+i*fmt::kPackedVertSize);
        if(!validVertex(v))return false;
        for(int j=0;j<4;++j)if(v.weight[j]>0)
            requiredBones=std::max(requiredBones,U(v.bone[j])+1);
        result->verts.push_back(v);
    }
    if(!d.bones.empty() && requiredBones>d.bones.size())return false;
    d.geom=std::move(result);
    remember(key,vertices,triangles,requiredBones,d.geom);
    return true;
}
// Some labels (including Deluxe's first-run dialog) submit a mutable
// RndMesh with CPU vectors and no packed DxMesh buffers. Snapshot the
// current glyphs while the guest owns them. Text often persists across
// many frames. Reuse it only after comparing both complete mapped ranges.
bool mutableGeometry(Arena& a,const FrameCapture& f,const B* g,DrawItem& d){
    constexpr U stride=0x60;
    if(!Be32(g+0x124))return false;
    const U count=Be32(g+0xdc),begin=Be32(g+0xe4),end=Be32(g+0xe8);
    if(count<3 || count>65536 || end<=begin || (end-begin)%6 || end-begin>kMaxFaces*6)
        return false;
    const U indices=(end-begin)/2;
    if(!space(f,count,indices,d.bones.size()))return false;
    const U base=Be32(g+0xd8);
    const auto* src=read(a,base,count*stride);
    const auto* faces=read(a,begin,end-begin,2);
    if(!src || !faces)return false;
    const auto* const raw=src;
    // Packed index bases are always even, leaving a separate key space
    // for CPU vertices without a second cache or a second memory budget.
    const Key key=(Key(base)<<32)|begin|1;
    bool cache=expandedCaptureCaches && count>=12 && count<=4096 && indices<=24576;
    if(cache){
        auto& delay=mutableCooldown[((base>>4)^(begin>>2))%mutableCooldown.size()];
        if(auto found=lookup.find(key);found!=lookup.end()){
            const auto it=found->second;
            if(it->geometry->verts.size()==count && it->geometry->indices.size()==indices &&
               CaptureBytesEqual(src,it->source.get(),count*stride) &&
               CaptureBytesEqual(faces,it->source.get()+count*stride,end-begin)){
                if(!d.bones.empty() && it->requiredBones>d.bones.size())return false;
                recent.splice(recent.begin(),recent,it);
                ++packed.hits;
                // Consecutive independent CPU draws must keep their own
                // budget charge even when a multimesh followed them.
                if(!f.draws.empty() && f.draws.back().geom==it->geometry)
                    d.geom=std::make_shared<render::Geometry>(*it->geometry);
                else d.geom=it->geometry;
                return true;
            }
            evict(it);
            delay=24;
        }
        ++packed.misses;
        if(delay){--delay;cache=false;}
    }
    auto result=std::make_shared<render::Geometry>();
    result->indices.resize(indices);
    if(!unpackIndices(faces,count,result->indices))return false;
    result->verts.resize(count);
    result->tangents=true;
#ifdef BAND3_VECTOR_MESH
    // RndMesh fields are big-endian four-word groups. Validate lanes
    // together, ignoring the unused position, normal and UV padding.
    // The final half of the UV group stores four 16-bit bone indices.
    Words needed{};
    for(auto& v:result->verts){
        Words pos=read4(src),nrm=read4(src+0x10);
        const Words weights=read4(src+0x20),color=read4(src+0x30);
        Words uv=read4(src+0x40);
        const Words tan=read4(src+0x50);
        const auto halves=std::bit_cast<Bytes>(uv);
        pos[3]=nrm[3]=uv[2]=uv[3]=0;
        constexpr U absMask=0x7fffffffu,inf=0x7f800000u;
        auto invalid=(pos&absMask)>std::bit_cast<U>(1.e9f);
        invalid|=(nrm&absMask)>=inf;
        invalid|=(weights&absMask)>=inf;
        invalid|=(color&absMask)>=inf;
        invalid|=(uv&absMask)>=inf;
        invalid|=(tan&absMask)>=inf;
        if(any(invalid))return false;
        std::memcpy(v.pos,&pos,sizeof(v.pos));
        std::memcpy(v.nrm,&nrm,sizeof(v.nrm));
        std::memcpy(v.weight,&weights,sizeof(v.weight));
        std::memcpy(v.uv,&uv,sizeof(v.uv));
        std::memcpy(v.tan,&tan,sizeof(v.tan));
        const float w=v.tan[3];
        v.tan[3]=w>=0.5f?1.f:w<=-0.5f?-1.f:std::copysign(0.f,w);
        auto c=std::bit_cast<Row>(color);
        c=c>0.f?c:Row{};
        c=c<1.f?c:Row{1.f,1.f,1.f,1.f};
        const auto converted=__builtin_convertvector(c*255.f+0.5f,Mask);
        const auto rgba=std::bit_cast<Bytes>(converted);
        // Each 32-bit word has been byte reversed, so bone lows within
        // the last two words are bytes 10, 8, 14 and 12 respectively.
        const auto channels=__builtin_shufflevector(rgba,halves,0,4,8,12,26,24,30,28);
        std::memcpy(&v.color,&channels,4);
        std::memcpy(v.bone,reinterpret_cast<const B*>(&channels)+4,4);
        if(cache || !d.bones.empty()){
            const auto cells=__builtin_shufflevector(halves,Bytes{},
                10,11,16,16,8,9,16,16,14,15,16,16,12,13,16,16);
            auto required=std::bit_cast<Words>(cells)+1u;
            required&=std::bit_cast<Words>(std::bit_cast<Row>(weights)>0.f);
            needed=required>needed?required:needed;
        }
        src+=stride;
    }
    const U requiredBones=std::max({needed[0],needed[1],needed[2],needed[3]});
    if(!d.bones.empty() && requiredBones>d.bones.size())return false;
    d.geom=std::move(result);
    if(cache)remember(key,raw,faces,requiredBones,d.geom,stride);
#else
    for(auto& v:result->verts){
        for(U i=0;i<3;++i){
            v.pos[i]=BeF32(src+4*i);
            v.nrm[i]=BeF32(src+0x10+4*i);
            if(!std::isfinite(v.nrm[i]))return false;
        }
        v.color=0;
        for(U i=0;i<4;++i){
            v.weight[i]=BeF32(src+0x20+4*i);
            const auto bone=fmt::Be16(src+0x48+2*i);
            if(!std::isfinite(v.weight[i]) || (!d.bones.empty() && v.weight[i]>0 && bone>=d.bones.size()))
                return false;
            v.bone[i]=B(bone);
            const float c=BeF32(src+0x30+4*i);
            v.tan[i]=BeF32(src+0x50+4*i);
            if(!std::isfinite(c) || !std::isfinite(v.tan[i]))return false;
            v.color|=U(std::clamp(c,0.f,1.f)*255.f+0.5f)<<(8*i);
        }
        v.tan[3]=std::clamp(std::round(v.tan[3]),-1.f,1.f);
        v.uv[0]=BeF32(src+0x40);
        v.uv[1]=BeF32(src+0x44);
        if(!validVertex(v))return false;
        src+=stride;
    }
    d.geom=std::move(result);
    if(cache){
        // Keep the full 16-bit indices for validating future palettes.
        // Leave this extra work outside the changing-geometry hot loop.
        U requiredBones=0;
        auto* p=raw;
        for(const auto& v:d.geom->verts){
            for(U i=0;i<4;++i)if(v.weight[i]>0)
                requiredBones=std::max(requiredBones,U(fmt::Be16(p+0x48+i*2))+1);
            p+=stride;
        }
        remember(key,raw,faces,requiredBones,d.geom,stride);
    }
#endif
    return true;
}
bool geometry(Arena& a,const FrameCapture& f,const B* mesh,U address,DrawItem& d,bool& cpu){
    const U owner=Be32(mesh+0x110);
    const auto* g=read(a,owner?owner:address,0x170);
    if(!g)return false;
    cpu=!Be32(g+0x160) || !Be32(g+0x164) || !Be32(g+0x16c);
    return cpu?mutableGeometry(a,f,g,d):packedGeometry(a,f,g,d);
}
// The colour an unlit material reaches the screen with. The title multiplies
// c0 (premultiplied by its alpha for blend 7), the ambient colour of the
// current environment in c1, and the intensify factor. Panels fade whole
// groups through the ambient alpha, and glows fade through the premultiply.
bool tint(Arena& a,const B* material,int blend,float (&color)[4]){
    float c[4],ambient[4]{1.f,1.f,1.f,1.f};
    for(U i=0;i<4;++i)c[i]=BeF32(material+0x2c+i*4);
    if(blend==7)for(U i=0;i<3;++i)c[i]*=c[3];
    if(material[0x99]){
        const auto* slot=read(a,0x82cc0280,4); // RndEnviron::sCurrent
        const U current=slot?Be32(slot):0;
        const auto* env=current?read(a,current,0x1c4):nullptr;
        const auto* owner=env?read(a,Be32(env+124),0x74):nullptr;
        if(owner){
            // Lights add to the ambient colour. This path draws lit HUD
            // materials unshaded, so leave their brightness alone.
            const bool lights=Be32(env+436) || Be32(env+440);
            for(U i=lights?3:0;i<4;++i)ambient[i]=BeF32(owner+100+i*4);
        }
    }
    const float intensity=1.f+material[0x98];
    for(U i=0;i<4;++i){
        color[i]=c[i]*ambient[i]*intensity;
        if(!std::isfinite(color[i]))return false;
    }
    return true;
}
// The emissive map adds rgb * multiplier to a surface after its lighting:
// neon, lamps, screens and the light under a held fret. RndMat keeps the map
// at +0xe8 and the multiplier NgMat uploads in c5.x at +0xb0.
struct Glow{U map{};float strength{};};
Glow glowOf(const B* material){
    Glow g{Be32(material+0xe8),BeF32(material+0xb0)};
    if(!(g.strength>0 && g.strength<=64))g.map=0;
    return g;
}
bool prototype(Arena& a,FrameCapture& f,U mesh,U mat,U camera,bool instanced,DrawItem& d,bool& cpu,bool fur=false){
    if(f.draws.size()>=kMaxDraws)return false;
    const auto* m=read(a,mesh,0x11c);
    if(!m)return false;
    d.mesh=mesh;
    d.cam=camera;
    if(&f==PendingDiffuseTarget())d.target=f.passes.front().tex_obj;
    if(const auto* ptr=read(a,kTheRnd,4);ptr && Be32(ptr)){
        const auto* rnd=read(a,Be32(ptr),0x100);
        if(!rnd)return false;
        const U mode=Be32(rnd+0xfc);
        if(mode!=render::kDrawModeNormal && mode!=7)return false;
        d.draw_mode=std::uint8_t(mode);
        if(!mat)mat=Be32(rnd+0x94);
    }
    const auto* material=read(a,mat,0x110);
    if(!material || (Be32(material+0x10c) && !fur))return false; // fur is a separate pass
    if(camera){
        const auto* cam=read(a,camera,0x32c);
        if(!cam || Be32(cam+0x2e4)!=d.target || !matrix(cam+0x2ec,d.view_proj,false))return false;
    }else for(int i=0;i<4;++i)d.view_proj.m[i][i]=1;
    if(!instanced && !matrix(m+0x80,d.world,true))return false;
    d.blend=int(Be32(material+0x28));
    if(!tint(a,material,d.blend,d.color))return false;
    d.z_mode=int(Be32(material+0x3c));
    d.prelit=material[0x9a]!=0;
    d.alpha_cut=material[0x9b]!=0;
    d.alpha_threshold=int(Be32(material+0xa0));
    if(d.z_mode<0 || d.z_mode>4 || d.blend<0 || d.blend>7)return false;
    if(const auto* ptr=read(a,kDevice,4);ptr && Be32(ptr)){
        const auto* dev=read(a,Be32(ptr),0x294c);
        if(!dev)return false;
        d.cull=std::uint8_t(Be32(dev+0x2948)&
            (render::kCullFront|render::kCullBack|render::kCullFrontIsCw));
    }
    if(!instanced && !bones(a,m,d))return false;
    return geometry(a,f,m,mesh,d,cpu) && AttachDiffuse(a,f,Be32(material+0x94),d);
}
} // namespace

PackedMeshCacheStats GetPackedMeshCacheStats() noexcept {
    auto stats=packed;
    stats.entries=recent.size();
    return stats;
}
void ClearPackedMeshCache() noexcept {
    lookup.clear();
    recent.clear();
    packed={};
    pressureMisses=0;
    mutableCooldown.fill(0);
}

std::size_t CaptureGlow(Arena& a,FrameCapture& f,U mat,std::size_t first) try {
    const auto count=f.draws.size()-std::min(first,f.draws.size());
    if(!mat || !count)return 0;
    const auto* material=read(a,mat,0x110);
    if(!material)return 0;
    const auto glow=glowOf(material);
    if(!glow.map)return 0;
    const auto& base=f.draws[first];
    // Surfaces that multiply or subtract what is behind them have no use for
    // an added light. A black additive one without a picture, such as a held
    // fret, is nothing but its glow, so the glow takes its place.
    const bool faded=base.blend==3 || base.blend==4 || base.blend==7;
    if(base.blend!=1 && base.blend!=2 && !faded)return 0;
    const bool alone=base.blend==2 && !base.tex && !base.color[0] && !base.color[1] && !base.color[2];
    if(!alone && f.draws.size()+count>kMaxDraws)return 0;
    DrawItem d=base;
    d.tex.reset();d.shade=-1;d.prelit=false;d.alpha_cut=false;
    // Blended surfaces fade their glow with them.
    const float fade=faded?std::clamp(BeF32(material+0x38),0.f,1.f):1.f;
    for(int i=0;i<3;++i)d.color[i]=glow.strength*fade;
    d.color[3]=1;
    if(!(d.color[0]>0))return 0;
    d.blend=2;
    // Same depth as the surface it belongs to, without writing it again.
    d.z_mode=base.z_mode==1 || base.z_mode==2 || base.z_mode==4?2:0;
    if(!AttachDiffuse(a,f,glow.map,d) || !d.tex)return 0;
    // The instances of a batch share everything but their place.
    for(std::size_t i=0;i<count;++i){
        const auto world=f.draws[first+i].world;
        auto& item=alone?f.draws[first+i]=d:f.draws.emplace_back(d);
        item.world=world;
    }
    ++f.textured;
    return count;
}catch(const std::bad_alloc&){return 0;}
bool CaptureMesh(Arena& a,FrameCapture& f,U mesh,U mat,U camera,bool fur) try {
    DrawItem d{};
    bool cpu=false;
    if(!prototype(a,f,mesh,mat,camera,false,d,cpu,fur))return false;
    f.draws.push_back(std::move(d));
    if(cpu)++f.mutable_meshes;
    if(f.draws.back().tex)++f.textured;
    return true;
}catch(const std::bad_alloc&){return false;}

bool CaptureMultiMesh(Arena& a,FrameCapture& f,U multimesh,U mat,U camera) try {
    // RndMultiMesh holds an ObjPtr<RndMesh> at +0x24 and an STLport
    // list whose inline sentinel has next and previous guest pointers.
    if(multimesh>UINT32_MAX-0x37)return false;
    const auto* object=read(a,multimesh,0x38);
    if(!object || !Be32(object+0x2c))return false;
    const U mesh=Be32(object+0x2c),head=multimesh+0x30;
    U previous=head;
    // Keep common instance lists on the stack. A larger list allocates
    // only its overflow and still validates fully before submission.
    std::array<Mat4,16> local;
    std::vector<Mat4> extra;
    std::size_t count=0;
    for(U node=Be32(object+0x30);node!=head;){
        // Validate the full list before submitting anything. Backlinks
        // reject cycles and the frame cap also bounds malformed chains.
        if(f.draws.size()+count>=kMaxDraws)return false;
        const auto* p=read(a,node,8+0x40);
        if(!p || Be32(p+4)!=previous)return false;
        auto& world=count<local.size()?local[count]:extra.emplace_back();
        if(!matrix(p+8,world,true))return false;
        ++count;
        previous=node;
        node=Be32(p);
    }
    if(previous!=Be32(object+0x34))return false;
    if(!count)return true;
    DrawItem proto{};
    bool cpu=false;
    if(!prototype(a,f,mesh,mat,camera,true,proto,cpu))return false;
    // Rigid draws have no bone palette. One fill insertion copies only
    // the shared handles plus the draw state and grows the frame once.
    const auto start=f.draws.size();
    f.draws.insert(f.draws.end(),count,proto);
    for(std::size_t i=0;i<count;++i)f.draws[start+i].world=i<local.size()?local[i]:extra[i-local.size()];
    f.multimesh_instances+=U(count);
    if(cpu)++f.mutable_meshes;
    if(proto.tex)++f.textured;
    return true;
}catch(const std::bad_alloc&){return false;}
} // namespace band3::nx2
