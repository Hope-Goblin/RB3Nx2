# Band animation and highway timing

Review of [SantiBros/Pepperland-NX 1.1.0](https://github.com/SantiBros/Pepperland-NX/blob/3e0b78681bea1f2990c8e22401ff5f662633b5c8/README.md) at revision `3e0b78681bea1f2990c8e22401ff5f662633b5c8`. This is a Switch port of The Beatles: Rock Band. The comparison below is based on the downloaded source. No Pepperland code, game addresses or assets were imported.

## What the Switch 2 log showed

The 0.18.0 run averaged 37.5 fresh highway updates and 18.7 band draws per second. The previous run averaged 37.5 and 16.1 respectively. The two sessions covered different lengths of play, so these observations cannot isolate individual changes. At 1280×720 the previous and latest median window p95 highway gaps were 54.0 and 53.4 ms. The longest gaps were 89.1 and 85.4 ms. Each window spans 60 swaps. Repeated scanouts count toward the wait for another fresh frame.

The roughly two-to-one ratio has an explanation in the game. TU5 normally alternates a world draw and a post-processing tick in an active 30 Hz scene. Our Vulkan path can draw the track over the last complete venue on both ticks. The band can therefore look choppy while the notes move at twice its rate. Preparing shaders earlier cannot change this ratio.

## What we changed in 0.19.0

[Pepperland's world scheduler](https://github.com/SantiBros/Pepperland-NX/blob/3e0b78681bea1f2990c8e22401ff5f662633b5c8/src/tbrb_world_rate.cpp) requests a full update on every eligible tick. Its [adaptive fallback](https://github.com/SantiBros/Pepperland-NX/blob/3e0b78681bea1f2990c8e22401ff5f662633b5c8/src/world_rate_adaptive.h) is optional and disabled by default in this snapshot. Rock Band 3 uses different functions and offsets. Our independent implementation in [scene.cpp](../guest/scene.cpp) calls TU5 first to maintain the original counter. It can then promote a pair of ordinary world and post ticks to full updates. Both polling the band and drawing it matter. Merely displaying the previous pose twice would add no motion.

The Windows forced-rate experiment produced 434 additional venue draws and no audio drains over 60.8 seconds of advancing play. The highway and band each averaged 13.8 updates/s. An earlier desktop sample with 0.18.0 averaged 17.3 and 8.6 respectively. The forced run also includes other code changes. These are diagnostics on the Windows runner with a silent sink, not estimates of Switch 2 performance.

[StageRate](../guest/stage_rate.h) starts at the original cadence. It needs 48 fresh intervals averaging at most 24 ms, a world average at most 26 ms and at most one gap above 34 ms. Once enabled it checks the new rate in 16-frame windows. It backs off on repeated late frames or a regression relative to the recent average, then waits 12 seconds of active samples before trying again. The controller does not change resolution, audio speed or the chart. It suspends during pauses, loading, seeks and nonstandard scene commands. The diagnostic override exists only in the Windows runner.

The rest of this pass reduces work per update. Vulkan can read the world and HUD from adjacent ranges of the same draw list. The mesh reader avoids repeated conversions. Five fingerprinted TU5 sites can omit device-only operations for recognized live draws. Unrecognized functions retain their original code. Native audio code checks results against the guest before using its codebook fast paths and falls back on unsupported inputs.

## Other findings

| Area | Decision for this port |
| --- | --- |
| [Shader warmup](https://github.com/SantiBros/Pepperland-NX/blob/3e0b78681bea1f2990c8e22401ff5f662633b5c8/src/native/native_pipeline_prewarm.h) | Pepperland learns shader combinations across sessions. We already build five blend modes × four depth modes at startup. Add persistence if we introduce runtime shader translation or observe first-use compilation. |
| [GPU submission](https://github.com/SantiBros/Pepperland-NX/blob/3e0b78681bea1f2990c8e22401ff5f662633b5c8/src/native/native_present_ring.h) | Its presenter waits when a slot is reused. Our latest Switch recording showed under 1 ms of mean CPU submission and fence time combined. This excludes overlapping GPU time. Measure long waits before adding another frame of buffering and possible input latency. |
| [CPU and audio scheduling](https://github.com/SantiBros/Pepperland-NX/blob/3e0b78681bea1f2990c8e22401ff5f662633b5c8/src/tbrb_perf.cpp) | Pepperland separates audio and game threads. Our guest workers cooperate on the owner thread, so copying its core masks would not have the same effect. Measure audio refill deadlines and frame gaps together before moving work. |
| [Audio refill](https://github.com/SantiBros/Pepperland-NX/blob/3e0b78681bea1f2990c8e22401ff5f662633b5c8/src/tbrb_audio_threads.cpp) | Check whether refills track the 256-sample mix cadence, especially during loading. A faster decoder alone cannot recover a missed refill. |
| [Register allocation (done in 0.23.0)](https://github.com/SantiBros/Pepperland-NX/blob/3e0b78681bea1f2990c8e22401ff5f662633b5c8/config/tbrb_manifest.toml) | Pepperland localizes PPC status registers during translation. Our port already localizes selected non-yielding routines. Expand only for verified call trees that preserve guest state across callbacks. |
| [Controls](https://github.com/SantiBros/Pepperland-NX/blob/3e0b78681bea1f2990c8e22401ff5f662633b5c8/src/tbrb_strum.h) | Pepperland offers chart-aware assisted strumming. RB3 Deluxe already supplies Gamepad mode. This build keeps its note timing and scoring intact. |
| [Frame cap](https://github.com/SantiBros/Pepperland-NX/blob/3e0b78681bea1f2990c8e22401ff5f662633b5c8/src/frame_cap.h) | A frame cap can reduce jitter when there is spare time. A 30 Hz cap here would discard highway updates in the measured 37.5 Hz sections. No cap or resolution change was made. |

## Second review, 0.23.0

The repository still carries version 1.1.0. This pass compared where each port spends its time, using our 0.22.0 console log and the Pepperland source.

**GPU utilization.** Our GPU is not the limit. Packing and submitting takes under 1 ms and the fence wait about 0.15 ms of a 26 ms fresh frame. Pepperland reports the same situation, its main game thread sets the pace. Its extra GPU modes, core-3 layout and power profiles are specific to the original Switch. Raising GPU load here would not raise the frame rate.

**CPU overhead.** This was the largest thing we had overlooked. Pepperland's translation keeps `ctr`, `xer` and the condition registers local (`ctr_as_local`, `xer_as_local`, `cr_as_local`) and compiles generated code at `-O2` without the vectorizers. We used `-O1` and wrote each flag back to memory. Its options trust the calling convention. Ours are applied per function after a liveness proof over all 76,653 functions and also cover r0, r11, r12 and the volatile floating point registers.

| Generated file | 0.22.0 ARM instructions | 0.23.0 |
| --- | ---: | ---: |
| `band3_recomp.113` | 99,018 | 60,420 |
| `band3_recomp.31` | 100,463 | 79,728 |

These are static counts, not a speed measurement.

**Checking guest memory for changes.** Also overlooked. Our capture compared 7 to 17 MiB of texture bytes per frame on the game thread. Pepperland's [change detector](https://github.com/SantiBros/Pepperland-NX/blob/main/src/native/native_hash.h) samples a range after 8 identical checks and hashes it in full one frame in 16. Its comments report that full hashing once took half of the renderer's CPU time. Our version, written independently in [draw_rect.cpp](../guest/draw_rect.cpp), uses the same thresholds with 32 moving samples instead of 8 fixed ones, and applies only to block-compressed textures. Pepperland's notes describe in-place video as the case where sampling misses small changes. Our movie planes and uncompressed textures therefore keep the exact comparison.

**Frame pacing.** Pepperland's adaptive window drops the 3 longest of 30 gaps, ignores the first 25 seconds of a song and retries after 45, 90 and 180 seconds. We adopted the ideas in a smaller form, one dropped gap in 48 and 12, 24, 48 second retries, because our policy already checks audio drains and highway lock. Its note that venue film advances per processed frame applies to that game only. Our venue uses the title's clock.

**Not adopted.** A present ring of three output slots adds input latency and our submissions do not wait. Moving audio to its own core remained the most promising large change.

**Done in 0.24.0.** The audio, movie and archive workers now run on other cores. The console log of 0.23.0 and a stack profile of the desktop runner showed the game thread standing still for 9 to 12 ms of a 20 ms song frame while they worked. The kernel services they use were locked for it: events, multiple waits, critical sections, thread objects and the page map. See [workers.cpp](../guest/workers.cpp).

## How to evaluate on hardware

Use the same song, difficulty, venue and graphics mode, ideally with the same power configuration. Run `python -B switch2/tests/menu_trace.py previous.log current.log`. Check advancing song time and queue drains before comparing the fresh highway and venue rates. Compare the median window p95 and worst gap. Check `extra worlds` for additional venue draws and `venue backoffs` for rejected trials. Zero extra worlds can mean a busy scene never qualified. Work counters are cumulative and do not measure frame rate.

**0.25.0.** The largest remaining cost was in the title, not in either renderer: shadow map and motion blur passes whose textures this renderer never samples. They are skipped while the live renderer owns the picture. The desktop CPU profile now also takes the console's live path. Earlier runs without a GPU stayed on the software path and overstated the bone work.
