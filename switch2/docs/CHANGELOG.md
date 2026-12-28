# Changelog

Newest first. Rates were measured on the console unless the text says otherwise.

## Unreleased

**Change the controls.** **Settings**, **P1 controls** shows which button plays each fret, pad, strum, the whammy bar, overdrive and Start, for each player and each instrument, and for a USB guitar. Choose one, press A and then the button for it. The two buttons trade places. **X** swaps blue and yellow at once: guitars and adapters with Santroller's firmware send these two the other way round in their Switch mode than this port expects. The launcher's menus and the way back to it, + and -, keep the standard buttons. See [controls.h](../controls.h). It has not run on a console yet.

**The whammy bar of guitars that act as a controller.** They send it on the right stick, to the left, which was ignored. Santroller's rests in the centre and an Xbox 360 guitar's at the far left. The port now learns which one it is. Without that, an Xbox 360 guitar behind an adapter would hold Left in the launcher's menus. Tested on a PC with made-up input, not with a guitar.

## 0.29.0

**The game could stop while menu sounds were playing.** On the console it stopped once, after five minutes of scrolling through the stand-in characters, with "Unregistered guest address". When a menu sound ends, one thread of the game destroys it, queues its filters for removal and then deletes its volume effect. The title thread empties the same queue whenever a sound is routed somewhere, and took the first filter from it before it took the audio lock. If that fell in between, it cleaned up a filter whose effect was already gone. The queue is now only touched under the lock, and an empty queue costs nothing. With the timing forced on a PC the old code stopped within seconds in the same place with the same message, and the new code ran the whole five-minute test. See [audio_teardown.cpp](../guest/audio_teardown.cpp).

**A kit to make your own game.** `START HERE.txt` has the steps, and `MAKE MY GAME.bat` starts [make_game.py](../make_game.py) on Windows. The release holds this kit and no program, because the program is made from the game.

**A call chain in the log.** When the game stops because of an address without code, the log now also has the program's own call chain. The ELF file of the same build turns it into names.

**Delete the install files afterwards.** When **Install game** is done, the launcher offers to delete the disc image and the Deluxe ZIP that it just used, or only the disc image, and shows how much space that frees. It asks once more first, and **B** keeps them. Other files are never touched. It has not run on a console yet.

**Song previews.** The highlighted song plays in the Music Library, as on the Xbox 360. Previews were turned off in 0.10.0 because the port stopped when one started. Everything they need has been there since songs became playable. On a PC they play in real time, keep up with fast scrolling, and a song started from the library runs normally afterwards. They have not run on a console yet. An empty file `no-previews.flag` in `/rb3-game` turns them off.

**Smoother menu changes.** During a menu change the loader took up to 24 ms of every frame, although a frame at 60 FPS only has 16.7 ms. It now takes what fits beside the picture and gets the large share only when a load goes on for longer than 1.5 seconds. On a PC, the time lost to long frames over the same tour of eight menu changes fell by about half, and the menus open about as fast. The console still has to confirm it.

**Leaving a song could stop the game.** Once in a PC test, the port stopped with "Unmapped XMA buffer" on the way from a song back to the library. The title had freed the buffer of a sound effect just before it touched the effect one last time. The console reads whatever is left there. The port, which plays these effects silently, now ends the effect and goes on, and notes it once in the log.

**All shader variants are ready before the launcher opens.** The renderer has one pair of shaders and 40 combinations of blending and depth. 20 of them were compiled at startup and the others when a picture first asked for them. All 40 are compiled at startup now. In the 0.28.0 console log the first 20 took less than an eighth of a second. The short hitches when some screens open come back on every visit, so they are not shaders but the screen being loaded, see above.

**Unpacking on a PC.** The front page explains how to make the `game` folder without **Install game**.

## 0.28.0

**A folder of its own for the game.** The program is now `/switch/rb3nx2.nro`, and everything else is in `/rb3-game` at the root of the card: paste your disc image and the Deluxe ZIP there and choose **Install game**. An install of an older version moves there by itself at the first start: the folders are renamed, so it takes no time or space, and nothing that is already in `/rb3-game` is replaced. In a folder of its own the program keeps everything beside itself, as before. The rules are tested on a PC. They have not run on a console yet.

## 0.27.0

**Install the game on the console.** Copy your disc image and `RB3DX-Xbox.zip` next to `rb3nx2.nro` and choose **Install game**. The launcher finds both by itself, says what is wrong with a file that doesn't fit, and makes the `game` folder that [prepare_assets.py](../tools/prepare_assets.py) makes on a PC. It shows the progress and the time left, keeps the console awake and can be stopped and continued. Before it copies anything, it checks that the program in the ZIP is the one that this NRO was compiled from. From a real disc image and Deluxe r1805, all 14 files came out identical to the PC's on a PC. It has not run on a console yet. A finished `game` folder keeps working as it is.

## 0.26.2

The port is credited to HopeGoblin, spelled like the GitHub account. The folder and program on the SD card are now called `rb3nx2` everywhere. If yours still have an older name, rename the folder to `rb3nx2` and the program in it to `rb3nx2.nro`. The game, saves and settings move along, because the launcher looks beside itself.

## 0.26.1

**RB3Nx2.** That is the port's name now, in place of Bandswitch, and the launcher's menu is titled Rock Band III. Older folders, settings and saves keep working. The game itself runs exactly as in 0.26.0.

**A calmer launcher.** One picture replaces the stage, the crowd and the moving notes: the neck of a guitar, modelled and rendered for this port by [launcher_art.py](../tools/launcher_art.py). Five of its frets hold a light. The chosen menu entry lights its fret, and so does every fret that player 1 holds. All text is set in one typeface, Archivo, with proper letter spacing, and the boxes around lists are gone.

**One command to make your game.** [make_game.py](../make_game.py) asks for your disc image and the Deluxe ZIP and does the rest: it copies the files, downloads ReXGlue, translates, compiles and links. The front page has a tutorial for it, and says exactly which versions of the game work.

## 0.26.0

**A new name.** The port is now called **Bandswitch**. It still builds on slopband3. Older folders, settings and saves keep working.

**The game's own code runs faster.** Until now every register of the Xbox processor lived in memory, except flags and scratch registers. [frame_registers.py](../tools/frame_registers.py) now follows each one through the whole program. Arguments, results and local values stay in ARM registers, and the context in memory is only written where someone can still read it. It removes 144,207 saved registers, 265,703 context stores and 295,637 uses of the link register from the program, along with their loads. Stack operands no longer look up their memory region. [frame_registers_test.py](../tests/frame_registers_test.py) runs thousands of random programs with and without the change and compares every result. [arm_compare.py](../tests/arm_compare.py) runs the finished ARM code of both versions side by side. More than 32,000 runs of game functions ended the same. 182 did not, and the ones examined by hand come from values that the original code reads before it sets them. On the paths that a song and the menus take, the ARM code has 29% fewer instructions and 44% fewer loads, by its call counts on the PC. The playable program shrank from 72.7 to 54.2 MB. The effect on the console has not been measured yet.

**Hot code sits together.** The 2,914 functions that draw a picture were spread over 3,006 memory pages. [hot_order.py](../tools/hot_order.py) puts them next to each other, and with the smaller code they fit on 511, so that the processor finds them in its caches.

**Overdrive by tilting the guitar.** The game only accepts a tilt that reads almost full scale for twelve frames, and a guitar held to play already reads about two thirds. The guitar reader now learns how the guitar is held and turns a clear rise into the full tilt that the game expects. `tilt raised` and `tilt lowered` in the log show the raw values. Test Controllers shows the raw percentage and **Overdrive** when it triggers.

**Singing.** The console's microphone, or the one of a headset, feeds the game's first microphone. It is off until **Settings**, **Microphone** turns it on. A meter there shows the level. The game does not play the voice back, so that it cannot howl. This has not run on a console yet.

**Song title, crowd meter and other panels no longer flicker.** The title draws them last. In a busy frame the renderer's texture and mesh budget was already used up and dropped them: 11,443 times in the 0.25.3 console log. Fast mode now has separate budgets of 96 and 128 MiB for the venue and the panels, and larger caches behind them. `over budget` in the log should stay at 0.

**No black square on the results.** Blur and depth of field passes that the game draws into small textures were shown as if they were part of the screen.

**Results at the full rate.** Pictures that carry scene and panels together go straight to the display instead of through the CPU, which cost about 9 ms each. `full pictures` in the log counts them.

**Less CPU work in songs.** Wrinkle maps, spotlight beams, soft particles, bloom and depth of field are inputs of the Xbox's own post shader. This renderer never reads them and no longer draws them. A mesh or picture that several draws share is checked once per frame. `unseen passes skipped` has a fourth number for these.

**A new launcher.** Stage, highway, logo and icon are original art, drawn by [launcher_art.py](../tools/launcher_art.py). It asks for no donations. It suggests one of thirty kind things to do instead, a different one each time.

## 0.25.3

**Sound with a USB guitar is a console setting.** On the console, the requests of 0.25.2 were accepted (`SetOutputTarget`, `SetDefaultTarget`) and the sound stayed on the USB headset. They are removed, so that they cannot disturb the player's own choice in **System Settings, Audio, Audio Output Source**. The launcher now shows where the sound goes and names that setting when it is the guitar. [audio_route.cpp](../audio_route.cpp) only reads.

## 0.25.2

**Held frets light up.** The game does this with a black, additive surface whose picture sits in the material's emissive map. The renderer only read the diffuse picture, so it drew nothing. Emissive maps are now drawn as their own additive pass, scaled by the material's glow strength. The same change lights the neon, lamps and screens in venues that use one. `glow draws` in the log counts them.

**Reports from a running song are written by another thread.** The title thread wrote them to the SD card once per second, which matches a 33 ms gap seen in nearly every second of the 0.25.1 console log.

**The band gets back to its full rate sooner.** In the 0.25.1 log it lost the rate at the start of the song and never tried again. A song time that repeats once after a long frame no longer restarts the trial, and the first retry comes after 6 seconds instead of 12. `venue interruptions` in the log counts restarts.

## 0.25.1

On the console this version read the Riffmaster for a whole session, as 0E6F:024A in its PS4 mode. Menus, library and songs held 59 to 60 swaps per second once loaded, with no audio drains.

**USB guitar, second try.** 0.25.0 was refused with 2021-0008. It asked the console's service manager directly, which only knows the rights of the game that homebrew runs in. kaiHEN gives homebrew its rights through its own service proxy, and the guitar reader now asks there. It also speaks the Switch 2 form of `usb:hs` in [usb_host.cpp](../usb_host.cpp). The Switch 1 form in libounce ends the session on this console. The same client has read a wired DualSense on the console in USB Pad 1.0. [usb_guitar_test.cpp](../tests/usb_guitar_test.cpp) runs the console code against a pretend service, with every call failing in turn.

## 0.25.0

Resolution, chart, timing windows and scoring are unchanged. The guest still owns all of them.

**PDP Riffmaster over USB (first test).** The launcher and the game read the guitar's USB receiver directly, in its PS5 and PS4 modes. The report layout and the way into the game are tested on the desktop. This version could not open the USB service on the console, see 0.25.1.

**The game thread no longer draws pictures nobody sees.** The title drew whole characters again into its shadow maps, and once more for motion blur, on every frame. This renderer has no use for either. It lights from the captured materials. While the live renderer owns the picture those passes are skipped. Desktop time of the game thread per frame, same build with the passes on and off: Music Library 16.1 to 10.8 ms, instrument select 13.8 to 9.3, hub 11.9 to 9.5, song 11.9 to 9.7. **Console rates have not been measured yet.** `unseen passes skipped` in the log counts light shadows, self shadows and motion blur.

**Less work per draw.** Characters that moved since their last draw now also take the native bone path. Runs of render state and shader constants are copied as a block. A menu movie is converted and uploaded only when its picture changes, see `movie reuses`.

**Band animation at the full rate** forgives one long frame every five seconds before it steps back to half rate. In the 0.24.0 log a single 50 ms frame could end it.

## 0.24.0

On the console 0.24.0 reached 53.9 live highway and 28.1 band updates per second in songs, up from 43.5 and 24.2 in 0.23.0. Swaps rose from 47.9 to 59.8 per second, the median 95th percentile gap fell from 40.3 to 17.3 ms and audio drains from 73 to 0 in the session.

**Audio, movies and decompression run on other CPU cores.** Until now every Xbox thread took turns on one core. In a song the game stood still for about half of each frame while the mixer, the XAudio producer and the song decoder worked. Those three, both movie decoders and the archive decompressor are real threads again, as they were on the Xbox. All other game threads keep the old turns. The audio threads get priority over the movie and archive work. In the desktop test, with only two CPU cores, a song rose from 50.7 to 59.6 updates per second and its slowest second from 43 to 57. Audio drains fell from 10 to 0. Look for `runs beside the title on core` in the log. If sound or stability is worse, put an empty `serial-workers.flag` beside the NRO to restore the old behavior and report it.

**Title thread report.** Before each `Scene` line the log now has a `Title thread per frame` line: time asleep, time waiting for the display, and time given to each remaining worker.

**Less work per frame.** Bone, camera and scene transforms use native vector code with bit-identical results. The memory service finds free blocks through a page map instead of walking thousands of regions, which cost up to 9% of the instrument select screen. Large skinned meshes that matched eight times are sampled instead of compared in full on most draws.

**Panels fade as the game intends.** HUD and menu materials now include the environment's ambient color and alpha, premultiplied blending and the intensify factor. The Music Library's FRIEND RANKINGS panel, hidden by a zero alpha, no longer covers the details of the selected song. Help text, highlights and the track intro also fade instead of popping.

**Note hits.** The expanding ripple could flash fully opaque at its largest size after a late frame, because its alpha ended just below zero and wrapped. It now ends transparent. Small effects advance in 60 Hz steps, so size, fade and color follow the same curve at any frame rate.

## 0.23.0

On the console 0.23.0 reached 24.2 band updates and 47.7 live highway updates per second, up from 13.5 and 41.7 in 0.22.0 on the same day.

**Less CPU work per frame.** In a song the game thread is the limit, not the GPU. Two build changes reduce its instructions. [local_registers.py](../tools/local_registers.py) keeps condition flags, the counter, carry and scratch registers in ARM registers where liveness analysis of the function and its callees proves nobody else reads them. It also folds structure offsets into the ARM load or store. Generated code is now compiled at level 2 without vectorization. Together these changes shrink the private NRO from 81.7 to 72.1 MB. Two sampled partitions lost 21% and 39% of their instructions. `Kept ... registers local` in the build log reports the totals.

**Less memory traffic.** The capture code compared every texture of every draw with its cached copy, 7 to 17 MiB per frame, on the game thread. Compressed art that has matched exactly for eight frames is now sampled on each draw and compared in full every 16 to 23 frames. In the desktop route this reads about 0.3 MiB per frame in a song. A replaced texture is still seen on its next draw. Uncompressed textures and Animated mode keep the exact comparison. See `texture checks` in the log.

**The Overdrive meter follows the game.** It fills by moving a texture, not a mesh. That movement was never captured for the track and panels, so the bar always looked full. The same fix applies to wipes and scrolling panel art. Look for `overlay transforms` in the log.

**Every 3D scene uses the lit 720p renderer.** The band getting ready before a song, results, band customization and the first picture of each menu used to fall back to an unlit 640x360 picture. `GPU composites` counts the first complete pictures. A scene the renderer cannot take returns to the old path and says so in the log. Outfits with a fur material no longer leave a hole in the character. The first fur layer is drawn as an ordinary surface. Backgrounds use the title's own clear color, usually black, not the renderer's gray placeholder.

**Saving works.** See the README.

**The loading panel** shows a moving bar and, after two seconds, the elapsed time.

**Band animation** ignores one long gap when it decides whether the scene can run at the full rate, and waits 12, 24, then 48 seconds after repeated failures. This avoids switching back and forth in a scene that does not fit.

An empty frame between two scenes repeats the last picture. Earlier builds could stop the game there.

