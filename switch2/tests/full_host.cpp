// SPDX-License-Identifier: GPL-2.0-only
// Windows-only tracing backend. Only game:/ reads are available. The host
// can supply a neutral controller on slot 0. No physical audio or network.
#include "../usb_guitar.h"
#include "guest_entry.h"
#include "guest/xam_input.h"
#include "guestmem/exports.h"
#include "guest/menu_backdrop.h"
#include "guest/worker_hooks.h"
#include "guest/wait_stats.h"
#include <string>
#include <fstream>
#include <unordered_set>
#include <unordered_map>
#include "guest/audio_mdct.h"
#ifdef BAND3_NX2_NATIVE_INPUT
#include "rex_input.h"
#include "pad_history.h"
#endif
#include "src/Input/input_system.h"
#include "xaudio_bridge.h"
#include "audio.h"
#include "downmix.h"
#include "rextimer/timer_queue_switch2.h"
#include <rex/ppc/context.h>
#include <rex/chrono/clock.h>
#include <chrono>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <cstring>
#include <array>
#include <thread>
#include <atomic>
#include <string_view>
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// Optional host-only sampling. Relative PCs identify expensive translated
// call trees without exporting any game state or affecting device builds.
namespace {
FILE* gameProfile{};
unsigned sampleFrame{};
bool sampleActive{},profileSongs{},profileMenus{};
void sampleCallTree(){
    void* frames[20]{};
    const unsigned n=CaptureStackBackTrace(1,20,frames,nullptr);
    const uintptr_t start=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uint32_t report[21]={sampleFrame};
    for(unsigned i=0;i<n;++i){
        const uintptr_t off=reinterpret_cast<uintptr_t>(frames[i])-start;
        if(off<0x20000000)report[i+1]=uint32_t(off);
    }
    std::fwrite(report,sizeof report,1,gameProfile);
}
}

namespace rex::chrono {
using namespace std::chrono;
uint64_t Clock::host_tick_frequency_platform(){return 1000000000;}
uint64_t Clock::host_tick_count_platform(){
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}
uint64_t Clock::QueryHostUptimeMillis(){return host_tick_count_platform()/1000000;}
uint64_t Clock::QueryHostSystemTime(){
    return 116444736000000000ull+
        duration_cast<duration<int64_t,std::ratio<1,10000000>>>(system_clock::now().time_since_epoch()).count();
}
}

namespace band3::nx2::mix {
// The headless test sink checks all 6x256 guest samples before retiring
// blocks at the device cadence. It never opens a physical audio device.
using Clock=std::chrono::steady_clock;
Release retire{};
void* receiver{};
Clock::time_point next{};
unsigned pending=0,blocks=0;
// Keep numerical statistics only. A stereo block of zeros can be real
// silence in a song. Report the empty-device intervals independently.
struct MixWindow {
    unsigned left{},right{},saturated{},quiet{},longest{},gaps{};
    long long starvedUs{},maxUs{};
    Clock::time_point emptySince{};
    void observe(const uint8_t* data,Clock::time_point now){
        if(emptySince!=Clock::time_point{}){
            const auto us=std::chrono::duration_cast<std::chrono::microseconds>(now-emptySince).count();
            ++gaps;
            starvedUs+=us;
            maxUs=std::max<long long>(maxUs,us);
            emptySince={};
        }
        StereoBlock pcm;
        Downmix51(data,true,pcm);
        bool silent=true;
        for(unsigned i=0;i<pcm.size();++i){
            const unsigned amp=unsigned(std::abs(int(pcm[i])));
            auto& peak=(i&1)?right:left;
            peak=std::max(peak,amp);
            if(amp)silent=false;
            if(pcm[i]==32767 || pcm[i]==-32768)++saturated;
        }
        quiet=silent?quiet+1:0;
        longest=std::max(quiet,longest);
        if((blocks+1)%1875==0){
            std::printf("Stereo through block %u, peaks %u/%u, full scale %u, longest quiet %u blocks, gaps %u, empty %lld us, worst %lld us\n",
                        blocks+1,left,right,saturated,longest,gaps,starvedUs,maxUs);
            *this={};
        }
    }
} window;
bool Open(Release fn,void* context){
    if(retire || !fn)return false;
    retire=fn;receiver=context;pending=blocks=0;
    window={};
    return true;
}
bool Submit(const uint8_t* data){
    if(!retire || !data || pending>=kAudioQueueBlocks)return false;
    unsigned nonzero=0;
    for(size_t i=0;i<bytes;i+=4){
        uint32_t v;std::memcpy(&v,data+i,4);
        float sample=std::bit_cast<float>(std::byteswap(v));
        if(!std::isfinite(sample))return false;
        if(sample!=0)++nonzero;
    }
    const auto now=Clock::now();
    static const bool verifyStereo=std::getenv("NX2_TEST_MUSIC_CLOCK")!=nullptr;
    if(verifyStereo)window.observe(data,now);
    if(!pending++)next=now+std::chrono::nanoseconds(5333333);
    if(++blocks<=8 || (blocks%128)==0)
        std::printf("Audio block %u, %u nonzero samples\n",blocks,nonzero);
    return true;
}
bool Service(){
    if(!retire)return false;
    auto now=Clock::now();
    while(pending && now>=next){
        if(pending==1)window.emptySince=next;
        next+=std::chrono::nanoseconds(5333333);
        --pending;retire(receiver,1);
    }
    return true;
}
void Close(){retire=nullptr;pending=0;}
}
namespace {
std::atomic<unsigned long long> tick{};
std::atomic<const char*> lastEntry{};
std::atomic<unsigned> lastFrame{};
std::array<std::atomic<const char*>,32> recent{};
std::atomic<unsigned> latestSlot{};
// Optional headless input. A test can write a hexadecimal button mask
// while a title is running. Only consume it at a frame boundary.
uint16_t buttons=0;
uint32_t packet=1;
void sampleTestButtons(unsigned frame,uint32_t value){
    if(value<=0xffff && buttons!=value){
        buttons=uint16_t(value);
        ++packet;
        std::printf("Input after frame %u, buttons %04x packet %u\n",frame,value,packet);
    }
}
void sampleTestButtons(unsigned frame){
    const char* path=std::getenv("NX2_TEST_BUTTONS");
    if(!path || !*path)return;
    auto* f=std::fopen(path,"r");
    if(!f)return;
    unsigned value=0;
    const bool ok=std::fscanf(f,"%x",&value)==1;
    std::fclose(f);
    if(ok)sampleTestButtons(frame,value);
}
}
#ifdef BAND3_NX2_NATIVE_INPUT
// Inject at the hardware boundary. The real ReXGlue driver, assignment,
// instrument mapping, wire conversion and the game's polling loop all run.
// NX2_TEST_INPUT=riffmaster sends the presses as raw PS5 Riffmaster reports,
// through the same translator, queue and player state as on the console.
static bool refreshRiffmaster(std::array<band3::nx2::PadInfo,4>& pads){
    using namespace band3::nx2;
    using namespace band3::input::xbox;
    using namespace std::chrono;
    const uint64_t now=duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    static uint32_t last=~0u;
    static std::array<uint8_t,64> report{};
    if(packet!=last){
        last=packet;
        const auto b=buttons;
        std::array<uint8_t,64> r{};
        r[0]=1;r[1]=r[2]=r[3]=r[4]=128;
        r[8]=(b&kDpadUp)?0:(b&kDpadRight)?2:(b&kDpadDown)?4:(b&kDpadLeft)?6:15;
        r[9]=((b&kBack)?0x10:0)|((b&kStart)?0x20:0);
        constexpr uint16_t lanes[]={kButtonA,kButtonB,kButtonY,kButtonX,kLeftShoulder};
        for(int f=0;f<5;++f)if(b&lanes[f])r[43]|=1<<f;
        r[41]=(b&kRightThumb)?255:0;
        r[42]=(b&kRightShoulder)?0xE0:0xAE; // neck raised, or held to play
        report=r;
    }
    TestUsbGuitar(0,band3::input::HidInstrumentType::kPs5Guitar,now,report);
    const auto guitar=UsbGuitar(0);
    if(!guitar.connection)return false;
    auto& pad=pads[0];
    pad.connected=pad.guitar=true;pad.connection=guitar.connection;pad.name=guitar.name;
    pad.strings=PollUsbGuitar(0,now,StageChords());
    pad.buttons=GuitarFeed::queued(pad.strings.buttons);
    PublishPads(pads,8); // the seat's own setting must not matter
    return true;
}
extern "C" void band3_refresh_input(){
    using namespace band3::nx2;
    std::array<PadInfo,4> pads{};
    const char* mode=std::getenv("NX2_TEST_INPUT");
    if(mode && !std::strcmp(mode,"riffmaster") && refreshRiffmaster(pads))return;
    if(mode && std::strcmp(mode,"none")){
        auto& pad=pads[0];
        pad.name="Handheld";pad.connected=true;pad.connection=1;
        pad.buttons=buttons;
        if(std::getenv("NX2_TEST_STICK") && (buttons&3)){
            pad.y=(buttons&2)?-30000:30000;
            pad.buttons&=~3u;
        }
        // Model taps that started and finished between reads. Two sampled
        // changes arrive together, released before the guest next polls.
        static PadHistory history;
        static StickDirection direction;
        static uint32_t lastPacket{};
        using namespace std::chrono;
        auto now=duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
        const auto bits=direction.sample(pad.buttons,pad.x,pad.y);
        const bool songGuitar=StageChords() && !std::strcmp(mode,"guitar");
        bool split=false;
        if(std::getenv("NX2_TEST_SHORT_TAPS")){
            if(packet!=lastPacket && bits){
                split=songGuitar && (bits&3) && (bits&0xf100) && std::getenv("NX2_TEST_SPLIT_STRUM");
                if(split){
                    history.observe(now-16,bits&~3u);
                    history.observe(now-12,bits);
                }else history.observe(now-16,bits);
                history.observe(now-4,0);
            }
            lastPacket=packet;
        }else history.observe(now,bits);
        pad.buttons=history.poll(now,songGuitar,tapStrum);
        if(!std::strcmp(mode,"pad"))ReadGamepadSample(pad,pad.buttons);
        if(songGuitar && tapStrum && (pad.buttons&3) && !(bits&3) && std::getenv("NX2_TEST_TAPS"))
            std::printf("Tap guitar %04x report %04x\n",unsigned(bits),unsigned(pad.buttons));
        if(split)std::printf("Split strum %04x first poll %04x\n",unsigned(bits),unsigned(pad.buttons));
        pad.x=pad.y=0;
    }
    PublishPads(pads,mode && !std::strcmp(mode,"pad") ? 1 : mode && !std::strcmp(mode,"drums")?8:7);
}
#else
extern "C" uint32_t band3_nx2_xam_input(Band3InputOp op,uint32_t user,uint32_t,uint8_t* out,size_t size) noexcept{
    const char* mode=std::getenv("NX2_TEST_INPUT");
    if(user || !mode || std::strcmp(mode,"none")==0)return 1167;
    if(op==Band3InputOp::Keystroke)return 4306;
    if(op==Band3InputOp::Vibration)return 1627;
    if(!out)return op==Band3InputOp::State?0:160;
    if(size!=(op==Band3InputOp::State?16u:20u))return 160;
    std::memset(out,0,size);
    if(op==Band3InputOp::State){
        for(unsigned i=0;i<4;++i)out[i]=uint8_t(packet>>(24-8*i));
        out[4]=uint8_t(buttons>>8);out[5]=uint8_t(buttons);
        if(!std::strcmp(mode,"guitar"))out[12]=0x80; // Released whammy
    }
    else{
        out[0]=1;
        out[1]=std::strcmp(mode,"drums")==0?8:std::strcmp(mode,"pad")==0?1:6;
        out[3]=out[1]==8?3:2;
        out[4]=0xf3;out[5]=out[6]=out[7]=0xff;out[12]=2;
    }
    return 0;
}
extern "C" bool band3_start_input(){return true;}
namespace band3::input {
bool RemapPlayers(const PlayerRoute&){return false;} // No assignment object on this backend.
}
extern "C" void band3_finish_input(){}
extern "C" void band3_refresh_input(){}
#endif
namespace {
// Optional Windows test transport for latest.rgba. The route owns the
// pagefile-backed mapping. Publish only after a full frame has been copied
// to the other slot, so a slow reader never blocks the guest.
struct TestPreview {
    static constexpr size_t bytes=1280u*720*4;
    static constexpr size_t end=4+2*bytes;
    uint8_t* view{};
    // Optional aligned word after the images, owned by a local test.
    // Bits 0-15 are the sampled pad mask and bit 16 requests a clean stop.
    // Avoid opening a missing marker file during timed play on Windows.
    volatile LONG* control{};
    unsigned sequence{};
    TestPreview(){
        const auto* name=std::getenv("NX2_TEST_PREVIEW_MAP");
        if(!name || !*name)return;
        const bool mappedInput=std::getenv("NX2_TEST_PREVIEW_CONTROLS")!=nullptr;
        if(auto handle=OpenFileMappingA(FILE_MAP_WRITE,FALSE,name)){
            view=static_cast<uint8_t*>(MapViewOfFile(handle,FILE_MAP_WRITE,0,0,end+(mappedInput?4:0)));
            CloseHandle(handle);
        }
        if(mappedInput){
            if(!view)throw std::runtime_error("Missing test control mapping");
            control=reinterpret_cast<volatile LONG*>(view+end);
        }
        std::puts(view?"Live test preview in shared memory":"Preview mapping unavailable, using latest.rgba");
    }
    ~TestPreview(){if(view)UnmapViewOfFile(view);}
    void publish(const uint32_t* pixels){
        if(view){
            ++sequence;
            std::memcpy(view+4+(sequence&1)*bytes,pixels,bytes);
            InterlockedExchange(reinterpret_cast<volatile LONG*>(view),LONG(sequence));
        }else if(auto* f=std::fopen("latest.rgba","wb")){
            std::fwrite(pixels,1,bytes,f);
            std::fclose(f);
        }
    }
};
}
extern "C" bool band3_present_frame(const uint32_t* pixels,uint32_t w,uint32_t h){
    if(!pixels || w!=1280 || h!=720)return false;
    static const bool skipGpu=std::getenv("NX2_TEST_SKIP_GPU")!=nullptr;
    size_t colors=0,content=0;
    if(!skipGpu)
    for(size_t i=0;i<w*h;++i){
        const uint32_t rgb=pixels[i]&0xffffffu;
        colors+=rgb!=0;
        content+=rgb!=0 && rgb!=0x202020u;
    }
    std::printf("Captured a %ux%u display frame, %zu non-black pixels\n",w,h,colors);
    static unsigned frames=0;
    if(gameProfile){
        // The profiler samples translated calls after each display boundary.
        // Keep the existing song-only workload unchanged unless menus are
        // explicitly requested. Ignore boot, movies and noninteractive screens.
        const auto backdrop=band3::nx2::activeBackdrop;
        sampleActive=(profileSongs && band3::nx2::StageChords()) ||
            (profileMenus && backdrop!=band3::nx2::Backdrop::off &&
             backdrop!=band3::nx2::Backdrop::stage);
        sampleFrame=frames;
        if(frames%30==0)std::fflush(gameProfile);
    }
    // Stress the guest flip worker at a reproducible cadence on the host.
    static const int target=[]{
        const char* v=std::getenv("NX2_TEST_MOVIE_FPS");
        return v?std::atoi(v):0;
    }();
    if(target>0 && target<=120 && content && frames<1250){
        using Timer=std::chrono::steady_clock;
        static auto next=Timer::now();
        std::this_thread::sleep_until(next);
        next=Timer::now()+std::chrono::microseconds(1000000/target);
    }
    // Optional slow-display regression. Keep the ordinary mixer running
    // while a test limits the number of game updates made per second.
    static const int stageTarget=[]{
        const char* v=std::getenv("NX2_TEST_STAGE_HZ");
        return v?std::atoi(v):0;
    }();
    if(stageTarget>0 && stageTarget<=120 &&
       band3::nx2::activeBackdrop==band3::nx2::Backdrop::stage){
        using Timer=std::chrono::steady_clock;
        static auto next=Timer::now();
        while(Timer::now()<next){
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            band3::nx2::MixerCheckpoint();
        }
        next=Timer::now()+std::chrono::microseconds(1000000/stageTarget);
    }
    ++frames;
    lastFrame=frames;
    auto limit=std::getenv("NX2_TEST_FRAMES");
    if(limit && frames>std::strtoul(limit,nullptr,10))
        throw std::runtime_error("Host frame budget reached");
    // A scripted run can stop at a real guest checkpoint even if the
    // number of splash frames varies. Poll only in opt-in host tests.
    static TestPreview preview;
    const uint32_t command=preview.control?InterlockedCompareExchange(preview.control,0,0):0;
    if(command&0x10000)throw std::runtime_error("Host test finished at requested frame boundary");
    if(!preview.control && !(frames%8) && std::getenv("NX2_TEST_STOP_FILE")){
        if(auto* request=std::fopen("stop-test.txt","rb")){
            std::fclose(request);
            throw std::runtime_error("Host test finished at requested frame boundary");
        }
    }
    std::printf("Display sample %u, %zu pixels outside the two clear colors\n",frames,content);
    if(preview.control)sampleTestButtons(frames,command&0xffff);
    else sampleTestButtons(frames);
    // A visual controller test needs each new guest frame. Avoid changing
    // disk capture frequency if its shared-memory transport isn't available.
    if(skipGpu && frames%4==0)std::fflush(stdout);
    static const bool dense=std::getenv("NX2_TEST_PREVIEW_EVERY_FRAME") &&
                            std::getenv("NX2_TEST_PREVIEW_MAP");
    if(std::getenv("NX2_TEST_BUTTONS") && (dense || frames%4==0) && content){
        // During long playback tests the controller harness needs the
        // frame counter often but can sample the image much less often.
        static bool sparse=false;
        if(!dense && !sparse && frames%32==0 && std::getenv("NX2_TEST_SONG_SOAK")){
            if(auto* request=std::fopen("sparse-test.txt","rb")){
                sparse=true;
                std::fclose(request);
            }
        }
        if((dense && preview.view) || (frames%4==0 && (!sparse || frames%40==0))){
            preview.publish(pixels);
        }
        if(frames%4==0)std::fflush(stdout);
    }
    if(std::getenv("NX2_TEST_PAIR") && packet>=8 && (frames%4==0 || frames%4==1)){
        if(auto* f=std::fopen((frames&1)?"odd.rgba":"even.rgba","wb")){
            std::fwrite(pixels,4,w*h,f);std::fclose(f);
        }
    }
    if(content){
        static unsigned capture=0;
        if(++capture<=5 || capture==24 || capture==90 || capture==250 || capture==450 || capture==750 || capture==1000 || capture==1100 || capture==1200 || capture==1300 || capture==1500 || capture==1800 || capture==2000 || (capture>2000 && capture%250==0)){
            char name[64];std::snprintf(name,sizeof(name),"scene-%u.rgba",capture);
            if(auto* f=std::fopen(name,"wb")){std::fwrite(pixels,4,w*h,f);std::fclose(f);}
        }
    }
    return true;
}
extern "C" void band3_install_module();

namespace {
unsigned long long entries=0;
unsigned long long callBudget=600'000'000;
unsigned long long traceStride=1;
std::array<const char*,40> tail{};
const char* stopBefore=nullptr;
uint8_t* guestBase=nullptr;
PPCContext* current=nullptr;
void lastCalls(){
    std::puts(traceStride==1?"Last guest entries":"Last sampled guest entries");
    const auto count=entries/traceStride;
    for(auto i=count>tail.size()?count-tail.size()+1:1;i<=count;++i)
        std::printf("  %llu %s\n",i*traceStride,tail[i%tail.size()]);
}
LONG WINAPI onError(EXCEPTION_POINTERS* error){
    const auto& r=*error->ExceptionRecord;
    if(r.ExceptionCode==EXCEPTION_ACCESS_VIOLATION && r.NumberParameters>=2){
        auto offset=r.ExceptionInformation[1]-reinterpret_cast<uintptr_t>(guestBase);
        std::printf("Guest access violation %s at arena offset %llx\n",
                    r.ExceptionInformation[0]?"write":"read",static_cast<unsigned long long>(offset));
        if(current)std::printf("LR %08x r3 %08x r4 %08x r5 %08x r11 %08x\n",
            unsigned(current->lr),current->r3.u32,current->r4.u32,current->r5.u32,current->r11.u32);
    }
    lastCalls();
    std::fflush(stdout);
    return EXCEPTION_EXECUTE_HANDLER;
}
}
extern "C" void nx2_trace_base(uint8_t* p){guestBase=p;}
namespace {
// Long, private song-load diagnostics. Keep the default host budget for
// ordinary smoke tests. Do not collect song bytes or other guest values.
bool extendedLoad=false;
void reportLoad(const char* name,uint32_t caller){
    // A spinner alone cannot tell us which panel dependency is still
    // being polled. Record the checks reached, never their input data.
    static bool loading=false;
    static unsigned lastReport=0, checks=0;
    if(loading){
        switch(caller){
        case 0x82694f84: checks|=1;break;   // game panel checks UI load
        case 0x82694fcc: checks|=2;break;   // active screen membership
        case 0x82694fe8: checks|=4;break;   // director readiness
        case 0x8228dc10: checks|=8;break;   // director waits for wardrobe
        case 0x82695050: checks|=16;break;  // game waits for wardrobe
        case 0x82695074: checks|=32;break;  // create game
        case 0x8269507c: checks|=64;break;  // game readiness
        default:break;
        }
        if(*name=='G' && !std::strcmp(name,"GamePanel__PollForLoading")){
            const auto frame=lastFrame.load();
            if(frame-lastReport>=300){
                std::printf("Panel checks through frame %u  UI=%d screen=%d director=%d wardrobe=%d create=%d ready=%d\n",
                    frame,!!(checks&1),!!(checks&2),!!(checks&4),!!(checks&24),!!(checks&32),!!(checks&64));
                checks=0;lastReport=frame;
            }
        }
    }
    if(*name!='G' && *name!='B' && *name!='M' && *name!='S')return;
    if(std::strcmp(name,"GamePanel__Load") && std::strcmp(name,"GamePanel__FinishLoad") &&
       std::strcmp(name,"Game__LoadSong") && std::strcmp(name,"BandPreloadPanel__Load") &&
       std::strcmp(name,"BeatMaster__Load") && std::strcmp(name,"SongData__Load") &&
       std::strcmp(name,"MasterAudio__Load"))return;
    if(!std::strcmp(name,"GamePanel__Load")){loading=true;lastReport=lastFrame.load();checks=0;}
    if(!std::strcmp(name,"GamePanel__FinishLoad"))loading=false;
    std::printf("Load phase at frame %u  %s\n",lastFrame.load(),name);
}
}
// Check the relationship between the original reader, the first music
// receiver, and the wall clock without retaining any sample data.
REX_EXTERN(__imp__StandardStream__PollStream);
REX_EXTERN(StandardStream__PollStream){
    using namespace band3::nx2;
    using Clock=std::chrono::steady_clock;
    using U=uint32_t;
    const U stream=ctx.r3.u32;
    __imp__StandardStream__PollStream(ctx,base);
    static const bool monitor=std::getenv("NX2_TEST_MUSIC_CLOCK")!=nullptr;
    if(!monitor)return;
    auto word=[](const uint8_t* p){U x;std::memcpy(&x,p,4);return std::byteswap(x);};
    auto real=[&](const uint8_t* p){return std::bit_cast<float>(word(p));};
    auto* s=guestmem::ServiceBytes(base,stream,0xe4);
    if(!s)return;
    const U state=word(s+0x14),first=word(s+0x20),last=word(s+0x24),rate=word(s+0x2c);
    if(rate<32000 || rate>192000 || first>=last || (first|last)&3 ||
        last-first<16 || last-first>256)return;
    auto* table=guestmem::ServiceBytes(base,first,4);
    if(!table || !word(table) || word(table)>0xfffe7fd0)return;
    auto* receiver=guestmem::ServiceBytes(base,word(table)+0x18008,36);
    if(!receiver)return;
    const U n=word(receiver),queued=word(receiver+4),sent=word(receiver+20);
    const U cursor=word(receiver+32),decoded=word(s+0xa4);
    if(!n || n>1024 || cursor>=n*49152)return;
    const auto now=Clock::now();
    static const auto begin=now;
    static auto report=now;
    static U previous{},mode{},before{},submitted{},under{},polls{},late{};
    static uint64_t pos{};
    const bool reset=previous!=stream || state!=mode || sent<submitted || decoded<before;
    if(reset)under=polls=late=0;
    uint64_t bytes=uint64_t(sent-sent%n)*49152+cursor;
    if(sent>=n && bytes>=uint64_t(sent)*49152)bytes-=uint64_t(n)*49152;
    ++polls;
    if(!reset && sent>=n && bytes<pos)++under;
    if(receiver[16] && queued<49152)++late;
    mode=state;previous=stream;before=decoded;submitted=sent;pos=bytes;
    if(!reset && now<report)return;
    std::printf("Music clock at %lld ms frame %u state %u rate %u speed %.3f budget %.4f poll %.2f ms decoded %.1f ms receiver %.1f ms filtered %.1f ms sent %u queued %u wraps %u late %u of %u\n",
        (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now-begin).count(),
        lastFrame.load(),state,rate,real(s+0xa8),real(s+0xe0),real(s+0xc0),
        decoded*1000.0/rate,real(s+0x38)+(bytes>>1)*1000.0/rate,real(s+0x3c),
        sent,queued,under,late,polls);
    report=now+std::chrono::seconds(5);
    std::printf("Music buffer %s\n",MusicBufferSummary().c_str());
}
// Optional input diagnostics for the translated title. Count real gameplay
// callbacks independently of controller state and any instrument encoding.
static bool tracePlaying=false;
#ifdef BAND3_NX2_CHECK_FOLD
extern "C" void nx2_fold_check(const char* name,uint32_t base,int32_t displacement) noexcept {
    static std::atomic<unsigned> reports{};
    if(reports++<200)std::printf("FOLD MISMATCH %s %08x %+d\n",name,base,displacement);
}
#endif
static bool energyBusy=false,energyKnown=false;
static PPCContext energyCall{};
REX_EXTERN(OverdriveMeter__SetEnergy);
// Which translated functions each guest worker enters. Written at exit.
static std::array<std::unordered_map<const char*,uint64_t>,49> workerNames;
static const bool listNames=std::getenv("NX2_TEST_WORKER_NAMES")!=nullptr;
static void writeWorkerNames(){
    if(!listNames)return;
    auto* f=std::fopen("worker-names.txt","w");
    for(unsigned i=0;f && i<workerNames.size();++i)for(auto [n,count]:workerNames[i])
        std::fprintf(f,"%u %08x %s %llu\n",i,i<48?band3::nx2::waitStats.workers[i].start:0,n,(unsigned long long)count);
    if(f)std::fclose(f);
}
REX_EXTERN(GemPlayer__SetAutoplay);
// frame_registers.py lets a caller keep its saved registers to itself unless it
// calls one of these fragments directly. A call through a pointer would break
// that. The list comes from the build, NX2_TEST_FRAGMENTS names it.
static void checkFragment(const char* name,const PPCContext& ctx){
    static const auto fragments=[]{
        std::unordered_set<std::string> names;
        if(const char* path=std::getenv("NX2_TEST_FRAGMENTS")){
            std::ifstream in(path);
            for(std::string line;std::getline(in,line);)names.insert(line);
        }
        return names;
    }();
    if(fragments.empty())return;
    static thread_local std::unordered_map<const char*,bool> known;
    auto [it,fresh]=known.try_emplace(name,false);
    if(fresh)it->second=fragments.contains(name);
    const uint32_t lr=uint32_t(ctx.lr);
    if(!it->second || lr<0x82000004u)return;
    uint32_t call;
    std::memcpy(&call,guestBase+lr-4,4);
    if(__builtin_bswap32(call)==0x4E800421u){
        std::printf("Fragment %s called through a pointer from %08x\n",name,lr);
        it->second=false;
    }
}
// NX2_TEST_ORDER records which functions run, in the order of their first
// call, for tools/hot_order.py. A file "order-next" starts another recording and
// "order-done" writes them all. One map per worker, so nobody needs a lock.
struct OrderEntry {uint32_t first,count;};
static const bool recordOrder=std::getenv("NX2_TEST_ORDER")!=nullptr;
static std::atomic<int> orderBank{-1};
static int orderBanks=0;
static std::array<std::array<std::unordered_map<const char*,OrderEntry>,49>,16> orders;
static void visitOrder(const char* name,const PPCContext& ctx){
    const uint32_t slot=ctx.r13.u32>=0x72000000?(ctx.r13.u32-0x72000000)/0x200000:48;
    if(slot==48){
        static uint32_t polls=0;
        if(!(++polls&0xffff)){
            if(std::remove("order-next")==0 && orderBanks<int(orders.size()))orderBank=orderBanks++;
            if(std::remove("order-done")==0){
                orderBank=-1;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                std::ofstream out("order.txt");
                for(int b=0;b<orderBanks;++b)for(size_t w=0;w<49;++w)for(auto& [n,e]:orders[b][w])
                    out<<b<<' '<<w<<' '<<e.first<<' '<<e.count<<' '<<n<<'\n';
            }
        }
    }
    const int bank=orderBank.load(std::memory_order_relaxed);
    if(bank<0 || slot>48)return;
    auto& names=orders[bank][slot];
    ++names.try_emplace(name,OrderEntry{uint32_t(names.size()),0}).first->second.count;
}
extern "C" void nx2_visit(const char* name,PPCContext& ctx){
    current=&ctx;
    checkFragment(name,ctx);
    if(recordOrder)visitOrder(name,ctx);
    if(listNames){
        const uint32_t slot=ctx.r13.u32>=0x72000000?(ctx.r13.u32-0x72000000)/0x200000:48;
        if(slot<49)++workerNames[slot][name];
    }
    // Drive the overdrive meter through its range without playing notes.
    // Only the value passed to the title's own setter changes.
    if(name[0]=='O' && !std::strcmp(name,"OverdriveMeter__SetEnergy")){
        static const bool sweep=std::getenv("NX2_TEST_ENERGY")!=nullptr;
        if(sweep){
            const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            const double t=double(ms%12000)/12000.;
            ctx.f1.f64=t;
            static long long last{};
            if(ms-last>500){last=ms;std::printf("Test energy %.3f state %d\n",t,ctx.r5.s32);}
            if(!energyBusy){energyCall=ctx;energyKnown=true;}
        }
    }
    // Play every note through the title's own autoplay switch, to see hits.
    if(name[0]=='G' && !std::strcmp(name,"GemPlayer__Poll")){
        static const bool autoplay=std::getenv("NX2_TEST_AUTOPLAY")!=nullptr;
        static bool inside=false;
        if(autoplay && !inside){
            inside=true;
            PPCContext again=ctx;
            again.r4.u64=1;
            GemPlayer__SetAutoplay(again,guestBase);
            current=&ctx;
            inside=false;
        }
    }
    // The title sets the meter only when it changes. Repeat its last call
    // once per picture to show the whole range.
    if(energyKnown && !energyBusy && name[0]=='G' && !std::strcmp(name,"GemPlayer__Poll")){
        energyBusy=true;
        PPCContext again=ctx;
        again.r3=energyCall.r3;again.r4=energyCall.r4;again.r5=energyCall.r5;
        again.r6=energyCall.r6;again.r7=energyCall.r7;again.f1=energyCall.f1;
        OverdriveMeter__SetEnergy(again,guestBase);
        current=&ctx;
        energyBusy=false;
    }
    ++entries;
    if(!(entries&2047) && sampleActive)sampleCallTree();
    if(tracePlaying && ((name[0]=='G' && name[1]=='e' &&
       (!std::strcmp(name,"GemPlayer__FretButtonDown") || !std::strcmp(name,"GemPlayer__Swing") ||
        !std::strcmp(name,"GemPlayer__FretButtonUp") || !std::strcmp(name,"GemTrack__SetFretButtonPressed") ||
        !std::strncmp(name,"GemSmasher__Hit",15))) ||
       (name[0]=='J' && !std::strcmp(name,"JoypadController__ButtonToSlot")))){
        std::printf("Gameplay callback %s %d %d\n",name,ctx.r4.s32,ctx.r5.s32);
    }
    if(!(entries&4095)){lastEntry=name;tick=entries;}
    if(extendedLoad && uint32_t(ctx.lr)==0x82271488 && *name!='_'){
        static bool shown=false;
        if(!shown){shown=true;std::printf("After file cache, entered %s\n",name);}
    }
    // Optional timing runs avoid building a second per-call history or
    // testing symbol names at every guest entry. Keep the watchdog,
    // budget, exception context and exact stop-before-name behavior.
    if(traceStride!=1 && (entries&4095)){
        if(entries>callBudget)throw std::runtime_error("Host function budget reached");
        return;
    }
    const auto index=traceStride==1?entries:entries>>12;
    const unsigned slot=unsigned(index%recent.size());
    recent[slot].store(name,std::memory_order_relaxed);
    latestSlot.store(slot,std::memory_order_relaxed);
    if((name[0]=='r' && ctx.r3.u32>=1048576 && !std::strcmp(name,"rb3_malloc")) || (name[0]=='M' && !std::strcmp(name,"MemHeap__Init")))
        std::printf("Heap request %s %u %08x %08x %08x %08x\n",name,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32,ctx.r7.u32);
    tail[index%tail.size()]=name;
    if(entries<25000 || entries%100000==0 || (name[0]=='r' && !std::strcmp(name,"rb3_main")) ||
       (name[0]=='X' && !std::strcmp(name,"XInput2Sample")) || (name[0]=='_' && !std::strcmp(name,"_CreateThread"))){
        std::printf("%llu %s lr=%08x r3=%08x\n",entries,name,unsigned(ctx.lr),ctx.r3.u32);
        if(entries<100 || entries%128==0)std::fflush(stdout);
    }
    if(extendedLoad)reportLoad(name,static_cast<uint32_t>(ctx.lr));
    if(entries>callBudget)throw std::runtime_error("Host function budget reached");
    if(stopBefore && !std::strcmp(name,stopBefore))
        throw std::runtime_error(std::string("Host boundary ")+name);
}
int main(int argc,char** argv){
    profileSongs=std::getenv("NX2_TEST_GAME_PROFILE")!=nullptr;
    profileMenus=std::getenv("NX2_TEST_MENU_PROFILE")!=nullptr;
    if(profileSongs || profileMenus)gameProfile=std::fopen("profile.bin","wb");
    tracePlaying=std::getenv("NX2_TEST_GUITAR_EVENTS")!=nullptr;
    extendedLoad=std::getenv("NX2_TEST_EXTENDED_LOAD")!=nullptr;
    if(extendedLoad)callBudget=std::getenv("NX2_TEST_SONG_SOAK")?6'000'000'000:1'500'000'000;
    if(argc==2 && std::getenv("NX2_TEST_LIGHT_TRACE"))traceStride=4096;
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX);
    if(std::getenv("NX2_TEST_WATCHDOG")){
        std::thread([]{
            unsigned long long before=0;
            unsigned idle=0;
            for(;;){
                Sleep(1000);
                auto now=tick.load();
                idle=now==before?idle+1:0;
                before=now;
                if(idle>=35){
                    auto* name=lastEntry.load();
                    std::fprintf(stderr,"Host test stalled after frame %u. Last sample %llu %s\n",
                                 lastFrame.load(),now,name?name:"startup");
                    auto end=latestSlot.load();
                    for(unsigned i=1;i<=recent.size();++i){
                        auto* entry=recent[(end+i)%recent.size()].load();
                        if(entry)std::fprintf(stderr,"  %s\n",entry);
                    }
                    std::fflush(stderr);std::_Exit(124);
                }
            }
        }).detach();
    }
    // Sample the title thread's program counter by time. The call profile
    // above counts entries and says little about loops inside one function.
    if(std::getenv("NX2_TEST_TIME_PROFILE")){
        HANDLE owner{};
        DuplicateHandle(GetCurrentProcess(),GetCurrentThread(),GetCurrentProcess(),&owner,
                        THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT,FALSE,0);
        std::thread([owner]{
            auto* out=std::fopen("time.bin","wb");
            const auto start=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            for(unsigned n=0;out;++n){
                std::this_thread::sleep_for(std::chrono::microseconds(3900+n%7*137));
                using namespace band3::nx2;
                const auto mode=activeBackdrop;
                if(mode==Backdrop::off || (mode==Backdrop::stage && !StageChords()))continue;
                CONTEXT c{};
                c.ContextFlags=CONTEXT_FULL;
                if(SuspendThread(owner)==DWORD(-1))break;
                // Mode, sizes and registers, then the top of the stack.
                // The report unwinds it with the executable's own tables.
                struct {uint64_t mode,start,rip,rsp,rbp,rbx,rsi,rdi,r12,r13,r14,r15;uint64_t stack[1536];} row{};
                const bool ok=GetThreadContext(owner,&c);
                if(ok){
                    row.mode=uint64_t(mode);row.start=start;row.rip=c.Rip;row.rsp=c.Rsp;row.rbp=c.Rbp;row.rbx=c.Rbx;
                    row.rsi=c.Rsi;row.rdi=c.Rdi;row.r12=c.R12;row.r13=c.R13;row.r14=c.R14;row.r15=c.R15;
                    for(size_t part=0;part<sizeof row.stack;part+=4096){
                        SIZE_T got{};
                        if(!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(c.Rsp+part),
                                              reinterpret_cast<uint8_t*>(row.stack)+part,4096,&got))break;
                    }
                }
                ResumeThread(owner);
                if(ok)std::fwrite(&row,sizeof row,1,out);
                if(!(n&1023))std::fflush(out);
            }
        }).detach();
    }
    SetUnhandledExceptionFilter(onError);
    if(argc<2||argc>3)return 2;
    if(argc==3)stopBefore=argv[2];
    if(!std::filesystem::is_regular_file(argv[1]))return 3;
    rex::chrono::Clock::set_guest_tick_frequency(50000000);
    band3_install_module();
    auto result=band3::nx2::module->boot(std::filesystem::absolute(argv[1]).lexically_normal());
    rex::thread::ShutdownTimerQueue();
    writeWorkerNames();
    current=nullptr;
    lastCalls();
    std::printf("Host boundary after %llu calls. %s\n",entries,result.c_str());
    if(!entries)return 4;
    if(stopBefore && result!=std::string("Stopped. Host boundary ")+stopBefore)return 5;
    return 0;
}
