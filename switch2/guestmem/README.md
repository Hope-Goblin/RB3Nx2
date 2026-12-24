# Switch 2 guest memory

The arena follows ReXGlue 0.10.1’s four KiB alias layout and the Switch 2 fork’s approach of folding aliases into one heap allocation. The ordinary low and first image addresses remain at their original offsets. This lets the dispatch table follow the executable image. The physical view, GPU writeback and image mirrors share their backing data. Four KiB physical addresses in the E range include a one-page bias.

## Startup and shutdown

1. Construct an `Arena` and call `Reserve()` only when preparing the guest. This has no effect at launcher startup. On target it requires a contiguous 2.75 GiB plus 64 KiB allocation in the application heap. Check the return value. The arena cannot run on a loader with too little space.
2. Call `Commit(address, length)` for each required startup range. This initializes newly committed pages to zero. Use `Translate(address, length)` to obtain the checked pointer for each load. Both methods fail on empty, wrapped, null-page, out-of-range or discontinuous requests. Commit and initialize the CRT heap, image, dispatch table, stacks, TLS and system allocations before binding.
3. Call `band3::nx2::guestmem::Bind(arena)` with the arena still alive. A scan of committed pages preserves the existing layout. Only one guest can be bound. Use the memory imports for subsequent guest allocations and serialize any other mapping changes.
4. Supply `arena.Base()` to generated objects compiled with `guestmem/fold.h` following `band3_pch.h`. Recompile all guest objects after changing the address model. Except for the generated direct loads and stores, prefer checked translations at host boundaries.
5. Stop all threads using the guest, call `Unbind()`, release other startup mappings, then call `Reset()` or destroy the arena.

## Allocators

The 4 KiB virtual allocator uses `0x00010000..0x3fffffff`. The 64 KiB allocator uses `0x60000000..0x6fffffff`. The CRT owns the intervening 512 MiB. The upper virtual range is reserved for system memory, TLS and stacks. The physical allocator uses offsets `0x01000000..0x1fcfffff` with 4 KiB, 64 KiB and 16 MiB views. Each allocation is recorded once in canonical space. The first 16 MiB and the upper physical guard remain excluded.

The service implements the 12 virtual memory, physical memory, statistics and tagged-pool imports listed in [exports.cpp](exports.cpp). Its ABI follows the ReXGlue [BSD-licensed SDK](../vendor/rexglue/LICENSE). It uses an independent region map and the arena page bitmap. The allocator records access flags for queries. The console heap has no per-page protection and decommit does not return individual pages to the OS. It invalidates their translation and recommit zeroes them. Direct translated loads require valid guest addresses and previously committed pages. The GPU backend handles explicit MMIO calls. There is no hardware page protection. Statistics describe this implementation’s current page counts.

## Verification

From the source root run

```sh
python switch2/guestmem/tests/run.py --cxx CLANGXX_EXE --sdk REXGLUE_0_10_1_ROOT --out build/memory --devkitpro DEVKITPRO_DIR
```

Use LLVM-MinGW on Windows. The test uses the actual PPCContext ABI and synthetic data. Windows reserves the full address range and commits pages on demand. The optional devkitPro argument cross-links an ARM64 memory smoke executable. The guest build compiles the exports separately using the SDK overlay. Neither step exercises console hardware.
