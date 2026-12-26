// SPDX-License-Identifier: GPL-2.0-only
// The shared filter queue is only drained under the audio graph lock.
// The first half needs no SDK. With the local ReXGlue headers the hook
// itself runs against stand-ins for the title's functions.
#include "guest/audio_teardown.h"
#include "guest/stop_trace.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

using U=std::uint32_t;
static void check(bool ok,const char* what){
    if(!ok){std::printf("FAILED %s\n",what);std::exit(1);}
}
static std::map<U,U> words; // big-endian guest words
static const std::uint8_t* at(U address){
    auto it=words.find(address);
    return it==words.end()?nullptr:reinterpret_cast<const std::uint8_t*>(&it->second);
}
static void put(U address,U value){
    auto* p=reinterpret_cast<std::uint8_t*>(&words[address]);
    for(int i=0;i<4;++i)p[i]=std::uint8_t(value>>(24-8*i));
}
static constexpr U engine=0x40010000,queue=0x40020000,head=0x40030000,next=0x40030010,leap=0x40040000;
static void layout(U pending){
    words.clear();
    put(engine+176,leap);
    put(engine+16032,queue);
    put(queue+16,head);
    put(head,pending);
}

#if __has_include(<rex/ppc/context.h>)
#include <rex/ppc/context.h>
static std::string calls;
namespace band3::nx2::guestmem {
std::uint8_t* ServiceBytes(std::uint8_t*,U address,std::size_t){return const_cast<std::uint8_t*>(at(address));}
}
REX_EXTERN(__imp__XAUDIO2__CX2Engine__DestroyPendingFilters){
    check(ctx.r3.u32==engine,"the title gets its engine");
    calls+="drain ";
    ctx.r3.u64=0;
}
REX_EXTERN(rex_sub_82BE2DE0){check(ctx.r3.u32==leap,"lock object");calls+="lock ";ctx.r3.u64=0;}
REX_EXTERN(rex_sub_82BE2DF8){check(ctx.r3.u32==leap,"unlock object");calls+="unlock ";}
#include "guest/audio_teardown.cpp"
static std::string drain(){
    PPCContext ctx{};
    ctx.r3.u64=engine;
    calls.clear();
    XAUDIO2__CX2Engine__DestroyPendingFilters(ctx,nullptr);
    return calls;
}
static void hook(){
    layout(0);
    check(drain().empty(),"an empty queue takes no lock");
    layout(next);
    check(drain()=="lock drain unlock ","the lock comes before the first filter");
    words.erase(engine+176);
    check(drain()=="drain ","without an audio system the title decides");
}
#else
static void hook(){}
#endif

int main(){
    using namespace band3::nx2;
    layout(0);
    check(!teardown::Pending(at,engine),"a spent head node means empty");
    layout(next);
    check(teardown::Pending(at,engine),"a next node means pending");
    layout(0);
    words.erase(head);
    check(teardown::Pending(at,engine),"an unreadable node counts as pending");
    words.clear();
    check(teardown::Pending(at,engine),"an unreadable engine counts as pending");
    hook();
#if defined(__linux__)
    check(StopTrace(reinterpret_cast<std::uintptr_t>(&check)).size()>8,"the log gets a call chain");
#endif
    std::puts("Audio teardown tests passed");
}
