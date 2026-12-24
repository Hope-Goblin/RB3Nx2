// SPDX-License-Identifier: GPL-2.0-only
#include "audio_service.h"
#include <chrono>

namespace band3::nx2 {
bool AudioService::Start(int level){
    using namespace std::chrono_literals;
    Stop();
    if(!StartAudio(level))return false;
    // When thread creation fails, Position() still retires/refills buffers.
    ticket=rex::thread::QueueTimerRecurring([](void* ptr){
        auto& self=*static_cast<AudioService*>(ptr);
        std::lock_guard guard(self.lock);
        PumpAudio();
    },this,std::chrono::steady_clock::now()+5ms,5ms);
    return true;
}
void AudioService::Stop(){
    // Disarm waits for an active callback. Never hold the audio mutex here.
    if(auto item=ticket.lock())item->Disarm();
    ticket.reset();
    std::lock_guard guard(lock);
    StopAudio();
}
int AudioService::Position(){
    std::lock_guard guard(lock);
    return PlayedMs();
}
AudioStats AudioService::Stats(){
    std::lock_guard guard(lock);
    return GetAudioStats();
}
unsigned AudioService::Error(){
    std::lock_guard guard(lock);
    return AudioError();
}
}
