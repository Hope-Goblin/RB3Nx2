# Library scan worker

The launcher can start a metadata scan with `LibraryWorker::Start` and consume a completed result with `Poll` on the UI thread. The worker keeps only the most recent pending folder. A request arriving during an earlier scan discards the older result. The scanner finishes its current bounded pass before picking up the new request. Destruction wakes the worker and joins it, so an SD read already in progress can delay exit.

On Switch 2, libounce owns the worker's 512 KiB stack. The thread runs at priority 0x30 on the default process core. The host tests use a standard C++ thread. Both use ReXGlue's auto-reset Fence for wakeups. The mutex guards the pending request and completed result. It is released during filesystem I/O. A thread creation failure or scanner exception sets `Failed()` and leaves the caller's previous result intact.

`ScanArena` adapts ReXGlue's arena allocator to a C++ polymorphic memory resource for transient directory records. It uses 64 KiB chunks and falls back to the standard heap for exceptional sizes or alignment. Destroy all containers using the resource before destroying the arena. The public `Library` result owns its strings independently.

## Testing

From the repository root, run `python switch2/rexthread/tests/run.py --cc clang++ --out build/worker` with a C++23 host compiler. The first test controls the timing of synthetic scan requests. The second runs the real metadata scanner against a temporary directory. Neither measures hardware latency or verifies boot on a console.

## Source and license

The ReXGlue 0.10.1 sources retain their original notices. See [the SDK license](../vendor/rexglue/LICENSE).

- `arena.cpp` and `arena.h` come from `src/core/arena.cpp` and `include/rex/memory/arena.h`. Local includes were adjusted, and failed chunk allocations throw before use.
- `literals.h` comes from `include/rex/literals.h` with the standard size definitions included.
- `fence.h` contains the Fence class from `include/rex/thread.h` and only its required includes. The class implementation is unchanged.

The adapter, worker and tests use the project's GPL-2.0-only license.
