# How the Switch 2 port works

Notes from development, by topic. Counters in `code style` are lines or fields of `nx2-startup.log`. "Private" means built from the owner's game and never published.

## Note highway timing

Fast mode with Vulkan now targets one scrolling highway image per 60 Hz display interval. This is a target. Hardware pacing and input feel still need console testing. The band keeps its original animation updates and the scene stays at 1280x720.

The title captures its scrolling camera before the next song update. A long interval followed by a short one can therefore move notes too little, then too far. The renderer identifies the moving camera selections in TrackDir, checks two consecutive changes against the measured song speed and projects those draws from the calibrated presentation clock with one display interval of delay. The stationary fret cues can share the same camera ID, so only the verified draw ranges move. Calibration, audio, scoring and controller polling keep their game clocks.

While the guest works, a native worker can submit up to three more views, capped at 60 ms of total camera correction, from the same 3D geometry and clean venue. It updates the projected camera, including perspective, with no additional geometry uploads or console readback. Each new game frame cancels the timer before reusing the GPU resources. The worker skips late slots and backs off after a long submission wait. It polls the render fence and VI transfer queue for spare capacity before showing an extra view. Fresh game frames retain their ordinary presentation path. Intro camera moves, pauses, clock jumps, loading and unrecognized views use the regular path. The worker cannot predict hits, new geometry, venue changes or particle updates. A long stall can still produce a gap.

For a direct comparison, create an empty file named `native-track.flag` in `/rb3-game` and relaunch. Remove the flag to restore pacing. A reboot of the console is unnecessary. In the startup log, look for `Highway redraw worker active` and increasing redraws. The original live overlay and fresh gap fields still count game updates only. The new highway fields count paced submissions separately. They measure when submissions return, not the time at which a panel scans out a frame.

Run `python -B switch2/tests/menu_trace.py --start-ms 30000 --end-ms 120000 nx2-startup.log` to compare in-song intervals. For Windows, set `NX2_TEST_TRACK_CLOCK=1` to include camera and submission timing in the host trace, then run `python -B switch2/tests/highway_trace.py trace.log`. Set `NX2_TEST_NATIVE_TRACK=1` for the original camera path. The Windows runner reads back real game frames and submits intermediate views offscreen. For Deluxe Gamepad, enable both `NX2_TEST_TRACK_CLOCK=1` and `NX2_TEST_GUITAR_EVENTS=1` and run `python -B switch2/tests/gamepad_trace.py trace.log`. It compares each complete input with the actual fret, swing, highlight and release callbacks. Chart accuracy is separate. The tool excludes navigation, overlapping inputs, paused or incomplete intervals. The optional `NX2_TEST_COMPARE_REGULAR=1` cross-checks material constants against the original device writes. This diagnostic leaves the original setter active.

## Vulkan gameplay

The private game module starts Vulkan before the software framebuffer or guest memory allocation. A successful startup owns the VI display for the launcher, menus and game. With **Launcher frame rate** on, the launcher shows which one is active. Select **Fast** in Menu graphics for live stage rendering. Animated mode still uses the software scene compositor. The startup test checks a textured triangle and warms 20 blend and depth pipelines. The scene and contact shading programs ship as four embedded SPIR-V modules.

After the first complete song frame, Vulkan draws the live band, venue, highway, text and captured effects at 1280x720. The renderer reuses the clean venue across track updates. The guest can keep running while the GPU works. A fence protects each buffer before its next use. For ordinary gameplay the completed image transfers directly to the VI swapchain. Special gamma correction or status overlays may require CPU readback. CPU-drawn menus and movies share the same FIFO display. The graphics path still needs physical console testing.

Check `nx2-startup.log` for `Vulkan VI display acquired`, `Vulkan ready, GPU self-test passed` and finally increasing `Vulkan frames` during a song. The direct present count measures complete 720p frames sent through VI without CPU readback. The renderer logs GPU cache reuse, texture uploads and CPU time spent packing, submitting and waiting. These timings exclude asynchronous GPU work that overlaps the game. The launcher label alone cannot verify live gameplay acceleration.

On a recoverable failure the game records the error and attempts to reopen the software display. A hard driver fault can still require a restart. If the game hangs before the launcher appears, put an empty `cpu-only.flag` beside `slopband3.nro` before relaunching. Remove the flag to retry Vulkan. The graphics preference applies to the game, including menus, after leaving the launcher.

In the software fallback the renderer can split the foreground over two CPUs. It partitions the picture near row 279, since the highway widens close to the bottom. Both parts use identical projection, sample positions and draw order. The clean background is read-only and gamma is applied once after both parts finish. Very light panels, frames that change the background and unsupported formats use the ordinary renderer. If no additional core is available, the track can share the existing worker between venue updates. The game scheduler stays on the owner thread.

The capture code accounts for each new draw once, indexes the texture cache and keeps updating poses. In Fast mode one picture may use 96 MiB of textures and 64 MiB of geometry for the venue, 144 MiB together, and 128, 80 and 192 MiB for the panels and the highway. Animated mode keeps smaller limits that the two share. Fast mode keeps a 192 MiB decoded texture cache and 64 MiB of packed geometry on either renderer. It reduces repeated evictions of recently reused textures. A separate 16 MiB GPU buffer retains large immutable meshes. Animation transforms and bone palettes still update with each world pass. The GPU vertex stream carries full-precision normals through the bone transforms. It omits unused tangents. The rasterizer reuses projected vertices, tests several candidate triangles together and avoids redundant shading for transparent pixels that cannot change the output. The ARM build can reuse the stack address calculation for verified save and restore helpers. Selected non-yielding TU5 math, shader constant and Vorbis routines keep temporary PowerPC values in local registers. Unknown routines retain the generated implementation.

### Materials and effects

Fast Vulkan captures the active TU5 stage and menu material at the draw boundary. It evaluates ambient light, up to two point lights, six directional lighting samples, vertex occlusion, skin and hair response, specular highlights and rim light. Very bright performer highlights roll off before conversion to the display format. A depth pass adds local contact shading to the completed 3D scene where supported. The clean image is reused across HUD updates. The original shadow maps, projected light masks and all per-pixel material layers are not yet reproduced. The shadow request counter records an Xbox shader request, while contact passes count actual GPU work.

Moving perspective surfaces use bilinear filtering. The game supplies centered and origin texture transforms. Supported diffuse materials can mirror, clamp or fade into a transparent border without wrapping the opposite edge into view. Screen rectangles and text keep their original sampling path. To compare the lighting pass with the prior look, place an empty `unlit.flag` beside the private NRO and restart. Remove it to restore lighting.

The port also captures the game's back-buffer particles. Their texture transforms, emitter orientation, alpha cutoff, environment tint and premultiplied blend modes come from the title. Some soft-depth and stretched effects remain unsupported. The startup log reports fresh frame gaps in microseconds, parallel draws, track hit and miss notifications, particle draws, total quads and rejected captures. These notifications do not measure final score or hit accuracy. Particle totals include effects unrelated to playing a note. Use the same song and difficulty to compare builds. For frame pacing compare the 95th percentile within each 60-swap window and the longest gap. A repeated display counts as time until the next fresh frame.

The Windows runner has a silent audio sink. Physical controls, sound, frame pacing and effects still need hardware verification. Flicker, long pauses and hangs remain possible. Avoid testing if sensitive to flashing images.

For a host-only call profile, enable NX2_TEST_GAME_PROFILE. The binary trace contains relative program counters sampled every 2,048 translated calls during the stage. Counts indicate call frequency and do not measure elapsed time.

### CPU work

A song is limited by the game thread, which runs translated PowerPC code. ReXGlue keeps all Xbox registers in a structure in memory, so that every function finds them there. Three steps of [build_guest.py](../tools/build_guest.py) move them into ARM registers. Each one changes a private copy of the generated code and proves what it relies on, function by function.

1. [local_registers.py](../tools/local_registers.py) takes out flags, the counter, carry and scratch registers that nobody else reads, and folds structure offsets into the ARM loads and stores.
2. [frame_registers.py](../tools/frame_registers.py) solves which argument, result and saved registers each function and its callees need, over all 76,653 functions together. A function then works on its own copies. It writes an argument to the shared structure only if someone can still read it there, and keeps a saved register entirely to itself, without the save and restore on the guest stack. Calls through a pointer count as reading every argument. Set `NX2_SHARED_REGISTERS=1` during the build to leave this step out.
3. [hot_order.py](../tools/hot_order.py) and the linker place the functions of one picture next to each other. [hot_functions.txt](../tools/hot_functions.txt) holds their names, recorded with `NX2_TEST_ORDER=1` in the Windows runner.

[frame_registers_test.py](../tests/frame_registers_test.py) generates random programs in the form of the translated code, runs them with and without step 2 and compares results, memory and saved registers. [arm_compare.py](../tests/arm_compare.py) runs the functions of two private ARM builds in an emulator on the same random state and compares them. In the Windows runner, `NX2_TEST_FRAGMENTS` names the list `shared-registers.txt` of the build and reports any function on it that is reached through a pointer.

On ARM64, 21 verified routines can keep temporary values in registers, including character transforms and bone calculations. Fast paths decode common block-compressed and RGBA textures on cache misses. Updated textures still use the game's original dimensions. 

## Startup and transitions

While the menu loader is active, aligned TU5 streams can use a short path for two- and four-byte reads from a resident chunk. It checks both the current decoded length and allocation, validates virtual methods, excludes swapped, checksummed or overlapping data and verifies the first 64 calls at each width against the game. A disagreement disables the shortcut. The desktop runner accepts NX2_TEST_COMPARE_CHUNKS=1 to compare every eligible read instead.

The TU5 archive loader can decode part of a compressed block in native code. This optimization checks the generated decoder and the call site, keeps the original tables and output bounds, and leaves the final iteration, errors and completion to the game.

The warning plays on a worker while the title initializes its systems and loads assets. Fast mode requests an interruptible wait of 80 ms after each of the first 32 eligible draws. While the warning remains visible, the spinner can then wait up to 240 ms between updates. The game can wake that event immediately and decides when to close the warning. Animated mode retains the original timing. Movie conversion has a fast path for neutral chroma. Sequential reads on the same archive preserve stream buffering.

In Fast mode, the TU5 loader gets about 7 ms per poll between jobs instead of the usual 10 ms while a recognized menu transition is active and work remains, so that the loading fits beside the picture in one 60 Hz refresh. The share follows the time between polls, from 4 to 8 ms. After 1.5 seconds, or if the pictures come late anyway, it gets up to 24 ms, because then only the total time matters. An individual job can overrun the limit. The hook restores the configured time slice when the call ends. The title still owns the queue and all readiness checks. During synchronous loading, a separate mixer checkpoint runs only after the outer job returns and the title has restored its heap. It leaves nested work and gameplay alone. A different checkpoint runs after every 128 completed object visits in the verified TU5 script loop while in a song. This keeps the ordinary mixer service available during long end-of-song scripts. It never changes the object order or advances the whole game scheduler. While input focus is unavailable, the renderer can hold a completed overlay for up to two more pairs within 160 ms. The indicator and controller polling continue every swap.

## What comes from the Xbox 360 version

The port recognizes the TU5 array growth loop and its three dependencies by their generated source signatures. When their layout and the mapped nodes meet the checks, the runtime copies the nodes directly between the original allocation and free calls. Shrinking arrays, unusual aliases and unsupported layouts keep the translated loops.

The private build uses the owner's Xbox 360 Deluxe TU5 executable. ReXGlue translates its PowerPC functions to C++, which devkitA64 compiles for ARM64. The original game processes controller reports, polls its loaders, chooses menu entries and draws its own text, highlights and artwork. The NX2 launcher, storage and controller adapters, timing services and both graphics backends are port code. The small host-only NRO in this kit contains only the launcher and its supporting code.

In the translated TU5 UIManager::Poll at 0x82803F00 a screen change waits for the destination to load, the current screen to finish exiting and the manager to stop blocking the transition. UIScreen::CheckIsLoaded visits the required panels. The new diagnostics read these states without calling the loader or completing any transition. Opening the hub still requires the title to accept Continue.

Compatibility changes include slopband3's fix for an overlapping dialog push and pop, and offline services. Graphics, audio and scheduling still differ from the console. These tests use the translated Deluxe executable. No physical Xbox 360 capture was used.

### Reducing CPU work

Vulkan can read the venue and highway from a single captured draw list. Eligible stage draws avoid redundant Xbox device state, and the audio decoder cross-checks its first 128 calls on each of two codebook paths against TU5. Unknown layouts or unsupported inputs use the original routines.

In Fast mode an advancing song can draw the band on both ticks if recent frame times allow it. If both ticks are too expensive, a second policy can try three venue updates per four ticks. It requires a measured rate of at least 52 paced views per second, enough fresh gameplay updates, no recent audio drains and no submission gap above 35 ms for 48 updates. It backs off on loss of tracking, an audio drain, a long gap or a sustained reduction in fresh updates. Look for `extra worlds`, `venue backoffs` and the fresh frame gaps together. See [the Pepperland-NX review](pepperland.md) for the timing policy, its measured tradeoff and test procedure.

A normal single-pass mesh in a live stage may already have the transforms needed for native rendering. The TU5 hooks skip the duplicate Xbox palette and regular shader constants for eligible draws and preserve the mesh flags and bone count. The face hook skips the Xbox draw packet only after successful native capture. Pending transforms, alternate passes, fur, velocity and incompatible materials retain the original preparation. Look for `native palettes`, `constant batches saved` and `face packets saved` in the log. These counters describe CPU work avoided. They do not measure frame rate.

The Vulkan packer reuses a per-pass lookup table to identify shared meshes and reuses camera storage. Geometry references expire at the end of the capture. The renderer compares cached texture and mesh data with the current bytes, including mutable text. Changes to glyphs and topology trigger a new capture. ARM64 builds use vector comparisons for long spans. Event polling also reuses scratch storage when checking sleeping guest workers.

## Menu graphics

In launcher **Settings**, highlight **Menu graphics**, choose a mode with Left or Right and press Plus to save. Y restores the default on this row. The option applies at the next runtime start.

* **Fast** is the default. With Vulkan the main hub, music library and instrument selection screens now draw the game's moving background and live controls at 1280x720. Leave Fast selected for these animations. The title animates its background and waits for each complete overlay before presenting the pair. Calibration keeps a clean backdrop and the original focus logic. Software fallback holds backgrounds in the three menus as well.
* **Animated** uses the older software path. It draws the changing background, disables extra loading frame reuse, hides loading hints and preserves the original loading budget. It can run much slower.

TU5 alternates a world tick with a post-processing tick. The Vulkan renderer keeps the current scenery separate from the controls. When the world tick already includes a full set of controls, it can show both immediately. A partial panel waits for the next post. An unsupported draw in the scene does not invalidate a complete set of labels. After two consecutive mostly captured scenes the renderer also accepts recurring unsupported background draws. Some accessories or effects may be absent. A screen change resets this history. Transitions, hints and unsupported screens may still use the CPU.

Menu counters report submitted backgrounds, early panels, world ticks and partial scenes. Vulkan frame counts include menu overlays. Compare song intervals separately. For a desktop comparison, set NX2_TEST_HELD_MENU=1 to retain the previous backdrop policy. NX2_TEST_MENU_LAYERS=1 records the split between the world and menu controls for each eligible tick.

In Fast mode the calibration hint follows the actual button focus. The elapsed loading counter appears during a pending transition. Every 15 seconds during a long transition the log reports the first pending required panel and its loader status when available. The manager may still be waiting on an exit animation or another condition even when no panel is pending.

### Playing a song

Fast mode draws the band and highway at 1280x720 with Vulkan or 640x360 with the software fallback. The CPU worker exchanges completed pictures with the foreground renderer, leaving notes free to update independently. An eligible software world with no post effects writes straight to the opaque image. The worker accepts one venue at a time. If a worker is unavailable and Vulkan is off, the game returns to periodic venue updates. Animated mode uses the 640x360 scene compositor.

The renderer captures batched meshes from DxMultiMesh for repeated objects such as note heads. Instances share geometry and retain their own transforms. The game supplies the chart, timing, note positions and scoring. Use the normal guitar controls and press Plus during a song to pause. Choose Return to resume. Read the song timer alongside the frame rate when measuring speed. Display swaps can include a repeated image.

The worker can run on an allowed alternate core or at a lower priority on the default core. The game and mixer stay on their existing stacks. The renderer compares packed mesh bytes before reusing geometry from the packed geometry cache. Character poses and camera transforms remain live. The log records completed venues, extra track frames, mesh hits and misses, song time and queue drains. Use `python switch2/tests/menu_trace.py nx2-startup.log` to compare rates over advancing song intervals.

### Character texture handling

The software renderer handles outfit compression the same way as the upstream native renderer in src/Hooks/graphics.cpp. There is no Xbox GPU render target to read back for compression. Both graphics modes leave that optional request off. The game still loads and merges character files and decides when each character is ready. The first request adds `Using uncompressed character outfits` to the log.

The renderer watches the original MatSwap composition, keeps the game's diffuse layers and resolves the result at up to 256 pixels per side. The cache holds at most 64 surfaces, or 16 MiB of pixels. When a skinned mesh refers to an unavailable render target, opaque materials can use vertex and material colors. Hair, lighting, shadows and other surfaces may still differ. The scene log counts resolved outfits, reuse and fallbacks.

### Audio delivery

Fast mode uses the upstream inverse Vorbis transform after checking its constants, table bounds and output against the translated routine for each block size. A mismatch disables the optimization and keeps the original output. Four translated effects can skip settled, silent blocks when no microphone is connected. The normal observation period is five seconds. The first mono pitch processor can settle after one second of exact silence at 48 kHz if that covers at least two rotations of the same input history.

The Xbox reader normally transfers up to 2,048 samples per update. A slow frame can exhaust that supply even with a full device queue. Fast mode lets the game reserve up to 8,192 samples per channel for multichannel music at 32–48 kHz. The decoder checks the room actually allocated to every channel. On stage the original loop can request another chunk after each full transfer. The original receiver still checks space, writes at most 2,048 samples per copy and controls playback. This leaves the chart and music speed settings alone. The decoder also offers the mixer a turn between unlocked reader calls.

In Fast mode, on stage, the recognized multichannel reader can fetch 32 KiB instead of 16 KiB once it has read all three headers. The same size goes to the buffer reservation and the file request. This keeps the original single pending read, seek and end-of-file handling. Menu streams and unrecognized builds keep the smaller reads.

In two Windows tests of 20th Century Boy with the stage capped at eight game updates per second, the measured rates were 7.2 and 7.3 updates per second. The song clock advanced at 0.731× real time with 16 KiB reads and 1.000× with 32 KiB reads. Both tests used the larger decoded buffer and excluded count-in, pause, resume and results. The faster run had one queue drain during the measured section. These measurements describe the Windows test sink. They do not establish the frame rate or audio quality on a Switch 2.

Fast mode also lets the mixer run before and after loader polls, screen entry and file reads of at least one page. Reads finish their copy and signal completion under the same file lock as before. No mixing occurs inside that lock. A long individual read can still exhaust the queue. Set `NX2_TEST_NO_LOAD_MIX=1` in the Windows runner to compare the same route without these extra checks.

A frame can take longer to draw than the eight 256-sample blocks normally queued at 48 kHz. During long draws and around display updates the renderer yields to the mixer and to the TU5 audio producer waiting on its request. The two can exchange up to two ready blocks per checkpoint. The kernel still decides when each event is ready. If the queue runs low, the runtime can reserve up to sixteen blocks, then gradually return to eight. Fast mode can also request that reserve before a menu load. This can temporarily add up to 43 ms of latency. The log records queue drains, queue target and the longest gap between pumps. A long gap during early startup alone cannot determine whether a later menu crackled.

## Music Library

Before 0.10.0 the port stopped while automatically opening the highlighted track for an audio sample, so that request was turned off. The services it needs came later, for the songs themselves, and the title now plays its own previews again. The build checks the TU5 call site before linking. An empty file `no-previews.flag` beside `rb3nx2.nro` turns them off.

The log marks entry into `song_select_screen`, the preview requests with sparse counts as you scroll. Look for `part_difficulty_screen` when you open a track and `preloading_screen` after confirming difficulty. The title sets its Xbox background download mode as it leaves the library. The offline service accepts the two modes used by this build without scheduling a network operation. The game logs 'Entering game_screen' as it opens the stage. A successful transition alone does not indicate that the music clock is advancing.

## Rendering and input

The direct movie path and display stay at 1280x720. Software panels, fades and complete scenes use 640x360 without multisampling. The software venue and highway each use 640x360. Software text can look softer. The 60-swap scene samples include both renderers. Use the separate Vulkan counters to isolate GPU work. Texture reuse requires an identical fetch descriptor and matching source bytes. The decode cache holds at most 768 entries. Per-frame capture budgets are independent.

The port also reads mutable text meshes used for the profile and welcome dialogs. Fast mode can reuse up to two extra background pairs during a known menu load, with a 160 ms deadline. Each guest swap still services input. The overlay identifies the loading destination. Once the menu is active this optimization turns off. Display swaps count repeats. They do not measure unique animated frames.

The controller sampler checks HID every 4 ms when the sampler thread is available. It queues up to 16 digital transitions per pad for at most one second. The game consumes those on input polls. The log records the active controller, whether sampling started, and the Player 1 reports copied to the game. Button changes are batched into bounded samples at most once every two seconds, with a heartbeat every 15 seconds during idle polls. Look for `buttons 0002` when moving Down, `buttons 1000` for A and `buttons 0000` after releasing all controls. In Gamepad mode the recent input changes include +LT for ZL and +RT for ZR. Those trigger presses travel on separate Xbox axes. If sampling is unavailable the app polls synchronously at swaps and guest polls.

The display log measures actual submissions every 300 images. Fast mode can keep the last image on screen for a single unchanged world tick when the rectangle matches and no loading hint, clear or movie is visible. The scene log counts all guest swaps, held scanouts and rasterized frames separately. The first interval can include scene loading. Compare later intervals during the warning. The acquire, blit and submit figures are mean milliseconds spent in the display path. The separate plane conversion figure measures movie conversion in microseconds. These figures exclude work such as executing translated code. Display swaps can include genuine black loading frames.

The graphics worker may refresh the current display when a 30 ms wait expires. This build marks those packets at the TU5 swap call site. A refresh advances GPU synchronization without consuming a captured game frame or submitting another image. A long movie fade can end in empty frames while loading continues. The renderer checks the front buffer for zeroes on every such clear. An unsupported draw, an unrelated extra swap or nonzero surface still fails the corresponding checks.

A faster converter reads supported 4:2:0 planes directly. Other layouts retain the generic converter. Scaling writes directly into the console framebuffer. The check for a single opaque full-screen movie still applies. The Windows test runner accepts `NX2_TEST_MOVIE_FPS=15` to limit early visible frames during stress tests. That cap is absent from the console build.

## What runs

The private build links 76,653 translated functions and registers 76,959 addresses. A 0.5.0 console log reached App__RunWithoutDebugging and stopped at XamContentCreateEnumerator. 0.6.0 implements an empty offline Xbox content catalog and asynchronous completion. With no Xbox save device mounted, the storage picker returns no selection. The original game archives remain available through the read-only mount. No save data, cache, DLC containers or signed-in accounts are created. The Deluxe files `dx_settings.dta`, `dx_modifiers.dta` and `dx_values.dta` can change in session memory only, up to 1 MiB each. Closing the session discards those changes. The metadata hooks reconcile live and cached song IDs in guest memory.

The 23 scene and track hooks include DxMesh::SetTransforms, NgMat::SetRegularShaderConst, GemTrack hit and miss notifications, TrackDir::DrawShowing, DxParticleSys::DrawParticles, DxRnd::Present, DxRnd::DoPostProcess, DxMultiMesh::DrawShowing and both outfit hooks. Each presentation seals its own draw list before the graphics worker runs. The software renderer decodes the movie's Y, Cr and Cb planes, preserves real loading clears and combines alternating world and overlay frames using the upstream frame compositor. During alternating menu rendering, it keeps the last complete overlay for the intervening world tick so that the title and dialog labels stay visible. It handles a subset of mesh and rectangle draws. Some effects, surfaces and text can still be missing. The Windows opening sequence showed no isolated black flashes with guitar, drums, gamepad or disconnected input in the short checks. The hardware display and timing still need verification.

Guest workers run cooperatively with separate stacks. The Windows runner checks PCM samples with a silent validation sink. On Switch 2 the existing audio path remains active. XMA streams are muted. A timing fallback reads packet headers, advances buffer offsets and supplies silent blocks as the mixer consumes them. There is no compressed XMA decoder. USB instrument discovery and full thread semantics remain incomplete.

The Windows runner accepted both no-save options. The runtime yields to the audio workers when the Vorbis reader is closing and when the effects engine owns the parameter buffer. The latter wait is bounded to five seconds. The offline XAM services now decline private enumeration and return from a sign-in request with the user still signed out. The original ReXGlue kernel implementations of XeCryptAesKey and XeCryptAesCbc run through checked guest memory mappings. The private link writes unavailable.txt alongside the ELF, listing 99 Xbox services, three slopband3 hooks and one CRT operation that stop execution if called.

## Verification on Windows

Use LLVM-MinGW with clang.exe and clang++.exe side by side. The first four commands exercise the host without title code. The remaining commands require trusted private output. Replace GAME_DIR with the prepared `game` directory.

```sh
python switch2/tools/test_host.py --cc CLANG_EXE --out build/host
python switch2/tests/audio/run.py --cc CLANG_EXE --out build/audio
python switch2/tests/registers_test.py
python switch2/tests/menu_trace_test.py
python switch2/tests/files_run.py --cxx CLANGXX_EXE --sdk REXGLUE_DIR --out build/io --game GAME_DIR
python switch2/tests/engine_run.py --cxx CLANGXX_EXE --sdk REXGLUE_DIR --generated generated --out build/engine
python switch2/tests/boot_run.py --cxx CLANGXX_EXE --sdk REXGLUE_DIR --generated generated --xex GAME_DIR/default.xex --out build/start
python switch2/tests/full_guest.py --sdk REXGLUE_DIR --generated generated --cxx CLANGXX_EXE --out build/full-host -j 4
```

The bounded test checks 65 ordered initializers. The full guest build also requires the matching private `assets/default.xex` alongside the generated directory in the project tree. From `build/full-host`, put the LLVM-MinGW runtime DLLs on PATH and run `nx2-guest.exe ABSOLUTE_GAME_DIR/default.xex`. The runner records its checkpoints in `host-startup.log` in its own working directory. A normal process exit can indicate a controlled stop. Read the last log line to see why it stopped. The runner stops after 600 million function calls. Set NX2_TEST_INPUT to pad, guitar, drums or none (default). For the standard Deluxe mapping, use pad with the native input driver. Set NX2_TEST_GUITAR_EVENTS=1 to record fret and swing callbacks. The runner now routes synthetic physical input through the actual NX2 instrument mapping, ReXGlue driver and XAM services. To exercise the older generic gamepad fixture, build with --mock-input and choose pad. NX2_TEST_FRAMES optionally limits presentation attempts. The runner writes selected 1280 x 720 raw RGBA frames as scene-N.rgba in its private working directory. Use a separate directory per test and retain these captures privately.

For a longer song-loading test, set `NX2_TEST_EXTENDED_LOAD=1` and choose a frame budget above 10,000. The Windows host then logs loading phases and raises the call limit from 600 million to 1.5 billion. The normal budget is unchanged on runs with this variable unset. While the game panel is loading, a flag of 1 in a panel report means the corresponding check ran during the sampling window. It does not imply the check succeeded.

For lower tracing overhead, set `NX2_TEST_LIGHT_TRACE=1`. This samples the last guest calls every 4,096 entries. Use normal tracing when diagnosing missing calls. A named stop argument always keeps normal tracing. Set `NX2_TEST_SERIAL_RENDER=1` to compare inline rendering against the Fast worker. With `NX2_TEST_STOP_FILE=1` the Windows runner will stop at an eight-frame boundary after a file named `stop-test.txt` appears in the test directory. Start each test in an empty folder.

The startup log records elapsed milliseconds from runtime entry, first movie decode to the intro screen, and the return times of individual initialization calls. The first decode is a proxy for the visible warning. Audio counts at screen transitions are cumulative. A queue drain indicates a potential audio interruption. The Windows sink is silent and cannot confirm sound quality.

For sustained playback, setting both `NX2_TEST_EXTENDED_LOAD=1` and `NX2_TEST_SONG_SOAK=1` raises the call budget to six billion. Keep a frame budget and use the stop file to finish at the desired checkpoint.

The optional NX2_TEST_BUTTONS variable names a local file containing a hexadecimal Xbox button mask. The runner reads it at frame boundaries. Write 2 for Down, 1000 for A and 0 to release. Wait for the highlight before confirming. Set NX2_TEST_STICK=1 to simulate analog up/down. NX2_TEST_SHORT_TAPS=1 injects both edges of a 12 ms tap before the next poll, testing the same history as the console. These options run on the normal Windows driver backend. The runner can also retain the latest input-test image as latest.rgba. NX2_TEST_PAIR enables adjacent even and odd raw screenshots. It writes frequently, so leave it unset for ordinary tests. NX2_TEST_WATCHDOG ends a stalled Windows test after about 35 seconds without a new sample of guest calls.

### Compare the menu route

To compare a particular passage, run `python switch2/tests/menu_trace.py --start-ms 30000 --end-ms 120000 first.log second.log`. The advancing song, stage and foreground reports use only complete samples inside the selected time range. Menu rates, the peak gaps across all stage samples and cumulative diagnostics still describe the entire session. Use the same song, instrument and difficulty. Check the venue and band as well, since the game can change them between runs.

For a single playthrough, use `python switch2/tests/menu_trace.py nx2-startup.log`. The analyzer uses the last played session if the log ends with a launcher-only restart. Compare the song clock against wall time in Fast mode. The summary excludes count-ins, intervals without clock advancement and jumps between screens. Partial pauses and seeks can skew the estimate. The report shows guest swaps and estimates fresh renders per second from each group of 60 swaps. Swaps include held images. The second number better reflects how often the renderer updates the picture.

For Windows timing tests, `NX2_TEST_MUSIC_CLOCK=1` prints stream progress and ten-second stereo statistics without saving audio. It measures empty queue intervals separately from blocks of silent samples. `NX2_TEST_STAGE_HZ=15` caps stage updates at 15 per second. Actual rates can be lower. Use `NX2_TEST_NARROW_POLL=1` for the original transfer limit, `NX2_TEST_SMALL_BUFFER=1` for a 4,096-sample limit or `NX2_TEST_SHORT_READ=1` for 16 KiB reads with the larger buffer. Set `NX2_TEST_NO_MENU_LEAD=1` to disable the extra menu reserve. With the short-tap fixture, `NX2_TEST_SPLIT_STRUM=1` delivers the frets and strum four milliseconds apart. `NX2_TEST_INPUT=pad` requests standard controller reports. `NX2_TEST_GUITAR_EVENTS=1` logs the title's fret and swing callbacks. `NX2_TEST_TAPS=1` reports generated strums and `NX2_TEST_PAIRED_STAGE=1` forces the periodic venue fallback. These environment switches affect only the test runner.

Run the same private Windows build twice in separate folders. Use the controls above to join without a profile, leave the calibration choice open for several seconds, choose Continue, enter the Music Library, change rows and return to the hub. Leave NX2_TEST_ANIMATED unset for Fast. Set it to 1 for Animated.

```sh
python switch2/tests/menu_trace.py --compare fast/host-startup.log animated/host-startup.log
```

The comparison checks for the same ordered screen entries, Continue focus and background policy. Without --compare, supply one or more logs to inspect the last launch in each. The tool reports display swaps per second and time spent rasterizing. Both measurements depend on system load. A matching screen sequence alone cannot establish original hardware timing, rendering accuracy or playable songs.

