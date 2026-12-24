#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run guest memory tests without a game. Optionally cross-link an ARM64 smoke ELF."""
import argparse
import os
from pathlib import Path
import subprocess

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument("--cxx",type=Path,required=True,help="LLVM-MinGW clang++")
parser.add_argument("--sdk",type=Path,required=True,help="ReXGlue 0.10.1 release root")
parser.add_argument("--out",type=Path,required=True)
parser.add_argument("--devkitpro",type=Path,help="Optional devkitPro root")
args=parser.parse_args()
out=args.out.resolve()
out.mkdir(exist_ok=True,parents=True)
here=Path(__file__).resolve().parent
mem=here.parent
nx=mem.parent
suffix=".exe" if os.name=="nt" else ""
host=args.cxx.resolve()
inc=args.sdk.resolve()/"include"
env=dict(os.environ, PATH=str(host.parent)+os.pathsep+os.environ.get("PATH",""))
flags=["-std=c++23","-O1","-mssse3","-DBAND3_NX2_SDK","-DSPDLOG_FMT_EXTERNAL",
       "-DSPDLOG_COMPILED_LIB","-DFMT_HEADER_ONLY","-I",nx/"vendor/rexglue/include","-I",inc]
for name in ("arena_test","exports_test"):
    exe=out/(name+suffix)
    subprocess.run([host,*flags,mem/"arena.cpp",here/(name+".cpp"),"-o",exe],check=True,env=env)
    subprocess.run([exe],check=True,env=env)
if args.devkitpro:
    root=args.devkitpro.resolve()
    tools=root/"devkitA64/bin"
    target=tools/("aarch64-none-elf-g++"+suffix)
    libs=root/"libounce"
    env["PATH"]=str(tools)+os.pathsep+env["PATH"]
    env["DEVKITPRO"]=root.as_posix()
    subprocess.run([target,"-std=gnu++23","-O2","-Wall","-Wextra","-Werror","-fPIE",
                    "-mcpu=cortex-a78c+crypto","-mtp=soft","-D__SWITCH__","-D__SWITCH2__",
                    "-isystem",libs/"include","-specs="+(libs/"switch.specs").as_posix(),
                    mem/"arena.cpp",here/"arena_test.cpp","-L",libs/"lib","-lnx",
                    "-o",out/"arena_test.elf"],env=env,check=True)
    print("PASS Switch 2 cross-link of guest memory arena")
