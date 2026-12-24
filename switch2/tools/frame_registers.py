# SPDX-License-Identifier: GPL-2.0-only
"""Keep argument, result and saved registers in host registers.

local_registers.py has already taken the flags and scratch registers out of
the shared PPCContext. What is left goes through memory at every use: the
compiler cannot keep ctx.r31 in an ARM register, because each guest store
might change it. This pass runs last and solves two problems over the whole
program.

r3-r10, f1-f8 and the stack pointer stay correct in the context, so every
callee and every native service finds them there. The function reads its own
copy, and stores a value in the context only if someone can still read it:

  * a callee that uses it as an argument, directly or by passing it on. A
    native service or a call through a pointer may use all of them.
  * a caller that uses it as a result.

After a call the copy is loaded again. r14-r31 and f14-f31 belong to the
caller. A function that saves and restores one keeps its own value in a host
register and leaves the context alone, which makes the save, the restore and
their stack slots unnecessary. That needs proof that

  * the function restores the register on every path to a return,
  * nobody it calls directly reads or changes the caller's value, as the
    fragments do that the code generator splits off a function.

The link register gets the same treatment. Its save goes if no caller reads
it after the call, and then callers need not set it for such a function.
guestmem/fold.h knows that every guest stack lies in one region without an
address bias, so operands on the stack pointer skip that lookup.

Registers without that proof stay in the context. Functions that hand the
context to something this pass does not know stay as they are.
"""
from pathlib import Path
import re

from local_registers import _link_after_call

VOLATILE = ["r%d" % i for i in range(3, 11)] + ["f%d" % i for i in range(1, 9)]
SAVED = ["r%d" % i for i in range(14, 32)] + ["f%d" % i for i in range(14, 32)]
REGISTERS = ["r1"] + VOLATILE + SAVED
_BIT = {name: 1 << i for i, name in enumerate(REGISTERS)}
_V = sum(_BIT[r] for r in VOLATILE)
_S = sum(_BIT[r] for r in SAVED)
_SP = _BIT["r1"]
_RESULT = _BIT["r3"] | _BIT["r4"] | _BIT["f1"]
_USE = re.compile(r"\bctx\.([rf]\d+)\b(?:\.(\w+))?")
_ASSIGN = re.compile(r"^(\s*)ctx\.([rf]\d+)\.(\w+) = (.*);$")
_LABEL = re.compile(r"^\s*(loc_\w+):")
_GOTO = re.compile(r"\bgoto (loc_\w+);")
_CALL = re.compile(r"^\s*(\w+)\(ctx, base\);\s*$")
_INDIRECT = re.compile(r"^\s*REX_CALL_INDIRECT_FUNC\(.*\);\s*$")
_FUNCTION = re.compile(r"^(DEFINE_REX_FUNC\((\w+)\)|REX_EXTERN\(__imp__(\w+)\)) \{\n(.*?)^\}", re.M | re.S)
# A goto that something above it decides: a switch, or a hook in the middle.
_CASE = re.compile(r"(?:case \d+|default):$|if \(.*\) \{$")
_HELPER = re.compile(r"^__(save|rest)(gprlr|fpr|vmx|vmx128)_(\d+)$")
_SLOT = r"(?:NX2_{0}_D64\(ctx\.r1\.u32, (-\d+)|REX_{0}_U64\(ctx\.r1\.u32 \+ (-\d+))"
_SAVE = re.compile(r"^\s*" + _SLOT.format("STORE") + r", ctx\.([rf]\d+)\.u64\);\s*$")
_RESTORE = re.compile(r"^\s*ctx\.([rf]\d+)\.u64 = " + _SLOT.format("LOAD") + r"\);\s*$")
_READ = {"u64": "l_{0}", "s64": "int64_t(l_{0})", "u32": "uint32_t(l_{0})", "s32": "int32_t(l_{0})",
         "u16": "uint16_t(l_{0})", "s16": "int16_t(l_{0})", "u8": "uint8_t(l_{0})", "s8": "int8_t(l_{0})"}
_BITS = "std::bit_cast<uint64_t>(l_{0})"
_READ_FP = {"f64": "l_{0}", "u64": _BITS, "s64": "int64_t(" + _BITS + ")", "u32": "uint32_t(" + _BITS + ")"}
# Native code looks at a saved register of these. menu.cpp finds the splash
# screen and workers.cpp the audio voice in r31 while their owner waits.
PINNED = {"Splash__Draw", "rex_sub_8286C520"}


def _harmless(rest):
    """ctx uses other than a register field or a whole call."""
    rest = re.sub(r"\bppc_trap\(ctx, base\b", "", rest)
    return "ctx" not in re.sub(r"\bctx\.", "", rest)


class Function:
    """Straight pieces of one body: what they read first and what they write."""
    __slots__ = ("name", "ops", "calls", "pure", "saves", "opaque", "need", "maybe", "result", "nvread",
                 "nvwrite", "callers", "own", "clobbers", "stops")

    def __init__(self, name, body, native=False):
        self.name = name
        self.need = self.maybe = self.nvread = self.nvwrite = 0
        self.result = _RESULT
        self.clobbers = _V      # argument registers it may leave changed
        self.callers = []
        self.opaque = native
        self.ops, self.calls = [], []
        self.pure = 0           # registers in a form this pass leaves alone
        self.saves = {}         # register -> stack slot
        self.own = 0
        self.stops = None
        if not native:
            self.parse(body)

    def parse(self, body):
        lines = body.split("\n")
        saves, restores = {}, {}
        for line in lines:
            if (m := _SAVE.match(line)) and _BIT.get(m[3], 0) & _S:
                saves.setdefault(m[3], m[1] or m[2])
            elif (m := _RESTORE.match(line)) and _BIT.get(m[1], 0) & _S:
                restores.setdefault(m[1], set()).add(m[2] or m[3])
        self.saves = {r: at for r, at in saves.items() if restores.get(r) == {at}}
        # One op per straight piece, per call and per jump:
        # [reads, writes, restored, saved, call, targets, falls, first line, last line]
        ops, names = self.ops, {}
        piece = None

        def fresh(i):
            nonlocal piece
            piece = [0, 0, 0, 0, None, (), True, i, i]
            ops.append(piece)
        touched = 0
        previous = now = ""
        for i, line in enumerate(lines):
            code = line.split("//", 1)[0]
            label = _LABEL.match(code)
            if label:
                fresh(i)
                names[label[1]] = len(ops)-1
                code = code[label.end():]
            text = code.strip()
            if not text:
                continue
            previous, now = now, text
            if (text.endswith("{") and not text.startswith(("if (", "switch (")) and text != "else {" or
                    previous.endswith("{") and previous.startswith(("if (", "else")) and text != "}" and
                    not text.startswith("goto ")):
                self.opaque = True      # a block that this parser would read as always taken
                return
            if piece is None or piece[4] or piece[5] or not piece[6]:
                fresh(i)
            piece[8] = i
            call = _CALL.match(code)
            if call or _INDIRECT.match(code):
                helper = call and _HELPER.match(call[1])
                if helper:
                    group = 0
                    if helper[2] in ("gprlr", "fpr"):
                        kind = "r" if helper[2] == "gprlr" else "f"
                        for n in range(int(helper[3]), 32):
                            group |= _BIT[f"{kind}{n}"]
                    if helper[1] == "save":
                        piece[3] |= group & ~touched
                        self.pure |= group & touched
                        self.own |= group
                    else:
                        piece[2] |= group
                    continue
                if piece[0] | piece[1] | piece[2] | piece[3]:
                    fresh(i)
                for use in _USE.finditer(code):      # REX_CALL_INDIRECT_FUNC(ctx.r11.u32)
                    piece[0] |= _BIT.get(use[1], 0)
                piece[4] = call[1] if call else "*"
                continue
            if "REX_CALL_INDIRECT_FUNC" in code or re.search(r"\w\(ctx, base\)", code) or not _harmless(code):
                self.opaque = True
                return
            save, restore = _SAVE.match(code), _RESTORE.match(code)
            if save and save[3] in self.saves and not touched & _BIT[save[3]] and self.saves[save[3]] == (save[1] or save[2]):
                piece[3] |= _BIT[save[3]]
                self.own |= _BIT[save[3]]
                piece[0] |= _SP & ~piece[1]
                continue
            if restore and restore[1] in self.saves:
                piece[2] |= _BIT[restore[1]]
                piece[0] |= _SP & ~piece[1]
                continue
            assign = _ASSIGN.match(code)
            target = _BIT.get(assign[2], 0) if assign else 0
            start = assign.start(4) if target else 0
            reads = 0
            for use in _USE.finditer(code):
                bit = _BIT.get(use[1], 0)
                if not bit:
                    continue
                touched |= bit
                self.pure |= bit & piece[2]     # used after its restore
                fp, field = use[1][0] == "f", use[2]
                if target and use.start() < start:
                    if field not in (("f64", "u64", "s64") if fp else ("u64", "s64", "u32")):
                        self.pure |= bit
                    continue
                tail, head = code[use.end():].lstrip(), code[:use.start()]
                if (field not in (_READ_FP if fp else _READ) or
                        re.match(r"([-+*/|&^]|<<|>>)?=(?!=)|\+\+|--", tail) or
                        head.rstrip().endswith(("++", "--")) or
                        (head.endswith("&") and not (head.endswith("(&") and fp and field == "f64"))):
                    self.pure |= bit
                reads |= bit
            if target and assign[3] == "u32":
                reads |= target
            piece[0] |= reads & ~piece[1]
            piece[1] |= target
            jumps = _GOTO.findall(code)
            if jumps:
                piece[5] = tuple(jumps)
                piece[6] = not text.startswith("goto ") or bool(_CASE.match(previous))
            elif re.search(r"\breturn;", code):
                piece[5] = ("return",)
                piece[6] = not text.startswith("return;")
        if not ops:
            fresh(0)
        for op in ops:
            if any(t != "return" and t not in names for t in op[5]):
                self.opaque = True
                return
            op[5] = tuple(-1 if t == "return" else names[t] for t in op[5])
        # The last statement can be a call that never returns, such as an exit.
        # Nothing is known to be restored there, and nobody would notice.
        self.stops = len(ops)-1 if ops[-1][6] else None
        if self.stops is not None:
            ops[-1][5] += (-1,)
            ops[-1][6] = False
        for i, op in enumerate(ops):
            if op[6]:
                op[5] += (i+1,)
        self.calls = [(i, op[4]) for i, op in enumerate(ops) if op[4]]
        if self.name in PINNED:
            self.pure |= _S


class Program:
    def __init__(self, hooks=(), natives=()):
        self.functions, self.hooks, self.natives = {}, set(hooks), set(natives)

    def add(self, name, body, native):
        self.functions[name] = Function(name, body, native)

    # What a call needs in the context, surely and possibly, and what it does
    # to the registers that belong to its caller.
    def _callee(self, name):
        f = self.functions.get(name)
        if f is None or f.opaque or name in self.hooks or name in self.natives:
            return 0, _V, (f.nvread if f else 0), (f.nvwrite if f else 0), _V
        return f.need, f.maybe, f.nvread, f.nvwrite, f.clobbers

    def _solve(self, f):
        """Two backward problems. read: the function's own copy is used
        later. sure and maybe: the context's value is. asks is sure without
        what this function's callers want back: a caller that uses a register
        after the call already keeps it in the context itself."""
        ops, n = f.ops, len(f.ops)
        read, sure, maybe, asks = [0]*(n+1), [0]*(n+1), [0]*(n+1), [0]*(n+1)
        callee = {i: self._callee(name) for i, name in f.calls}
        sure[n] = f.result          # index -1: a return
        changed = True
        while changed:
            changed = False
            for i in range(n-1, -1, -1):
                op = ops[i]
                r = s = m = a = 0
                for t in op[5]:
                    r |= read[t]
                    s |= sure[t]
                    m |= maybe[t]
                    a |= asks[t]
                if op[4]:
                    need, may, nvr, nvw, clobbers = callee[i]
                    # A callee might leave a register as it was, so what is
                    # used after the call is also needed before it.
                    s = s | need | (r & _V)
                    a = a | need | (r & _V)
                    m = may | (m & ~clobbers)
                    r = (r & ~(_V | nvw)) | nvr | op[0]
                else:
                    r = (r & ~(op[1] | op[2])) | op[0]
                    s &= ~op[1]
                    m &= ~op[1]
                    a &= ~op[1]
                if r != read[i] or s != sure[i] or m != maybe[i] or a != asks[i]:
                    read[i], sure[i], maybe[i], asks[i] = r, s, m, a
                    changed = True
        return read, sure, maybe, asks, callee

    def _owned(self, f, callee):
        """Saved registers changed at a return, and after a restore."""
        ops, n = f.ops, len(f.ops)
        into, exits = [0]*n, 0
        work, seen = [0], {0}
        while work:
            i = work.pop()
            seen.discard(i)
            op = ops[i]
            state = into[i]
            if op[4]:
                state |= callee[i][3]
            state = (state | (op[1] & _S)) & ~op[2]
            for t in op[5]:
                if t < 0:
                    if i != f.stops:
                        exits |= state
                elif state & ~into[t] or not self._visited[t]:
                    into[t] |= state
                    self._visited[t] = True
                    if t not in seen:
                        seen.add(t)
                        work.append(t)
        return exits

    def _clobbers(self):
        functions = self.functions
        work = []
        for f in functions.values():
            if not f.opaque and f.name not in self.hooks and f.name not in self.natives:
                f.clobbers = 0
                for op in f.ops:
                    f.clobbers |= op[1] & _V
                work.append(f)
        while work:
            again = {}
            for f in work:
                now = f.clobbers
                for _, name in f.calls:
                    now |= functions[name].clobbers if name in functions else _V
                if now != f.clobbers:
                    f.clobbers = now
                    for c in f.callers:
                        g = functions[c]
                        if not g.opaque and c not in self.hooks and c not in self.natives:
                            again[c] = g
            work = list(again.values())

    def solve(self, report=print):
        functions = self.functions
        for f in functions.values():
            for _, name in f.calls:
                if name in functions:
                    functions[name].callers.append(f.name)
        for f in functions.values():
            f.callers = sorted(set(f.callers))
        self._clobbers()
        work = [f.name for f in functions.values() if not f.opaque]
        waiting = set(work)
        steps = 0
        while work:
            again = []
            for name in work:
                waiting.discard(name)
                f = functions[name]
                steps += 1
                read, sure, maybe, asks, callee = self._solve(f)
                self._visited = [False]*len(f.ops)
                exits = self._owned(f, callee)
                need = (read[0] | asks[0]) & _V
                # Only ever grows, so this ends.
                before = (f.need, f.maybe, f.nvread, f.nvwrite)
                f.need |= need
                f.maybe |= maybe[0] & _V
                f.nvread |= read[0] & _S
                f.nvwrite |= exits & _S
                if before != (f.need, f.maybe, f.nvread, f.nvwrite):
                    for c in f.callers:
                        if c not in waiting and not functions[c].opaque:
                            waiting.add(c)
                            again.append(c)
                for i, target in f.calls:
                    g = functions.get(target)
                    if g is None or g.opaque:
                        continue
                    after = 0
                    for t in f.ops[i][5]:
                        after |= (read[t] | sure[t]) & _V
                    if after & ~g.result:
                        g.result |= after
                        if target not in waiting:
                            waiting.add(target)
                            again.append(target)
            work = again
        report(f"Solved {len(functions)} functions in {steps} steps")

    def rewrite(self, name, body):
        """Returns the new body and counts, or None to keep the old one."""
        f = self.functions[name]
        if f.opaque:
            return None
        read, sure, maybe, _, callee = self._solve(f)
        used = 0
        for op in f.ops:
            used |= op[0] | op[1]
        # Saved registers: all or nothing.
        exposed = 0
        for i, _ in f.calls:
            exposed |= callee[i][2] | callee[i][3]
        late = 0
        for i, op in enumerate(f.ops):
            if op[2]:
                after = 0
                for t in op[5]:
                    after |= read[t]
                late |= op[2] & after
        own = f.own & _S & ~(f.pure | exposed | f.nvwrite | f.nvread | late)
        lines = body.split("\n")
        # Helpers save a whole range. Leave the ones for f registers whole.
        whole = 0
        for op in f.ops:
            for at in range(op[7], op[8]+1):
                call = _CALL.match(lines[at].split("//", 1)[0])
                helper = call and _HELPER.match(call[1])
                if helper and helper[2] == "fpr":
                    group = sum(_BIT[f"f{n}"] for n in range(int(helper[3]), 32))
                    if group & ~own:
                        whole |= group
        own &= ~whole
        local = (used & (_V | _SP) & ~f.pure) | (own & used)
        if not local and not own:
            return None
        count = {"kept": 0, "elided": 0, "saved": bin(own).count("1")}
        fold = "NX2_LOAD_D" in body or "NX2_STORE_D" in body or not re.search(r"\.[su]64 = (?:2130706432|-2147483648|-1879048192|-1073741824|-536870912);", body)

        def load(at, reg):
            return f"NX2_LOAD_D64(ctx.r1.u32, {at})" if fold else f"REX_LOAD_U64(ctx.r1.u32 + {at})"

        def value(m):
            reg, field = m[1], m[2]
            if not _BIT.get(reg, 0) & local:
                return m[0]
            return (_READ_FP if reg[0] == "f" else _READ)[field].format(reg)

        def reload(mask, pad="\t"):
            return ["{}l_{} = ctx.{}.{};".format(pad, r, r, "f64" if r[0] == "f" else "u64")
                    for r in REGISTERS if mask & _BIT[r]]

        out = dict()
        for i, op in enumerate(f.ops):
            r = s = m = 0
            for t in op[5]:
                r |= read[t]
                s |= sure[t]
                m |= maybe[t]
            if op[4]:
                at = op[8]
                again = r & local & (_V | _SP)
                out[at] = [_USE.sub(value, lines[at])] + reload(again)
                for k in range(op[7], at):
                    out.setdefault(k, [lines[k]])
                continue
            context = s | m
            for at in range(op[8], op[7]-1, -1):
                line = lines[at]
                code, mark, note = line.partition("//")
                if not code.strip():
                    continue
                call = _CALL.match(code)
                helper = call and _HELPER.match(call[1])
                if helper:
                    if helper[2] == "fpr":
                        group = sum(_BIT[f"f{n}"] for n in range(int(helper[3]), 32))
                        if not group & ~own:
                            out[at] = []
                    elif helper[2] == "gprlr":
                        first = int(helper[3])
                        group = [n for n in range(first, 32) if not own & _BIT[f"r{n}"]]
                        if len(group) < 32-first:
                            slot = lambda n: -(33-n)*8
                            if helper[1] == "save":
                                new = [(f"\tNX2_STORE_D64(ctx.r1.u32, {slot(n)}, ctx.r{n}.u64);" if fold else
                                        f"\tREX_STORE_U64(ctx.r1.u32 + {slot(n)}, ctx.r{n}.u64);") for n in group]
                                new.append("\tNX2_STORE_D32(ctx.r1.u32, -8, ctx.r12.u32);" if fold else
                                           "\tREX_STORE_U32(ctx.r1.u32 + -8, ctx.r12.u32);")
                            else:
                                new = [f"\tctx.r{n}.u64 = {load(slot(n), n)};" for n in group]
                                new.append("\tctx.r12.u64 = " + ("NX2_LOAD_D32(ctx.r1.u32, -8);" if fold else
                                                                 "REX_LOAD_U32(ctx.r1.u32 + -8);"))
                                new.append("\tctx.lr = ctx.r12.u64;")
                            out[at] = [_USE.sub(value, x) if local & _SP else x for x in new]
                    continue
                save, restore = _SAVE.match(code), _RESTORE.match(code)
                # The same register can also be spilled to another slot.
                if (save and _BIT.get(save[3], 0) & op[3] & own and f.saves.get(save[3]) == (save[1] or save[2]) or
                        restore and _BIT.get(restore[1], 0) & op[2] & own and f.saves.get(restore[1]) == (restore[2] or restore[3])):
                    out[at] = []
                    continue
                label = _LABEL.match(code)
                assign = _ASSIGN.match(code)
                target = _BIT.get(assign[2], 0) if assign else 0
                if target & local:
                    pad, reg, field, rhs = assign.groups()
                    rhs = _USE.sub(value, rhs)
                    if reg[0] == "f":
                        text = (f"{pad}l_{reg} = double({rhs});" if field == "f64" else
                                f"{pad}l_{reg} = std::bit_cast<double>({'int64_t' if field == 's64' else 'uint64_t'}({rhs}));")
                    elif field == "u32":
                        text = f"{pad}l_{reg} = (l_{reg} & 0xffffffff00000000ull) | uint32_t({rhs});"
                    else:
                        text = f"{pad}l_{reg} = uint64_t({'int64_t' if field == 's64' else 'uint64_t'}({rhs}));"
                    new = [text + mark + note]
                    if target & (_V | _SP):
                        if target & _SP or context & target:
                            new.append(f"{pad}ctx.{reg}.{'f64' if reg[0] == 'f' else 'u64'} = l_{reg};")
                            count["kept"] += 1
                        else:
                            count["elided"] += 1
                    out[at] = new
                else:
                    out[at] = [_USE.sub(value, code) + mark + note]
                if target and not (assign[3] == "u32"):
                    context &= ~target
        result = []
        for at, line in enumerate(lines):
            result.extend(out.get(at, [line]))
        start = read[0] & local & (_V | _SP)
        declare = []
        for r in REGISTERS:
            if local & _BIT[r]:
                fp = r[0] == "f"
                first = f" = ctx.{r}.{'f64' if fp else 'u64'}" if start & _BIT[r] else "{}"
                declare.append(f"\t{'double' if fp else 'uint64_t'} l_{r}{first};")
        at = 1 if result and "REX_FUNC_PROLOGUE" in result[0] else 0
        return "\n".join(result[:at] + declare + result[at:]), count


_R12 = r"(?:l_r12|ctx\.r12)"
_AT8 = r"\((?:uint32_t\(l_r1\)|ctx\.r1\.u32)(?:,| \+) -8"
_LINK_READ = re.compile(r"^\s*(?:l_r12 = uint64_t\(uint64_t\(ctx\.lr\)\)|ctx\.r12\.u64 = ctx\.lr);\s*$")
_LINK_STORE = re.compile(r"^\s*(?:NX2_STORE_D32|REX_STORE_U32)" + _AT8 + r", (?:uint32_t\(l_r12\)|ctx\.r12\.u32)\);\s*$")
_LINK_LOAD = re.compile(r"^\s*" + _R12 + r"(?:\.u64)? = (?:uint64_t\(uint64_t\()?(?:NX2_LOAD_D32|REX_LOAD_U32)" + _AT8 + r"\)(?:\)\))?;\s*$")
_LINK_BACK = re.compile(r"^\s*ctx\.lr = (?:ctx\.r12\.u64|l_r12|uint64_t\(l_r12\));\s*$")
_LINK_SET = re.compile(r"^\s*ctx\.lr = 0x[0-9A-Fa-f]+;\s*$")
_LINK_USE = re.compile(r"\bctx\.lr\b(?! = )")
# Native code looks at the caller of these two functions. guest/events.cpp finds
# it in r12, guest/ring.cpp in the stack slot of the function that swaps.
_KEPT = ("ctx.lr = 0x8283D3D4;", "ctx.lr = 0x82865F00;")


def drop_link(body):
    """Remove the save and restore of a link register that nobody reads."""
    if any(call in body for call in _KEPT) or "__savegprlr_" in body or "__restgprlr_" in body:
        return body, 0
    lines = body.split("\n")
    drop, other = set(), []
    reads = stores = 0
    for i, line in enumerate(lines):
        code = line.split("//", 1)[0]
        if "r12" not in code and "ctx.lr" not in code:
            continue
        if _LINK_READ.match(code):
            reads += 1
        elif _LINK_STORE.match(code):
            stores += 1
        elif not _LINK_LOAD.match(code) and not _LINK_BACK.match(code):
            if re.search(_R12, code) and not code.strip().startswith("uint64_t l_r12"):
                other.append(code)
            continue
        drop.add(i)
    if reads != 1 or not stores:
        return body, 0
    if other:       # another use, such as the base of saved f registers
        first = re.match(r"^\s*(?:l_r12|ctx\.r12\.[us]64) = (.*);\s*$", other[0])
        if not first or re.search(_R12, first[1]):
            return body, 0
    return "\n".join(line for i, line in enumerate(lines) if i not in drop), 1


def link_readers(bodies, program):
    """Functions that look at the link register of their caller. A call at the
    end of a function passes it on."""
    readers, passes = set(), {}
    for name, body in bodies.items():
        f = program.functions[name]
        if f.opaque or name in program.hooks or name in program.natives or _LINK_USE.search(re.sub(r"//[^\n]*", "", body)):
            readers.add(name)
            continue
        before = ""
        for line in body.split("\n"):
            code = line.split("//", 1)[0].strip()
            if not code:
                continue
            call = _CALL.match(code)
            if (call or _INDIRECT.match(code)) and not _LINK_SET.match(before):
                passes.setdefault(call[1] if call else "*", []).append(name)
            before = code
    work = [t for t in passes if t in readers or t not in bodies]
    done = set(work)
    while work:
        for name in passes.get(work.pop(), ()):
            readers.add(name)
            if name not in done:
                done.add(name)
                work.append(name)
    return readers


def drop_link_sets(body, quiet):
    lines, out, count = body.split("\n"), [], 0
    held = None         # index in out of a link register set for the next call
    for line in lines:
        code = line.split("//", 1)[0]
        if held is not None and code.strip():
            call = _CALL.match(code)
            # Without a call it belonged to a helper that is gone.
            if call and call[1] in quiet or not call and not _INDIRECT.match(code):
                out[held] = None
                count += 1
            held = None
        if _LINK_SET.match(code):
            held = len(out)
        out.append(line)
    return "\n".join(x for x in out if x is not None), count


_STACK = re.compile(r"\bNX2_(LOAD|STORE)_D(8|16|32|64)\((uint32_t\(l_r1\)|ctx\.r1\.u32), ")
_FRAME = re.compile(r"\bNX2_(LOAD|STORE)_D(8|16|32|64)\((uint32_t\(l_r31\)), ")


def stack_operands(body):
    body = _STACK.sub(r"NX2_\1_S\2(\3, ", body)
    # r31 often holds the frame for the whole function.
    writes = re.findall(r"^\s*l_r31 = (.*);", body, re.M)
    if len(writes) == 1 and re.fullmatch(r"uint64_t\(int64_t\(int64_t\(l_r1\) \+ -\d+\)\)", writes[0]):
        body = _FRAME.sub(r"NX2_\1_S\2(\3, ", body)
    return body


def apply(files, alternative, hooks=(), report=print):
    files = [Path(f) for f in files]
    texts = [f.read_text(encoding="utf8") for f in files]
    program = Program(hooks)
    for text in texts:
        for m in _FUNCTION.finditer(text):
            name, body = m[2] or m[3], m[4]
            native = "\n#" in body or "nx2reg_" in body or "ppc_setjmp" in body or bool(re.search(r"^\w*__(save|rest)", name))
            program.add(name, body, native)
    program.solve(report)
    total = {"functions": 0, "kept": 0, "elided": 0, "saved": 0, "links": 0, "sets": 0}
    folder = Path(alternative)/"frame"
    folder.mkdir(parents=True, exist_ok=True)
    after = set()       # functions whose caller reads the link register later
    for text in texts:
        for m in _FUNCTION.finditer(text):
            after |= _link_after_call(m[4])
    bodies = {}
    for text in texts:
        for m in _FUNCTION.finditer(text):
            name, body = m[2] or m[3], m[4]
            made = program.rewrite(name, body)
            if made:
                body, count = made
                total["functions"] += 1
                for k, v in count.items():
                    total[k] += v
            if not program.functions[name].opaque and "*" not in after and name not in after:
                body, count = drop_link(body)
                total["links"] += count
            bodies[name] = body
    for call in _KEPT:
        holders = [name for name, body in bodies.items() if call in body and "ctx.lr;" in body]
        if hooks and len(holders) != 1:
            raise RuntimeError(f"Expected one function with {call}, found {holders}")
    readers = link_readers(bodies, program)
    quiet = set(bodies) - readers
    result = []

    def replace(m):
        name = m[2] or m[3]
        body = bodies[name]
        if not program.functions[name].opaque:
            body, count = drop_link_sets(body, quiet)
            total["sets"] += count
            body = stack_operands(body)
        return m[1] + " {\n" + body + "}"

    for file, text in zip(files, texts):
        changed = _FUNCTION.sub(replace, text)
        target = folder/file.name
        if not target.is_file() or target.read_text(encoding="utf8") != changed:
            target.write_text(changed, encoding="utf8")
        result.append(target)
    return result, total, program
