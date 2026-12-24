<h1 align="center">RB3Nx2</h1>

<p align="center"><b>Rock Band 3, running natively on your Nintendo Switch 2.</b><br>Unofficial homebrew. Bring your own game.</p>

![The launcher: the neck of a guitar with a light in five of its frets, and the menu Play, Game files, Settings, Test controllers, Quit](switch2/docs/launcher.jpg)

RB3Nx2 turns your own copy of the Xbox 360 game into a native Switch 2 program. It is not an emulator. The game's code is translated ahead of time and compiled for the console's processor, and a new Vulkan renderer draws it.

## What it does

* **Whole songs at 1280x720**, close to 60 pictures per second, with the game's own charts, timing windows and scoring.
* **The PDP Riffmaster for PS5 and PS4** through its USB receiver, with whammy, solo frets and tilt for overdrive (tilt is new in 0.26.0).
* **Joy-Cons, Pro Controllers and gamepads** as a guitar, drums or a Padtar, for up to four players.
* **Singing** with the console's microphone or a headset. New in 0.26.0 and not yet tested on a console.
* **Your saves on the SD card**: scores, bands, calibration and Rock Band 3 Deluxe settings.
* **A launcher** that checks your files and lets you try every fret before you play.

It is a development version. [Known limits](switch2/README.md#known-limits) lists what is missing.

## Get started

There is no ready download, and there will not be one here. A playable program contains translated code of the game, so you build it from your own disc and keep it to yourself. This repository has no executable, archive, song, artwork or translated code of Rock Band 3 or Rock Band 3 Deluxe.

You need a Switch 2 that runs homebrew, your own Xbox 360 copy of Rock Band 3, the free Rock Band 3 Deluxe update and a PC. **[Build, install and play](switch2/README.md)** has every step.

## Support this project

Please don't. There is nothing to donate to.

If you like this port, consider donating to your local food bank instead. Call your grandma. Adopt a dog from the shelter. Smile at a stranger. The launcher suggests [something different](switch2/kind_words.h) each time you open it.

## Learn more

| | |
| --- | --- |
| [Build, install and play](switch2/README.md) | What you need, each step, controls, USB guitar, microphone |
| [Changelog](switch2/docs/CHANGELOG.md) | What changed in each version |
| [How it works](switch2/docs/technical.md) | Renderer, frame pacing, audio, input, tests |
| [Contributing](CONTRIBUTING.md) | How to help, and what never to upload |
| [The desktop version](docs/desktop.md) | slopband3 for Windows, Linux and macOS, by idio-sync |

`switch2` holds the port: the launcher, the console services, the Vulkan renderer (`gpu`), the hooks into the game (`guest`), tools and tests. Nearly everything else is slopband3 at [commit 19ee5b3](https://github.com/idio-sync/slopband3/tree/19ee5b3dd8af2bc5005a2d4ba23795de00fac858). `band3_functions.toml` and `band3_rb3dx.toml` list names and addresses of functions. They tell the recompiler where code starts in your copy and contain none of it.

## Credits

RB3Nx2 is made by **HopeGobling** and stands on the work of many others:

* [slopband3](https://github.com/idio-sync/slopband3) by idio-sync, the desktop version that this port starts from
* [band3_recomp](https://github.com/ihatecompvir/band3_recomp) by ihatecompvir, the original recompilation
* the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk), the recompiler and its runtime
* [Rock Band 3 Deluxe](https://github.com/hmxmilohax/rock-band-3-deluxe) by MiloHax
* [PlasticBand](https://github.com/TheNathannator/PlasticBand) by TheNathannator, the instrument documentation
* libounce and [OunceVK](https://github.com/ouncebrew/ouncevk) by ouncebrew
* everyone in [slopband3's own list](docs/desktop.md#credits)

Please do not ask those projects for help with this port. Like slopband3 itself, most of the port's code was written by an AI, Claude, under a person's direction and tested by that person on the console.

## License

[GPL-2.0](LICENSE.md). Bundled libraries and fonts keep their own licenses, see [the list](switch2/README.md#licenses).

Rock Band is a trademark of its owner. Nintendo Switch is a trademark of Nintendo. This project is not affiliated with or endorsed by Harmonix, MiloHax, PDP, Microsoft or Nintendo.
