// SPDX-License-Identifier: GPL-2.0-only
// Link with guest/title_hooks.cpp. These are the register-preserving
// branches used without GoCentral, duplicate parts or head-to-head.
#include <rex/ppc/context.h>
#include <array>
#include <cassert>
#include <cstdio>
void GoCentralRockCentralLogin(PPCRegister&);
void DuplicatePartsJoinHook(PPCRegister&);
bool DuplicatePartsPartTakenHook(PPCRegister&,PPCRegister&,PPCRegister&);
void DuplicatePartsChooseDiffHook(PPCRegister&,PPCRegister&,PPCRegister&,PPCRegister&);
void DuplicatePartsNewWatcherHook(PPCRegister&,PPCRegister&,PPCRegister&,
                                  PPCRegister&,PPCRegister&,PPCRegister&);
REX_EXTERN(__imp__NetDll_XNetStartup);
REX_EXTERN(__imp__NetDll_WSAStartup);
REX_EXTERN(__imp__NetDll_XNetGetEthernetLinkStatus);
int main(){
    for(unsigned i=0;i<64;++i){
        std::array<PPCRegister,6> r{};
        for(unsigned j=0;j<6;++j)r[j].u64=i+256u*j;
        GoCentralRockCentralLogin(r[0]);
        DuplicatePartsJoinHook(r[1]);
        assert(!DuplicatePartsPartTakenHook(r[2],r[3],r[0]));
        DuplicatePartsChooseDiffHook(r[0],r[1],r[2],r[3]);
        DuplicatePartsNewWatcherHook(r[0],r[1],r[2],r[3],r[4],r[5]);
        for(unsigned j=0;j<6;++j)assert(r[j].u64==i+256u*j);
    }
    PPCContext ctx{};
    __imp__NetDll_XNetStartup(ctx,nullptr);
    assert(ctx.r3.u32==10091);
    __imp__NetDll_WSAStartup(ctx,nullptr);
    assert(ctx.r3.u32==10091);
    __imp__NetDll_XNetGetEthernetLinkStatus(ctx,nullptr);
    assert(ctx.r3.u32==0);
    std::puts("PASS offline startup and original part-selection registers");
}
