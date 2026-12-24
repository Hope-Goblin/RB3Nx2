"""Build and run the launcher audio regression with LLVM-MinGW, offline."""

import argparse
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", required=True, type=Path, help="LLVM-MinGW clang.exe")
    parser.add_argument("--out", required=True, type=Path, help="Test output directory")
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    nx = here.parents[1]
    sdk = nx / "vendor" / "rexglue"
    args.out.mkdir(parents=True, exist_ok=True)
    exe = args.out.resolve() / "audio_test.exe"
    subprocess.run([
        args.cc.resolve(strict=True), "--driver-mode=g++", "-std=c++23", "-O2", "-mssse3",
        "-Wall", "-Wextra", "-Werror", "-UNDEBUG", "-static", "-I", here,
        "-DBAND3_NX2_SDK", "-I", sdk / "include",
        here / "audio_test.cpp", nx / "rex_memory.cpp", nx / "audio_service.cpp",
        nx / "rextimer" / "timer_queue_switch2.cpp", sdk / "src" / "core" / "memory.cpp", nx / "audio.cpp", sdk / "src" / "audio" / "audio_driver.cpp",
        nx.parent / "src" / "Audio" / "master_volume.cpp", "-o", exe,
    ], check=True)
    subprocess.run([exe], check=True, timeout=15)


if __name__ == "__main__":
    main()
