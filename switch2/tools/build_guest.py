#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compile local ReXGlue output and produce a relocatable AArch64 module, not an NRO."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import dsp_registers
import stack_registers
import music_polls
import native_stage
import local_registers
import frame_registers
from build import add_vulkan_option

nx = Path(__file__).resolve().parents[1]
guest = nx/"guest"
suffix = ".exe" if os.name == "nt" else ""
RENDER_HOOKS={"ProcCounter__ProcCommands","RndCam__Select","DxCam__Select","RndShader__SelectConfig",
              "DxMesh__SetTransforms","NgMat__SetRegularShaderConst",
              "DxParticleSys__DrawParticles","RndParticleSys__MoveParticles","NgLight__RenderShadows","RndShadowMap__PrepShadow","RndVelocityBuffer__Draw",
              "RndTexBlender__DrawShowing","NgSpotlightDrawer__RenderScene","RndSoftParticleBuffer__DoPost","NgPostProc__DoBloom","NgDOFProc__DoPost","TrackDir__DrawShowing","GemTrack__Hit","GemTrack__Miss",
              "DxMesh__DrawShowing","DxMultiMesh__DrawShowing","DxMesh__DrawFaces","DxTex__MakeDrawTarget",
              "DxTex__FinishDrawTarget","DxRnd__DrawRect_82733538","DxRnd__Present",
              "DxRnd__DoPostProcess","OutfitConfig__CompressTextures","OutfitConfig__MatSwap__Compose",
              "rex_sub_828644C0","rex_sub_828640D0","rex_sub_82863B70"}
PAD_HOOKS={"XinputJoypadThreadStart","XinputJoypadThreadDestruction","Game__UpdatePausedState",
           "JoypadPollCommon","JoypadPollForButton","rb3_ReadSingleXinputJoypad"}
MENU_HOOKS={"BinStream__ReadEndian","UIManager__PushScreen","UIScreen__Enter","SongPreview__Start","LoadMgr__Poll",
            "LoadMgr__PollFrontLoader","SynchronizationEvent__Wait"}
EFFECT_HOOKS={"DSP__Synapse__Synapse__ProcessInPlace","EQEffect__Process",
              "CompressionEffect__Process","DelayEffect__Process"}
AUDIO_HOOKS={"XAUDIO2__CX2Engine__DestroyPendingFilters"}
MIC_HOOKS={"ExternalMicThreadEntry","MicXbox__Poll"}
MATH_HOOKS={"_Multiply_Matrix3","rb3_Multiply_824EF508","rb3_Multiply_8227DE10"}
TITLE_HOOKS=RENDER_HOOKS|PAD_HOOKS|MENU_HOOKS|EFFECT_HOOKS|AUDIO_HOOKS|MIC_HOOKS|MATH_HOOKS|{"mdct_backward","vorbis_book_decodev_add","decode_packed_entry_number"}


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def layout(gen, out, host_cc=None):
    # Independent output tables must agree on names, ranges and addresses.
    init = (gen/"band3_init.cpp").read_text()
    table = re.findall(r"\{ (0x[\da-fA-F]+), (\w+) \}", init)
    other = re.findall(r"SetFunction\((0x[\da-fA-F]+), (\w+)\);",
                       (gen/"band3_register.cpp").read_text())
    check(table and table == other and "{ 0, nullptr }" in init, "Module tables disagree")
    addresses = [int(addr,16) for addr,_ in table]
    check(addresses == sorted(set(addresses)), "Duplicate or unsorted address")
    cfg = dict(re.findall(r"#define REX_(\w+) (0x\w+?)ull", (gen/"band3_pch.h").read_text()))
    start, size, reserve = [int(cfg[k],16) for k in ("CODE_BASE","CODE_SIZE","THUNK_RESERVE_SIZE")]
    slots = (size + reserve)//4
    check(all(start <= a < start+size and a%4 == 0 for a in addresses), "Invalid function slot")
    (out/"dispatch.txt").write_text("".join(f"{pc} {name}\n" for pc,name in table),encoding="ascii")
    (out/"module_layout.h").write_text(
        "#pragma once\nnamespace band3::nx2::layout {\n"
        f"inline constexpr unsigned base={start}u, count={len(table)}u, slots={slots}u;\n"
        "}\n")
    if host_cc:
        # Test the real layout with local stand-ins only for the pointer values.
        (out/"host_mappings.inc").write_text("".join(
            f"{{{addr},{'odd_slot' if i%2 else 'even_slot'}}},\n"
            for i,(addr,_) in enumerate(table)))
        exe = out/("test_dispatch"+suffix)
        env = dict(os.environ, PATH=str(host_cc.parent)+os.pathsep+os.environ.get("PATH",""))
        subprocess.run([host_cc,"-std=c++23","-O1","-I",out,"-I",out/"headers",
                        guest/"dispatch.cpp",guest/"dispatch_test.cpp","-o",exe],check=True,env=env)
        subprocess.run([exe], check=True, env=env)
    return table


def translated(files, table, out):
    # v0.10.1 emits an exception for an unconditional branch-and-link in
    # Deluxe's startup path. Handle both overlapping function definitions.
    # Check the decoded form and resolve the target using the generated map.
    # Keep the SDK output intact. Only the compiler sees a corrected copy.
    targets = dict(table)
    alternative = out/"translated"
    alternative.mkdir(exist_ok=True)
    result, names = [], set()
    phases = ("xstart","XapiInitProcess","XapiInitHeap","mtinit",
              "rex_sub_828449E8","init_cpp","rb3_main","App__RunWithoutDebugging")
    # The TU5 app constructor has two overlapping translations. Stamp
    # successful returns, leaving every initialization call intact.
    initialization = (("82271018","SystemInit"),("82271174","SynthInit"),
        ("82271234","ObjDirPtr_ObjectDir_LoadFile"),("822712C0","BandInit"),
        ("82271300","GameInit"),("82271470","FileCache__PollUntilLoaded"),
        ("82271488","PostCacheCall"),("82271494","CharSync__UpdateCharCache"),("82271564","LoadMgr__PollUntilEmpty"),
        ("82271590","Splash__EndSplasher"))
    marked=0
    ui_calls=(("82806250","ObjDirPtr_ObjectDir_LoadFile","LastUiDirectory"),
              ("8280628C","PreloadSharedSubdirs","PreloadSharedSubdirs"),
              ("828062F8","Hmx__Object__Handle","UiInitMessage"),
              ("82536A58","UIManager__Init","UIManager__Init"))
    ui_sites=[0]*len(ui_calls)
    seen=set()
    hooked=set()
    library_preview_calls=splash_wait_calls=0
    # Only move DataNodes when the exact TU5 copy, destruction and
    # reference-count paths have been checked. Unknown versions fall
    # back to the original loops without any source edits.
    resize_signatures={
        "DataArray__Resize":"b3bf7ca8bbbefda616c08dfe9741b6ae75ed6d3a3721c2fce023a794beae6adf",
        "DataNode__sdtor":"07ef7c9c18b4a956ee2a10720b2bdf06999c43b9e1b9ae3ecb9fbccbeac1a721",
        "DataArray__Release":"1bffefd71c77a132faaeed48bc6826306299900f8837e989e0a87fca7fc165ac",
        "DataNode__ct_8274A9D0":"519dd18c416b24948519cb2ec161789eeeff9cdc036b51b2b87fdff1476600ec",
    }
    resize_seen={}
    resize_index=None
    dsp_defs,dsp_locs={},{}
    music={}
    uploads=0
    hook_def=re.compile(r"^DEFINE_REX_FUNC\(("+"|".join(sorted(TITLE_HOOKS))+r")\) \{",re.M)
    cooperative=gpu_poll=chunk_poll=mix_poll=0
    phase_def=re.compile(r"^DEFINE_REX_FUNC\(("+"|".join(phases)+r")\) \{",re.M)
    pattern = re.compile(r'// bcl 20,lt,(0x[0-9a-fA-F]+)\s+// UNIMPLEMENTED: bcl\s+'
                         r'REX_UNIMPLEMENTED\((0x[0-9a-fA-F]+), "bcl"\);')
    for file in files:
        text = file.read_text(encoding="utf8")
        original=text
        dsp_registers.collect(original,dsp_defs,dsp_locs,len(result))
        text=stack_registers.apply(text)
        # Raw DEFLATE prefixes for ChunkStream only. Verify the entire
        # TU5 decoder before using its scratch registers. Unknown builds
        # retain the original loop. Never redirect its backward edge.
        marker="DEFINE_REX_FUNC(inflate_fast) {"
        if marker in original:
            begin=original.index(marker)
            body=original[begin:original.index("\n}",begin)]
            if hashlib.sha256(body.encode()).hexdigest()=="e4150891e7be82b5b81d5315793a2ab12027d4cd65e1bd7a7736ccbcd0b90852":
                check(body.count("loc_82B57890:")==1,"Unexpected inflater loop")
                text=text[:begin]+'extern "C" bool nx2_chunk_inflate_prefix(PPCContext&,unsigned char*) noexcept;\n'+text[begin:].replace(
                    "loc_82B57890:", "nx2_chunk_inflate_prefix(ctx,base);\nloc_82B57890:",1)
                print("Verified TU5 chunk decoder prefix",flush=True)
        music_polls.collect(original,music,len(result))
        for symbol in resize_signatures:
            marker="DEFINE_REX_FUNC("+symbol+") {"
            if marker not in original:continue
            begin=original.index(marker)
            body=original[begin:original.index("\n}",begin)]
            resize_seen[symbol]=hashlib.sha256(body.encode()).hexdigest()
            if symbol=="DataArray__Resize":resize_index=len(result)
        names.update(re.findall(r"^DEFINE_REX_FUNC\((\w+)\)", text, re.M))
        if "REX_UNIMPLEMENTED(" in text:
            calls = set()
            def lower(m):
                dest, site = (int(k,16) for k in m.groups())
                check(site == 0x82272E90 and dest == 0x82270080, "Unknown bcl site")
                target = targets[f"0x{dest:08X}"]
                check(target == "App__RunWithoutDebugging", "Unexpected startup mapping")
                calls.add(target)
                return f"ctx.lr = 0x{site+4:08X};\n\t{target}(ctx, base);"
            text = pattern.sub(lower, text)
            check("REX_UNIMPLEMENTED(" not in text, "Unhandled instruction in "+file.name)
            first, rest = text.split("\n",1)
            check(first.startswith('#include "band3_funcs.'), "Unexpected file prologue")
            text = first + "\n" + "".join(f"DECLARE_REX_FUNC({n});\n" for n in sorted(calls)) + rest
        # Eight one-shot breadcrumbs survive a later guest hang or crash.
        # Only instrument the private build copy, never modify codegen output.
        def phase(m):
            name=m[1]
            check(name not in seen,"Duplicate phase "+name)
            seen.add(name)
            return m[0]+f'\n\tband3_phase({phases.index(name)}, "{name}");'
        text,count=phase_def.subn(phase,text)
        if "ctx.lr = 0x82271590;" in text:
            for i,(lr,label) in enumerate(initialization):
                call = rf"ctx\.lr = 0x{lr};\s*{label}\(ctx, base\);"
                if lr=="82271488":
                    call = r"ctx\.lr = 0x82271488;\s*REX_CALL_INDIRECT_FUNC\(ctx\.ctr\.u32\);"
                text,hits = re.subn(call,lambda m:m[0]+f'\n\tband3_phase({len(phases)+i}, "{label}");',text)
                check(hits==1,"Unexpected TU5 initialization at "+lr)
            count+=1
            marked+=1
        for i,(lr,func,label) in enumerate(ui_calls):
            if "ctx.lr = 0x"+lr+";" not in text:continue
            call=rf"ctx\.lr = 0x{lr};\s*{func}\(ctx, base\);"
            text,hits=re.subn(call,lambda m:m[0]+f'\n\tband3_phase({len(phases)+len(initialization)+i}, "{label}");',text)
            ui_sites[i]+=hits
            count+=hits
        def wrap(m):
            name=m[1]
            check(name not in hooked,"Repeated render function "+name)
            hooked.add(name)
            # Keep the original body under the SDK's __imp__ name. References
            # and the dispatch table enter the matching typed scene wrapper.
            return f"REX_EXTERN({name});\nREX_EXTERN(__imp__{name}) {{"
        text=hook_def.sub(wrap,text)
        # Streaming copies into the two buffers allocated by the guest
        # DrawFaces path. Keep the allocation, submit and return addresses.
        copy_site=r"(ctx\.lr = 0x82737E(?:A0|B8);\s*)XMemCpyStreaming_WriteCombined\(ctx, base\);"
        if "ctx.lr = 0x82737EA0;" in text:
            text,n=re.subn(copy_site,r"\1rexcrt_memcpy(ctx, base);",text)
            check(n==2,"Unexpected draw buffer upload calls")
            uploads+=n
        # Check the TU5 splash worker's post-draw event before adjusting
        # its timeout in menu.cpp. Other synchronization waits stay intact.
        if "DEFINE_REX_FUNC(Splash__Draw)" in text:
            body=text.split("DEFINE_REX_FUNC(Splash__Draw)",1)[1].split("\n}",1)[0]
            splash_wait_calls+=len(re.findall(
                r"ctx\.r3\.s64\s*=\s*ctx\.r31\.s64\s*\+\s*144;\s*// bl 0x82527ab0\s*"
                r"ctx\.lr\s*=\s*0x82741948;\s*SynchronizationEvent__Wait\(ctx, base\);",body,re.I))
        # menu.cpp identifies the TU5 automatic preview by its return PC.
        # Fail a new translation at build time if that call site moves.
        if "DEFINE_REX_FUNC(MusicLibrary__CheckSongPreview)" in text:
            body=text.split("DEFINE_REX_FUNC(MusicLibrary__CheckSongPreview)",1)[1].split("\n}",1)[0]
            library_preview_calls+=len(re.findall(
                r"ctx\.lr\s*=\s*0x8253bda0;\s*SongPreview__Start\(ctx, base\);",body,re.I))
        if "DEFINE_REX_FUNC(anon__RunXinputJoypadLoop)" in text:
            # One full four-pad pass. Yield at the original worker's 4 ms
            # sleep, after CriticalSection_Exit. Restore the real guest stack
            # and registers through its existing loop epilogue.
            begin=text.index("DEFINE_REX_FUNC(anon__RunXinputJoypadLoop)")
            end=text.index("\n}",begin)
            loop=text[begin:end]
            check(loop.count("rb3_Sleep(ctx, base);")==1 and "loc_8252A37C:" in loop and
                  loop.index("CriticalSection_Exit(ctx, base);")<loop.index("ctx.lr = 0x8252A370;")<
                  loop.index("rb3_Sleep(ctx, base);")<loop.index("loc_8252A37C:"),"Unexpected pad loop")
            loop=loop.replace("rb3_Sleep(ctx, base);","goto loc_8252A37C;")
            text=text[:begin]+loop+text[end:]
            cooperative+=1
        # The title spins at native D3D fences. Yield there so the other
        # command producers and vblank can run, then let the title recheck.
        spin="DEFINE_REX_FUNC(rex_sub_8285AFF8) {"
        if spin in text:
            check(text.count(spin)==1 and "ctx.lr = 0x8285B078;" in text,"Unexpected graphics wait loop")
            text='extern "C" void band3_gpu_poll(unsigned,unsigned,unsigned);\n'+text.replace(
                spin,spin+'\n\tband3_gpu_poll(ctx.r13.u32, ctx.r3.u32, (unsigned)ctx.lr);')
            gpu_poll+=1
        # GetParameters spins with db16cyc when a mixer still owns the
        # parameter buffer. Give it time to finish, then retry the original
        # guest compare/exchange. Do not change the buffer or guest result.
        if "DEFINE_REX_FUNC(CXAPOParametersBase__GetParameters) {" in text:
            spin="goto loc_82BBF7A4;"
            check(text.count(spin)==1 and "if (!ctx.cr6.eq) goto loc_82BBF808;" in text,
                  "Unexpected XAPO parameter wait loop")
            text='extern "C" void band3_mix_poll(unsigned,unsigned);\n'+text.replace(
                spin,'band3_mix_poll(ctx.r13.u32, ctx.r7.u32);\n\t'+spin)
            mix_poll+=1
        # Yield on EOF polling only in asynchronous chunk streams. The
        # decompression worker signals completion between these polls.
        chunk="DEFINE_REX_FUNC(ChunkStream__Eof) {"
        if chunk in text:
            check(text.count(chunk)==1 and "ctx.lr = 0x827CB4CC;" in text,"Unexpected chunk wait loop")
            text='extern "C" void band3_chunk_poll(unsigned);\n'+text.replace(
                chunk,chunk+'\n\tband3_chunk_poll(ctx.r13.u32);')
            chunk_poll+=1
        text=native_stage.apply(text,original)
        if count:
            text='extern "C" void band3_phase(unsigned,const char*) noexcept;\n'+text
        if text!=original:
            file = alternative/file.name
            file.write_text(text,encoding="utf8")
        result.append(file)
    if resize_seen==resize_signatures and resize_index is not None:
        f=result[resize_index]
        text=f.read_text(encoding="utf8")
        begin=text.index("DEFINE_REX_FUNC(DataArray__Resize) {")
        end=text.index("\n}",begin)
        body=text[begin:end]
        check(body.count("loc_8274C260:")==1 and body.count("loc_8274C304:")==1,
              "Unexpected array resize loop")
        body=body.replace("loc_8274C260:", "loc_8274C260:\n\tif (nx2_resize_grow(ctx, base)) goto loc_8274C304;")
        dcl='extern "C" bool nx2_resize_grow(PPCContext&, unsigned char*) noexcept;\n'
        result[resize_index]=alternative/f.name
        result[resize_index].write_text(text[:begin]+dcl+body+text[end:],encoding="utf8")
        print("Verified TU5 DataArray growth and three dependent routines",flush=True)
    check(uploads==2,"Missing TU5 draw buffer uploads")
    if music_polls.apply(result,alternative,music):
        print("Verified TU5 music staging, bounded receiver and decoder handoff",flush=True)
    else:
        print("Leaving original music polling limits on unknown reader",flush=True)
    optimized=dsp_registers.apply(result,alternative,dsp_defs,dsp_locs)
    print(f"Verified {len(optimized)} audio and graphics routines for ARM register caching",flush=True)
    result,local=local_registers.apply(result,alternative)
    print("Kept {registers} flag and scratch registers local in {functions} functions, folded {operands} operands, dropped {returns} link restores, "
          "{kept} functions unchanged".format(**local),flush=True)
    if not os.environ.get("NX2_SHARED_REGISTERS"):     # for a comparison without this pass
        result,frame,program=frame_registers.apply(result,alternative,TITLE_HOOKS)
        print("Rewrote {functions} functions, dropped {saved} saved registers and {elided} context stores, kept {kept}, "
              "dropped {links} link saves and {sets} link values".format(**frame),flush=True)
        # full_host.cpp checks that nothing reaches these through a pointer.
        (out/"shared-registers.txt").write_text("\n".join(sorted(
            f.name for f in program.functions.values() if f.nvread or f.nvwrite))+"\n")
    check(seen==set(phases),"Unexpected startup phases "+str(set(phases)-seen))
    check(marked==2,"Missing TU5 initialization trace sites")
    check(ui_sites==[2]*len(ui_calls),"Unexpected TU5 UI startup trace sites")
    check(hooked==TITLE_HOOKS and cooperative==1 and gpu_poll==1 and chunk_poll==1 and mix_poll==1,"Missing title hooks "+str(TITLE_HOOKS-hooked))
    check(library_preview_calls==1,"Unexpected TU5 Music Library automatic preview call site")
    check(splash_wait_calls==1,"Unexpected TU5 splash movie wait call site")
    check("rb3_main" in names and "App__RunWithoutDebugging" in names, "Missing main functions")
    print(f"{len(names)} translated functions, {len(table)} registered addresses",flush=True)
    return result, names


def headers(out, sdk):
    include = sdk/"include"
    check('REXGLUE_VERSION_STRING "0.10.1"' in (include/"rex/version.h").read_text(),
          "Use the ReXGlue 0.10.1 release package")
    overlay = out/"overlay/rex"
    (overlay/"platform").mkdir(exist_ok=True,parents=True)
    shutil.copyfile(nx/"vendor/rexglue/include/rex/platform.h",overlay/"platform.h")
    # This target links statically. Omit desktop library names on Switch 2.
    dyn = (include/"rex/platform/dynlib.h").read_text()
    problem = "#error No library names provided for the target platform."
    check(dyn.count(problem)==1, "Unexpected dynlib interface")
    (overlay/"platform/dynlib.h").write_text(dyn.replace(problem,
        "#if !REX_PLATFORM_SWITCH2\n"+problem+"\n#endif"))
    (out/"headers/rex/ppc").mkdir(exist_ok=True,parents=True)
    shutil.copyfile(include/"rex/ppc/func.h",out/"headers/rex/ppc/func.h")
    shutil.copyfile(guest/"prefix.h",out/"guest.h")


def tool(dk, name):
    return dk/"devkitA64/bin"/("aarch64-none-elf-"+name+suffix)


# Generated statements load, change and store one value at a time. Level 2
# removes far more of that than level 1. Vectorizing it only adds shuffles.
SCALAR=["-fno-tree-vectorize","-fno-tree-slp-vectorize"]


def flags(dk,sdk,gen,out):
    return ["-std=gnu++23","-O2",*SCALAR,"-mcpu=cortex-a78c+crypto","-fPIE","-mtp=soft",
            "-D__SWITCH__","-D__SWITCH2__","-I",out/"overlay","-I",gen,"-I",sdk/"include",
            "-isystem",dk/"libounce/include","-I",out,"-I",nx,"-I",nx.parent,"-I",nx.parent/"src",
            "-DSPDLOG_FMT_EXTERNAL","-DSPDLOG_COMPILED_LIB","-DFMT_HEADER_ONLY",
            # Level 2 may otherwise delete a guest loop that waits forever.
            "-fno-finite-loops","-fno-delete-null-pointer-checks",
            "-fno-strict-aliasing","-fwrapv","-fno-fast-math","-ffp-contract=off",
            "-ffunction-sections","-fdata-sections"]


def compile_one(cxx, common, file, out, precompiled):
    obj = out/(file.stem+".o")
    log = out/(file.stem+".log")
    extra = ["-include",out/"guest.h","-Werror=invalid-pch"] if precompiled else []
    with log.open("wb") as stream:
        code = subprocess.run([cxx,*common,*extra,"-c",file,"-o",obj],
                              stdout=stream,stderr=stream).returncode
    if code:
        raise RuntimeError("Compilation failed. See "+str(log))
    print("Compiled",file.name,flush=True)
    return obj


def bind_version(xex,out):
    with xex.open("rb") as stream:
        image=stream.read(32*1024*1024+1)
    check(len(image)<=32*1024*1024 and image[:4]==b"XEX2","Unexpected guest image")
    value=14695981039346656037
    for byte in image:
        value=((value^byte)*1099511628211)&0xffffffffffffffff
    (out/"guest_fingerprint.h").write_text(
        "#pragma once\nnamespace band3::nx2::layout {\n"
        f"inline constexpr unsigned long long fileSize={len(image)}ull, fingerprint={value}ull;\n"
        "}\n")


def runtime_sources():
    sources = [guest/name for name in ("dispatch.cpp","critical.cpp","crt.cpp","xam_input.cpp",
                                       "time_imports.cpp","xaudio.cpp","effect_idle.cpp","audio_teardown.cpp","heap.cpp","sync.cpp","resize.cpp",
                                       "log_sink.cpp","mmio.cpp","engine.cpp","boot.cpp",
                                       "files.cpp","events.cpp","threads.cpp","video.cpp","system_alloc.cpp",
                                       "modules.cpp","xmp.cpp","scene.cpp","draw_rect.cpp","draw_mesh.cpp",
                                       "ring.cpp","title_hooks.cpp","checksum.cpp","aes_service.cpp","joypad.cpp","menu.cpp",
                                       "notify.cpp","content.cpp","save_data.cpp","song_ids.cpp","profile.cpp","ke_events.cpp","workers.cpp","xma.cpp","mic_hook.cpp")]
    sources += [guest/"chunk_inflate.cpp",guest/"audio_mdct.cpp",guest/"matrix_math.cpp",nx.parent/"src/Audio/vorbis_mdct.cpp"]
    sources += [nx.parent/"src/Render/sync_gpu/sync_cp.cpp"]
    sources += [nx/"guestmem/exports.cpp",nx/"image/metadata.cpp",nx/"image/xam.cpp"]
    return sources


def platform_objects(dk,sdk,gen,out,vulkan=None):
    sources=runtime_sources()
    def compile_platform(src):
        opts=flags(dk,sdk,gen,out)
        if src.name in ("scene.cpp","draw_rect.cpp","draw_mesh.cpp","chunk_inflate.cpp","audio_mdct.cpp","vorbis_mdct.cpp","effect_idle.cpp"):
            opts=["-O3" if o=="-O2" else o for o in opts if o not in SCALAR]
        # Keep the generated code and its precompiled header independent of the renderer.
        if vulkan and src.name == "scene.cpp":
            opts.append("-DBAND3_NX2_VK")
        return compile_one(tool(dk,"g++"),opts,src,out,False)
    with ThreadPoolExecutor(max_workers=2) as pool:
        return list(pool.map(compile_platform,sources))


def link(dk,out,objects,names,host):
    # Keep only the private game module in the archive. A partial link with
    # the real NX2 host library then exposes the exact outstanding imports.
    check(host.is_file(), "Build the host library first")
    archive = out/"libband3_guest.a"
    pending = out/"pending.a"
    pending.unlink(missing_ok=True)
    subprocess.run([tool(dk,"ar"),"rcsD",pending,*[obj.name for obj in objects]],cwd=out,check=True)
    pending.replace(archive)
    module = out/"band3-partial.o"
    subprocess.run([tool(dk,"ld"),"-r","-o",module,"--whole-archive",archive,
                    "--no-whole-archive",host],cwd=out,check=True)
    with module.open("rb") as f:
        hdr=f.read(20)
        check(hdr[:6]==b"\x7fELF\x02\x01" and hdr[16:20]==b"\x01\x00\xb7\x00","Bad ELF target")
    nm = tool(dk,"nm")
    raw = subprocess.check_output([nm,"-g","--defined-only",module],text=True)
    pairs = {m[2]:m[1] for l in raw.splitlines() if len(m:=l.split())==3}
    bad = [n for n in names if pairs.get(n)!=("T" if n in TITLE_HOOKS else "W") or pairs.get("__imp__"+n)!="T"]
    check(not bad, f"{len(bad)} invalid strong/weak function pairs. First {bad[:3]}")
    imports = subprocess.check_output([nm,"-C","--undefined-only",module],text=True)
    unresolved = sorted({l.strip()[2:] for l in imports.splitlines() if l.strip().startswith("U ")})
    missing = [n for n in unresolved if n.startswith("__imp__")]
    check(not any("ResolveIndirectFunction" in n or "QueryGuestTickCount" in n or
                  "global_critical_region::mutex" in n for n in unresolved),"Dispatch, clock or mutex missing")
    (out/"unresolved.txt").write_text("\n".join(unresolved)+"\n",encoding="utf8")
    print(f"PASS  AArch64 partial link, {len(names)} originals and {len(RENDER_HOOKS)} render hooks")
    print(f"Remaining external symbols {len(unresolved)}, including {len(missing)} Xbox imports")
    print("This relocatable module still needs the runtime before it can execute.")


def main():
    cli=argparse.ArgumentParser(description=__doc__)
    for k in ("devkitpro","sdk","generated","out","host"):
        cli.add_argument("--"+k,type=Path,required=True)
    add_vulkan_option(cli)
    cli.add_argument("--host-cxx",type=Path,help="Optional host compiler for address table checks")
    cli.add_argument("-j","--jobs",type=int,default=4)
    cli.add_argument("--resume",action="store_true",help="Reuse verified objects from the same output directory")
    args=cli.parse_args()
    if args.jobs < 1: cli.error("Choose a positive job count")
    dk,sdk,gen,out,host = [p.resolve() for p in (args.devkitpro,args.sdk,args.generated,args.out,args.host)]
    out.mkdir(parents=True,exist_ok=args.resume)
    marker=out/"nx2-objects.txt"
    if any(out.iterdir()) and (not marker.is_file() or marker.read_text()!="band3 nx2 guest"):
        cli.error("Choose an empty output directory or one created by this builder")
    marker.write_text("band3 nx2 guest")
    headers(out,sdk)
    bind_version(gen.parent/"assets/default.xex",out)
    table = layout(gen,out,args.host_cxx)
    listed = re.findall(r"\$\{CMAKE_CURRENT_LIST_DIR\}/(band3_\w+(?:\.\d+)?\.cpp)",
                        (gen/"sources.cmake").read_text())
    check(listed and len(set(listed))==len(listed),"Missing or duplicate files in sources.cmake")
    files,names = translated([gen/name for name in listed],table,out)
    common = flags(dk,sdk,gen,out)
    cxx = tool(dk,"g++")
    # A stopped process can leave an incomplete object. Only trust a successful
    # compilation with matching input and output hashes. SDK headers vary by release.
    inputs=hashlib.sha256(repr([str(cxx),cxx.stat().st_mtime_ns,*map(str,common)]).encode())
    inputs.update((nx/"guestmem/fold.h").read_bytes())
    for base in (gen,out/"overlay",sdk/"include"):
        for f in sorted(base.rglob("*")):
            if f.is_file() and f.suffix in {".h",".hpp",".inl",".inc"}:
                inputs.update(f.relative_to(base).as_posix().encode())
                inputs.update(hashlib.sha256(f.read_bytes()).digest())
    inputs.update((out/"guest.h").read_bytes())
    pch=out/"guest.h.gch"
    subprocess.run([cxx,*common,"-x","c++-header",out/"guest.h","-o",pch],check=True)
    def cached(file):
        obj=out/(file.stem+".o")
        stamp=out/(file.stem+".sha256")
        key=inputs.copy()
        key.update(file.read_bytes())
        def identity():
            return key.hexdigest()+" "+hashlib.sha256(obj.read_bytes()).hexdigest()
        if args.resume and obj.is_file() and stamp.is_file() and stamp.read_text()==identity():
            return obj
        stamp.write_text("")
        compile_one(cxx,common,file,out,True)
        stamp.write_text(identity())
        return obj
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        compiled = list(pool.map(cached,files))
    print(f"Verified {len(compiled)} generated object files",flush=True)
    link(dk,out,compiled+platform_objects(dk,sdk,gen,out,args.vulkan),names,host)


if __name__=="__main__":
    try:
        main()
    except (ValueError,KeyError,RuntimeError,OSError,subprocess.CalledProcessError) as error:
        sys.exit("Guest build failed. "+str(error))
