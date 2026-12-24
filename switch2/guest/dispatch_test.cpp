// SPDX-License-Identifier: GPL-2.0-only
// Build in an isolated test directory using the generated host fixture.
#include "dispatch.h"
#include "module_layout.h"
#include <cassert>
#include <stdexcept>
#include <vector>
#include <cstdio>
using namespace band3::nx2;
struct PPCContext {};
void even_slot(PPCContext&,uint8_t*){}
void odd_slot(PPCContext&,uint8_t*){}
PPCFuncMapping PPCFuncMappings[]={
#include "host_mappings.inc"
    {0,nullptr}
};

int main(){
    static_assert(sizeof(PPCFunc*)==8);
    std::vector<PPCFunc*> slots(layout::slots,even_slot);
    assert(!InstallMainDispatch(std::span(slots).first(slots.size()-1)));
    assert(InstallMainDispatch(slots));
    for(size_t i=0;i<layout::count;++i){
        const auto& m=PPCFuncMappings[i];
        auto fn=rex::runtime::ResolveIndirectFunction(uint32_t(m.guest));
        assert(fn==m.host && slots.at((m.guest-layout::base)/4)==fn);
    }
    for(uint32_t addr:{0u,layout::base+1u,0xffffffffu}){
        bool caught=false;
        try{(void)rex::runtime::ResolveIndirectFunction(addr);}
        catch(const std::runtime_error&){caught=true;}
        assert(caught);
    }
    PPCFunc* short_table[2]={even_slot,even_slot};
    for(size_t address:{0x1000ull,0x1001ull,0xffcull,0x1008ull,0xffffffffffffffffull}){
        const PPCFuncMapping invalid[]={{0x1000,odd_slot},{address,even_slot}};
        assert(!PopulateDispatch(short_table,0x1000,invalid));
        assert(short_table[0]==even_slot && short_table[1]==even_slot);
    }
    std::printf("PASS %u generated addresses using synthetic function pointers, %u dispatch slots\n",
                layout::count,layout::slots);
}
