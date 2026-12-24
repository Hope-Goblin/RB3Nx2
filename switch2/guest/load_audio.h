// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "menu_backdrop.h"
#include "worker_hooks.h"
#ifdef BAND3_NX2_FULL_HOST
#include <cstdlib>
#endif

namespace band3::nx2 {
// Only at a loader boundary with no native I/O lock or temporary slice
// setting held. The owner can run the existing mixer and its producer,
// never the whole title scheduler or a second archive reader.
inline void LoadAudioCheckpoint(){
    if(!fastMenus || !mixerPoll)return;
#ifdef BAND3_NX2_FULL_HOST
    static const bool disabled=std::getenv("NX2_TEST_NO_LOAD_MIX")!=nullptr;
    if(disabled)return;
#endif
    MixerCheckpoint();
}
}
