# Fixed-base image staging

This loader reads the owner's unencrypted, basic-compression Xbox 360 XEX2 file using the read-only SD mount. It accepts the Rock Band 3 Title Update 5 layout used by the local Deluxe build. Other formats, encrypted input, changed code ranges and missing or inconsistent sections fail closed. It never executes the file or installs guest imports.

`Inspect(file)` validates the title, timestamp, layout, compressed block extents, pages, PowerPC PE header and sections. It reads the XEX header and the first 1024 bytes of the PE image. It does not verify file authenticity or determine whether a mod has compatible behavior.

`Stage(file, destination)` repeats those checks on one open file handle, reconstructs each stored range and zero-filled region into temporary storage, and copies the completed image only on success. The destination starts at guest address `0x82000000`. It must already be writable and hold at least `0xEF0000` bytes. A successful load writes exactly that size. A failed load preserves the destination. Staging uses one extra image-sized buffer in addition to the destination. Do not change the source file while it is being read.

The staged PE uses the XEX layout directly. The loader ignores a trailing discardable relocation section extending outside that layout. It retains the XEX page types and treats the original writable PE import section as read-only after binding. The caller remains responsible for guest memory protection, import binding, stack and thread initialization, and transferring control to a linked function.

Use a full SD path under `sdmc:/` on Switch 2. The host test uses fresh synthetic fixtures. The optional final argument checks the local Deluxe file without copying its contents to disk. From the project root, run

```sh
python switch2/image/tests/run.py --cxx CLANGXX_EXE --devkitpro DEVKITPRO_DIR --out build/image --xex LOCAL_DEFAULT_XEX
```

The optional ARM64 check compiles the loader object only. Host tests cannot establish hardware behavior.

## Main module metadata

The game-only `metadata.cpp` uses the full SDK's PowerPC context declarations. Call `BindMetadata(arena, path)` after staging the image and before starting any guest threads. It checks the XEX import owner, record address and variable ordinal before binding the executable module handle and `XboxHardwareInfo` in guest RAM. The hardware descriptor follows ReXGlue 0.10.1 and reports six guest hardware threads and flags `0x20`. The original file stays read-only. The binding owns the pages beginning at `0x70040000` for the header and `0x70050000` for the module variable, hardware descriptor and loader entry. These pages must be free at bind time. Stop all guest threads and call `UnbindMetadata()` before resetting or destroying the arena.

`KeTimeStampBundle` uses the same module page. Its 24-byte record contains guest uptime in milliseconds at offset 16. The port updates that word using the ReXGlue clock and recurring timer queue. Unbinding waits for the callback to stop before releasing the page. Keep guest execution stopped until all bindings succeed. A failure to start the timer causes the metadata bind to fail.

That page also contains the SDK's kernel version, its writable 1 KiB command line initialized to `"default.xex"` including quotes, and the pool-tagged event and thread type descriptors. These descriptors identify the guest object types. Creation and lookup of handles require separate services.

The four video globals use a dedicated physical page at `0xa0ff0000`, below the guest physical allocator's 16 MiB lower bound. Bind metadata before binding the allocator so it records that page as occupied. The two writable device slots start null. The guest GPU clock reports 500 MHz. The calibration lock uses the static critical section layout with a spin count of 10,000. Binding fails if any alias of the page is already committed. Access the slots via `Arena::Translate` because physical addresses are folded.

To run the additional Windows ABI test, replace the tool and path names below with absolute paths. The SDK directory is the complete ReXGlue v0.10.1 release folder. Use LLVM-MinGW on a 64-bit Windows system where the arena reserves its virtual range without committing all pages. This test uses the port's clock core with a Windows time source and exercises timer teardown and rebind.

```sh
CLANGXX_EXE -std=c++23 -O1 -mssse3 -Iswitch2 -Iswitch2/vendor/rexglue/include -I SDK_DIR/include -DBAND3_NX2_SDK -DBAND3_NX2_HOST switch2/image/metadata.cpp switch2/image/tests/metadata_test.cpp switch2/image/xex.cpp switch2/rexfs/mount.cpp switch2/guestmem/arena.cpp switch2/tests/boot_clock.cpp switch2/vendor/rexglue/src/core/clock.cpp switch2/rextimer/timer_queue_switch2.cpp switch2/guest/sync.cpp -o build/image/check_metadata.exe
build/image/check_metadata.exe LOCAL_DEFAULT_XEX
```
