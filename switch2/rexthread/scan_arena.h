// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <memory_resource>
#include "arena.h"

namespace band3::nx2 {

// One arena per scan. Keep only temporary directory records here: all result
// strings and the result vector have independent lifetimes on the UI thread.
class ScanArena final : public std::pmr::memory_resource {
    static constexpr size_t kChunk = 64 * 1024;
    rex::memory::Arena storage_{kChunk};

    static bool Fits(size_t bytes, size_t alignment) noexcept {
        return bytes > 0 && bytes <= kChunk - 4096 && alignment <= 16;
    }

    void* do_allocate(size_t bytes, size_t alignment) override {
        if (Fits(bytes, alignment)) return storage_.Alloc(bytes, alignment);
        return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }
    void do_deallocate(void* ptr, size_t bytes, size_t alignment) override {
        if (!Fits(bytes, alignment))
            std::pmr::new_delete_resource()->deallocate(ptr, bytes, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }
public:
    ScanArena() = default;
    ScanArena(const ScanArena&) = delete;
    ScanArena& operator=(const ScanArena&) = delete;
};

}  // namespace band3::nx2
