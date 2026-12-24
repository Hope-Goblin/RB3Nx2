// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace band3::nx2 {
// An absent manifest is optional. Otherwise require a complete, contiguous
// listing and match exact byte counts without opening any listed asset.
std::vector<std::string> CheckAssetSizes(const std::filesystem::path& game_folder);
}
