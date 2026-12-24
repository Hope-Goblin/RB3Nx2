# ReXGlue read-only SD mount

The launcher opens regular files under the selected directory. It accepts relative paths and paths beginning with `game:/`. The SD handle uses 64-bit offsets and supports short reads at EOF. Separate streams have independent positions. A stream has a single caller at a time.

The mount rejects absolute paths, device redirects, empty or parent components, and links. The host also rejects Windows reparse points. The directory tree must remain stable during resolution and open. This is a local file reader for an SD card, with no process-wide drive registration or guest kernel.

## Read-only windows

The SDK's `MappedMemory::Open` accepts a trusted host path such as the launcher's configuration path. It reads a private buffer through the mount. There is no OS mapping or writeback. Use `Mount::Open` with a fixed root for untrusted relative names. Switch 2 accepts only paths on `sdmc:/`.

The maximum window is 1 MiB. Zero length requests all remaining bytes. Empty files, short reads, write mode, and out-of-range windows fail. A failed remap preserves the prior window. After a successful remap, close or destruction, previously borrowed slices report null data and zero size. Do not retain raw data pointers across those operations. Remapping temporarily needs room for both buffers.

The host runner in `switch2/tools/test_host.py` builds both tests. The window test links `mapped_memory.cpp` and `mount.cpp` against the adapted ReXGlue v0.10.1 `memory/mapped_memory.h` in the vendor include tree.

## SDK source

The files under `rex/` come from ReXGlue SDK v0.10.1 under the [BSD license](../vendor/rexglue/LICENSE).

- `include/rex/filesystem.h` omits the unrelated string utility dependency in the standalone build.
- `include/rex/filesystem/file.h` is unchanged.
- `include/rex/filesystem/devices/host_path_file.h` and `src/filesystem/devices/host_path_file.cpp` use local include paths and accept a base Entry pointer. The mount passes a null entry because it owns no guest VFS tree. The implementation is included as `host_path_file.inc` from the mount translation unit. Access rights and synchronous read dispatch are the upstream implementation.

The platform handle opens only in binary read mode. Build `switch2/rexfs/mount.cpp` with C++23, `-DBAND3_NX2_SDK -Iswitch2 -Iswitch2/vendor/rexglue/include` and the usual platform flags. The host test links that file with `switch2/rexfs/tests/mount_test.cpp`. It uses synthetic files in the scratch directory passed as its first argument.
