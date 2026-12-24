#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run a bounded Windows CPU-only check of XAPI, CRT and early initializers.

Input must be trusted private output from ReXGlue 0.10.1 for the same image.
Only the first 65 initializer entries and one internal allocator method
may be called indirectly. Never runs the network manager, main or a
dynamic image loader. Delete the private subset after the test.

Run from the project root with LLVM-MinGW and private Deluxe files:
python switch2/tests/boot_run.py --cxx CLANGXX --sdk REXGLUE_0_10_1_ROOT
    --generated GENERATED_DIR --xex DEFAULT_XEX --out PRIVATE_SCRATCH
The default pass requires mtinit success and stops before the RockCentral
initializer. Add --before-constructors or --before-mtinit for shorter checks.
The test does not exercise ARM64, graphics, audio, input or console I/O.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

NX = Path(__file__).resolve().parents[1]
STARTUP = set("""xstart XapiInitProcess XapiInitHeap XapiInitDebugHeap
XapiCallThreadNotifyRoutines XapiPAL50Incompatible RtlCreateHeap
RtlpInitializeHeapSegment RtlpInsertUnCommittedPages RtlpInsertFreeBlock
RtlpCreateUnCommittedRange""".split())
# The three tiny pointer initializers, heap handle accessor and fixed CRT
# thread path use only guest RAM and the listed services. Stop on any other
# code path including error handlers and the first C++ initializer.
THREAD_INIT = set("""mtinit init_pointers rex_sub_828322E0 rex_sub_828321D0
rex_sub_82831F08 initp_eh_hooks mtinitlocks crtInitCritSecAndSpinCount
rb3_calloc calloc_impl rex_sub_828444C0 _GetCurrentThread XRegisterThreadNotifyRoutine
""".split())
CONSTRUCTOR_HELPERS = set("""rex_sub_828449E8 init_cpp _GetCommandLine
rb3_atexit rb3_onexit rex_sub_828292D0 rex_sub_82841190 rex_sub_828447D8 sub_828444F8
lockexit rb3_msize rb3_realloc sub_8282A3F4 rb3_free rb3_lock rb3_malloc rex_sub_8283FB70
unlockexit getptd_noexit mtinitlocknum rb3_unlock rex_sub_82844BE0
ThreadMemStack CriticalSection_Enter CriticalSection_Exit MemCurrentHeap MemAllocH
MemAllocTemp MemFreeH MemAllocSize MemRealloc MemOrPoolFree MemHeapSize rex_sub_82A6D818
""".split())
INDIRECT_HELPERS = {"FixedSizeAlloc__RawAlloc"}
HOST = set("""rexcrt_memmove rexcrt_memset rexcrt_memcpy rexcrt_RtlAllocateHeap
rexcrt_RtlReAllocateHeap rexcrt_RtlSizeHeap rexcrt_RtlFreeHeap""".split()) | {"__imp__" + item for item in """
KeGetCurrentProcessType NtAllocateVirtualMemory NtFreeVirtualMemory
NtQueryVirtualMemory RtlInitializeCriticalSection RtlEnterCriticalSection
RtlLeaveCriticalSection RtlImageXexHeaderField XexCheckExecutablePrivilege
RtlInitializeCriticalSectionAndSpinCount KeTlsAlloc KeTlsSetValue
KeTlsGetValue KeTlsFree KeQuerySystemTime KeQueryPerformanceFrequency
""".split()}
HELPER = re.compile(r"__(save|rest)gprlr_\d+")
CALL = re.compile(r"\b(\w+)\(ctx, base\)")
FUNCTION = re.compile(rb"^DEFINE_REX_FUNC\((\w+)\) \{[ \t]*\r?\n.*?^}", re.M | re.S)
STOP = "dynamic_initializer_for_TheRockCentral"
EXCLUDE = {"rb3_main", "rb3_cexit", "mtterm", "doexit", "crtExitProcess", STOP}


def startup_targets(generated, table_bytes):
    names = re.findall(r'\{\s*0x(\w+), (\w+) \}', (generated/"band3_init.cpp").read_text())
    symbols = {int(addr, 16): name for addr, name in names}
    targets = {}
    for line in table_bytes.splitlines():
        addr = int(line, 16)
        name = symbols[addr]
        if name == STOP:
            if len(targets) != 65:
                raise ValueError("unexpected local constructor order")
            targets[addr] = name
            break
        if name in EXCLUDE or name.startswith("__imp__") or addr in targets:
            raise ValueError("unexpected initializer entry")
        targets[addr] = name
    else:
        raise ValueError("missing constructor boundary")
    targets.update({addr: name for addr, name in symbols.items() if name in INDIRECT_HELPERS})
    return targets


def extract(generated, before_mtinit, constructors=None):
    selected = STARTUP if before_mtinit else STARTUP | THREAD_INIT
    if constructors:
        selected |= CONSTRUCTOR_HELPERS | INDIRECT_HELPERS | (set(constructors.values()) - EXCLUDE)
    functions = {}
    for file in generated.glob("band3_recomp.*.cpp"):
        data = file.read_bytes()
        for match in FUNCTION.finditer(data):
            name = match[1].decode("ascii")
            if constructors or name in selected or HELPER.fullmatch(name):
                if name in functions:
                    raise ValueError(f"duplicate input function {name}")
                functions[name] = match[0].decode()
    chosen = selected.copy()
    if constructors:
        frontier = chosen
        for _ in range(3):
            frontier = {call for owner in frontier for call in CALL.findall(functions[owner])
                        if call in functions and call not in HOST and call not in chosen and
                        call not in EXCLUDE}
            chosen.update(frontier)
    while True:
        if missing := chosen - functions.keys():
            raise ValueError(f"missing generated functions {sorted(missing)}")
        body = "\n".join(functions[name] for name in sorted(chosen))
        calls = set(CALL.findall(body))
        helpers = {name for name in calls if HELPER.fullmatch(name)}
        if helpers <= chosen:
            break
        chosen.update(helpers)

    def instrument(match):
        name = match[1]
        if name in chosen:
            return 'nx_' + match[0]
        if name in HOST:
            return f'hostCall("{name}", {name}, ctx, base)'
        return f'throw Boundary{{"{name}", 0}}'

    decls = "".join(f"REX_EXTERN(nx_{n});\n" for n in sorted(chosen))
    decls += "".join(f"REX_EXTERN({n});\n" for n in sorted(calls & HOST))
    decls += "static void dispatch(uint32_t target,PPCContext& ctx,uint8_t* base){\nswitch(target){\n"
    for index,(address,name) in enumerate((constructors or {}).items()):
        decls += f'case 0x{address:x}: '
        if name == STOP:
            decls += 'throw Boundary{"RockCentral",target};\n'
            continue
        if name not in INDIRECT_HELPERS:
            decls += f'if (ctors!={index}) throw Boundary{{"initializer order",target}}; '
            decls += f'nx_{name}(ctx,base); ++ctors; return;\n'
        else:
            decls += f'return nx_{name}(ctx,base);\n'
    decls += 'default: throw Boundary{"indirect",target};\n}}\n'
    return decls + CALL.sub(instrument, body) + "\n"


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for option in ("sdk", "generated", "xex", "out"):
        cli.add_argument("--" + option, required=True, type=Path)
    cli.add_argument("--cxx", required=True, help="LLVM-MinGW clang++")
    mode = cli.add_mutually_exclusive_group()
    mode.add_argument("--before-mtinit", action="store_true", help="Test only XAPI startup")
    mode.add_argument("--before-constructors", action="store_true", help="Stop after mtinit")
    args = cli.parse_args()
    sdk = args.sdk.resolve() / "include"
    if 'REXGLUE_VERSION_STRING "0.10.1"' not in (sdk / "rex/version.h").read_text():
        cli.error("requires ReXGlue 0.10.1")
    cxx = Path(shutil.which(args.cxx) or args.cxx).resolve()
    env = dict(os.environ, PATH=str(cxx.parent) + os.pathsep + os.environ.get("PATH", ""))
    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="xapi-", dir=args.out.resolve()) as tmp:
        work = Path(tmp)
        flags = [cxx, "-std=c++23", "-O1", "-mssse3", "-I", NX,
                 "-DSPDLOG_FMT_EXTERNAL", "-DSPDLOG_COMPILED_LIB", "-DFMT_HEADER_ONLY",
                 "-fno-strict-aliasing", "-fwrapv", "-fno-fast-math", "-ffp-contract=off",
                 "-ffunction-sections", "-fdata-sections"]
        # The real CRT hook templates need the complete upstream SDK.
        # LLVM-MinGW libc++ lacks this unused C++20 chrono declaration.
        crt = b'#include <chrono>\nnamespace std::chrono {template<class Dest,class From> struct clock_time_conversion;}\n#include "guest/crt.cpp"\n'
        subprocess.run([*flags, "-I", sdk, "-x", "c++", "-", "-c", "-o", "crt.o"],
                       input=crt, env=env, cwd=tmp, check=True)
        common = [*flags, "-DBAND3_NX2_SDK", "-I", NX/"vendor/rexglue/include",
                  "-I", sdk, "-I", work]
        targets = None
        if not args.before_mtinit and not args.before_constructors:
            subprocess.run([*common, NX/"tests/boot_tables.cpp", NX/"image/xex.cpp",
                            NX/"rexfs/mount.cpp", "-Wl,--threads=1", "-o", "tables.exe"],
                           env=env, cwd=tmp, check=True)
            data = subprocess.check_output([work/"tables.exe", args.xex.resolve()],
                                           env=env, cwd=tmp, timeout=15)
            targets = startup_targets(args.generated, data)
        subset = extract(args.generated, args.before_mtinit, targets)
        (work / "boot_generated.inc").write_text(subset, encoding="utf-8")
        files = ["tests/boot_test.cpp", "guestmem/arena.cpp", "guestmem/exports.cpp",
                 "image/xex.cpp", "image/metadata.cpp", "rexfs/mount.cpp", "guest/sync.cpp",
                 "guest/heap.cpp", "guest/time_imports.cpp",
                 "tests/boot_clock.cpp", "vendor/rexglue/src/core/clock.cpp",
                 "rextimer/timer_queue_switch2.cpp"]
        cmd = [*common, *(NX / f for f in files), "crt.o",
               "-Wl,--gc-sections,--threads=1", "-o", "boot.exe"]
        subprocess.run(cmd, env=env, cwd=tmp, check=True)
        expected = "RockCentral" if targets else ("mtinit" if args.before_mtinit else "rex_sub_828449E8")
        subprocess.run([work / "boot.exe", args.xex.resolve(), expected],
                       env=env, cwd=tmp, timeout=15, check=True)


if __name__ == "__main__":
    main()
