// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"
#include "src/Render/sync_gpu/sync_cp.h"

namespace band3::nx2 {
// TU5 DxMesh::SetTransforms normally prepares an Xbox vertex shader
// palette. CaptureMesh reads the same live transforms and constructs
// its own palette. Only elide the first one if there are no fur consumers.
// The title evaluates transforms that moved since their last use, in list
// order, on the way. evaluate(transform) does the same. The velocity list
// only feeds a pass this renderer does not have, see dropVelocity.
template<class Evaluate>
inline bool ReadyStageTransforms(guestmem::Arena& arena,uint32_t mesh,bool dropVelocity,Evaluate evaluate) {
    using render::sync_gpu::LoadBE32;
    constexpr uint32_t stride=76;
    auto* m=mesh?arena.Translate(mesh,0x141):nullptr;
    if(!m || (m[0x140] && !dropVelocity))return false;
    const auto mat=LoadBE32(m+0xf8);
    const auto* material=mat?arena.Translate(mat,0x110):nullptr;
    if(!material || LoadBE32(material+0xac) || LoadBE32(material+0x10c))return false;
    const auto* globals=arena.Translate(0x82c76b68,4);
    const auto rnd=globals?LoadBE32(globals):0;
    const auto* state=rnd?arena.Translate(rnd,0x100):nullptr;
    if(!state || LoadBE32(state+0xfc)!=0)return false;
    const auto first=LoadBE32(m+0x114),last=LoadBE32(m+0x118);
    if(last<first || (last-first)%stride || last-first>stride*256)return false;
    if(first==last){
        if(m[0xc0])evaluate(mesh+0x24);
    }else{
        const auto* bones=first?arena.Translate(first,last-first):nullptr;
        if(!bones)return false;
        for(unsigned i=0;i<last-first;i+=stride){
            const auto trans=LoadBE32(bones+i+8);
            const auto* obj=trans?arena.Translate(trans,0x9d):nullptr;
            if(!obj)return false;
        }
        for(unsigned i=0;i<last-first;i+=stride){
            const auto trans=LoadBE32(bones+i+8);
            if(arena.Translate(trans,0x9d)[0x9c])evaluate(trans);
        }
    }
    // Preserve RndShaderMgr::SetMeshInfo (skin count and mesh flag)
    // for all subsequent real material, cull and shader selection.
    const auto* manager=arena.Translate(0x82c76ce0,4);
    const auto mgr=manager?LoadBE32(manager):0;
    auto* info=mgr?arena.Translate(mgr,20):nullptr;
    if(!info)return false;
    render::sync_gpu::StoreBE32(info+16,(last-first)/stride);
    info[12]=m[0x134];
    m[0x140]=0; // the title clears it here as well
    return true;
}
}
