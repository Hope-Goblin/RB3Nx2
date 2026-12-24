#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run portable sparse image loader tests and optionally check an ARM64 object."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

root=Path(__file__).resolve().parents[3]
cli=argparse.ArgumentParser(description=__doc__)
cli.add_argument("--cxx",default="clang++")
cli.add_argument("--xex",type=Path,help="Optional read-only local Deluxe executable")
cli.add_argument("--devkitpro",type=Path)
cli.add_argument("--out",type=Path,default=root/"build/image")
args=cli.parse_args()
out=args.out.resolve()
out.mkdir(parents=True,exist_ok=True)
compiler=Path(shutil.which(args.cxx) or args.cxx).resolve()
env=dict(os.environ,PATH=str(compiler.parent)+os.pathsep+os.environ.get("PATH",""))
traits=["-std=gnu++23","-O1","-Wall","-Wextra","-Werror","-DBAND3_NX2_SDK",
        "-Iswitch2","-Iswitch2/vendor/rexglue/include"]
exe=out/("check_image.exe" if os.name=="nt" else "check_image")
subprocess.run([compiler,*traits,"-DBAND3_NX2_HOST","switch2/image/xex.cpp",
                "switch2/rexfs/mount.cpp","switch2/image/tests/image_test.cpp",
                "-o",exe],env=env,cwd=root,check=True)
with tempfile.TemporaryDirectory(dir=out) as temp:
    request=[args.xex.resolve()] if args.xex else []
    subprocess.run([exe,temp,*request],env=env,cwd=root,check=True)
if args.devkitpro:
    dk=args.devkitpro.resolve()
    gcc=dk/"devkitA64/bin"/("aarch64-none-elf-g++.exe" if os.name=="nt" else "aarch64-none-elf-g++")
    obj=out/"xex.o"
    subprocess.run([gcc,*traits,"-mcpu=cortex-a78c+crypto","-fPIE","-mtp=soft",
                    "-D__SWITCH__","-D__SWITCH2__","-isystem",dk/"libounce/include",
                    "-c","switch2/image/xex.cpp","-o",obj],cwd=root,check=True)
    with obj.open("rb") as f:
        header=f.read(20)
    if header[:6]!=b"\x7fELF\x02\x01" or header[16:20]!=b"\x01\x00\xb7\x00":
        raise SystemExit("Unexpected target architecture")
    print("PASS Switch 2 AArch64 image loader object")
