#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run XAudio import tests against a simulated device without game files."""
import argparse
from pathlib import Path
import subprocess

cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument("--cc", type=Path, required=True, help="path to LLVM-MinGW clang.exe")
cli.add_argument("--sdk", type=Path, required=True, help="ReXGlue 0.10.1 release root")
cli.add_argument("--out", type=Path, required=True)
args = cli.parse_args()
out = args.out.resolve()
out.mkdir(exist_ok=True, parents=True)
here = Path(__file__).resolve().parent
nx = here.parents[1]
sdk = nx/"vendor/rexglue"
guest = nx/"guest"
(out/"module_layout.h").write_text(
    "#pragma once\nnamespace band3::nx2::layout { constexpr unsigned base=0x10000u, count=1, slots=1; }\n")
common = [args.cc.resolve(strict=True),"--driver-mode=g++","-std=c++23","-O1","-mssse3",
          "-UNDEBUG","-Wall","-Wextra","-I",here.parent/"audio"]
objects = []
for source in [guest/"dispatch.cpp", guest/"xaudio.cpp", here/"xaudio_test.cpp"]:
    obj = out/(source.stem+".o")
    subprocess.run([*common,"-I",out,"-isystem",args.sdk.resolve()/"include",
                    "-DSPDLOG_FMT_EXTERNAL","-DSPDLOG_COMPILED_LIB","-DFMT_HEADER_ONLY",
                    "-c", source,"-o",obj],check=True)
    objects.append(obj)
exe = out/"xaudio_test.exe"
subprocess.run([*common,"-DBAND3_NX2_SDK","-I",sdk/"include",*objects,
                nx/"xaudio_bridge.cpp",nx/"audio.cpp",nx/"rex_memory.cpp",
                sdk/"src/core/memory.cpp",sdk/"src/audio/audio_driver.cpp",
                nx.parent/"src/Audio/master_volume.cpp","-static","-o",exe],check=True)
subprocess.run([exe],check=True,timeout=20)
