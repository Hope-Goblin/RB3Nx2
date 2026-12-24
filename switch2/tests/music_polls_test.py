#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate coordinated TU5 music changes against a local generated tree."""
import argparse
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import music_polls


def check(ok, detail):
    if not ok:
        raise ValueError(detail)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("generated", type=Path)
    args = parser.parse_args()
    files = sorted(args.generated.glob("band3_recomp.*.cpp"))
    found = {}
    for i, path in enumerate(files):
        music_polls.collect(path.read_text(encoding="utf8"), found, i)
    check(found.keys() == music_polls.SIGNATURES.keys(), "Incomplete reader")
    with tempfile.TemporaryDirectory() as scratch:
        out = Path(scratch)
        for name, (i, body) in found.items():
            # A single unknown function must disable the entire set.
            for altered in (False, True):
                changed = dict(found)
                if altered:
                    changed[name] = i, body + " "
                else:
                    del changed[name]
                copies = list(files)
                check(not music_polls.apply(copies, out, changed), "Mismatch accepted")
                check(files == copies and not list(out.iterdir()), "Partial modification")
        copies = list(files)
        check(music_polls.apply(copies, out, found), "Expected TU5 reader")
        for name, (i, body) in found.items():
            check(body in files[i].read_text(encoding="utf8"), "Original input changed")
            edited = copies[i].read_text(encoding="utf8")
            if name == "StandardStream__ConsumeData":
                check(body in edited and "ctx.r30.s64 = 2048;" in body, "Copy size changed")
            if name == "VorbisReader__DoFileRead":
                check("ctx.r4.s64 = nx2ReadBytes =" in edited and "ctx.r5.s64 = nx2ReadBytes;" in edited,
                      "Different buffer reservation and file request lengths")
            if name == "VorbisReader__DecodeThreadPoll":
                check("ctx.r25.u32 <= cap" in edited and "static_cast<uint64_t>(cap) - ctx.r25.u64" in edited,
                      "Partial arithmetic change")
    print("PASS original stream copy, matched reserve and request lengths, decoder arithmetic and 10 fallback cases")


if __name__ == "__main__":
    main()
