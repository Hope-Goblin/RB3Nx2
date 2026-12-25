#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check the private engine bridge against three locally generated PPC leaves.

Windows LLVM-MinGW uses the same 0.10.1 PPCContext, generated prologue,
Switch 2 address folding and big-endian load macros. For this test we call
the three leaves through direct COFF symbols instead of ELF weak aliases.
There are no guest startup, kernel, device or graphics calls. The x64 host
test does not validate the ARM64 instruction stream or console latency.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

NX = Path(__file__).resolve().parents[1]
NAMES = ("GameGem__GetHighestSlot", "SimpleTempoMap__TickToTime", "SimpleTempoMap__TimeToTick")
LEAF = re.compile(rb'^DEFINE_REX_FUNC\((' + b'|'.join(s.encode() for s in NAMES) +
                  rb')\) \{[ \t]*\r?\n.*?^}', re.MULTILINE | re.DOTALL)

# The SDK expects this C++20 declaration, absent in LLVM-MinGW's libc++.
# None of these leaves needs the missing specializations.
HEADER = r"""
#include <chrono>
namespace std::chrono {template<class Dest,class From> struct clock_time_conversion;}
#define DEFINE_REX_FUNC(name) REX_EXTERN(name)
#include "guest/prefix.h"
"""
CHECK = r"""
#include "guest_entry.h"
#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>
namespace band3::nx2 {
std::string BootImage(const std::filesystem::path&) {
    std::fputs("FAIL: the leaf check must not boot the image\n",stderr);
    std::abort();
}
}
extern "C" void band3_install_module();
static void require(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}
static bool closeEnough(double x,double y){
    return std::isfinite(x) && std::abs(x-y)<=std::max(1.,std::abs(y))*4.e-7;
}
int main(){
    using band3::nx2::module;
    require(!module,"unexpected pre-existing module");
    band3_install_module();
    require(module && module->boot && module->highestFret && module->tickToTime &&
            module->timeToTick,"incomplete GuestApi");
    for(unsigned mask=0;mask<32;++mask){
        int expected=static_cast<int>(std::bit_width(mask))-1;
        require(module->highestFret(mask)==expected,"incorrect highest fret");
        require(module->highestFret(0xffffffe0u|mask)==expected,"non-fret bits leaked through");
    }
    unsigned runs=0;
    for(double bpm : {30.,59.94,60.,95.,120.,123.456,180.,257.,500.,1000.}){
        for(double tick : {-960.,-0.25,0.,0.125,1.,2.5,119.,240.,480.,1920.,57600.,123456.75}){
            double ms=tick*60000.0/(480.0*bpm);
            double t=module->tickToTime(tick,bpm);
            double u=module->timeToTick(ms,bpm);
            require(closeEnough(t,ms),"tickToTime returned the wrong time");
            require(closeEnough(u,tick),"timeToTick returned the wrong tick");
            require(closeEnough(module->timeToTick(t,bpm),tick),"tick round trip failed");
            require(closeEnough(module->tickToTime(u,bpm),ms),"time round trip failed");
            ++runs;
        }
    }
    for(auto fn:{module->timeToTick,module->tickToTime}){
        for(double bad:{0.,-1.,1000.01,std::numeric_limits<double>::infinity(),
                        std::numeric_limits<double>::quiet_NaN()}){
            bool rejected=false;
            try { (void)fn(480.,bad); } catch(const std::invalid_argument&){ rejected=true; }
            require(rejected,"unexpected tempo accepted");
        }
    }
    require(module->tickToTime(480.,120.)>499.99,"120 BPM quarter note");
    auto original=std::fegetround();
    require(std::fesetround(FE_DOWNWARD)==0,"host rounding mode unavailable");
    module->tickToTime(17.,121.);
    module->timeToTick(17.,121.);
    require(std::fegetround()==FE_DOWNWARD,"rounding mode not restored");
    std::fesetround(original);
    std::printf("PASS GuestApi, 3 real generated leaves, 32 fret masks, %u tempo pairs in both directions, invalid tempos and FP environment\n",runs);
}
"""


def extract(generated):
    matches = {}
    for path in generated.glob("band3_recomp.*.cpp"):
        data = path.read_bytes()
        if not any(b"DEFINE_REX_FUNC(" + name.encode() + b")" in data for name in NAMES):
            continue
        for match in LEAF.finditer(data):
            name = match[1].decode()
            if name in matches:
                raise ValueError("Duplicate generated function " + name)
            leaf = match[0]
            if (b"REX_UNIMPLEMENTED" in leaf or b"REX_CALL_" in leaf or
                    b"(ctx, base)" in leaf or b"REX_STORE_" in leaf or
                    leaf.count(b"DEFINE_REX_FUNC") != 1):
                raise ValueError("Expected a self-contained generated leaf for " + name)
            matches[name] = leaf
            print("Found", name, "in", path.name, flush=True)
    missing = set(NAMES) - set(matches)
    if missing:
        raise ValueError("Missing generated functions " + str(sorted(missing)))
    return b"\n".join(matches[name] for name in NAMES)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--sdk", required=True, type=Path, help="ReXGlue 0.10.1 release directory")
    cli.add_argument("--generated", required=True, type=Path)
    cli.add_argument("--cxx", required=True, help="LLVM-MinGW clang++ compiler")
    cli.add_argument("--out", required=True, type=Path, help="Private local scratch directory")
    args = cli.parse_args()
    sdk = args.sdk.resolve() / "include"
    gen = args.generated.resolve()
    if 'REXGLUE_VERSION_STRING "0.10.1"' not in (sdk / "rex/version.h").read_text():
        cli.error("Use the pinned ReXGlue 0.10.1 headers")
    cxx = Path(shutil.which(args.cxx) or args.cxx).resolve()
    if not cxx.is_file():
        cli.error("Compiler not found")
    source = HEADER.encode() + extract(gen) + CHECK.encode()
    env = dict(os.environ, PATH=str(cxx.parent) + os.pathsep + os.environ.get("PATH",""))
    out = args.out.resolve()
    out.mkdir(parents=True,exist_ok=True)
    # Send the private source through stdin. Remove the test executable after use.
    with tempfile.TemporaryDirectory(prefix="leaf-",dir=out) as tmp:
        exe = Path(tmp)/("verify.exe" if os.name=="nt" else "verify")
        # The version check has its own test.
        (Path(tmp)/"guest_fingerprint.h").write_text(
            "namespace band3::nx2::layout { inline constexpr unsigned long long fileSize=1, fingerprint=1; }\n")
        cmd = [cxx, "-std=c++23", "-O1", "-mssse3", "-I",sdk,"-I",NX,"-I",gen,"-I",tmp,
               "-DSPDLOG_FMT_EXTERNAL", "-DSPDLOG_COMPILED_LIB", "-DFMT_HEADER_ONLY",
               "-fno-strict-aliasing","-fwrapv","-fno-fast-math","-ffp-contract=off",
               "-ffunction-sections","-fdata-sections","-Wl,--gc-sections",
               NX/"guest/engine.cpp","-x","c++","-","-o",exe]
        subprocess.run(cmd, input=source, env=env, cwd=tmp, check=True)
        subprocess.run([exe], env=env, cwd=tmp, check=True)


if __name__ == "__main__":
    main()
