// SPDX-License-Identifier: GPL-2.0-only
#include "rex_input.h"
#include <rex/system/interfaces/input.h>
#include <memory>
namespace band3::nx2 {
namespace {std::unique_ptr<rex::system::IInputSystem> active;}
extern "C" bool band3_start_input(){
    if(active)return false;
    active=input::CreateInputSystem(false);
#ifdef __SWITCH2__
    if(active) StartGamePads();
#endif
    return bool(active);
}
extern "C" void band3_finish_input(){
#ifdef __SWITCH2__
    StopGamePads();
#endif
    active.reset();
    input::PrepareInputSystem(nullptr);
}
}
