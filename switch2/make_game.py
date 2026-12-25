#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Makes your own RB3Nx2 folder from your disc image and the Deluxe ZIP.

Run it without options and it asks for both files:

    python switch2/make_game.py

It can be stopped and started again. Finished steps are not repeated.
"""
import argparse
import hashlib
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import time
import urllib.request
import zipfile

NX = Path(__file__).resolve().parent
ROOT = NX.parent
SDK = "0.10.1"
SDK_URL = "https://github.com/rexglue/rexglue-sdk/releases/download/v" + SDK + "/rexglue-sdk-" + SDK + "-"
SDK_SHA = {
    "win-amd64": "26dbcd19e6976a7ad349917bffc58c1a0f21ad43d71a963d16b623c8e70d1f4d",
    "linux-amd64": "4a6feb3da8d4dbb49fe21434a623de6d02961d9d0c9be5ccbaadb808aca2a11b",
}
# default.xex of Rock Band 3 Deluxe r1805, which the port is tested with.
TESTED = "6639ce25745505b598480499ca53b421fdec5604d813f5ee2c8152ecdad2a5ea"
CONFIG = ("band3_manifest.toml", "band3_functions.toml", "band3_rb3dx.toml", "band3_midasm_hooks.toml")


class Problem(Exception):
    """Something the player can put right. Shown without a traceback."""


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as file:
        while block := file.read(1 << 20):
            digest.update(block)
    return digest.hexdigest()


def ask(question, endings):
    """Asks for a file. Dropping it on the window pastes its path, often in quotes."""
    while True:
        try:
            answer = input(question + "\n> ").strip().removeprefix("& ").strip("\"' ")
        except EOFError:
            raise Problem("Give both files as options: --iso and --deluxe.") from None
        path = Path(answer).expanduser()
        if answer and path.is_file() and path.suffix.lower() in endings:
            return path
        print("That is not a " + " or ".join(endings) + " file. Try again.\n")


def find_devkitpro(given):
    places = [given] if given else [os.environ.get("DEVKITPRO"), "C:/devkitPro", "/opt/devkitpro"]
    for place in filter(None, places):
        if (Path(place) / "devkitA64").is_dir():
            return Path(place).resolve()
    raise Problem("devkitPro was not found. Install it (step 1 of the tutorial), "
                  "or say where it is with --devkitpro FOLDER.")


def check_tools(devkit, vulkan):
    if not (devkit / "libounce/lib/libounce.a").is_file():
        raise Problem("libounce, the Switch 2 library, is missing. Run install.sh of ounce-devkit "
                      "(step 1 of the tutorial).")
    if not (vulkan / "lib/libouncevk.a").is_file():
        raise Problem("OunceVK, the Switch 2 graphics library, is missing. Run install.sh of ounce-devkit "
                      "(step 1 of the tutorial).")


def get_sdk(work):
    if platform.machine().lower() not in ("amd64", "x86_64") or sys.platform not in ("win32", "linux"):
        raise Problem("The translation needs Windows or Linux on an Intel or AMD processor.")
    name = "win-amd64" if os.name == "nt" else "linux-amd64"
    folder = work / "rexglue" / name
    tool = folder / "bin" / ("rexglue.exe" if os.name == "nt" else "rexglue")
    if tool.is_file():
        return folder, tool
    archive = work / (name + ".zip")
    if not archive.is_file() or sha256(archive) != SDK_SHA[name]:
        print("    Downloading ReXGlue " + SDK + " from GitHub", flush=True)
        urllib.request.urlretrieve(SDK_URL + name + ".zip", archive)
        if sha256(archive) != SDK_SHA[name]:
            archive.unlink()
            raise Problem("The ReXGlue download is damaged. Run this again.")
    temporary = work / "rexglue.part"
    shutil.rmtree(temporary, ignore_errors=True)
    with zipfile.ZipFile(archive) as z:
        z.extractall(temporary)
    if os.name != "nt":
        (temporary / name / "bin/rexglue").chmod(0o755)
    shutil.rmtree(work / "rexglue", ignore_errors=True)
    temporary.rename(work / "rexglue")
    archive.unlink()
    return folder, tool


class Steps:
    def __init__(self, work, total):
        self.work, self.total, self.now = work, total, 0

    def title(self, text):
        self.now += 1
        print(f"\n[{self.now}/{self.total}] {text}", flush=True)

    def run(self, name, *command, cwd=ROOT, progress=None):
        """Runs a tool with its output in a log, and shows the end of it if it fails."""
        log = self.work / (name + ".log")
        start = time.monotonic()
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", PYTHONUTF8="1")
        with log.open("w", encoding="utf-8", errors="replace") as out:
            tool = subprocess.Popen(list(map(str, command)), cwd=cwd, env=env, stdout=out, stderr=subprocess.STDOUT)
            try:
                while True:
                    try:
                        tool.wait(30)
                        break
                    except subprocess.TimeoutExpired:
                        minutes = int(time.monotonic() - start) // 60
                        state = progress() if progress else ""
                        print(f"\r    Working, {minutes} min{state}   ", end="", flush=True)
            except BaseException:
                tool.kill()
                tool.wait()
                raise
        print("\r" + " " * 60 + "\r", end="")
        if tool.returncode:
            tail = log.read_text(encoding="utf-8", errors="replace").splitlines()[-12:]
            raise Problem("This step failed. The last lines were:\n\n    " + "\n    ".join(tail) +
                          f"\n\nThe whole log is {log}")
        print(f"    Done in {(time.monotonic() - start) / 60:.0f} min", flush=True)


def main():
    cli = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_argument("--iso", type=Path, help="your Xbox 360 disc image of Rock Band 3")
    cli.add_argument("--deluxe", type=Path, help="RB3DX-Xbox.zip")
    cli.add_argument("--devkitpro", help="devkitPro's folder, if it is not found by itself")
    cli.add_argument("--vulkan", type=Path, help="OunceVK's folder, if it is not in devkitPro")
    cli.add_argument("--out", type=Path, default=ROOT / "build/my-game")
    cli.add_argument("-j", "--jobs", type=int, help="files to compile at once")
    args = cli.parse_args()
    if sys.version_info < (3, 10):
        raise Problem("Python 3.10 or newer is needed.")
    jobs = args.jobs or max(1, min(os.cpu_count() or 2, 8))
    print("RB3Nx2: your own copy of the game becomes a Switch 2 program.\n"
          "Everything stays on this PC. Do not share the result, it contains the game's code.")
    devkit = find_devkitpro(args.devkitpro)
    vulkan = (args.vulkan or devkit / "portlibs/switch2").expanduser().resolve()
    check_tools(devkit, vulkan)

    work = args.out.expanduser().resolve()
    ready = work / "sd-card"
    game = ready / "rb3-game/game"
    private = work / "translation"
    (ready / "switch").mkdir(parents=True, exist_ok=True)
    game.parent.mkdir(exist_ok=True)
    if (work / "rb3nx2/game").is_dir() and not game.is_dir():
        (work / "rb3nx2/game").rename(game)  # made by a version before 0.28.0
    (private / "assets").mkdir(parents=True, exist_ok=True)
    tools = NX / "tools"
    common = ("--devkitpro", devkit, "--vulkan", vulkan)
    steps = Steps(work, 5)

    steps.title("Copying the game files out of your disc image and the Deluxe ZIP")
    if game.is_dir():
        print("    Already there")
    else:
        iso = args.iso or ask("Drop your Rock Band 3 disc image (.iso) here and press Enter.", (".iso",))
        deluxe = args.deluxe or ask("Now drop RB3DX-Xbox.zip here and press Enter.", (".zip",))
        steps.run("1-game", sys.executable, tools / "prepare_assets.py", "--iso", iso.expanduser().resolve(),
                  "--deluxe", deluxe.expanduser().resolve(), "--out", game)
    xex = game / "default.xex"
    stamp = sha256(xex)
    if stamp == TESTED:
        print("    This is Deluxe r1805, the version RB3Nx2 is tested with")
    else:
        print("    This Deluxe version is not the tested one (r1805). It may still work")

    steps.title("Translating the game's code for the Switch 2")
    sdk, rexglue = get_sdk(work)
    inputs = hashlib.sha256((stamp + "".join(sha256(ROOT / name) for name in CONFIG)).encode()).hexdigest()
    finished = private / "finished.txt"
    if finished.is_file() and finished.read_text() == inputs:
        print("    Already there")
    else:
        finished.unlink(missing_ok=True)
        shutil.rmtree(private / "generated", ignore_errors=True)
        shutil.copyfile(xex, private / "assets/default.xex")
        for name in CONFIG:
            shutil.copyfile(ROOT / name, private / name)
        steps.run("2-translation", rexglue, "codegen", "band3_manifest.toml", cwd=private)
        finished.write_text(inputs)

    steps.title("Building the launcher")
    steps.run("3-launcher", sys.executable, tools / "build.py", *common, "--out", work / "launcher", "-j", jobs)

    steps.title("Compiling the game. This is the long one, so get a coffee")
    parts = len(list((private / "generated").glob("*.cpp")))

    def compiled():
        # Each finished part gets its stamp last.
        count = sum(1 for stamp in (work / "compiled").glob("band3_*.sha256") if stamp.stat().st_size)
        return f", part {count} of {parts}" if parts else ""

    steps.run("4-compile", sys.executable, tools / "build_guest.py", *common, "--sdk", sdk,
              "--generated", private / "generated", "--out", work / "compiled",
              "--host", work / "launcher/libband3_nx2_host.a", "-j", jobs, "--resume",
              progress=compiled)

    steps.title("Putting it together")
    steps.run("5-link", sys.executable, tools / "link_local.py", *common, "--host", work / "launcher",
              "--guest", work / "compiled", "--out", work / "linked")
    shutil.copyfile(work / "linked/rb3nx2.nro", ready / "switch/rb3nx2.nro")
    print(f"\nDone! Copy the two folders in here to the root of your SD card:\n\n    {ready}\n")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit("\nStopped. Run it again to go on from here.")
    except Problem as problem:
        sys.exit("\n" + str(problem))
    except OSError as problem:
        sys.exit(f"\nStopped. {problem}")
