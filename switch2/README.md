# RB3Nx2 0.29.0

The full guide: every control, setting and file, and how to build by hand. **New here? Follow [the tutorial on the front page](../README.md#tutorial) instead.**

RB3Nx2 is based on [slopband3 at commit 19ee5b3](https://github.com/idio-sync/slopband3/tree/19ee5b3dd8af2bc5005a2d4ba23795de00fac858) and parts of ReXGlue 0.10.1, and runs on libounce with Vulkan.

![The launcher: the neck of a guitar with a light in five of its frets, and the menu Play, Game files, Settings, Test controllers, Quit](docs/launcher.jpg)

**No game is included.** This repository has no executable, archive, song, artwork or translated code of Rock Band 3 or Rock Band 3 Deluxe, and neither does the launcher it builds. You make the playable NRO on your own computer from your own copy. That NRO contains translated game code, so keep it to yourself.

## What works

* Whole songs, with the game's own charts, timing windows and scoring. Guitar has had most of the testing.
* 1280x720 with live lighting. On the console, songs and menus show close to 60 pictures per second.
* Joy-Cons, Pro Controllers and gamepads as a guitar, drums or Deluxe Padtar, for up to four players.
* The **PDP Riffmaster** for PS5 and PS4 through its USB receiver, with whammy, solo frets and tilt.
* Singing with the console's or a headset's microphone. New in 0.26.0 and not yet tested on a console.
* Local saves, scores, calibration and Deluxe settings.

See [the changelog](docs/CHANGELOG.md) for each version and [the technical notes](docs/technical.md) for how it works.

### Known limits

* No online play, store, friends or leaderboards. Text entry accepts the suggested name.
* The band logo editor shows a black area. Fur shows its first layer only.
* Some screens hitch for a moment when they open.
* Your own `song.ini` and `.sng` songs do not load yet.
* Other USB guitars, drums and keyboards are not read directly.

## What you need

* A Switch 2 that runs libounce homebrew with full application memory. The game reserves 2.75 GiB.
* Rock Band 3 for Xbox 360 as a disc image, title ID `45410914`. The Games on Demand download is not supported.
* [Rock Band 3 Deluxe](https://rb3dx.milohax.org/downloads/) for Xbox 360, `RB3DX-Xbox.zip`. Its `default.xex` contains Title Update 5, the only program that this port supports. Tested with **r1805**, whose `default.xex` has this SHA-256: `6639ce25745505b598480499ca53b421fdec5604d813f5ee2c8152ecdad2a5ea`
* A PC with 64-bit Windows or Linux.

[The front page](../README.md#the-game-files) lists the versions that do not work.

## Build

**With the script.** `python switch2/make_game.py --iso YOUR_ISO --deluxe DELUXE_ZIP` does everything below, downloads ReXGlue by itself and leaves the two folders for the SD card in `build/my-game/sd-card`. `--help` lists its options.

**By hand.** These are the same steps, for changing the port.

Tools: Python 3.10 or newer, devkitA64 GCC 16.1.0, libounce, nacptool, elf2nro, the [OunceVK 20261123.1](https://github.com/ouncebrew/ouncevk/releases/tag/20261123.1) portlib and the [ReXGlue 0.10.1](https://github.com/rexglue/rexglue-sdk/releases/tag/v0.10.1) release. Run everything in the root of this repository and replace the words in capitals with your paths.

**1. The launcher.** This needs no game.

```sh
python switch2/tools/build.py --vulkan OUNCEVK_DIR --devkitpro DEVKITPRO_DIR --out build/nx2 --jobs 4
```

**2. Your game folder.**

```sh
python switch2/tools/prepare_assets.py --iso YOUR_ISO --deluxe DELUXE_ZIP --out build/local/rb3-game/game
```

Copy `build/local/rb3-game/game/default.xex` to `assets/default.xex`.

**3. The game.** The first command writes about 200 C++ files to `generated`. Compiling them takes a while. `--resume` continues after an interruption.

```sh
rexglue codegen band3_manifest.toml
python switch2/tools/build_guest.py --vulkan OUNCEVK_DIR --devkitpro DEVKITPRO_DIR --sdk REXGLUE_DIR --generated generated --out build/guest --host build/nx2/libband3_nx2_host.a -j 4 --resume
python switch2/tools/link_local.py --vulkan OUNCEVK_DIR --devkitpro DEVKITPRO_DIR --host build/nx2 --guest build/guest --out build/private
```

Copy `build/private/rb3nx2.nro` to `build/local/switch/`.

Git ignores `assets`, `generated` and `build`. Before you publish a change, run `python switch2/tools/check_source.py`. It looks for game files, translated code and private paths.

## Install

Copy the two folders in `build/local` to the root of the SD card: the program is `sdmc:/switch/rb3nx2.nro`, and all the rest is in `sdmc:/rb3-game`. To update, replace only `rb3nx2.nro`.

Versions before 0.28.0 lived in `sdmc:/switch/rb3nx2`. The first start of `sdmc:/switch/rb3nx2.nro` moves the `game`, `saves` and `songs` folders and `nx2.toml` from there to `sdmc:/rb3-game`, if that has no game and no saves yet. It renames them, so it takes no time. A program in a folder of its own, under any name, still keeps everything beside itself ([home.h](home.h)).

The console can also make the `game` folder itself. Put your disc image (`.iso`) and `RB3DX-Xbox.zip` into `sdmc:/rb3-game`, start RB3Nx2 and choose **Install game**. It checks both files first, among them that the program in the ZIP is the exact one that your NRO was made from. Then it copies the archives from the disc and unpacks Deluxe with its checksums. **B** stops, and the next install continues there. The program is written last, so a half install never starts. When it is done, **X** offers to delete the disc image and the ZIP, or only the disc image, and asks once more before it does. The card has to be exFAT and needs about 15 GB free until you delete the two files. `RB3DX-Xbox-CustomCharacters.zip` of r1805 has the same program and works in place of `RB3DX-Xbox.zip`. Keep one ZIP in the folder: with several, the first in the alphabet that fits is used.

1. Start **RB3Nx2**. In **Settings**, choose the instrument of each player and press **+** to save.
2. Choose **Play**. The first start creates the song cache and takes longer.
3. Press **+** in the city to join as Player 1, then follow the calibration.
4. Hold **+ and - together** to come back to the launcher.

The game can flash strongly. Stop if you are sensitive to that.

## Controls

| Note | Gamepad (Padtar) | Guitar |
| --- | --- | --- |
| Green | ZL | A |
| Red | L | B |
| Yellow | R | Y |
| Blue | ZR | X |
| Orange | A | L |
| Overdrive | - | - |
| Whammy | Left stick | ZR |

**Gamepad** plays like Deluxe's Padtar: each fret press strums. **Guitar** acts as the guitar accessory. With **Guitar strum** on **Tap** a fret press strums. On **Manual**, hold the frets and press Up or Down. For **Drums** the pads are B, Y, X, A and the kick is L or R.

### Change the controls

**Settings**, **P1 controls** shows which button plays each fret, pad, strum and the rest, for each player and instrument. Choose a line, press **A** and then the button you want. The two buttons trade places, so nothing gets lost. The five frets on the right show what the game gets. Press **+** to save. The launcher's own menus keep the standard buttons, and **+ and -** together always lead back to it.

**Blue and yellow swapped?** Press **X** on that screen. Guitars and adapters with [Santroller](https://github.com/Santroller/Santroller)'s firmware send these two the other way round in their Switch mode. If your guitar has a strum bar, also set **Guitar strum** to **Manual**.

### USB guitar

Plug the receiver into the console or the dock and turn the guitar on. It becomes Player 1 by itself. **Test controllers** shows the frets, strum bar, whammy and tilt.

| Riffmaster | Game |
| --- | --- |
| Frets, solo frets, strum bar | The same |
| Stick, left and right | Left and right in menus |
| Green, red | Confirm, back |
| Options | Start |
| Raise the neck, Share or stick click | Overdrive |

Overdrive also needs a meter that is at least half full. The tilt adapts to how you hold the guitar, so play a moment in your usual position first.

The receiver is also a USB headset, and the console sends its sound there. To change that, open the HOME Menu, **System Settings**, **Audio**, **Audio Output Source** and choose the speakers or the TV.

### Xbox 360 instruments

The port does not read these itself, and the console does not know them. What connects them has to make them look like a Switch controller. None of this has been tested with RB3Nx2:

* [OunceControl](https://github.com/rushinzz/OunceControl) for kaiHEN lists wired Xbox 360 controllers and the Xbox 360 wireless receiver. It names no guitars or drums. An Xbox 360 guitar sends its frets as A, B, Y, X and LB, so choose **Match Labels** there and **Guitar** here.
* An adapter that shows a guitar as a Pro Controller, such as the RetroCultMods [RCM 360 receiver](https://wiki.retrocultmods.com/adapters/rcm360-wireless-receiver/). Turn on **Pro Controller Wired Communication** in the console's settings.

A wireless instrument needs one of these receivers. It cannot connect to the console directly, because it doesn't use Bluetooth. Drums lose how hard you hit, and an adapter can put the pads on other buttons than this port expects. **P1 controls** changes that.

### Microphone

Turn on **Settings**, **Microphone** in the launcher, sing to check the meter and press **+** to save. In the game a second controller joins and picks Vocals. The game does not play your voice back. Speakers close to the console can leak into its microphone. A headset or the TV's sound avoids that.

## Files in `/rb3-game`

| Name | Purpose |
| --- | --- |
| `game` | Your game. Only **Install game** writes to it |
| A disc image and `RB3DX-Xbox.zip` | Only for **Install game**. Any `.iso` and `.zip` name works |
| `saves` | Profiles, scores and settings. Copy it to back it up |
| `nx2.toml` | The launcher's settings |
| `nx2-startup.log` | One section per start. Attach the last one to a report, after a look at what it contains |

An empty file with one of these names changes the next start: `cpu-only.flag` (no Vulkan), `no-usb-guitar.flag`, `no-saves.flag`, `no-previews.flag` (silent library), `serial-workers.flag` (audio on the game's core, as before 0.24.0), `native-track.flag` (no extra highway pictures) and `unlit.flag`.

## Tests

These need no game. `clang` and `clang++` have to be side by side.

```sh
python switch2/tools/check_source.py
python switch2/tests/frame_registers_test.py --cxx clang++
python switch2/tools/test_host.py --cc clang --out build/host
```

[The technical notes](docs/technical.md#verification-on-windows) describe the tests that run your own generated code on Windows.

## Licenses

GPL-2.0-only, see [LICENSE.md](../LICENSE.md), except where a file says otherwise. Bundled code and fonts keep their own licenses: [ReXGlue](vendor/rexglue/LICENSE), [aes_128](vendor/aes_128/LICENSE), [toml++](toml++/LICENSE), [libounce, libnx and mimalloc](licenses/libounce), [Archivo](assets/font/OFL.txt) (SIL Open Font License). The launcher's art is original and drawn by [launcher_art.py](tools/launcher_art.py).

Rock Band is a trademark of its owner. Nintendo Switch is a trademark of Nintendo. This project is not affiliated with or endorsed by Harmonix, MiloHax, PDP, Microsoft or Nintendo.
