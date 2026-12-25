#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The install on the console against made-up files, compared with prepare_assets.py."""
import os
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib

NX = Path(__file__).resolve().parents[1]
exe = Path(sys.argv[1]).resolve()
rnd = random.Random(3)


def run(*args):
    out = subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True, timeout=120)
    assert out.returncode == 0, (args, out)
    return out.stdout.splitlines()


def program(title=0x45410914, stamp=0x4E60C7FE, size=300000):
    data = bytearray(b"XEX2" + bytes(size - 4))
    struct.pack_into(">IIIII", data, 20, 2, 0x40006, 48, 0x18002, 72)
    struct.pack_into(">I", data, 60, title)
    struct.pack_into(">I", data, 76, stamp)
    data[4096:] = words(size - 4096)
    return bytes(data)


def words(n):
    part = rnd.randbytes(5000)
    out = bytearray()
    while len(out) < n:
        at = rnd.randrange(4900)
        out += part[at:at + rnd.randrange(3, 400)] if rnd.random() < .9 else rnd.randbytes(40)
    return bytes(out[:n])


def table(entries):
    """A directory table with a real tree, as on a disc."""
    names = sorted(entries)
    data, where = bytearray(), {}

    def place(lo, hi):
        if lo >= hi:
            return 0
        mid = (lo + hi) // 2
        name = names[mid]
        at = len(data)
        sector, size, folder = entries[name]
        data.extend(struct.pack("<HHIIBB", 0, 0, sector, size, 16 if folder else 0, len(name)) + name.encode())
        data.extend(b"\xff" * (-len(data) % 4))
        left, right = place(lo, mid), place(mid + 1, hi)
        struct.pack_into("<HH", data, at, left, right)
        return at // 4
    place(0, len(names))
    return bytes(data)


def disc(base, files, exe_data):
    sector, blob, gen = 64, {}, {}
    for name, data in files.items():
        gen[name] = (sector, len(data), False)
        blob[sector] = data
        sector += (len(data) + 2047) // 2048
    blob[sector] = exe_data
    root = {"DEFAULT.XEX": (sector, len(exe_data), False), "gen": (40, 0, True), "readme.txt": (sector, 5, False)}
    inner = table(gen)
    root["gen"] = (40, len(inner), True)
    outer = table(root)
    blob[40], blob[39] = inner, outer
    mark = b"MICROSOFT*XBOX*MEDIA"
    blob[32] = (mark + struct.pack("<II", 39, len(outer))).ljust(2028, b"\0") + mark
    out = bytearray(base + (max(s + (len(d) + 2047) // 2048 for s, d in blob.items())) * 2048)
    for s, d in blob.items():
        out[base + s * 2048:base + s * 2048 + len(d)] = d
    return bytes(out)


def deluxe(path, files, method=zipfile.ZIP_DEFLATED):
    with zipfile.ZipFile(path, "w", method) as z:
        for name, data in files.items():
            z.writestr(name, data)
        z.comment = b"made up"


def tree(folder):
    return {p.relative_to(folder).as_posix(): p.read_bytes() for p in folder.rglob("*") if p.is_file()}


def fnv(data):
    value = 14695981039346656037
    for b in data:
        value = ((value ^ b) * 1099511628211) & (1 << 64) - 1
    return value


with tempfile.TemporaryDirectory() as temp:
    temp = Path(temp)
    # DEFLATE: every kind of block, strategies, lengths, long distances and cut input
    count = 0
    samples = [b"", b"a", bytes(300000), rnd.randbytes(100000), words(1500000),
               rnd.randbytes(32768) * 3, bytes(rnd.choices(range(256), [2 ** -min(i, 40) for i in range(256)], k=400000))]
    for data in samples:
        for level, strategy in ((0, 0), (1, 0), (6, 0), (9, 0), (6, zlib.Z_HUFFMAN_ONLY), (6, zlib.Z_RLE), (6, zlib.Z_FIXED)):
            z = zlib.compressobj(level, zlib.DEFLATED, -15, 9, strategy)
            packed = z.compress(data) + z.flush()
            (temp / "in").write_bytes(packed)
            assert run("inflate", temp / "in", temp / "out") == ["ok"]
            assert (temp / "out").read_bytes() == data
            count += 1
            if len(packed) > 100:
                (temp / "in").write_bytes(packed[:len(packed) // 2])
                assert run("inflate", temp / "in", temp / "out") == ["damaged"]
    for _ in range(150):
        broken = bytearray(packed[:3000])
        for _ in range(4):
            broken[rnd.randrange(len(broken))] = rnd.randrange(256)
        (temp / "in").write_bytes(broken)
        assert run("inflate", temp / "in", temp / "out")[0] in ("ok", "damaged")
    print("PASS own inflate,", count, "streams from zlib, cut and damaged input")

    main = {"main_xbox.hdr": words(9000), "main_xbox_0.ark": words(9_000_000), "main_xbox_1.ark": rnd.randbytes(4 << 20),
            "main_xbox_2.ark": words(1), "other.bin": b"no"}
    update = program()
    patch = {"default.xex": update, "gen/patch_xbox.hdr": words(7000), "gen/patch_xbox_0.ark": words(2_500_000), "readme.md": b"x"}
    for base in (0, 0xFD90000):
        here = temp / ("card%d" % base)
        here.mkdir()
        assert run("find", here, "-") == ["||||0"]
        (here / "Rock Band 3 (USA).ISO").write_bytes(disc(base, main, program(stamp=1)))
        deluxe(here / "RB3DX-Xbox.zip", patch)
        (here / "a.zip").write_bytes(b"something else")
        (here / "._x.iso").write_bytes(b"")
        subprocess.run([sys.executable, "-B", str(NX / "tools/prepare_assets.py"), "--iso", str(here / "Rock Band 3 (USA).ISO"),
                        "--deluxe", str(here / "RB3DX-Xbox.zip"), "--out", str(here / "pc")], check=True, stdout=subprocess.DEVNULL)
        want = tree(here / "pc")
        total = sum(len(d) for n, d in want.items() if n != "nx2-sizes.txt")
        first = "Rock Band 3 (USA).ISO||RB3DX-Xbox.zip||%d" % total
        assert run("find", here, "-") == [first]
        good = (len(update), fnv(update))
        result = run("install", here, here / "game", *good)
        assert result == [first, "ok|%d" % total], result
        assert tree(here / "game") == want
        patches = sum(len(d) for n, d in want.items() if "main" not in n and n != "nx2-sizes.txt")
        # Again: only Deluxe is copied. A missing and a short part are made anew.
        assert run("install", here, here / "game", *good)[1] == "ok|%d" % patches
        (here / "game/gen/main_xbox_1.ark").unlink()
        (here / "game/gen/main_xbox.hdr").write_bytes(b"short")
        assert run("install", here, here / "game")[1] == "ok|%d" % (patches + (4 << 20) + 9000)
        assert tree(here / "game") == want
        # Another version of Deluxe changes nothing.
        said = run("install", here, here / "game", len(update), 1)[1]
        assert said.startswith("This is another version of Deluxe") and tree(here / "game") == want
    # Stopping leaves no program and no half file, and the next one goes on.
    said = run("stop", here, here / "second")[1]
    left = tree(here / "second")
    assert said.startswith("stopped|") and "default.xex" not in left and all(want[n] == d for n, d in left.items()), said
    assert run("install", here, here / "second")[1].startswith("ok|") and tree(here / "second") == want
    print("PASS install equals prepare_assets.py, resume, repair, stop and version check")

    def check(name, iso=None, archive=None):
        folder = temp / name
        folder.mkdir()
        (folder / "a.iso").write_bytes(iso if iso is not None else whole)
        if callable(archive):
            archive(folder / "b.zip")
        else:
            (folder / "b.zip").write_bytes(archive if archive is not None else packed)
        return folder, run("find", folder, "-")[0].split("|")
    small = {"main_xbox.hdr": b"h" * 90, "main_xbox_0.ark": words(50000)}
    whole = disc(0, small, program(stamp=1))
    deluxe(temp / "good.zip", patch)
    packed = (temp / "good.zip").read_bytes()
    assert check("fine")[1][1::2] == ["", ""]
    assert "not complete" in check("cut iso", iso=whole[:-310000])[1][1]
    assert "not an Xbox 360" in check("other iso", iso=bytes(200000))[1][1]
    assert "PlayStation 3" in check("ps3 iso", iso=bytes(2048) + b"PlayStation3" + bytes(200000))[1][1]
    assert "not an Xbox 360" in check("other game", iso=disc(0, small, program(title=0x41560817)))[1][1]
    assert "not an Xbox 360" in check("missing part", iso=disc(0, {"main_xbox.hdr": b"h", "main_xbox_1.ark": b"a"}, program()))[1][1]
    assert "damaged" in check("cut zip", archive=packed[:-500])[1][3]
    assert "not RB3DX" in check("old update", archive=lambda p: deluxe(p, patch | {"default.xex": program(stamp=5)}))[1][3]
    assert "not RB3DX" in check("ps3", archive=lambda p: deluxe(p, {"gen/patch_ps3.hdr": b"x"}))[1][3]
    assert check("stored", archive=lambda p: deluxe(p, patch, zipfile.ZIP_STORED))[1][3] == ""
    assert run("install", temp / "stored", temp / "stored/game")[1].startswith("ok|")
    # Damage inside the archive part: found by the checksum.
    broken = bytearray((temp / "stored/b.zip").read_bytes())
    broken[-300000] ^= 1
    folder, _ = check("flipped", archive=bytes(broken))
    assert "damaged" in run("install", folder, folder / "game")[1]
    assert "default.xex" not in tree(folder / "game") and not list(folder.rglob("*.part"))
    for i in range(300):
        broken = bytearray(whole)
        for _ in range(6):
            broken[rnd.randrange(32 * 2048, 41 * 2048) if rnd.random() < .5 else 39 * 2048 + rnd.randrange(80)] = rnd.randrange(256)
        (temp / "fine/a.iso").write_bytes(broken)
        run("find", temp / "fine", "-")
    print("PASS wrong, cut and damaged files are refused, 300 damaged directory tables")
