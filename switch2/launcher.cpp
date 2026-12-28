// SPDX-License-Identifier: GPL-2.0-only
// The launcher of RB3Nx2. State and models come from slopband3's.
#include "launcher.h"
#include "launcher_art.h"
#include "gpu/display.h"
#include "presenter.h"
#include "rex_input.h"
#include "rexfs/mount.h"
#include "asset_sizes.h"
#include "image/xex.h"
#include "guest_entry.h"
#include "guest/menu_backdrop.h"
#include "startup_log.h"
#include "usb_guitar.h"
#include "audio.h"
#include "audio_route.h"
#include "microphone.h"
#include "kind_words.h"
#include <chrono>
#include "src/paths.h"
#include "src/Launcher/launcher_start.h"
#include "src/Launcher/game_search.h"
#include "src/Launcher/ui/fps_counter_model.h"
#include "src/Input/instruments.h"
#include "src/Launcher/config_file.h"
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <optional>
#include <span>
#include <rex/memory/mapped_memory.h>
#include <system_error>
#ifdef __SWITCH2__
#include <switch.h>
#endif

namespace band3::nx2 {
namespace ui=launcher::ui;
namespace fs=std::filesystem;
using ui::Action;
using ui::HubItem;
using std::string;
namespace {
// Deluxe can use a standard Xbox gamepad as a Padtar. The upstream launcher
// calls controller_type 1 "Vocals" because that is the stock game assignment.
constexpr std::array<int,3> instrumentTypes{1,7,8};
string label(int type){return type==1?"Gamepad":launcher::PlaysAsLabel(type).value_or("Pad");}
int countPads(){return int(std::ranges::count_if(Pads(),[](auto& pad){return pad.connected;}));}
string pathText(const fs::path& path) {
    auto s=path.generic_u8string();
    return string(s.begin(),s.end());
}
void line(const Canvas& c,int y,int x=72,int w=1136){c.fill(x,y,w,1,rule);}
void chosen(const Canvas& c,float x,float y,float w,float h,Color mark=gold){
    c.box(x-14,y,w+28,h,4,white,.09f);
    c.box(x-14,y,4,h,1,mark);
}
struct Hint {const char* key;const char* text;};
// "+" and other single characters are round buttons. "^" is the whole D-pad,
// "-" the Minus button and "<" its left and right. Longer names are pills.
void hints(const Canvas& c,std::initializer_list<Hint> list){
    float x=72;
    for(const auto& hint:list){
        const std::string_view key=hint.key;
        const float mid=680;
        const Color cap=RGB(214,208,198);
        if(key=="^" || key=="<" || key=="v"){
            c.box(x,mid-4,24,8,2,key=="v"?rule:cap);c.box(x+8,mid-12,8,24,2,key=="<"?rule:cap);
            c.box(x+8,mid-4,8,8,0,cap);
            x+=24;
        }else if(key.size()==1){
            c.disc(x+12,mid,12.5f,12.5f,cap);
            c.text(int(x+12.5f-c.width(17,key,true)*.5f),int(mid)+6,17,key,ink,true);
            x+=25;
        }else{
            const float w=float(c.width(16,key,true)+16);
            c.box(x,mid-11,w,22,6,cap);
            c.text(int(x)+8,int(mid)+6,16,key,ink,true);
            x+=w;
        }
        x+=9;
        c.text(int(x),int(mid)+7,20,hint.text,white);
        x+=c.width(20,hint.text)+30;
    }
}
// Breaks a sentence at spaces. Returns the baseline after the last line.
int paragraph(const Canvas& c,int x,int y,int size,std::string_view text,Color color,bool strong,int width){
    while(!text.empty()){
        size_t cut=text.size();
        while(c.width(size,text.substr(0,cut),strong)>width){
            const auto space=text.rfind(' ',cut-1);
            if(space==text.npos || !space)break;
            cut=space;
        }
        c.text(x,y,size,text.substr(0,cut),color,strong,width);
        text.remove_prefix(std::min(text.size(),cut+1));
        y+=size*13/10;
    }
    return y;
}
// What a player holds right now, in the order of the frets.
struct Held {
    std::array<bool,5> frets{};
    string extra;
    bool drums=false;
};
std::optional<Held> heldBy(int player){
    const auto devices=input::PlayerDevices();
    const auto it=std::ranges::find(devices,player,&input::InputDevice::player);
    if(it==devices.end())return {};
    const auto caps=input::ReadInputCaps(it->id);
    const auto state=input::ReadInputState(it->id);
    if(!caps || !state)return {};
    Held out;
    if(caps->sub_type==input::kSubtypeGuitar){
        const auto report=input::DecodeGuitar(*state);
        out.frets=report.frets;
        out.extra=report.strum_up?"Up":report.strum_down?"Down":report.solo?"Solo":
              report.tilt>.5f?"Tilt":report.whammy>.5f?"Whammy":"Frets";
        if(module && out.extra=="Frets"){
            unsigned mask=0;
            for(unsigned key=0;key<5;++key)if(out.frets[key])mask|=1u<<key;
            const int highest=module->highestFret(mask);
            if(highest>=0 && highest<5)out.extra="Fret "+std::to_string(highest+1);
        }
    }else if(caps->sub_type==input::kSubtypeGamepad){
        const auto held=[&](uint16_t mask){return (state->buttons & mask)!=0;};
        out.frets={state->left_trigger!=0,held(input::xbox::kLeftShoulder),held(input::xbox::kRightShoulder),
                state->right_trigger!=0,held(input::xbox::kButtonA)};
        out.extra=held(input::xbox::kBack)?"Overdrive":
              (std::abs(int(state->thumb_lx))>8192 || std::abs(int(state->thumb_ly))>8192)?"Whammy":"Padtar";
    }else{
        const auto report=input::DecodeDrums(*state,*caps);
        const bool kick=report.kick1||report.kick2;
        out.frets={report.pads[3]>0,report.pads[0]>0,report.pads[1]>0,report.pads[2]>0,kick};
        out.extra=kick?"Kick":"Pads";
        out.drums=true;
    }
    return out;
}
// Copying takes minutes without a press of a button.
void keepAwake(bool on){
#ifdef __SWITCH2__
    appletSetMediaPlaybackState(on);
#else
    (void)on;
#endif
}
string gigabytes(uint64_t bytes){
    char text[32];
    std::snprintf(text,sizeof text,"%.1f",double(bytes)/1e9);
    return text;
}
uint64_t fileSize(const fs::path& path){
    std::error_code ec;
    const auto n=fs::is_regular_file(path,ec)?fs::file_size(path,ec):0;
    return ec?0:uint64_t(n);
}
constexpr const char* version="0.29.0";
constexpr int maxRows=7;
// The rows of the settings, in order.
enum Setting {VolumeRow,InstrumentRow,ControlsRow,FrameRateRow,TestSoundRow,GraphicsRow,StrumRow,MicrophoneRow,settingsCount};
constexpr const char* instrument_key[]={"controller_type","nx2_pad_2","nx2_pad_3","nx2_pad_4"};
constexpr const char* instrumentKey[]={"gamepad","guitar","drums"};   // as instrumentTypes
constexpr const char* usbControlsKey="nx2_controls_usb_guitar";
string controlsKey(int player,int kind){return "nx2_controls_p"+std::to_string(player+1)+"_"+instrumentKey[kind];}
int kindOf(int type){
    const auto it=std::ranges::find(instrumentTypes,type);
    return it==instrumentTypes.end()?0:int(it-instrumentTypes.begin());
}
// What can be changed, and the button that plays it by default.
struct Part {const char* name;ControlBit bit;int fret;};
namespace xb=input::xbox;
constexpr Part gamepadParts[]={{"Green",kSampleZL,0},{"Red",xb::kLeftShoulder,1},{"Yellow",xb::kRightShoulder,2},
    {"Blue",kSampleZR,3},{"Orange",xb::kButtonA,4},{"Overdrive",xb::kBack,-1},{"Start and pause",xb::kStart,-1}};
constexpr Part guitarParts[]={{"Green",xb::kButtonA,0},{"Red",xb::kButtonB,1},{"Yellow",xb::kButtonY,2},
    {"Blue",xb::kButtonX,3},{"Orange",xb::kLeftShoulder,4},{"Strum up",xb::kDpadUp,-1},{"Strum down",xb::kDpadDown,-1},
    {"Whammy bar",kSampleZR,-1},{"Overdrive",xb::kBack,-1},{"Start and pause",xb::kStart,-1}};
constexpr Part drumParts[]={{"Red",xb::kButtonB,1},{"Yellow",xb::kButtonY,2},{"Blue",xb::kButtonX,3},
    {"Green",xb::kButtonA,0},{"Kick",xb::kLeftShoulder,4},{"Second kick",xb::kRightShoulder,4},{"Start and pause",xb::kStart,-1}};
// The strum bar of a USB guitar is the only one it has, so it stays.
constexpr Part usbParts[]={{"Green",xb::kButtonA,0},{"Red",xb::kButtonB,1},{"Yellow",xb::kButtonY,2},
    {"Blue",xb::kButtonX,3},{"Orange",xb::kLeftShoulder,4},{"Overdrive",xb::kBack,-1},{"Start and pause",xb::kStart,-1}};
std::span<const Part> partsOf(int type,bool usb){
    if(usb)return usbParts;
    if(type==input::kSubtypeDrums)return drumParts;
    if(type==input::kSubtypeGamepad)return gamepadParts;
    return guitarParts;
}
string buttonText(ControlBit bit,bool usb){
    if(usb)for(const auto& p:usbParts)if(p.bit==bit)
        return p.fret>=0?string(p.name)+" fret":bit==xb::kBack?"Share or stick click":"Options";
    if(bit==xb::kStart)return "+";
    if(bit==xb::kBack)return "-";
    if(bit==xb::kLeftThumb)return "Left stick click";
    if(bit==xb::kRightThumb)return "Right stick click";
    if(bit==xb::kDpadUp)return "D-pad up";
    if(bit==xb::kDpadDown)return "D-pad down";
    if(bit==xb::kDpadLeft)return "D-pad left";
    if(bit==xb::kDpadRight)return "D-pad right";
    return string(ControlText(bit));
}
} // namespace

Launcher::Launcher(fs::path folder):base(std::move(folder)){
    input::PrepareInputSystem(nullptr);
    // No seed is kept. The clock's fine digits are random enough for this.
    auto ticks=uint64_t(std::chrono::system_clock::now().time_since_epoch().count()/100)^
               uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
    ticks=(ticks^(ticks>>29))*0xbf58476d1ce4e5b9ull;
    kindWord=size_t((ticks^(ticks>>32))%kindWords.size());
    const auto cfg=base/"nx2.toml";
    std::error_code ec;
    using Mapping=rex::memory::MappedMemory;
    const auto cfg_size=fs::is_regular_file(cfg,ec)?fs::file_size(cfg,ec):0;
    if(auto file=!ec && cfg_size && cfg_size<=65536
             ? Mapping::Open(cfg,Mapping::Mode::kRead,0,cfg_size) : nullptr;
       file && file->data() && file->size()==cfg_size){
        const std::string_view raw(reinterpret_cast<const char*>(file->data()),file->size());
        const auto parsed=launcher::ParseConfig(raw);
        if(parsed.ok)for(const auto& line:parsed.lines){
            const auto eq=line.text.find('=');
            if(eq==string::npos)continue;
            std::string_view value(line.text);
            value.remove_prefix(eq+1);
            while(!value.empty()&&value.front()==' ')value.remove_prefix(1);
            if(line.key=="debug_overlay"){show_fps=value=="true";continue;}
            if(line.key=="nx2_fast_menus"){fast_menus=value!="false";continue;}
            if(line.key=="nx2_tap_strum"){tap_strum=value!="false";continue;}
            if(line.key=="nx2_microphone"){microphone=value=="true";continue;}
            if(value.size()>1 && value.front()=='"' && value.back()=='"'){
                const auto text=value.substr(1,value.size()-2);
                if(line.key==usbControlsKey)usbControls=ControlMap::parse(text);
                for(int p=0;p<4;++p)for(int k=0;k<3;++k)
                    if(line.key==controlsKey(p,k))controls[p][k]=ControlMap::parse(text);
                continue;
            }
            int v=0;
            auto conv=std::from_chars(value.data(),value.data()+value.size(),v);
            if(conv.ec!=std::errc{}||conv.ptr!=value.data()+value.size())continue;
            if(line.key=="game_volume")volume=std::clamp(v,0,200);
            if(std::ranges::find(instrumentTypes,v)!=instrumentTypes.end())
                for(int i=0;i<4;++i)if(line.key==instrument_key[i])instruments[i]=v;
        }
    }
    SetMicrophone(microphone);
    sendControls();
    Refresh();
}
ControlMap& Launcher::controlsOf(int player){
    return Pads()[player].guitar?usbControls:controls[player][kindOf(instruments[player])];
}
const ControlMap& Launcher::Controls(int player) const {
    return Pads()[player].guitar?usbControls:controls[player][kindOf(instruments[player])];
}
void Launcher::sendControls(){
    std::array<ControlMap,4> seats;
    for(int i=0;i<4;++i)seats[i]=controls[i][kindOf(instruments[i])];
    SetControls(seats,usbControls);
}
std::string_view Launcher::KindWord() const {return kindWords[kindWord];}
bool Launcher::persist(){
    std::error_code ec;
    if(!fs::is_directory(base,ec)) {
        ec.clear();fs::create_directory(base,ec); if(ec)return false;
    }
    const auto file=base/"nx2.toml";
    if(fs::is_regular_file(file,ec)&&(fs::file_size(file,ec)>65536||ec))return false;
    std::vector<launcher::ConfigEdit> edits{
        {"game_volume",launcher::ConfigValue(int64_t(volume))},
        {instrument_key[0],launcher::ConfigValue(int64_t(instruments[0]))},
        {instrument_key[1],launcher::ConfigValue(int64_t(instruments[1]))},
        {instrument_key[2],launcher::ConfigValue(int64_t(instruments[2]))},
        {instrument_key[3],launcher::ConfigValue(int64_t(instruments[3]))},
        {"nx2_fast_menus",launcher::ConfigValue(fast_menus)},
        {"nx2_tap_strum",launcher::ConfigValue(tap_strum)},
        {"nx2_microphone",launcher::ConfigValue(microphone)},
        {"debug_overlay",launcher::ConfigValue(show_fps)}};
    // Only what differs from the standard controls is in the file.
    const auto keep=[&](string key,const ControlMap& map){
        edits.push_back({std::move(key),map.standard()?std::nullopt:std::optional(launcher::ConfigValue(map.text()))});
    };
    for(int p=0;p<4;++p)for(int k=0;k<3;++k)keep(controlsKey(p,k),controls[p][k]);
    keep(usbControlsKey,usbControls);
    const bool ok=launcher::SaveConfigFile(file,edits).ok;
    if(ok)unsaved=false;
    return ok;
}
void Launcher::Refresh(){
    // Only visit this application's own directory, never an entire SD card.
    paths::PathRuleInputs in{};
    in.anchor=base; in.game_data={"game",paths::PathSource::kSaved};
    const auto target=paths::ApplyPathRule(in).game_data;
    const fs::path roots[]={base};
    matches=launcher::FindGameFolders(roots,{.depth=2,.time=std::chrono::milliseconds(500),.max_folders=40});
    if(auto t=std::ranges::find(matches,target);t!=matches.end())std::iter_swap(t,matches.begin());
    if(matches.empty())matches.push_back(target);
    match=0;selectFolder();
}
void Launcher::selectFolder(){
    message.clear();
    root=matches.at(match);
    data=launcher::CheckGameData(root);
    std::error_code ec;
    checked_sizes=false;
    if(data.ok){
        auto issues=CheckAssetSizes(root);
        if(!issues.empty()){
            data.ok=false;
            data.problem=launcher::GameDataProblem::kArchivePartMissing;
            data.bad_parts=std::move(issues);
        }else checked_sizes=fs::is_regular_file(root/"nx2-sizes.txt",ec);
    }
    const char* list[]={"default.xex","gen/main_xbox.hdr","gen/main_xbox_0.ark","gen/patch_xbox.hdr","gen/patch_xbox_0.ark"};
    const rexfs::Mount mount(root);
    for(int i=0;i<5;++i){
        exists[i]=mount.Readable(std::string("game:/")+list[i]);
        if(data.ok && !exists[i]){
            data.ok=false;
            data.problem=i?launcher::GameDataProblem::kArchivePartMissing:
                           launcher::GameDataProblem::kXexMissing;
        }
    }
    image_status.clear();
    image_ready=false;
    if(data.ok){
        auto inspected=image::Inspect(root/"default.xex");
        image_ready=bool(inspected);
        image_status=inspected ? "TU5 image verified against the compiled layout" :
                                std::string(image::Describe(inspected.error));
    }
    const auto start=launcher::DecideLauncher({.game_data_ok=data.ok,.launcher_flag=true});
    const bool can_start=module && data.ok && image_ready;
    menu=ui::HubMenu(data.ok,ui::UpdateOffer::kNone,can_start);
    std::erase_if(menu,[](auto e){return e.item==HubItem::kReportBug || e.item==HubItem::kMusicVideos;});
    if(data.ok)menu.insert(menu.begin()+1,{HubItem::kFindGame});
    if(module && !can_start)std::erase_if(menu,[](auto e){return e.item==HubItem::kPlay;});
    startupLog.note(std::string("Game directory   ")+pathText(root));
    startupLog.note(data.ok?image_status:std::string(launcher::ProblemTitle(data.problem)));
    if(!data.bad_parts.empty())startupLog.note(data.bad_parts.front());
    if(start.show)row=ui::FirstFocusable(int(menu.size()),[&](int i){return menu[i].enabled;});
    glide.Reset();
}
void Launcher::queueStart(){
    open(Page::Files);
    if(!module){message="Launcher only. Install the private NRO to start the game runtime.";return;}
    if(!data.ok || !image_ready){message="Check the files and image status above.";return;}
    pending=true;
        startupLog.note("Start requested. Preparing the runtime.");
}
void Launcher::StartPending(){
    if(!pending)return;
    pending=false;
    fastMenus=fast_menus;
    tapStrum=tap_strum;
    startupLog.note("Controller types P1 "+label(instruments[0])+", P2 "+label(instruments[1])+
                    ", P3 "+label(instruments[2])+", P4 "+label(instruments[3]));
    startupLog.note(tapStrum?"Guitar strum Tap":"Guitar strum Manual");
    for(int i=0;i<4;++i)if(!Controls(i).standard())
        startupLog.note("Controls P"+std::to_string(i+1)+" "+Controls(i).text());
    ReleaseLauncherArt();
    message=module->boot(root/"default.xex");
    startupLog.note(message);
}
void Launcher::open(Page to){
    audio_service.Stop();message.clear();glide.Reset();active=to;
    if(to==Page::Songs){worker.Start(base/"songs");song=0;}
    if(to==Page::Preferences)option=0;
    if(to==Page::Controls){part=0;listen=Listen::Off;}
    if(to==Page::Install){installed=askDelete=false;discBytes=zipBytes=0;sources=FindInstallFiles(base);}
}
void Launcher::startInstall(){
    message.clear();
    const InstallProgram program=module?InstallProgram{module->programSize,module->programFingerprint}:InstallProgram{};
    if(!installer.Start(sources,base/"game",program)){message="Cannot start the install.";return;}
    stopping=false;installStart=-1;
    keepAwake(true);
    startupLog.note("Install started from "+pathText(sources.iso.filename())+" and "+pathText(sources.zip.filename()));
}
void Launcher::finishInstall(){
    const auto result=installer.Poll();
    if(!result)return;
    keepAwake(false);
    startupLog.note(result->ok?"Install finished":result->stopped?"Install stopped":"Install failed. "+result->problem);
    Refresh();
    installed=result->ok && data.ok;
    if(installed){
        discBytes=fileSize(sources.iso);
        zipBytes=fileSize(sources.zip);
        return;
    }
    sources=FindInstallFiles(base);
    message=result->stopped?"Stopped. Install again to continue where it was.":
            !result->ok?result->problem:"The files are copied, but the check failed. Game files shows why.";
}
// Only the two files that the finished install was made from, and only when asked.
void Launcher::deleteSources(bool both){
    uint64_t gone=0;
    const auto drop=[&](const fs::path& file,uint64_t& bytes){
        if(!bytes)return;
        std::error_code ec,other;
        fs::remove(file,ec);
        const bool left=fs::exists(file,other) || other;
        startupLog.note((left?"Not deleted, "+ec.message()+". ":string("Deleted on request. "))+pathText(file.filename()));
        if(!left){gone+=bytes;bytes=0;}
    };
    drop(sources.iso,discBytes);
    if(both)drop(sources.zip,zipBytes);
    message=discBytes || (both && zipBytes)?"Not everything could be deleted. You can delete the rest on a PC.":
            "Deleted. "+gigabytes(gone)+" GB are free again.";
}
// Any button can be the answer, also those that the menus use. Giving no
// answer for a few seconds is the way out.
void Launcher::listenForButton(double now){
    if(listen==Listen::Off)return;
    const auto& pad=Pads()[seat];
    uint16_t held=pad.physical;
    const auto parts=partsOf(instruments[seat],pad.guitar);
    if(!pad.connected || active!=Page::Controls || part>=int(parts.size())){listen=Listen::Off;return;}
    if(pad.guitar){
        uint16_t known=0;
        for(const auto& p:usbParts)known|=p.bit;
        held&=known;
    }
    if(listen==Listen::Ready){if(!held){listen=Listen::Press;listenEnd=now+6;}}
    else if(listen==Listen::Release){if(!held)listen=Listen::Off;}
    else if(held){
        const ControlBit pressed=held&-held;
        auto& map=controlsOf(seat);
        const auto before=map.button(parts[part].bit);
        map.assign(parts[part].bit,pressed);
        sendControls();
        if(before!=pressed)unsaved=true;
        message=before==pressed?"No change":"Unsaved changes";
        listen=Listen::Release;
    }else if(now>=listenEnd){listen=Listen::Off;message="No button pressed";}
}
bool Launcher::Handle(Action a,double now){
    if(pending)return true;
    if(listen!=Listen::Off)return true;
    const bool select=a==Action::kSelect,back=a==Action::kBack;
    const int vertical=a==Action::kUp?-1:a==Action::kDown?1:0;
    const int horizontal=a==Action::kLeft?-1:a==Action::kRight?1:0;
    if(active==Page::Controllers){
        // B is a live fret. Minus is also a live control for Deluxe Padtar.
        if(a==Action::kPlay)open(Page::Hub);
        else if(back)for(int i=0;i<4;++i){
            const auto& p=Pads()[i];
            if(instruments[i]!=1 && p.connected && (p.physical & input::xbox::kBack)){
                open(Page::Hub);break;
            }
        }
        return true;
    }
    if(active==Page::Install && installer.Running()){
        if(back && !stopping){stopping=true;installer.Stop();}
        return true;
    }
    if(active==Page::Install && askDelete){
        // With both files left, X takes only the large one.
        const bool discOnly=a==Action::kSecondary && discBytes && zipBytes;
        if(select || back || discOnly)askDelete=false;
        if(select || discOnly)deleteSources(!discOnly);
        return true;
    }
    if(active==Page::Controls){
        const auto parts=partsOf(instruments[seat],Pads()[seat].guitar);
        part=std::min(part,int(parts.size())-1);
        auto& map=controlsOf(seat);
        if(back){open(Page::Preferences);option=ControlsRow;if(unsaved)message="Unsaved changes. Press + to save them.";}
        else if(vertical)part=ui::MoveSelection(part,vertical,int(parts.size()),true);
        else if(a==Action::kPreviousCategory||a==Action::kNextCategory){
            seat=(seat+(a==Action::kPreviousCategory?3:1))%4;part=0;
        }else if(select){
            if(Pads()[seat].connected)listen=Listen::Ready;
            else message="Connect the controller of player "+std::to_string(seat+1)+" first.";
        }else if(a==Action::kSecondary || a==Action::kReset){
            if(a==Action::kReset)map={};
            else{
                ControlBit yellow=0,blue=0;
                for(const auto& p:parts){if(p.fret==2)yellow=p.bit;if(p.fret==3)blue=p.bit;}
                map.swap(yellow,blue);
            }
            sendControls();unsaved=true;message="Unsaved changes";
        }else if(a==Action::kPlay)message=persist()?"Controls saved":"Cannot save to the SD card";
        return true;
    }
    if(back){if(active==Page::Hub){row=int(menu.size())-1;}else open(Page::Hub);return true;}
    if(active==Page::Hub){
        if(a==Action::kSecondary)open(Page::Songs);
        else if(vertical)row=ui::MoveSelection(row,vertical,int(menu.size()),true,[&](int i){return menu[i].enabled;});
        else if(select&&row>=0&&menu[row].enabled){
            switch(menu[row].item){
                case HubItem::kFindGame:open(data.ok?Page::Files:Page::Install);break;
                case HubItem::kPlay:queueStart();break;
                case HubItem::kSettings:open(Page::Preferences);break;
                case HubItem::kTestControllers:open(Page::Controllers);break;
                case HubItem::kQuit:return false;
                default:break;
            }
        }
    }else if(active==Page::Files){
        if(a==Action::kSecondary)queueStart();
        else if(a==Action::kReset)open(Page::Install);
        else if(select){Refresh();message="Folder check complete";}
        else if(horizontal&&matches.size()>1){
            match=size_t(ui::MoveSelection(int(match),horizontal,int(matches.size()),true));selectFolder();
        }
    }else if(active==Page::Install){
        if(a==Action::kReset)open(Page::Files);
        else if(installed){
            if(select)queueStart();
            else if(a==Action::kSecondary && (discBytes || zipBytes)){askDelete=true;message.clear();}
        }
        else if(select && sources.ready())startInstall();
        else if(select || a==Action::kSecondary){open(Page::Install);message="Looked again";}
    }else if(active==Page::Songs){
        if(a==Action::kSecondary)open(Page::Songs);
        else if(!library.songs.empty())song=ui::MoveSelection(song,vertical+horizontal*maxRows,
                                                             int(library.songs.size()),false);
    }else if(active==Page::Preferences){
        if(vertical){option=ui::MoveSelection(option,vertical,settingsCount,true);message.clear();}
        else if(a==Action::kPreviousCategory||a==Action::kNextCategory){
            if(option!=ControlsRow)option=InstrumentRow;
            seat=(seat+(a==Action::kPreviousCategory?3:1))%4;message.clear();
        }else if(a==Action::kSecondary||(select&&option==TestSoundRow)){
            if(audio_service.Position()>=0){audio_service.Stop();message.clear();}
            else if(!audio_service.Start(volume)){
                char buf[70];std::snprintf(buf,sizeof buf,"Audio unavailable, error %08X",audio_service.Error());message=buf;
            }else message.clear();
        }else if(option==ControlsRow && (select||horizontal>0)){
            open(Page::Controls);
            if(unsaved)message="Unsaved changes";
        }else if((horizontal||select||a==Action::kReset)&&option!=TestSoundRow&&(option!=ControlsRow||a==Action::kReset)){
            audio_service.Stop();
            const bool reset=a==Action::kReset;
            if(option==VolumeRow)volume=reset?85:std::clamp(volume+(horizontal?horizontal:1)*5,0,200);
            if(option==ControlsRow)controlsOf(seat)={};
            if(option==InstrumentRow){
                const int index=int(std::ranges::find(instrumentTypes,instruments[seat])-instrumentTypes.begin());
                instruments[seat]=instrumentTypes[reset?0:ui::MoveSelection(index,horizontal?horizontal:1,int(instrumentTypes.size()),true)];
            }
            if(option==FrameRateRow)show_fps=reset?false:!show_fps;
            if(option==GraphicsRow)fast_menus=reset?true:!fast_menus;
            if(option==StrumRow)tap_strum=reset?true:!tap_strum;
            sendControls();
            if(option==MicrophoneRow){microphone=reset?false:!microphone;SetMicrophone(microphone);}
            ui::NudgeArrow(horizontal,now);
            message="Unsaved changes";
        }else if(a==Action::kPlay)message=persist()?"Preferences saved":"Cannot save to the SD card";
    }
    return true;
}
void Launcher::Paint(const Canvas& c,double now,bool docked,double fps,unsigned hz){
    listenForButton(now);
    PublishPads(Pads(),instruments);
    if(worker.Poll(library))song=0;
    finishInstall();
    if(pending){loading(c,now);return;}
    if(active==Page::Hub)home(c,now);
    else DrawStageDark(c);
    if(show_fps){
        const string rate=(hz?std::to_string(hz)+" Hz   ":"")+ui::SimpleFpsText(fps)+" fps   "+
            (module?vulkanDisplayActive?"Vulkan   ":"Software   ":"")+(docked?"Docked":"Handheld");
        const int w=c.width(18,rate,true);
        c.box(float(1208-w-12),20,float(w+24),30,4,page,.8f);
        c.right(1208,41,18,rate,white,true);
    }
    switch(active){
        case Page::Hub:break;
        case Page::Files:header(c,"Game files");files(c);break;
        case Page::Install:header(c,"Install game");install(c,now);break;
        case Page::Preferences:header(c,"Settings");settings(c,now);break;
        case Page::Controllers:header(c,"Test controllers");devices(c);break;
        case Page::Songs:header(c,"Local songs");songs(c);break;
        case Page::Controls:header(c,"Controls");remap(c,now);break;
    }
}
void Launcher::header(const Canvas& c,const char* title){c.title(70,132,64,title);}
// Stays on the display until the game draws its first picture.
void Launcher::loading(const Canvas& c,double now){
    DrawStage(c,now,{1,1,1,1,1});
    DrawLogo(c,72,64);
    c.text(72,352,34,"Getting the stage ready",white,true);
    c.text(72,388,21,"This takes a few seconds.",muted);
    kind(c);
}
void Launcher::kind(const Canvas& c){
    c.text(72,586,18,kindIntro,muted);
    paragraph(c,72,613,21,KindWord(),white,true,400);
}
void Launcher::home(const Canvas& c,double now){
    // The chosen entry lights its fret, and so does a fret that player 1 holds.
    const auto held=heldBy(1);
    const float ease=lastPaint<0?1.f:float(1-std::exp(-12*std::clamp(now-lastPaint,0.,.25)));
    lastPaint=now;
    for(int i=0;i<5;++i){
        const float aim=i==row || (held && held->frets[i])?1.f:.36f;
        glow[i]+=(aim-glow[i])*ease;
    }
    DrawStage(c,now,glow);
    DrawLogo(c,72,64);
    c.text(73,246,18,string("RB3Nx2 ")+version+" by HopeGoblin",muted);
    constexpr int top=290,step=52,tall=36;
    const float y=float(top+row*step);
    const auto bar=glide.Follow({0,y,4,y+tall},now);
    c.box(48,float(bar.y0),5,float(bar.y1-bar.y0),2,colors[std::clamp(row,0,4)]);
    for(size_t i=0;i<menu.size();++i){
        const auto item=menu[i];
        const int yy=top+step*int(i);
        const bool lit=int(i)==row;
        const string name=item.item==HubItem::kPlay && module?"Play":
            item.item==HubItem::kFindGame?data.ok?"Game files":"Install game":
            item.item==HubItem::kTestControllers?"Test controllers":string(ui::HubItemName(item.item));
        c.text(72,yy+30,35,name,lit?white:item.enabled?RGB(176,170,161):RGB(98,93,88),lit);
        if(item.item==HubItem::kTestControllers && countPads()){
            const int n=countPads();
            c.text(72+c.width(35,name,lit)+16,yy+30,19,std::to_string(n)+(n==1?" player":" players"),muted);
        }
    }
    // One thing at a time: a problem, where the sound goes, or something kind.
    if(!data.ok || (module && !image_ready) || !startupLog.last_ok){
        const bool files=!data.ok || !image_ready;
        c.text(72,586,20,files?"Game files needed":"Cannot write the log",coral,true);
        paragraph(c,72,613,19,!data.ok?"Choose Install game to copy them from your disc image and Deluxe.":!image_ready?image_status:
               "Check that the SD card can be written.",white,false,400);
    }else if(!module){
        c.text(72,586,20,"Launcher only",coral,true);
        paragraph(c,72,613,19,"Build the full NRO from your own game to play.",white,false,400);
    }else if(AudioRouteOnGuitar()){
        c.text(72,586,20,"The sound goes to the guitar",coral,true);
        paragraph(c,72,613,19,"Settings shows how to change it.",white,false,400);
    }else kind(c);
    hints(c,{{"^","Move"},{"A","Select"}});
}
void Launcher::files(const Canvas& c){
    c.text(72,186,22,data.ok?(checked_sizes?"All listed file sizes match":"The game's files are here"):launcher::ProblemTitle(data.problem),data.ok?green:coral,true);
    c.right(1208,186,19,ui::ShortPath(pathText(root),640,[&](auto t){return float(c.width(20,t));}),muted);
    const char* names[]={"default.xex","gen/main_xbox.hdr","gen/main_xbox_0.ark","gen/patch_xbox.hdr","gen/patch_xbox_0.ark"};
    for(int i=0;i<5;++i){
        const int y=212+i*54;
        line(c,y);
        const bool okay=exists[i];
        c.text(72,y+35,23,names[i]);c.right(1208,y+35,20,okay?"Found":"Missing or unreadable",okay?green:coral,true);
    }
    line(c,212+5*54);
    c.text(72,529,21,image_status.empty()?"Checks the game's program, both headers and the first archive parts.":image_status,muted,false,1148);
    const string detail=!data.bad_parts.empty()?data.bad_parts.front(): !message.empty()?message:
        checked_sizes?"All sizes in nx2-sizes.txt match. Contents are not checked.":
        "Later parts and file contents are not checked.";
    c.text(72,563,21,detail,white,false,1148);
    if(!startupLog.path.empty())c.text(72,597,19,startupLog.status(),startupLog.last_ok?green:coral,false,1148);
    if(matches.size()>1)c.right(1208,597,21,"Folder "+std::to_string(match+1)+" of "+std::to_string(matches.size()));
    const bool playable=module&&data.ok&&image_ready;
    if(playable && matches.size()>1)hints(c,{{"X","Play"},{"A","Check again"},{"Y","Install"},{"<","Folder"},{"B","Back"}});
    else if(playable)hints(c,{{"X","Play"},{"A","Check again"},{"Y","Install"},{"B","Back"}});
    else if(matches.size()>1)hints(c,{{"A","Check again"},{"Y","Install"},{"<","Folder"},{"B","Back"}});
    else hints(c,{{"A","Check again"},{"Y","Install"},{"B","Back"}});
}
void Launcher::install(const Canvas& c,double now){
    if(installer.Running()){
        const auto status=installer.Status();
        if(installStart<0 && status.copied)installStart=now;
        const double part=status.total?std::clamp(double(status.done)/double(status.total),0.,1.):0;
        c.text(72,250,30,stopping?"Stopping":status.copied?"Copying your game":"Checking the files",white,true);
        c.right(1208,250,30,std::to_string(int(part*100))+"%",gold,true);
        c.box(72,280,1136,14,7,rule);
        if(part>0)c.box(72,280,float(std::max(14.,1136*part)),14,7,gold);
        c.text(72,336,22,gigabytes(status.done)+" of "+gigabytes(status.total)+" GB",white);
        const double spent=installStart<0?0:now-installStart;
        if(spent>4 && !stopping){
            const double left=spent*double(status.total-std::min(status.done,status.total))/double(status.copied);
            const int minutes=int(left/60+.999);
            c.right(1208,336,22,left<60?"Less than a minute left":"About "+std::to_string(minutes)+" minutes left",white);
        }
        c.text(72,370,20,status.file,muted);
        c.text(72,611,20,"Leave the console on and this program open. If it stops, the next install continues from there.",muted);
        hints(c,{{"B","Stop"}});
        return;
    }
    if(askDelete){
        const bool both=discBytes && zipBytes;
        c.text(72,250,30,both?"Delete the install files?":discBytes?"Delete the disc image?":"Delete the Deluxe ZIP?",white,true);
        int y=300;
        if(discBytes){c.text(72,y,22,pathText(sources.iso.filename())+", "+gigabytes(discBytes)+" GB",white,true,1136);y+=34;}
        if(zipBytes){c.text(72,y,22,pathText(sources.zip.filename())+", "+gigabytes(zipBytes)+" GB",white,true,1136);y+=34;}
        c.text(72,y+6,22,"This cannot be undone. The installed game and your saves stay.",white,false,1136);
        c.text(72,y+40,20,"Keep copies somewhere else. Installing the game again needs both files.",muted,false,1136);
        if(both)hints(c,{{"A","Delete both"},{"X","Only the disc image"},{"B","Keep both"}});
        else hints(c,{{"A","Delete"},{"B","Keep"}});
        return;
    }
    if(installed){
        const bool left=discBytes || zipBytes;
        c.text(72,250,30,"Rock Band 3 is installed",green,true);
        c.text(72,300,22,!message.empty()?message:!left?string("The game no longer needs the disc image and the ZIP."):
               "The game no longer needs the disc image and the ZIP. Delete them to free "+gigabytes(discBytes+zipBytes)+" GB?",
               message.starts_with("Not")?coral:white,false,1136);
        if(!message.empty() && !discBytes && zipBytes)
            c.text(72,334,20,"The Deluxe ZIP is still there, "+gigabytes(zipBytes)+" GB.",muted,false,1136);
        const bool playable=module && image_ready;
        if(!playable)c.text(72,384,22,module?image_status:"This is the launcher only. Playing needs the NRO built from your own game.",coral,false,1136);
        if(playable && left)hints(c,{{"A","Play"},{"X","Delete install files"},{"B","Back"}});
        else if(playable)hints(c,{{"A","Play"},{"B","Back"}});
        else if(left)hints(c,{{"X","Delete install files"},{"Y","Game files"},{"B","Back"}});
        else hints(c,{{"Y","Game files"},{"B","Back"}});
        return;
    }
    struct Row {const char* name;const char* what;const fs::path& file;const string& problem;};
    const Row rows[]={{"Rock Band 3","A disc image for the Xbox 360. Its name ends in .iso.",sources.iso,sources.isoProblem},
        {"Rock Band 3 Deluxe","The Xbox download from rb3dx.milohax.org, RB3DX-Xbox.zip.",sources.zip,sources.zipProblem}};
    for(int i=0;i<2;++i){
        const int y=176+i*92;
        const auto& r=rows[i];
        line(c,y);
        c.text(72,y+38,25,r.name,white,true);
        c.text(72,y+70,20,r.problem.empty()?string(r.what):r.problem,r.problem.empty()?muted:coral);
        const bool found=!r.file.empty();
        c.right(1208,y+38,22,!found?"Not found":ui::ShortPath(pathText(r.file.filename()),560,[&](auto t){return float(c.width(22,t,true));}),
                found && r.problem.empty()?green:coral,true);
    }
    line(c,176+2*92);
    if(sources.ready()){
        c.text(72,410,22,"Ready. The finished game takes "+gigabytes(sources.bytes)+" GB"+
            (sources.free?", and the SD card has "+gigabytes(*sources.free)+" GB free.":"."),white,false,1136);
        c.text(72,444,20,"Both files stay as they are. When the install is done you can choose to delete them.",muted,false,1136);
        if(data.ok)c.text(72,478,20,"The game is already installed. Installing again only copies what is missing or new.",muted,false,1136);
    }else{
        c.text(72,410,22,"Copy both files into this folder on the SD card:",white);
        c.text(72,444,22,pathText(base),white,true,1136);
        c.text(72,478,20,"The disc image is larger than 4 GB, so the SD card has to be formatted as exFAT.",muted,false,1136);
    }
    if(!message.empty())c.text(72,611,22,message,message=="Looked again"?white:coral,true,1136);
    if(sources.ready())hints(c,{{"A","Install"},{"X","Look again"},{"Y","Game files"},{"B","Back"}});
    else hints(c,{{"A","Look again"},{"Y","Game files"},{"B","Back"}});
}
void Launcher::settings(const Canvas& c,double now){
    const string rows[]={"Volume","P"+std::to_string(seat+1)+" instrument","P"+std::to_string(seat+1)+" controls","Launcher frame rate","Test sound","Menu graphics","Guitar strum","Microphone"};
    int ms=audio_service.Position();
    const auto stats=audio_service.Stats();
    if(ms>=4000){
        message="Played "+std::to_string(stats.released_blocks)+" blocks, "+std::to_string(stats.underruns)+" underruns";
        audio_service.Stop();ms=-1;
    }else if(ms<0 && audio_service.Scheduled() && audio_service.Error()){
        message="Audio stopped. Device error "+std::to_string(audio_service.Error());
        audio_service.Stop();
    }
    const string values[]={std::to_string(volume)+"%",label(instruments[seat]),Controls(seat).standard()?"Standard":"Changed",show_fps?"Show":"Hide",ms>=0?"Stop":"Play",
                           fast_menus?"Fast":"Animated",tap_strum?"Tap":"Manual",microphone?"On":"Off"};
    static_assert(std::size(rows)==settingsCount && std::size(values)==settingsCount);
    for(int i=0;i<settingsCount;++i){
        const int y=176+44*i;
        const bool lit=i==option;
        if(lit)chosen(c,72,float(y),660,43);
        else if(i && i-1!=option)line(c,y,72,660);
        c.text(72,y+31,24,rows[i],lit?white:RGB(198,192,183),lit);
        const int n=lit?int(ui::ArrowNudge(1,now)-ui::ArrowNudge(-1,now)):0;
        c.right(732+n,y+31,24,values[i],lit?gold:white,true);
    }
    c.text(820,208,19,option==MicrophoneRow?"Microphone":"Sound",muted);
    const auto meter=[&](int count,int hot){
        for(int i=0;i<8;i++)c.box(float(820+i*49),316,41,10,2,i<count?(i>=hot?colors[1]:gold):rule);
    };
    const auto target=AudioRouteTarget();
    const bool onGuitar=AudioRouteOnGuitar();
    const auto save=[&]{hints(c,{{"<","Change"},{"L R","Player"},{"X","Test sound"},{"Y","Reset"},{"+","Save"},{"B","Back"}});};
    if(option==MicrophoneRow){
        // The same bars show how loud the singer is.
        c.text(820,246,30,!microphone?"Off":MicrophoneReady()?"Listening":"Not ready",MicrophoneReady()?white:muted,true,388);
        c.text(820,284,20,microphone?"Sing to test. Half of the bars is plenty.":"Turn it on to sing.",muted,false,388);
        meter(MicrophoneLevel(),7);
        const string mic=MicrophoneStatus();
        c.text(72,578,22,!microphone?"Sing with the console's microphone, or a headset's.":mic.empty()?"Starting":mic,white,true,1136);
        c.text(72,611,20,"In the game, a second controller joins and picks Vocals. The game does not play your voice back.",muted);
        save();
        return;
    }
    c.text(820,246,30,target.empty()?"48 kHz stereo":target,onGuitar?coral:white,true,388);
    c.text(820,284,20,onGuitar?"The guitar is also a USB headset.":ms>=0?"Playing eight clicks":"Test it with eight clicks.",muted,false,388);
    const int beat=ms<0?-1:module?int(module->timeToTick(ms,120.)/480.):ms/500;
    meter(beat+1,8);
    if(onGuitar && (option==VolumeRow || option==TestSoundRow) && message.empty()){
        c.text(72,578,22,"The console sends all sound to the guitar. To change it:",coral,true);
        c.text(72,611,20,"HOME Menu, System Settings, Audio, Audio Output Source. Choose the speakers or the TV.",muted);
        save();
        return;
    }
    const bool padtar=option==InstrumentRow && instruments[seat]==1;
    c.text(72,578,22,!message.empty()?message:
           option==ControlsRow?"Choose which button plays each fret, pad and strum.":
           option==StrumRow?"How a guitar without a strum bar plays, such as a Joy-Con or a gamepad.":
           option==GraphicsRow?"Animated can be much slower.":
           option==TestSoundRow?"Plays through the console's current output.":
           option==FrameRateRow?"Shows the refresh rate and more in the corner of this launcher.":
           padtar?"Gamepad sends Xbox 360 controls, for the Padtar of Rock Band 3 Deluxe.":
           option==InstrumentRow?"Each player can use a different instrument.":"The loudness of the whole game.",white,true,1136);
    c.text(72,611,20,option==ControlsRow?"Blue and yellow the wrong way round on your guitar? This is the place. Press A to open it.":
           option==StrumRow?(tap_strum?"Tap: press a fret or chord to strum. Hold it for long notes.":"Manual: hold the fret or chord and press D-pad Up or Down to strum."):
           option==GraphicsRow?"Fast holds 3D backgrounds while a menu loads. Animated draws each scene.":
           padtar?"Frets are ZL, L, R, ZR and A. Minus is overdrive, the left stick is the whammy bar.":
           option==InstrumentRow?"Guitar, Drums or Gamepad. A USB guitar is always a guitar.":"",muted);
    save();
}
void Launcher::devices(const Canvas& c){
    bool padtar=instruments[0]==1;
    for(int i=1;i<4;++i)if(Pads()[i].connected && instruments[i]==1)padtar=true;
    // Not with a guitar: its frets and strum bar are the controls.
    if(Pads()[0].guitar)padtar=false;
    const bool usb=std::ranges::any_of(Pads(),[](const auto& p){return p.connected && p.guitar;});
    for(int i=0;i<4;i++){
        const auto& p=Pads()[i];
        const int top=176+i*96;
        line(c,top);
        c.title(72,top+63,44,"P"+std::to_string(i+1),p.connected?white:RGB(98,93,88));
        c.text(150,top+44,24,p.connected?p.name:"Not connected",p.connected?white:muted,p.connected,300);
        if(!p.connected)continue;
        c.text(150,top+74,19,p.pressed.empty()?string(p.guitar?"USB guitar":label(instruments[i])):p.pressed,muted,false,440);
        const auto held=heldBy(i+1);
        if(!held)continue;
        DrawKeys(c,671,top+22,held->drums,held->frets);
        c.right(1208,top+55,20,held->extra,white,true);
    }
    line(c,176+4*96);
    bool changed=false;
    for(int i=0;i<4;++i)changed|=Pads()[i].connected && !Controls(i).standard();
    c.text(72,592,20,changed?"The frets above follow your own controls. Settings, Controls changes them.":padtar?"Gamepad frets are ZL, L, R, ZR and A. Minus is overdrive, the left stick is the whammy bar.":
           tap_strum?"Guitar frets are A, B, Y, X and L. Tap one to strum it, hold it for long notes. ZR is the whammy bar.":
           "Guitar frets are A, B, Y, X and L. Hold them and press D-pad Up or Down to strum. ZR is the whammy bar.",white);
    c.text(72,622,20,changed?"":"Drum pads are B, Y, X and A. The kick is L or R.",muted);
    hints(c,{{"+","Back"}});
    c.right(1208,687,19,UsbGuitarStatus(),usb?green:muted);
}
void Launcher::remap(const Canvas& c,double now){
    const auto& pad=Pads()[seat];
    const auto parts=partsOf(instruments[seat],pad.guitar);
    const auto& map=Controls(seat);
    part=std::min(part,int(parts.size())-1);
    c.text(72,172,22,"Player "+std::to_string(seat+1)+", "+(pad.guitar?"USB guitar":label(instruments[seat])),white,true);
    c.right(732,172,20,pad.connected?pad.name:"Not connected",muted);
    constexpr int step=37,top=188;
    for(int i=0;i<int(parts.size());++i){
        const int y=top+step*i;
        const auto& p=parts[i];
        const bool lit=i==part,asking=lit && listen!=Listen::Off && listen!=Listen::Release;
        const auto button=map.button(p.bit);
        if(lit)chosen(c,72,float(y),660,float(step-1));
        else if(i && i-1!=part)line(c,y,72,660);
        if(p.fret>=0)c.disc(84,float(y)+18.5f,8,8,colors[p.fret]);
        c.text(108,y+26,21,p.name,lit?white:RGB(198,192,183),lit);
        c.right(732,y+26,21,asking?"Press a button":buttonText(button,pad.guitar),asking||button!=p.bit?gold:white,true);
    }
    // What the game gets, to try the result at once.
    c.text(820,208,19,"Try it",muted);
    if(const auto held=heldBy(seat+1)){
        DrawKeys(c,820,232,held->drums,held->frets);
        c.text(820,310,20,held->extra,white,true,388);
    }
    if(listen==Listen::Press){
        const int left=std::max(1,int(std::ceil(listenEnd-now)));
        c.text(72,592,22,string("Press the button for ")+parts[part].name+". "+std::to_string(left),gold,true,1136);
        c.text(72,622,20,"Or wait to leave it as it is.",muted);
        return;
    }
    c.text(72,592,22,!message.empty()?message:"The two buttons trade places, so every part keeps a button.",
           message.starts_with("Cannot")?coral:white,true,1136);
    c.text(72,622,20,pad.guitar?"Its strum bar and whammy bar always work.":
           instruments[seat]==input::kSubtypeGuitarAlternate?(tap_strum?"Does your guitar have a strum bar? Then set Guitar strum to Manual in the settings.":
           "The right stick also works as the whammy bar."):"These are for the game. The launcher's menus keep the standard buttons.",muted,false,1136);
    hints(c,{{"A","Change"},{"X","Swap blue and yellow"},{"L R","Player"},{"Y","Reset"},{"+","Save"},{"B","Back"}});
}
void Launcher::songs(const Canvas& c){
    int n=int(library.songs.size());
    c.text(72,186,22,ui::Thousands(n)+(n==1?" song":" songs")+(library.truncated?", limited scan":""),white,true);
    int start=std::clamp(song-3,0,std::max(0,n-maxRows));
    for(int i=start;i<std::min(start+maxRows,n);++i){
        const auto& s=library.songs[i];
        const int y=212+(i-start)*54;
        if(i==song)chosen(c,72,float(y),1136,53);
        else if(i-1!=song)line(c,y);
        c.text(72,y+35,24,s.title,white,i==song,602);
        c.text(704,y+35,22,s.artist,muted,false,486);
    }
    if(worker.Busy() || worker.Failed()){
        c.text(72,290,28,worker.Busy()?"Scanning local songs...":"Could not scan. Press X to retry.",white,true);
    }else if(!n){
        c.text(72,290,28,"No local songs found",white,true);
        c.text(72,330,22,"Add your own song.ini folders or .sng files under",muted);
        c.text(72,364,22,pathText(base/"songs"),white,true,1120);
    }
    c.text(72,627,20,"This list only reads titles. The game does not load these songs yet.",muted);
    hints(c,{{"v","Browse"},{"<","Page"},{"X","Refresh"},{"B","Back"}});
}
}  // namespace band3::nx2
