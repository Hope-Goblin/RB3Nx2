// SPDX-License-Identifier: GPL-2.0-only
// ReXGlue v0.10.1 MappedMemory on devoptab. This is a private read buffer,
// not an OS mapping. No operation writes the file, even if data() is edited.
#include <rex/memory/mapped_memory.h>
#include "mount.h"
#include <new>

#ifndef BAND3_NX2_SDK
#error "The staged-window implementation requires the NX2 SDK header adaptations"
#endif

namespace rex::memory {
namespace {
using band3::nx2::rexfs::Mount;
using band3::nx2::rexfs::Stream;
constexpr size_t kMaxBytes = 1024 * 1024;

class SdWindow final : public MappedMemory {
 public:
  explicit SdWindow(std::unique_ptr<Stream> stream) : stream_(std::move(stream)) {}
  bool Remap(size_t offset, size_t length) override {
    if (!stream_ || offset >= stream_->size()) return false;
    const auto available = stream_->size() - offset;
    if (!length) length = available;
    if (length > available || length > kMaxBytes) return false;
    std::unique_ptr<uint8_t[]> next(new (std::nothrow) uint8_t[length]);
    size_t got = 0;
    if (!next || !stream_->Read(offset, next.get(), length, &got) || got != length)
      return false;  // Leave the previous window and its views usable.
    generation_.reset();
    bytes_ = std::move(next);
    data_ = bytes_.get();
    size_ = length;
    return true;
  }
  void Close(uint64_t = 0) override {
    MappedMemory::Close();
    bytes_.reset();
    stream_.reset();
  }
 private:
  std::unique_ptr<Stream> stream_;
  std::unique_ptr<uint8_t[]> bytes_;
};
}  // namespace

std::unique_ptr<MappedMemory> MappedMemory::Open(const std::filesystem::path& path,
                                                Mode mode, size_t offset, size_t length) {
  // SDK Open expects a host path, not a guest name. The host chooses the
  // parent directory. Mount validates the entire chain and the leaf.
  if (mode != Mode::kRead || !path.has_filename() || length > kMaxBytes) return {};
  const auto name = path.filename().u8string();
  if (name.find(u8'\\') != name.npos || name.find(u8':') != name.npos) return {};
  const Mount directory(path.has_parent_path() ? path.parent_path() : std::filesystem::path("."));
  auto stream = directory.Open(std::string_view(reinterpret_cast<const char*>(name.data()), name.size()));
  if (!stream) return {};
  auto window = std::make_unique<SdWindow>(std::move(stream));
  if (!window->Remap(offset, length)) return {};
  return window;
}

std::unique_ptr<ChunkedMappedMemoryWriter> ChunkedMappedMemoryWriter::Open(
    const std::filesystem::path&, size_t, bool) { return {}; }
}  // namespace rex::memory
