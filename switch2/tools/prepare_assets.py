#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Prepare a new private game directory from an Xbox 360 ISO and the Xbox Deluxe ZIP."""
import argparse
import os
from pathlib import Path
import re
import shutil
import struct
import tempfile
import zipfile


def require(ok, message):
    if not ok:
        raise ValueError(message)


class Disc:
    """Read bounded XDVDFS directory tables and selected file extents only."""
    def __init__(self, fp):
        self.fp = fp
        self.length = fp.seek(0, os.SEEK_END)
        for base in (0, 0xFD90000, 0x2080000):
            fp.seek(base + 32 * 2048)
            desc = fp.read(2048)
            if len(desc) == 2048 and desc[:20] == desc[-20:] == b"MICROSOFT*XBOX*MEDIA":
                self.base = base
                self.root = self.directory(*struct.unpack_from("<II", desc, 20))
                return
        raise ValueError("No supported Xbox game partition found")

    def offset(self, sector, size):
        pos = self.base + 2048 * sector
        require(pos + size <= self.length, "File extends beyond the end of the image")
        return pos

    def directory(self, sector, size):
        require(14 <= size <= 1048576, "Invalid directory table size")
        self.fp.seek(self.offset(sector, size))
        data = self.fp.read(size)
        stack, seen, result = [0], set(), {}
        while stack:
            pos = stack.pop()
            require(pos not in seen and pos + 14 <= len(data), "Invalid directory tree")
            seen.add(pos)
            left, right, start, length, flags, n = struct.unpack_from("<HHIIBB", data, pos)
            require(n and pos + 14 + n <= len(data), "Invalid filename length")
            name = data[pos+14:pos+14+n].decode("latin1").lower()
            require(name not in result, "Duplicate directory entry")
            result[name] = (start, length, bool(flags & 16))
            stack.extend(i*4 for i in (left, right) if i)
        return result

    def main_files(self):
        sector, size, is_dir = self.root["default.xex"]
        require(not is_dir, "Invalid disc executable")
        self.fp.seek(self.offset(sector, size))
        check_title(self.fp.read(min(size, 65536)), False)
        sector, size, is_dir = self.root["gen"]
        require(is_dir, "Missing gen directory")
        files = self.directory(sector, size)
        paths = {}
        for name, (start, count, is_dir) in files.items():
            if re.fullmatch(r"main_xbox(?:\.hdr|_[0-9]{1,3}\.ark)", name):
                require(not is_dir and count, "Invalid main archive entry")
                paths["gen/" + name] = (self.offset(start, count), count)
        contiguous(paths, "main")
        end = 0
        for start, length in sorted(paths.values()):
            require(start >= end, "Overlapping main files")
            end = start + length
        return paths


def check_title(header, updated):
    def word(offset):
        return struct.unpack_from(">I", header, offset)[0]
    require(header[:4] == b"XEX2" and 0 < word(20) <= 64, "Expected an Xbox 360 XEX2 header")
    table = {word(24+i*8): word(28+i*8) for i in range(word(20))}
    require(word(table[0x40006]+12) == 0x45410914, "Title ID does not match Rock Band 3")
    if updated:
        require(word(table[0x18002]+4) == 0x4E60C7FE, "Update does not have the TU5 build stamp")


def contiguous(files, prefix):
    stem = "gen/" + prefix + "_xbox"
    require(stem + ".hdr" in files and stem + "_0.ark" in files, "Missing " + prefix + " header or part 0")
    parts = [n for n in files if n.endswith(".ark")]
    require(all(stem + "_" + str(i) + ".ark" in files for i in range(len(parts))),
            "Non-contiguous " + prefix + " archive")


def patch_files(archive):
    files = {}
    for entry in archive.infolist():
        name = entry.filename.lower()
        if name == "default.xex" or re.fullmatch(r"gen/patch_xbox(?:\.hdr|_[0-9]{1,3}\.ark)", name):
            require(name not in files and 0 < entry.file_size <= 0xffffffff, "Invalid ZIP entry")
            files[name] = entry
    contiguous(files, "patch")
    with archive.open(files["default.xex"]) as exe:
        check_title(exe.read(65536), True)
    return files


def copy_exact(stream, destination, length):
    with destination.open("xb") as output:
        while length:
            chunk = stream.read(min(length, 4 << 20))
            require(chunk, "Short input while copying " + destination.name)
            require(output.write(chunk) == len(chunk), "Short write")
            length -= len(chunk)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iso", required=True, type=Path)
    parser.add_argument("--deluxe", required=True, type=Path)
    parser.add_argument("--out", type=Path, help="New game directory. Omit for read-only inspection.")
    args = parser.parse_args()
    with args.iso.open("rb") as fp, zipfile.ZipFile(args.deluxe) as z:
        main_entries = Disc(fp).main_files()
        patch = patch_files(z)
        sizes = {name: size for name, (_, size) in main_entries.items()}
        sizes.update({name: item.file_size for name, item in patch.items()})
        total = sum(sizes.values())
        require(len(sizes) <= 128 and total <= 16 << 30, "Unexpected game layout")
        print(f"Title 45410914, TU5 update, {len(main_entries)-1} main parts, "
              f"{len(patch)-2} patch parts, {total} bytes across {len(sizes)} files")
        if not args.out:
            return
        out = args.out.absolute()
        require(not os.path.lexists(out), "Output path already exists. Choose a new directory.")
        out.parent.mkdir(parents=True, exist_ok=True)
        require(shutil.disk_usage(out.parent).free > total + (64 << 20), "Insufficient disk space")
        with tempfile.TemporaryDirectory(dir=out.parent, prefix=".prep-") as temp:
            stage = Path(temp)/"game"
            (stage/"gen").mkdir(parents=True)
            for name, (offset, length) in sorted(main_entries.items(), key=lambda i:i[1][0]):
                fp.seek(offset)
                copy_exact(fp, stage/name, length)
            for name, entry in patch.items():
                with z.open(entry) as stream:
                    copy_exact(stream, stage/name, entry.file_size)
                    require(not stream.read(1), "Extra data at end of ZIP entry")
            for name, size in sizes.items():
                require((stage/name).stat().st_size == size, "Size mismatch on " + name)
            (stage/"nx2-sizes.txt").write_bytes("".join(
                f"{size} {name}\n" for name, size in sorted(sizes.items())).encode("ascii"))
            require(not os.path.lexists(out), "Output path changed")
            stage.rename(out)
            print("Prepared", out)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, struct.error, zipfile.BadZipFile, RuntimeError) as exc:
        raise SystemExit("Preparation failed. " + str(exc))
