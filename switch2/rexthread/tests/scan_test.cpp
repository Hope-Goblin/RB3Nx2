// SPDX-License-Identifier: GPL-2.0-only
// Real scanner + worker integration. The runner provides a private temp folder.
#include "../library_worker.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <thread>

using namespace std::chrono_literals;
namespace fs = std::filesystem;
using namespace band3::nx2;

int main(int argc, char** argv) {
    assert(argc == 2);
    const auto root = fs::path(argv[1]);
    auto scan = [&](LibraryWorker& worker, const fs::path& path) {
        worker.Start(path);
        auto deadline = std::chrono::steady_clock::now() + 5s;
        while (worker.Busy()) {
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(100us);
        }
        Library output;
        assert(!worker.Failed() && worker.Poll(output));
        return output;
    };
    LibraryWorker worker;
    assert(scan(worker, root).songs.empty());
    for (int i = 0; i < 48; ++i) {
        const auto path = root / std::to_string(i);
        fs::create_directories(path);
        std::ofstream(path / "song.ini") << "[Song]\nName=Test " << i << "\nArtist=Fixture\n";
        std::ofstream(path / "notes.mid") << "marker";
    }
    auto full = scan(worker, root);
    assert(!full.truncated && full.songs.size() == 48);
    auto one = scan(worker, root / "29");
    assert(one.songs.size() == 1 && one.songs[0].title == "Test 29");
    assert(full.songs[0].artist == "Fixture" && full.songs[0].title == "Test 0");
    assert(scan(worker, root / "absent").songs.empty());
    std::puts("PASS  Worker with real metadata scanner, 48 synthetic folders and isolated rescans");
}
