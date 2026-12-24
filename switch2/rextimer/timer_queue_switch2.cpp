// SPDX-License-Identifier: GPL-2.0-only
#include "timer_queue_switch2.h"

#include <algorithm>
#include <list>
#include <mutex>
#include <utility>
#if defined(__SWITCH2__)
#include <switch.h>
#else
#include <condition_variable>
#include <thread>
#endif

namespace rex::thread {
namespace {

using Item = TimerQueueWaitItem;
using Clock = Item::clock;
using Time = Clock::time_point;
using Period = Clock::duration;
static_assert(Clock::is_steady);

#if defined(__SWITCH2__)
struct QueueMutex {
    Mutex value;
    QueueMutex() { mutexInit(&value); }
    void lock() { mutexLock(&value); }
    void unlock() { mutexUnlock(&value); }
};
using WorkerId = Handle;
WorkerId CurrentId() { return threadGetCurHandle(); }
#else
using QueueMutex = std::mutex;
using WorkerId = std::thread::id;
WorkerId CurrentId() { return std::this_thread::get_id(); }
#endif
using Lock = std::unique_lock<QueueMutex>;

// Return the first future slot on the original schedule. Coalesce all missed
// firings when a callback stalls or the process was suspended.
Time Next(Time due, Period period, Time now) {
    using Wide = __int128_t;
    const Wide origin = due.time_since_epoch().count();
    const Wide delta = Wide(now.time_since_epoch().count()) - origin;
    const Wide next = origin + (delta / period.count() + 1) * period.count();
    return next >= Period::max().count()
        ? Time::max() : Time(Period(static_cast<Period::rep>(next)));
}

}  // namespace

class TimerQueue {
    using State = Item::State;
    using Ptr = std::shared_ptr<Item>;
    QueueMutex mutex_;
    std::list<Ptr> timers_;
    bool started_ = false, stopping_ = false, joining_ = false;
    WorkerId worker_id_{};
#if defined(__SWITCH2__)
    Thread worker_{};
    CondVar changed_{};
#else
    std::thread worker_;
    std::condition_variable changed_;
#endif

    bool Start() {
#if defined(__SWITCH2__)
        const auto entry = [](void* p) { static_cast<TimerQueue*>(p)->Run(); };
        if (R_FAILED(threadCreate(&worker_, entry, this, nullptr, 256 * 1024, 0x2c, -2)))
            return false;
        if (R_FAILED(threadStart(&worker_))) {
            threadClose(&worker_);
            return false;
        }
#else
        try {
            worker_ = std::thread(&TimerQueue::Run, this);
        } catch (const std::system_error&) {
            return false;
        }
#endif
        started_ = true;
        return true;
    }

    void Notify() {
#if defined(__SWITCH2__)
        condvarWakeAll(&changed_);
#else
        changed_.notify_all();
#endif
    }

    // Always called under the same lock as the condition being checked.
    // An enqueue during a timed wait must wake the worker for an earlier due.
    void Wait(Lock& lock, Period delay = Period::max()) {
        const bool forever = delay == Period::max();
        const auto bounded = std::min(delay, Period(std::chrono::hours(1)));
#if defined(__SWITCH2__)
        const auto ns = std::chrono::ceil<std::chrono::nanoseconds>(bounded).count();
        const Result rc = condvarWaitTimeout(&changed_, &lock.mutex()->value,
                                             forever ? UINT64_MAX : static_cast<u64>(ns));
        if (R_FAILED(rc) && rc != 0xea01) {
            // The SDK reacquires the mutex even on failure. Back off before
            // rechecking the predicate if a wait was interrupted.
            lock.unlock();
            svcSleepThread(1'000'000);
            lock.lock();
        }
#else
        if (forever) changed_.wait(lock);
        else changed_.wait_for(lock, bounded);
#endif
    }

    void Run() {
        // Keep one stable list node per scheduled timer. Neither executing
        // nor rescheduling a periodic callback allocates a new queue entry.
        std::list<Ptr> retired;
        Lock lock(mutex_);
        worker_id_ = CurrentId();
        while (!stopping_) {
            if (timers_.empty()) {
                Wait(lock);
                continue;
            }
            auto it = std::min_element(timers_.begin(), timers_.end(),
                [](const Ptr& a, const Ptr& b) { return a->due_ < b->due_; });
            const auto now = Clock::now();
            if ((*it)->due_ > now) {
                // Avoid representing an extremely distant deadline as an
                // infinite wait. The deadline itself is never changed.
                Wait(lock, (*it)->due_ == Time::max() ? Period(std::chrono::hours(1))
                                                      : (*it)->due_ - now);
                continue;
            }
            Item& item = **it;
            item.state_ = State::kInCallback;
            lock.unlock();
            bool failed = false;
            try {
                item.callback_(item.userdata_);
            } catch (...) {
                failed = true;  // Retire the faulty callback. Keep other timers alive.
            }
            lock.lock();
            if (!stopping_ && !failed && item.state_ == State::kInCallback &&
                item.interval_ > Period::zero()) {
                item.due_ = Next(item.due_, item.interval_, Clock::now());
                item.state_ = State::kIdle;
            } else {
                item.state_ = State::kDisarmed;
                retired.splice(retired.end(), timers_, it);
                Notify();
                // Captured objects may enqueue or cancel timers on destruction.
                lock.unlock();
                retired.clear();
                lock.lock();
            }
        }
        for (const auto& timer : timers_) timer->state_ = State::kDisarmed;
        retired.swap(timers_);
        Notify();
        // The lock is destroyed before the retired callbacks.
    }

public:
    ~TimerQueue() { Shutdown(); }

    std::weak_ptr<Item> Queue(std::function<void(void*)> fn, void* user, Time due, Period period) {
        if (!fn || period < Period::zero()) return {};
        auto item = std::make_shared<Item>(std::move(fn), user, this, due, period);
        Lock lock(mutex_);
        if (stopping_ || (!started_ && !Start())) return {};
        const auto now = Clock::now();
        if (now >= Time::min() + period) item->due_ = std::max(now - period, due);
        timers_.push_back(item);
        Notify();
        return item;
    }

    void Cancel(Item& item) {
        Lock lock(mutex_);
        if (item.state_ == State::kDisarmed) return;
        if (item.state_ == State::kIdle) {
            item.state_ = State::kDisarmed;
            timers_.remove_if([&](const Ptr& timer) { return timer.get() == &item; });
            Notify();
            return;
        }
        // An external cancel also prevents rescheduling before the waiter
        // gets the lock back. Only the active callback can skip the wait.
        item.state_ = State::kInCallbackSelfDisarmed;
        if (worker_id_ == CurrentId()) return;
        while (item.state_ != State::kDisarmed) Wait(lock);
    }

    void Shutdown() {
        Lock lock(mutex_);
        stopping_ = true;
        Notify();
        if (worker_id_ == CurrentId()) return;
        while (joining_) Wait(lock);
        if (!started_) return;
        joining_ = true;
        lock.unlock();
#if defined(__SWITCH2__)
        threadWaitForExit(&worker_);
        threadClose(&worker_);
#else
        worker_.join();
#endif
        lock.lock();
        started_ = joining_ = false;
        worker_id_ = {};
        Notify();
    }
};

namespace {
TimerQueue& Queue() {
    static TimerQueue queue;
    return queue;
}
}  // namespace

void TimerQueueWaitItem::Disarm() {
    if (parent_queue_ && state_ != State::kDisarmed) parent_queue_->Cancel(*this);
}

std::weak_ptr<Item> QueueTimerOnce(std::function<void(void*)> fn, void* user, Time due) {
    return Queue().Queue(std::move(fn), user, due, Period::zero());
}

std::weak_ptr<Item> QueueTimerRecurring(std::function<void(void*)> fn, void* user,
                                        Time due, Period interval) {
    return Queue().Queue(std::move(fn), user, due, interval);
}

void ShutdownTimerQueue() { Queue().Shutdown(); }

}  // namespace rex::thread
