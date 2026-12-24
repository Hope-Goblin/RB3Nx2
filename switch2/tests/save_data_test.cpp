// SPDX-License-Identifier: GPL-2.0-only
// Local saves, offline profiles and the services that report them. Link with
// content, events, profile, notify, save_data and guestmem/arena.
#include "../guest/content.h"
#include "../guest/events.h"
#include "../guest/notify.h"
#include "../guest/profile.h"
#include "../guest/save_data.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace band3::nx2 {
REX_EXTERN(__imp__XamContentCreateEnumerator);
REX_EXTERN(__imp__XamEnumerate);
REX_EXTERN(__imp__XamContentClose);
REX_EXTERN(__imp__XamContentCreateEx);
REX_EXTERN(__imp__XamContentDelete);
REX_EXTERN(__imp__XamContentFlush);
REX_EXTERN(__imp__XamContentGetCreator);
REX_EXTERN(__imp__XamContentGetDeviceState);
REX_EXTERN(__imp__XamContentGetDeviceData);
REX_EXTERN(__imp__XamShowDeviceSelectorUI);
REX_EXTERN(__imp__XamShowSigninUI);
REX_EXTERN(__imp__XamUserGetSigninState);
REX_EXTERN(__imp__XamUserGetSigninInfo);
REX_EXTERN(__imp__XamUserGetXUID);
REX_EXTERN(__imp__XamUserGetName);
REX_EXTERN(__imp__XamUserReadProfileSettings);
REX_EXTERN(__imp__XamReadTileToTexture);
REX_EXTERN(__imp__XamShowKeyboardUI);
REX_EXTERN(__imp__XamWriteGamerTile);
}
using namespace band3::nx2;
namespace fs=std::filesystem;
using U=uint32_t;
using B=uint8_t;
using Bytes=std::vector<uint8_t>;

static saves::Record package(const char* name,U type=1){
    saves::Record data{};
    const auto id=std::byteswap(saves::device),kind=std::byteswap(type);
    std::memcpy(data.data(),&id,4);
    std::memcpy(data.data()+4,&kind,4);
    std::strcpy(reinterpret_cast<char*>(data.data()+0x108),name);
    return data;
}

static void storage(const fs::path& home){
    using saves::Result;
    const auto file=home/"plain";
    Bytes got;
    assert(!saves::Load(file,got));
    assert(saves::Store(file,{1,2,3}) && saves::Load(file,got) && got==Bytes({1,2,3}));
    assert(saves::Store(file,{4}) && saves::Load(file,got) && got==Bytes({4}));
    assert(!fs::exists(home/"plain.new") && !saves::Load(file,got,0));
    // Power lost after the old copy went. The complete new one is used.
    fs::rename(file,home/"plain.new");
    assert(saves::Load(file,got) && got==Bytes({4}));
    assert(saves::Store(file,{}) && saves::Load(file,got) && got.empty());

    assert(!saves::Open(home/"saves",false) && !saves::Ready() && !fs::exists(home/"saves"));
    assert(!saves::OnPad(0) && !saves::SignIn(15));
    assert(saves::Mount(0,"save",package("globals"),2).result==Result::noDevice);
    assert(saves::Open(home/"saves") && saves::Ready());
    assert(saves::OnPad(0) && !saves::OnPad(1) && !saves::OnPad(4) && !saves::OnPad(0xff));
    assert(saves::SignIn(0x33)==2 && saves::SignedIn()==3 && !saves::SignIn(3));
    assert(saves::OnPad(1)->xuid!=saves::OnPad(0)->xuid && saves::OnPad(1)->name=="Player 2");

    const auto data=package("save.dat");
    assert(saves::Mount(0,"save",data,3).result==Result::missing);
    assert(saves::Mount(0,"save",data,5).result==Result::missing);
    assert(saves::Mount(0,"save",data,0).result==Result::invalid);
    assert(saves::Mount(0,"a:b",data,2).result==Result::invalid);
    assert(saves::Mount(0,"save",package(""),2).result==Result::invalid);
    auto done=saves::Mount(0,"Save",data,4);
    assert(done.result==Result::ok && done.disposition==1);
    const auto place=saves::Locate("SAVE:\\band");
    assert(place.mounted && !place.directory && saves::Store(place.path,{9,8}));
    assert(saves::Locate("save:").directory && !saves::Locate("other:\\band").mounted);
    for(auto bad:{"save:\\..","save:\\a\\b","save:\\c:x","save:\\..\\..\\x"})
        assert(saves::Locate(bad).mounted && saves::Locate(bad).path.empty());
    // Characters a FAT volume or path parser treats specially stay data.
    for(auto odd:{"save:\\a*b","save:\\.hidden","save:\\dot.","save:\\sp ace"}){
        const auto at=saves::Locate(odd);
        assert(at.path.parent_path()==place.path.parent_path());
        assert(at.path.filename().string().find_first_of("* ")==std::string::npos);
        assert(!at.path.filename().string().starts_with('.') && !at.path.filename().string().ends_with('.'));
    }
    assert(saves::Mount(0,"save",data,1).result==Result::exists);
    done=saves::Mount(0,"save",data,4);
    assert(done.result==Result::ok && done.disposition==2 && saves::Load(place.path,got) && got==Bytes({9,8}));
    // Another controller has its own copy. The shared list is separate.
    assert(!saves::Exists(1,data) && saves::List(1,1).empty() && saves::List(0,1).size()==1);
    assert(saves::List(0,2).empty() && saves::List(0,1)[0]==data);
    assert(saves::Mount(0xff,"all",package("cache"),2).result==Result::ok);
    assert(saves::List(1,1).size()==1 && saves::List(0,1).size()==2 && saves::List(0xfe,1).size()==1);
    done=saves::Mount(0,"save",data,2);
    assert(done.disposition==1 && !saves::Load(place.path,got));
    assert(saves::Unmount("SAVE")==Result::ok && saves::Unmount("save")==Result::missing);
    assert(!saves::Locate("save:\\band").mounted);
    // A power cut can leave a header without its folder, or the reverse.
    fs::create_directories(home/"saves"/"B13EBABEBABEBABE"/"00000001"/"torn");
    assert(saves::List(0,1).size()==2);
    saves::Close();
    assert(!saves::Ready() && saves::List(0,1).empty() && saves::DeluxeFile("x").empty());
    assert(saves::Open(home/"saves") && saves::Exists(0,data) && saves::List(0,1).size()==2);
    assert(saves::Delete(0,data)==Result::ok && saves::Delete(0,data)==Result::missing && !saves::Exists(0,data));
    // Leftover contents of a deleted package never reach a new one.
    assert(saves::Mount(0,"save",data,2).disposition==1 && saves::Store(place.path,{7}));
    fs::remove(place.path.parent_path().string()+".header");
    assert(!saves::Exists(0,data) && saves::Mount(0,"save",data,3).result==Result::missing);
    assert(saves::Mount(0,"save",data,4).disposition==1 && !saves::Load(place.path,got));
    assert(saves::Delete(0,data)==Result::ok);
    assert(saves::Delete(0xff,package("cache"))==Result::ok && saves::List(0,1).empty());
    // A file in the way of the folder must not stop the game.
    saves::Close();
    std::ofstream(home/"blocked").put('x');
    assert(!saves::Open(home/"blocked") && !saves::Ready());
    std::puts("PASS local storage, separate profiles, safe names, power loss and unusable folders");
}

static void services(const fs::path& home){
    constexpr U data=0xc0020000,ov=data+0x180,out=data+0x200,name=data+0x300,
                rec=data+0x400,stack=data+0x800,big=data+0x1000;
    guestmem::Arena arena;
    assert(arena.Reserve() && arena.Commit(data,0x4000));
    assert(BindEvents(arena) && BindContent(arena) && BindProfile(arena) && BindNotify(arena));
    auto* mem=[&](U at){return arena.Translate(at,4);}(data);
    auto at=[&](U address){return mem+(address-data);};
    auto put=[&](U a,U v){v=std::byteswap(v);std::memcpy(at(a),&v,4);};
    auto get=[&](U a){U v;std::memcpy(&v,at(a),4);return std::byteswap(v);};
    auto call=[&](PPCFunc* fn,U a=0,U b=0,U c=0,U d=0,U e=0,U f=0,U g=0,U h=0){
        PPCContext x{};
        x.r1.u64=stack;
        x.r3.u64=a;x.r4.u64=b;x.r5.u64=c;x.r6.u64=d;x.r7.u64=e;x.r8.u64=f;x.r9.u64=g;x.r10.u64=h;
        fn(x,arena.Base());
        return x.r3.u32;
    };
    // Without storage every answer stays that of a console with no account.
    assert(!saves::Ready());
    assert(!call(__imp__XamUserGetSigninState,0));
    assert(int32_t(call(__imp__XamUserGetXUID,0,1,out))<0);
    assert(saves::Open(home/"services"));
    assert(call(__imp__XamUserGetSigninState,0)==1 && !call(__imp__XamUserGetSigninState,1));
    assert(!call(__imp__XamUserGetXUID,0,1,out) && get(out)==0xB13EBABE && get(out+4)==0xBABEBABE);
    assert(!call(__imp__XamUserGetSigninInfo,0,0,out) && get(out+12)==1 &&
           !std::strcmp(reinterpret_cast<char*>(at(out+24)),"Player 1"));
    std::memset(at(name),0x55,32);
    assert(!call(__imp__XamUserGetName,0,name,16) && !std::strcmp(reinterpret_cast<char*>(at(name)),"Player 1"));
    assert(*at(name+16)==0x55);
    saves::connectedPads=[]{return U(5);};
    assert(!call(__imp__XamShowSigninUI,1,0) && saves::SignedIn()==5);
    assert(call(__imp__XamUserGetSigninState,2)==1);
    // Device choice, state and description.
    put(ov+12,0);put(ov+16,0);
    assert(call(__imp__XamShowDeviceSelectorUI,0,1,0,0x44000,out,ov)==997 && get(out)==1 && !get(ov));
    assert(!call(__imp__XamContentGetDeviceState,1) && call(__imp__XamContentGetDeviceState,2)==1167);
    assert(!call(__imp__XamContentGetDeviceData,1,big) && get(big)==1 && get(big+4)==1);
    const auto space=uint64_t(get(big+16))<<32|get(big+20);
    assert(space==saves::freeBytes && *at(big+25)=='S');
    // Create, list, find the owner, close and delete one package.
    std::strcpy(reinterpret_cast<char*>(at(name)),"save");
    const auto record=package("globals");
    std::memcpy(at(rec),record.data(),record.size());
    put(stack+0x54,ov);
    assert(call(__imp__XamContentCreateEx,0,name,rec,3,out,out+4)==997 && get(ov)==3);
    assert(call(__imp__XamContentCreateEx,0,name,rec,2,out,out+4)==997 && !get(ov) && get(out)==1);
    put(stack+0x54,0);
    assert(!call(__imp__XamContentCreateEx,0,name,rec,4,out,out+4) && get(out)==2);
    assert(saves::Locate("save:\\x").mounted && !call(__imp__XamContentFlush,name));
    assert(!call(__imp__XamContentCreateEnumerator,0,0,1,0,4,out,out+4) && get(out)==4*saves::recordBytes);
    const U h=get(out+4);
    assert(call(__imp__XamEnumerate,h,0,big,get(out),0,ov)==997 && !get(ov) && get(ov+4)==1);
    assert(!std::memcmp(at(big),record.data(),record.size()));
    assert(call(__imp__XamEnumerate,h,0,big,get(out),out+8)==18 && !get(out+8));
    assert(CloseContentHandle(h));
    assert(!call(__imp__XamContentGetCreator,0,rec,out,out+8) && get(out)==1 && get(out+12)==0xBABEBABE);
    assert(!call(__imp__XamContentClose,name) && call(__imp__XamContentClose,name)==2);
    assert(!call(__imp__XamContentDelete,0,rec) && call(__imp__XamContentDelete,0,rec)==3);
    // Dashboard settings report their size, then defaults for a local user.
    put(name,0x10040003);put(out,0);
    call(__imp__XamUserReadProfileSettings,0,0,0,0,1,name,out,0);
    const U size=get(out);
    assert(size>=48 && size<4096);
    assert(!call(__imp__XamUserReadProfileSettings,0,0,0,0,1,name,out,big));
    assert(get(big)==1 && get(big+4)==big+8 && get(big+8+16)==0x10040003 && get(big+8+32)==3);
    assert(call(__imp__XamUserReadProfileSettings,0,1,0,0,1,name,out,big)!=0);
    // A player picture, a dropped picture reward and text entry.
    assert(call(__imp__XamReadTileToTexture,0,0x45410914,1,0,big,256,8,ov)==997 && !get(ov));
    assert(get(big)==0xff2f9e4f);
    assert(call(__imp__XamReadTileToTexture,0,0x45410914,1,0,big,256,0,ov)!=997);
    assert(call(__imp__XamWriteGamerTile,0,0,0,0,0,ov)==997 && !get(ov));
    auto typed=[&](const char16_t* suggestion,U room){
        for(U i=0;i<16;++i){*at(name+2*i)=B(suggestion[i]>>8);*at(name+2*i+1)=B(suggestion[i]);if(!suggestion[i])break;}
        std::memset(at(big),0x55,64);
        assert(call(__imp__XamShowKeyboardUI,1,0,name,0,0,big,room,ov)==997 && !get(ov));
        std::string out;
        for(U i=0;i<room && at(big)[2*i+1];++i)out+=char(at(big)[2*i+1]);
        assert(at(big)[2*room]==0x55);
        return out;
    };
    assert(typed(u"The Band",16)=="The Band" && typed(u"The Band",4)=="The" && typed(u" ",16)=="Player 2");
    saves::connectedPads=nullptr;
    saves::Close();
    UnbindNotify();UnbindProfile();UnbindContent();
    std::puts("PASS local sign in, device choice, save packages, listing, owner and dashboard settings");
}

int main(int argc,char** argv){
    const auto home=(argc>1?fs::path(argv[1]):fs::temp_directory_path())/"slopband3-save-test";
    std::error_code ec;
    fs::remove_all(home,ec);
    fs::create_directories(home);
    storage(home);
    services(home);
    fs::remove_all(home,ec);
}
