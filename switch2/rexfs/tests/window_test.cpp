// SPDX-License-Identifier: GPL-2.0-only
#include <rex/memory/mapped_memory.h>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using M = rex::memory::MappedMemory;
constexpr auto read_mode = M::Mode::kRead;

int main(int argc, char** argv) {
    const auto scratch = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path();
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::absolute(scratch).lexically_normal() / ("window-" + std::to_string(stamp));
    if (!fs::create_directory(root)) return 1;
    const auto file = root / "sample.bin";
    std::ofstream(file, std::ios::binary) << "0123456789";
    std::ofstream(root / "empty", std::ios::binary).close();
    fs::create_directory(root / "sub");
    assert(!M::Open(root / "missing", read_mode));
    assert(!M::Open(root / "empty", read_mode));
    assert(!M::Open(root / "sub/../sample.bin", read_mode));
    assert(!M::Open(file, M::Mode::kReadWrite));
    assert(!rex::memory::ChunkedMappedMemoryWriter::Open(file, 1));
    assert(!M::Open(file, read_mode, 8, 3));
    assert(!M::Open(file, read_mode, SIZE_MAX, 1));
    assert(!M::Open(file, read_mode, 1, SIZE_MAX));
    auto w = M::Open(file, read_mode, 1, 5);
    assert(w && w->size() == 5 && w->data()[0] == '1');
    assert(!w->Slice(4, 2) && !w->Slice(SIZE_MAX, 1) && !w->Slice(1, SIZE_MAX));
    auto child = w->Slice(1, 3);
    auto nested = child->Slice(1, 1);
    assert(nested && nested->data()[0] == '3');
    assert(!w->Remap(9, 2) && !w->Remap(SIZE_MAX, 1) && !w->Remap(0, SIZE_MAX));
    assert(child->size() == 3 && w->size() == 5);
    assert(w->Remap(8, 0) && w->size() == 2 && w->data()[1] == '9');
    assert(!child->data() && !child->size() && !nested->data() && !child->Slice(0, 1));
    auto tail = w->Slice(0, 2);
    w->data()[0] = 'X';
    w->Flush();
    w->Close(1);
    assert(!tail->data() && !w->data() && !w->Remap(0, 1));
    w->Close();
    w = M::Open(file, read_mode);
    assert(w && w->size() == 10 && w->data()[8] == '8');
    auto borrowed = w->Slice(0, 5);
    w.reset();
    assert(!borrowed->data() && !borrowed->size());
    std::ofstream(root / "large", std::ios::binary) << std::string(1048576, 'A') << 'Z';
    assert(!M::Open(root / "large", read_mode));
    w = M::Open(root / "large", read_mode, 1048576, 1);
    assert(w && w->data()[0] == 'Z');
    w.reset();
    fs::remove_all(root);
    std::cout << "ReXGlue read-only window tests passed\n";
}
