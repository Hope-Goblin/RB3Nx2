// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <chrono>
#include <string_view>

namespace band3::nx2 {
// These panels draw their interactive content after the 3D background.
// The instrument and difficulty lists share a world. Capture a new one
// on their screen entry, then release it when the song starts loading.
// A scene is any other screen with a live 3D world, such as the band getting
// ready before a song or the results. It needs the GPU and never holds a
// still background.
enum class Backdrop { off, title, city, library, instruments, stage, calibration, scene };
// The title can update its 3D background on each world tick, but TU5
// supplies its complete splash labels only on the following post.
constexpr bool MenuWorldAnimated(Backdrop mode){
    return mode==Backdrop::title || mode==Backdrop::city || mode==Backdrop::library ||
           mode==Backdrop::instruments || mode==Backdrop::scene;
}
// Calibration keeps its clean backdrop and only redraws the choices.
constexpr bool MenuGpuEligible(Backdrop mode){
    return MenuWorldAnimated(mode) || mode==Backdrop::calibration;
}
// Refresh the venue only at a completed HUD pair. The next world draw can
// then replace the clean image without exposing an incomplete fretboard.
struct StageCadence {
    using Clock=std::chrono::steady_clock;
    Clock::time_point next{};
    unsigned pairs{};
    void captured(Clock::time_point t){
        next=t+std::chrono::milliseconds(480);
        pairs=0;
    }
    bool refresh(Clock::time_point t){
        ++pairs;
        return (pairs>=4 && t>=next) || pairs>=16;
    }
};
// The song and instrument browsers share a video embedded in the 3D pass.
// A movie on the overlay or at full resolution must always play normally.
constexpr bool MenuScenery(Backdrop mode, bool beforePost, unsigned w, unsigned h){
    return (mode==Backdrop::library || mode==Backdrop::instruments) &&
           beforePost && w && h && w<1280 && h<720;
}
inline Backdrop activeBackdrop=Backdrop::off;
// Consecutive screens can both be scenes with unrelated worlds.
inline unsigned backdropSerial=0;
inline bool awaitingRestart=false;
inline bool fastMenus=true;
// The highlighted song plays in the library, as on the Xbox.
inline bool songPreviews=true;
// Read by the guest input owner, never by the HID capture thread.
inline bool tapStrum=true, inSong=false, songPaused=false;
inline bool StageChords(){return inSong && !songPaused;}
inline void ResetSongInput(){inSong=false;songPaused=false;awaitingRestart=false;}
inline Backdrop MenuBackdrop(std::string_view name){
    if(!fastMenus)return Backdrop::off;
    if(name=="game_screen")return Backdrop::stage;
    if(name=="song_select_screen")return Backdrop::library;
    if(name=="part_difficulty_screen")return Backdrop::instruments;
    if(name=="splash_screen")return Backdrop::title;
    // Invalidate the GPU title before the first calibration tick, even
    // before the guest has created the focused button for the native hint.
    if(name=="first_time_calibration")return Backdrop::calibration;
    if(name=="main_hub_screen" || name=="dx_welcome_screen" ||
       name=="dx_settings_error_screen" || name=="dialog_need_signin_screen" ||
       name=="hint_rb3_welcome_screen")return Backdrop::city;
    // These play a movie, wait on the disc or draw no world of their own.
    if(name.empty() || name=="(unnamed)" || name=="intro_movie_screen" || name=="preloading_screen" ||
       name.starts_with("sync_audio") || name.starts_with("restart_sync"))return Backdrop::off;
    return Backdrop::scene;
}
inline void EnterBackdrop(std::string_view name){
    // After selecting Continue Playing on the failure screen, TU5 pops
    // the synchronization dialog without entering game_screen again.
    const bool returning=awaitingRestart && name=="sync_audio_net_screen";
    awaitingRestart=name=="restart_sync_audio_net_screen";
    inSong=returning || name=="game_screen";
    if(!inSong && !awaitingRestart)songPaused=false;
    ++backdropSerial;
    activeBackdrop=fastMenus && returning?Backdrop::stage:MenuBackdrop(name);
}
}
