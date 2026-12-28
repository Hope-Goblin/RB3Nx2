#include "switch.h"
#include "switch2/pads.h"
#include "switch2/pad_history.h"
#include "switch2/usb_guitar.h"
#include <array>
#include <chrono>
#include <cstdio>
#include <span>
#include <thread>
using namespace band3::nx2;
using Action = band3::launcher::ui::Action;
using Actions = std::vector<Action>;
static void TestStickHysteresis(){
 using namespace band3::input::xbox;
 StickDirection stick;
 PadHistory guitar;
 guitar.connect(0);
 // A single flick jitters around the press threshold then really releases.
 uint64_t now=0;
 for(int y : {20500,20200,20500,19000,16000,15000})
     guitar.observe(now+=4,stick.sample(0,0,int16_t(y)));
 assert(guitar.poll(66,true)==kDpadUp);
 assert(guitar.poll(132,true)==0);
 assert(guitar.poll(198,true)==0);
 assert(stick.sample(kButtonA,0,18000)==kButtonA);
 assert(stick.sample(kButtonA,0,22000)==(kButtonA|kDpadUp));
 // Crossing a diagonal slightly should not cause repeated side taps.
 assert(stick.sample(0,22400,22000)==kDpadUp);
 assert(stick.sample(0,26000,22000)==kDpadRight);
 assert(stick.sample(0,22300,22400)==kDpadRight);
 assert(stick.sample(0,22000,26000)==kDpadUp);
 assert(stick.sample(0,0,-32768)==kDpadDown);
 assert(stick.sample(0,0,32767)==kDpadUp);
 // A physical direction is authoritative and does not latch the stick.
 assert(stick.sample(kDpadLeft|kButtonA,0,32767)==(kDpadLeft|kButtonA));
 assert(stick.sample(0,0,18000)==0);
 assert(stick.sample(0,-32768,0)==kDpadLeft);
 assert(stick.sample(0,-17000,0)==kDpadLeft);
 assert(stick.sample(0,0,0)==0);
}
static void TestStickReconnect(){
 using namespace band3::input::xbox;
 InitPads();
 for(auto& f:fixture)f={};
 fixture[32]={HidNpadStyleTag_NpadHandheld,0};
 fixture[0]={HidNpadStyleTag_NpadFullKey,0};
 PollPads(0.);
 StartGamePads();
 fixture[32].stick[0].y=20500;
 fixture[0].stick[0].y=18000;
 const auto& pads=PollGamePads();
 assert(pads[0].buttons==kDpadUp && pads[1].buttons==0);
 // A new pad at the old port is neutral in the hysteresis band. Its
 // first flick must not be suppressed by the old pad's held direction.
 fixture[32]={}; SampleGamePads();
 fixture[32]={HidNpadStyleTag_NpadHandheld,0};
 fixture[32].stick[0].y=18000; SampleGamePads();
 fixture[32].stick[0].y=20500;
 // The full pad became player one during the disconnect.
 const auto& reconnected=PollGamePads();
 assert(reconnected[0].buttons==0 && reconnected[1].name=="Handheld");
 assert(reconnected[1].buttons==kDpadUp);
 StopGamePads();
 for(auto& f:fixture)f={};
}
static void TestStageChord(){
 using namespace band3::input::xbox;
 constexpr uint16_t green=kButtonA, chord=green|kButtonB, hit=chord|kDpadDown;
 PadHistory taps;
 taps.connect(0);
 taps.observe(5,green);taps.observe(14,chord);
 assert(taps.poll(90,true,true)==hit);
 assert(taps.poll(95,true,true)==hit);
 assert(taps.poll(122,true,true)==chord && taps.poll(300,true,true)==chord);
 taps.observe(305,green);assert(taps.poll(314,true,true)==green);
 taps.observe(330,0);assert(taps.poll(332,true,true)==0);
 taps.observe(370,green);taps.observe(409,kButtonX);
 assert(taps.poll(434,true,true)==(green|kDpadDown));
 assert(taps.poll(482,true,true)==(kButtonX|kDpadUp));
 assert(taps.poll(486,false,true)==kButtonX);
 taps.connect(0);
 taps.observe(505,green);taps.observe(509,green|kDpadUp);
 assert(taps.poll(555,true,true)==(green|kDpadUp));
 taps.observe(560,kButtonB|kStart);
 assert(taps.poll(606,true,true)==(kButtonB|kStart));
 taps.observe(610,0);assert(taps.poll(648,true,true)==0);
 for(auto bit : {kButtonA,kButtonB,kButtonX,kButtonY,kLeftShoulder}){
     taps.connect(0);taps.observe(700,bit);taps.observe(705,0);taps.observe(716,bit);taps.observe(719,0);
     assert(taps.poll(780,true,true)==(bit|kDpadDown));
     assert(taps.poll(870,true,true)==0);
     assert(taps.poll(950,true,true)==(bit|kDpadDown));
     assert(taps.poll(1020,true,true)==0);
 }
 std::puts("PASS fret taps, chords, sustains, repeated strikes, manual direction and pause");
 PadHistory guitar,menu;
 for(auto* pad : {&guitar,&menu}) {
     pad->connect(0);
     pad->observe(4,green); pad->observe(8,chord); pad->observe(12,hit);
     pad->observe(24,chord); pad->observe(28,green); pad->observe(32,0);
     pad->observe(52,kDpadDown); pad->observe(56,chord|kDpadDown); pad->observe(60,0);
 }
 assert(guitar.poll(66,true)==hit && guitar.poll(71,true)==hit);
 assert(guitar.poll(132,true)==0 && guitar.poll(136,true)==0);
 assert(guitar.poll(198,true)==hit && guitar.poll(264,true)==0);
 assert(menu.poll(66)==green && menu.poll(132)==chord && menu.poll(198)==hit);
 assert(menu.poll(264)==chord && menu.poll(330)==green && menu.poll(396)==0);
 // No merging of a fret-only passage, a long gap, a second strum
 // with held frets or a pause button. All releases remain observable.
 guitar.observe(300,green); guitar.observe(304,chord); guitar.observe(335,hit);
 guitar.observe(336,chord); guitar.observe(340,hit); guitar.observe(344,hit|kStart);
 assert(guitar.poll(351,true)==green && guitar.poll(401,true)==chord);
 assert(guitar.poll(451,true)==hit && guitar.poll(501,true)==chord);
 assert(guitar.poll(551,true)==hit && guitar.poll(601,true)==(hit|kStart));
 guitar.connect(0);
 // Wrap both sides of the ring many times.
 for(unsigned i=0;i<60;++i){
     const unsigned now=700+i*200;
     guitar.observe(now,green); guitar.observe(now+4,chord); guitar.observe(now+8,hit);
     guitar.observe(now+12,0);
     assert(guitar.poll(now+66,true)==hit && guitar.poll(now+132,true)==0);
 }
}
static void TestStagePadRouting(){
 using namespace band3::input::xbox;
 InitPads();
 for(auto& f:fixture)f={};
 fixture[32]={HidNpadStyleTag_NpadHandheld,0};
 fixture[0]={HidNpadStyleTag_NpadFullKey,0};
 PollPads(0.);
 StartGamePads();
 const std::array<int,4> instruments={7,8,7,7};
 fixture[32].buttons=fixture[0].buttons=HidNpadButton_A;
 SampleGamePads();
 fixture[32].buttons=fixture[0].buttons=HidNpadButton_A|HidNpadButton_B;
 SampleGamePads();
 fixture[32].buttons=fixture[0].buttons=HidNpadButton_A|HidNpadButton_B|HidNpadButton_Down;
 const auto& pads=PollGamePads(&instruments);
 assert(pads[0].buttons==(kButtonA|kButtonB|kDpadDown));
 assert(pads[1].buttons==kButtonA);
 StopGamePads();
 for(auto& f:fixture)f={};
}
// The report a PS5 Riffmaster sends at rest, centred stick and idle hat.
static std::array<uint8_t,64> Riff(uint8_t hat=15,uint8_t frets=0,uint8_t solo=0,uint8_t buttons=0){
 std::array<uint8_t,64> r{};
 r[0]=1;r[1]=r[2]=r[3]=r[4]=128;r[8]=hat;r[9]=buttons;r[43]=frets;r[44]=solo;
 return r;
}
static void TestUsbGuitar(){
 using namespace band3::input::xbox;
 namespace in=band3::input;
 constexpr auto ps5=in::HidInstrumentType::kPs5Guitar;
 constexpr uint16_t lanes[]={kButtonA,kButtonB,kButtonY,kButtonX,kLeftShoulder};
 GuitarReports reports(ps5);
 assert(!reports.translate(std::array<uint8_t,64>{}));               // guitar off
 assert(!reports.translate(std::span<const uint8_t>(Riff()).first(40))); // short
 assert(reports.translate(Riff())->buttons==0);
 for(int f=0;f<5;++f){
     assert(reports.translate(Riff(15,1<<f))->buttons==lanes[f]);
     assert(reports.translate(Riff(15,0,1<<f))->buttons==(lanes[f]|kLeftThumb));
 }
 assert(reports.translate(Riff(0))->buttons==kDpadUp && reports.translate(Riff(4))->buttons==kDpadDown);
 assert(reports.translate(Riff(15,0,0,0x20))->buttons==kStart);
 assert(reports.translate(Riff(15,0,0,0x10))->buttons==kBack && reports.translate(Riff(15,0,0,0x80))->buttons==kBack);
 auto r=Riff();r[41]=255;r[42]=255;r[1]=0;
 auto s=*reports.translate(r);
 assert(s.thumb_rx==32767 && s.thumb_ry==32767 && s.buttons==kDpadLeft);
 r[2]=0;r[1]=128;assert(reports.translate(r)->buttons==0); // the stick never strums

 InitPads();
 for(auto& f:fixture)f={};
 fixture[32]={HidNpadStyleTag_NpadHandheld,0};
 PollPads(0.);
 assert(Pads()[0].connected && !Pads()[0].guitar);
 band3::nx2::TestUsbGuitar(0,ps5,1,Riff());
 // The guitar takes seat one. The console stays usable from seat two.
 assert(PollPads(.01).empty() && Pads()[0].guitar && Pads()[1].name=="Handheld");
 assert(Pads()[0].name.find("Riffmaster")!=std::string::npos);
 band3::nx2::TestUsbGuitar(0,ps5,2,Riff(15,1));
 assert(PollPads(.02)==Actions{Action::kSelect} && Pads()[0].pressed=="Green");
 band3::nx2::TestUsbGuitar(0,ps5,3,Riff());PollPads(.03);
 band3::nx2::TestUsbGuitar(0,ps5,4,Riff(4));
 assert(PollPads(.04)==Actions{Action::kDown});
 band3::nx2::TestUsbGuitar(0,ps5,5,Riff());PollPads(.05);
 // Started from the console's own buttons, the guitar is still player one.
 fixture[32].buttons=HidNpadButton_A;
 assert(PollPads(.06)==Actions{Action::kSelect});
 fixture[32].buttons=0;
 StartGamePads();
 const auto ms=[]{return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());};
 const std::array<int,4> drums={8,1,7,7};
 // Frets then strum inside one game frame are one hit. Seat settings and tap
 // to strum do not apply to it.
 auto now=ms();
 band3::nx2::TestUsbGuitar(0,ps5,now,Riff(15,3));
 band3::nx2::TestUsbGuitar(0,ps5,now+1,Riff(4,3));
 band3::nx2::TestUsbGuitar(0,ps5,now+2,Riff(15,3));
 const auto& pads=PollGamePads(&drums);
 assert(pads[0].guitar && pads[0].strings.buttons==(kButtonA|kButtonB|kDpadDown));
 std::this_thread::sleep_for(std::chrono::milliseconds(35));
 PollGamePads(&drums);assert(pads[0].strings.buttons==(kButtonA|kButtonB));
 // Holding a fret never strums, and the solo row keeps its flag.
 band3::nx2::TestUsbGuitar(0,ps5,ms(),Riff(15,0,4));
 std::this_thread::sleep_for(std::chrono::milliseconds(35));
 PollGamePads(&drums);assert(pads[0].strings.buttons==(kButtonY|kLeftThumb) && pads[0].buttons==kButtonY);
 TestUsbUnplug(0);
 PollGamePads(&drums);assert(!pads[0].guitar);
 // Plugged in again mid-song it comes back without a phantom press.
 band3::nx2::TestUsbGuitar(0,ps5,ms(),Riff(15,1));
 PollGamePads(&drums);
 const auto& back=pads[0].guitar?pads[0]:pads[1];
 assert(back.guitar && !(back.strings.buttons&kButtonA));
 TestUsbUnplug(0);StopGamePads();
 // Overdrive by raising the neck, with the angles of a real Riffmaster.
 {
     TiltSwitch t;uint64_t at=1000;
     const auto hold=[&](uint8_t raw,unsigned ms){bool on=false;for(unsigned i=0;i<ms;i+=4)on=t.update(at+=4,raw);return on;};
     assert(!hold(0,200) && !hold(0xAE,4000) && !hold(0xC3,1500) && !hold(0xA5,3000));
     assert(!hold(0xF0,40) && !hold(0xAE,200));   // a knock while strumming
     assert(hold(0xE0,120));                      // neck up, well below 93%
     assert(hold(0x88,200) && !hold(0xAE,300));   // a dip on the way still lasts for the game's 12 frames
     assert(hold(0xFF,100) && hold(0xFF,20000) && !hold(0xAE,300));
     assert(hold(0xE0,120));hold(0x37,8000);      // now almost flat
     assert(!hold(0x90,400) && hold(0xC0,120) && !hold(0x37,400));
     TiltSwitch up;at+=1000;                      // already raised when it connects
     for(int i=0;i<10;++i)up.update(at+=4,0xFF);
     assert(!up.update(at,0xFF));for(int i=0;i<20;++i)up.update(at+=4,0xFF);assert(up.update(at+=4,0xFF));
 }
 std::puts("PASS overdrive by tilt from flat and raised playing positions");
 for(auto& f:fixture)f={};
 std::puts("PASS USB guitar reports, seats, chords, solo frets and hot plug");
}
// The whammy bar of a guitar that rests in the centre, and of one that does not.
void TestWhammyRest() {
 WhammyRest centre;
 uint64_t t=1000;
 for(int i=0;i<100;++i) assert(centre.sample(t+=4,0)==0);
 for(int i=0;i<700;++i) assert(centre.sample(t+=4,-32768)==-32768); // held for 2.8 seconds
 for(int i=0;i<100;++i) assert(centre.sample(t+=4,12)==12);
 assert(!centre.restsLeft() && centre.sample(t+=4,-20000)==-20000);
 WhammyRest far;
 for(int i=0;i<100;++i) far.sample(t+=4,-32768);
 assert(far.restsLeft() && far.sample(t+=4,-32768)==0 && far.sample(t+=4,32767)<=-32767+1);
 for(int i=0;i<20;++i) far.sample(t+=4,0);                           // passing through the middle
 assert(far.restsLeft() && far.sample(t+=4,-32768)==0);
 WhammyRest late;                                                    // its first report comes later
 for(int i=0;i<500;++i) late.sample(t+=4,0);
 for(int i=0;i<1100;++i) late.sample(t+=4,-32768);
 assert(late.restsLeft() && late.sample(t+=4,-32768)==0);
 puts("PASS whammy bars that rest in the centre and at the far left");
}
// Remapped controls, with a guitar that poses as a Pro Controller.
void TestControls() {
 using namespace band3::input::xbox;
 ControlMap map;
 assert(map.standard() && map.text().empty() && ControlMap::parse("")==map);
 for(unsigned bits=0;bits<65536;bits+=7) assert(map.apply(uint16_t(bits))==bits);
 map.swap(kButtonY,kButtonX);
 assert(map.text()=="X=Y,Y=X" && ControlMap::parse(map.text())==map);
 assert(map.apply(kButtonX|kButtonA)==(kButtonY|kButtonA) && map.button(kButtonX)==kButtonY);
 map.swap(kButtonY,kButtonX); assert(map.standard());
 // However it is edited, all 16 parts stay reachable.
 unsigned seed=1;
 for(int i=0;i<2000;++i){
  seed=seed*1103515245u+12345u;
  const auto part=controlNames[(seed>>8)&15].bit,pressed=controlNames[(seed>>16)&15].bit;
  map.assign(part,pressed);
  assert(map.button(part)==pressed && map.apply(pressed)==part && map.apply(0xffff)==0xffff);
  assert(ControlMap::parse(map.text())==map);
 }
 for(const char* bad:{"X=Y","X=","=X","X","X=Y,Y=Q","A=B,B=A,X=A",",","x=y,y=x"}) assert(ControlMap::parse(bad).standard());

 for(auto& f:fixture) f={};
 ControlMap swapped; swapped.swap(kButtonY,kButtonX);
 ControlMap far; far.assign(kDpadDown,kSampleZL);          // strum down on ZL
 InitPads();
 fixture[32]={2,0}; fixture[0]={1,0}; PollPads(0);
 SetControls({swapped,far,{},{}},{});
 fixture[32].buttons=HidNpadButton_X;
 assert(PollPads(1)==Actions{Action::kSecondary});         // the launcher's menus stay
 assert(Pads()[0].buttons==kButtonY && Pads()[0].physical==kButtonX && Pads()[0].pressed=="X");
 fixture[32].buttons=0; PollPads(1.1);
 StartGamePads();
 const std::array<int,4> guitars{7,7,7,7};
 const auto step=[&]{std::this_thread::sleep_for(std::chrono::milliseconds(35)); return PollGamePads(&guitars,false);};
 step();
 fixture[32].buttons=HidNpadButton_X; fixture[0].buttons=HidNpadButton_ZL;
 auto pads=step();
 assert(pads[0].buttons==kButtonY && pads[1].buttons==kDpadDown && !pads[1].zl);
 // Plus and Minus still lead back to the launcher.
 fixture[32].buttons=HidNpadButton_Plus|HidNpadButton_Minus; SampleGamePads();
 assert((Pads()[0].physical&(kStart|kBack))==(kStart|kBack));
 fixture[32].buttons=0; step();
 const std::array<int,4> padtar{1,1,1,1};
 fixture[32].buttons=HidNpadButton_Y|HidNpadButton_ZR;
 for(int i=0;i<8;++i){                                     // past what this queue still holds
  std::this_thread::sleep_for(std::chrono::milliseconds(35));
  pads=PollGamePads(&padtar,false);
 }
 assert(pads[0].buttons==kButtonX && pads[0].zr);
 StopGamePads();
 // A guitar on its own receiver has its own controls, not its seat's.
 for(auto& f:fixture) f={};
 InitPads();
 ControlMap usb; usb.swap(kButtonA,kButtonB);
 SetControls({swapped,{},{},{}},usb);
 PollPads(2);
 TestUsbGuitar(0,band3::input::HidInstrumentType::kPs5Guitar,1,Riff());PollPads(2.1);
 TestUsbGuitar(0,band3::input::HidInstrumentType::kPs5Guitar,2,Riff(15,1));
 assert(PollPads(2.2)==Actions{Action::kSelect});
 assert(Pads()[0].guitar && Pads()[0].strings.buttons==kButtonB && Pads()[0].physical==kButtonA);
 TestUsbGuitar(0,band3::input::HidInstrumentType::kPs5Guitar,3,Riff(15,4));PollPads(2.3);
 assert(Pads()[0].strings.buttons==kButtonY);
 TestUsbUnplug(0); SetControls({},{}); PollPads(2.4);
 puts("PASS remapped controls: exchange, text, launcher menus, game samples, exit chord, USB guitar");
}
int main(){
 TestUsbGuitar();
 TestStickHysteresis();
 TestStickReconnect();
 TestStageChord();
 TestStagePadRouting();
 // Two very short presses between polls at ~6 FPS. Extra title sub-polls
 // must see the same down state, and each tap needs a distinct key-up.
 PadHistory h;
 h.connect(1);
 h.observe(5,1); assert(h.poll(10)==0);
 h.observe(11,0);
 h.observe(24,1); h.observe(36,0); h.observe(64,1); h.observe(88,0);
 assert(h.poll(166)==1 && h.poll(171)==1);
 assert(h.poll(332)==0 && h.poll(336)==0);
 assert(h.poll(498)==1 && h.poll(664)==0);
 h.observe(707,1); h.observe(727,0);
 assert(h.poll(2000)==0); // loading pause
 h.observe(2010,1); h.connect(0); assert(h.poll(2012)==0); // unplug
 for(unsigned i=0;i<80;++i) h.observe(2100+i,(i+1)%2);
 assert(h.poll(3300)==0);
 InitPads();
 assert(PollPads(0).empty());
 fixture[32]={2,1}; assert(PollPads(.01).empty()); assert(Pads()[0].pressed=="A");
 fixture[32].buttons=0; PollPads(.02);
 fixture[32].buttons=1; assert(PollPads(.03)==Actions{Action::kSelect});
 fixture[0]={1,2}; assert(PollPads(.04).empty());
 fixture[1]={4,0}; fixture[2]={4,0}; PollPads(.05);
 assert(Pads()[3].connected);
 fixture[32]={}; PollPads(.06); assert(!Pads()[0].connected && Pads()[1].pressed=="B");
 fixture[3]={4,0}; PollPads(.07); assert(Pads()[0].connected && Pads()[1].pressed=="B");
 fixture[3].buttons=HidNpadButton_Plus; assert(PollPads(.08)==Actions{Action::kPlay});
 fixture[0].buttons=0; PollPads(.09);
 fixture[0].buttons=2; assert(PollPads(.1)==Actions{Action::kBack});
 fixture[0].buttons=HidNpadButton_Down; assert(PollPads(.11)==Actions{Action::kDown});
 assert(PollPads(.2).empty()); assert(PollPads(.505)==Actions{Action::kDown});
 fixture[0].buttons=0; fixture[0].stick[1].x=32523; assert(PollPads(.51)==Actions{Action::kRight});
 fixture[0].stick[1].x=0; fixture[0].stick[0].y=99000; assert(PollPads(.52)==Actions{Action::kUp}); assert(Pads()[1].y==32767);
 fixture[0].stick[0].y=0; fixture[0].buttons=1; fixture[1].buttons=1; assert(PollPads(.53)==Actions{Action::kSelect});
 fixture[0]={}; PollPads(.54); fixture[0]={1,1024}; assert(PollPads(.55).empty());
 fixture[0].buttons=0; PollPads(.56); fixture[0].buttons=1024; assert(PollPads(.57)==Actions{Action::kPlay});
 TestWhammyRest();
 TestControls();
 puts("Pad tests passed");
}
