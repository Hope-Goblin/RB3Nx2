// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>

namespace band3::nx2::image {

// Limits are tied to this target's compiled dispatch table.
inline constexpr uint32_t kImageBase = 0x82000000;
inline constexpr uint32_t kImageSize = 0x00ef0000;
inline constexpr uint32_t kEntryPoint = 0x8283cd20;
inline constexpr uint32_t kCodeBase = 0x82270000;
inline constexpr uint32_t kCodeSize = 0x009ed010;
inline constexpr uint32_t kPageSize = 65536;

enum class Page : uint8_t { Code = 1, Data = 2, ReadOnly = 3 };
struct Section {
    std::array<char, 9> name{};
    uint32_t address{}, size{}, flags{};
};
struct Info {
    uint32_t image_base{}, image_size{}, entry_point{};
    uint32_t code_base{}, code_size{}, stack_size{}, tls_slots{};
    uint32_t title_id{}, version{}, timestamp{};
    uint32_t exception_address{}, exception_size{};
    uint32_t block_count{}, stored_bytes{}, zero_bytes{};
    uint32_t section_count{}, discarded_sections{};
    std::array<Section, 32> sections{};
    std::array<Page, kImageSize / kPageSize> pages{};
};

enum class Error {
    None, Open, Read, Header, Encrypted, Compression, Title, Layout, Pages,
    Blocks, Executable, Sections, Storage, Allocation
};
struct Result {
    Error error{};
    Info info{};
    explicit operator bool() const noexcept { return error == Error::None; }
};
const char* Describe(Error error) noexcept;

// Validate XEX and PE metadata, extents and executable layout without
// loading the entire image. No file authentication or execution.
Result Inspect(const std::filesystem::path& file) noexcept;

// destination[0] corresponds to guest address kImageBase. No writes past
// kImageSize, even if the caller provided a larger span. A failed stage
// leaves the destination untouched. Uses a temporary image of kImageSize.
Result Stage(const std::filesystem::path& file, std::span<std::byte> destination) noexcept;

} // namespace band3::nx2::image
