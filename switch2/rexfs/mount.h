// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string_view>
#include <utility>

namespace rex::filesystem { class File; }

namespace band3::nx2::rexfs {

// One independent cursor per stream. Callers on different threads should
// open independent streams. The file size is captured when opened.
class Stream final {
public:
    ~Stream();
    size_t size() const { return length_; }
    // Like ReXGlue's POSIX FileHandle, a short read at EOF succeeds. Use
    // *got to detect that case. No data is read for an empty request.
    bool Read(size_t offset, void* dst, size_t bytes, size_t* got);

private:
    friend class Mount;
    Stream(std::unique_ptr<rex::filesystem::File> file, size_t length);
    std::unique_ptr<rex::filesystem::File> file_;
    size_t length_;
};

// A read-only view rooted at the selected directory. No process-wide
// registration or working-directory changes. Keep the tree stable while
// opening files. The target uses an SD filesystem without symlinks.
class Mount final {
public:
    explicit Mount(std::filesystem::path root) : root_(std::move(root)) {}
    // Relative paths or game:/name. Both slash styles are recognized.
    std::unique_ptr<Stream> Open(std::string_view path) const;
    bool Readable(std::string_view path) const;

private:
    std::filesystem::path root_;
};

}  // namespace band3::nx2::rexfs
