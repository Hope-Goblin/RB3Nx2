// SPDX-License-Identifier: BSD-3-Clause
// Vd* ABI and packet construction adapted from ReXGlue 0.10.1
// src/kernel/xboxkrnl/xboxkrnl_video.cpp and include/rex/graphics/xenos.h.
// Copyright 2022 Ben Vanik and Xenia contributors. Modified by Tom Clay, 2026.
// See ../vendor/rexglue/LICENSE.
#include "ring.h"
#include "wait_stats.h"
#include "../startup_log.h"
#include "../guestmem/arena.h"
#include "../image/xex.h"
#include "src/Render/sync_gpu/sync_cp.h"
#include <rex/ppc/context.h>
#include <rex/system/mmio_handler.h>
#include <array>
#include <algorithm>
#include <chrono>
#include <memory>
#include <stdexcept>
#ifdef __SWITCH2__
#include <switch.h>
#else
#include <thread>
#endif

namespace band3::nx2 {
namespace {
namespace gpu=render::sync_gpu;
using rex::runtime::MMIOHandler;
constexpr uint32_t window=0x7fc80000, mask=0xffff0000, window_size=0x10000;
constexpr uint32_t write_pointer=window+4*gpu::reg::CP_RB_WPTR;
constexpr uint32_t signature=0x53574150; // 'SWAP'
// An optional fifth word in our private XE_SWAP packet. The 64-word
// allocation is unchanged. A refresh still traverses GPU synchronization.
constexpr uint32_t repeatTag=0x52505431; // 'RPT1'
constexpr uint32_t swapReturn=0x82865f00,timeoutReturn=0x8286c628;
constexpr uint32_t swap_bytes=64*4;
// Layout of this title's D3D device. The last pool word is a guard.
constexpr uint32_t cursor=48, chunk_end=52, primary=15108, primary_mask=15112;
constexpr uint32_t pool_start=15116, pool_guard=15120;
constexpr uint32_t scratch=10900,flip_read=16912,flip_write=16916,flip_lock=16924;
constexpr uint32_t display_hz=21768,device_bytes=display_hz+4;
using Clock=std::chrono::steady_clock;

void require(bool condition,const char* message) {
    if(!condition)throw std::runtime_error(message);
}

// Some handlers in sync_cp consume a fixed number of words even if the
// declared count is shorter. Check framing before allowing memory writes.
uint32_t minimum_body(uint32_t opcode) {
    using namespace gpu::pm4;
    switch(opcode) {
    case COND_WRITE:return 6;
    case WAIT_REG_MEM:return 5;
    case XE_SWAP:return 4;
    case REG_RMW:case EVENT_WRITE_SHD:case LOAD_ALU_CONSTANT:return 3;
    case EVENT_WRITE_EXT:
    case INDIRECT_BUFFER:case INDIRECT_BUFFER_PFD:case REG_TO_MEM:
    case SET_BIN_MASK:case SET_BIN_SELECT:case MEM_WRITE:return 2;
    default:return 1;
    }
}

struct Ring final:gpu::GuestMemory {
    guestmem::Arena& arena;
    MMIOHandler& mmio;
    RingHooks hooks;
    gpu::SyncCommandProcessor cp;
    bool executing{};
    bool engines{},clock_gating{};
    uint32_t gpu_identifier{},device_address{};
    bool logged_commands{},in_vblank{},logged_vblank{},logged_query{};
    uint64_t refreshes{};
    Clock::time_point next_vblank{};

    Ring(guestmem::Arena& a,MMIOHandler& m,RingHooks h)
        :arena(a),mmio(m),hooks(h),
         cp(*this,gpu::SyncCpHooks{
             .interrupt=[this](uint32_t source,uint32_t cpu) {
                 require(hooks.interrupt && hooks.interrupt(source,cpu),
                         "GPU interrupt delivery unavailable");
             },
             .swap=[this](const gpu::SwapPacket& packet) {
                 require(packet.magic==signature && packet.width && packet.height &&
                         packet.width<=8192 && packet.height<=8192,"Invalid GPU swap packet");
                 TranslatePhysical(packet.frontbuffer_ptr,packet.width*packet.height*4);
                 if(packet.body.size()==5 && packet.body[4]==repeatTag){
                     // The display is already showing this frame. In particular
                     // don't dequeue a future frame waiting behind this packet.
                     if(!refreshes++)startupLog.note("Graphics worker repeated the current display. Kept pending game frames");
                     return;
                 }
                 require(hooks.swap && hooks.swap(packet),"GPU frame presentation unavailable");
             },
             .write_pointer_updated={},
             .wait=[this](uint32_t) {
                 // A satisfied WAIT_REG_MEM never enters the hook. Only a
                 // queued flip can be completed here by the vblank producer.
                 service_flip_wait();
             },
             .log=[this](const std::string& text) {
                 const auto& s=cp.stats();
                 if(s.bad_packets || s.unknown_opcodes || s.out_of_range_registers)
                     throw std::runtime_error(text);
             }},gpu::SyncCpConfig{.fake_sample_count=1000}) {}

    uint8_t* TranslatePhysical(uint32_t physical,uint32_t size) override {
        require(physical<guestmem::kPhysicalBytes && size<=guestmem::kPhysicalBytes-physical,
                "GPU physical range out of bounds");
        auto* p=arena.TranslatePhysical(physical,size);
        require(p!=nullptr,"Unmapped GPU physical memory");
        return p;
    }

    uint8_t* parameter(uint32_t address,uint32_t bytes) {
        constexpr size_t table=image::kImageBase+image::kImageSize;
        constexpr size_t end=table+2ull*(image::kCodeSize+65536);
        const auto offset=guestmem::Offset(address);
        if(offset<end && offset+bytes>table)return nullptr;
        return arena.Translate(address,bytes);
    }

    uint32_t read(uint32_t address) {
        auto* p=parameter(address,4);
        require(p && !(address&3),"Invalid GPU parameter pointer");
        return gpu::LoadBE32(p);
    }

    bool vblank(bool from_wait) {
        // Mirrors slopband3's synchronous renderer: bump the CP counter
        // and dispatch source 0 to Xenon CPU 2. Run only on the caller's
        // guest context, never on a separate host timer or inside an IRQ.
        if(!engines || !device_address || !hooks.interrupt || in_vblank ||
           !cp.running() || (!from_wait && (executing || !logged_commands)))return false;
        auto now=Clock::now();
        if(now<next_vblank && !from_wait)return false;
        const auto* dev=parameter(device_address,device_bytes);
        if(!dev || gpu::LoadBE32(dev+flip_lock))return false;
        auto hz=gpu::LoadBE32(dev+display_hz);
        if(hz<24 || hz>240)hz=60;
        const auto period=std::chrono::nanoseconds(1'000'000'000/hz);
        if(now<next_vblank){
            const auto delay=next_vblank-now;
#ifdef __SWITCH2__
            svcSleepThread(std::chrono::duration_cast<std::chrono::nanoseconds>(delay).count());
#else
            std::this_thread::sleep_for(delay);
#endif
            const auto woke=Clock::now();
            waitStats.vblankNs+=std::chrono::duration_cast<std::chrono::nanoseconds>(woke-now).count();
            ++waitStats.vblanks;
            now=woke;
            if(now<next_vblank)return false;
        }
        // Late wake-ups coalesce into one interrupt. Preserve phase rather
        // than delivering an unbounded burst after host inactivity.
        if(next_vblank==Clock::time_point{})next_vblank=now;
        next_vblank+=period*(1+(now-next_vblank)/period);
        struct DispatchScope {
            bool& flag;
            explicit DispatchScope(bool& f):flag(f){flag=true;}
            ~DispatchScope(){flag=false;}
        } guard(in_vblank);
        cp.IncrementCounter();
        require(hooks.interrupt(0,2),"GPU vblank delivery unavailable");
        if(!logged_vblank){
            logged_vblank=true;
            startupLog.note("Delivered first vertical blank interrupt");
        }
        return true;
    }

    void service_flip_wait() {
        const auto wait=cp.current_wait();
        const auto* dev=device_address?parameter(device_address,device_bytes):nullptr;
        // The title's flip completion word is scratch slot 1, big-endian.
        // It is cleared only by the guest callback, never by the host.
        require(dev && wait.active && wait.memory && wait.function==3 && !wait.ref &&
                wait.mask==0xffffffff && (wait.poll_addr&3)==2 &&
                gpu::LoadBE32(dev+flip_read)!=gpu::LoadBE32(dev+flip_write),
                "GPU wait needs an asynchronous producer");
        const auto address=gpu::LoadBE32(dev+scratch);
        require(address>=0xa0000000 && !(address&3) && arena.Translate(address,8) &&
                guestmem::Offset(address)+4==guestmem::kPhysicalBase+(wait.poll_addr&~3u),
                "GPU wait is outside the display flip queue");
        require(wait.elapsed<std::chrono::milliseconds(250) && vblank(true),
                "GPU display flip wait stalled");
    }

    void initialize(uint32_t address,uint32_t log2_qwords) {
        require(!executing && !in_vblank && address && !(address&3) && log2_qwords<=26,"Invalid GPU ring parameters");
        TranslatePhysical(address,8u<<log2_qwords);
        cp.InitializeRingBuffer(address,log2_qwords);
        cp.EnableReadPointerWriteBack(0,0); // a new ring can replace the splash ring
        logged_commands=false;
    }

    void writeback(uint32_t address,uint32_t log2_bytes) {
        require(!executing && cp.primary_buffer_size() && address && !(address&3) && log2_bytes<=19,
                "Invalid GPU read pointer parameters");
        TranslatePhysical(address,4);
        cp.EnableReadPointerWriteBack(address,log2_bytes);
    }

    void check_stream(const uint8_t* bytes,uint32_t capacity,uint32_t start,
                      uint32_t count,unsigned depth,uint32_t& budget) {
        require(depth<=8 && count<=budget,"Excessive GPU command nesting or size");
        budget-=count;
        auto word=[&](uint32_t index) {
            return gpu::LoadBE32(bytes+4*((start+index)%capacity));
        };
        for(uint32_t i=0;i<count;){
            const auto header=word(i++);
            if(!header)continue;
            const auto type=header>>30;
            const auto words=type==1?2u:type==2?0u:((header>>16)&0x3fff)+1;
            require(words<=count-i,"Truncated GPU packet");
            if(type==3){
                using namespace gpu::pm4;
                const auto opcode=(header>>8)&0x7f;
                require(words>=minimum_body(opcode),"Short GPU command");
                switch(opcode){
                case INDIRECT_BUFFER:case INDIRECT_BUFFER_PFD:{
                    const auto ptr=word(i)&0x1fffffff;
                    const auto length=word(i+1)&0xfffff;
                    if(length)check_stream(TranslatePhysical(ptr,length*4),length,0,length,
                                           depth+1,budget);
                    break;
                }
                case VIZ_QUERY:case EVENT_WRITE_EXT:case EVENT_WRITE_ZPD:
                    // Use the same conservative visible result as slopband3's
                    // SyncCpSampleCount(-1) fallback for unmeasured geometry.
                    if(!logged_query){
                        startupLog.note("GPU visibility queries use slopband3 compatibility values");
                        logged_query=true;
                    }
                    break;
                case DRAW_INDX:case DRAW_INDX_2:case DRAW_INDX_BIN:case DRAW_INDX_2_BIN:
                    require(hooks.swap!=nullptr,"Draw submitted without a native renderer");
                    break;
                }
            }
            i+=words;
        }
    }

    void submit(uint32_t index) {
        const auto capacity=cp.primary_buffer_size()/4;
        require(capacity && index<capacity,"Invalid GPU ring write index");
        const auto start=cp.read_index();
        auto* bytes=TranslatePhysical(cp.primary_buffer_ptr(),cp.primary_buffer_size());
        // Cap nested-list expansion per submission at one physical arena.
        uint32_t budget=guestmem::kPhysicalBytes/4;
        check_stream(bytes,capacity,start,(index+capacity-start)%capacity,0,budget);
        cp.MmioWrite(write_pointer,index);
        executing=true;
        try{
            if(cp.ExecutePending() && !logged_commands){
                logged_commands=true;
                startupLog.note("Processed first GPU command submission");
            }
        }catch(...){
            // A callback may have observed some side effects. Do not replay
            // the submission or acknowledge commands after a failed packet.
            cp.RequestStop();
            executing=false;
            throw;
        }
        executing=false;
    }

    bool indirect_output(uint32_t output) {
        // In this D3D build the primary ring submits short INDIRECT_BUFFER
        // descriptors. VdSwap writes a packet at the next word in the
        // current command chunk, which the game publishes on a later flush.
        if(!device_address || !cp.primary_buffer_size())return false;
        const auto* dev=parameter(device_address,device_bytes);
        if(!dev)return false;
        const auto field=[&](uint32_t off){return gpu::LoadBE32(dev+off);};
        const auto rb=field(primary),begin=field(pool_start),guard=field(pool_guard);
        const auto pos=field(cursor),limit=field(chunk_end);
        if((rb|begin|guard|pos|limit)&3 || rb<0xa0000000u || begin<0xa0000000u ||
           guestmem::Offset(rb)!=guestmem::kPhysicalBase+cp.primary_buffer_ptr() ||
           field(primary_mask)!=cp.primary_buffer_size()/4-1)return false;
        // Guard against wrap before interpreting an aliased pool. Validate
        // the actual reserved bytes separately with Arena::Translate.
        if(guard<=begin || !guestmem::ValidRange(begin,size_t(guard)-begin+4))return false;
        const auto end=uint64_t(output)+swap_bytes;
        return uint64_t(pos)+4==output && output>=begin && end<=guard && end<=limit+4ull;
    }

    void swap(PPCContext& ctx) {
        require(!executing && !in_vblank,"GPU swap queued during a submission");
        // PPC arguments 9 and 10 are pointer slots on the caller's stack.
        const auto sp=ctx.r1.u32;
        require(sp && sp<=0xffffffffu-0x5f,"Invalid GPU swap stack");
        const auto width=read(read(sp+0x54));
        const auto height=read(read(sp+0x5c));
        const auto front=read(ctx.r8.u32);
        const auto format=read(ctx.r9.u32);
        require((format==6 || format==54) && read(ctx.r10.u32)==0,
                "Unsupported GPU front buffer format");
        const auto* fetch=parameter(ctx.r4.u32,24);
        require(fetch!=nullptr,"Invalid GPU texture fetch");
        std::array<uint32_t,64> packet;
        packet.fill(0x80000000); // PM4 type 2 NOP
        packet[0]=(5u<<16)|0x4800; // type 0: SHADER_CONSTANT_FETCH_00_0, six words
        for(unsigned i=0;i<6;++i)packet[i+1]=gpu::LoadBE32(fetch+4*i);
        require((packet[2]&0xfffff000)==front &&
                (packet[3]&0x1fff)+1==width && ((packet[3]>>13)&0x1fff)+1==height,
                "GPU front buffer differs from its texture descriptor");
        const auto front_offset=guestmem::Offset(front);
        require(front_offset>=guestmem::kPhysicalBase,"Nonphysical GPU front buffer");
        const auto physical=uint32_t(front_offset-guestmem::kPhysicalBase);
        TranslatePhysical(physical,width*height*4);
        packet[2]=(packet[2]&0xfff)|physical;
        packet[7]=0xc0030000u|(gpu::pm4::XE_SWAP<<8);
        packet[8]=signature;
        packet[9]=physical;
        packet[10]=width;
        packet[11]=height;
        // On a 30 ms wait timeout, the graphics thread resubmits the
        // descriptor at device+15056, without calling DxRnd::Present.
        // The common D3D swap routine saves its caller LR at old sp-8
        // before creating a 480 byte frame. Tag at enqueue time because
        // the command can execute after a different worker gains control.
        if(ctx.lr==swapReturn && sp<=UINT32_MAX-475 && read(sp+472)==timeoutReturn){
            packet[7]=0xc0040000u|(gpu::pm4::XE_SWAP<<8);
            packet[12]=repeatTag;
        }

        const auto output=ctx.r3.u32;
        auto* p=arena.Translate(output,swap_bytes);
        const auto offset=guestmem::Offset(output);
        const auto begin=guestmem::kPhysicalBase+cp.primary_buffer_ptr();
        const bool direct=offset>=begin && offset+swap_bytes<=begin+cp.primary_buffer_size();
        require(p && !(output&3) && output>=0xa0000000u && (direct || indirect_output(output)),
                "GPU swap outside the current command buffers");
        for(unsigned i=0;i<packet.size();++i)gpu::StoreBE32(p+4*i,packet[i]);
        // Only the subsequent CP_RB_WPTR write submits this packet.
    }
};

std::unique_ptr<Ring> active;
Ring& device() {
    require(active && active->cp.running() && active->arena.Base(),"GPU ring is offline");
    return *active;
}
Ring& guest(uint8_t* base) {
    auto& ring=device();
    require(base==ring.arena.Base(),"GPU query from wrong guest");
    return ring;
}
Ring& mapped(void* context,uint32_t address) {
    auto& ring=device();
    require(context==&ring.mmio && !(address&3),"Invalid GPU MMIO access");
    return ring;
}
uint32_t mmio_read(void*,void* context,uint32_t address) {
    return mapped(context,address).cp.MmioRead(address);
}
void mmio_write(void*,void* context,uint32_t address,uint32_t value) {
    auto& ring=mapped(context,address);
    require((!ring.executing && !ring.in_vblank) || address!=write_pointer,"Recursive GPU submission");
    if(address==write_pointer)ring.submit(value);
    else ring.cp.MmioWrite(address,value);
}
} // namespace

bool BindRing(guestmem::Arena& arena,MMIOHandler& mmio,RingHooks hooks) {
    if(active || !arena.Base())return false;
    auto ring=std::make_unique<Ring>(arena,mmio,hooks);
    // The SDK handler owns its ranges for life. Callbacks reference that
    // handler and check the current binding before accessing a device.
    if(auto* existing=mmio.LookupRange(window)){
        if(existing->address!=window || existing->size!=window_size || existing->mask!=mask ||
           existing->callback_context!=&mmio || existing->read!=mmio_read ||
           existing->write!=mmio_write)return false;
    }else if(!mmio.RegisterRange(window,mask,window_size,&mmio,mmio_read,mmio_write))return false;
    active=std::move(ring);
    return true;
}
void SetRingDevice(uint32_t address) {
    auto& ring=device();
    require(!ring.executing && !ring.in_vblank &&
            (!address || (!(address&3) && ring.parameter(address,device_bytes))),
            "Invalid graphics device context");
    ring.device_address=address;
    ring.next_vblank={};
}
bool ServiceVblank() {
    return active && active->vblank(false);
}
void UnbindRing() noexcept {
    if(active && active->refreshes){
        try{startupLog.note("Graphics worker display repeats "+std::to_string(active->refreshes));}
        catch(...){}
    }
    if(active)active->cp.RequestStop();
    active.reset();
}

// The software command processor already implements Xenos packet decoding.
// The PFP/ME programs are for physical hardware and are never executed here.
extern "C" REX_FUNC(__imp__VdInitializeEngines) {
    auto& ring=guest(base);
    require(!ring.executing && ring.hooks.swap && ring.hooks.interrupt,
            "GPU engine needs a presenter and interrupt handler");
    for(auto p:{ctx.r6.u32,ctx.r7.u32})
        require(!(p&3) && ring.arena.Translate(p,4),"Invalid GPU engine parameters");
    require(ring.cp.MmioRead(window+gpu::reg::D1MODE_VIEWPORT_SIZE*4)==0x050002d0,
            "Unexpected GPU output size");
    ring.engines=true;
    startupLog.note("Software graphics engine initialized at 1280x720");
    ctx.r3.u64=1;
}
extern "C" REX_FUNC(__imp__VdShutdownEngines) {
    auto& ring=guest(base);
    require(!ring.executing && !ring.in_vblank,"GPU shutdown during a submission");
    ring.engines=false;
    ring.device_address=0;
    ring.gpu_identifier=0;
    ring.cp.EnableReadPointerWriteBack(0,0);
}
extern "C" REX_FUNC(__imp__VdEnableDisableClockGating) {
    // Clock gating changes no timing on the synchronous software backend.
    guest(base).clock_gating=ctx.r3.u32!=0;
    ctx.r3.u64=0;
}
extern "C" REX_FUNC(__imp__VdIsHSIOTrainingSucceeded) {
    auto& ring=guest(base);
    ctx.r3.u64=ring.engines && ring.cp.running();
}
extern "C" REX_FUNC(__imp__VdGetSystemCommandBuffer) {
    auto& ring=guest(base);
    auto* data=ring.parameter(ctx.r3.u32,0x94);
    auto* id=ring.parameter(ctx.r4.u32,4);
    require(data && id && !((ctx.r3.u32|ctx.r4.u32)&3) && (id+4<=data || id>=data+0x94),
            "Invalid GPU system command buffers");
    // ReXGlue software ABI. These values are opaque identifiers.
    std::fill_n(data,0x94,0);
    gpu::StoreBE32(data,0xbeef0000);
    gpu::StoreBE32(id,0xbeef0001);
}
extern "C" REX_FUNC(__imp__VdSetSystemCommandBufferGpuIdentifierAddress) {
    auto& ring=guest(base);
    require(!ctx.r3.u32 || (!(ctx.r3.u32&3) && ring.arena.Translate(ctx.r3.u32,4)),
            "Invalid GPU identifier address");
    ring.gpu_identifier=ctx.r3.u32;
}
extern "C" REX_FUNC(__imp__VdInitializeRingBuffer) {
    guest(base).initialize(ctx.r3.u32,ctx.r4.u32);
    startupLog.note("GPU command ring initialized");
}
extern "C" REX_FUNC(__imp__VdEnableRingBufferRPtrWriteBack) {
    guest(base).writeback(ctx.r3.u32,ctx.r4.u32);
}
extern "C" REX_FUNC(__imp__VdSwap) {
    guest(base).swap(ctx);
}
} // namespace band3::nx2
