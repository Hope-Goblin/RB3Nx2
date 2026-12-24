# SPDX-License-Identifier: GPL-2.0-only
"""Keep PowerPC flags and scratch registers in host registers.

ReXGlue stores every guest register in PPCContext. The compiler must write
each compare, carry and scratch value back to memory because the context is
visible to every callee. The PowerPC ABI makes cr0-1, cr5-7, xer, ctr, r0,
r11, f0 and f9-f13 volatile, so a value held there normally dies at the next
call or return. This pass does not take that on trust. It solves liveness
over each generated function and keeps a register in the shared context if

  * the function reads it before writing it,
  * a direct callee does so,
  * its value is used after any call, or
  * it appears in a form this pass does not recognize.

The second part folds base + displacement accesses. guestmem/fold.h picks a
bias from the top address byte. A displacement of at most 32 KiB from a valid
object cannot move into a region with a different bias, so the bias of the
base register serves the whole operand and the displacement becomes part of
the ARM load or store. Functions that materialize an address on one of the
region boundaries keep the original per-access translation. Define
BAND3_NX2_CHECK_FOLD in a test build to verify every folded operand.

Short save and restore helpers are expanded at their call sites first. The
link register and r12 then follow the same rules, and the restore of a link
register that no translated caller reads after a return disappears.

Run last on private compiler input. The SDK output is never modified.
"""
from pathlib import Path
import re

_CR = tuple("cr%d" % i for i in range(8))
_INT = ("r0", "r11", "r12", "ctr")
_FP = ("f0", "f9", "f10", "f11", "f12", "f13")
REGISTERS = _CR + ("xer",) + _INT + _FP
_BIT = {name: 1 << i for i, name in enumerate(REGISTERS)}
_ALL = (1 << len(REGISTERS)) - 1
_USE = re.compile(r"\bctx\.(" + "|".join(sorted(REGISTERS, key=len, reverse=True)) + r")\b(?:\.(\w+))?")
_ASSIGN = re.compile(r"^(\s*)ctx\.(\w+)\.(\w+) = (.*);$")
_COMPARE = re.compile(r"^\s*ctx\.(cr[0-7])\.(?:compare(?:<\w+>)?|setFromMask|set_raw)\(")
_LABEL = re.compile(r"^\s*(loc_\w+):")
_GOTO = re.compile(r"\bgoto (loc_\w+);")
_CALL = re.compile(r"\b(\w+)\(ctx, base\);")
_CASE = re.compile(r"(?:case \d+|default):$|if \(.*\) \{$")
_FUNCTION = re.compile(r"^(DEFINE_REX_FUNC\((\w+)\)|REX_EXTERN\(__imp__(\w+)\)) \{\n(.*?)^\}", re.M | re.S)
_READ = {"u64": "{0}", "s64": "int64_t({0})", "u32": "uint32_t({0})", "s32": "int32_t({0})",
         "u16": "uint16_t({0})", "s16": "int16_t({0})", "u8": "uint8_t({0})", "s8": "int8_t({0})"}
_BITS = "std::bit_cast<uint64_t>({0})"
_READ_FP = {"f64": "{0}", "u64": _BITS, "s64": "int64_t(" + _BITS + ")", "u32": "uint32_t(" + _BITS + ")"}


def _effects(line):
    """Registers read and completely written by one generated statement."""
    code = line.strip()
    if not code or code.startswith("//"):
        return 0, 0
    compare = _COMPARE.match(code)
    if compare:
        reads = 0
        for use in _USE.finditer(code, compare.end()):
            reads |= _BIT[use[1]]
        return reads, _BIT[compare[1]]
    assign = _ASSIGN.match(code)
    if assign and assign[2] in _BIT:
        reg, field, value = assign[2], assign[3], assign[4]
        reads = 0
        for use in _USE.finditer(value):
            reads |= _BIT[use[1]]
        if reg == "xer" or reg in _CR:
            # Separate fields. Only ca is ever assigned to xer in this title.
            # Treat a lone field write as a read as well, except for ca.
            return (reads, _BIT[reg]) if field == "ca" else (reads | _BIT[reg], 0)
        if field in ("u64", "s64") or (field == "f64" and reg in _FP):
            return reads, _BIT[reg]
        return reads | _BIT[reg], 0
    reads = 0
    for use in _USE.finditer(code):
        reads |= _BIT[use[1]]
    return reads, 0


def _xer_reads(line):
    # Compares pass xer for its summary overflow bit. No translated
    # instruction sets that bit, so it is zero in the context and in a
    # zero-initialized local. Only the carry has a dataflow meaning.
    return "ctx.xer.ca" in line


def liveness(body):
    """Return registers live on entry and registers live after each call."""
    lines = body.split("\n")
    labels = {m[1]: i for i, line in enumerate(lines) if (m := _LABEL.match(line))}
    count = len(lines)
    reads, writes, follow, calls = [0]*count, [0]*count, [()]*count, [None]*count
    xer = _BIT["xer"]
    for i, line in enumerate(lines):
        code = line.strip()
        r, w = _effects(line)
        if r & xer:
            value = code.split(" = ", 1)[1] if code.startswith("ctx.xer.ca = ") else code
            if not _xer_reads(value):
                r &= ~xer
        reads[i], writes[i] = r, w
        targets = _GOTO.findall(code)
        if any(t not in labels for t in targets):
            return _ALL, []
        out = [labels[t] for t in targets]
        # A goto under a case label or a hook leaves the next line reachable.
        ends = code.startswith("return;") or (code.startswith("goto ") and not (i and _CASE.match(lines[i-1].strip())))
        if not ends and i+1 < count:
            out.append(i+1)
        follow[i] = tuple(out)
        call = _CALL.search(code)
        if call:
            calls[i] = call[1]
        elif "REX_CALL_INDIRECT_FUNC" in code:
            calls[i] = "*"
    live = [0]*(count+1)
    changed = True
    while changed:
        changed = False
        for i in range(count-1, -1, -1):
            out = 0
            for j in follow[i]:
                out |= live[j]
            now = (out & ~writes[i]) | reads[i]
            if now != live[i]:
                live[i] = now
                changed = True
    after = 0
    for i in range(count):
        if calls[i]:
            for j in follow[i]:
                after |= live[j]
    return live[0], after


# Expand helpers for at most this many registers. Longer ones stay shared to
# limit code growth.
_INLINE = range(27, 30)
_HELPER_CALL = re.compile(r"^(\s*)__(save|rest)gprlr_(\d\d)\(ctx, base\);", re.M)
_LINK_USE = re.compile(r"\bctx\.lr\b(?! = )")
_LINK_RESTORE = re.compile(r"^\s*ctx\.lr = ctx\.r12\.u64;\n(?=(?:\s*//[^\n]*\n|\s*ctx\.[rf]\d+\.[us]64 = REX_LOAD_U64\([^;\n]*;\n"
                           r"|\s*ctx\.fpscr\.disableFlushMode\(\);\n)*\s*return;)", re.M)


def _expand_helpers(body, verified):
    """Write out the short __savegprlr/__restgprlr bodies at the call.

    stack_registers.py has already compared each helper with this exact
    sequence and only then replaced it with its folded form.
    """
    def one(m):
        pad, kind, first = m[1], m[2], int(m[3])
        if first not in _INLINE or (kind, first) not in verified:
            return m[0]
        out = []
        for reg in range(first, 32):
            at = f"ctx.r1.u32 + {-(33-reg)*8}"
            out.append(f"{pad}REX_STORE_U64({at}, ctx.r{reg}.u64);" if kind == "save" else
                       f"{pad}ctx.r{reg}.u64 = REX_LOAD_U64({at});")
        if kind == "save":
            out.append(f"{pad}REX_STORE_U32(ctx.r1.u32 + -8, ctx.r12.u32);")
        else:
            out.append(f"{pad}ctx.r12.u64 = REX_LOAD_U32(ctx.r1.u32 + -8);")
            out.append(f"{pad}ctx.lr = ctx.r12.u64;")
        return "\n".join(out)
    return _HELPER_CALL.sub(one, body)


def _link_after_call(body):
    """Callees whose link register value could be read here after they return."""
    found = set()
    if not _LINK_USE.search(body):
        return found
    lines = body.split("\n")
    labels = {m[1]: i for i, line in enumerate(lines) if (m := _LABEL.match(line))}
    readers = [i for i, line in enumerate(lines) if _LINK_USE.search(line.split("//", 1)[0])]
    for start, line in enumerate(lines):
        call = _CALL.search(line)
        if not call and "REX_CALL_INDIRECT_FUNC" not in line:
            continue
        if not labels and start > readers[-1]:
            break
        pending, seen = [start+1], set()
        while pending:
            i = pending.pop()
            while i < len(lines) and i not in seen:
                seen.add(i)
                code = lines[i].strip()
                i += 1
                if not code or code.startswith("//"):
                    continue
                targets = _GOTO.findall(code)
                if _LINK_USE.search(code) or any(t not in labels for t in targets):
                    found.add(call[1] if call else "*")
                    pending = []
                    break
                if code.startswith("ctx.lr = "):
                    break
                pending.extend(labels[t] for t in targets)
                if code.startswith("goto ") or code.startswith("return;"):
                    break
    return found


def _known_context_use(body):
    # Any other use of the context could read a register behind our back.
    rest = _CALL.sub("", body)
    rest = re.sub(r"\bctx\.", "", rest)
    return "ctx" not in re.sub(r"//[^\n]*", "", rest)


def _localize(body, keep):
    present = {m[1] for m in _USE.finditer(re.sub(r"//[^\n]*", "", body))}
    chosen = {r for r in present if not keep & _BIT[r]}
    lines = body.split("\n")
    # Reject registers with unusual forms before rewriting any line.
    for line in lines:
        code = line.split("//", 1)[0]
        assign = _ASSIGN.match(code)
        start = assign.start(4) if assign else 0
        for use in _USE.finditer(code):
            reg, field = use[1], use[2]
            if reg not in chosen:
                continue
            written = assign and use.start() < start
            tail = code[use.end():].lstrip()
            other = not written and re.match(r"([-+*/|&^]|<<|>>)?=(?!=)|\+\+|--", tail)
            if other:
                chosen.discard(reg)
            elif reg in _CR or reg == "xer":
                continue
            elif field is None or field not in (_READ_FP if reg in _FP else _READ):
                chosen.discard(reg)
            elif written and field not in (("f64", "u64", "s64") if reg in _FP else ("u64", "s64", "u32")):
                chosen.discard(reg)
            elif code[:use.start()].rstrip().endswith("&") and not (
                    code[:use.start()].endswith("(&") and reg in _FP and field == "f64"):
                if not code[:use.start()].endswith("& "):
                    chosen.discard(reg)
    if not chosen:
        return body, 0

    def read(m):
        reg, field = m[1], m[2]
        if reg not in chosen:
            return m[0]
        if reg in _CR or reg == "xer":
            return "l_" + reg + ("." + field if field else "")
        return (_READ_FP if reg in _FP else _READ)[field].format("l_" + reg)

    out = []
    for line in lines:
        code, mark, note = line.partition("//")
        assign = _ASSIGN.match(code)
        if assign and assign[2] in chosen and assign[2] not in _CR and assign[2] != "xer":
            pad, reg, field, value = assign.groups()
            name, value = "l_" + reg, _USE.sub(read, value)
            if reg in _FP:
                code = (f"{pad}{name} = double({value});" if field == "f64" else
                        f"{pad}{name} = std::bit_cast<double>({'int64_t' if field == 's64' else 'uint64_t'}({value}));")
            elif field == "u32":
                code = f"{pad}{name} = ({name} & 0xffffffff00000000ull) | uint32_t({value});"
            else:
                code = f"{pad}{name} = uint64_t({'int64_t' if field == 's64' else 'uint64_t'}({value}));"
        else:
            code = _USE.sub(read, code)
        out.append(code + mark + note)
    declare = []
    for reg in REGISTERS:
        if reg in chosen:
            kind = ("PPCCRRegister" if reg in _CR else "PPCXERRegister" if reg == "xer" else
                    "double" if reg in _FP else "uint64_t")
            declare.append(f"\t{kind} l_{reg}{{}};")
    # Keep REX_FUNC_PROLOGUE first. It can be an assumption or a trace hook.
    at = 1 if out and "REX_FUNC_PROLOGUE" in out[0] else 0
    return "\n".join(out[:at] + declare + out[at:]), len(chosen)


# guest/events.cpp recognizes one title wait by the caller in r12.
_R12_CALL = "ctx.lr = 0x8283D3D4;"
_EDGE = re.compile(r"\.[su]64 = (?:2130706432|-2147483648|-1879048192|-1073741824|-536870912);")
_REG = r"(ctx\.r\d+\.u32|uint32_t\(l_(?:r0|r11|r12|ctr)\))"
_LOAD = re.compile(r"\bREX_LOAD_U(8|16|32|64)\(" + _REG + r" \+ (-?\d+)\)")
_STORE = re.compile(r"\bREX_STORE_U(8|16|32|64)\(" + _REG + r" \+ (-?\d+), ")
_UPDATE = re.compile(r"^(\s*)ea = (-?\d+) \+ " + _REG + r";\n((?:\s*//[^\n]*\n)*)(\s*)REX_STORE_U(8|16|32|64)\(ea, ", re.M)


def _fold(body):
    if _EDGE.search(body):
        return body, 0
    body, a = _LOAD.subn(r"NX2_LOAD_D\1(\2, \3)", body)
    body, b = _STORE.subn(r"NX2_STORE_D\1(\2, \3, ", body)
    body, c = _UPDATE.subn(r"\1ea = \2 + \3;\n\4\5NX2_STORE_D\6(\3, \2, ", body)
    return body, a+b+c


def apply(files, alternative):
    """Rewrite the final partitions. Returns counts for the build report."""
    files = [Path(f) for f in files]
    texts = [f.read_text(encoding="utf8") for f in files]
    verified = {(m[1], int(m[2])) for text in texts for m in
                re.finditer(r"^DEFINE_REX_FUNC\(__(save|rest)gprlr_(\d\d)\) \{\n[^}]*nx2_stack", text, re.M)}

    def expand(m):
        name = m[2] or m[3]
        if name.startswith(("__savegpr", "__restgpr")) or "\n#" in m[4] or "nx2reg_" in m[4]:
            return m[0]
        return m[1] + " {\n" + _expand_helpers(m[4], verified) + "}"

    texts = [_FUNCTION.sub(expand, text) for text in texts]
    flow = {}
    link = set()
    for text in texts:
        for m in _FUNCTION.finditer(text):
            name, body = m[2] or m[3], m[4]
            link |= _link_after_call(body)
            if "\n#" in body or "nx2reg_" in body or "ppc_setjmp" in body or not _known_context_use(body):
                flow[name] = None
                continue
            entry, after = liveness(body)
            flow[name] = (entry, after)
    # A callee that takes one of these registers from its caller pins it
    # there. Unknown callees are native services with the standard ABI.
    entry = {name: state[0] if state else 0 for name, state in flow.items()}
    total = {"functions": 0, "registers": 0, "operands": 0, "kept": 0, "returns": 0}
    folder = Path(alternative)/"local"
    folder.mkdir(parents=True, exist_ok=True)
    result = []

    def rewrite(m):
        name, body = m[2] or m[3], m[4]
        state = flow[name]
        if state is None:
            total["kept"] += 1
            return m[0]
        keep = state[0] | state[1]
        for callee in set(_CALL.findall(body)):
            keep |= entry.get(callee, 0)
        if _R12_CALL in body:
            keep |= _BIT["r12"]
        if "*" not in link and name not in link:
            body, count = _LINK_RESTORE.subn("", body)
            total["returns"] += count
        body, registers = _localize(body, keep)
        body, operands = _fold(body)
        total["functions"] += 1
        total["registers"] += registers
        total["operands"] += operands
        return m[1] + " {\n" + body + "}"

    for file, text in zip(files, texts):
        changed = _FUNCTION.sub(rewrite, text)
        target = folder/file.name
        if not target.is_file() or target.read_text(encoding="utf8") != changed:
            target.write_text(changed, encoding="utf8")
        result.append(target)
    return result, total
