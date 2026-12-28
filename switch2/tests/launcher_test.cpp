// SPDX-License-Identifier: GPL-2.0-only
// Host verification. Optional local files are inspected as data only.
#include "kind_words.h"
#include <set>
#include "launcher.h"
#include "guest/menu_backdrop.h"
#include "guest_entry.h"
#include "startup_log.h"
#include "audio_route.h"
#include "asset_sizes.h"
#include "rexfs/mount.h"
#include <rex/memory/mapped_memory.h>
#include "audio.h"
#include "presenter.h"
#include "rex_input.h"
#include "src/History/score_history.h"
// PE links the unused LastPlayed model even with function-level GC.
namespace band3::history {
std::optional<Run> ParseLine(std::string_view) {std::abort();}
}
#include "switch.h"
#include "src/paths.h"
#include <cassert>
#include <cstring>
#include <fstream>
#include <iostream>
#include <chrono>
#include <thread>
#include <algorithm>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "src/ThirdParty/stb/stb_image_write.h"

namespace fs=std::filesystem;
using namespace band3::nx2;
using Action=band3::launcher::ui::Action;
using Page=Launcher::Page;
namespace band3::nx2 {
int played=-1;
bool StartAudio(int v){assert(v>=0 && v<=200);played=350;return true;}
void StopAudio(){played=-1;}
int PlayedMs(){return played;}
unsigned AudioError(){return 0;}
int PumpAudio(){return 0;}
AudioStats GetAudioStats(){AudioStats stats{};stats.queued_blocks=16;stats.released_blocks=65;return stats;}
}

void writeTestFile(const fs::path& file,const std::string& text){
    fs::create_directories(file.parent_path());
    std::ofstream f(file,std::ios::binary);f<<text;assert(f);
}
int main(int argc,char** argv){
    if(argc<2)return 2;
    fs::create_directories(argv[1]);
    auto logDir=fs::absolute(argv[1])/"log-check";
    fs::create_directories(logDir);
    startupLog.begin(logDir,false);
    assert(startupLog.last_ok && fs::file_size(logDir/"nx2-startup.log")>0);
    assert(startupLog.status().find("Log saved")!=std::string::npos);
    startupLog.begin(logDir/"nx2-startup.log",true); // parent is a file
    assert(!startupLog.last_ok && startupLog.error);
    assert(startupLog.status().find("Log write failed")!=std::string::npos);
    startupLog.begin(logDir,true);
    assert(startupLog.last_ok && startupLog.error==0);
    std::cout<<"PASS automatic log creation, unwritable path reporting and retry\n";
    if(argc==3){
        auto id=band3::launcher::ReadXexIdentity(argv[2]);
        assert(id && id->title_id==0x45410914 && id->pe_timestamp==0x4e60c7fe);
        std::cout<<"Local Deluxe header recognized, title "<<std::hex<<id->title_id
                 <<", TU5 build "<<id->pe_timestamp<<std::dec<<"\n";
        auto game=fs::absolute(argv[2]).lexically_normal().parent_path();
        if(fs::is_regular_file(game/"nx2-sizes.txt")){
            assert(CheckAssetSizes(game).empty());
            assert(band3::launcher::CheckGameData(game).ok);
            rexfs::Mount mount(game);
            std::ifstream manifest(game/"nx2-sizes.txt");
            std::string path;
            size_t size=0, count=0, total=0;
            using M=rex::memory::MappedMemory;
            while(manifest>>size>>path){
                auto f=mount.Open("game:/"+path);
                assert(f && f->size()==size);
                const size_t n=std::min<size_t>(size,4096);
                for(size_t offset : {size_t(0), size/2-n/2, size-n}){
                    std::vector<uint8_t> buf(n);
                    size_t got=0;
                    assert(f->Read(offset,buf.data(),n,&got) && got==n);
                    auto page=M::Open(game/path,M::Mode::kRead,offset,n);
                    assert(page && page->size()==n && !std::memcmp(page->data(),buf.data(),n));
                }
                ++count;total+=size;
            }
            assert(count>=5);
            if(game.filename()=="game"){
                Launcher live(game.parent_path());
                assert(live.FilesPresent() && live.GameRoot()==game);
                assert(live.Handle(Action::kSelect,0) && live.Current()==Page::Files);
                assert(live.Handle(Action::kSecondary,0.1) && !live.Pending());
                static int calls=0;
                const GuestApi fake{[](const fs::path& x){
                    assert(x.filename()=="default.xex");
                    ++calls;
                    return std::string("Startup callback received");
                },nullptr,nullptr,nullptr};
                module=&fake;
                Launcher full(game.parent_path());
                const auto picture=[&](const char* name){
                    std::vector<uint32_t> px(1280*720);
                    full.Paint({px.data(),1280},2.1,true,59.9,60);
                    fs::create_directories(argv[1]);
                    assert(stbi_write_png((fs::path(argv[1])/name).string().c_str(),1280,720,4,px.data(),1280*4));
                };
                picture("home-ready.png");
                assert(full.Handle(Action::kSelect,0) && full.Current()==Page::Files && full.Pending());
                assert(calls==0);
                picture("starting.png");
                tapStrum=!full.TapStrum();
                full.StartPending();
                assert(tapStrum==full.TapStrum());
                full.StartPending();
                assert(calls==1 && !full.Pending());
                assert(full.Handle(Action::kSecondary,1) && full.Pending());
                full.StartPending();
                assert(calls==2 && !full.Pending());
                std::ifstream journal(startupLog.path);
                std::string text((std::istreambuf_iterator<char>(journal)),{});
                assert(text.find("Startup callback received")!=std::string::npos);
                module=nullptr;
                std::cout<<"PASS private Home A and Game files X queue exactly one start per press\n";
            }
            std::cout<<"PASS local XEX, launch check and 3 SDK reads per file, "
                     <<count<<" files, "<<total<<" bytes listed\n";
        }
    }
    startupLog={};
    auto out=fs::path(argv[1]);fs::create_directories(out);
    {
        Presenter presenter;
        band3::render::FrameCapture frame{};
        band3::render::RasterOptions opts;
        opts.width=1280;opts.height=720;opts.gamma=false;opts.post=false;opts.msaa=1;
        frame.has_clear_color=1;
        frame.clear_color[0]=frame.clear_color[3]=1;
        constexpr int pitch=1304;
        std::vector<uint32_t> test(pitch*720,0x55555555u);
        Canvas surface{test.data(),pitch};
        assert(!presenter.Present(surface));
        assert(presenter.Render(frame,opts));
        assert(!presenter.Present(surface,1,0));
        assert(!presenter.Present({test.data(),512}));
        assert(presenter.Present(surface));
        for(int row=0;row<720;++row)for(int col=0;col<pitch;++col)
            assert(test[row*pitch+col]==(col<1280?0xff0000ffu:0x55555555u));
        opts.width=1281;
        assert(!presenter.Render(frame,opts));
        std::array<bool,5> keys{};
        DrawKeys(surface,0,0,false,keys);
        const auto idle=test[20*pitch+12];
        keys[0]=true;
        DrawKeys(surface,0,0,false,keys);
        assert(test[20*pitch+12]!=idle && test[20*pitch+12]!=0xff0000ffu);
        assert(test[20*pitch+87]==idle);
        std::cout<<"PASS slopband3 CPU rasterizer, keys, RGBA and 720p padded presentation\n";
    }
    const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
    auto temp=fs::temp_directory_path()/("band3-nx2-test-"+std::to_string(stamp));
    assert(fs::create_directory(temp));
    auto base=temp/"slopband3";
    assert(band3::paths::Resolve("sdmc:/switch/slopband3/game","bad")=="sdmc:/switch/slopband3/game");
    InitPads(); fixture[32]={2,0};PollPads(0);
    Launcher app(base);
    for(int i=0;i<4;++i)assert(app.Instrument(i)==1);
    assert(!app.FilesPresent());
    double now=0;
    auto key=[&](Action a){now+=0.3;return app.Handle(a,now);};
    auto capture=[&](const char* name,int expectedFrets=-1){
        constexpr int stride=1304;
        std::vector<uint32_t> buffer(stride*722,0x77efbabd);
        Canvas c{buffer.data()+stride,stride};
        if(std::string_view(name)=="home" || std::string_view(name)=="data"){
            Launcher preview("sdmc:/rb3-game");
            if(std::string_view(name)=="data"){preview.Handle(Action::kSelect,now);preview.Handle(Action::kReset,now);}
            preview.Paint(c,now+0.15,false,59.91);
        }else app.Paint(c,now+0.15,false,59.91);
        if(expectedFrets>=0){
            // Compare the live P1 preview against the expected five keys.
            std::array<bool,5> held{};
            for(int i=0;i<5;++i)held[i]=(expectedFrets & (1<<i))!=0;
            std::vector<uint32_t> reference(stride*720);
            DrawKeys({reference.data(),stride},0,0,false,held);
            for(int i=0;i<5;++i){
                const int x=12+i*75;
                assert(c.p[(176+22+20)*stride+671+x]==reference[20*stride+x]);
            }
        }
        for(int y=0;y<722;y++)for(int x=0;x<stride;x++)
            if(!y||y==721||x>=1280)assert(buffer[y*stride+x]==0x77efbabd);
        auto file=out/(std::string(name)+".png");
        assert(stbi_write_png(file.string().c_str(),1280,720,4,c.p,stride*4));
    };
    capture("home");
    {
        // Each opening picks one of the thirty, and all of them fit.
        const Canvas measure{nullptr,1280};
        std::set<std::string_view> seen;
        for(auto word:kindWords){
            assert(!word.empty() && measure.width(21,word,true)<=2*380);
            for(char ch:word)assert(ch>=32 && ch<127);
        }
        for(int i=0;i<400;++i)seen.insert(Launcher(base).KindWord());
        assert(std::set(kindWords.begin(),kindWords.end()).size()==kindWords.size() && seen.size()>15);
        std::cout<<"PASS "<<kindWords.size()<<" kind words, "<<seen.size()<<" seen in 400 openings\n";
    }
    TestAudioRoute(4);capture("home-guitar-sound");
    key(Action::kSelect);assert(app.Current()==Page::Install && !app.Installing());capture("install");
    writeTestFile(base/"wrong.iso","not a disc");writeTestFile(base/"wrong.zip","not a ZIP");
    key(Action::kSelect);assert(app.Current()==Page::Install && !app.Installing());capture("install-wrong");
    fs::remove(base/"wrong.iso");fs::remove(base/"wrong.zip");
    key(Action::kReset);assert(app.Current()==Page::Files);capture("data");
    key(Action::kReset);assert(app.Current()==Page::Install);
    key(Action::kBack);key(Action::kDown);key(Action::kSelect);
    assert(app.Current()==Page::Preferences);
    assert(app.FastMenus() && app.TapStrum());
    capture("guitar-sound");TestAudioRoute(1);capture("speaker-sound");TestAudioRoute(0);
    key(Action::kUp);assert(!app.Microphone());capture("mic-off");
    key(Action::kRight);assert(app.Microphone());capture("mic-on");
    key(Action::kReset);assert(!app.Microphone());key(Action::kSelect);assert(app.Microphone());
    key(Action::kUp);capture("tap");
    key(Action::kLeft);assert(!app.TapStrum() && app.FastMenus());
    key(Action::kReset);assert(app.TapStrum());
    key(Action::kSelect);assert(!app.TapStrum());
    capture("manual");
    key(Action::kUp);key(Action::kLeft);assert(!app.FastMenus());
    key(Action::kReset);assert(app.FastMenus());
    key(Action::kSelect);assert(!app.FastMenus());
    capture("graphics");
    key(Action::kDown);key(Action::kDown);key(Action::kDown);
    key(Action::kRight);assert(app.Volume()==90);
    key(Action::kDown);key(Action::kRight); // P1 Gamepad to Guitar
    key(Action::kNextCategory);key(Action::kLeft);key(Action::kPlay);
    assert(app.Instrument(0)==7 && app.Instrument(1)==8);
    assert(fs::exists(base/"nx2.toml"));
    key(Action::kSecondary);capture("settings");
    Launcher check(base);assert(!check.FastMenus());assert(check.Volume()==90 && check.Instrument(0)==7 && check.Instrument(1)==8);
    assert(!check.TapStrum() && check.Microphone());
    key(Action::kUp);key(Action::kUp);key(Action::kLeft);assert(!app.Microphone());
    key(Action::kUp);key(Action::kRight);assert(app.TapStrum());
    key(Action::kPlay);key(Action::kBack);
    Launcher restored(base);
    assert(restored.TapStrum() && !restored.FastMenus() && restored.Instrument(1)==8);
    {
        // Remap player 1's guitar as someone with a swapped one would.
        key(Action::kSelect);assert(app.Current()==Page::Preferences);
        key(Action::kDown);key(Action::kPreviousCategory);key(Action::kDown);capture("controls-row");
        key(Action::kSelect);assert(app.Current()==Page::Controls && app.Controls(0).standard());
        capture("controls");
        key(Action::kSecondary);assert(app.Controls(0).text()=="X=Y,Y=X");
        fixture[32].buttons=HidNpadButton_X;PollPads(now);capture("controls-swapped");
        fixture[32].buttons=0;PollPads(now);
        auto wait=[&](uint64_t held){fixture[32].buttons=held;now+=.1;PollPads(now);capture("controls-listen");};
        for(int i=0;i<6;++i)key(Action::kDown);                 // strum down
        fixture[32].buttons=HidNpadButton_A;PollPads(now);key(Action::kSelect);
        wait(HidNpadButton_A);assert(app.Listening());          // the press that asked does not count
        wait(0);assert(app.Handle(Action::kBack,now) && app.Current()==Page::Controls);
        wait(HidNpadButton_ZL);
        assert(app.Controls(0).button(band3::input::xbox::kDpadDown)==kSampleZL);
        wait(HidNpadButton_ZL);assert(app.Listening());
        wait(0);assert(!app.Listening());
        const auto before=app.Controls(0);
        key(Action::kSelect);wait(0);now+=7;wait(0);
        assert(!app.Listening() && app.Controls(0)==before);    // no answer changes nothing
        capture("controls-changed");
        key(Action::kPlay);key(Action::kBack);assert(app.Current()==Page::Preferences);
        Launcher kept(base);
        assert(kept.Controls(0)==before && kept.Controls(1).standard());
        key(Action::kReset);assert(app.Controls(0).standard());
        key(Action::kPlay);
        assert(Launcher(base).Controls(0).standard());
        std::ifstream file(base/"nx2.toml");
        const std::string text((std::istreambuf_iterator<char>(file)),{});
        assert(text.find("nx2_controls")==text.npos);
        key(Action::kUp);key(Action::kNextCategory);key(Action::kUp);key(Action::kBack);
        std::cout<<"PASS remapping, one-press swap, time-out, saving and reset\n";
    }
    writeTestFile(temp/"legacy"/"nx2.toml","nx2_fast_menus = false\n");
    Launcher legacy(temp/"legacy");
    assert(!legacy.FastMenus() && legacy.TapStrum() && !legacy.Microphone());
    std::cout<<"PASS guitar strum navigation, toggle, reset, persistence and legacy default\n";
    key(Action::kDown);key(Action::kSelect);assert(app.Current()==Page::Controllers);
    fixture[32].buttons=HidNpadButton_A|HidNpadButton_X|HidNpadButton_Up;
    fixture[0]={HidNpadStyleTag_NpadFullKey,HidNpadButton_B|HidNpadButton_L};
    PollPads(now);capture("controllers");
    auto devices=band3::input::PlayerDevices();
    assert(devices.size()==2);
    assert(band3::input::ReadInputCaps(devices[0].id)==band3::input::GuitarCaps());
    assert(band3::input::ReadInputCaps(devices[1].id)==band3::input::DrumCaps());
    key(Action::kBack);assert(app.Current()==Page::Controllers);
    fixture[32].buttons=HidNpadButton_Minus;
    for(auto a:PollPads(now))key(a);
    assert(app.Current()==Page::Hub);
    key(Action::kSelect);assert(app.Current()==Page::Controllers);
    key(Action::kPlay);assert(app.Current()==Page::Hub);
    key(Action::kUp);key(Action::kSelect);assert(app.Current()==Page::Preferences);
    key(Action::kPreviousCategory);
    key(Action::kRight);assert(app.Instrument(0)==8);
    key(Action::kRight);assert(app.Instrument(0)==1);
    key(Action::kRight);assert(app.Instrument(0)==7);
    key(Action::kLeft);assert(app.Instrument(0)==1);
    key(Action::kLeft);assert(app.Instrument(0)==8);
    key(Action::kLeft);assert(app.Instrument(0)==7);
    key(Action::kRight);key(Action::kReset);assert(app.Instrument(0)==1);
    key(Action::kPlay);capture("gamepad-settings");
    Launcher gamepad(base);
    assert(gamepad.Instrument(0)==1 && gamepad.Instrument(1)==8 && gamepad.TapStrum());
    key(Action::kBack);key(Action::kDown);key(Action::kSelect);
    assert(app.Current()==Page::Controllers);
    fixture[32].buttons=HidNpadButton_ZL|HidNpadButton_R|HidNpadButton_A|HidNpadButton_Minus;
    PollPads(now);key(Action::kBack);assert(app.Current()==Page::Controllers);
    capture("gamepad",0b10101);
    devices=band3::input::PlayerDevices();
    auto p1=std::ranges::find(devices,1,&band3::input::InputDevice::player);
    assert(p1!=devices.end());
    const auto caps=band3::input::ReadInputCaps(p1->id);
    assert(caps && caps->sub_type==band3::input::kSubtypeGamepad);
    auto state=band3::input::ReadInputState(p1->id);
    assert(state && state->left_trigger==255 && state->right_trigger==0);
    assert(state->buttons & band3::input::xbox::kBack);
    fixture[32].buttons=HidNpadButton_L|HidNpadButton_ZR;
    fixture[32].stick[0]={0,20000};
    PollPads(now);capture("gamepad-whammy",0b01010);
    state=band3::input::ReadInputState(p1->id);
    assert(state && state->left_trigger==0 && state->right_trigger==255 && state->thumb_ly!=0);
    key(Action::kPlay);assert(app.Current()==Page::Hub);
    std::cout<<"PASS Deluxe Gamepad selection, persistence, Padtar preview and triggers\n";
    writeTestFile(base/"songs"/"Demo"/"song.ini","[song]\nname=Metadata fixture\nartist=Local library\n");
    writeTestFile(base/"songs"/"Demo"/"notes.mid","marker");
    key(Action::kSecondary);assert(app.Current()==Page::Songs);
    for(int n=0;n<4000 && app.Scanning();++n)std::this_thread::sleep_for(std::chrono::milliseconds(1));
    assert(!app.Scanning());
    capture("library");key(Action::kBack);
    auto dir=base/"game";
    writeTestFile(dir/"default.xex","invalid");
    app.Refresh();assert(!app.FilesPresent());
    // A deliberately tiny header fixture tests metadata dispatch only.
    std::string bytes(96,0);
    auto word=[&](int pos,uint32_t value){for(int i=0;i<4;i++)bytes[pos+i]=char(value>>(24-8*i));};
    word(0,0x58455832);word(20,2);word(24,0x40006);word(28,48);word(32,0x18002);word(36,72);
    word(60,0x45410914);word(76,0x4e60c7fe);
    writeTestFile(dir/"default.xex",bytes);
    writeTestFile(dir/"gen/main_xbox.hdr","dummy");
    app.Refresh();assert(!app.FilesPresent());
    for(auto n:{"main_xbox_0.ark","patch_xbox.hdr","patch_xbox_0.ark"})writeTestFile(dir/"gen"/n,"fixture");
    app.Refresh();assert(app.FilesPresent());assert(app.GameRoot()==dir);
    writeTestFile(dir/"nx2-sizes.txt","96 default.xex\n5 gen/main_xbox.hdr\n7 gen/main_xbox_0.ark\n"
                  "9 gen/main_xbox_1.ark\n7 gen/patch_xbox.hdr\n7 gen/patch_xbox_0.ark\n");
    app.Refresh();assert(!app.FilesPresent());
    writeTestFile(dir/"gen/main_xbox_1.ark","123456789");
    app.Refresh();assert(app.FilesPresent());
    {
        // A tiny disc image and Deluxe ZIP, installed for real. The image goes only after a clear yes.
        const auto little=[](std::string& to,uint32_t v,int n){for(int i=0;i<n;++i)to+=char(v>>(8*i));};
        const auto entry=[&](std::string& to,uint32_t sector,size_t size,bool folder,std::string name,bool last){
            const size_t at=to.size(),room=(14+name.size()+3)/4*4;
            little(to,0,2);little(to,last?0:uint32_t((at+room)/4),2);
            little(to,sector,4);little(to,uint32_t(size),4);
            to+=char(folder?16:0);to+=char(name.size());to+=name;
            to.resize(at+room,char(0xff));
        };
        std::string rootTable,genTable,image(38*2048,0),head="MICROSOFT*XBOX*MEDIA";
        entry(genTable,36,5,false,"main_xbox.hdr",false);
        entry(genTable,37,7,false,"main_xbox_0.ark",true);
        entry(rootTable,35,bytes.size(),false,"default.xex",false);
        entry(rootTable,34,genTable.size(),true,"gen",true);
        little(head,33,4);little(head,uint32_t(rootTable.size()),4);
        const auto put=[&](size_t at,const std::string& data){image.replace(at,data.size(),data);};
        put(32*2048,head);put(32*2048+0x7ec,"MICROSOFT*XBOX*MEDIA");
        put(33*2048,rootTable);put(34*2048,genTable);put(35*2048,bytes);put(36*2048,"dummy");put(37*2048,"fixture");
        std::string zip,list;
        const std::pair<std::string,std::string> packed[]={{"default.xex",bytes},{"gen/patch_xbox.hdr","patch"},{"gen/patch_xbox_0.ark","fixture"}};
        for(const auto& [name,data]:packed){
            uint32_t crc=~0u;
            for(const uint8_t b:data){crc^=b;for(int k=0;k<8;++k)crc=crc>>1^(crc&1?0xedb88320u:0);}
            const auto at=uint32_t(zip.size());
            std::string same;
            little(same,20,2);little(same,0,2);little(same,0,2);little(same,0,4);little(same,~crc,4);
            little(same,uint32_t(data.size()),4);little(same,uint32_t(data.size()),4);
            little(same,uint32_t(name.size()),2);little(same,0,2);
            little(zip,0x04034b50,4);zip+=same+name+data;
            little(list,0x02014b50,4);little(list,20,2);list+=same;
            little(list,0,2);little(list,0,2);little(list,0,2);little(list,0,4);little(list,at,4);list+=name;
        }
        const auto start=uint32_t(zip.size());
        zip+=list;
        little(zip,0x06054b50,4);little(zip,0,4);little(zip,3,2);little(zip,3,2);
        little(zip,uint32_t(list.size()),4);little(zip,start,4);little(zip,0,2);
        const auto iso=base/"disc.iso",other=base/"other.iso",deluxe=base/"deluxe.zip";
        writeTestFile(iso,image);writeTestFile(other,image);writeTestFile(deluxe,zip);
        fs::remove_all(dir);
        app.Refresh();assert(!app.FilesPresent());
        key(Action::kSelect);assert(app.Current()==Page::Install);
        key(Action::kSelect);assert(app.Installing());
        std::vector<uint32_t> px(1280*720);
        for(int n=0;n<4000 && app.Installing();++n){
            app.Paint({px.data(),1280},now,false,60);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.Installing() && app.FilesPresent() && fs::exists(iso));capture("install-done");
        key(Action::kSecondary);assert(fs::exists(iso));capture("install-delete");
        key(Action::kBack);assert(app.Current()==Page::Install && fs::exists(iso));
        assert(fs::exists(deluxe));
        // What cannot be deleted stays on offer.
        key(Action::kSecondary);
        fs::remove(iso);writeTestFile(iso/"inside","x");
        key(Action::kSecondary);assert(fs::exists(iso) && fs::exists(deluxe));capture("install-delete-failed");
        fs::remove_all(iso);writeTestFile(iso,image);
        // Only the disc image.
        key(Action::kSecondary);key(Action::kSecondary);
        assert(!fs::exists(iso) && fs::exists(deluxe) && !app.Pending());capture("install-deleted-disc");
        // Then the ZIP alone. X is no answer any more.
        key(Action::kSecondary);capture("install-delete-zip");
        key(Action::kSecondary);assert(fs::exists(deluxe));
        key(Action::kSelect);assert(!fs::exists(deluxe) && !app.Pending());capture("install-deleted");
        key(Action::kSecondary);key(Action::kSecondary);
        assert(app.Current()==Page::Install && fs::exists(other) && app.FilesPresent());
        // Both at once, after another install.
        key(Action::kBack);fs::remove(other);writeTestFile(iso,image);writeTestFile(deluxe,zip);
        key(Action::kSelect);assert(app.Current()==Page::Files);
        key(Action::kReset);assert(app.Current()==Page::Install);
        key(Action::kSelect);assert(app.Installing());
        for(int n=0;n<4000 && app.Installing();++n){
            app.Paint({px.data(),1280},now,false,60);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!app.Installing() && fs::exists(iso) && fs::exists(deluxe));
        key(Action::kSecondary);key(Action::kSelect);
        assert(!fs::exists(iso) && !fs::exists(deluxe) && app.Current()==Page::Install && app.FilesPresent());
        key(Action::kBack);assert(app.Current()==Page::Hub);
        std::cout<<"PASS install in the launcher, install files deleted only after two presses\n";
    }
    key(Action::kSelect);assert(app.Current()==Page::Files);key(Action::kBack);
    key(Action::kBack);assert(!key(Action::kSelect));
    fs::remove_all(temp);
    std::cout<<"PASS launcher, views, paths, preferences, folder metadata, disabled Play and exit\n";
}
