#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Fail if the source tree holds something that must not be published: game or
Deluxe files, translated code, a console executable, keys, or private paths.

    python switch2/tools/check_source.py [FOLDER]

In a Git checkout it reads the files that Git tracks or would add. Elsewhere it
reads every file. It cannot judge pictures or sound, so it lists new ones.
"""
import re
import subprocess
import sys
from pathlib import Path

NAMES = re.compile(
    r"(\.(xex|xexp|ark|hdr|iso|nro|nso|nsp|xci|elf|pdb|milo(_\w+)?|bik|xma|mogg|rba|con|pkg|dtb|dta|log|rgba|keys|toml\.bak)|"
    r"_xbox|_ps3|_wii|(^|/)(prod|title)\.keys|(^|/)nx2(-startup)?\.(log|toml)|(^|/)nx2-sizes\.txt)$", re.I)
FOLDERS = re.compile(r"(^|/)(generated|assets/gen|game/gen|saves|private\d*|local\d*)/")
MAGIC = {b"XEX2": "Xbox 360 executable", b"XEX1": "Xbox 360 executable", b"CON ": "Xbox 360 package",
         b"LIVE": "Xbox 360 package", b"PIRS": "Xbox 360 package", b"BIKi": "Bink movie", b"PMF0": "movie",
         b"\x7fELF": "executable", b"MZ\x90\0": "Windows executable", b"NSO0": "console executable",
         b"\xaf\xde\xbe\xca": "Milo file", b"\xaf\xde\xbe\xcb": "Milo file", b"\xaf\xde\xbe\xcc": "Milo file",
         b"\xaf\xde\xbe\xcd": "Milo file"}
# Generated functions hold their PowerPC labels. Hand-written hooks have none.
TRANSLATED = re.compile(rb"^\s*loc_8[0-9A-F]{7}:", re.M)
PRIVATE = [
    (re.compile(rb"[A-Za-z]:[\\/]+Users[\\/]+(?!(<|you|name|user|public|me|alice|bob|sam|someone|test|example|player|x)\b)[\w.-]+", re.I), "a user folder"),
    (re.compile(rb"/(?:home|Users)/(?!(<|you|name|user|runner|me|alice|bob|sam|someone|test|example|player|deck|x)\b)[a-z][\w.-]+/", re.I), "a home folder"),
    (re.compile(rb"\bftp://(?:[^\s/]*@)?\d+\.\d+\.\d+\.\d+", re.I), "an FTP address"),
    (re.compile(rb"-----BEGIN [A-Z ]*PRIVATE KEY-----|\bgh[pousr]_[A-Za-z0-9]{30,}|\bAKIA[0-9A-Z]{16}\b"), "a key")]
MEDIA = {".png", ".jpg", ".jpeg", ".ico", ".gif", ".webp", ".ogg", ".wav", ".mp3", ".m4a", ".mp4", ".webm", ".mkv",
         ".ttf", ".otf", ".bin", ".dat", ".zip", ".7z"}
# Checked by hand. The clips are test signals: clicks, colors and one still picture.
KNOWN_MEDIA = {
    "band3.ico", "src/ThirdParty/montserrat/Montserrat-ExtraBold.ttf", "src/ThirdParty/montserrat/Montserrat-SemiBold.ttf",
    "switch2/assets/font/Archivo-Text.ttf", "switch2/assets/font/Archivo-Strong.ttf", "switch2/assets/font/Archivo-Title.ttf", "switch2/assets/icon.jpg", "switch2/assets/logo.png",
    "switch2/assets/fret_0.jpg", "switch2/assets/fret_1.jpg", "switch2/assets/fret_2.jpg", "switch2/assets/fret_3.jpg",
    "switch2/assets/fret_4.jpg", "switch2/assets/stage_a.jpg", "switch2/assets/stage_b.jpg", "switch2/docs/launcher.jpg",
    "tests/data/music_video_red_blue.mp4", "tests/data/music_video_red_blue.webm", "tests/data/music_video_red_blue_av1.mkv",
    "tests/data/still_picture.mp4", "tests/data/sync_clicks.webm", "tests/data/sync_clicks_late.m4a"}
KNOWN_NAMES = {"tests/data/sync_clicks.mogg", "tools/gh2/smoke/probe_meshes.dta", "tools/gh2/smoke/probe_names.dta"}
# These test the code that removes user folders from reports.
MADE_UP_PATHS = {"tests/hub_model_test.cpp", "tests/issue_report_test.cpp"}
LARGE = 6 << 20


def files(root):
    try:
        out = subprocess.run(["git", "-C", str(root), "ls-files", "-z", "-co", "--exclude-standard"],
                             check=True, capture_output=True).stdout
        names = [n.decode() for n in out.split(b"\0") if n]
        if names:
            return sorted({n for n in names if (root / n).is_file()})
    except (OSError, subprocess.CalledProcessError):
        pass
    return sorted(p.relative_to(root).as_posix() for p in root.rglob("*") if p.is_file() and ".git" not in p.parts)


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]).resolve()
    problems, names = [], files(root)
    for name in names:
        path = root / name
        data = path.read_bytes()
        def problem(text): problems.append(f"{name}: {text}")
        if NAMES.search(name) and name not in KNOWN_NAMES:
            problem("a game, console or log file by its name")
        if FOLDERS.search(name):
            problem("in a folder for private files")
        if len(data) > LARGE:
            problem(f"{len(data) >> 20} MiB, larger than any source file here")
        if data[:4] in MAGIC:
            problem(MAGIC[data[:4]])
        if len(data) > 20 and data[16:20] == b"NRO0":
            problem("console executable")
        if path.suffix.lower() in MEDIA and name not in KNOWN_MEDIA:
            problem("a picture, sound, font or data file that nobody listed in this script")
        if name == "switch2/tools/check_source.py":
            continue
        if path.suffix in (".c", ".cpp", ".h", ".inc") and len(TRANSLATED.findall(data)) > 2:
            problem("translated game code")
        for pattern, what in PRIVATE[2:] if name in MADE_UP_PATHS else PRIVATE:
            if found := pattern.search(data):
                line = data.count(b"\n", 0, found.start()) + 1
                problem(f"line {line} has {what}")
    for text in problems:
        print(text)
    print(f"{'FAIL' if problems else 'PASS'}  {len(names)} files, {len(problems)} problems")
    return bool(problems)


if __name__ == "__main__":
    sys.exit(main())
