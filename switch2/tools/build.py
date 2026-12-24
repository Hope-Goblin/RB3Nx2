#!/usr/bin/env python3
"""Build the RB3Nx2 host library and launcher with devkitA64 and libounce."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys

sys.dont_write_bytecode = True
from verify import APP, AUTHOR, VERSION, verify

NX = Path(__file__).resolve().parents[1]
ROOT = NX.parent
TARGET = "rb3nx2"


def add_vulkan_option(cli):
    def portlib(value):
        root = Path(value).expanduser().resolve()
        for name in ("include/vulkan/vulkan.h", "lib/libvulkan.a", "lib/libouncevk.a"):
            if not (root / name).is_file():
                raise argparse.ArgumentTypeError(f"missing {name} under {root}")
        return root

    cli.add_argument("--vulkan", type=portlib, metavar="PATH",
                     help="enable OunceVK using the Switch 2 portlib root (include/ and lib/)")


def vulkan_link_flags(root):
    # OunceVK's libvulkan.a is a linker script that also pulls in libouncevk.a.
    return ["-L" + (root / "lib").as_posix(), "-l:libvulkan.a"] if root else []


def manifest():
    files = []
    for line in (NX / "sources.txt").read_text(encoding="utf-8-sig").splitlines():
        name = line.partition("#")[0].strip()
        if not name:
            continue
        path = (ROOT / name).resolve()
        if Path(name).is_absolute() or ROOT not in path.parents or not path.is_file():
            raise ValueError(f"Expected a project source path in switch2/sources.txt, got {name}")
        if path in files:
            raise ValueError(f"Repeated file in switch2/sources.txt: {name}")
        files.append(path)
    if not files:
        raise ValueError("No launcher files listed in switch2/sources.txt")
    return files


def fingerprint(command, depfile, compiler_stamp):
    # -MT obj ensures a fixed target prefix even on hosts with drive letters.
    deps = depfile.read_text(encoding="utf-8").replace("\\\n", " ")
    if not deps.startswith("obj:"):
        raise ValueError(f"Unexpected format in {depfile}")
    names = re.findall(r"(?:\\[ #]|[^\s])+", deps[4:])
    if not names:
        raise ValueError(f"No input paths in {depfile}")
    digest = hashlib.sha256(repr((command, compiler_stamp)).encode())
    for name in names:
        item = Path(name.replace("\\ ", " ").replace("\\#", "#").replace("$$", "$"))
        digest.update(hashlib.sha256((depfile.parent / item).read_bytes()).digest())
    return digest.hexdigest()


def build():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--devkitpro", type=Path, default=os.environ.get("DEVKITPRO", "/opt/devkitpro"),
                     help="SDK root with devkitA64, libounce and tools (default DEVKITPRO)")
    add_vulkan_option(cli)
    cli.add_argument("--out", type=Path, default=NX / "build")
    cli.add_argument("-j", "--jobs", type=int, default=4)
    cli.add_argument("--rebuild", action="store_true", help="ignore saved fingerprints after SDK changes")
    args = cli.parse_args()
    if args.jobs < 1:
        cli.error("Specify a positive number of jobs.")
    sdk = args.devkitpro.expanduser().resolve()
    libs = sdk / "libounce"
    tools = sdk / "tools/bin"
    binaries = sdk / "devkitA64/bin"
    suffix = ".exe" if os.name == "nt" else ""
    cxx = binaries / ("aarch64-none-elf-g++" + suffix)
    ar = binaries / ("aarch64-none-elf-ar" + suffix)
    nm = binaries / ("aarch64-none-elf-nm" + suffix)
    packer = tools / ("elf2nro" + suffix)
    metadata = tools / ("nacptool" + suffix)
    specs = libs / "switch.specs"
    for path in (cxx, ar, nm, packer, metadata, specs, libs / "include/switch.h", libs / "lib/libounce.a"):
        if not path.is_file():
            raise FileNotFoundError(f"{path} is missing. Check --devkitpro and the SDK packages.")
    env = dict(os.environ, DEVKITPRO=sdk.as_posix())
    env["PATH"] = os.pathsep.join((str(binaries), str(tools), env.get("PATH", "")))
    sources = manifest()
    out = args.out.expanduser().resolve()
    out.mkdir(parents=True, exist_ok=True)

    def run(*argv):
        subprocess.run(list(map(str, argv)), check=True, cwd=out, env=env)

    arch = ["-mcpu=cortex-a78c+crypto", "-mtp=soft", "-fPIE"]
    flags = [*arch, "-std=gnu++23", "-O2", "-Wall", "-Wextra", "-fexceptions",
             "-ffunction-sections", "-fdata-sections", "-D__SWITCH__", "-D__SWITCH2__",
             "-DBAND3_NX2_SDK", "-DBAND3_NX2_REX_CLOCK_CORE",
             "-I", (NX / "vendor/rexglue/include").as_posix(),
             "-ffile-prefix-map=" + ROOT.as_posix() + "=.",
             "-ffile-prefix-map=" + sdk.as_posix() + "=/opt/devkitpro",
             "-Wa,-I," + ROOT.as_posix(),
             "-isystem", (libs / "include").as_posix(), "-I", ROOT.as_posix(),
             "-I", (ROOT / "src").as_posix(), "-I", NX.as_posix()]
    if args.vulkan:
        sources.extend([NX / "gpu/scene_data.cpp", NX / "gpu/vulkan.cpp"])
        flags.extend(["-DBAND3_NX2_VK", "-isystem", (args.vulkan / "include").as_posix(),
                      "-ffile-prefix-map=" + args.vulkan.as_posix() + "=/opt/devkitpro/portlibs/switch2"])
    # Assembler .incbin is invisible to the C++ dependency generator.
    fonts = sorted((NX / "assets").glob("**/*.*"))
    compiler_stamp = (cxx.stat().st_mtime_ns, [
        (font.name, hashlib.sha256(font.read_bytes()).hexdigest()) for font in fonts])

    def compile_one(source):
        relative = source.relative_to(ROOT).as_posix()
        key = source.stem + "-" + hashlib.sha256(relative.encode()).hexdigest()[:12]
        obj = out / (key + ".o")
        dep = out / (key + ".d")
        stamp = out / (key + ".hash")
        compile_flags = flags
        if source.name in ("soft_raster.cpp", "launcher_art.cpp") or source.parent == NX / "gpu":
            compile_flags = [*flags, "-O3", "-fno-fast-math", "-ffp-contract=off"]
        if source == NX / "gpu/vulkan.cpp":
            # VkFoo{VK_STRUCTURE_TYPE_FOO} intentionally zeroes the remaining fields.
            compile_flags.append("-Wno-missing-field-initializers")
        if source.suffix == ".c":
            compile_flags = ["-x", "c", "-std=gnu11"] + [x for x in flags if x not in ("-std=gnu++23", "-fexceptions")]
        cmd = [cxx, *compile_flags, "-MMD", "-MT", "obj", "-MF", dep.name,
               "-c", source.as_posix(), "-o", obj.name]
        if not args.rebuild and obj.is_file() and stamp.is_file():
            try:
                if stamp.read_text() == fingerprint(cmd, dep, compiler_stamp):
                    print("Cached", relative, flush=True)
                    return obj.name
            except (OSError, ValueError):
                pass  # Rebuild if dependencies are missing or the dependency file is malformed.
        print("Compiling", relative, flush=True)
        stamp.write_text("")
        run(*cmd)
        stamp.write_text(fingerprint(cmd, dep, compiler_stamp))
        return obj.name

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        objects = list(pool.map(compile_one, sources))
    # Keep the handoff APIs in the SDK archive even when the current launcher
    # has no consumer for them. Recreate from scratch so removed objects vanish.
    entry = objects.pop(sources.index(NX / "main.cpp"))
    archive = "libband3_nx2_host.a"
    pending = out / "libband3_nx2_host.pending.a"
    pending.unlink(missing_ok=True)
    run(ar, "rcsD", pending.name, *objects)
    pending.replace(out / archive)
    elf, nacp, nro = (TARGET + ext for ext in (".elf", ".nacp", ".nro"))
    run(cxx, *arch, "-specs=" + specs.as_posix(), "-Wl,-Map=link.map,--gc-sections",
        "-o", elf, entry, "-L" + (libs / "lib").as_posix(),
        "-Wl,--start-group", archive, *vulkan_link_flags(args.vulkan), "-lnx", "-lm", "-Wl,--end-group")
    def symbols(name):
        return subprocess.check_output([nm, "-C", "--defined-only", name], cwd=out,
                                       env=env, encoding="utf8", errors="replace")
    linked = symbols(elf)
    exported = symbols(archive)
    live = ["rex::input::InputSystem::GetStateForUI(", "rex::input::SlotAssignment::DevicesForUser(",
            "rex::chrono::Clock::QueryGuestTickCount(", "rex::thread::QueueTimerRecurring(",
            "rex::memory::Arena::Alloc(", "rex::memory::MappedMemory::Open(",
            "rex::memory::copy_and_swap_32_unaligned(", "band3::nx2::image::Inspect(",
            "rex::filesystem::HostPathFile::ReadSync(", "AudoutDriver::SubmitFrame(",
            "band3::nx2::MemoryWindows::Physical("]
    handoff = ["band3::input::CreateInputSystem(", "band3::input::ReadyInputForGame(",
               "band3::input::RemapPlayers(", "band3::nx2::StartAudioDriver(",
               "band3::render::Rasterize("]
    missing = [s for s in live if s not in linked] + [s for s in handoff if s not in exported]
    if missing:
        raise ValueError("Missing runtime symbols " + ", ".join(missing))
    print(f"PASS  {len(live)} live host symbols and {len(handoff)} library interfaces")
    run(metadata, "--create", APP, AUTHOR, VERSION, nacp)
    icon = NX / "assets/icon.jpg"
    images = ["--icon=" + str(icon)] if icon.is_file() else []
    run(packer, elf, nro, "--nacp=" + nacp, *images)
    verify(out / nro, out / elf, icon if images else None)


if __name__ == "__main__":
    try:
        build()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"Build failed. {error}")
