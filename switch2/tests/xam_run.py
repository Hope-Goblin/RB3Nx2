#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the guest input ABI tests with the official SDK and the NX2 host port."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument("--cxx",type=Path,required=True)
cli.add_argument("--sdk",type=Path,required=True,help="ReXGlue v0.10.1 package root")
cli.add_argument("--out",type=Path,required=True)
args = cli.parse_args()
out = args.out.resolve()
out.mkdir(parents=True,exist_ok=True)
sdk = args.sdk.resolve()/"include"
env = dict(os.environ,PATH=str(args.cxx.parent)+os.pathsep+os.environ.get("PATH",""))
def run(*argv):
    subprocess.run(argv,cwd=root,env=env,check=True)
def compile_one(source, folded=False):
    obj = out/(Path(source).stem+(".folded.o" if folded else ".o"))
    common = ["-std=c++23","-O1","-mssse3","-ffunction-sections","-fdata-sections",
              "-I.","-Isrc","-Iswitch2","-Iswitch2/tests/mock"]
    if source.startswith("switch2/guest/") or source.startswith("switch2/tests/"):
        flags = ["-I",sdk,"-DBAND3_NX2_XAM_TEST_CLOCK"]
        if folded:
            flags.append("-D__SWITCH2__")
    else:
        flags = ["-DBAND3_NX2_HOST","-DBAND3_NX2_SDK","-Iswitch2/vendor/rexglue/include"]
    run(args.cxx,*common,*flags,"-c",source,"-o",obj)
    return obj
sources = [
    "switch2/guest/xam_input.cpp","switch2/tests/xam_input_test.cpp","switch2/rex_input.cpp",
    "src/Input/player_slots.cpp","src/Input/instruments.cpp","src/Launcher/device_view_model.cpp",
    "src/Launcher/ui/navigation.cpp","switch2/pads.cpp"]
sources += ["switch2/vendor/rexglue/src/input/"+name+".cpp"
            for name in ("input_system","device_assignment","state_merge")]
with ThreadPoolExecutor(max_workers=4) as pool:
    objects = list(pool.map(compile_one,sources))
    folded = list(pool.map(lambda src: compile_one(src,True),sources[:2]))
for mode, units in (("flat",objects),("folded",folded+objects[2:])):
    exe = out/("xam_input_"+mode+(".exe" if os.name=="nt" else ""))
    run(args.cxx,"-Wl,--gc-sections","-o",exe,*units)
    with tempfile.TemporaryDirectory(dir=out) as temp:
        run(exe,Path(temp)/"guest-input.log")
