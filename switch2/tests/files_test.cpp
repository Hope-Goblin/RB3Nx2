// SPDX-License-Identifier: GPL-2.0-only
// Uses a disposable, synthetic file tree supplied by files_run.py. Optional
// argv[2] selects a read-only sample of an archive in a separate local tree.
#include "guest/files.h"
#include "guest/load_audio.h"
#include "guest/events.h"
#include "guest/save_data.h"
#include "guestmem/arena.h"
#include "image/metadata.h"
#include "image/xex.h"
#include <rex/ppc/context.h>
#include <array>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <thread>
#include <vector>

namespace band3::nx2 {
REX_EXTERN(__imp__NtCreateEvent);
REX_EXTERN(__imp__NtWaitForSingleObjectEx);
REX_EXTERN(__imp__NtCreateFile);
REX_EXTERN(__imp__NtOpenFile);
REX_EXTERN(__imp__ObCreateSymbolicLink);
REX_EXTERN(__imp__ObDeleteSymbolicLink);
REX_EXTERN(__imp__NtReadFile);
REX_EXTERN(__imp__NtWriteFile);
REX_EXTERN(__imp__NtReadFileScatter);
REX_EXTERN(__imp__NtQueryVolumeInformationFile);
REX_EXTERN(__imp__NtFlushBuffersFile);
REX_EXTERN(__imp__NtQueryInformationFile);
REX_EXTERN(__imp__NtSetInformationFile);
REX_EXTERN(__imp__NtQueryFullAttributesFile);
REX_EXTERN(__imp__NtClose);
}

namespace {
using namespace band3::nx2;
using U=std::uint32_t;
using D=std::uint64_t;
namespace fs=std::filesystem;
constexpr U success=0, invalidHandle=0xc0000008u, eof=0xc0000011u;
constexpr U stack=0x10000u, out=stack+0x100, attrs=stack+0x120, name=stack+0x140;
constexpr U text=stack+0x200, ios=stack+0x500, info=stack+0x580, where=stack+0x600;
constexpr U dest=0xa0030000, alias=0xc0030000;
constexpr U segments=stack+0x700, zeroTimeout=stack+0x710, page=4096;
constexpr U third=0x40070000, pending=0x103, timeout=0x102;
constexpr U committedEnd=stack+4096;
constexpr U rootDir=0xfffffffdu, readAccess=0x80000000u, writeAccess=0x40000000u;
constexpr U synchronous=0x20u, fileOpen=1, positionClass=14, networkOpen=34;
constexpr auto filePath="game:\\gen\\sample.bin";

struct Fixture {
    guestmem::Arena arena;
    PPCContext ctx{};
    Fixture(){
        assert(arena.Reserve());
        assert(arena.Commit(stack,4096) && arena.Commit(dest,8192));
        ctx.r1.u64=stack;
    }
    uint8_t* ptr(U addr,size_t bytes) {
        auto* p=arena.Translate(addr,bytes);assert(p);return p;
    }
    template<class T=U> T get(U addr) {
        T val{};
        std::memcpy(&val,ptr(addr,sizeof(T)),sizeof(T));
        return std::byteswap(val);
    }
    void put(U addr,U val) {
        auto word=std::byteswap(val);
        std::memcpy(ptr(addr,4),&word,4);
    }
    void put64(U addr,D val) {
        auto word=std::byteswap(val);
        std::memcpy(ptr(addr,8),&word,8);
    }
    U call(PPCFunc* fn,U a=0,U b=0,U c=0,U d=0,U e=0,U f=0,U g=0,U h=0,U i=0){
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;
        ctx.r7.u64=e;ctx.r8.u64=f;ctx.r9.u64=g;ctx.r10.u64=h;
        put(stack+0x54,i);
        fn(ctx,arena.Base());
        return ctx.r3.u32;
    }
    void path(std::string_view value) {
        assert(value.size()<512);
        put(attrs,rootDir);put(attrs+4,name);put(attrs+8,0x40);
        // X_ANSI_STRING carries a byte length and maximum length. Preserve a
        // sentinel after the counted bytes so an accidental C-string read fails.
        U count=U(value.size());
        put(name,(count<<16)|count);put(name+4,text);
        std::memcpy(ptr(text,count),value.data(),count);
        *ptr(text+count,1)='!';
    }
    U create(U access=readAccess,U disposition=fileOpen,U options=synchronous){
        return call(__imp__NtCreateFile,out,access,attrs,ios,0,0,1,disposition,options);
    }
    U open(){return call(__imp__NtOpenFile,out,readAccess,attrs,ios,synchronous);}
    U read(U file,U bytes,U address=dest,U offset=0){
        return call(__imp__NtReadFile,file,0,0,0,ios,address,bytes,offset);
    }
    U close(U file){return call(__imp__NtClose,file);}
    U event(bool manual=false) {
        assert(call(__imp__NtCreateEvent,out,0,manual?0:1,0)==success);
        return get(out);
    }
    U poll(U event) {
        put64(zeroTimeout,0);
        return call(__imp__NtWaitForSingleObjectEx,event,0,0,zeroTimeout);
    }
    D cursor(U file) {
        put64(info,~D(0));
        assert(call(__imp__NtQueryInformationFile,file,ios,info,8,positionClass)==success);
        assert(get(ios)==success && get(ios+4)==8);
        return get<D>(info);
    }
    void seek(U file,D at) {
        put64(info,at);
        assert(call(__imp__NtSetInformationFile,file,ios,info,8,positionClass)==success);
        assert(cursor(file)==at);
    }
    void check_size(U file,D expected) {
        put(info+56,0x12345678u);
        assert(call(__imp__NtQueryFullAttributesFile,attrs,info)==success);
        assert(get<D>(info+40)==expected && get(info+56)==0x12345678u);
        put64(info+40,~D(0));
        assert(call(__imp__NtQueryInformationFile,file,ios,info,56,networkOpen)==success);
        assert(get(ios)==success && get(ios+4)==56 && get<D>(info+40)==expected);
        assert(get(info+56)==0x12345678u);
    }
};

void synthetic(Fixture& f,const fs::path& root) {
    f.path(filePath);
    assert(f.open()!=success);
    assert(BindFiles(f.arena,root));
    assert(!BindFiles(f.arena,root));
    assert(f.call(__imp__ObDeleteSymbolicLink,name)==0xc0000034u);
    assert(f.call(__imp__ObCreateSymbolicLink,name,name)==0xc0000022u);
    assert(f.call(__imp__ObDeleteSymbolicLink,0)==0xc000000du);
    assert(f.call(__imp__ObCreateSymbolicLink,name,0)==0xc000000du);
    assert(f.create()==success);
    const auto first=f.get(out);
    assert(first && first!=0xffffffffu && f.get(ios)==success);
    assert(f.open()==success);
    const auto second=f.get(out);
    assert(second && second!=first);
    f.check_size(first,1284);
    assert(f.cursor(first)==0 && f.cursor(second)==0);
    std::memset(f.ptr(alias,8192),0x55,8192);
    assert(f.read(first,260)==success && f.get(ios)==success && f.get(ios+4)==260);
    for(U i=0;i<260;++i)assert(*f.ptr(alias+i,1)==uint8_t(i));
    assert(*f.ptr(alias+260,1)==0x55 && f.cursor(first)==260 && f.cursor(second)==0);
    f.seek(first,1279);
    assert(f.read(first,80,alias)==success && f.get(ios+4)==5);
    assert(*f.ptr(dest,1)==0xff && f.get(dest+1)==0x11223344);
    assert(f.cursor(first)==1284 && f.read(first,1)==eof);
    assert(f.get(ios)==eof && !f.get(ios+4));
    f.put64(where,250);
    assert(f.read(second,12,dest,where)==success && f.get(ios+4)==12);
    assert(f.get(alias)==0xfafbfcfd && f.get(alias+8)==0x02030405);
    f.seek(second,34);
    // The file service must reject protected destinations even when the
    // underlying pages exist. Check the mirrored image view as well.
    constexpr U table=image::kImageBase+image::kImageSize;
    for(U at:{image::kGuestHeader,image::kModuleVariable,image::kImageBase,
              table,table+0x10000000u,image::kImageBase+0x10000000u}){
        assert(f.arena.Commit(at,4));
        f.put(at,0xd00df00du);
        assert(f.read(second,4,at)!=success);
        assert(f.get(at)==0xd00df00du);
        assert(f.call(__imp__NtQueryFullAttributesFile,attrs,at)!=success);
        assert(f.get(at)==0xd00df00du);
    }
    assert(f.read(second,0,0)==success && f.get(ios)==success && f.get(ios+4)==0);
    assert(f.read(second,0xffffffffu,alias)!=success);
    assert(f.read(second,4,0xfffffffdu)!=success);
    assert(f.read(second,16,dest+8192-4)!=success);
    assert(f.read(second,1,dest,committedEnd-4)!=success);
    assert(f.call(__imp__NtReadFile,second,0,0,0,committedEnd-4,dest,4,0)!=success);
    assert(f.call(__imp__NtReadFile,second,1,0,0,ios,dest,4,0)!=success);
    assert(f.call(__imp__NtReadFile,second,0,0x80000,0,ios,dest,4,0)!=success);
    assert(f.cursor(second)==34);
    assert(f.call(__imp__NtQueryInformationFile,second,ios,info,55,networkOpen)!=success);
    assert(f.call(__imp__NtQueryInformationFile,second,ios,committedEnd-4,8,positionClass)!=success);
    assert(f.call(__imp__NtSetInformationFile,second,ios,info,7,positionClass)!=success);
    assert(f.call(__imp__NtSetInformationFile,second,ios,info,56,networkOpen)!=success);
    assert(f.call(__imp__NtQueryFullAttributesFile,attrs,committedEnd-48)!=success);
    assert(f.call(__imp__NtOpenFile,out,readAccess,committedEnd-4,ios,synchronous)!=success);
    assert(f.create(writeAccess)!=success);
    assert(f.get(ios)==0xc0000022u && f.get(ios+4)==0 && f.get(out)==0xffffffffu);
    assert(f.create(readAccess,fileOpen,0x1000u)!=success); // FILE_DELETE_ON_CLOSE
    assert(f.create(readAccess,fileOpen,1)!=success); // FILE_DIRECTORY_FILE
    f.ctx.r1.u64=0xfffffff0u;
    assert(f.create()!=success);
    f.ctx.r1.u64=stack;
    f.path("game:\\new.bin");
    assert(f.create(writeAccess,2)!=success);
    for(auto bad:{"game:\\..\\outside.bin","game:\\gen\\..\\gen\\sample.bin",
                  "host:\\gen\\sample.bin","game:\\missing.bin","game:\\gen"}){
        f.path(bad);
        assert(f.open()!=success);
    }
    f.path(filePath);
    constexpr U literal=image::kImageBase+0x1000;
    for(const char* path:{"D:\\gen\\sample.bin","\\??\\d:\\gen\\sample.bin","d:/gen/sample.bin"}){
        f.path(path);
        assert(f.open()==success);
        assert(f.close(f.get(out))==success);
    }
    for(const char* path:{"D:\\..\\outside.bin","\\??\\C:\\gen\\sample.bin","d:\\\\gen\\sample.bin"}){
        f.path(path);
        assert(f.open()!=success);
    }
    f.path(filePath);
    constexpr U tableAddress=image::kImageBase+image::kImageSize;
    for(U a:{literal,tableAddress}){
        assert(f.arena.Commit(a,4096));
        std::memcpy(f.ptr(a,std::strlen(filePath)),filePath,std::strlen(filePath));
        f.put(name+4,a);
        if(a==literal){
            assert(f.open()==success);
            assert(f.close(f.get(out))==success);
        }else assert(f.open()!=success);
    }
    f.path(filePath);
    *f.ptr(text+6,1)=0;
    assert(f.open()!=success);
    f.path(filePath);
    f.put(attrs,0x12345);
    assert(f.open()!=success);
    f.path(filePath);
    f.put(name+4,committedEnd-2);
    assert(f.open()!=success);
    f.path(filePath);
    f.put(name,0x00140001);
    assert(f.open()!=success);
    assert(f.close(first)==success && f.close(first)==invalidHandle);
    assert(f.read(first,2)==invalidHandle);
    assert(f.read(second,4)==success && f.get(alias)==0x22232425);
    UnbindFiles();
    assert(f.read(second,1)!=success && f.close(second)!=success);
    std::puts("PASS read-only PPC file imports, two cursors, EOF, folded buffer, status blocks, path and bounds rejection");
}

void streaming(Fixture& f,const fs::path& root) {
    assert(BindFiles(f.arena,root));
    assert(f.arena.Commit(third,page));
    f.path("game:\\gen\\scatter.bin");
    assert(f.create()==success);
    const U file=f.get(out);
    const U ev=f.event();
    assert(f.poll(ev)==timeout);
    assert(f.call(__imp__NtFlushBuffersFile,file,ios)==success);
    assert(!f.get(ios) && !f.get(ios+4));
    assert(f.call(__imp__NtFlushBuffersFile,ev,ios)==invalidHandle);
    const auto query=[&](U type,U bytes,U target=info) {
        return f.call(__imp__NtQueryVolumeInformationFile,file,ios,target,bytes,type);
    };
    f.put(info+24,0xabcdef12);
    assert(query(3,24)==success && f.get(ios+4)==24);
    assert(f.get<D>(info)==fs::space(root).capacity/4096 && !f.get<D>(info+8));
    assert(f.get(info+16)==8 && f.get(info+20)==512 && f.get(info+24)==0xabcdef12);
    assert(query(4,8)==success && f.get(ios+4)==8 && (f.get(info+4)&2u));
    assert(query(5,16)==success && f.get(ios+4)==16 && (f.get(info)&0x80000u));
    assert(f.get(info+4)==255 && f.get(info+8)==4 && !std::memcmp(f.ptr(info+12,4),"game",4));
    assert(query(1,24)==success && f.get(ios+4)==17 && !f.get(info+12));
    assert(query(3,23)!=success && query(3,24,committedEnd-20)!=success && query(2,24)!=success);

    // Reverse two physical pages, then use an ordinary virtual guest page.
    f.put(segments,alias+page);f.put(segments+4,dest);f.put(segments+8,third);
    std::memset(f.ptr(third,page),0x7f,page);
    constexpr U request=2*page+23;
    // The receiver uses a separate PPC context. After its wait completes it
    // must see the complete IOSB and all pages without polling the file API.
    f.put64(zeroTimeout,D(-20'000'000LL));
    std::thread receiver([&]{
        PPCContext waiter{};
        waiter.r3.u64=ev;
        waiter.r6.u64=zeroTimeout;
        __imp__NtWaitForSingleObjectEx(waiter,f.arena.Base());
        assert(waiter.r3.u32==success);
        assert(f.get(ios)==success && f.get(ios+4)==request);
        assert(f.get(dest+page)==0x11111111 && f.get(alias)==0x22222222);
        assert(f.get(third+19)==0x33333333);
    });
    static unsigned audio=0;
    mixerPoll=[](){++audio;};
    assert(f.call(__imp__NtReadFileScatter,file,ev,1,0,ios,segments,request)==success);
    mixerPoll=nullptr;
    assert(audio==2);
    receiver.join();
    assert(f.poll(ev)==timeout);
    assert(f.get(ios)==success && f.get(ios+4)==request && f.cursor(file)==request);
    assert(f.get(dest+page)==0x11111111 && f.get(alias)==0x22222222);
    assert(f.get(third+19)==0x33333333 && f.get(third+23)==0x7f7f7f7f);
    // A bad second segment must not partially write the first one or signal.
    f.put64(where,0);
    f.put(dest+page,0xdec0ded0);
    for(U invalid:{committedEnd-8,image::kGuestHeader,image::kImageBase,0xfffffff0u}){
        f.put(segments+4,invalid);
        assert(f.call(__imp__NtReadFileScatter,file,ev,0,0,ios,segments,request,where)!=success);
        assert(f.get(dest+page)==0xdec0ded0 && f.poll(ev)==timeout && f.cursor(file)==request);
    }
    assert(f.call(__imp__NtReadFileScatter,file,ev,0,0,ios,committedEnd-4,request)!=success);
    assert(f.call(__imp__NtReadFileScatter,file,ev,0,0,ios,segments,UINT32_MAX)!=success);
    assert(f.call(__imp__NtReadFile,file,ev,0x18000,0,ios,alias,4)!=success);
    assert(f.poll(ev)==timeout && f.cursor(file)==request);
    // First page overwrites the descriptor array. The original second
    // descriptor must remain in effect. Also exercises contiguous SD reads.
    f.put(dest,dest);f.put(dest+4,alias+page);
    assert(f.call(__imp__NtReadFileScatter,file,ev,0,0,ios,dest,2*page,where)==success);
    assert(f.get(dest)==0x11111111 && f.get(dest+page)==0x22222222 && f.poll(ev)==success);
    f.put(segments+4,dest);
    assert(f.call(__imp__NtReadFileScatter,file,ev,0,0,ios,segments,2*page)==success);
    assert(f.get(ios+4)==page+37 && f.get(dest+33)==0x44444444 && f.poll(ev)==success);
    assert(f.call(__imp__NtReadFile,file,ev,0,0,ios,alias,4)==eof);
    assert(f.get(ios)==eof && !f.get(ios+4) && f.poll(ev)==success);
    assert(f.call(__imp__NtReadFileScatter,file,ev,0,0,ios,0,0)==success);
    assert(f.get(ios)==success && !f.get(ios+4) && f.poll(ev)==success);
    assert(f.close(ev)==success);
    assert(f.call(__imp__NtReadFile,file,ev,0,0,ios,alias,4,where)==invalidHandle);
    assert(f.cursor(file)==3*page+37 && f.close(file)==success);

    // SDK asynchronous opens with completion events return STATUS_PENDING.
    // The IOSB and data are complete before the caller observes the signal.
    assert(f.create(readAccess,fileOpen,0)==success);
    const U asyncFile=f.get(out),manual=f.event(true);
    assert(f.call(__imp__NtReadFile,asyncFile,manual,0,0,ios,dest,4)==pending);
    assert(f.poll(manual)==success && f.poll(manual)==success);
    assert(!f.get(ios) && f.get(ios+4)==4 && f.get(dest)==0x11111111);
    assert(f.call(__imp__NtReadFileScatter,asyncFile,manual,0,0,ios,segments,request,where)==pending);
    assert(f.poll(manual)==success && !f.get(ios) && f.get(ios+4)==request);
    assert(f.close(asyncFile)==success && f.close(manual)==success);
    UnbindFiles();
    std::puts("PASS scatter reads, descriptor validation, event completion, volume properties and read-only flush");
}

void settings(Fixture& f,const fs::path& root) {
    assert(BindFiles(f.arena,root));
    constexpr U rw=readAccess|writeAccess,denied=0xc0000022u,full=0xc000007fu;
    auto write=[&](U file,U amount,U at=0,U source=dest,U event=0){
        return f.call(__imp__NtWriteFile,file,event,0,0,ios,source,amount,at);
    };
    for(auto bad:{"game:\\gen\\sample.bin","game:\\dx_settings.dta.bak","game:\\.\\dx_settings.dta",
                  "game:\\..\\dx_settings.dta","game:\\dir\\dx_settings.dta","host:\\dx_settings.dta",
                  "game:\\gen\\..\\dx_values.dta","D:\\game:\\dx_modifiers.dta","dx_anything.dta"}){
        f.path(bad);
        assert(f.create(rw,5)==denied && f.get(out)==UINT32_MAX);
    }
    f.path("game:\\dx_settings.dta");
    assert(f.open()!=success && f.create(rw,4)!=success);
    assert(f.create(readAccess,5)==denied && f.create(rw,3,0x1000)==denied);
    assert(f.create(rw,3)==success && f.get(ios+4)==2);
    U first=f.get(out);
    f.check_size(first,0);
    assert(f.create(rw,2)==0xc0000035u);
    f.put(dest,0x01020304);f.put(dest+4,0x05060708);
    assert(write(first,8)==success && f.get(ios+4)==8 && f.cursor(first)==8);
    f.path("\\??\\D:\\DX_SETTINGS.DTA");
    assert(f.open()==success);
    U second=f.get(out);
    assert(f.cursor(second)==0 && write(second,4)==denied);
    f.check_size(second,8);
    assert(f.read(second,8,third)==success && f.get(third)==0x01020304 && f.get(third+4)==0x05060708);
    f.put64(where,2);
    assert(write(first,4,where)==success && f.cursor(first)==6);
    f.put64(where,UINT64_MAX);
    assert(write(first,4,where)==success && f.cursor(first)==12);
    f.seek(second,0);
    assert(f.read(second,20,third)==success && f.get(ios+4)==12);
    assert(f.get(third)==0x01020102 && f.get(third+4)==0x03040708 && f.get(third+8)==0x01020304);
    f.seek(first,16);
    assert(write(first,4)==success && f.cursor(first)==20);
    assert(f.read(second,8,third)==success && f.get(third)==0 && f.get(third+4)==0x01020304);
    f.put64(where,(1u<<20)-2);
    assert(write(first,4,where)==full && !f.get(ios+4));
    f.put64(where,UINT64_MAX-2);
    assert(write(first,4,where)!=success && write(first,8,committedEnd-4)!=success);
    assert(write(first,4,0,committedEnd-2)!=success && write(first,4,0,dest,0x123456)==invalidHandle);
    assert(f.cursor(first)==20 && f.cursor(second)==20);
    f.put64(info,6);
    assert(f.call(__imp__NtSetInformationFile,second,ios,info,8,20)==denied);
    assert(f.call(__imp__NtSetInformationFile,first,ios,info,8,20)==success);
    f.check_size(second,6);
    assert(f.call(__imp__NtFlushBuffersFile,first,ios)==success);
    assert(f.close(first)==success && f.close(second)==success && write(first,4)==invalidHandle);
    f.path("GAME:/dx_settings.dta");
    assert(f.create(rw,5,0)==success && f.get(ios+4)==3);
    first=f.get(out);
    f.check_size(first,0);
    const U event=f.event();
    assert(write(first,8,0,dest,event)==pending && f.get(ios)==0 && f.get(ios+4)==8);
    assert(f.poll(event)==success && f.close(event)==success && f.close(first)==success);
    f.path("dx_settings.dta");
    assert(f.open()==success);
    second=f.get(out);
    assert(f.read(second,8,third)==success && f.get(third+4)==0x05060708);
    assert(f.close(second)==success);
    f.path("game:\\dx_values.dta");
    assert(f.open()==success);
    second=f.get(out);
    assert(f.read(second,4,third)==success && f.get(third)==0x41424344);
    assert(f.create(4,1)==success);
    first=f.get(out);
    assert(write(first,4)==success && f.cursor(first)==8);
    assert(f.read(second,4,third)==success && f.get(third)==0x01020304);
    assert(f.close(first)==success && f.close(second)==success);
    f.path("game:\\dx_modifiers.dta");
    assert(f.create(rw,2)==success);
    first=f.get(out);
    assert(write(first,8)==success && f.close(first)==success);
    UnbindFiles();
    assert(BindFiles(f.arena,root));
    assert(f.open()!=success);
    f.path("game:\\dx_settings.dta");
    assert(f.open()!=success);
    f.path("game:\\dx_values.dta");
    assert(f.open()==success);
    second=f.get(out);
    f.check_size(second,4);
    assert(f.close(second)==success);
    UnbindFiles();
    std::puts("PASS Deluxe session files, exact paths, copy on write, cursors, bounds, event completion and reset");
}

void savedFiles(Fixture& f,const fs::path& root) {
    // Beside the disc fixture, which must stay unchanged.
    const auto home=root.parent_path()/"saves";
    constexpr U rw=readAccess|writeAccess;
    auto write=[&](U file,U amount){return f.call(__imp__NtWriteFile,file,0,0,0,ios,dest,amount,0);};
    saves::Record pack{};
    pack[3]=1;pack[7]=1;
    std::strcpy(reinterpret_cast<char*>(pack.data()+0x108),"globals");
    auto mount=[&](U flags){return saves::Mount(0,"save",pack,flags).result;};
    assert(saves::Open(home) && BindFiles(f.arena,root));
    f.path("save:\\band.dat");
    assert(f.open()!=success && mount(2)==saves::Result::ok && f.open()!=success);
    assert(f.create(rw,5)==success && f.get(ios+4)==2);
    U first=f.get(out);
    f.put(dest,0x01020304);
    assert(write(first,4)==success);
    // A second handle sees the same bytes before anything reaches the card.
    assert(f.open()==success);
    U second=f.get(out);
    f.check_size(second,4);
    std::vector<uint8_t> disk;
    const auto place=saves::Locate("save:\\band.dat").path;
    assert(!saves::Load(place,disk));
    assert(f.call(__imp__NtFlushBuffersFile,first,ios)==success);
    assert(saves::Load(place,disk) && disk==std::vector<uint8_t>({1,2,3,4}));
    // A save larger than the Deluxe settings limit still fits.
    f.put64(info,(2u<<20)+8);
    assert(f.call(__imp__NtSetInformationFile,first,ios,info,8,20)==success);
    assert(f.close(first)==success && f.close(second)==success);
    assert(fs::file_size(place)==(2u<<20)+8);
    // The package folder and its volume answer free-space checks.
    f.path("save:\\");
    assert(f.create(readAccess,1,synchronous|1)==success);
    U folder=f.get(out);
    assert(f.call(__imp__NtQueryVolumeInformationFile,folder,ios,info,24,3)==success);
    assert(f.get<D>(info+8)*4096==saves::freeBytes);
    assert(f.close(folder)==success);
    f.path("game:\\dx_settings.dta");
    assert(f.create(rw,5)==success);
    first=f.get(out);
    assert(write(first,4)==success && f.close(first)==success);
    f.path("game:\\dx_values.dta");
    assert(f.create(rw,1)==success);
    first=f.get(out);
    assert(write(first,4)==success);
    UnbindFiles(); // closes the open values file with its contents
    saves::Close();
    // Next launch.
    assert(saves::Open(home) && BindFiles(f.arena,root) && mount(3)==saves::Result::ok);
    f.path("save:\\band.dat");
    assert(f.open()==success);
    first=f.get(out);
    f.check_size(first,(2u<<20)+8);
    assert(f.read(first,4,third)==success && f.get(third)==0x01020304 && f.close(first)==success);
    for(auto file:{"game:\\dx_settings.dta","game:\\dx_values.dta"}){
        f.path(file);
        assert(f.open()==success);
        first=f.get(out);
        assert(f.read(first,4,third)==success && f.get(third)==0x01020304 && f.close(first)==success);
    }
    UnbindFiles();
    saves::Close();
    // Without the folder the settings are only the disc copy again.
    assert(BindFiles(f.arena,root));
    f.path("game:\\dx_settings.dta");
    assert(f.open()!=success);
    UnbindFiles();
    std::puts("PASS save files, shared handles, flush, large contents, volume space, settings kept across launches");
}

void local(Fixture& f,const fs::path& root) {
    const auto file=root/"gen"/"main_xbox_8.ark";
    const D bytes=fs::file_size(file);
    assert(bytes>(1ull<<30)+4096 && BindFiles(f.arena,root));
    f.path("game:\\gen\\main_xbox_8.ark");
    assert(f.create()==success);
    U handle=f.get(out);
    f.check_size(handle,bytes);
    std::ifstream reference(file,std::ios::binary);
    assert(reference);
    std::array<char,4096> expected{};
    for(D at:std::array<D,4>{0,(1ull<<30)-2048,(1ull<<30)+128,bytes-expected.size()}){
        reference.seekg(static_cast<std::streamoff>(at));
        assert(reference.read(expected.data(),expected.size()));
        f.put64(where,at);
        assert(f.read(handle,U(expected.size()),dest,where)==success);
        assert(f.get(ios)==success && f.get(ios+4)==expected.size());
        assert(!std::memcmp(f.ptr(alias,expected.size()),expected.data(),expected.size()));
    }
    const auto ev=f.event();
    f.put(segments,third);f.put(segments+4,alias+page);f.put(segments+8,dest);
    constexpr D start=(1ull<<30)-page;
    std::array<char,2*page+53> sample{};
    reference.seekg(start);
    assert(reference.read(sample.data(),sample.size()));
    f.put64(where,start);
    assert(f.call(__imp__NtReadFileScatter,handle,ev,0,0,ios,segments,U(sample.size()),where)==success);
    assert(f.poll(ev)==success && !f.get(ios) && f.get(ios+4)==sample.size());
    assert(!std::memcmp(f.ptr(third,page),sample.data(),page));
    assert(!std::memcmp(f.ptr(dest+page,page),sample.data()+page,page));
    assert(!std::memcmp(f.ptr(alias,53),sample.data()+2*page,53));
    assert(f.close(handle)==success && f.close(ev)==success);
    UnbindFiles();
    std::puts("PASS 4 direct reads and a 3-segment event-backed read across 1 GiB of the local archive");
}
}

int main(int argc,char** argv) {
    if(argc<2 || argc>3)return 2;
    Fixture f;
    assert(BindEvents(f.arena));
    synthetic(f,argv[1]);
    streaming(f,argv[1]);
    settings(f,argv[1]);
    savedFiles(f,fs::path(argv[1]));
    if(argc==3)local(f,argv[2]);
    assert(UnbindEvents());
}
