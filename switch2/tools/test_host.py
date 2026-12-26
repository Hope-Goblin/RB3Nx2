#!/usr/bin/env python3
"""Build and run the host-only launcher, pad, and library tests with LLVM."""
import argparse, concurrent.futures, os, subprocess, sys
from pathlib import Path
root=Path(__file__).resolve().parents[2]
cli=argparse.ArgumentParser()
cli.add_argument("--cc", type=Path, default=Path("clang"))
cli.add_argument("--out", type=Path, default=root/"switch2"/"host")
cli.add_argument("--check-header",type=Path)
args=cli.parse_args()
out=args.out.resolve()
out.mkdir(parents=True,exist_ok=True)
env=dict(os.environ)
env["PATH"]=str(args.cc.parent)+os.pathsep+env.get("PATH","")
cxx=args.cc.with_name("clang++"+args.cc.suffix)
def run(*args):
    subprocess.run([str(a) for a in args],check=True,cwd=root,env=env)
def compile_it(name):
    c=name.endswith(".c")
    obj=out/(Path(name).stem+".o")
    run(args.cc if c else cxx, "-std=c11" if c else "-std=c++23", "-O1","-mssse3",
        "-ffunction-sections","-fdata-sections","-DBAND3_NX2_HOST","-DBAND3_NX2_SDK","-Iswitch2/vendor/rexglue/include",
        "-Iswitch2/tests/mock","-I.","-Isrc","-Iswitch2","-Itests/ThirdParty","-c",name,"-o",obj)
    return obj
sources=[s for s in (root/"switch2/sources.txt").read_text().splitlines()
         if s and not s.startswith("#") and not s.endswith(("/clock.cpp","/clock_switch2.cpp")) and s not in {"switch2/main.cpp","switch2/audio.cpp","switch2/xaudio_bridge.cpp","switch2/guestmem/arena.cpp",
         "switch2/boot_input.cpp","src/process_info_posix.cpp","src/Launcher/launcher_platform.cpp"}]
tests=["library_test","pads_test","rex_input_test","launcher_test"]
with concurrent.futures.ThreadPoolExecutor(max_workers=5) as pool:
    objects=list(pool.map(compile_it, sources+["switch2/tests/"+s+".cpp" for s in tests]))
for i,t in enumerate(tests):
    exe=out/(t+(".exe" if os.name=="nt" else ""))
    deps={"rex_input_test":{"pads","usb_guitar","audio_route","microphone","usb_mic","hid_instrument_types","gip_instruments","ps3_instruments","ps4_instruments","device_view_model","player_slots","instruments","navigation","rex_input","rex_memory","input_system","device_assignment","state_merge"},
          "library_test":{"library","ini","arena"},
          "pads_test":{"pads","usb_guitar","audio_route","microphone","usb_mic","hid_instrument_types","gip_instruments","ps3_instruments","ps4_instruments","device_view_model","player_slots","instruments","navigation"}}
    libs=[o for o in objects[:-len(tests)] if t not in deps or o.stem in deps[t]]
    run(cxx,"-Wl,--gc-sections","-o",exe,*libs,objects[i-len(tests)])
    params=[out] if t=="launcher_test" else []
    if t=="launcher_test" and args.check_header:params.append(args.check_header.resolve())
    run(exe,*params)

def run_file_test(source, modules):
    test=compile_it(source)
    exe=out/(test.stem+(".exe" if os.name=="nt" else ""))
    run(cxx,"-Wl,--gc-sections","-o",exe,*dict.fromkeys(o for o in objects if o.stem in modules),test)
    run(exe,out)

run_file_test("switch2/tests/home_test.cpp",set())
run_file_test("switch2/rexfs/tests/mount_test.cpp",{"mount"})
run_file_test("switch2/rexfs/tests/window_test.cpp",{"mount","mapped_memory"})
run_file_test("switch2/tests/asset_sizes_test.cpp",{"asset_sizes"})
installer=out/("install_test"+(".exe" if os.name=="nt" else ""))
run(cxx,"-Wl,--gc-sections","-o",installer,*(o for o in objects if o.stem in {"install","asset_sizes"}),compile_it("switch2/tests/install_test.cpp"))
run(sys.executable,"-B","switch2/tests/install_test.py",installer)
run_file_test("switch2/tests/highway_clock_test.cpp",set())
run_file_test("switch2/tests/stage_rate_test.cpp",set())
run_file_test("switch2/tests/audio_teardown_test.cpp",set())
objects.append(compile_it("switch2/guestmem/arena.cpp"))
run_file_test("switch2/tests/stage_light_test.cpp",{"arena"})
run_file_test("switch2/tests/stage_constants_test.cpp",{"arena"})
run(sys.executable,"-B","switch2/tests/highway_trace_test.py")
run(sys.executable,"-B","switch2/tests/gamepad_trace_test.py")
run(sys.executable,"-B","switch2/tests/menu_trace_test.py")
run(sys.executable,"-B","switch2/tests/native_stage_test.py")

# Unmodified slopband3 tests for the modules used by the NX2 target.
# vr_pose.cpp provides SquashMatrix for the upstream billboard regression.
cases=["fps_counter","device_view","frame_compose","master_volume","player_slots",
       "post_model","shade_model","soft_raster","spot_model","audio_idle","vorbis_mdct"]
more=["switch2/vendor/rexglue/tests/unit/input/input_assignment_test.cpp","switch2/tests/upstream.cpp",
      "src/Render/vr_pose.cpp","src/Audio/vorbis_mdct.cpp"]+["tests/"+t+"_test.cpp" for t in cases]
with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
    upstream=list(pool.map(compile_it,more))
modules={"input_system","device_assignment","state_merge","instruments","device_view_model","fps_counter_model","frame_compose","master_volume",
         "player_slots","post_model","shade_model","soft_raster","spot_model"}
exe=out/("upstream.exe" if os.name=="nt" else "upstream")
run(cxx,"-Wl,--gc-sections","-o",exe,*dict.fromkeys(o for o in objects if o.stem in modules),*upstream)
run(exe,"--no-colors=true")
