// SPDX-License-Identifier: GPL-2.0-only
// Local save storage and the offline profiles that own it. Everything lives
// under one "saves" folder beside the executable. The game folder is never
// written.
#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace band3::nx2::saves {
// The one storage device the title can choose.
inline constexpr uint32_t device=1;
inline constexpr uint32_t recordBytes=0x134;   // XCONTENT_DATA
inline constexpr uint64_t capacityBytes=20ull<<30, freeBytes=3ull<<30;
inline constexpr size_t fileLimit=64u<<20;
using Record=std::array<uint8_t,recordBytes>;

struct Profile {
    uint64_t xuid{};
    std::string name;
};
// Creates the folder and checks that it can be written. Without it no
// profile is signed in and the title keeps its original offline prompts.
bool Open(const std::filesystem::path& folder,bool enabled=true);
void Close();
bool Ready() noexcept;
std::optional<Profile> OnPad(uint32_t pad);
// Sign in a local profile on these pads. Returns the pads that changed.
uint32_t SignIn(uint32_t pads);
uint32_t SignedIn() noexcept;
// Bit n while controller n is attached. Set by the runtime.
inline uint32_t (*connectedPads)()=nullptr;

enum class Result : uint32_t {
    ok=0, missing=3, denied=5, exists=183, invalid=87, noDevice=1167
};
struct Mounted {
    Result result{};
    uint32_t disposition{};   // 1 created, 2 opened
};
// flags as in XContentCreate, 1 new, 2 always, 3 existing, 4 open always,
// 5 truncate. A user of 0xfe or 0xff selects storage shared by everyone.
Mounted Mount(uint32_t user,std::string_view root,const Record& data,uint32_t flags);
Result Unmount(std::string_view root);
Result Delete(uint32_t user,const Record& data);
bool Exists(uint32_t user,const Record& data);
std::vector<Record> List(uint32_t user,uint32_t type);
// Host path of "root:\name" for a mounted package. An empty file name gives
// the package itself. No separators, drives or parent references pass.
struct Location {
    bool mounted=false;
    std::filesystem::path path;
    bool directory=false;
};
Location Locate(std::string_view guestPath);
// Three Deluxe settings files that the title writes at its disc root.
std::filesystem::path DeluxeFile(std::string_view name);
// Whole-file replace through a complete temporary copy.
bool Store(const std::filesystem::path& path,const std::vector<uint8_t>& bytes);
bool Load(const std::filesystem::path& path,std::vector<uint8_t>& bytes,size_t limit=fileLimit);
}
