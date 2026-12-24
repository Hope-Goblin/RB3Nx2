# SPDX-License-Identifier: GPL-2.0-only
"""Fold contiguous TU5 stack accesses once in the register save/restore helpers.

Run on a private generated partition after dsp_registers.collect. The latter
checks the original helper bodies and keeps them in its local DSP copies.
"""
import re

# Helpers 30 and 31 have very little work and no direct TU5 callers.
_HELPER = re.compile(r"^DEFINE_REX_FUNC\(__(save|rest)(gprlr|fpr)_(1[4-9]|2[0-9])\) \{\n"
                     r"([^{}]*)^\}", re.M)


def _fold(match):
    operation, group, number, body = match.groups()
    first = int(number)
    floating = group == "fpr"
    top = "ctx.r12.u32" if floating else "ctx.r1.u32"
    depth = (32 - first + int(not floating)) * 8
    prefix = ["REX_FUNC_PROLOGUE();"]
    suffix = ["return;"]
    if floating:
        prefix.append("ctx.fpscr.disableFlushMode();")
    elif operation == "rest":
        suffix.insert(0, "ctx.lr = ctx.r12.u64;")

    original, fast = [], []
    for offset in range(0, depth, 8):
        link = not floating and offset == depth - 8
        width = 32 if link else 64
        address = f"{top} + -{depth - offset}"
        reg = "r12" if link else ("f" if floating else "r") + str(first + offset // 8)
        slot = f"*reinterpret_cast<volatile uint{width}_t*>(nx2_stack - {depth - offset})"
        if operation == "save":
            source = f"ctx.{reg}.u{width}"
            original.append(f"REX_STORE_U{width}({address}, {source});")
            fast.append(f"{slot} = __builtin_bswap{width}({source});")
        else:
            dest = f"ctx.{reg}.u64"
            original.append(f"{dest} = REX_LOAD_U{width}({address});")
            fast.append(f"{dest} = __builtin_bswap{width}({slot});")

    # Reject any changed operation, ordering or extra work in another revision.
    code = [s.strip() for s in body.splitlines() if s.strip() and not s.lstrip().startswith("//")]
    if "\\" in body or code != prefix + original + suffix:
        return match[0]

    # guestmem/fold.h indexes the bias by high byte. No low-24-bit
    # underflow means a single bias applies to the whole range. Keep the
    # original volatile accesses at boundaries, including 32-bit wrap.
    return "\n".join([
        match[0].split("\n", 1)[0],
        *("\t" + s for s in prefix),
        f"\tif (({top} & 0x00ffffffu) >= {depth}u) [[likely]] {{",
        f"\t\tauto* const nx2_stack = REX_RAW_ADDR({top});",
        *("\t\t" + s for s in fast),
        "\t} else {",
        *("\t\t" + s for s in original),
        "\t}",
        *("\t" + s for s in suffix),
        "}",
    ])


def apply(text):
    if "DEFINE_REX_FUNC(__save" not in text and "DEFINE_REX_FUNC(__rest" not in text:
        return text
    return _HELPER.sub(_fold, text)
