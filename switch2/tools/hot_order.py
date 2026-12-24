#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Decide which functions lie next to each other in the private NRO.

The title has 76,653 functions in about 60 MB, in an order of its own, and a
picture needs a few thousand of them. Spread out, they keep missing in the
instruction cache and in the table of recently used memory pages. This tool
reads recordings of the Windows runner (NX2_TEST_ORDER=1, see
tests/full_host.cpp) and writes the names of the functions that run, those of
one picture first and in the order in which it calls them.

    python switch2/tools/hot_order.py song/order.txt menu/order.txt

The result, hot_functions.txt, holds names only. link_local.py passes them to
the linker. A name that a build does not have is ignored there.
"""
import argparse
import collections
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUTPUT = HERE/"hot_functions.txt"
TITLE = 48


def load(path):
    banks = collections.defaultdict(dict)
    for line in Path(path).read_text().splitlines():
        bank, worker, first, count, name = line.split()
        banks[int(bank), int(worker)][name] = int(first), int(count)
    return banks


def arrange(recordings):
    """Often used title functions, then rare ones, then the workers'."""
    hot, rare, side = [], [], []
    seen = set()

    def take(names, into):
        for name in names:
            if name not in seen:
                seen.add(name)
                into.append(name)
    title = [bank for r in recordings for (_, worker), bank in sorted(r.items()) if worker == TITLE and bank]
    pictures = [max(bank.get("rb3_main_loop", (0, 0))[1], bank.get("DxRnd__Present", (0, 0))[1],
                    bank.get("Rnd__BeginDrawing", (0, 0))[1], 1) for bank in title]
    for bank, frames in zip(title, pictures):
        often = [(first, name) for name, (first, count) in bank.items() if count*2 >= frames]
        take([name for _, name in sorted(often)], hot)
    for r in recordings:
        for (_, worker), bank in sorted(r.items()):
            if worker != TITLE:
                take([name for name, _ in sorted(bank.items(), key=lambda x: x[1])], side)
    for bank in title:
        take([name for name, _ in sorted(bank.items(), key=lambda x: x[1])], rare)
    return hot, side, rare


def script(names):
    """What the linker reads. A translated body has the prefix __imp__. The
    start code with the module header has to stay at the very beginning."""
    lines = "\n".join(f"*(.text.__imp__{name} .text.{name})" for name in names)
    return ".text :\n{\nKEEP (*(.crt0))\n" + lines + "\n}\n"


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("recordings", nargs="+", type=Path)
    cli.add_argument("--out", type=Path, default=OUTPUT)
    args = cli.parse_args()
    groups = arrange([load(p) for p in args.recordings])
    names = [name for group in groups for name in group]
    args.out.write_text("\n".join(names) + "\n")
    print("{} functions of a picture, {} of workers, {} others".format(*map(len, groups)))


if __name__ == "__main__":
    main()
