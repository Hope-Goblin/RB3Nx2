# SPDX-License-Identifier: GPL-2.0-only
"""Check which registers local_registers.py may take out of the shared context."""
from pathlib import Path
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import local_registers as local

HELPERS = """DEFINE_REX_FUNC(__savegprlr_29) {
    nx2_stack::save<29>(ctx, base);
}

DEFINE_REX_FUNC(__restgprlr_29) {
    nx2_stack::rest<29>(ctx, base);
}

"""


def convert(*functions, helpers=HELPERS):
    text = helpers + "\n\n".join(f"DEFINE_REX_FUNC({name}) {{\n\tREX_FUNC_PROLOGUE();\n{body}}}" for name, body in functions)
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "part.0.cpp"
        source.write_text(text, encoding="utf8")
        files, total = local.apply([source], folder)
        out = files[0].read_text(encoding="utf8")
        assert source.read_text(encoding="utf8") == text
    return {m[2] or m[3]: m[4] for m in local._FUNCTION.finditer(out)}, total


def main():
    compare = "\tctx.cr6.compare<uint32_t>(ctx.r3.u32, 0, ctx.xer);\n"
    branch = "\tif (ctx.cr6.eq) goto loc_1;\n"
    tail = "loc_1:\n\treturn;\n"
    call = "\tleaf(ctx, base);\n"
    leaf = ("leaf", "\tctx.r3.s64 = 1;\n\treturn;\n")

    out, total = convert(leaf, ("plain", compare + branch + "\tctx.r11.u64 = REX_LOAD_U32(ctx.r3.u32 + 8);\n"
                                "\tctx.r3.u64 = ctx.r11.u64;\n" + tail))
    text = out["plain"]
    assert "PPCCRRegister l_cr6{};" in text and "uint64_t l_r11{};" in text
    assert "ctx.cr6" not in text and "ctx.r11" not in text and "ctx.r3.u64 = l_r11;" in text
    assert "NX2_LOAD_D32(ctx.r3.u32, 8)" in text
    assert text.index("REX_FUNC_PROLOGUE") < text.index("l_cr6{}")

    # A value read after a call belongs to the callee or must survive it.
    out, _ = convert(leaf, ("across", compare + call + branch + tail))
    assert "ctx.cr6.compare" in out["across"] and "l_cr6" not in out["across"]
    # Dead at the call, so the call does not matter.
    out, _ = convert(leaf, ("before", compare + branch + call + tail))
    assert "l_cr6.compare" in out["before"]
    # Read before any write, including on only one path into a loop.
    out, _ = convert(("taken", "\tctx.r3.u64 = ctx.r11.u64;\n\treturn;\n"))
    assert "l_r11" not in out["taken"]
    out, _ = convert(("looped", "loc_1:\n\tctx.r3.u64 = ctx.r11.u64;\n\tctx.r11.s64 = 4;\n" + branch + "\treturn;\n"))
    assert "l_r11" not in out["looped"] and "l_cr6" not in out["looped"]
    # A direct callee that takes r11 pins it in every caller.
    out, _ = convert(("taken", "\tctx.r3.u64 = ctx.r11.u64;\n\treturn;\n"),
                     ("giver", "\tctx.r11.s64 = 4;\n\ttaken(ctx, base);\n\treturn;\n"))
    assert "ctx.r11.s64 = 4;" in out["giver"]
    # Only the carry of xer carries information. Its unused overflow does not.
    out, _ = convert(("carry", "\tctx.xer.ca = ctx.r3.u32 > 1;\n\tctx.r3.u64 = ctx.r3.u64 + ctx.xer.ca;\n" + compare + branch + tail))
    assert "l_xer.ca = " in out["carry"] and ", l_xer);" in out["carry"]
    # Anything else that touches the context leaves the function alone.
    out, total = convert(("opaque", compare + "\tother(&ctx);\n" + branch + tail))
    assert total["kept"] >= 1 and "l_cr6" not in out["opaque"]

    # Region boundary constants keep the original bias on each access.
    out, _ = convert(("edge", "\tctx.r3.s64 = -2147483648;\n\tctx.r4.u64 = REX_LOAD_U32(ctx.r3.u32 + -4);\n\treturn;\n"))
    assert "REX_LOAD_U32(ctx.r3.u32 + -4)" in out["edge"]
    out, _ = convert(("update", "\tea = -16 + ctx.r1.u32;\n\tREX_STORE_U32(ea, ctx.r1.u32);\n\tctx.r1.u32 = ea;\n\treturn;\n"))
    assert "NX2_STORE_D32(ctx.r1.u32, -16, ctx.r1.u32);" in out["update"]

    # Short helpers expand and the restored link register disappears unless
    # a caller could read it after the return.
    body = ("\tctx.r12.u64 = ctx.lr;\n\t__savegprlr_29(ctx, base);\n" + call + "\t__restgprlr_29(ctx, base);\n\treturn;\n")
    out, total = convert(leaf, ("saved", body))
    assert "__savegprlr_29(" not in out["saved"] and out["saved"].count("NX2_STORE_D64") == 3
    assert "ctx.lr = " not in out["saved"] and total["returns"] == 1
    out, total = convert(leaf, ("saved", body), ("reader", "\tsaved(ctx, base);\n\tctx.r3.u64 = ctx.lr;\n\treturn;\n"))
    assert "ctx.lr = " in out["saved"] and not total["returns"]
    # An unverified helper stays a call.
    out, _ = convert(leaf, ("saved", body), helpers="")
    assert "__savegprlr_29(ctx, base);" in out["saved"]
    # Partial writes keep the untouched half.
    out, _ = convert(("half", "\tctx.r11.s64 = 1;\n\tctx.r11.u32 = 2;\n\tctx.r3.u64 = ctx.r11.u64;\n\treturn;\n"))
    assert "(l_r11 & 0xffffffff00000000ull) | uint32_t(2)" in out["half"]
    print("PASS local flags and scratch registers, calls, loops, callees, carry, boundaries, helpers and link register")


if __name__ == "__main__":
    main()
