// SPDX-License-Identifier: GPL-2.0-only
// Adapted from slopband3 src/Hooks/ui_stack.cpp for the folded title arena.
#include <rex/ppc/context.h>
#include "../guestmem/exports.h"
#include "../startup_log.h"
#include "menu_backdrop.h"
#include "menu_load.h"
#include "load_audio.h"
#include "load_pace.h"
#include "progress.h"
#include <bit>
#include <cstdlib>
#include <cstring>
#include <string>

REX_EXTERN(__imp__LoadMgr__Poll);
REX_EXTERN(__imp__LoadMgr__PollFrontLoader);
REX_EXTERN(__imp__BinStream__ReadEndian);
REX_EXTERN(__imp__SynchronizationEvent__Wait);
REX_EXTERN(__imp__UIManager__PushScreen);
REX_EXTERN(__imp__UIScreen__Enter);
REX_EXTERN(__imp__SongPreview__Start);
REX_EXTERN(UIManager__GotoScreenImpl);

namespace {
using U=uint32_t;
using band3::nx2::guestmem::ServiceBytes;
using band3::nx2::LoadPace;
U previewCount=0;
// TU5 mesh loaders issue separate two- and four-byte reads for each
// component of a vertex. A resident, plain ChunkStream needs only the copy
// and two cursor increments. Never keep a mapping across loader callbacks.
struct ChunkReads {
    unsigned depth{};
    unsigned verified[2]{};
    bool mismatch{};
    uint64_t native{};
};
ChunkReads reads{};
void putWord(uint8_t* p,U value){
    value=std::byteswap(value);
    std::memcpy(p,&value,sizeof(value));
}
bool readPlainChunk(PPCContext& ctx,uint8_t* base){
    using band3::nx2::MenuWord;
    const U stream=ctx.r3.u32,dst=ctx.r4.u32,n=ctx.r5.u32;
    if((n!=2 && n!=4) || !stream || (stream&3) || !dst)return false;
    auto* s=ServiceBytes(base,stream,2232);
    if(!s || s[4] || s[28] || MenuWord(s+8))return false;
    // Fail() is the direct byte load at +28. Other virtual methods may
    // refill, swap, track checksums or signal errors and must run normally.
    const U vt=MenuWord(s);
    if(vt<0x82000000 || vt>=0x84000000 || vt&3)return false;
    const auto* table=ServiceBytes(base,vt,36);
    if(!table || MenuWord(table+16)!=0x827ca3a8 || MenuWord(table+32)!=0x827ca668)return false;
    // Eof() compares the cursor to the low 24 bits of the current
    // descriptor. Decompression writes back the decoded size there.
    // Check the descriptor array and the allocated slot independently.
    const U current=MenuWord(s+2220)-stream,end=MenuWord(s+2224)-stream;
    if(current<52 || current>=end || end>2100 || ((current|end)&3))return false;
    const U available=MenuWord(s+current)&0xffffffu,capacity=MenuWord(s+2108);
    const U data=MenuWord(s+2124),pos=MenuWord(s+2212),total=MenuWord(s+2228);
    if(!data || available>capacity || pos>available || n>available-pos ||
       uint64_t(data)+pos+n>UINT32_MAX || total>UINT32_MAX-n)return false;
    const auto* from=ServiceBytes(base,data+pos,n);
    auto* to=ServiceBytes(base,dst,n);
    if(!from || !to)return false;
    auto overlap=[](const uint8_t* a,U an,const uint8_t* b,U bn){
        return uintptr_t(a)<uintptr_t(b)+bn && uintptr_t(b)<uintptr_t(a)+an;
    };
    if(overlap(to,n,s,2232) || overlap(to,n,table,36) || overlap(to,n,from,n) ||
       overlap(from,n,s,2232))return false;
    auto& checks=reads.verified[n==4];
#ifdef BAND3_NX2_FULL_HOST
    static const bool checkAll=std::getenv("NX2_TEST_COMPARE_CHUNKS")!=nullptr;
#else
    constexpr bool checkAll=false;
#endif
    if(checkAll || checks<64){
        uint8_t expected[4]{};
        std::memcpy(expected,from,n);
        __imp__BinStream__ReadEndian(ctx,base);
        if(ctx.r3.u64!=dst || ctx.r4.u64!=data+pos || MenuWord(s+2212)!=pos+n ||
           MenuWord(s+2228)!=total+n || std::memcmp(to,expected,n))reads.mismatch=true;
        else ++checks;
        return true;
    }
    if(n==4)std::memcpy(to,from,4);
    else std::memcpy(to,from,2);
    putWord(s+2212,pos+n);
    putWord(s+2228,total+n);
    ctx.r3.u64=dst;
    ctx.r4.u64=data+pos;
    ctx.r10.u64=pos+n;
    ctx.r11.u64=0;
    ctx.cr6.compare<int32_t>(n,0,ctx.xer);
    ctx.cr0.compare<uint32_t>(0,0,ctx.xer);
    ++reads.native;
    return true;
}
U field(uint8_t* base,U addr,U offset){
    if(!addr || addr>UINT32_MAX-offset-3)return 0;
    auto* p=ServiceBytes(base,addr+offset,4);
    if(!p)return 0;
    return U(p[0])<<24|U(p[1])<<16|U(p[2])<<8|U(p[3]);
}
std::string screenName(uint8_t* base,U obj){
    const U name=field(base,obj,0x18);
    if(name && name<=UINT32_MAX-64){
        if(auto* p=ServiceBytes(base,name,64)){
            for(unsigned i=0;i<64;++i){
                const auto c=p[i];
                if(i && !c)return {reinterpret_cast<const char*>(p),i};
                if(!((c>='a' && c<='z')||(c>='0' && c<='9')||c=='_'))break;
            }
        }
    }
    return "(unnamed)";
}

// TU5 SystemPoll calls LoadMgr::Poll once a frame. Poll copies the configured
// time slice at +16 to its working limit at +20, checks it between jobs and
// drains its own queue in order. During a known menu goto, lend it as much as
// fits beside the picture, so the menus keep moving. A long load gets a larger
// slice after that.
LoadPace pace;
struct MenuLoadSlice {
    static constexpr U manager=0x82e06e38, caller=0x825102e8;
    static constexpr U normal=std::bit_cast<U>(10.f), busy=std::bit_cast<U>(24.f);
    uint8_t* setting=nullptr;
    U lent=busy;
    void store(U value)const{
        setting[0]=uint8_t(value>>24);setting[1]=uint8_t(value>>16);
        setting[2]=uint8_t(value>>8);setting[3]=uint8_t(value);
    }
    MenuLoadSlice(uint8_t* base,U obj,U lr){
        using namespace band3::nx2;
        if(!fastMenus || obj!=manager || lr!=caller)return;
        auto translate=[&](U addr,size_t n){return ServiceBytes(base,addr,n);};
        const auto* ui=translate(menuManagerAddress,0x34);
        const bool longLoad=IsLoadingMenu(LoadingDestination(ui,translate));
        if(!longLoad && !GoingTo(ui,translate,"part_difficulty_screen"))return;
        auto* p=ServiceBytes(base,obj+16,12);
        if(!p || MenuWord(p)!=normal)return;
        const U front=MenuWord(p+8);
        if(!front || front==manager+24 || (front&3))return;
#ifdef BAND3_NX2_FULL_HOST
        static const bool legacy=std::getenv("NX2_TEST_BUSY_LOAD")!=nullptr;
#else
        constexpr bool legacy=false;
#endif
        if(!legacy && pace.smooth(LoadPace::Clock::now()))lent=std::bit_cast<U>(pace.slice);
        else if(!longLoad)return;
        setting=p;
        store(lent);
    }
    ~MenuLoadSlice(){
        // A loader callback may have changed its own configuration.
        if(setting && band3::nx2::MenuWord(setting)==lent)store(normal);
    }
};
}

REX_EXTERN(SynchronizationEvent__Wait){
    // TU5 runs the warning movie on a cooperative worker during App init.
    // Limit spinner updates after a frame is visible. Keep the title's
    // interruptible event, so suspend and shutdown can wake it immediately.
    // Only the post-draw movie wait in the running state is eligible.
    constexpr U postDraw=0x82741948, intervalMs=80;
    const U splash=ctx.r31.u32;
    if(ctx.lr==postDraw && band3::nx2::fastMenus && ctx.r4.u32 && ctx.r4.u32<intervalMs &&
       splash && splash<=UINT32_MAX-151 && ctx.r3.u32==splash+144 &&
       field(base,splash,148)==5 && field(base,splash,80) &&
       (field(base,splash,92)>>24)==1 && !(field(base,splash,12)>>24)){
        auto waitMs=band3::nx2::progress.nextWarningInterval();
#ifdef BAND3_NX2_FULL_HOST
        if(std::getenv("NX2_TEST_WARNING_80"))waitMs=intervalMs;
#endif
        ctx.r4.u64=waitMs;
    }
    __imp__SynchronizationEvent__Wait(ctx,base);
}

REX_EXTERN(LoadMgr__Poll){
    band3::nx2::LoadAudioCheckpoint();
    {
        MenuLoadSlice slice(base,ctx.r3.u32,U(ctx.lr));
        struct Loading {
            Loading(){++reads.depth;}
            ~Loading(){--reads.depth;}
        } loading;
        __imp__LoadMgr__Poll(ctx,base);
    }
    band3::nx2::LoadAudioCheckpoint();
}

// TU5 may spend longer than the entire PCM queue in a single script
// during the transition out of a song. Only yield to the existing mixer
// between completed object visits. Never run the full scheduler here.
extern "C" void band3_stage_objects(){
    using namespace band3::nx2;
    if(!fastMenus || !inSong || reads.depth || nativeRasterThread || !mixerPoll)return;
    static thread_local unsigned visits{};
    static thread_local bool inside{};
    if(inside || (++visits & 127u))return;
    struct Guard {
        Guard(){inside=true;}
        ~Guard(){inside=false;}
    } guard;
    LoadAudioCheckpoint();
}

REX_EXTERN(LoadMgr__PollFrontLoader){
    // TU5 PollUntilLoaded bypasses Poll and can run many synchronous jobs.
    // Wait for the outer job to pop its heap and restore the manager's
    // current loader. Don't enter the native chunk-read scope here.
    static thread_local unsigned depth{};
    struct Job {
        Job(){++depth;}
        ~Job(){--depth;}
    } job;
    const bool sync=ctx.lr==0x827bf668 && ctx.r3.u32==MenuLoadSlice::manager &&
                    depth==1 && !reads.depth && band3::nx2::fastMenus && !band3::nx2::inSong;
    __imp__LoadMgr__PollFrontLoader(ctx,base);
    if(sync && !band3::nx2::inSong)band3::nx2::LoadAudioCheckpoint();
}

REX_EXTERN(BinStream__ReadEndian){
    if(reads.depth && band3::nx2::fastMenus && !band3::nx2::inSong &&
       !reads.mismatch && readPlainChunk(ctx,base))return;
    __imp__BinStream__ReadEndian(ctx,base);
}

REX_EXTERN(UIManager__PushScreen){
    const U ui=ctx.r3.u32, screen=ctx.r4.u32;
    // Popping is deferred to UIManager::Poll. Pushing before it completes
    // cancels that pop and leaves the dismissed screen underneath the new
    // dialog. Replace the top in this case, preserving the screen below.
    if(!ui || !screen || field(base,ui,0x10)!=3){
        __imp__UIManager__PushScreen(ctx,base);
        return;
    }
    band3::nx2::startupLog.note("Replaced pending pop of "+screenName(base,field(base,ui,0x2c))+
        " with "+screenName(base,screen));
    PPCContext call=ctx;
    call.r5.u64=call.r6.u64=0;
    UIManager__GotoScreenImpl(call,base);
}

REX_EXTERN(UIScreen__Enter){
    const auto name=screenName(base,ctx.r3.u32);
    if(name=="intro_movie_screen" && !reads.depth)reads={};
    if(name=="game_screen" || name=="song_select_screen")
        band3::nx2::startupLog.note("Menu chunk reads native "+std::to_string(reads.native)+
            ", checked "+std::to_string(reads.verified[0]+reads.verified[1])+
            (reads.mismatch?", disabled after mismatch":""));
    band3::nx2::EnterBackdrop(name);
    if(band3::nx2::fastMenus && (name=="intro_movie_screen" || name=="splash_screen" ||
       name=="song_select_enter_screen" || name=="part_difficulty_screen" ||
       name=="preloading_screen"))band3::nx2::PrepareMenuAudio();
    if(name=="song_select_screen")previewCount=0;
    band3::nx2::LoadAudioCheckpoint();
    band3::nx2::startupLog.note("Entering "+name+band3::nx2::progress.mark(name));
    __imp__UIScreen__Enter(ctx,base);
    band3::nx2::LoadAudioCheckpoint();
}

REX_EXTERN(SongPreview__Start){
    // TU5 MusicLibrary::CheckSongPreview submits the automatic audio
    // request after committing its selection and timer.
    constexpr U kLibraryAutoPreviewReturn=0x8253bda0;
    if(ctx.lr==kLibraryAutoPreviewReturn){
        // Sparse progress markers distinguish a responsive list from
        // a stalled transition without writing a log entry on each row.
        ++previewCount;
        if(!(previewCount&(previewCount-1)))
            band3::nx2::startupLog.note("Music Library preview requests "+std::to_string(previewCount));
        if(!band3::nx2::songPreviews)return;
    }
    __imp__SongPreview__Start(ctx,base);
}
