// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <memory>
#include <mutex>
#include "audio.h"
#include <rex/thread/timer_queue.h>

namespace band3::nx2 {
// Single launcher owner. The timer keeps audout supplied when the
// framebuffer takes longer than usual. No audio API runs concurrently.
class AudioService {
public:
    ~AudioService(){Stop();}
    bool Start(int level);
    void Stop();
    int Position();
    AudioStats Stats();
    unsigned Error();
    bool Scheduled() const {return !ticket.expired();}
private:
    std::mutex lock;
    std::weak_ptr<rex::thread::TimerQueueWaitItem> ticket;
};
}
