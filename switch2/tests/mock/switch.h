#pragma once
#include <cstdint>
#include <cassert>
enum HidNpadIdType { HidNpadIdType_No1=0, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4, HidNpadIdType_Handheld=32 };
enum { HidNpadStyleTag_NpadFullKey=1, HidNpadStyleTag_NpadHandheld=2, HidNpadStyleTag_NpadJoyDual=4, HidNpadStyleTag_NpadJoyLeft=8,HidNpadStyleTag_NpadJoyRight=16,HidNpadStyleSet_NpadStandard=31 };
enum { HidNpadButton_A=1,HidNpadButton_B=2,HidNpadButton_X=4,HidNpadButton_Y=8,HidNpadButton_StickL=16,HidNpadButton_StickR=32,HidNpadButton_L=64,HidNpadButton_R=128,HidNpadButton_ZL=256,HidNpadButton_ZR=512,HidNpadButton_Plus=1024,HidNpadButton_Minus=2048,HidNpadButton_Left=4096,HidNpadButton_Up=8192,HidNpadButton_Right=16384,HidNpadButton_Down=32768,HidNpadButton_AnySL=65536,HidNpadButton_AnySR=131072 };
struct PadState { int id; };
struct Stick { int x, y; };
struct Fixture { uint32_t style; uint64_t buttons; Stick stick[2]; };
inline Fixture fixture[33]{};
inline void padInitializeWithMask(PadState* pad, uint64_t mask) { while (mask>1) {++pad->id; mask>>=1;} assert(pad->id <=32); }
inline void padConfigureInput(int n, int style) { assert(n==4 && style==31); }
inline void padUpdate(PadState*) {}
inline bool padIsConnected(const PadState* pad) { return fixture[pad->id].style!=0; }
inline uint32_t padGetStyleSet(const PadState* pad) { return fixture[pad->id].style; }
inline uint64_t padGetButtons(const PadState* pad) { return fixture[pad->id].buttons; }
inline Stick padGetStickPos(const PadState* pad,int i) { return fixture[pad->id].stick[i]; }
