<h1 align="center">RB3Nx2</h1>

<p align="center"><b>Rock Band 3, running natively on your Nintendo Switch 2.</b><br>Unofficial homebrew. Bring your own game.</p>

> [!TIP]
> **[Open the latest release](https://github.com/Hope-Goblin/RB3Nx2/releases/latest)** and download **`RB3Nx2-0.29.0-SD.zip`** under **Assets**.
> The SD ZIP includes the playable Switch 2 program. **No compilation required.** You'll need your own Xbox 360 disc image and one matching Rock Band 3 Deluxe ZIP.

## Install from the SD ZIP

Use a Switch 2 running kaiHEN and an exFAT SD card with **15 GB free**. If you're updating, [back up your saves and check the migration steps](#updating) before adding files.

1. **Extract the SD ZIP to the root of your card.** You should see `/switch/` and `/rb3-game/` side by side. Merge the `switch` folders if prompted.
2. **Copy both files into `/rb3-game/`**, next to `GAME FILES GO HERE.txt`. Use your Xbox 360 Rock Band 3 ISO and **one** [Xbox 360 Deluxe ZIP](https://rb3dx.milohax.org/downloads/) (tested with **r1805**). **Leave the Deluxe ZIP compressed.**
3. **Hold R** while starting an installed game to open the Homebrew Menu. Open **RB3Nx2**, choose **Install game** and press **A** when both files appear.
4. After installation, choose **Play**.

### Which folder do I use?

| Folder on the SD card | What goes there |
| --- | --- |
| `/rb3-game/` | Your two files, for example `Rock Band 3.iso` and `RB3DX-Xbox.zip`. |
| `/switch/` | The SD ZIP puts `rb3nx2.nro` here. Leave it in place. |

The new SD layout has not yet been tested on hardware.

![The launcher: the neck of a guitar with a light in five of its frets, and the menu Play, Game files, Settings, Test controllers, Quit](switch2/docs/launcher.jpg)

[What you need](#what-you-need) · [Tutorial](#tutorial) · [Updating](#updating) · [How to play](#how-to-play) · [Troubleshooting](#something-went-wrong)

## What you get

* **Whole songs at 1280x720**, close to 60 pictures per second, with the game's own notes, timing and scoring.
* **The PDP Riffmaster** for PS5 and PS4, through its USB receiver, with whammy, solo frets and tilt for overdrive.
* **Joy-Cons, Pro Controllers and gamepads** as a guitar or drums, for up to four players.
* **Singing** with the console's microphone or a headset. This is new and not yet tested on a console.
* **Your scores, bands and settings** saved on the SD card.

It is still in development. Guitar has had the most testing, and there is a list of [known limits](switch2/README.md#known-limits).

## What you need

### The game files

| File | Which version |
| --- | --- |
| Rock Band 3 disc image | Your own full **Xbox 360** disc image (`.iso`), about 7.8 GB. Title ID `45410914`. |
| [Rock Band 3 Deluxe](https://rb3dx.milohax.org/downloads/) | **Xbox 360**, tested with **r1805**. Choose `RB3DX-Xbox.zip` or `RB3DX-Xbox-CustomCharacters.zip`. |

The free Deluxe package includes Title Update 5. You don't need a separate update.
Use a Deluxe revision that matches your release of RB3Nx2. A newer Deluxe build may need a different program.

**Which ZIP do I extract?** Extract the **RB3Nx2 SD ZIP**. If the disc image is inside an archive, unpack that archive
to get the `.iso`. Leave the **Deluxe ZIP** intact so the console can install it.

**These will not work:**

| Version | Why |
| --- | --- |
| Rock Band 3 for PS3, Wii or DS | Different programs for different consoles. A PS3 disc image is also an `.iso`, of about 5.9 GB. The launcher tells you if you have that one |
| The Xbox 360 download, called "Games on Demand" | It is packed in another way. You need the disc image |
| Rock Band 3 without Deluxe, or with Title Update 4 or older | An older program that doesn't match |
| Rock Band 3 Deluxe for PS3 | Made for the PS3 version |
| Rock Band 1, 2, 4, Blitz, Beatles, Lego or Green Day | Other games |

Songs you bought as downloads have not been tested. Your own songs in `song.ini` or `.sng` format do not load yet.

### The rest

* A Nintendo Switch 2 running homebrew with kaiHEN and full application memory. The game reserves 2.75 GiB.
* An **exFAT SD card** with about **15 GB free during installation**. The ISO is larger than 4 GB.
* The **`-SD.zip`** file under [Release assets](https://github.com/Hope-Goblin/RB3Nx2/releases/latest). GitHub's source code archives are for the [optional source build](#optional-source-build).

## Tutorial

<a id="step-2-get-rb3nx2"></a>
<a id="step-4-copy-it-to-your-sd-card"></a>

### 1. Copy the Switch 2 program

Back up existing saves before updating. If your game is already installed, read [Updating](#updating) first.

Download the **`-SD.zip`** asset from the [release page](https://github.com/Hope-Goblin/RB3Nx2/releases/latest).
Extract its contents directly to the card, merging the `switch` folder. You should see `/switch/rb3nx2.nro`
and `/rb3-game/`. If the extractor created an extra folder named after the ZIP, move the two folders inside it
to the root of the card.

### 2. Add your game

Put both files in `/rb3-game/`. An installation with the standard Deluxe package should have these paths.

| SD card path | Purpose |
| --- | --- |
| `/switch/rb3nx2.nro` | Playable program included in the SD ZIP |
| `/rb3-game/Rock Band 3.iso` | Your Xbox 360 disc image. The filename may vary. |
| `/rb3-game/RB3DX-Xbox.zip` | The matching Xbox 360 Deluxe package, still zipped |

For experimental custom characters, use `RB3DX-Xbox-CustomCharacters.zip` in place of `RB3DX-Xbox.zip`.
Both r1805 packages use the same program. Keep only one Deluxe ZIP on the card.

### 3. Install on the console

1. Hold **R** while starting an installed game to open the Homebrew Menu with full application memory.
2. Open **RB3Nx2** and select **Install game**. Once the installer lists your ISO and Deluxe ZIP, press **A**. Wait for installation to finish.
3. You can now play or choose **Delete install files** to free space. At the confirmation screen, press **B** to keep both, **X** to delete only the ISO or **A** to delete both. Keep backup copies elsewhere in case you reinstall.
4. Leave `/rb3-game/game/` and `/rb3-game/saves/` on the card.

To do this part on a PC instead, see [Unpack the game yourself](#unpack-the-game-yourself).

<a id="step-5-play"></a>

### 4. Play

Choose **Settings**, set each player's instrument and press **+** to save. Choose **Play**.
The first launch takes longer while the game lists your songs. When you see the city, press **+** to join.

## Unpack the game yourself

**Install game** unpacks the ISO on the console. If you prefer, do it on a PC and copy only the finished game.
The ISO and the Deluxe ZIP then never go on the SD card, so about 7 GB of free space is enough.
You still need `/switch/rb3nx2.nro` from the SD ZIP and a matching Deluxe version (r1805 for 0.29.0).

**With the included script.** Install [Python 3.10 or newer](https://www.python.org/downloads/), download this repository
via **Code → Download ZIP** and extract it. No other tools are needed. In a terminal in the extracted folder, run

```sh
python switch2/tools/prepare_assets.py --iso "Rock Band 3.iso" --deluxe "RB3DX-Xbox.zip" --out game
```

with the paths of your own files. It checks both files, then makes a folder named `game`. Copy that folder to
`/rb3-game/` on the card.

**With an Xbox 360 ISO extractor**, such as [extract-xiso](https://github.com/XboxDev/extract-xiso):

1. Extract the ISO on your PC.
2. From its `gen` folder, copy `main_xbox.hdr` and **every** `main_xbox_*.ark` file to `/rb3-game/game/gen/`.
   Leave the disc's own `default.xex` out. It is the older program, without Title Update 5.
3. Extract the Deluxe ZIP into `/rb3-game/game/`. It adds `default.xex` and the two `gen/patch_xbox` files.

Either way, the card should end up like this:

```text
/switch/rb3nx2.nro
/rb3-game/game/default.xex              from Deluxe
/rb3-game/game/gen/main_xbox.hdr        from the disc
/rb3-game/game/gen/main_xbox_0.ark      from the disc, and all the other numbers
/rb3-game/game/gen/patch_xbox.hdr       from Deluxe
/rb3-game/game/gen/patch_xbox_0.ark     from Deluxe
```

Start RB3Nx2 and open **Game files** to check them, then choose **Play**. The script also writes `nx2-sizes.txt`,
which lets the launcher notice a part that is missing or cut short. Without it, only the first parts are checked.

## Updating

Back up your saves, then extract the latest SD ZIP over the existing folders. For an existing installation in
`/rb3-game/`, keep the game, scores and settings in place. Read the release notes for any Deluxe version changes.

**Before 0.28.0**, the game kept its files in `/switch/rb3nx2/`. To migrate that installation, keep the old folder
intact and launch the new `/switch/rb3nx2.nro` **before adding a game or restoring saves**. Automatic migration
requires both `/rb3-game/game/` and `/rb3-game/saves/` to be absent. If either is present, back up both locations
before making changes. Check your scores and bands in the new installation before removing any old files.

**Switching Deluxe editions?** Put the ISO and the other matching ZIP in `/rb3-game/`. Open **Game files** and press **Y** to reach the installer.
The installer copies only changed files. Remove experimental custom characters from your band before returning
to the standard edition to avoid a possible crash. Custom characters haven't been tested in RB3Nx2 yet.

To get release notifications, choose **Watch → Custom → Releases** at the top of this page.

## How to play

With a normal controller, choose **Gamepad** in the launcher's settings. Every button press plays the note, so there is nothing to strum.

| Note | Button |
| --- | --- |
| Green | ZL |
| Red | L |
| Yellow | R |
| Blue | ZR |
| Orange | A |
| Overdrive | - |

**Another layout?** In the version from this page's source, **Settings → P1 controls** changes every button. Are blue and yellow swapped on your guitar? Press **X** there. Version 0.28.0 doesn't have this yet.

**Do you have a Riffmaster?** Plug its receiver into the console or the dock and turn the guitar on. It becomes Player 1 by itself. Raise the neck for overdrive.

Hold **+ and -** together to go back to the launcher. **Test controllers** there shows every button you press. Drums, singing and the other controls are in [the full guide](switch2/README.md#controls).

The game can flash strongly. Stop if you are sensitive to that.

## Something went wrong

| What you see | What to do |
| --- | --- |
| The menu opens but songs won't play | Use `/switch/rb3nx2.nro` from an SD ZIP or your own build. Older launcher-only downloads can test controllers but can't play songs. |
| No supported Xbox game partition found | Check that the ISO is the full Xbox 360 disc image. The PS3 version also uses the `.iso` extension. |
| Title ID does not match Rock Band 3 | Check for Xbox 360 Title ID `45410914`. |
| Missing patch header or TU5 build stamp | Use the Xbox 360 version of Rock Band 3 Deluxe. |
| **Game files needed** | Open **Game files** to see what's missing. Check [the two input files](#2-add-your-game) and choose **Install game**. |
| **Install game** reports a different Deluxe revision | Use the matching ZIP for your release. Version 0.29.0 was tested with r1805. |
| Song previews cause problems | Create an empty file named `/rb3-game/no-previews.flag` and restart RB3Nx2. |
| The sound comes out of the guitar's receiver | In System Settings, open **Audio → Audio Output Source** and choose the speakers or TV. |

Still stuck? [Open an issue](https://github.com/Hope-Goblin/RB3Nx2/issues) and include the end of
`/rb3-game/nx2-startup.log`. Please leave game files out of the report.

## Questions

**Can I install without compiling?** Yes. The [latest SD ZIP](https://github.com/Hope-Goblin/RB3Nx2/releases/latest)
contains the playable `rb3nx2.nro`. Supply your Xbox 360 ISO and a compatible Deluxe ZIP. The console installs the game data.

**Are the songs included?** You supply the game and song data from your own disc and the Deluxe package.

**Where are my scores and bands?** Back up `/rb3-game/saves/` before changing cards or updating the port.

**Can I donate?** Please don't, there is nothing to donate to. If you like this port, consider donating to your local food bank instead. Call your grandma. Adopt a dog from the shelter. Smile at a stranger. The launcher suggests [something different](switch2/kind_words.h) each time you open it.

<a id="step-1-install-the-tools-on-your-pc"></a>
<a id="step-3-make-your-game"></a>

## Optional source build

<details>
<summary>Build a personal copy from source on Windows or Linux</summary>

Use these steps only if you want to build or change the port yourself. On Windows, `MAKE MY GAME.bat` runs step 3 for you.

1. Download the repository via **Code → Download ZIP** and extract to a short path such as `C:\RB3Nx2`.
   Allow about 15 GB free on a 64-bit PC.
2. Install [Python 3.10 or newer](https://www.python.org/downloads/) with Python on your PATH,
   [devkitPro](https://github.com/devkitPro/installer/releases/latest) with Switch Development, and
   the [Switch 2 tools](https://github.com/ouncebrew/ounce-devkit).
3. In a terminal at the repository root, run `python switch2/make_game.py`. Supply your Xbox 360 ISO and
   Deluxe ZIP when prompted. You can rerun the command after an interruption.
4. Copy the contents of the generated `build/my-game/sd-card/` to your card's root. This build already prepares
   your game data. Start with [Play](#4-play).

The [developer guide](switch2/README.md#build) lists tool versions and commands for manual builds.
Keep game-derived files out of source contributions.

To prepare only the game data, see [Unpack the game yourself](#unpack-the-game-yourself).

</details>

## For the curious

| | |
| --- | --- |
| [The full guide](switch2/README.md) | All controls, USB guitar, microphone, files, building by hand |
| [Changelog](switch2/docs/CHANGELOG.md) | What changed in each version |
| [How it works](switch2/docs/technical.md) | Renderer, timing, audio, input, tests |
| [Contributing](CONTRIBUTING.md) | How to help, and what never to upload |
| [The desktop version](docs/desktop.md) | slopband3 for Windows, Linux and macOS, by idio-sync |

`switch2` holds the port. Nearly everything else is slopband3 at [commit 19ee5b3](https://github.com/idio-sync/slopband3/tree/19ee5b3dd8af2bc5005a2d4ba23795de00fac858). `band3_functions.toml` and `band3_rb3dx.toml` list names and addresses of functions. They tell the translator where code starts in your copy and contain none of it.

## Thank you

RB3Nx2 is made by **HopeGoblin** and stands on the work of many others:

* [slopband3](https://github.com/idio-sync/slopband3) by idio-sync, the desktop version that this port starts from
* [band3_recomp](https://github.com/ihatecompvir/band3_recomp) by ihatecompvir, the original recompilation
* the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk), the translator and its runtime
* [Rock Band 3 Deluxe](https://github.com/hmxmilohax/rock-band-3-deluxe) by MiloHax
* [PlasticBand](https://github.com/TheNathannator/PlasticBand) by TheNathannator, the instrument documentation
* libounce and [OunceVK](https://github.com/ouncebrew/ouncevk) by ouncebrew
* everyone in [slopband3's own list](docs/desktop.md#credits)

Please do not ask those projects for help with this port. Like slopband3 itself, most of the port's code was written by an AI, Claude, under a person's direction and tested by that person on the console.

## License

[GPL-2.0](LICENSE.md). Bundled libraries and fonts keep their own licenses, see [the list](switch2/README.md#licenses).

Rock Band is a trademark of its owner, and Nintendo Switch is a trademark of Nintendo. This project is not affiliated with or endorsed by Harmonix, MiloHax, PDP, Microsoft or Nintendo.
