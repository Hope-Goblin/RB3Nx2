// SPDX-License-Identifier: GPL-2.0-only
#include "library_worker.h"
#include "fence.h"

#include <mutex>
#include <optional>
#include <utility>
#if defined(__SWITCH2__)
#include <switch.h>
#else
#include <thread>
#endif

namespace band3::nx2 {

struct LibraryWorker::State {
    std::mutex mutex;
    rex::thread::Fence wake;
    std::optional<std::filesystem::path> pending;
    std::optional<Library> done;
    bool busy = false, failed = false, stopping = false;
    bool started = false;  // UI thread only
#if defined(__SWITCH2__)
    Thread thread{};
#else
    std::thread thread;
#endif

    bool Launch() {
        if (started) return true;
#if defined(__SWITCH2__)
        // Keep filesystem work below the main thread's priority. Let libounce
        // own the stack and pick the default process core.
        auto entry = [](void* opaque) { static_cast<State*>(opaque)->Run(); };
        if (R_FAILED(threadCreate(&thread, entry, this, nullptr, 512 * 1024, 0x30, -2)))
            return false;
        if (R_FAILED(threadStart(&thread))) {
            threadClose(&thread);
            return false;
        }
#else
        try {
            thread = std::thread(&State::Run, this);
        } catch (const std::system_error&) {
            return false;
        }
#endif
        started = true;
        return true;
    }

    void Run() {
        for (;;) {
            // Fence latches signals sent before Wait and coalesces repeated
            // signals. The mutex protects the mailbox, not the scan itself.
            wake.Wait();
            std::filesystem::path folder;
            {
                std::lock_guard guard(mutex);
                if (stopping) return;
                if (!pending) continue;
                folder = std::move(*pending);
                pending.reset();
            }
            std::optional<Library> result;
            try {
                result.emplace(ScanLibrary(folder));
            } catch (...) {
                // A bad path or allocation failure must not unwind through the
                // native thread boundary. Preserve the old UI list on failure.
            }
            {
                std::lock_guard guard(mutex);
                if (stopping) return;
                if (pending) continue;  // A refresh superseded this result.
                failed = !result;
                done = std::move(result);
                busy = false;
            }
        }
    }

    ~State() {
        if (!started) return;
        {
            std::lock_guard guard(mutex);
            stopping = true;
            pending.reset();
        }
        wake.Signal();
        // A bounded scan already in progress may need to finish its reads.
#if defined(__SWITCH2__)
        threadWaitForExit(&thread);
        threadClose(&thread);
#else
        thread.join();
#endif
    }
};

LibraryWorker::LibraryWorker() : state_(std::make_unique<State>()) {}
LibraryWorker::~LibraryWorker() = default;

void LibraryWorker::Start(std::filesystem::path folder) {
    auto& s = *state_;
    const bool launched = s.Launch();
    {
        std::lock_guard guard(s.mutex);
        s.done.reset();
        s.failed = !launched;
        s.busy = launched;
        if (!launched) return;
        s.pending = std::move(folder);
    }
    s.wake.Signal();
}

bool LibraryWorker::Poll(Library& result) {
    auto& s = *state_;
    std::lock_guard guard(s.mutex);
    if (!s.done) return false;
    result = std::move(*s.done);
    s.done.reset();
    return true;
}

bool LibraryWorker::Busy() const {
    std::lock_guard guard(state_->mutex);
    return state_->busy;
}

bool LibraryWorker::Failed() const {
    std::lock_guard guard(state_->mutex);
    return state_->failed;
}

}  // namespace band3::nx2
