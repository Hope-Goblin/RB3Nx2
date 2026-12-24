#!/usr/bin/env python3
"""Test the timer queue on the host and optionally link a Switch 2 smoke test."""
import argparse
from pathlib import Path
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
SRC = HERE.parent / "timer_queue_switch2.cpp"
INCLUDE = HERE.parents[1] / "vendor/rexglue/include"


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    cli.add_argument("--devkitpro", type=Path, default=os.environ.get("DEVKITPRO"))
    cli.add_argument("--repeat", type=int, default=1)
    args = cli.parse_args()
    if args.repeat < 1:
        cli.error("--repeat must be positive")
    flags = ["-std=gnu++23", "-Wall", "-Wextra", "-Werror", "-O2", "-I", INCLUDE]
    with tempfile.TemporaryDirectory(prefix="timer-test-") as dir_name:
        tmp = Path(dir_name)
        env = os.environ.copy()
        if Path(args.cxx).is_file():
            env["PATH"] = str(Path(args.cxx).resolve().parent) + os.pathsep + env.get("PATH", "")
        exe = tmp / ("timer.exe" if os.name == "nt" else "timer")
        host = [args.cxx, *flags]
        if os.name != "nt":
            host.append("-pthread")
        subprocess.run([*host, SRC, HERE / "timer_test.cpp", "-o", exe], env=env, check=True)
        for _ in range(args.repeat):
            subprocess.run([exe], timeout=15, check=True, env=env)
        if not args.devkitpro:
            print("Skipped Switch 2 link. Supply --devkitpro to include it.")
            return
        dk = args.devkitpro.expanduser().resolve()
        lib = dk / "libounce"
        binary = dk / "devkitA64/bin"
        cxx = binary / ("aarch64-none-elf-g++.exe" if os.name == "nt" else "aarch64-none-elf-g++")
        env.update(DEVKITPRO=str(dk), DEVKITA64=str(dk / "devkitA64"),
                   PATH=str(binary) + os.pathsep + env["PATH"])
        elf = tmp / "timer.elf"
        driver = tmp / "smoke.cpp"
        driver.write_text("""
#include "timer_queue_switch2.h"
int main() {
    using namespace rex::thread;
    auto timer = QueueTimerRecurring([](void*) {}, nullptr,
        TimerQueueWaitItem::clock::now(), std::chrono::milliseconds(5));
    if (auto pending = timer.lock()) pending->Disarm();
    ShutdownTimerQueue();
}
""", encoding="utf-8")
        cmd = [cxx, *flags, "-mcpu=cortex-a78c+crypto", "-mtp=soft", "-fPIE",
               "-D__SWITCH__", "-D__SWITCH2__", "-isystem", lib/"include", "-I", SRC.parent,
               "-specs=" + (lib / "switch.specs").as_posix(), "-ffunction-sections",
               "-fdata-sections", "-Wl,--gc-sections", SRC, driver, "-L" + (lib/"lib").as_posix(),
               "-Wl,--start-group", "-lnx", "-lm", "-Wl,--end-group", "-o", elf]
        subprocess.run(cmd, cwd=tmp, check=True, env=env)
        with elf.open("rb") as stream:
            header = stream.read(20)
        if header[:6] != b"\x7fELF\x02\x01" or header[18:20] != b"\xb7\0":
            raise RuntimeError("Expected an AArch64 ELF64 file")
        print("Linked AArch64 timer queue smoke test with libounce")


if __name__ == "__main__":
    main()
