// Host test. Only synthetic metadata and marker files are used.
#include "library.h"
#include <cassert>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using band3::nx2::ScanLibrary;

static void Write(const fs::path& path, const std::string& data) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(data.data(), data.size());
    assert(out.good());
}

static std::string LE(uint64_t value, size_t size) {
    std::string out;
    while (size--) {
        out += char(value & 255);
        value >>= 8;
    }
    return out;
}

int main() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path temp = fs::temp_directory_path() / ("band3-library-" + std::to_string(stamp));
    if (!fs::create_directory(temp)) return 1;
    const auto music = temp / "Music";
    assert(ScanLibrary(music).songs.empty());
    assert(!fs::exists(music));

    Write(music / "A/SONG.INI", "\xef\xbb\xbf[Song]\r\nName = INI first\nname=\n");
    Write(music / "A/example.CHART", "[Song]\n{\n  Name = \"Ignored\"\n  Artist = \"Beta\"\n}\n");
    Write(music / "Set/B/song.ini", "[song]\nArtist=Alpha\nname=Caf\xe9\n[other]\nName=Ignored\n");
    Write(music / "Set/B/notes.midi", "");
    Write(music / "Missing/song.ini", "name=Missing\n");
    Write(music / "Ignore.setaside/song.ini", "name=Ignore\n");
    Write(music / "Ignore.setaside/notes.mid", "");
    Write(temp / "Outside/song.ini", "name=Outside\n");
    Write(temp / "Outside/notes.mid", "");
    std::error_code ec;
    fs::create_directory_symlink(temp / "Outside", music / "Link", ec);
    if (!ec) assert(ScanLibrary(music / "Link").songs.empty());
    fs::create_symlink(temp / "Outside/notes.mid", music / "Missing/notes.mid", ec);
    const auto header = "SNGPKG" + LE(1, 4) + std::string(16, '\0');
    const auto meta = LE(2, 8) + LE(4, 4) + "name" + LE(5, 4) + "Title" +
                      LE(6, 4) + "artist" + LE(5, 4) + "Gamma";
    Write(music / "Example.SNG", header + LE(meta.size(), 8) + meta);
    Write(music / "Broken.sng", header + LE(meta.size(), 8) + meta.substr(0, meta.size() - 1));
    Write(music / "TooLarge.sng", header + LE(UINT64_MAX, 8) + meta);
    Write(music / "BadField.sng", header + LE(12, 8) + LE(1, 8) + LE(UINT32_MAX, 4));
    const auto index = ScanLibrary(music);
    assert(!index.truncated && index.songs.size() == 3);
    assert(index.songs[0].artist == "Alpha" && index.songs[0].title == "Caf\xc3\xa9");
    assert(index.songs[1].artist == "Beta" && index.songs[1].title == "INI first");
    assert(index.songs[2].artist == "Gamma" && index.songs[2].title == "Title");
    assert(fs::file_size(music / "Example.SNG") == header.size() + 8 + meta.size());

    Write(music / "1/2/3/4/5/song.ini", "[song]\nname=Too deep");
    Write(music / "1/2/3/4/5/notes.mid", "");
    const auto bounded = ScanLibrary(music);
    assert(bounded.truncated && bounded.songs.size() == 3);
    fs::remove_all(temp);
    std::cout << "Library preview tests passed\n";
}
