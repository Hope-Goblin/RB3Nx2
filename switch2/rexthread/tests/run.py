#!/usr/bin/env python3
"""Run the portable worker tests with a C++23 host compiler, no game data."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
module = here.parent
cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument("--cc", type=Path, default=Path("clang++"))
cli.add_argument("--out", type=Path, default=module.parent / "build/worker-test")
args = cli.parse_args()
args.out.mkdir(parents=True, exist_ok=True)
compiler = args.cc
if compiler.stem == "clang":
    compiler = compiler.with_name("clang++" + compiler.suffix)
env = os.environ.copy()
env["PATH"] = str(compiler.parent) + os.pathsep + env.get("PATH", "")
src = module.parent.parent / "src"
flags = [compiler, "-std=c++23", "-O2", "-Wall", "-Wextra", "-pthread",
         "-DBAND3_NX2_SDK", "-I", module.parent / "vendor/rexglue/include", "-I", src,
         "-I", module.parent, module / "arena.cpp", module / "library_worker.cpp"]
ini = args.out / "ini.o"
subprocess.run([compiler, "-x", "c", "-std=c11", "-c", src / "ThirdParty/inih/ini.c",
                "-o", ini], check=True, env=env)
for case, sources in (("worker_test", []), ("scan_test", [module.parent / "library.cpp", ini])):
    program = (args.out / (case + (".exe" if os.name == "nt" else ""))).resolve()
    subprocess.run([*flags, here / (case + ".cpp"), *sources, "-o", program], check=True, env=env)
    with tempfile.TemporaryDirectory(dir=args.out) as data:
        subprocess.run([program, data], check=True, env=env, timeout=30)
