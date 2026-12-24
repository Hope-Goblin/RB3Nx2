// SPDX-License-Identifier: GPL-2.0-only
// Exercise the actual worker, arena and Fence with controllable fake I/O.
#include "../library_worker.h"
#include "../scan_arena.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <future>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
namespace {
std::promise<void> entered, proceed;
std::atomic<int> scans{0};
}

namespace band3::nx2 {
Library ScanLibrary(const std::filesystem::path& folder) {
    ++scans;
    if (folder == "blocked") {
        entered.set_value();
        proceed.get_future().wait();
    }
    if (folder == "error") throw std::runtime_error("unreadable metadata");
    ScanArena storage;
    std::pmr::vector<std::filesystem::path> dirs(&storage);
    dirs.push_back(folder);
    Library output;
    output.songs.push_back({"Fixture", dirs.front().string()});
    return output;
}
}  // namespace band3::nx2

int main() {
    using namespace band3::nx2;
    {
        ScanArena arena;
        // Cross several 64 KiB chunks and then force the oversized fallback.
        std::pmr::vector<uint64_t> values(&arena);
        for (size_t i = 0; i < 30000; ++i) values.push_back(i * 7);
        for (size_t i = 0; i < values.size(); ++i) assert(values[i] == i * 7);
        for (size_t align : {1, 4, 8, 16, 32, 64}) {
            void* ptr = arena.allocate(37, align);
            assert((reinterpret_cast<uintptr_t>(ptr) % align) == 0);
            arena.deallocate(ptr, 37, align);
        }
    }
    LibraryWorker worker;
    Library result;
    auto wait = [&] {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (worker.Busy()) {
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(100us);
        }
    };
    assert(!worker.Busy() && !worker.Failed() && !worker.Poll(result));
    worker.Start("blocked");
    assert(entered.get_future().wait_for(3s) == std::future_status::ready);
    assert(worker.Busy());
    // Joining or locking the UI while the worker scans would deadlock this test.
    for (int i = 0; i < 512; ++i) worker.Start("superseded");
    worker.Start("latest");
    assert(!worker.Poll(result));
    proceed.set_value();
    wait();
    assert(scans == 2 && !worker.Failed() && worker.Poll(result));
    assert(result.songs.at(0).title == "latest" && !worker.Poll(result));
    worker.Start("error");
    wait();
    assert(worker.Failed() && !worker.Poll(result) && result.songs.at(0).title == "latest");
    for (int i = 0; i < 200; ++i) {
        const auto name = std::to_string(i);
        worker.Start(name);
        wait();
        assert(!worker.Failed() && worker.Poll(result));
        assert(result.songs.at(0).title == name);
    }
    for (int i = 0; i < 30; ++i) {
        LibraryWorker temporary;
        temporary.Start("closing");
    }
    std::puts("PASS  Arena growth and alignment, worker coalescing, publication, failure recovery, 200 wake cycles, 30 shutdowns");
}
