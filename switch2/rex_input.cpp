// SPDX-License-Identifier: GPL-2.0-only
// libounce input driver and slopband3's native input factory on ReXGlue 0.10.1.
#include "rex_input.h"
#include "pad_history.h"
#include "guest/xam_input.h"
#include "src/Input/input_lock.h"
#include "src/Input/xinput_state.h"
#include <rex/input/input_system.h>
#include <rex/ui/virtual_key.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>

namespace band3::input {
// Construct before the prepared system so its destructor may safely lock.
namespace { std::recursive_mutex input_mutex; }
std::recursive_mutex& InputLock() { return input_mutex; }
}

namespace {
using namespace band3::input;
using rex::X_RESULT;
using rex::X_STATUS;
namespace ri=rex::input;
using ri::DeviceId;
using ri::DeviceInfo;
using Pad=band3::nx2::PadInfo;
using VK=rex::ui::VirtualKey;

struct Device {
    DeviceInfo info{};
    uint64_t connection=0;
    Gamepad360 state{};
    Caps360 caps{};
    uint32_t packet=0;
    std::deque<ri::X_INPUT_KEYSTROKE> edges;
};
struct Session {
    std::array<Device,4> slots{};
    PlayerRoute route=kSameRoute;
    ri::InputSystem* receiver=nullptr;
    int blockers=0;
    bool ready=false;
    uint64_t next=0;
};
Session session;
std::unique_ptr<ri::InputSystem> prepared;

Device* findDevice(DeviceId id){
    if(id==DeviceId::kInvalid)return nullptr;
    for(auto& d:session.slots)if(d.info.id==id)return &d;
    return nullptr;
}

Gamepad360 asInstrument(const Pad& p,bool drums){
    const auto buttons=band3::nx2::InstrumentButtons(p.buttons,p.x,p.y);
    auto down=[&](uint16_t b){return bool(buttons&b);};
    NavInputs nav{};
    nav.start=down(xbox::kStart);nav.back=down(xbox::kBack);
    nav.dpad_up=down(xbox::kDpadUp);nav.dpad_down=down(xbox::kDpadDown);
    nav.dpad_left=down(xbox::kDpadLeft);nav.dpad_right=down(xbox::kDpadRight);
    if(drums){
        DrumInputs kit{};
        kit.nav=nav;
        kit.pads={uint8_t(127*down(xbox::kButtonB)),uint8_t(127*down(xbox::kButtonY)),
                  uint8_t(127*down(xbox::kButtonX)),uint8_t(127*down(xbox::kButtonA))};
        kit.kick1=down(xbox::kLeftShoulder);kit.kick2=down(xbox::kRightShoulder);
        return EncodeDrums(kit);
    }
    GuitarInputs g{};
    g.nav=nav;
    g.frets={down(xbox::kButtonA),down(xbox::kButtonB),down(xbox::kButtonY),
             down(xbox::kButtonX),down(xbox::kLeftShoulder)};
    g.strum_up=nav.dpad_up;g.strum_down=nav.dpad_down;
    g.solo=down(xbox::kRightShoulder);
    g.tilt=p.zl?1.f:std::clamp((float(p.other_y)-4096.f)/28671.f,0.f,1.f);
    // Down on a gamepad's right stick. Guitars with Santroller's firmware move
    // it to the left, from the centre, while they pose as a Switch controller.
    g.whammy=p.zr?1.f:std::clamp((-float(std::min(p.other_x,p.other_y))-4096.f)/28672.f,0.f,1.f);
    return EncodeGuitar(g);
}
void queueEdges(Device& d,uint16_t buttons){
    static constexpr std::pair<uint16_t,VK> keys[]={
        {xbox::kButtonA,VK::kXInputPadA},{xbox::kButtonB,VK::kXInputPadB},
        {xbox::kButtonX,VK::kXInputPadX},{xbox::kButtonY,VK::kXInputPadY},
        {xbox::kDpadUp,VK::kXInputPadDpadUp},{xbox::kDpadDown,VK::kXInputPadDpadDown},
        {xbox::kDpadLeft,VK::kXInputPadDpadLeft},{xbox::kDpadRight,VK::kXInputPadDpadRight},
        {xbox::kStart,VK::kXInputPadStart},{xbox::kBack,VK::kXInputPadBack},
        {xbox::kLeftShoulder,VK::kXInputPadLShoulder},{xbox::kRightShoulder,VK::kXInputPadRShoulder},
        {xbox::kLeftThumb,VK::kXInputPadLThumbPress},{xbox::kRightThumb,VK::kXInputPadRThumbPress}};
    for(auto [bit,vk]:keys)if((d.state.buttons^buttons)&bit){
        ri::X_INPUT_KEYSTROKE k{};
        k.virtual_key=static_cast<uint16_t>(vk);
        k.flags=(buttons&bit)?ri::X_INPUT_KEYSTROKE_KEYDOWN:ri::X_INPUT_KEYSTROKE_KEYUP;
        if(d.edges.size()==64)d.edges.pop_front();
        d.edges.push_back(k);
    }
}

class Driver final : public ri::InputDriver {
public:
    Driver():InputDriver(nullptr,0){}
    X_STATUS Setup() override {return X_STATUS_SUCCESS;}
    void EnumerateDevices(std::vector<DeviceInfo>& out) override {
        for(auto& d:session.slots)if(d.connection)out.push_back(d.info);
    }
    X_RESULT GetDeviceState(DeviceId id,ri::X_INPUT_STATE* out) override {
        auto d=findDevice(id);
        if(!d)return X_ERROR_DEVICE_NOT_CONNECTED;
        if(!out)return X_ERROR_INVALID_PARAMETER;
        out->packet_number=d->packet;
        StoreGamepad(is_active()?d->state:Gamepad360{},out->gamepad);
        return X_ERROR_SUCCESS;
    }
    X_RESULT GetDeviceCapabilities(DeviceId id,uint32_t,ri::X_INPUT_CAPABILITIES* out) override {
        auto d=findDevice(id);
        if(!d)return X_ERROR_DEVICE_NOT_CONNECTED;
        if(!out)return X_ERROR_INVALID_PARAMETER;
        StoreCaps(d->caps,*out);
        return X_ERROR_SUCCESS;
    }
    X_RESULT SetDeviceVibration(DeviceId id,ri::X_INPUT_VIBRATION*) override {
        return findDevice(id)?X_ERROR_FUNCTION_FAILED:X_ERROR_DEVICE_NOT_CONNECTED;
    }
    X_RESULT GetDeviceKeystroke(DeviceId id,uint32_t,ri::X_INPUT_KEYSTROKE* out) override {
        auto d=findDevice(id);
        if(!d)return X_ERROR_DEVICE_NOT_CONNECTED;
        if(!out)return X_ERROR_INVALID_PARAMETER;
        if(d->edges.empty()||!is_active())return X_ERROR_EMPTY;
        *out=d->edges.front();d->edges.pop_front();return X_ERROR_SUCCESS;
    }
};

// Preserve slopband3's seats even if the user changes instrument type with
// a vacant slot. ReXGlue may give a newly enumerated device a lower ordinal.
class Assignment final: public ri::DeviceAssignment {
    ri::SlotAssignment map;
public:
    void OnDevicesChanged(const std::vector<DeviceInfo>& devices) override {
        auto fixed=devices;
        for(auto& info:fixed)if(auto* d=findDevice(info.id))info.ordinal=d->info.ordinal;
        map.OnDevicesChanged(fixed);
    }
    void DevicesForUser(uint32_t i,std::vector<DeviceId>& out)const override {
        out.clear();
        if(i<session.route.size())map.DevicesForUser(session.route[i],out);
    }
};
class NativeSystem final: public ri::InputSystem {
public:
    NativeSystem():ri::InputSystem(nullptr){}
    void Shutdown() override {
        std::lock_guard lock(InputLock());
        if(session.receiver==this)session.ready=false;
        ri::InputSystem::Shutdown();
    }
    ~NativeSystem() override {
        std::lock_guard lock(InputLock());
        if(session.receiver==this){
            session.receiver=nullptr;session.ready=false;session.blockers=0;
            session.route=kSameRoute;
        }
    }
};
uint32_t userOf(const Device& d){
    return uint32_t(std::find(session.route.begin(),session.route.end(),d.info.ordinal)-session.route.begin());
}
}

// Guest polling and the main thread both rebuild the SDK device list. Keep
// the receiver under the launcher lock for the whole call, including copyout.
// Temporary wire objects also support unaligned guest addresses.
extern "C" uint32_t band3_nx2_xam_input(Band3InputOp operation,
    uint32_t user,uint32_t flags,uint8_t* buffer,size_t length) noexcept {
    try {
        std::lock_guard lock(band3::input::InputLock());
        auto* receiver=session.receiver;
        if(!receiver || !session.ready || user>=4)return X_ERROR_DEVICE_NOT_CONNECTED;
        auto output=[&]<class T>(T& wire,auto request)->uint32_t {
            if(!buffer || length!=sizeof(T))return X_ERROR_BAD_ARGUMENTS;
            const auto result=request();
            if(result==X_ERROR_SUCCESS)std::memcpy(buffer,&wire,sizeof(T));
            return result;
        };
        switch(operation){
        case Band3InputOp::State:{
            // XAM accepts a null state pointer to query connectivity.
            if(!buffer && !length)return receiver->GetState(user,nullptr);
            ri::X_INPUT_STATE state{};
            return output(state,[&]{return receiver->GetState(user,&state);});
        }
        case Band3InputOp::Caps:{
            ri::X_INPUT_CAPABILITIES caps{};
            return output(caps,[&]{return receiver->GetCapabilities(user,flags,&caps);});
        }
        case Band3InputOp::Vibration:{
            ri::X_INPUT_VIBRATION vibration{};
            if(!buffer || length!=sizeof(vibration))return X_ERROR_BAD_ARGUMENTS;
            std::memcpy(&vibration,buffer,sizeof(vibration));
            return receiver->SetState(user,&vibration);
        }
        case Band3InputOp::Keystroke:{
            ri::X_INPUT_KEYSTROKE key{};
            return output(key,[&]{return receiver->GetKeystroke(user,flags,&key);});
        }
        }
        return X_ERROR_BAD_ARGUMENTS;
    } catch (...) {
        return X_ERROR_FUNCTION_FAILED;
    }
}

namespace rex::input {
std::unique_ptr<InputSystem> CreateDefaultInputSystem(bool tool_mode){
    auto system=std::make_unique<NativeSystem>();
    if(!tool_mode){
        auto driver=std::make_unique<Driver>();
        if(driver->Setup()!=X_STATUS_SUCCESS)return {};
        system->AddDriver(std::move(driver));
    }
    system->SetDeviceAssignment(std::make_unique<Assignment>());
    return system;
}
}

namespace band3::nx2 {
void PublishPads(const std::array<PadInfo,4>& pads,const std::array<int,4>& instruments){
    std::lock_guard lock(input::InputLock());
    for(size_t i=0;i<pads.size();++i){
        const auto& p=pads[i];auto& d=session.slots[i];
        if(!p.connected||!p.connection){if(d.connection)d={};continue;}
        const bool drums=!p.guitar && instruments[i]==input::kSubtypeDrums;
        const bool pad=!p.guitar && instruments[i]==input::kSubtypeGamepad;
        // Standard wireless pad. Both analog triggers and all four stick
        // axes are present. No instrument-specific button encoding.
        // A real guitar reports what slopband3 reports for it on the desktop.
        const auto caps=p.guitar ? input::GuitarCaps(false) : pad ? input::Caps360{input::kSubtypeGamepad,2,
            {0xf3ff,255,255,-64,-64,-64,-64}} : drums?input::DrumCaps():input::GuitarCaps();
        bool fresh=d.connection!=p.connection || d.caps.sub_type!=caps.sub_type;
        if(fresh){
            d={};d.connection=p.connection;d.caps=caps;
            d.info.id=static_cast<DeviceId>(++session.next);
            d.info.name=p.name;d.info.subtype=caps.sub_type;
            d.info.ordinal=uint32_t(i);
            d.info.guid="libounce-"+std::to_string(p.connection);
        }
        auto state=p.guitar ? p.strings : pad ? input::Gamepad360{p.buttons,uint8_t(p.zl?255:0),uint8_t(p.zr?255:0),
                                         p.x,p.y,p.other_x,p.other_y} : asInstrument(p,drums);
        if(fresh||d.state!=state){
            if(!fresh && !session.blockers)queueEdges(d,state.buttons);
            ++d.packet;d.state=state;
        }
    }
}
void CloseLauncherInput(){
    std::lock_guard lock(input::InputLock());
    prepared.reset();
    if(!session.receiver){
        session.slots={};session.route=input::kSameRoute;session.ready=false;session.blockers=0;
    }
}
}

namespace band3::input {
void PrepareInputSystem(rex::ui::Window* window){
    std::lock_guard lock(InputLock());
    if(prepared||session.receiver)return;
    prepared=ri::CreateDefaultInputSystem(false);
    prepared->AttachWindow(window);
    prepared->Setup();
}
void ReadyInputForGame(){
    std::lock_guard lock(InputLock());
    if(!prepared||session.ready)return;
    for(auto& d:session.slots)d.edges.clear();
    // Suppress the menu button that accepted the handoff until its key-up.
    prepared->AddUIInputBlocker();
    prepared->RemoveUIInputBlocker();
    prepared->RearmDeviceEvents();
    session.ready=true;
}
std::unique_ptr<rex::system::IInputSystem> CreateInputSystem(bool tool_mode){
    std::lock_guard lock(InputLock());
    if(tool_mode)return ri::CreateDefaultInputSystem(true);
    if(session.receiver)return {};
    PrepareInputSystem(nullptr);
    ReadyInputForGame();
    session.receiver=prepared.get();
    return std::move(prepared);
}
ri::InputSystem* GameInputSystem(){std::lock_guard lock(InputLock());return session.receiver;}
bool RemapPlayers(const PlayerRoute& remap){
    std::lock_guard lock(InputLock());
    if(!prepared&&!session.receiver)return false;
    const auto next=RemapRoute(session.route,remap);
    if(!next)return false;
    session.route=*next;return true;
}
void AddGameInputBlocker(ri::InputSystem& system){
    std::lock_guard lock(InputLock());
    if(session.blockers++==0)for(auto& d:session.slots)d.edges.clear();
    system.AddUIInputBlocker();
}
void RemoveGameInputBlocker(ri::InputSystem& system){
    std::lock_guard lock(InputLock());
    if(session.blockers){--session.blockers;system.RemoveUIInputBlocker();}
}
bool GameInputBlocked(){std::lock_guard lock(InputLock());return session.blockers!=0;}

std::vector<InputDevice> PlayerDevices(){
    std::lock_guard lock(InputLock());
    std::vector<InputDevice> out;
    for(const auto& d:session.slots)if(d.connection){
        out.push_back({uint64_t(d.info.id),d.info.name,d.info.guid,DeviceKind::kPad,int(userOf(d)+1)});
    }
    return out;
}
std::optional<Caps360> ReadInputCaps(uint64_t id){
    std::lock_guard lock(InputLock());
    auto d=findDevice(DeviceId(id));
    if(!prepared||session.ready||!d)return {};
    ri::X_INPUT_CAPABILITIES caps{};
    if(prepared->GetCapabilities(userOf(*d),0,&caps)!=X_ERROR_SUCCESS)return {};
    return LoadCaps(caps);
}
std::optional<Gamepad360> ReadInputState(uint64_t id){
    std::lock_guard lock(InputLock());
    auto d=findDevice(DeviceId(id));
    if(!prepared||session.ready||!d)return {};
    ri::X_INPUT_STATE state{};
    if(prepared->GetStateForUI(userOf(*d),&state)!=X_ERROR_SUCCESS)return {};
    return LoadGamepad(state.gamepad);
}
} // namespace band3::input
