#include "library.h"
#include "rexthread/scan_arena.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <optional>
#include <string_view>
#include <tuple>
#include "Content/package_scan.h"
#include "ThirdParty/inih/ini.h"
#include "text_encoding.h"

namespace band3::nx2 {
namespace {
namespace fs = std::filesystem;
using View = std::string_view;

// Keep a manual rescan bounded even with empty folders or bad packages.
constexpr size_t kEntries = 4096, kDirectories = 512, kSongs = 256, kDepth = 4;
constexpr size_t kMetadata = 32 * 1024, kCandidates = 512;

std::string Utf8(const fs::path& path) {
    const auto s = path.u8string();
    return {reinterpret_cast<const char*>(s.data()), s.size()};
}

std::string Lower(View s) {
    std::string result(s);
    for (char& c : result)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return result;
}

std::string Label(View input) {
    constexpr View space = " \t\r\n";
    const auto first = input.find_first_not_of(space);
    if (first == View::npos) return {};
    input = input.substr(first, input.find_last_not_of(space) - first + 1);
    if (input.size() >= 2 && input.front() == '"' && input.back() == '"')
        input = input.substr(1, input.size() - 2);
    auto label = text::AsUtf8(input);
    if (label.size() > 160) {
        size_t end = 160;
        while (end && (static_cast<unsigned char>(label[end]) & 0xc0) == 0x80) --end;
        label.resize(end);
    }
    for (char& c : label)
        if (static_cast<unsigned char>(c) < 32 || c == 127) c = ' ';
    return label;
}

void Set(SongInfo& song, View key, View value) {
    const auto lower = Lower(key);
    if (lower != "name" && lower != "artist") return;
    auto label = Label(value);
    if (!label.empty()) (lower == "name" ? song.title : song.artist) = std::move(label);
}

// Mirror tools/content_import/clonehero/ini.py for the two preview fields.
// In particular blank values don't override good ones. Strip indentation so
// inih doesn't interpret the common indented .chart keys as continuations.
SongInfo ReadTags(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    std::string raw(kMetadata, '\0');
    input.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    raw.resize(static_cast<size_t>(input.gcount()));
    std::string lines;
    bool indent = true;
    for (char c : raw) {
        if (!c || (indent && (c == ' ' || c == '\t'))) continue;
        if (c == '\r') c = '\n';
        if (!(indent && (c == '{' || c == '}'))) lines += c;
        indent = c == '\n';
    }
    struct Tags { SongInfo song, bare; bool hasSong = false; } tags;
    ini_parse_string_length(lines.data(), lines.size(),
        [](void* p, const char* section, const char* key, const char* value) {
            auto& t = *static_cast<Tags*>(p);
            if (!key || !value) return 1;
            if (Lower(section) == "song") {
                t.hasSong = true;
                Set(t.song, key, value);
            } else if (!*section) Set(t.bare, key, value);
            return 1;
        }, &tags);
    return tags.hasSong ? tags.song : tags.bare;
}

uint64_t Little(View bytes) {
    uint64_t value = 0;
    for (auto i = bytes.rbegin(); i != bytes.rend(); ++i)
        value = (value << 8) | static_cast<unsigned char>(*i);
    return value;
}

// tools/content_import/clonehero/sng.py, version 1. Only read the plaintext
// metadata block. Never visit the file table or the contained assets.
std::optional<SongInfo> SngTags(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    std::array<char, 42> header{};
    if (!input.read(header.data(), header.size())) return {};
    View h(header.data(), header.size());
    if (!h.starts_with("SNGPKG") || Little(h.substr(6, 4)) != 1) return {};
    const auto bytes = Little(h.substr(26, 8)), count = Little(h.substr(34, 8));
    if (bytes < 8 || bytes > kMetadata || !count || count > 512) return {};
    std::string buffer(bytes - 8, '\0');
    if (!input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()))) return {};
    View rest(buffer);
    auto field = [&](View& v) {
        if (rest.size() < 4) return false;
        const auto length = Little(rest.substr(0, 4));
        rest.remove_prefix(4);
        if (length > rest.size()) return false;
        v = rest.substr(0, length);
        rest.remove_prefix(length);
        return true;
    };
    SongInfo song;
    for (uint64_t n = 0; n < count; ++n) {
        View key, value;
        if (!field(key) || !field(value)) return {};
        Set(song, key, value);
    }
    if (song.title.empty() && song.artist.empty()) return {};
    return song;
}

bool Aside(const std::string& name) {
    using namespace band3::content;
    for (View suffix : {kPartialSuffix, kPendingSuffix, kReplacedSuffix,
                        kSetAsideSuffix, kSetAsideRequestSuffix})
        if (name.ends_with(suffix)) return true;
    return false;
}

bool PlainFolder(const fs::path& folder) {
    if (folder.empty()) return false;
    std::error_code ec;
    fs::path prefix = folder.root_path();
    for (const auto& part : folder.relative_path()) {
        if (part == "..") return false;
        prefix /= part;
        if (prefix == "sdmc:") continue;  // devoptab mount name
        if (!fs::is_directory(fs::symlink_status(prefix, ec))) return false;
    }
    return fs::is_directory(fs::symlink_status(folder, ec));
}
}  // namespace

Library ScanLibrary(const std::filesystem::path& folder) {
    Library result;
    if (!PlainFolder(folder)) return result;
    struct Dir { fs::path path; size_t depth; };
    ScanArena scratch;
    std::pmr::vector<Dir> dirs(&scratch);
    dirs.push_back({folder, 0});
    size_t entries = 0, candidates = 0;
    auto add = [&](SongInfo song, const fs::path& fallback) {
        if (song.title.empty()) song.title = Label(Utf8(fallback));
        if (song.artist.empty()) song.artist = "Unknown artist";
        result.songs.push_back(std::move(song));
    };
    // Folder recognition follows src/Content/clonehero_songs.cpp. The PC
    // scanner also inventories every audio file and launches an importer.
    for (size_t i = 0; i < dirs.size(); ++i) {
        const auto [dir, depth] = dirs[i];
        std::error_code ec;
        fs::path ini, chart;
        bool midi = false;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (++entries > kEntries || result.songs.size() == kSongs || candidates == kCandidates) {
                result.truncated = true;
                break;
            }
            const auto& path = it->path();
            const auto name = Lower(Utf8(path.filename()));
            if (name.starts_with('.') || Aside(name)) continue;
            std::error_code statusError;
            const auto type = it->symlink_status(statusError).type();
            if (type == fs::file_type::directory) {
                if (depth < kDepth && dirs.size() < kDirectories) dirs.push_back({path, depth + 1});
                else result.truncated = true;
            } else if (type == fs::file_type::regular) {
                if (name == "song.ini") ini = path;
                else if (name == "notes.mid" || name == "notes.midi") midi = true;
                else if (name == "notes.chart" || (chart.empty() && name.ends_with(".chart"))) chart = path;
                else if (name.ends_with(".sng")) {
                    ++candidates;
                    if (auto song = SngTags(path)) add(std::move(*song), path.stem());
                }
            }
        }
        if (entries > kEntries || result.songs.size() == kSongs || candidates == kCandidates) {
            result.truncated |= i + 1 < dirs.size() || !ini.empty();
            break;
        }
        if (ini.empty() || (!midi && chart.empty())) continue;
        ++candidates;
        auto song = ReadTags(ini);
        if (!midi && (song.title.empty() || song.artist.empty())) {
            auto fallback = ReadTags(chart);
            if (song.title.empty()) song.title = std::move(fallback.title);
            if (song.artist.empty()) song.artist = std::move(fallback.artist);
        }
        add(std::move(song), dir.filename());
    }
    std::sort(result.songs.begin(), result.songs.end(), [](const auto& a, const auto& b) {
        return std::tie(a.artist, a.title) < std::tie(b.artist, b.title);
    });
    return result;
}

}  // namespace band3::nx2
