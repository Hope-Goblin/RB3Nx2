#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a private Windows startup runner using the NX2 guest services.

Use only trusted ReXGlue output for the supplied local image. The private
output folder includes translated title code and must stay out of releases.
"""
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
import argparse,hashlib,os,sys,subprocess,re
NX=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(NX/"tools"))
sys.dont_write_bytecode=True
import build_guest as b
PREFIX=b"""#include <chrono>
namespace std::chrono { template<class Dest,class From> struct clock_time_conversion; }
#define DEFINE_REX_FUNC(n) REX_EXTERN(n)
#include "guest/prefix.h"
extern "C" void nx2_visit(const char*,PPCContext&);
#undef REX_FUNC_PROLOGUE
#define REX_FUNC_PROLOGUE() nx2_visit(__func__,ctx)
"""

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    for name in ("sdk","generated","cxx","out"):
        ap.add_argument("--"+name,required=True,type=Path)
    ap.add_argument("-j",type=int,default=4)
    ap.add_argument("--objects-only",action="store_true")
    ap.add_argument("--vulkan",type=Path,help="Windows test directory with include/vulkan and libvulkan-1.a")
    ap.add_argument("--check-fold",action="store_true",help="Verify each folded guest operand at run time")
    ap.add_argument("--opt",default="-O0",choices=["-O0","-O1","-O2"],help="Optimization of the translated code")
    ap.add_argument("--mock-input",action="store_true",help="Use the legacy synthetic XAM backend for generic pad tests")
    args=ap.parse_args()
    sdk,gen,cxx,out=map(Path.resolve,(args.sdk,args.generated,args.cxx,args.out))
    out.mkdir(parents=True,exist_ok=True)
    marker=out/"nx2-host-objects.txt"
    if any(out.iterdir()) and not marker.exists():ap.error("Select a new private scratch directory")
    marker.write_text("NX2 full-guest Windows runner")
    env=dict(os.environ, PATH=str(cxx.parent)+os.pathsep+os.environ["PATH"])
    def run(cmd,log):
        with (out/log).open("wb") as f:
            result=subprocess.run(cmd,cwd=out,env=env,stdout=f,stderr=f)
        if result.returncode:raise RuntimeError("Failed. Inspect "+str(out/log))
    b.bind_version(gen.parent/"assets/default.xex",out)
    table=b.layout(gen,out)
    names=re.findall(r"\$\{CMAKE_CURRENT_LIST_DIR\}/(band3_\w+(?:\.\d+)?\.cpp)",(gen/"sources.cmake").read_text())
    # Read-only stream telemetry in the Windows test runner.
    b.TITLE_HOOKS.add("StandardStream__PollStream")
    files,_=b.translated([gen/name for name in names],table,out)
    flags=[cxx,"-std=c++23",args.opt,"-mssse3","-msse4.2","-I",sdk/"include","-I",NX,"-I",gen,
           "-I",out,"-DSPDLOG_FMT_EXTERNAL","-DSPDLOG_COMPILED_LIB","-DFMT_HEADER_ONLY",
           "-fno-strict-aliasing","-fwrapv","-fno-fast-math","-ffp-contract=off","-w"]
    if args.check_fold:flags.append("-DBAND3_NX2_CHECK_FOLD")
    pre=out/"nx2-host.h"
    pre.write_bytes(PREFIX)
    pch=out/"nx2-host.pch"
    key=hashlib.sha256(repr(flags).encode()+PREFIX)
    for folder in (gen,sdk/"include",NX/"guestmem",NX/"guest"):
        for f in sorted(folder.rglob("*")):
            if f.suffix in (".h",".hpp",".inl",".inc") and f.is_file():
                if folder in (NX/"guestmem",NX/"guest") and f.name not in ("fold.h","prefix.h"):continue
                key.update(f.name.encode())
                key.update(hashlib.sha256(f.read_bytes()).digest())
    fresh=[]
    def compile(src):
        obj=out/(src.stem+".o")
        stamp=obj.with_suffix(".hash")
        local=key.copy()
        local.update(src.read_bytes())
        def identity():return local.hexdigest()+" "+hashlib.sha256(obj.read_bytes()).hexdigest()
        if obj.is_file() and stamp.is_file() and stamp.read_text()==identity():return obj
        stamp.write_text("")
        run([*flags,"-include-pch",pch,"-c",src,"-o",obj],src.stem+".log")
        stamp.write_text(identity())
        print("Compiled",src.name,flush=True)
        return obj
    # Build the PCH only when compiling new generated code. Private service
    # changes can relink without regenerating a 200+ MB header cache.
    for src in files:
        obj=out/(src.stem+".o")
        stamp=obj.with_suffix(".hash")
        k=key.copy()
        k.update(src.read_bytes())
        if not (obj.exists() and stamp.exists() and stamp.read_text()==k.hexdigest()+" "+hashlib.sha256(obj.read_bytes()).hexdigest()):
            fresh.append(src)
            break
    if fresh:run([*flags,"-x","c++-header",pre,"-o",pch],"pch.log")
    with ThreadPoolExecutor(max_workers=args.j) as pool:
        objects=list(pool.map(compile,files))
    print("Verified generated objects",len(objects),flush=True)
    if not args.objects_only:link(sdk,gen,out,objects,flags,run,env,mock=args.mock_input,vulkan=args.vulkan)

def link(sdk,gen,out,objects,flags,run,env,mock=False,vulkan=None):
    import link_local as local
    root=NX.parent
    extra=[NX/"guestmem/arena.cpp",NX/"image/xex.cpp",NX/"rexfs/mount.cpp",
           NX/"vendor/rexglue/src/core/clock.cpp",NX/"tests/full_host.cpp",
           NX/"rextimer/timer_queue_switch2.cpp"]
    driver=[] if mock else [NX/"boot_input.cpp",NX/"rex_input.cpp",NX/"usb_guitar.cpp",root/"src/Input/player_slots.cpp",
                 *(root/"src/Input"/(name+".cpp") for name in ("hid_instrument_types","gip_instruments","ps3_instruments","ps4_instruments")),
                 *(NX/"vendor/rexglue/src/input"/(name+".cpp") for name in
                   ("device_assignment","state_merge","input_system"))]
    sources=b.runtime_sources()+extra+driver+[root/"src/Input/instruments.cpp",NX/"microphone.cpp",root/"src/Audio/usb_mic.cpp"]
    if vulkan:
        vulkan=vulkan.resolve()
        sources.extend([NX/"gpu/vulkan.cpp",NX/"gpu/scene_data.cpp"])
    sources.extend(root/"src/Render"/(name+".cpp") for name in
                   ("frame_compose","post_model","shade_model","spot_model","soft_raster"))
    compat=out/"compat.h"
    compat.write_text("#include <chrono>\nnamespace std::chrono {template<class Dest,class From> struct clock_time_conversion;}\n")
    def compile(src):
        obj=out/("api-"+src.stem+".o")
        opts=[flags[0],"-DBAND3_NX2_FULL_HOST","-I",root,"-I",root/"src"]
        if src in driver or (src in extra and src.name in {"mount.cpp","clock.cpp"}):
            opts+=["-DBAND3_NX2_SDK","-I",NX/"vendor/rexglue/include"]
        if src.name=="full_host.cpp" and not mock:opts+=["-DBAND3_NX2_NATIVE_INPUT"]
        if vulkan and src.name in ("scene.cpp","vulkan.cpp","scene_data.cpp"):
            opts+=["-DBAND3_NX2_VK","-I",vulkan/"include"]
        opts.extend(flags[1:])
        opts+=["-include",compat.name,"-ffunction-sections","-fdata-sections","-O1"]
        if src.name in ("log_sink.cpp","crt.cpp"):opts+=["-O0"]
        if src.name in ("scene.cpp","vulkan.cpp","scene_data.cpp","draw_rect.cpp","draw_mesh.cpp","soft_raster.cpp","chunk_inflate.cpp",
                        "vorbis_mdct.cpp","audio_mdct.cpp","effect_idle.cpp"):
            opts+=["-O3","-ffp-contract=off","-fno-fast-math"]
        stamp=obj.with_suffix(".hash")
        key=hashlib.sha256(repr(opts).encode()+src.read_bytes()+compat.read_bytes())
        for f in sorted(NX.rglob("*.h")):
            if f.name.encode() in src.read_bytes():key.update(f.read_bytes())
        for f in src.parent.glob("*.inc"):
            if f.name.encode() in src.read_bytes():key.update(f.read_bytes())
        if obj.is_file() and stamp.is_file() and stamp.read_text()==key.hexdigest():return obj
        stamp.write_text("")
        run([*opts,"-c",src,"-o",obj],obj.stem+".log")
        stamp.write_text(key.hexdigest())
        print("Compiled",src.name,flush=True)
        return obj
    with ThreadPoolExecutor(max_workers=4) as pool:
        bridge=list(pool.map(compile,sources))
    all_objs=objects+bridge
    nm=flags[0].with_name("llvm-nm"+(".exe" if os.name=="nt" else ""))
    # Collect both kinds of symbols in a single pass and extract service names only.
    symbols=out/"host-symbols.txt"
    with symbols.open("wb") as log:
        subprocess.run([nm,"-g",*[o.name for o in all_objs]],cwd=out,env=env,stdout=log,check=True)
    undefined=set()
    implemented=set()
    with symbols.open(encoding="utf-8",errors="replace") as rows:
        for line in rows:
            parts=line.split()
            if len(parts)<2:continue
            kind,name=parts[-2:]
            if kind=="U":undefined.add(name)
            else:implemented.add(name)
    # COFF also uses __imp_ for host DLLs. Only registered XEX imports are
    # guest services. Keep host CRT references available for the real linker.
    registered={line.split()[1] for line in (out/"dispatch.txt").read_text().splitlines()}
    missing=local.write_missing(sorted(n for n in undefined-implemented
                                       if not n.startswith("__imp__") or n in registered),out)
    run([flags[0],"-std=c++23","-c",missing,"-o","missing.o"],"missing.log")
    run([flags[0],"-Wl,--gc-sections,--threads=2,--stack,33554432","-o","nx2-guest.exe",
         *[o.name for o in all_objs],"missing.o","-lbcrypt",*([vulkan/"libvulkan-1.a"] if vulkan else [])],"host-link.log")
    print("Full Windows guest link complete",flush=True)

if __name__=="__main__":main()
