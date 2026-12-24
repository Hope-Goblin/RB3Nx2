#!/usr/bin/env python3
"""Run the mocked ReXGlue host-clock tests and optionally verify both ARM64 builds."""
import argparse
import os
from pathlib import Path
import struct
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parent / "clock_switch2.cpp"
VENDOR = HERE.parents[1] / "vendor/rexglue/include"


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--cxx", default=os.getenv("CXX", "clang++"),
                     help="native Clang or GCC compiler with C++23 support")
    cli.add_argument("--include", type=Path, default=VENDOR, help="ReXGlue headers root")
    cli.add_argument("--devkitpro", type=Path, default=os.getenv("DEVKITPRO"),
                     help="optionally cross-compile the backend against libounce")
    args = cli.parse_args()
    include = args.include.expanduser().resolve()
    if not (include / "rex/chrono/clock.h").is_file():
        cli.error("ReXGlue clock header not found, check --include")
    core = include.parent / "src/core/clock.cpp"
    if not core.is_file():
        cli.error("Expected the modified ReXGlue clock core beside include")
    shared = ["-std=gnu++23", "-Wall", "-Wextra", "-Werror", "-DBAND3_NX2_SDK", "-I", include]
    with tempfile.TemporaryDirectory(prefix="rexclock-") as tmp:
        exe = Path(tmp) / ("clock_test.exe" if os.name == "nt" else "clock_test")
        env = os.environ.copy()
        if Path(args.cxx).is_file():
            env["PATH"] = str(Path(args.cxx).resolve().parent) + os.pathsep + env.get("PATH", "")
        host = [args.cxx, *shared, "-DBAND3_NX2_CLOCK_TEST"]
        if os.name != "nt":
            host.append("-pthread")
        subprocess.run([*host, "-DBAND3_NX2_REX_CLOCK_CORE", SOURCE, core,
                        HERE / "clock_test.cpp", "-o", exe], check=True, env=env)
        subprocess.run([exe], check=True, env=env)
        if not args.devkitpro:
            print("Skipped ARM64 checks. Supply --devkitpro to include them.")
            return
        dk = args.devkitpro.expanduser().resolve()
        binaries = dk / "devkitA64/bin"
        gpp = binaries / ("aarch64-none-elf-g++.exe" if os.name == "nt" else "aarch64-none-elf-g++")
        nm = binaries / ("aarch64-none-elf-nm.exe" if os.name == "nt" else "aarch64-none-elf-nm")
        env.update(DEVKITPRO=str(dk), DEVKITA64=str(dk / "devkitA64"),
                   PATH=str(binaries) + os.pathsep + env["PATH"])
        cross = [gpp, *shared, "-mcpu=cortex-a78c+crypto", "-mtp=soft", "-fPIE",
                 "-D__SWITCH__", "-D__SWITCH2__", "-O2", "-isystem", dk / "libounce/include"]
        for with_core in (False, True):
            obj = Path(tmp) / "clock.o"
            extra = ["-DBAND3_NX2_REX_CLOCK_CORE"] if with_core else []
            subprocess.run([*cross, *extra, "-c", SOURCE, "-o", obj], check=True, env=env)
            header = obj.read_bytes()[:20]
            if header[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<HH", header, 16) != (1, 183):
                raise RuntimeError("Expected an AArch64 ELF64 object")
            symbols = subprocess.check_output([nm, "-C", "--defined-only", obj], text=True, env=env)
            expected = {"host_tick_frequency_platform", "host_tick_count_platform",
                        "QueryHostUptimeMillis", "QueryHostSystemTime"}
            if not with_core:
                expected.update({"QueryHostTickFrequency", "QueryHostTickCount"})
            actual = {line.rsplit("::", 1)[-1].split("(")[0] for line in symbols.splitlines()
                      if " T rex::chrono::Clock::" in line}
            if actual != expected:
                raise RuntimeError(f"Unexpected host-clock symbols {actual ^ expected}")
            print(f"Verified {len(expected)} host clock definitions in AArch64 object")
        combined = Path(tmp) / "combined.o"
        subprocess.run([*cross, "-DBAND3_NX2_REX_CLOCK_CORE", "-nostdlib", "-r",
                        SOURCE, core, "-o", combined], check=True, env=env)
        symbols = subprocess.check_output([nm, "-C", combined], text=True, env=env)
        if " U rex::chrono::Clock::" in symbols or " T rex::chrono::Clock::QueryGuestTickCount()" not in symbols:
            raise RuntimeError("Incomplete combined host and scaled clock objects")
        print("Verified the combined AArch64 clock objects by partial link")


if __name__ == "__main__":
    main()
