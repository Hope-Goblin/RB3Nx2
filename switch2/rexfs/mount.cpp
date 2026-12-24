// SPDX-License-Identifier: GPL-2.0-only
#include "mount.h"

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <string>
#include <system_error>

// ReXGlue v0.10.1, BSD-3-Clause. Compile the SDK read/write permission
// checks and status mapping as part of this translation unit.
#include "rex/filesystem/devices/host_path_file.inc"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace band3::nx2::rexfs {
namespace {
namespace fs = std::filesystem;
namespace sdk = rex::filesystem;
using View = std::string_view;
using FilePtr = std::unique_ptr<FILE, decltype(&std::fclose)>;

bool Plain(const fs::path& path, fs::file_type expected) {
#ifdef _WIN32
    // Junctions and other reparse points can also redirect a host lookup.
    const auto attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
#endif
    std::error_code ec;
#ifdef __SWITCH2__
    // FAT/exFAT has no links. Some devoptab backends provide stat only.
    if (path.native().starts_with("sdmc:/")) return fs::status(path, ec).type() == expected && !ec;
#endif
    return fs::symlink_status(path, ec).type() == expected && !ec;
}

bool RootOK(const fs::path& root) {
    if (root.empty() || root.native().find(fs::path::value_type{}) != fs::path::string_type::npos)
        return false;
#ifdef __SWITCH2__
    const auto& text = root.native();
    if (!text.starts_with("sdmc:/") || text.find(':', 5) != std::string::npos ||
        text.find('\\') != std::string::npos) return false;
#endif
    auto prefix = root.root_path();
    for (const auto& part : root.relative_path()) {
        if (part == "..") return false;
        prefix /= part;
#ifdef __SWITCH2__
        if (prefix == "sdmc:") continue;  // devoptab device, not a directory
#endif
        if (!Plain(prefix, fs::file_type::directory)) return false;
    }
    return Plain(root, fs::file_type::directory);
}

bool ValidPart(View part) {
    if (part.empty() || part.size() > 255 || part.ends_with('.') || part.ends_with(' ')) return false;
    for (unsigned char c : part)
        if (c < 32 || c == 127 || View(":*?\"<>|").find(c) != View::npos) return false;
#ifdef _WIN32
    // Device aliases, including those with a file extension, are not files.
    std::string base(part.substr(0, part.find('.')));
    for (char& c : base) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" ||
        (base.size() == 4 && (base.starts_with("COM") || base.starts_with("LPT")) &&
         base[3] >= '0' && base[3] <= '9')) return false;
#endif
    return true;
}

bool Resolve(fs::path& path, View name) {
    constexpr View separators = "/\\";
    if (name.empty() || name.size() > 1024) return false;
    if (name.size() > 5 && name.substr(0, 5).find(':') == 4) {
        for (size_t i = 0; i < 4; ++i)
            if (name[i] != "game"[i] && name[i] != "GAME"[i]) return false;
        if (separators.find(name[5]) == View::npos) return false;
        name.remove_prefix(6);
    }
    if (!RootOK(path)) return false;
    for (size_t depth = 0; depth < 32; ++depth) {
        const size_t slash = name.find_first_of(separators);
        const auto part = name.substr(0, slash);
        if (!ValidPart(part)) return false;
#ifdef _WIN32
        std::wstring wide(part.size(), L'\0');
        const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, part.data(),
                                          int(part.size()), wide.data(), int(wide.size()));
        if (!n) return false;
        wide.resize(size_t(n));
        path /= wide;
#else
        path /= part;
#endif
        if (slash == View::npos) return Plain(path, fs::file_type::regular);
        if (!Plain(path, fs::file_type::directory)) return false;
        name.remove_prefix(slash + 1);
    }
    return false;
}

bool Seek(FILE* file, int64_t offset, int origin) {
#ifdef _WIN32
    return _fseeki64(file, offset, origin) == 0;
#else
    static_assert(sizeof(off_t) >= 8, "SD streams need 64-bit file offsets");
    return fseeko(file, offset, origin) == 0;
#endif
}

// devoptab offers seek/read on FILE streams. No requests for writable file
// descriptors are issued, even if access flags in a caller change.
class SdHandle final : public sdk::FileHandle {
public:
    SdHandle(const fs::path& path, FilePtr fp) : FileHandle(path), fp_(std::move(fp)) {}
    bool Read(size_t offset, void* dst, size_t bytes, size_t* got) override {
        if (!got) return false;
        *got = 0;
        if (!bytes) return true;
        if (!dst || offset > INT64_MAX) return false;
        std::clearerr(fp_.get());
        // A stream owns its FILE exclusively. Retain stdio read-ahead for
        // consecutive archive blocks. Never assume the cursor after errors.
        const bool sequential = offset == next_;
        next_ = SIZE_MAX;
        if (!sequential && !Seek(fp_.get(), int64_t(offset), SEEK_SET)) return false;
        const auto count = std::fread(dst, 1, bytes, fp_.get());
        if (std::ferror(fp_.get())) return false;
        if (count == bytes && count <= SIZE_MAX - offset) next_ = offset + count;
        *got = count;
        return true;
    }
    bool Write(size_t, const void*, size_t, size_t* written) override {
        if (written) *written = 0;
        return false;
    }
    bool SetLength(size_t) override { return false; }
    void Flush() override {}
private:
    FilePtr fp_;
    size_t next_ = SIZE_MAX;
};
}  // namespace

Stream::Stream(std::unique_ptr<sdk::File> file, size_t length)
    : file_(std::move(file)), length_(length) {}
Stream::~Stream() = default;

bool Stream::Read(size_t offset, void* dst, size_t bytes, size_t* got) {
    if (!got) return false;
    *got = 0;
    if (!bytes) return true;
    if (!dst || offset > INT64_MAX) return false;
    if (offset >= length_) return true;
    const auto count = std::min(bytes, length_ - offset);
    return file_->ReadSync({static_cast<uint8_t*>(dst), count}, offset, got) == 0;
}

std::unique_ptr<Stream> Mount::Open(View name) const {
    fs::path path(root_);
    if (!Resolve(path, name)) return {};
#ifdef _WIN32
    FilePtr fp(_wfopen(path.c_str(), L"rb"), std::fclose);
#else
    FilePtr fp(std::fopen(path.c_str(), "rb"), std::fclose);
#endif
    if (!fp || !Seek(fp.get(), 0, SEEK_END)) return {};
#ifdef _WIN32
    const auto length = _ftelli64(fp.get());
#else
    const auto length = ftello(fp.get());
#endif
    if (length < 0) return {};
    auto file = std::make_unique<sdk::HostPathFile>(sdk::FileAccess::kFileReadData, nullptr,
                                                   std::make_unique<SdHandle>(path, std::move(fp)));
    return std::unique_ptr<Stream>(new Stream(std::move(file), size_t(length)));
}

bool Mount::Readable(View name) const {
    auto stream = Open(name);
    uint8_t byte{};
    size_t got = 0;
    return stream && stream->Read(0, &byte, 1, &got) && got == 1;
}
}  // namespace band3::nx2::rexfs
