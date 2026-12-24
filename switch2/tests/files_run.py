#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check immutable disc reads and the Deluxe RAM overlay. --game optionally samples a local archive."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

NX = Path(__file__).resolve().parents[1]


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--sdk", required=True, type=Path, help="ReXGlue SDK 0.10.1 release directory")
    cli.add_argument("--cxx", required=True, help="LLVM-MinGW clang++")
    cli.add_argument("--out", required=True, type=Path)
    cli.add_argument("--game", type=Path, help="Optional private folder containing gen/main_xbox_8.ark")
    args = cli.parse_args()
    sdk = args.sdk.resolve()/"include"
    if 'REXGLUE_VERSION_STRING "0.10.1"' not in (sdk/"rex/version.h").read_text():
        cli.error("requires ReXGlue SDK 0.10.1")
    cxx = Path(shutil.which(args.cxx) or args.cxx).resolve()
    env = dict(os.environ, PATH=str(cxx.parent)+os.pathsep+os.environ.get("PATH",""))
    args.out.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.out.resolve(),prefix="nx2-filecheck-") as tmp:
        work = Path(tmp)
        fixture = work/"fixture"
        (fixture/"gen").mkdir(parents=True)
        payload = bytes(range(256))*5 + b"\x11\x22\x33\x44"
        data = fixture/"gen"/"sample.bin"
        data.write_bytes(payload)
        scatter = fixture/"gen"/"scatter.bin"
        blocks = b"".join(bytes([value])*4096 for value in (17,34,51)) + bytes([68])*37
        scatter.write_bytes(blocks)
        settings=fixture/"dx_values.dta"
        settings.write_bytes(b"ABCD")
        (work/"outside.bin").write_bytes(b"outside the mount")
        files = ["tests/files_test.cpp","guest/files.cpp","guest/events.cpp","guest/notify.cpp","guest/content.cpp","guest/save_data.cpp",
                 "guestmem/arena.cpp","rexfs/mount.cpp"]
        exe = work/"files.exe"
        cmd = [cxx,"-std=c++23","-O1","-mssse3","-Wall","-Wextra","-UNDEBUG",
               "-DSPDLOG_FMT_EXTERNAL","-DSPDLOG_COMPILED_LIB","-DFMT_HEADER_ONLY",
               "-DBAND3_NX2_SDK","-I",NX,"-I",NX/"vendor/rexglue/include","-I",sdk,
               *(NX/f for f in files),"-Wl,--gc-sections,--threads=1","-o",exe]
        subprocess.run(cmd,env=env,cwd=tmp,check=True)
        args_for_exe = [exe,fixture]
        if args.game:
            args_for_exe.append(args.game.resolve(strict=True))
        subprocess.run(args_for_exe,env=env,cwd=tmp,timeout=20,check=True)
        if settings.read_bytes()!=b"ABCD" or set(fixture.glob("*.dta"))!={settings}:
            raise RuntimeError("In-memory settings altered the disc fixture")
        if data.read_bytes()!=payload or scatter.read_bytes()!=blocks or (fixture/"new.bin").exists():
            raise RuntimeError("Read-only test fixture changed unexpectedly")


if __name__=="__main__":
    main()
