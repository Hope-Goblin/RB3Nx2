// SPDX-License-Identifier: GPL-2.0-only
#include "../timer_queue_switch2.h"

#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <future>
#include <thread>

#ifdef NDEBUG
#error "Timer queue tests require assertions"
#endif

using namespace rex::thread;
using namespace std::chrono_literals;
using Clock = TimerQueueWaitItem::clock;
using Time = Clock::time_point;

namespace {

template<class Predicate>
void Await(Predicate ready) {
    const auto end = Clock::now() + 4s;
    while (!ready() && Clock::now() < end) std::this_thread::sleep_for(1ms);
    assert(ready());
}

void Ordering() {
    std::atomic<int> count{0};
    auto add = [](void* p) { ++*static_cast<std::atomic<int>*>(p); };
    assert(QueueTimerOnce({}, nullptr, Clock::now()).expired());
    assert(QueueTimerRecurring(add, &count, Time::min(), -1ms).expired());
    auto far = QueueTimerOnce(add, &count, Time::max());
    std::this_thread::sleep_for(4ms);
    // An earlier deadline arriving while the worker sleeps must wake it.
    auto once = QueueTimerRecurring(add, &count, Time::min(), 0ms);
    Await([&] { return once.expired() && count == 1; });
    assert(!far.expired());
    auto held = far.lock();
    held->Disarm();
    held->Disarm();
    held.reset();
    assert(far.expired());
    auto fault = QueueTimerRecurring([](void*) { throw 1; }, nullptr, Clock::now(), 1ms);
    QueueTimerOnce(add, &count, Clock::now());
    Await([&] { return fault.expired() && count == 2; });
}

void Reentrant() {
    std::atomic<int> count{0};
    std::promise<void> published;
    auto ready = published.get_future();
    std::weak_ptr<TimerQueueWaitItem> handle;
    handle = QueueTimerRecurring([&](void*) {
        ready.wait();
        auto self = handle.lock();
        assert(self);
        ++count;
        self->Disarm();
        self->Disarm();
        QueueTimerOnce([&](void*) { ++count; }, nullptr, Clock::now());
    }, nullptr, Time::min(), 5ms);
    published.set_value();
    Await([&] { return count == 2 && handle.expired(); });
}

void CancelDuringCallback() {
    std::promise<void> entered, release;
    auto gate = release.get_future();
    std::atomic<int> calls{0}, awaited{0}, returned{0};
    auto handle = QueueTimerRecurring([&](void*) {
        ++calls;
        entered.set_value();
        gate.wait();
    }, nullptr, Clock::now(), 2ms);
    assert(entered.get_future().wait_for(3s) == std::future_status::ready);
    auto pin = handle.lock();
    assert(pin);
    std::array<std::thread, 3> cancellers;
    for (auto& t : cancellers) {
        t = std::thread([&] {
            ++awaited;
            pin->Disarm();
            ++returned;
        });
    }
    Await([&] { return awaited == 3; });
    std::this_thread::sleep_for(15ms);
    assert(returned == 0);
    release.set_value();
    for (auto& t : cancellers) t.join();
    assert(returned == 3 && calls == 1);
}

void Coalescing() {
    // Stall the first callback for several periods. The next two callbacks
    // must still be separated by nearly a period in total from the release.
    std::atomic<int> calls{0};
    std::promise<void> enough;
    Time first_end{}, third_start{};
    auto handle = QueueTimerRecurring([&](void*) {
        int n = ++calls;
        if (n == 1) {
            std::this_thread::sleep_for(75ms);
            first_end = Clock::now();
        } else if (n == 3) {
            third_start = Clock::now();
            enough.set_value();
        }
    }, nullptr, Time::min(), 10ms);
    assert(enough.get_future().wait_for(3s) == std::future_status::ready);
    auto held = handle.lock();
    assert(held);
    held->Disarm();
    assert(third_start - first_end >= 9ms);
    const int stopped = calls.load();
    std::this_thread::sleep_for(20ms);
    assert(calls == stopped);
}

void Producers() {
    std::atomic<int> callbacks{0};
    std::array<std::thread, 4> producers;
    for (auto& t : producers) {
        t = std::thread([&] {
            for (int i = 0; i < 64; ++i)
                QueueTimerOnce([&](void*) { ++callbacks; }, nullptr, Clock::now());
        });
    }
    for (auto& t : producers) t.join();
    Await([&] { return callbacks == 256; });
}

void Shutdown() {
    auto pending = QueueTimerOnce([](void*) { assert(false); }, nullptr, Time::max());
    std::promise<void> entered, release;
    auto ready = release.get_future();
    QueueTimerOnce([&](void*) {
        entered.set_value();
        ready.wait();
        // Request shutdown from the callback even while a caller is joining.
        ShutdownTimerQueue();
    }, nullptr, Clock::now());
    assert(entered.get_future().wait_for(3s) == std::future_status::ready);
    std::thread a(ShutdownTimerQueue), b(ShutdownTimerQueue);
    std::this_thread::sleep_for(5ms);
    release.set_value();
    a.join();
    b.join();
    ShutdownTimerQueue();
    assert(pending.expired());
    assert(QueueTimerOnce([](void*) {}, nullptr, Clock::now()).expired());
}

}  // namespace

int main() {
    Ordering();
    Reentrant();
    CancelDuringCallback();
    Coalescing();
    Producers();
    Shutdown();
    std::puts("Timer queue tests passed");
}
