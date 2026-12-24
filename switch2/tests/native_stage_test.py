#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Verify per-function rejection of unrecognized stage sites without title files."""
import hashlib
from pathlib import Path
import sys
from unittest.mock import patch
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import native_stage


def test():
    for name, (_, old, new) in native_stage.SITES.items():
        body = "DEFINE_REX_FUNC(" + name + ") {\n\t" + old
        block = body + "\n}\n"
        assert native_stage.apply(block, block) == block
        rule = (hashlib.sha256(body.encode()).hexdigest(), old, new)
        with patch.dict(native_stage.SITES, {name: rule}):
            changed = native_stage.apply(block, block)
            assert new in changed and changed.count("extern") == 1
            assert native_stage.apply(block, body) == block
            assert native_stage.apply(block, block + block) == block
            assert native_stage.apply(block, block.replace(old, old + " ")) == block
            other = block.replace(old, "other();") + old
            assert native_stage.apply(other, block) == other
            duplicate = block.replace(old, old + old)
            assert native_stage.apply(duplicate, block) == duplicate
    print("PASS scoped stage substitutions and unchanged unknown, duplicated and moved sites")


if __name__ == "__main__":
    test()
