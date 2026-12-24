// SPDX-License-Identifier: BSD-3-Clause
// Explicit MMIO dispatch adapted from ReXGlue 0.10.1 src/system/mmio_handler.cpp.
// Copyright 2022 Ben Vanik and Xenia contributors. Modified by Tom Clay, 2026.
// See ../vendor/rexglue/LICENSE. The generated code calls these methods
// directly. This backend does not install a process exception handler.
#include <rex/system/mmio_handler.h>
#include <stdexcept>
#include <cstdio>

namespace rex::runtime {
MMIOHandler* MMIOHandler::global_handler_=nullptr;
MMIOHandler::MMIOHandler(uint8_t* v,uint8_t* p,uint8_t* end,HostToGuestVirtual cvt,const void* c,
                         AccessViolationCallback on_fault,void* fault_context)
    :virtual_membase_(v),physical_membase_(p),memory_end_(end),host_to_guest_virtual_(cvt),
     host_to_guest_virtual_context_(c),access_violation_callback_(on_fault),
     access_violation_callback_context_(fault_context){}
MMIOHandler::~MMIOHandler(){
    if(global_handler_==this)global_handler_=nullptr;
}
std::unique_ptr<MMIOHandler> MMIOHandler::Install(uint8_t* v,uint8_t* p,uint8_t* end,
    HostToGuestVirtual cvt,const void* c,AccessViolationCallback fault,void* fault_context){
    if(global_handler_ || !v || !p || !end || fault) return {};
    auto owned=std::unique_ptr<MMIOHandler>(new MMIOHandler(v,p,end,cvt,c,fault,fault_context));
    global_handler_=owned.get();
    return owned;
}
MMIOHandler* MMIOHandler::global_handler(){
    if(!global_handler_)throw std::runtime_error("MMIO is offline");
    return global_handler_;
}
bool MMIOHandler::RegisterRange(uint32_t addr,uint32_t mask,uint32_t size,void* context,
                                MMIOReadCallback read,MMIOWriteCallback write){
    if(!size || (!read && !write) || (addr&mask)!=addr || uint64_t(addr)+size>0x100000000ull)
        return false;
    for(auto& range:mapped_ranges_)
        if(addr<uint64_t(range.address)+range.size && range.address<uint64_t(addr)+size) return false;
    mapped_ranges_.push_back({addr,mask,size,context,read,write});
    return true;
}
MMIORange* MMIOHandler::LookupRange(uint32_t address){
    for(auto& range:mapped_ranges_)
        if((address&range.mask)==range.address && address-range.address<range.size)return &range;
    return nullptr;
}
[[noreturn]] static void missing_device(const char* op,uint32_t address){
    char text[96];
    std::snprintf(text,sizeof text,"Unmapped device %s at 0x%08X",op,unsigned(address));
    throw std::runtime_error(text);
}
bool MMIOHandler::CheckLoad(uint32_t address,uint32_t* result){
    if(!result)return false;
    auto* range=LookupRange(address);
    if(!range || !range->read)missing_device("read",address);
    *result=range->read(nullptr,range->callback_context,address);
    return true;
}
bool MMIOHandler::CheckStore(uint32_t address,uint32_t value){
    auto* range=LookupRange(address);
    if(!range || !range->write)missing_device("write",address);
    range->write(nullptr,range->callback_context,address,value);
    return true;
}
} // namespace rex::runtime
