<h1 align="center">RB3Nx2</h1>

<p align="center"><b>Rock Band 3, running natively on your Nintendo Switch 2.</b><br>Unofficial homebrew. Bring your own game.</p>

![The launcher: the neck of a guitar with a light in five of its frets, and the menu Play, Game files, Settings, Test controllers, Quit](switch2/docs/launcher.jpg)

Welcome! If you still have Rock Band 3 for the Xbox 360, this project lets you play it on a Switch 2. It is not an emulator. A script on your PC translates your own copy of the game into a real Switch 2 program, and you copy the result to your SD card.

You don't need to know how to program. If you can install a few things on a PC and copy a folder, you can do this.

**In a hurry?** [What you need](#what-you-need) · [Tutorial](#tutorial) · [How to play](#how-to-play) · [Something went wrong](#something-went-wrong)

## What you get

* **Whole songs at 1280x720**, close to 60 pictures per second, with the game's own notes, timing and scoring.
* **The PDP Riffmaster** for PS5 and PS4, through its USB receiver, with whammy, solo frets and tilt for overdrive.
* **Joy-Cons, Pro Controllers and gamepads** as a guitar or drums, for up to four players.
* **Singing** with the console's microphone or a headset. This is new and not yet tested on a console.
* **Your scores, bands and settings** saved on the SD card.

It is still in development. Guitar has had the most testing, and there is a list of [known limits](switch2/README.md#known-limits).

## What you need

### The game files

You need exactly these two. This project can't give you either of them.

| | Which version | Where it comes from |
| --- | --- | --- |
| **1. Rock Band 3** | **Xbox 360**, the full disc game, as a disc image (`.iso`). Its title ID is `45410914` | A copy of your own disc |
| **2. Rock Band 3 Deluxe** | **Xbox 360**, the **Main Download**. The file is called `RB3DX-Xbox.zip`. RB3Nx2 is tested with version **r1805** | Free, from [the Deluxe website](https://rb3dx.milohax.org/downloads/) |

Rock Band 3 Deluxe is a free upgrade made by fans. It is required here, because RB3Nx2 is built around its version of the game program. It already includes the official Title Update 5, so there is no update to find or install yourself.

**In which form?**

| You have | Accepted | What to do with it |
| --- | --- | --- |
| **The disc image** (`.iso`), about 7.8 GB | **Yes** | Give it to `make_game.py`, or put it on the SD card and choose **Install game** |
| **The Deluxe ZIP** | **Yes, still zipped** | The same. Don't unpack it |
| The disc image inside a `.7z`, `.zip` or `.rar` | After unpacking | Unpack it, so that you have the `.iso` |
| The disc's files in a folder | By hand | The build needs the `.iso`. On the SD card, copy `gen/main_xbox*` from the disc into `rb3-game/game/gen`, then unpack the Deluxe ZIP into `rb3-game/game` |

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

* **A Switch 2 that runs homebrew**, with a homebrew menu that can use all of the console's application memory. The game needs 2.75 GB of it.
* **About 7 GB free on the SD card.**
* **A PC with 64-bit Windows** and about 15 GB of free space. Linux works too.
* **About an hour**, most of it waiting for the PC.

## Tutorial

You do steps 1 to 4 only once.

### Step 1. Install the tools on your PC

1. Install [Python](https://www.python.org/downloads/). On the first screen of the installer, tick **Add python.exe to PATH**.
2. Install [devkitPro](https://github.com/devkitPro/installer/releases/latest). Keep **Switch Development** ticked. This is the free toolkit that homebrew for the Switch is made with.
3. Add the Switch 2 parts. Open the Start menu, look for **MSYS2** in the devkitPro folder and open it. Copy this line into the black window and press Enter:

   ```sh
   curl -fsSLO https://raw.githubusercontent.com/ouncebrew/ounce-devkit/main/install.sh && sh install.sh
   ```

   It comes from [ounce-devkit](https://github.com/ouncebrew/ounce-devkit). When it is finished you can close the window.

### Step 2. Get RB3Nx2

At the top of this page, choose **Code**, then **Download ZIP**. Unpack it somewhere with a short path, such as `C:\RB3Nx2`.

### Step 3. Make your game

1. Open the folder that you unpacked. Click its address bar at the top, type `cmd` and press Enter. A black window opens.
2. Type this and press Enter:

   ```sh
   python switch2/make_game.py
   ```

3. It asks for your disc image. Drag the `.iso` file onto the window and press Enter.
4. It asks for Deluxe. Drag `RB3DX-Xbox.zip` onto the window and press Enter.

Now it works by itself. It copies the game files, translates the game, compiles it and puts everything in one folder. The fourth of its five parts takes the longest, up to half an hour on a small PC. If you have to stop, close the window and run the same command later. It goes on from where it was.

At the end it says **Done!** and shows you a folder called `sd-card`, with two folders in it: `switch` and `rb3-game`.

> [!IMPORTANT]
> The finished `rb3nx2.nro` contains code from your copy of the game. Keep it for yourself and don't upload it anywhere.

### Step 4. Copy it to your SD card

Copy what is inside `sd-card` to the root of your SD card. It should look like this:

```
SD card
├── switch
│   └── rb3nx2.nro
└── rb3-game
    └── game
        ├── default.xex
        └── gen
            ├── main_xbox.hdr
            ├── main_xbox_0.ark  (and more, up to 9)
            ├── patch_xbox.hdr
            └── patch_xbox_0.ark
```

**Later, on an empty SD card,** you don't need the PC steps again. Keep three files somewhere safe: your `rb3nx2.nro`, your disc image and your `RB3DX-Xbox.zip`. Copy `rb3nx2.nro` into the `switch` folder. Paste the other two into `/rb3-game`, at the root of the card, start RB3Nx2 and choose **Install game**. If there is no `rb3-game` folder yet, make it, or start RB3Nx2 once and it does. The console makes the `game` folder by itself. When it is done you can delete the disc image and the ZIP from the card.

This needs a card formatted as exFAT, because the disc image is larger than 4 GB, and about 15 GB of free space while it installs. A new version of Deluxe needs a new `rb3nx2.nro`, so keep the ZIP that you made yours with.

**Deluxe with custom characters** (`RB3DX-Xbox-CustomCharacters.zip`) installs in the same way, in place of `RB3DX-Xbox.zip`. The one of r1805 has the same game program, so the same `rb3nx2.nro` works with both. Put only one of the two ZIPs on the card. To change over later, put the other ZIP and the disc image on the card and choose **Install game** again: it only copies what is different. Deluxe calls these characters experimental, and they have not been tried in RB3Nx2 yet. Before you go back to the normal ZIP, take them off your band, or the game may crash.

Your scores and bands are in `/rb3-game/saves`. Copy it before you wipe a card.

**Did you have a version before 0.28.0?** It kept everything in `switch/rb3nx2`. Put the new `rb3nx2.nro` straight into `switch` and start it: it moves your game, scores and settings to `/rb3-game` by itself, in a moment. Then delete what is left of the old folder. If you prefer everything in one folder, put the new program over the old one, and it all stays where it is.

### Step 5. Play

1. Open the homebrew menu on your Switch 2 and start **RB3Nx2**.
2. Choose **Settings** and set the instrument of each player. Press **+** to save.
3. Choose **Play**. The first start is slower, because the game makes a list of its songs.
4. When you see the city, press **+** to join.

That's it. Have fun!

**A new version came out?** To hear about it, choose **Watch**, **Custom**, **Releases** at the top of this page. Then do steps 2 and 3 again, then replace only `rb3nx2.nro` on the SD card. `/rb3-game` can stay.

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

**Do you have a Riffmaster?** Plug its receiver into the console or the dock and turn the guitar on. It becomes Player 1 by itself. Raise the neck for overdrive.

Hold **+ and -** together to go back to the launcher. **Test controllers** there shows every button you press. Drums, singing and the other controls are in [the full guide](switch2/README.md#controls).

The game can flash strongly. Stop if you are sensitive to that.

## Something went wrong

| What you see | What to do |
| --- | --- |
| `python` is not recognized | Install Python again and tick **Add python.exe to PATH** |
| devkitPro was not found, or libounce or OunceVK is missing | Do step 1 again, and the MSYS2 line last |
| No supported Xbox game partition found | That `.iso` is not a full Xbox 360 disc image |
| Title ID does not match Rock Band 3 | It is a different game |
| Update does not have the TU5 build stamp, or Missing patch header | The ZIP is not the Xbox 360 version of Deluxe |
| "This Deluxe version is not the tested one" | Deluxe has been updated since. It may work. If it doesn't, please [open an issue](../../issues) |
| The launcher says **Game files needed** | Choose **Install game**, or compare your SD card with the picture in step 4. **Game files** shows what is missing |
| **Install game** says that the ZIP is another version of Deluxe | Use the ZIP that you made your `rb3nx2.nro` with, or do steps 2 and 3 again with the new one |
| The sound comes out of the guitar's receiver | On the console, open System Settings, Audio, **Audio Output Source** and choose the speakers or the TV |

Still stuck? [Open an issue](../../issues) and add the end of `nx2-startup.log`, which is in `/rb3-game` on your SD card. Please never attach game files.

## Questions

**Can I download it ready to play?** No, and please don't ask others for it. The finished program contains the game's code, so everyone makes their own. Any launcher on the [Releases page](../../releases) comes without the game. It shows the menu and tests your controllers, but it can't play songs.

**Does this project contain any of the game?** No. There is no program, song, artwork or translated code of Rock Band 3 or Rock Band 3 Deluxe in it.

**Can I donate?** Please don't, there is nothing to donate to. If you like this port, consider donating to your local food bank instead. Call your grandma. Adopt a dog from the shelter. Smile at a stranger. The launcher suggests [something different](switch2/kind_words.h) each time you open it.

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
