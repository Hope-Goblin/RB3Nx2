// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace band3::nx2 {
// Bounded translation for host drivers that consume address/length pairs.
// Models the 4 KiB-granularity views in the pinned SDK's src/system/xmemory.cpp.
// Does not produce a flat virtual_membase or support arbitrary pointer accesses.
class MemoryWindows {
public:
    using Bytes=std::span<const std::byte>;
    // Register one contiguous, externally owned window. All alias views see
    // the same bytes. Overlap with an earlier registration is rejected.
    bool BindVirtual(uint32_t address,Bytes storage);
    bool BindPhysical(uint32_t address,Bytes storage);
    Bytes Virtual(uint32_t address,size_t length) const;
    Bytes Physical(uint32_t address,size_t length) const;
    void Clear(){count_=0;regions_={};}
private:
    struct Window {uint64_t start; Bytes data;};
    static std::optional<uint64_t> Address(uint32_t address,size_t length,bool physical);
    bool Bind(std::optional<uint64_t> offset,Bytes data);
    Bytes Find(std::optional<uint64_t> offset,size_t length) const;
    std::array<Window,32> regions_{};
    size_t count_=0;
};
}  // namespace band3::nx2
