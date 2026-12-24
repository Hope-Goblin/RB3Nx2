#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Link the private startup build. Never ship its files with the data-free source package."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import struct
sys.dont_write_bytecode=True
import hot_order
from build import add_vulkan_option,vulkan_link_flags
from build_guest import check,tool,suffix,nx,RENDER_HOOKS,PAD_HOOKS,MENU_HOOKS
from verify import verify,VERSION,AUTHOR


def missing_imports(dk,module,out):
    # Stop the guest on a missing call. Only known title service imports and
    # named hook signatures are eligible. The ordinary linker must still
    # diagnose any missing platform code, SDK members or library symbols.
    raw=subprocess.check_output([tool(dk,"nm"),"--undefined-only",module],text=True)
    return write_missing((s.split()[-1] for s in raw.splitlines() if s.strip().startswith("U ")),out)


def write_missing(names,out):
    imports=[]
    for name in names:
        if re.fullmatch(r'__imp__[a-zA-Z_]\w*',name):
            imports.append((name,"Xbox service "+name[7:]))
        elif name=="rexcrt_RemoveDirectoryA":
            imports.append((name,"CRT file deletion"))
        else:
            hook=re.fullmatch(r'_Z(\d+)(\w+?)(?:RN3rex3ppc8RegisterE(?:S2_)*|v)',name)
            if hook and int(hook[1])==len(hook[2]):
                imports.append((name,"slopband3 hook "+hook[2]))
    check(imports,"Unexpected empty service list. Review the runtime integration")
    src=out/"missing_imports.cpp"
    with src.open("w",encoding="ascii") as f:
        print('#include <stdexcept>',file=f)
        for i,(name,reason) in enumerate(imports):
            print(f'extern "C" [[noreturn]] void stop_{i}() asm("{name}");',file=f)
            print(f'extern "C" [[noreturn]] void stop_{i}() {{ throw std::runtime_error("Missing {reason}"); }}',file=f)
    (out/"unavailable.txt").write_text("".join(why+"\n" for _,why in imports))
    print("Unimplemented calls that will stop startup:",len(imports),flush=True)
    return src


def verify_dispatch(nro,guest,symbol_text):
    """Verify packed relocations and every native pointer in the actual NRO."""
    binary=nro.read_bytes()
    limit=struct.unpack_from("<I",binary,24)[0]
    text_end=struct.unpack_from("<I",binary,36)[0]
    mod=struct.unpack_from("<I",binary,4)[0]
    dynamic=mod+struct.unpack_from("<i",binary,mod+4)[0]
    check(0<dynamic<limit-16,"Invalid NRO dynamic table")
    tags={}
    for offset in range(dynamic,min(dynamic+4096,limit-15),16):
        tag,value=struct.unpack_from("<QQ",binary,offset)
        if not tag:break
        tags[tag]=value
    check(tags.get(37)==8 and tags.get(35,0)%8==0 and
          0<tags.get(36,0)<limit and tags[36]+tags[35]<=limit,"Missing valid ELF64 RELR")
    fixups=set()
    cursor=0
    for (word,) in struct.iter_unpack("<Q",binary[tags[36]:tags[36]+tags[35]]):
        if not word&1:
            fixups.add(word)
            cursor=word+8
        else:
            check(cursor!=0,"Bad RELR bitmap")
            fixups.update(cursor+8*i for i in range(63) if word&(2<<i))
            cursor+=63*8
    addresses={m[2]:int(m[0],16) for row in symbol_text.splitlines()
               if len(m:=row.split())==3 and re.fullmatch(r"[0-9a-fA-F]+",m[0])}
    start=addresses["PPCFuncMappings"]
    manifest=(guest/"dispatch.txt").read_text(encoding="ascii").splitlines()
    check(len(manifest)>0 and text_end<start<limit-16*len(manifest),"Bad dispatch layout")
    for i,record in enumerate(manifest):
        expected,name=record.split()
        at=start+16*i
        pc,target=struct.unpack_from("<QQ",binary,at)
        check(pc==int(expected,16) and at not in fixups and at+8 in fixups and
              128<=target<text_end and not target%4 and target==addresses.get(name),
              "Incorrect linked dispatch or missing relocation for "+name)
    check(struct.unpack_from("<QQ",binary,start+len(manifest)*16)==(0,0),"Unterminated dispatch")
    print(f"PASS  {len(manifest)} linked NRO guest addresses, targets and pointer relocations")


def main():
    cli=argparse.ArgumentParser(description=__doc__)
    for name in ["devkitpro","host","guest","out"]:
        cli.add_argument("--"+name,type=Path,required=True)
    add_vulkan_option(cli)
    args=cli.parse_args()
    dk,host,guest,out=[path.resolve() for path in (args.devkitpro,args.host,args.guest,args.out)]
    out.mkdir(exist_ok=True,parents=True)
    check(out!=host and out!=guest,"Use a separate local output directory")
    cxx=tool(dk,"g++")
    bin=dk/"tools/bin"
    lib=dk/"libounce"
    env=dict(os.environ,DEVKITPRO=dk.as_posix())
    env["PATH"]=os.pathsep.join((str(cxx.parent),str(bin),env.get("PATH","")))
    def run(*args):
        subprocess.run(list(map(str,args)),cwd=out,env=env,check=True)
    module=guest/"band3-partial.o"
    check(module.is_file() and (guest/"unresolved.txt").is_file(),"Run the verified guest build first")
    check((guest/"guest_fingerprint.h").is_file(),"This guest build lacks the local image binding")
    missing=missing_imports(dk,module,out)
    flags=["-mcpu=cortex-a78c+crypto","-mtp=soft","-fPIE"]
    entry,=host.glob("main-*.o")
    run(cxx,*flags,"-std=gnu++23","-O2","-fexceptions","-ffunction-sections",
        "-fdata-sections","-c",missing,"-o","missing_imports.o")
    elf=out/"rb3nx2.elf"
    # Put the functions of one picture next to each other. A linker without
    # the option, before binutils 2.43, keeps the title's own order.
    order=[]
    if "--section-ordering-file" in subprocess.check_output([tool(dk,"ld"),"--help"],text=True):
        names=(Path(__file__).with_name("hot_functions.txt")).read_text().split()
        (out/"hot.ld").write_text(hot_order.script(names))
        order=["-Wl,--section-ordering-file=hot.ld"]
    # This native-renderer hook has no fallback call. Retain its translated
    # body so the same integrity checks apply to every graphics hook.
    run(cxx,*flags,"-specs="+(lib/"switch.specs").as_posix(),"-Wl,-Map=private.map,--gc-sections",*order,
        "-Wl,-u,__imp__OutfitConfig__CompressTextures",
        "-Wl,-u,band3_install_module","-o",elf,entry,"missing_imports.o","-L"+(lib/"lib").as_posix(),
        "-Wl,--start-group",guest/"libband3_guest.a",host/"libband3_nx2_host.a",
        *vulkan_link_flags(args.vulkan),"-lnx","-lm","-Wl,--end-group")
    symbol_text=subprocess.check_output([tool(dk,"nm"),"-g","--defined-only",elf],text=True)
    symbols={row.split()[-1] for row in symbol_text.splitlines() if row.split()}
    required={"xstart","rb3_main","band3_install_module","PPCFuncMappings",
              "SimpleTempoMap__TickToTime","SimpleTempoMap__TimeToTick","GameGem__GetHighestSlot",
              "__imp__XamInputGetState","__imp__NtAllocateVirtualMemory","__imp__XAudioSubmitRenderDriverFrame",
              "__imp__RtlImageXexHeaderField","__imp__KeGetCurrentProcessType",
              "__imp__NtOpenFile","__imp__NtReadFile","__imp__NtClose",
              "__imp__NtCreateEvent","__imp__XamGetExecutionId"}
    required.update(RENDER_HOOKS)
    required.update(PAD_HOOKS)
    required.update(MENU_HOOKS)
    if args.vulkan:
        required.update({"band3_try_display","vkCreateInstance","vkCreateViSurfaceNN",
                         "vkCreateSwapchainKHR","vkQueuePresentKHR","vkCmdBlitImage"})
    required.update("__imp__"+n for n in MENU_HOOKS)
    required.update("__imp__"+n for n in RENDER_HOOKS)
    required.update({"__imp__XGetGameRegion","__imp__VdSwap","__imp__VdInitializeRingBuffer",
                     "__imp__XMsgInProcessCall","__imp__XexLoadImage","band3_present_frame"})
    check(not required-symbols,"Missing required functions "+str(required-symbols))
    unavailable=(out/"unavailable.txt").read_text().splitlines()
    check(not any("Xbox service "+s[7:] in unavailable for s in required if s.startswith("__imp__")),
          "One of the required functions would stop at boot")
    print("Private link retained entry, game functions, dispatch, audio, memory and input",flush=True)
    run(bin/("nacptool"+suffix),"--create","RB3Nx2",AUTHOR,VERSION,"rb3nx2.nacp")
    nro=out/"rb3nx2.nro"
    icon=nx/"assets/icon.jpg"
    run(bin/("elf2nro"+suffix),elf,nro,"--nacp=rb3nx2.nacp","--icon="+str(icon))
    verify(nro,elf,icon,app="RB3Nx2")
    verify_dispatch(nro,guest,symbol_text)
    print("Private game build. Verify gameplay and timing on the target console.")


if __name__=="__main__":
    try:main()
    except (RuntimeError,ValueError,KeyError,struct.error,OSError,subprocess.CalledProcessError) as exc:
        sys.exit("Local link failed. "+str(exc))
