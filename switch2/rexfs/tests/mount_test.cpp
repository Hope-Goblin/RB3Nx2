// SPDX-License-Identifier: GPL-2.0-only
// Synthetic test tree only. Pass a writable scratch directory as argv[1].
#include "rexfs/mount.h"
#include "rexfs/rex/filesystem/devices/host_path_file.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>

namespace fs = std::filesystem;
using band3::nx2::rexfs::Mount;
using namespace std::string_view_literals;

int main(int argc, char** argv) {
    const auto scratch = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path();
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tree = fs::absolute(scratch).lexically_normal() / ("rexfs-" + std::to_string(stamp));
    if (!fs::create_directory(tree)) return 1;
    const auto root = tree / "mounted";
    assert(!Mount(root).Readable("a"));
    fs::create_directories(root / "dir");
    const auto path = root / "dir" / "data.bin";
    std::ofstream(path, std::ios::binary).write("ab\0defghij", 10);
    std::ofstream(root / "empty", std::ios::binary).close();
    std::ofstream(root / u8"guitarr\u00e1.txt", std::ios::binary) << "test";
    std::ofstream(tree / "outside") << "outside";
    const Mount mount(root);
    assert(mount.Readable("dir/data.bin"));
    assert(mount.Readable("game:/dir/data.bin"));
    assert(mount.Readable("GaMe:\\dir\\data.bin"));
    assert(mount.Readable("guitarr\xc3\xa1.txt"));
    assert(!mount.Readable("empty") && mount.Open("empty")->size() == 0);
    assert(!mount.Readable("not-a-file"));
    assert(!fs::exists(root / "not-a-file"));
    assert(!Mount({}).Open("dir/data.bin"));
    for (const char* bad : {"", "game:", "game:/", "game://dir/data.bin", "dir",
                            "/dir/data.bin", "\\dir/data.bin", "dir/data.bin/", "game:dir/data.bin",
                            "../outside", "game:/../outside", ".\\dir\\data.bin", "dir//data.bin",
                            "dir\\..\\..\\outside", "host:/dir/data.bin", "D:\\dir\\data.bin",
                            "game:/sdmc:/dir/data.bin", "dir/data.bin:stream", "dir/data.bin.",
                            "dir/data.bin ", "dir/data.bin\n", "\\\\host\\share\\file"}) {
        assert(!mount.Open(bad));
    }
    assert(!mount.Open("dir/data.bin\0extra"sv));
    assert(!mount.Open(std::string(2048, 'a')));
    assert(!mount.Open((tree / "outside").string()));
    std::error_code ec;
    fs::create_symlink(tree / "outside", root / "linked", ec);
    if (!ec) assert(!mount.Open("linked"));
    else std::cout << "File symlink test skipped: " << ec.message() << '\n';
    fs::create_directory_symlink(tree, root / "redirect", ec);
    if (!ec) {
        assert(!mount.Open("redirect/outside"));
        assert(!Mount(root / "redirect").Open("outside"));
        fs::remove(root / "redirect");
    } else std::cout << "Directory symlink test skipped: " << ec.message() << '\n';
    {
        auto file = mount.Open("game:\\dir\\data.bin");
        assert(file && file->size() == 10);
        std::array<char, 12> buf{};
        size_t got = 123;
        assert(file->Read(5, buf.data(), 3, &got) && got == 3);
        assert(std::string_view(buf.data(), got) == "fgh");
        assert(file->Read(8, buf.data(), buf.size(), &got) && got == 2);
        assert(std::string_view(buf.data(), got) == "ij");
        assert(file->Read(10, buf.data(), buf.size(), &got) && got == 0);
        assert(file->Read(uint64_t(1) << 33, buf.data(), 1, &got) && got == 0);
        assert(!file->Read(SIZE_MAX, buf.data(), 1, &got) && got == 0);
        assert(!file->Read(1, nullptr, 1, &got) && got == 0);
        assert(!file->Read(0, buf.data(), 1, nullptr));
        assert(file->Read(0, nullptr, 0, &got) && got == 0);
        assert(file->Read(0, buf.data(), buf.size(), &got) && got == 10);
        assert(std::string_view(buf.data(), got) == "ab\0defghij"sv);
    }
    {
        // No handle is required for denied requests. Test the actual SDK
        // dispatcher's access checks before it would touch a backing file.
        using namespace rex;
        filesystem::HostPathFile readOnly(filesystem::FileAccess::kFileReadData, nullptr, nullptr);
        const uint8_t one = 1;
        size_t written = 0;
        assert(readOnly.WriteSync({&one, 1}, 0, &written) == X_STATUS_ACCESS_DENIED);
        assert(readOnly.SetLength(0) == X_STATUS_ACCESS_DENIED && written == 0);
    }
    assert(fs::file_size(path) == 10);
    {
        // Exercise forward reads, jumps, EOF, and independently interleaved
        // archive streams across multiple stdio buffers.
        std::array<char,65539> data{};
        for (size_t i=0;i<data.size();++i) data[i]=char((i*37+i/257)&127);
        std::ofstream(root/"sequence",std::ios::binary).write(data.data(),data.size());
        auto first=mount.Open("sequence"),second=mount.Open("sequence");
        assert(first && second);
        std::array<char,1301> block{};
        auto check=[&](auto& stream,size_t off){
            size_t n{};
            assert(stream->Read(off,block.data(),block.size(),&n));
            assert(n==std::min(block.size(),data.size()-off));
            assert(std::equal(block.begin(),block.begin()+n,data.begin()+off));
        };
        for(size_t off=0;off<data.size();off+=block.size()){
            check(first,off);
            check(second,data.size()-off);
        }
        check(first,0);
        check(first,block.size());
        check(first,175);
    }
    fs::remove_all(tree);
    std::cout << "ReXGlue SD mount tests passed\n";
}
