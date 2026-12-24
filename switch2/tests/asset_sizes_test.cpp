// SPDX-License-Identifier: GPL-2.0-only
// All filenames refer to synthetic fixtures created in a fresh private folder.
#include "asset_sizes.h"
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using band3::nx2::CheckAssetSizes;

int main(int argc, char** argv) {
    const auto parent = argc > 1 ? fs::absolute(argv[1]) : fs::temp_directory_path();
    fs::create_directories(parent);
    const auto work = parent / ("sizes-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(work)) return 1;
    const auto game = work / "fixture", meta = game / "nx2-sizes.txt";
    fs::create_directories(game / "gen");
    auto write = [](const fs::path& file, const std::string& data) {
        std::ofstream stream(file, std::ios::binary);
        stream.write(data.data(), data.size());
        assert(stream.good());
    };
    auto rejects = [&](const std::string& text, const std::string& part = "") {
        write(meta, text);
        for (const auto& failure : CheckAssetSizes(game))
            if (failure.find(part) != std::string::npos) return;
        assert(false && "Expected a manifest error");
    };
    assert(CheckAssetSizes(game).empty() && !fs::exists(meta));
    std::string list;
    for (auto name : {"default.xex", "gen/main_xbox.hdr", "gen/patch_xbox.hdr",
                      "gen/main_xbox_0.ark", "gen/patch_xbox_0.ark"}) {
        write(game / name, "abc");
        list += std::string("3 ") + name + "\n";
    }
    write(meta, list);
    assert(CheckAssetSizes(game).empty());
    write(meta, list.substr(0, list.size() - 1));
    assert(CheckAssetSizes(game).empty());
    rejects("", "default.xex");
    rejects(list.substr(list.find('\n') + 1), "default.xex");
    rejects(list.substr(0, list.rfind("3 ")), "patch_xbox_0.ark");
    rejects(list + "3 default.xex\n", "Duplicate");
    rejects(list + "3 gen/main_xbox_2.ark\n", "main_xbox_1.ark");
    rejects(list + "3 gen/patch_xbox_2.ark\n", "patch_xbox_1.ark");
    rejects(list + "3 gen/main_xbox_1.ark\n", "main_xbox_1.ark");
    write(game / "gen/main_xbox_1.ark", "xy");
    rejects(list + "3 gen/main_xbox_1.ark\n", "Wrong size");
    write(meta, list + "2 gen/main_xbox_1.ark\n");
    assert(CheckAssetSizes(game).empty());
    assert(fs::file_size(game / "gen/main_xbox_1.ark") == 2);
    rejects("18446744073709551615" + list.substr(1), "Wrong size");
    for (auto garbage : {"0", "-3", "+3", "3x", "18446744073709551616", ""})
        rejects(std::string(garbage) + list.substr(1), "Invalid");
    for (auto path : {"../a", "gen/../a", "gen\\main_xbox_1.ark", "gen//main_xbox_1.ark",
                      "gen/main_xbox_01.ark", "gen/main_xbox_.ark", "gen/main_xbox_128.ark",
                      "gen/main_xbox_1.ARK", "gen/main_xbox_1.ark\r", "gen/patch_xbox_-.ark",
                      "/default.xex", " default.xex", "nope", "sdmc:/x", "\xc3\xa1"})
        rejects(list + "3 " + path + "\n", "Invalid");
    rejects(list + std::string("1 default.xex\0tail", 18), "Invalid");
    rejects(list + "\n", "Invalid");
    rejects(std::string(16385,'0'), "16 KiB");
    auto excessive = list;
    for (int i = 1; i <= 124; ++i)
        excessive += "3 gen/main_xbox_" + std::to_string(i) + ".ark\n";
    rejects(excessive, "128 entries");
    fs::remove(game / "default.xex");
    rejects(list, "default.xex");
    write(work / "marker", "abc");
    std::error_code ec;
    fs::create_symlink(work / "marker", game / "default.xex", ec);
    if (!ec) {
        rejects(list, "unsafe");
        fs::remove(game / "default.xex");
    }
    write(game / "default.xex", "abc");
    fs::rename(game / "gen", work / "moved");
    fs::create_directory_symlink(work / "moved", game / "gen", ec);
    if (!ec) rejects(list, "unsafe");
    fs::remove(meta);
    write(work / "list", list);
    fs::create_symlink(work / "list", meta, ec);
    if (!ec) assert(!CheckAssetSizes(game).empty());
    assert(fs::file_size(work / "marker") == 3);
    fs::remove_all(work);
    std::cout << "Asset size manifest tests passed\n";
}
