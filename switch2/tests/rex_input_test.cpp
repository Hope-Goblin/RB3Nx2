// SPDX-License-Identifier: GPL-2.0-only
#include <cassert>
#include <array>
#include <cstdio>
#include <atomic>
#include <thread>
#include <chrono>
#include "switch.h"
#include "../rex_input.h"
#include "../guest/xam_input.h"
#include "../rex_memory.h"
#include "src/Input/input_lock.h"
#include "src/Input/xinput_state.h"
#include <rex/input/input_system.h>
#include <rex/ui/virtual_key.h>

using namespace band3::nx2;
using namespace band3::input;
using rex::X_RESULT;
using rex::X_STATUS;
namespace rx=rex::input;
static void CheckMemory(){
    MemoryWindows m;
    std::array<std::byte,8192> pcm{};
    assert(m.BindPhysical(0,pcm));
    assert(m.Virtual(0xa0000001,17).data()==pcm.data()+1);
    assert(m.Virtual(0xc0000000,8192).data()==pcm.data());
    assert(m.Virtual(0x7f000003,57).data()==pcm.data()+3);
    assert(m.Virtual(0xe0000000,4096).data()==pcm.data()+4096);
    assert(m.Physical(0xe0000000,4096).data()==pcm.data());
    assert(m.Virtual(0xe0000000,4097).empty());
    assert(!m.BindVirtual(0xc0000004,pcm));
    assert(!m.BindVirtual(0xffffffff,pcm));
    assert(!m.BindPhysical(0x1ffffff0,pcm));
    assert(!m.BindVirtual(0x3ffffff0,pcm));
    assert(m.Virtual(0xa0000000,SIZE_MAX).empty());
    assert(m.Physical(0,SIZE_MAX).empty());
    assert(m.BindVirtual(0x81000000,pcm));
    assert(m.Virtual(0x91000000,1).data()==pcm.data());
    assert(m.Virtual(0x90000000,5).empty());
    assert(m.BindVirtual(0x40000000,pcm));
    assert(m.Virtual(0x40000011,16).data()==pcm.data()+17);
    assert(m.BindVirtual(0,pcm));
    assert(m.Virtual(0,1).data()==pcm.data());
    assert(m.Virtual(0x7efffffe,4).empty());
    m.Clear();
    assert(m.Physical(0,1).empty() && m.Virtual(0x91000000,1).empty());
    for(unsigned i=0;i<32;++i)assert(m.BindPhysical(i*8192,pcm));
    assert(!m.BindPhysical(32*8192,pcm));
}
static void CheckGameInput(){
    using namespace std::chrono_literals;
    InitPads();
    for(auto& f:fixture)f={};
    fixture[32]={HidNpadStyleTag_NpadHandheld,0};
    fixture[0]={HidNpadStyleTag_NpadFullKey,0};
    PrepareInputSystem(nullptr);
    PollPads(0.);
    fixture[0].buttons=HidNpadButton_A;
    PollPads(.04);
    const auto primary=Pads()[1].connection;
    PublishPads(Pads(),7);
    auto owner=CreateInputSystem(false);
    assert(owner);
    StartGamePads();
    rx::X_INPUT_STATE state{};
    auto sample=[&](){
        PublishPads(PollGamePads(),7);
        assert(band3_nx2_xam_input(Band3InputOp::State,0,0,
            reinterpret_cast<uint8_t*>(&state),sizeof(state))==X_ERROR_SUCCESS);
        return uint16_t(state.gamepad.buttons);
    };
    assert(sample()==0 && Pads()[0].connection==primary);
    fixture[0].buttons=0;
    SampleGamePads();
    // Left stick Down followed by a short A before the next real poll.
    fixture[0].stick[0].y=-32768; SampleGamePads();
    fixture[0].stick[0].y=0; SampleGamePads();
    fixture[0].buttons=HidNpadButton_A; SampleGamePads();
    fixture[0].buttons=0;
    for(int i=0;i<12;++i)SampleGamePads();
    assert(sample()==xbox::kDpadDown);
    const uint32_t packet=state.packet_number;
    std::this_thread::sleep_for(35ms);
    assert(sample()==0 && state.packet_number==packet+1);
    std::this_thread::sleep_for(15ms);
    assert(sample()==xbox::kButtonA && state.packet_number==packet+2);
    std::this_thread::sleep_for(35ms);
    assert(sample()==0 && state.packet_number==packet+3);
    assert(sample()==0 && state.packet_number==packet+3);
    fixture[0]={};
    assert(sample()==0 && Pads()[0].name=="Handheld");
    fixture[32].buttons=HidNpadButton_Down; SampleGamePads();
    fixture[32].buttons=0;
    assert(sample()==xbox::kDpadDown);
    fixture[32]={};
    fixture[0]={HidNpadStyleTag_NpadJoyDual,HidNpadButton_A};
    assert(sample()==0 && Pads()[0].name=="Joy-Con pair");
    fixture[0].buttons=0; SampleGamePads();
    fixture[0].buttons=HidNpadButton_A; SampleGamePads();
    assert(sample()==xbox::kButtonA);
    // A trigger chord can start and end between title polls. Both axes
    // must be delivered together, with no guitar strum or stick D-pad.
    fixture[0].buttons=0;SampleGamePads();
    const std::array<int,4> types={kSubtypeGamepad,7,8,7};
    auto readpad=[&](bool stage){
        PublishPads(PollGamePads(&types,stage),types);
        assert(band3_nx2_xam_input(Band3InputOp::State,0,0,
            reinterpret_cast<uint8_t*>(&state),sizeof(state))==X_ERROR_SUCCESS);
        return LoadGamepad(state.gamepad);
    };
    fixture[0]={HidNpadStyleTag_NpadFullKey,0};
    assert(readpad(false)==Gamepad360{});
    rx::X_INPUT_CAPABILITIES caps{};
    assert(band3_nx2_xam_input(Band3InputOp::Caps,0,0,
            reinterpret_cast<uint8_t*>(&caps),sizeof(caps))==X_ERROR_SUCCESS);
    assert(LoadCaps(caps).sub_type==kSubtypeGamepad);
    fixture[0].stick[0]={-32000,18000};
    fixture[0].stick[1]={100,-14300};
    fixture[0].buttons=HidNpadButton_ZL|HidNpadButton_ZR|HidNpadButton_A;
    SampleGamePads();
    fixture[0].buttons=0;SampleGamePads();
    auto pad=readpad(true);
    assert(pad.buttons==xbox::kButtonA && pad.left_trigger==255 && pad.right_trigger==255);
    assert(pad.thumb_lx==-32000 && pad.thumb_ly==18000 && pad.thumb_rx==100 && pad.thumb_ry==-14300);
    std::this_thread::sleep_for(35ms);
    pad=readpad(false);
    assert(!pad.buttons && !pad.left_trigger && !pad.right_trigger && pad.thumb_lx==-32000);
    std::puts("PASS gamepad subtype, trigger chord, held analog sticks, release, no instrument conversion");
    StopGamePads();
    owner->Shutdown(); owner.reset();
    CloseLauncherInput();
    std::puts("PASS HID short taps, game handoff, player 1, stick, docking and XAM packet sequence");
}
int main(){
    CheckMemory();
    InitPads();
    double now=0;
    int instrument=7;
    auto update=[&]{PollPads(now+=.02);PublishPads(Pads(),instrument);};
    PrepareInputSystem(nullptr);
    fixture[32]={2,0};fixture[0]={1,0};update();
    auto devices=PlayerDevices();
    assert(devices.size()==2 && devices[0].player==1 && devices[1].player==2);
    auto original=devices[0].id;auto second=devices[1].id;
    assert(ReadInputCaps(original)==GuitarCaps());
    fixture[32].buttons=HidNpadButton_A|HidNpadButton_X|HidNpadButton_Up|HidNpadButton_ZR;
    update();
    auto guitar=DecodeGuitar(ReadInputState(original).value());
    assert(guitar.strum_up && guitar.frets[kGreen] && guitar.frets[kBlue] && guitar.whammy>.99f);
    // A Switch guitar's whammy bar pulls the right stick to the left.
    fixture[32].buttons=0;fixture[32].stick[1]={-32767,0};update();
    assert(DecodeGuitar(ReadInputState(original).value()).whammy>.99f);
    fixture[32].stick[1]={3000,2000};update();
    assert(DecodeGuitar(ReadInputState(original).value()).whammy<.01f);
    fixture[32]={};update();
    assert(!ReadInputCaps(original) && !ReadInputState(original));
    assert(PlayerDevices()[0].player==2 && PlayerDevices()[0].id==second);
    instrument=8;
    fixture[0].buttons=HidNpadButton_B|HidNpadButton_L|HidNpadButton_R;update();
    auto drums=PlayerDevices()[0];
    assert(drums.id!=second && !ReadInputState(second) && drums.player==2);
    assert(ReadInputCaps(drums.id)==DrumCaps());
    auto kit=DecodeDrums(ReadInputState(drums.id).value(),DrumCaps());
    assert(kit.pads[0]==127 && kit.kick1 && kit.kick2);
    fixture[32]={2,0};update();
    assert(PlayerDevices()[0].id!=original);
    assert(!RemapPlayers({1,1,2,3}));
    assert(RemapPlayers({1,0,2,3}));
    ReadyInputForGame();
    assert(!ReadInputState(drums.id));
    auto owner=CreateInputSystem(false);
    auto* sdk=GameInputSystem();
    assert(owner && sdk && sdk==owner.get() && !CreateInputSystem(false));
    unsigned notifications=0;
    sdk->SetDeviceEvent([&](uint32_t user,bool on){if(user==0 && on)++notifications;});
    rx::X_INPUT_STATE state{};
    assert(sdk->GetState(0,&state)==X_ERROR_SUCCESS);
    assert(state.gamepad.buttons==0 && notifications==1);
    rx::X_INPUT_KEYSTROKE key{};
    assert(sdk->GetKeystroke(0,0,&key)==X_ERROR_EMPTY);
    fixture[0].buttons=0;update();
    sdk->GetState(0,&state);
    while(sdk->GetKeystroke(0,0,&key)==X_ERROR_SUCCESS){}
    fixture[0].buttons=HidNpadButton_A;update();
    sdk->GetState(0,&state);
    auto pkt=uint32_t(state.packet_number);
    assert(LoadGamepad(state.gamepad).buttons&xbox::kButtonA);
    assert(reinterpret_cast<const unsigned char*>(&state.gamepad.buttons)[0]==0x10);
    assert(sdk->GetKeystroke(0,0,&key)==X_ERROR_SUCCESS && key.user_index==0);
    assert(key.virtual_key==uint16_t(rex::ui::VirtualKey::kXInputPadA));
    update();sdk->GetState(0,&state);assert(state.packet_number==pkt);
    AddGameInputBlocker(*sdk); AddGameInputBlocker(*sdk);
    assert(GameInputBlocked() && sdk->GetState(0,&state)==X_ERROR_SUCCESS && state.gamepad.buttons==0);
    RemoveGameInputBlocker(*sdk);assert(GameInputBlocked());
    RemoveGameInputBlocker(*sdk);assert(!GameInputBlocked());
    sdk->GetState(0,&state);assert(state.gamepad.buttons==0);
    fixture[0].buttons=0;update();sdk->GetState(0,&state);
    fixture[0].buttons=HidNpadButton_A;update();sdk->GetState(0,&state);
    assert(state.gamepad.buttons&xbox::kButtonA);
    assert(sdk->GetState(4,&state)==X_ERROR_DEVICE_NOT_CONNECTED);
    // Multiple consumers use the same lock as slopband3's XInput path.
    std::atomic<int> reads{};
    auto reader=[&]{
        for(int i=0;i<2000;++i){
            std::lock_guard guard(InputLock());
            rx::X_INPUT_STATE st{};
            assert(sdk->GetState(0,&st)==X_ERROR_SUCCESS);
            ++reads;
        }
    };
    std::thread a(reader),b(reader);
    for(int i=0;i<800;++i){fixture[0].buttons=i%2?HidNpadButton_B:0;update();}
    a.join();b.join();assert(reads==4000);
    // Exercise both single Joy-Con orientations through HID, the instrument
    // encoder and the guest-facing ReXGlue state, keeping slot 1 remapped.
    auto buttons=[&]{
        update();
        assert(sdk->GetState(0,&state)==X_ERROR_SUCCESS);
        return LoadGamepad(state.gamepad).buttons;
    };
    instrument=7;
    fixture[0]={HidNpadStyleTag_NpadJoyLeft,0};
    fixture[0].stick[0]={13000,-18000};
    assert(buttons()==0);
    fixture[0].stick[0]={0,-32768};
    assert(buttons()==xbox::kDpadDown);
    const auto held=uint32_t(state.packet_number);
    assert(buttons()==xbox::kDpadDown && state.packet_number==held);
    fixture[0].stick[0]={};
    assert(buttons()==0 && state.packet_number!=held);
    fixture[0].buttons=HidNpadButton_Right;
    assert(buttons()==xbox::kButtonA);
    fixture[0].buttons=HidNpadButton_Down;
    assert(buttons()==xbox::kButtonB);
    fixture[0].buttons=HidNpadButton_Up;
    fixture[0].stick[0]={0,-32768};
    assert(buttons()==xbox::kDpadUp);
    fixture[0]={HidNpadStyleTag_NpadJoyRight,HidNpadButton_A};
    fixture[0].stick[1]={-27000,21000};
    assert(buttons()==(xbox::kButtonA|xbox::kDpadLeft));
    fixture[0].buttons=0;
    fixture[0].stick[1]={32767,0};
    assert(buttons()==xbox::kDpadRight);
    instrument=8;
    fixture[0].stick[1]={0,32767};
    assert(buttons()==xbox::kDpadUp);
    for(auto style:{HidNpadStyleTag_NpadFullKey,HidNpadStyleTag_NpadJoyDual}){
        fixture[0]={style,0};
        fixture[0].stick[0]={0,-32768};
        assert(buttons()==xbox::kDpadDown);
        fixture[0].buttons=HidNpadButton_Down;
        assert(buttons()==xbox::kDpadDown);
    }
    fixture[0]={};update();
    assert(sdk->GetState(0,&state)==X_ERROR_DEVICE_NOT_CONNECTED);
    assert(sdk->GetState(1,&state)==X_ERROR_SUCCESS);
    owner->Shutdown();owner.reset();
    assert(!GameInputSystem());
    CloseLauncherInput();
    CheckGameInput();
    std::puts("PASS ReXGlue physical/virtual windows, XInput ABI, pads, remap, handoff and 4000 concurrent reads");
}
