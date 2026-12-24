# SPDX-License-Identifier: GPL-2.0-only
"""Reject changed compiler output before applying either private-build optimization."""
from pathlib import Path
import hashlib
import sys
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import dsp_registers as hot
import stack_registers as stack


def main():
    helpers = ("leaf", "nested")
    functions = {
        "leaf": "DEFINE_REX_FUNC(leaf) {\n    ctx.r9.u64 = ctx.r4.u64;\n}",
        "nested": "DEFINE_REX_FUNC(nested) {\n    leaf(ctx, base);\n}",
        "entry": "DEFINE_REX_FUNC(entry) {\n    nested(ctx, base);\n}",
    }
    with patch.dict(hot._GROUPS, {"entry": helpers}):
        good = hot.expand("entry", functions)
        assert "step0(ctx, base);" in good and "step1(ctx, base);" in good
        assert "ctx.r9=state.r9;" in good and "ctx.r4=state.r4;" in good
        assert "BAND3_NX2_REG_OFF" in good
        for change in ("unknown(ctx, base);", "entry(ctx, base);", "nested(ctx, base);",
                       "ppc_trap(ctx, base, 0);"):
            changed = functions["leaf"].replace("ctx.r9.u64 = ctx.r4.u64;", change)
            assert hot.expand("entry", {**functions, "leaf": changed}) is None
        assert hot.expand("entry", {**functions, "leaf": None}) is None
        assert hot.expand("entry", {**functions, "nested": functions["leaf"]}) is None
        assert hot.expand("missing", functions) is None
    unknown = {}
    hot.collect("DEFINE_REX_FUNC(oggpack_adv) {\n    return;\n}", unknown)
    assert unknown == {"oggpack_adv": None}

    # Exercise a pose caller across separate partitions without distributing
    # compiled game code. Its two save/restore functions must be the exact
    # ones the caller was checked with. A changed leaf only disables itself.
    pose = "CharBones__ScaleAdd_823AC698"
    leaf = "CharBones__ScaleDown"
    save, restore = hot._GROUPS[pose]
    sample = {
        save: "    ctx.r12.u64 = ctx.lr;",
        pose: f"    {save}(ctx, base);\n    ctx.f2.f64 = ctx.f0.f64;\n    {restore}(ctx, base);",
        restore: "    ctx.lr = ctx.r12.u64;",
        leaf: "    ctx.f0.f64 = ctx.f1.f64;",
    }
    sample = {name: f"DEFINE_REX_FUNC({name}) {{\n{line}\n}}" for name, line in sample.items()}
    signatures = {name: hashlib.sha256(body.encode()).hexdigest() for name, body in sample.items()}
    with patch.dict(hot._DIGEST, signatures):
        definitions, locations = {}, {}
        for i, body in enumerate(sample.values()):
            hot.collect(body, definitions, locations, i)
        assert locations == {pose: 1, leaf: 3}
        result = hot.expand(pose, definitions)
        for field in ("r12", "lr", "f0", "f2"):
            assert f"ctx.{field}=state.{field};" in result
        assert hot.expand(leaf, definitions)
        hot.collect(sample[save], definitions)
        assert hot.expand(pose, definitions) is None
        assert hot.expand(leaf, definitions)
        changed = {}
        hot.collect(sample[leaf].replace("f1", "f2"), changed)
        assert hot.expand(leaf, changed) is None

    lines = ["DEFINE_REX_FUNC(__savegprlr_29) {", "REX_FUNC_PROLOGUE();"]
    for reg in range(29, 32):
        lines.append(f"REX_STORE_U64(ctx.r1.u32 + -{(33-reg)*8}, ctx.r{reg}.u64);")
    lines.extend(("REX_STORE_U32(ctx.r1.u32 + -8, ctx.r12.u32);", "return;", "}"))
    body = "\n".join(lines)
    result = stack.apply(body)
    assert ">= 32u" in result and result.count("REX_RAW_ADDR") == 1
    assert result.count("REX_FUNC_PROLOGUE();") == 1
    assert all(op in result for op in lines[2:-2])
    for mismatch in (body.replace("-16", "-12"), body.replace("r31.u64", "r30.u64"),
                     body.replace("return;", "another(ctx, base);\nreturn;")):
        assert stack.apply(mismatch) == mismatch
    print("PASS register helper graph, unknown revision, traps, address guard and stack fallback")


if __name__ == "__main__":
    main()
