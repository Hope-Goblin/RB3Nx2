// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"
#include "../image/xex.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace band3::nx2 {

// A read-only snapshot of the constants consumed by StageLight from the
// TU5 NgMat::SetRegularShaderConst path at 0x824a9918. The caller owns the
// native-draw / shader-selection guards. Invalidate on a real setter.
class StageConstants {
    using U = std::uint32_t;
    using B = std::uint8_t;
    using Arena = guestmem::Arena;
    static constexpr U devicePtr=0x82e04cfc, managerPtr=0x82c76ce0;
    U mat_{};
    bool writes5_{};
    float spec_[4]{}, rim_[4]{}, glow_[4]{}, uv_[2][4]{};

    static U word(const B* p) noexcept {
        U x;
        std::memcpy(&x,p,sizeof(x));
        return std::byteswap(x);
    }
    static float number(const B* p) noexcept {return std::bit_cast<float>(word(p));}
    static const B* object(const Arena& arena,U addr,U size) noexcept {
        if(!addr || (addr&3) || addr>UINT32_MAX-(size-1))return nullptr;
        constexpr std::size_t table=image::kImageBase+image::kImageSize;
        constexpr std::size_t end=table+2ull*(image::kCodeSize+65536);
        const auto off=guestmem::Offset(addr);
        if(off<end && off+size>table)return nullptr;
        return arena.Translate(addr,size);
    }
    static const B* indirect(const Arena& arena,U ptr,U size) noexcept {
        const auto* p=object(arena,ptr,4);
        return p?object(arena,word(p),size):nullptr;
    }
    static bool color(const B* p,float (&out)[4],float limit) noexcept {
        for(unsigned i=0;i<4;++i){
            const float v=number(p+4*i);
            if(!std::isfinite(v) || std::abs(v)>limit)return false;
            out[i]=v;
        }
        out[3]=std::max(0.5f,out[3]);
        return true;
    }
    static bool equal(const B* src,const float (&expected)[4]) noexcept {
        for(unsigned i=0;i<4;++i)
            if(word(src+4*i)!=std::bit_cast<U>(expected[i]))return false;
        return true;
    }
public:
    void clear() noexcept {mat_=0;}
    bool matches(U mat) const noexcept {return mat_ && mat==mat_;}
    const float* ps(unsigned reg) const noexcept {
        if(!mat_)return nullptr;
        switch(reg){
            case 2:return spec_;
            case 5:return writes5_?glow_:nullptr;
            case 63:return rim_;
            default:return nullptr;
        }
    }
    const float* vs(unsigned reg) const noexcept {
        return mat_ && (reg==20 || reg==21)?uv_[reg-20]:nullptr;
    }

    // Safe for shadow comparisons before invoking the real setter. Only
    // +0x1b4 is needed for texgen. RefreshState has already baked in both
    // origin and centered translations, but the caller clears dirty bits
    // only AFTER the setter returns.
    bool capture(const Arena& arena,U mat,U setupFlags) noexcept {
        clear();
        const auto* m=object(arena,mat,0x1f4);
        if(!m || m[0x121])return false; // special refraction bindings
        const U mode=word(m+0x44);
        if(mode!=0 && mode!=1 && mode!=4)return false;
        // 0x824a9c*: TU5 scales the specular tuple on this branch.
        if(!(setupFlags&255) && m[0x11d] && word(m+0xf4))return false;
        if(!color(m+0xb4,spec_,4096.f) || !color(m+0x138,rim_,128.f))return false;
        writes5_=m[0x98] || word(m+0xe8);
        if(writes5_){
            glow_[0]=number(m+0xb0);
            glow_[1]=1.f+float(m[0x98]);
            if(!std::isfinite(glow_[0]) || std::abs(glow_[0])>128.f || glow_[1]>4.f)return false;
        }
        // DxShaderMgr::SetVConstant (0x82735cc0) transposes the matrix.
        for(unsigned column=0;column<2;++column)for(unsigned row=0;row<4;++row){
            const float x=number(m+0x1b4+16*row+4*column);
            if(!std::isfinite(x) || std::abs(x)>128.f)return false;
            uv_[column][row]=x;
        }
        mat_=mat;
        return true;
    }

    // Call immediately AFTER the real TU5 setter, before other device
    // work. An unwritten c5 belongs to the prior draw and is not compared.
    bool compare(const Arena& arena) const noexcept {
        if(!mat_)return false;
        const auto* dev=indirect(arena,devicePtr,0x1780+64*16);
        return dev && equal(dev+0x17a0,spec_) && equal(dev+0x1b70,rim_) &&
               (!writes5_ || equal(dev+0x17d0,glow_)) &&
               equal(dev+0x8c0,uv_[0]) && equal(dev+0x8d0,uv_[1]);
    }

    // Additional eligibility check immediately after capture. Restrict to
    // the verified TU5 device-only path on the native renderer. A matching
    // constant snapshot alone says nothing about resource side effects.
    bool canSkip(const Arena& arena) const noexcept {
        const auto* m=object(arena,mat_,0x1f4);
        if(!m || word(m+0x100) || word(m+0x154))return false; // cube or extra color passes
        const auto* mgr=indirect(arena,managerPtr,4);
        const auto* vt=mgr?object(arena,word(mgr),68):nullptr;
        if(!vt || word(vt+24)!=0x82735cc0 || word(vt+36)!=0x82735c68 ||
           word(vt+60)!=0x82736158 || word(vt+64)!=0x82735f00)return false;
        const auto* dev=indirect(arena,devicePtr,0x31b0+16*4);
        // 0x828555b8 can touch the previous resource or enqueue a release.
        if(!dev || word(dev+10908) || word(dev+10912))return false;
        auto stable=[&](U offset,U sampler){
            const U tex=word(m+offset);
            const U bound=word(dev+0x31b0+4*sampler);
            // Only the diffuse slot is explicitly unbound on null.
            if(!tex)return sampler!=0 || bound==0;
            const auto* t=object(arena,tex,0x7c);
            // DxTex::Select may resolve or clear special targets (bit 3).
            if(!t || (word(t+0x48)&8) || !bound || word(t+0x78)!=bound)return false;
            const auto* table=object(arena,word(t),88);
            return table && word(table+84)==0x82733e60 && object(arena,bound,0x34);
        };
        return stable(0x94,0) && stable(0xdc,1) && stable(0xe8,3) && stable(0xf4,2) &&
               stable(0x150,15) && stable(0x16c,14);
    }
};
} // namespace band3::nx2
