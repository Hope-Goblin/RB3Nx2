// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"
#include <filesystem>

namespace band3::nx2::image {
inline constexpr uint32_t kGuestHeader = 0x70040000;
inline constexpr uint32_t kModuleVariable = 0x70050000;
inline constexpr uint32_t kHardwareInfo = kModuleVariable + 0x80;
inline constexpr uint32_t kTimeStampBundle = kModuleVariable + 0xa0;
inline constexpr uint32_t kKernelVersion = kModuleVariable + 0xc0;
inline constexpr uint32_t kModuleEntry = kModuleVariable + 0x100;
inline constexpr uint32_t kEventObjectType = kModuleVariable + 0x200;
inline constexpr uint32_t kThreadObjectType = kModuleVariable + 0x220;
inline constexpr uint32_t kDebugMonitorSlot = kModuleVariable + 0x240;
inline constexpr uint32_t kDebugMonitorImport = 0x82000778;
inline constexpr uint32_t kCertMonitorSlot = kModuleVariable + 0x244;
inline constexpr uint32_t kCertMonitorImport = 0x820007c8;
inline constexpr uint32_t kCommandLine = kModuleVariable + 0x400;
inline constexpr uint32_t kCommandLineBytes = 1024;
// Four 32-byte-aligned records in a reserved physical page below the
// guest allocator's 16 MiB lower bound. The two device slots are writable.
inline constexpr uint32_t kDisplayPage = 0xa0ff0000;
inline constexpr uint32_t kVdGlobalDevice = kDisplayPage;
inline constexpr uint32_t kVdGlobalXamDevice = kDisplayPage + 0x20;
inline constexpr uint32_t kVdGpuClockInMHz = kDisplayPage + 0x40;
inline constexpr uint32_t kVdHSIOCalibrationLock = kDisplayPage + 0x60;
inline constexpr uint32_t kHardwareImport = 0x8200064c;
inline constexpr uint32_t kTimeStampImport = 0x82000670;
inline constexpr uint32_t kKernelVersionImport = 0x820006a0;
inline constexpr uint32_t kEventTypeImport = 0x820006c0;
inline constexpr uint32_t kExecutableImport = 0x8200071c;
inline constexpr uint32_t kCommandLineImport = 0x82000738;
inline constexpr uint32_t kThreadTypeImport = 0x82000784;
inline constexpr uint32_t kVdDeviceImport = 0x820007bc;
inline constexpr uint32_t kVdXamDeviceImport = 0x820007c0;
inline constexpr uint32_t kVdClockImport = 0x82000830;
inline constexpr uint32_t kVdCalibrationImport = 0x82000840;

// Single image, external lifecycle lock. Bind after Stage and before guest
// threads start. Unbind after stopping them and before releasing the arena.
bool BindMetadata(guestmem::Arena& arena,const std::filesystem::path& file) noexcept;
void UnbindMetadata() noexcept;
} // namespace band3::nx2::image
