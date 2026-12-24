/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <filesystem>
#include <memory>
#include <string_view>

#include <rex/platform.h>

namespace rex::memory {

class MappedMemory {
 public:
  enum class Mode {
    kRead,
    kReadWrite,
  };

  static std::unique_ptr<MappedMemory> Open(const std::filesystem::path& path, Mode mode,
                                            size_t offset = 0, size_t length = 0);
#if REX_PLATFORM_ANDROID
  static std::unique_ptr<MappedMemory> OpenForAndroidContentUri(const std::string_view uri,
                                                                Mode mode, size_t offset = 0,
                                                                size_t length = 0);
#endif  // REX_PLATFORM_ANDROID

  MappedMemory() : data_(nullptr), size_(0) {}
  MappedMemory(void* data, size_t size) : data_(data), size_(size) {}
  MappedMemory(const MappedMemory& mapped_memory) = delete;
  MappedMemory& operator=(const MappedMemory& mapped_memory) = delete;
  MappedMemory(MappedMemory&& mapped_memory) = delete;
  MappedMemory& operator=(MappedMemory&& mapped_memory) = delete;
  virtual ~MappedMemory() = default;

  // The mapping is still backed by the object the slice was created from, a
  // slice is not owning.
#ifdef BAND3_NX2_SDK
  // Staged SD windows invalidate borrowed views on close and successful
  // remap. A child never prolongs the lifetime of its parent's buffer.
  std::unique_ptr<MappedMemory> Slice(size_t offset, size_t length) {
    if (!data() || offset > size() || length > size() - offset) return {};
    auto child = std::make_unique<MappedMemory>(data() + offset, length);
    if (!borrowed_ && !generation_) generation_ = std::make_shared<char>();
    child->borrowed_ = true;
    child->parent_ = borrowed_ ? parent_ : std::weak_ptr<char>(generation_);
    return child;
  }
  uint8_t* data() const {
    return borrowed_ && parent_.expired() ? nullptr : static_cast<uint8_t*>(data_);
  }
  size_t size() const { return data() ? size_ : 0; }
  virtual void Close(uint64_t = 0) {
    generation_.reset();
    data_ = nullptr;
    size_ = 0;
  }
#else
  std::unique_ptr<MappedMemory> Slice(size_t offset, size_t length) {
    // NX2 read-only windows invalidate their slices on Remap or Close.
    if (!data_ || offset > size_ || length > size_ - offset) return {};
    return std::unique_ptr<MappedMemory>(new MappedMemory(data() + offset, length));
  }

  uint8_t* data() const { return reinterpret_cast<uint8_t*>(data_); }
  size_t size() const { return size_; }

  // Close, and optionally truncate file to size
  virtual void Close(uint64_t truncate_size = 0) { (void)truncate_size; }
#endif
  virtual void Flush() {}

  // Changes the offset inside the file. This will update data() and size()!
  virtual bool Remap(size_t offset, size_t length) {
    (void)offset;
    (void)length;
    return false;
  }

 protected:
  void* data_;
  size_t size_;
#ifdef BAND3_NX2_SDK
  std::shared_ptr<char> generation_;
  std::weak_ptr<char> parent_;
  bool borrowed_ = false;
#endif
};

class ChunkedMappedMemoryWriter {
 public:
  virtual ~ChunkedMappedMemoryWriter() = default;

  static std::unique_ptr<ChunkedMappedMemoryWriter> Open(const std::filesystem::path& path,
                                                         size_t chunk_size,
                                                         bool low_address_space = false);

  virtual uint8_t* Allocate(size_t length) = 0;
  virtual void Flush() = 0;
  virtual void FlushNew() = 0;

 protected:
  ChunkedMappedMemoryWriter(const std::filesystem::path& path, size_t chunk_size,
                            bool low_address_space)
      : path_(path), chunk_size_(chunk_size), low_address_space_(low_address_space) {}

  std::filesystem::path path_;
  size_t chunk_size_;
  bool low_address_space_;
};

}  // namespace rex::memory
