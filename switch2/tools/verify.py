#!/usr/bin/env python3
"""Check the RB3Nx2 image and optionally match its code to the build's AArch64 ELF."""
import argparse
import hashlib
from pathlib import Path
import struct
import sys

APP = "RB3Nx2 launcher"
AUTHOR = "HopeGobling"
VERSION = "0.26.1"


def ensure(condition, reason):
    if not condition:
        raise ValueError(reason)


def compare_elf(elf, binary, regions):
    ensure(elf.startswith(b"\x7fELF\x02\x01\x01") and len(elf) >= 64,
           "Expected little-endian ELF64")
    ensure(struct.unpack_from("<HH", elf, 16) == (3, 183), "Expected AArch64 PIE")
    start = struct.unpack_from("<Q", elf, 32)[0]
    stride, count = struct.unpack_from("<HH", elf, 54)
    ensure(stride == 56 and start + count * stride <= len(elf), "ELF table truncated")
    loads = []
    for index in range(count):
        kind, mode, offset, address, _, size, extent, _ = struct.unpack_from(
            "<II6Q", elf, start + index * stride)
        if kind == 1:
            ensure(size <= extent and offset + size <= len(elf), "Invalid ELF load range")
            loads.append((mode, address, elf[offset:offset + size]))
    ensure([x[0] for x in loads] == [5, 4, 6], "Expected executable, read-only, data segments")
    for (_, address, content), (position, length) in zip(loads, regions):
        ensure(position == address and len(content) <= length, "ELF and NRO layouts differ")
        if position == 0:
            # The packager fills the reserved NRO header from offsets 0x10 to 0x80.
            ensure(content[:16] == binary[:16], "Startup bytes differ")
            content = content[128:]
            position += 128
        ensure(binary[position:position + len(content)] == content, "ELF and NRO bytes differ")


def verify(path, elf=None, icon=None, app=APP):
    binary = path.read_bytes()
    ensure(len(binary) >= 128 and binary[16:20] == b"NRO0", "Bad NRO header")
    end = struct.unpack_from("<I", binary, 24)[0]
    regions = list(struct.iter_unpack("<II", binary[32:56]))
    last = 0
    for pos, length in regions:
        ensure(pos == last and length and not length % 4096, "Invalid NRO section bounds")
        last += length
    ensure(last == end and end + 56 <= len(binary), "Image length mismatch")
    mod = struct.unpack_from("<I", binary, 4)[0]
    ensure(128 <= mod < 4096 and binary[mod:mod + 4] == b"MOD0", "Invalid module record")
    tag = struct.pack("<4sII", b"OUN0", 2, 1)
    ensure(tag in binary[mod + 28:4096], "Missing libounce Switch 2 marker")
    magic, revision, jpg, jpg_len, meta, meta_len, _, fs_len = struct.unpack_from(
        "<4sI6Q", binary, end)
    ensure(magic == b"ASET" and revision == 0 and not fs_len, "Unexpected asset header")
    ensure(meta_len == 16384 and meta == 56 + jpg_len and end + meta + meta_len == len(binary),
           "Invalid NACP bounds")
    if jpg_len:
        ensure(jpg == 56 and binary[end + jpg:end + jpg + 2] == b"\xff\xd8",
               "Invalid JPEG record")
    if icon:
        ensure(jpg_len and icon.read_bytes() == binary[end + jpg:end + jpg + jpg_len],
               "Embedded icon differs from its source")
    nacp = binary[end + meta:]
    for location, field in [(0, app), (512, AUTHOR), (0x3060, VERSION)]:
        ensure(nacp.startswith(field.encode() + b"\0", location), f"Unexpected metadata at {location}")
    if elf:
        compare_elf(elf.read_bytes(), binary, regions)
        print("PASS  All three segments match the AArch64 ELF")
    print(f"PASS  Switch 2 NRO, {app} {VERSION}, {len(binary)} bytes")
    print(hashlib.sha256(binary).hexdigest(), path)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("image", type=Path)
    cli.add_argument("--elf", type=Path)
    cli.add_argument("--icon", type=Path)
    args = cli.parse_args()
    try:
        verify(args.image, args.elf, args.icon)
    except (ValueError, OSError) as error:
        sys.exit(f"Validation failed. {error}")

