// SPDX-License-Identifier: GPL-2.0-only
#include "asset_sizes.h"

#include <array>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <map>
#include <string_view>
#include <system_error>

namespace band3::nx2 {
namespace {
namespace fs = std::filesystem;
using View = std::string_view;
constexpr size_t kTextLimit = 16 * 1024, kMaxEntries = 128;
constexpr const char* kManifest = "nx2-sizes.txt";
constexpr View kPrefixes[] = {"gen/main_xbox_", "gen/patch_xbox_"};
constexpr const char* kFixed[] = {"default.xex", "gen/main_xbox.hdr", "gen/patch_xbox.hdr"};

fs::file_status FileStatus(const fs::path& path, std::error_code& ec) {
#ifdef __SWITCH2__
    // SD devoptab provides stat on the link-free FAT filesystem.
    if(path.native().starts_with("sdmc:/")) return fs::status(path, ec);
#endif
    return fs::symlink_status(path, ec);
}

bool Decimal(View text, uint64_t& value) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

bool Allowed(View name, std::array<size_t, 2>& highest) {
    for (auto path : kFixed) if (name == path) return true;
    for (size_t i = 0; i < highest.size(); ++i) {
        if (!name.starts_with(kPrefixes[i]) || !name.ends_with(".ark")) continue;
        name.remove_prefix(kPrefixes[i].size());
        name.remove_suffix(4);
        if (name.size() > 1 && name.front() == '0') return false;
        uint64_t part = 0;
        if (!Decimal(name, part) || part >= kMaxEntries) return false;
        if (part > highest[i]) highest[i] = static_cast<size_t>(part);
        return true;
    }
    return false;
}
}  // namespace

std::vector<std::string> CheckAssetSizes(const fs::path& folder) {
    std::error_code ec;
    if (folder.empty()) return {};
    // Refuse to descend through links, including the manifest's parent.
    auto prefix = folder.root_path();
    for (const auto& part : folder.relative_path()) {
        if (part == "..") return {"Invalid game folder"};
        prefix /= part;
        if (prefix == "sdmc:" || part.empty() || part == ".") continue;
        const auto info = FileStatus(prefix, ec);
        if (info.type() == fs::file_type::not_found) return {};
        if (ec || !fs::is_directory(info)) return {"Cannot inspect game folder"};
    }
    const auto path = folder / kManifest;
    const auto info = FileStatus(path, ec);
    if (info.type() == fs::file_type::not_found) return {};
    if (ec || !fs::is_regular_file(info)) return {"Cannot read nx2-sizes.txt"};

    std::ifstream in(path, std::ios::binary);
    if (!in) return {"Cannot open nx2-sizes.txt"};
    std::string text(kTextLimit + 1, '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (in.bad() || (!in.eof() && in.fail())) return {"Cannot read nx2-sizes.txt"};
    if (static_cast<size_t>(in.gcount()) > kTextLimit) return {"nx2-sizes.txt exceeds 16 KiB"};
    text.resize(static_cast<size_t>(in.gcount()));
    std::map<std::string, uint64_t> entries;
    std::array<size_t, 2> highest{};
    View pending(text);
    while (!pending.empty()) {
        if (entries.size() >= kMaxEntries) return {"nx2-sizes.txt exceeds 128 entries"};
        const auto eol = pending.find('\n');
        const View row = pending.substr(0, eol);
        pending.remove_prefix(row.size() + (eol != View::npos));
        const auto space = row.find(' ');
        uint64_t bytes = 0;
        if (space == View::npos || !Decimal(row.substr(0, space), bytes) || !bytes ||
            !Allowed(row.substr(space + 1), highest))
            return {"Invalid nx2-sizes.txt line " + std::to_string(entries.size() + 1)};
        const std::string name(row.substr(space + 1));
        if (!entries.emplace(name, bytes).second) return {"Duplicate entry: " + name};
    }
    std::vector<std::string> issues;
    auto require = [&](const std::string& name) {
        if (!entries.contains(name)) issues.push_back("Missing manifest entry: " + name);
    };
    for (auto name : kFixed) require(name);
    for (size_t i = 0; i < highest.size(); ++i)
        for (size_t n = 0; n <= highest[i]; ++n)
            require(std::string(kPrefixes[i]) + std::to_string(n) + ".ark");
    if (!issues.empty()) return issues;

    const bool plain_gen = fs::is_directory(FileStatus(folder / "gen", ec)) && !ec;
    for (const auto& [name, expected] : entries) {
        if (name.starts_with("gen/") && !plain_gen) {
            issues.push_back("Missing or unsafe: " + name);
            continue;
        }
        const auto asset = folder / name;
        const auto status = FileStatus(asset, ec);
        if (ec || !fs::is_regular_file(status)) {
            issues.push_back("Missing or unsafe: " + name);
            continue;
        }
        const auto actual = fs::file_size(asset, ec);
        if (ec) issues.push_back("Cannot inspect: " + name);
        else if (actual != expected)
            issues.push_back("Wrong size: " + name + " (" + std::to_string(actual) +
                             " of " + std::to_string(expected) + " bytes)");
    }
    return issues;
}
}  // namespace band3::nx2
