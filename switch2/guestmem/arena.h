// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "fold.h"
#include <mutex>

namespace band3::nx2::guestmem {
// Owns the memory used by one guest. Commit and Decommit may run beside
// Translate for other pages. Lifetime changes require an external lock and the
// caller must stop users before invalidating a pointer.
class Arena final {
public:
    static constexpr std::size_t kPage=4096;
    static constexpr std::size_t kAlignment=65536;
    Arena() noexcept = default;
    ~Arena(){ Reset(); }
    Arena(const Arena&)=delete;
    Arena& operator=(const Arena&)=delete;
    bool Reserve() noexcept;
    void Reset() noexcept;
    // Commit covers all pages intersecting an otherwise valid byte range.
    // Previously committed pages keep their contents, including via aliases.
    bool Commit(std::uint32_t address,std::size_t bytes) noexcept;
    // Decommit requires whole pages. Every alias loses the same pages.
    bool Decommit(std::uint32_t address,std::size_t bytes) noexcept;
    std::uint8_t* Translate(std::uint32_t address,std::size_t bytes) const noexcept;
    bool CommitPhysical(std::uint32_t address,std::size_t bytes) noexcept {
        return Commit(0xa0000000u | (address&0x1fffffffu),bytes);
    }
    std::uint8_t* TranslatePhysical(std::uint32_t address,std::size_t bytes) const noexcept {
        return Translate(0xa0000000u | (address&0x1fffffffu),bytes);
    }
    // For generated code built with guestmem/fold.h only. This address is
    // not a substitute for validation at the host/guest service boundary.
    std::uint8_t* Base() const noexcept {return base_;}
    std::size_t CommittedBytes() const noexcept {return committed_;}
private:
    bool Mapped(std::size_t page) const noexcept {
        return pages_[page/8] & (1u<<(page%8));
    }
    // The audio workers read the map while the title changes other pages.
    std::mutex changing_;
    std::uint8_t* base_{};
    std::uint8_t* pages_{};
    std::size_t committed_{};
};
} // namespace band3::nx2::guestmem
