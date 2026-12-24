#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace band3::nx2 {

struct SongInfo {
    std::string artist, title;
};

struct Library {
    std::vector<SongInfo> songs;
    bool truncated = false;
};

// Read only the supplied tree. Entries are metadata previews, not validation
// of audio, MIDI, chart or package contents. No conversion or disk cache.
Library ScanLibrary(const std::filesystem::path& folder);

}  // namespace band3::nx2
