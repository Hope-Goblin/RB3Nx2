# Contributing to RB3Nx2

Thank you for looking. Reports from real consoles help most, because the tests on a PC cannot measure frame pacing, sound or input feel.

## Never upload

* game files: `default.xex`, `.ark`, `.hdr`, `.mogg`, `.milo`, a disc image or a Deluxe archive
* anything from `generated`, `assets` or `build`, or a playable NRO. They contain translated game code
* keys, account data or a log with private paths

Issues and pull requests with such files are closed and the files removed. Before you commit, run

```sh
python switch2/tools/check_source.py
```

It looks for game files, translated code and private paths. The same check runs on every push.

## Reporting a problem

Use the **Switch 2 problem** form. The last section of `nx2-startup.log`, which is in `/rb3-game` on the SD card, answers most questions. Say what you played: song, instrument, difficulty, handheld or docked, and which controller.

## Changing code

* The game keeps its own logic, charts, timing windows and scoring. The picture stays at 1280x720.
* A hook into the game checks what it relies on and falls back to the original code when something looks different. [The technical notes](switch2/docs/technical.md) explain how.
* Measure first. The log has counters for almost everything, and `python switch2/tests/menu_trace.py nx2-startup.log` sums them up.
* Add a test for what you change. These run without a game:

```sh
python switch2/tools/test_host.py --cc clang --out build/host
python switch2/tests/frame_registers_test.py --cxx clang++
python switch2/tests/local_registers_test.py
```

* Files outside `switch2` belong to slopband3. Changes that help the desktop version too are better sent [there](https://github.com/idio-sync/slopband3).

New code is GPL-2.0-only, like the rest. Say so in your pull request if an AI wrote part of it. Most of this port was made that way, and it is fine as long as you tested it.
