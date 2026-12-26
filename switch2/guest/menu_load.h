// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"
#include "../startup_log.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace band3::nx2 {
enum class MenuLoad : unsigned { none, hub, welcome, songs, calibration, continueSelected };
inline bool IsLoadingMenu(MenuLoad menu){
    return menu==MenuLoad::hub || menu==MenuLoad::welcome || menu==MenuLoad::songs;
}

inline uint32_t MenuWord(const uint8_t* p){
    return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|uint32_t(p[3]);
}

inline constexpr uint32_t menuManagerAddress=0x82dfd2b0;
// Read the live goto target at the point of use. The loader can poll
// before the first swap of a transition or after the target has changed.
// Keep the display's arena and the guest hook's service mappings separate.
template<class Translate>
inline const uint8_t* GotoTarget(const uint8_t* manager,Translate translate){
    if(!manager || MenuWord(manager+0x10)!=1)return nullptr;
    const auto target=MenuWord(manager+0x30);
    if(!target || (target&3))return nullptr;
    const auto* screen=translate(target,0x34);
    const auto name=screen?MenuWord(screen+0x18):0;
    return name?translate(name,32):nullptr;
}
template<class Translate,size_t N>
inline bool GoingTo(const uint8_t* manager,Translate translate,const char (&label)[N]){
    static_assert(N<=32);
    const auto* text=GotoTarget(manager,translate);
    return text && !std::memcmp(text,label,N);
}
template<class Translate>
inline MenuLoad LoadingDestination(const uint8_t* manager,Translate translate){
    const auto* text=GotoTarget(manager,translate);
    if(!text)return MenuLoad::none;
    auto is=[&]<size_t N>(const char (&label)[N]){
        static_assert(N<=32);
        return !std::memcmp(text,label,N);
    };
    if(is("main_hub_screen"))return MenuLoad::hub;
    if(is("dx_welcome_screen"))return MenuLoad::welcome;
    if(is("song_select_enter_screen") || is("song_select_screen"))return MenuLoad::songs;
    return MenuLoad::none;
}

// TU5 virtual Hmx::Object base, as in src/Hooks/mouse_hover.cpp.
inline const uint8_t* MenuObjectName(const guestmem::Arena& a,uint32_t addr,size_t bytes){
    const auto* item=a.Translate(addr,8);
    if(!item || (addr&3))return nullptr;
    const auto tableAddr=MenuWord(item+4);
    if(tableAddr<0x82000000 || tableAddr>=0x84000000 || (tableAddr&3))return nullptr;
    const auto* table=a.Translate(tableAddr,8);
    const auto offset=table?MenuWord(table+4):0;
    if(!offset || offset>=0x1000 || (offset&3) || addr>UINT32_MAX-4-offset)return nullptr;
    const auto* object=a.Translate(addr+4+offset,0x1c);
    return object?a.Translate(MenuWord(object+0x18),bytes):nullptr;
}

// TU5 BandUI. Only show a busy indicator during a real push/goto to a
// known slow destination. Never drive navigation from the display side.
inline MenuLoad PendingMenu(const guestmem::Arena& a) {
    const auto word=MenuWord;
    const auto* manager=a.Translate(menuManagerAddress,0x34);
    if(!manager)return MenuLoad::none;
    // During a goto the old screen may still be on the display for many
    // seconds. Its controls are inactive. Pop and enter are also noninteractive.
    if(word(manager+0x10))
        return LoadingDestination(manager,[&](uint32_t addr,size_t n){return a.Translate(addr,n);});
    const auto* screen=a.Translate(word(manager+0x2c),0x34);
    if(!screen)return MenuLoad::none;
    const auto name=word(screen+0x18);
    auto* text=name?a.Translate(name,32):nullptr;
    constexpr char calibration[]="first_time_calibration";
    if(!text || std::memcmp(text,calibration,sizeof(calibration)))return MenuLoad::none;
    // UIManager::FocusPanel -> UIPanel::FocusComponent -> PanelDir.
    // Never guess which choice is selected during panel creation.
    const auto* panel=a.Translate(word(screen+0x30),0xc);
    const auto* dir=panel?a.Translate(word(panel+8),0x1e0):nullptr;
    const uint32_t focusAddr=dir?word(dir+0x1dc):0;
    const auto* button=MenuObjectName(a,focusAddr,sizeof("opt1.btn"));
    if(button && !std::memcmp(button,"opt1.btn",sizeof("opt1.btn")))return MenuLoad::calibration;
    if(button && !std::memcmp(button,"opt2.btn",sizeof("opt2.btn")))return MenuLoad::continueSelected;
    return MenuLoad::none;
}

// Snapshot the first required state-zero panel in TU5 UIScreen::CheckIsLoaded
// order. Never invoke a guest predicate here. Polling can change load state.
inline void DescribePendingPanel(const guestmem::Arena& a,char (&out)[96]){
    std::strcpy(out,"  panel list unavailable");
    const auto* manager=a.Translate(menuManagerAddress,0x34);
    if(!manager || MenuWord(manager+0x10)!=1)return;
    const auto target=MenuWord(manager+0x30);
    const auto* screen=a.Translate(target,0x30);
    if(!screen || (target&3))return;
    const auto sentinel=target+0x28;
    auto nodeAddr=MenuWord(screen+0x28);
    for(unsigned count=0;nodeAddr!=sentinel;++count){
        if(count>=64 || (nodeAddr&3))return;
        const auto* node=a.Translate(nodeAddr,16);
        if(!node)return;
        nodeAddr=MenuWord(node);
        if(!node[12] || !node[14])continue;
        const auto panelAddr=MenuWord(node+8);
        const auto* panel=a.Translate(panelAddr,0x24);
        if(!panel || (panelAddr&3))return;
        if(MenuWord(panel+0x20))continue;
        const auto loader=MenuWord(panel+0x0c);
        const char* status=!loader?"absent":(!(loader&3) && a.Translate(loader,4)?"present":"invalid");
        // Copy and validate before formatting. Never log arbitrary guest text.
        char label[48]{};
        const auto* name=MenuObjectName(a,panelAddr,sizeof(label));
        if(name)std::memcpy(label,name,sizeof(label));
        constexpr auto allowed="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
        if(!label[0] || !std::memchr(label,0,sizeof(label)) ||
           std::strspn(label,allowed)!=std::strlen(label))std::strcpy(label,"unnamed");
        std::snprintf(out,sizeof(out),"  pending panel=%s loader=%s",label,status);
        return;
    }
    std::strcpy(out,"  no pending panel");
}

inline std::string_view MenuLoadText(MenuLoad menu){
    switch(menu){
        case MenuLoad::hub:return "Loading main menu";
        case MenuLoad::welcome:return "Loading Deluxe welcome";
        case MenuLoad::songs:return "Loading song list";
        case MenuLoad::calibration:return "To skip calibration, press Down then A";
        case MenuLoad::continueSelected:return "Press A to continue";
        default:return {};
    }
}

// Single presentation thread. Measure elapsed wall time independently of
// guest clocks or swap rate. Changing the highlighted option is one dialog.
struct MenuTiming {
    using Clock=std::chrono::steady_clock;
    MenuLoad menu{};
    Clock::time_point since{};
    uint64_t firstSwap{},seconds{},lastReport{};
    bool reportedContinue{};

    void observe(MenuLoad next,uint64_t swap,Clock::time_point now,const guestmem::Arena* arena=nullptr){
        auto report=[&](const char* event,bool diagnose=false){
            const auto label=MenuLoadText(menu);
            char line[256]{},extra[96]{};
            if(diagnose && arena)DescribePendingPanel(*arena,extra);
            std::snprintf(line,sizeof(line),"Menu %s  %s  %llu s, %llu swaps%s",event,label.data(),
                          static_cast<unsigned long long>(seconds),
                          static_cast<unsigned long long>(swap-firstSwap),extra);
            try{startupLog.note(line);}catch(...){}
        };
        if(menu!=MenuLoad::none){
            seconds=std::chrono::duration_cast<std::chrono::seconds>(now-since).count();
            const bool sameDialog=!IsLoadingMenu(menu) && next!=MenuLoad::none && !IsLoadingMenu(next);
            if(menu!=next && !sameDialog){
                report(IsLoadingMenu(menu)?"transition ended":"dialog closed");
                *this={};
            }
        }
        if(next==MenuLoad::none)return;
        if(menu==MenuLoad::none){
            menu=next;since=now;firstSwap=swap;
            report(IsLoadingMenu(menu)?"transition started":"waiting for input");
        }else{
            menu=next;
            if(seconds-lastReport>=15 || (menu==MenuLoad::continueSelected && !reportedContinue)){
                lastReport=seconds;
                report(IsLoadingMenu(menu)?"still loading":"waiting for input",IsLoadingMenu(menu));
            }
        }
        if(menu==MenuLoad::continueSelected)reportedContinue=true;
    }
};
inline MenuTiming menuTiming{};
inline void ResetMenuLoad(){menuTiming={};}
inline void ObserveMenuLoad(MenuLoad menu,uint64_t swap,const guestmem::Arena& arena){
    if(menu!=MenuLoad::none || menuTiming.menu!=MenuLoad::none)
        menuTiming.observe(menu,swap,MenuTiming::Clock::now(),&arena);
}

struct MenuRefresh {
    using Clock=std::chrono::steady_clock;
    MenuLoad last{};
    // A loading animation can cost over 100 ms per pair. Give the title
    // time to run its loader between expensive background refreshes.
    static constexpr auto interval=std::chrono::milliseconds(160);
    Clock::time_point next{};
    unsigned repeats{};
    // Called only on complete world + overlay pairs. Hold at most two
    // more pairs, and expire early on slower devices. No input is skipped.
    bool reuse(MenuLoad target, Clock::time_point now) {
        if(IsLoadingMenu(target) && target==last && now<next && repeats<2){
            ++repeats;
            return true;
        }
        repeats=0;
        last=target;
        next=now+interval;
        return false;
    }
};
} // namespace band3::nx2
