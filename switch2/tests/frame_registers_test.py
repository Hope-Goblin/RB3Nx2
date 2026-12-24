#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run random programs before and after frame_registers.py and compare them.

The programs have the form of the generated code: saved registers with their
stack slots, helpers that save a range, fragments without a frame, loops,
calls with arguments that pass through, and calls through pointers. Results,
memory, the stack pointer and every saved register have to agree.

    python switch2/tests/frame_registers_test.py [--cxx g++] [--seeds 6]
"""
import argparse
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools"))
import frame_registers

PRELUDE = r'''
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
union PPCRegister { uint64_t u64; int64_t s64; uint32_t u32; int32_t s32; uint16_t u16; int16_t s16; uint8_t u8; int8_t s8; double f64; };
struct PPCContext { PPCRegister %s; uint64_t lr; };
using PPCFunc = void(PPCContext&, uint8_t*);
#define DEFINE_REX_FUNC(n) void n([[maybe_unused]] PPCContext& ctx, [[maybe_unused]] uint8_t* base)
#define REX_FUNC_PROLOGUE() if(--fuel<0 || ctx.r1.u32<0x5000) {fuel=-1;return;}
#define NX2_LOAD_D64(r, d) __builtin_bswap64(*(uint64_t*)(base + (((r) + (d)) & 0xfff8)))
#define NX2_LOAD_D32(r, d) __builtin_bswap32(*(uint32_t*)(base + (((r) + (d)) & 0xfffc)))
#define NX2_STORE_D64(r, d, v) (*(uint64_t*)(base + (((r) + (d)) & 0xfff8)) = __builtin_bswap64(v))
#define NX2_STORE_D32(r, d, v) (*(uint32_t*)(base + (((r) + (d)) & 0xfffc)) = __builtin_bswap32(v))
#define NX2_LOAD_S64 NX2_LOAD_D64
#define NX2_LOAD_S32 NX2_LOAD_D32
#define NX2_STORE_S64 NX2_STORE_D64
#define NX2_STORE_S32 NX2_STORE_D32
#define REX_CALL_INDIRECT_FUNC(x) table[(x) %% (sizeof table/sizeof *table)](ctx, base)
extern int fuel;
''' % ", ".join(f"{k}{n}" for k in "rf" for n in range(32))
# Stack slots are private to a frame, so data stays below 0x4000.
DATA = "(uint32_t({0}) & 0x3ff8)"


class Maker:
    def __init__(self, seed, count=70):
        self.r = random.Random(seed)
        self.count = count
        self.fragments = set(self.r.sample(range(5, count), count//10))
        self.leaves = {}

    def helpers(self):
        out = []
        for n in range(14, 32):
            save = [f"\tNX2_STORE_D64(ctx.r1.u32, {-(33-k)*8}, ctx.r{k}.u64);" for k in range(n, 32)]
            rest = [f"\tctx.r{k}.u64 = NX2_LOAD_D64(ctx.r1.u32, {-(33-k)*8});" for k in range(n, 32)]
            out.append(f"DEFINE_REX_FUNC(__savegprlr_{n}) {{\n" + "\n".join(save) +
                       "\n\tNX2_STORE_D32(ctx.r1.u32, -8, ctx.r12.u32);\n\treturn;\n}\n")
            out.append(f"DEFINE_REX_FUNC(__restgprlr_{n}) {{\n" + "\n".join(rest) +
                       "\n\tctx.r12.u64 = NX2_LOAD_D32(ctx.r1.u32, -8);\n\tctx.lr = ctx.r12.u64;\n\treturn;\n}\n")
            save = [f"\tNX2_STORE_D64(ctx.r12.u32, {-(32-k)*8}, ctx.f{k}.u64);" for k in range(n, 32)]
            rest = [f"\tctx.f{k}.u64 = NX2_LOAD_D64(ctx.r12.u32, {-(32-k)*8});" for k in range(n, 32)]
            out.append(f"DEFINE_REX_FUNC(__savefpr_{n}) {{\n" + "\n".join(save) + "\n\treturn;\n}\n")
            out.append(f"DEFINE_REX_FUNC(__restfpr_{n}) {{\n" + "\n".join(rest) + "\n\treturn;\n}\n")
        return out

    def function(self, index):
        r, out = self.r, []
        fragment = index in self.fragments
        style = 0 if fragment else r.choice((0, 1, 1, 2, 2))
        ints, floats = [], []
        frame = 0
        if style:
            first = r.randint(14, 31)
            ints = list(range(first, 32))
            if style == 1 and first < 28:
                ints = ints[-4:]
            if r.random() < .5:
                floats = list(range(r.randint(26, 31), 32))
            frame = 112 + 8*r.randint(0, 6) + 8*(len(ints)+len(floats))
            frame = (frame+15) & ~15
            if style == 1:
                out.append("ctx.r12.u64 = ctx.lr;")
                out.append("NX2_STORE_D32(ctx.r1.u32, -8, ctx.r12.u32);")
                out += [f"NX2_STORE_D64(ctx.r1.u32, {-(33-k)*8}, ctx.r{k}.u64);" for k in ints]
                out += [f"NX2_STORE_D64(ctx.r1.u32, {-(33-ints[0])*8-(32-k)*8}, ctx.f{k}.u64);" for k in floats]
            else:
                out.append("ctx.r12.u64 = ctx.lr;")
                out.append(f"__savegprlr_{ints[0]}(ctx, base);")
                if floats:
                    out.append(f"ctx.r12.s64 = ctx.r1.s64 + {-(33-ints[0])*8};")
                    out.append(f"__savefpr_{floats[0]}(ctx, base);")
            out.append(f"ea = {-frame} + ctx.r1.u32;")
            out.append(f"NX2_STORE_D32(ctx.r1.u32, {-frame}, ctx.r1.u32);")
            out.append("ctx.r1.u32 = ea;")
        # Which registers hold something a compiler would rely on.
        fresh = {f"r{k}" for k in range(3, 11)} | {f"f{k}" for k in range(1, 9)}
        steady, left = set(), set()
        if fragment:
            steady = {"r30", "r31", "f31"}
        usable = lambda kind: [x for x in sorted(fresh | steady) if x[0] == kind]
        label = 0
        kept = [f"r{k}" for k in ints] + [f"f{k}" for k in floats]

        def write():
            pool = ["r%d" % r.randint(3, 10), "f%d" % r.randint(1, 8)]
            if fragment:
                pool.append(r.choice(("r30", "r31", "f31")))
            pool += r.sample(kept, min(2, len(kept)))
            return r.choice(pool)

        def value(reg):
            a = usable(reg[0])
            if not a:
                return "0x55" if reg[0] == "r" else "1.5"
            x, y = r.choice(a), r.choice(a)
            if reg[0] == "f":
                return r.choice((f"ctx.{x}.f64 * 0.5 + ctx.{y}.f64", f"double(float(ctx.{x}.f64 - ctx.{y}.f64))", f"ctx.{x}.f64"))
            data = DATA.format(f"ctx.{x}.u32")
            return r.choice((f"ctx.{x}.u64 + ctx.{y}.u64", f"ctx.{x}.u32 & {r.randint(1, 65535)}", f"ctx.{x}.u64",
                             f"NX2_LOAD_D32({data}, {8*r.randint(0, 9)})", f"NX2_LOAD_D64({data}, {8*r.randint(0, 9)})",
                             f"std::rotl(uint64_t(ctx.{x}.u32 | (ctx.{x}.u64 << 32)), {r.randint(0, 31)}) & 0xffff"))

        def assign(reg, text=None):
            if text is None and reg[0] == "r" and r.random() < .12 and reg in fresh | steady:
                out.append(f"ctx.{reg}.u32 = {r.randint(1, 1 << 30)};")
            elif reg[0] == "r" and text is None and r.random() < .3 and usable("r"):
                out.append(f"ctx.{reg}.s64 = ctx.{r.choice(usable('r'))}.s64 + {r.randint(-99, 99)};")
            else:
                out.append(f"ctx.{reg}.{'f64' if reg[0] == 'f' else 'u64'} = {text or value(reg)};")
            (fresh if reg in ALL_VOLATILE else steady).add(reg)
            left.discard(reg)

        def store():
            a = usable("r")
            if len(a) > 1:
                x, y = r.choice(a), r.choice(a)
                out.append(f"NX2_STORE_D{r.choice(('32', '64'))}({DATA.format(f'ctx.{x}.u32')}, {8*r.randint(0, 9)}, "
                           f"ctx.{y}.u64);")
            if usable("f") and r.random() < .3 and a:
                out.append(f"NX2_STORE_D64({DATA.format(f'ctx.{a[0]}.u32')}, 40, ctx.{r.choice(usable('f'))}.u64);")

        def call():
            nonlocal fresh
            direct = r.random() < .6
            higher = [k for k in range(index+1, self.count)]
            if direct and not higher:
                return
            target = r.choice(higher) if direct else None
            if direct and target in self.fragments:
                shared = {"r30", "r31", "f31"}
                if not shared <= steady | set(kept):
                    return
                for reg in sorted(shared - steady):
                    assign(reg)
            for reg in ALL_VOLATILE:      # an argument is set after the last call
                if reg not in fresh or (reg in left and target not in self.leaves):
                    assign(reg, str(r.randint(0, 99)))
            out.append(f"ctx.lr = 0x{0x82000000+len(out)*4:X};")
            if direct:
                out.append(f"fn_{target}(ctx, base);")
            else:
                out.append(f"REX_CALL_INDIRECT_FUNC({r.randint(0, 999)}u + (ctx.r3.u32 & 7));")
            # A caller may know what a function without calls leaves alone.
            if target in self.leaves:
                left.update(self.leaves[target])
            else:
                fresh = {"r3", "r4", "f1"}
                left.clear()

        if kept and r.random() < .5:      # a saved register on its way through another slot
            reg = r.choice(kept)
            assign(reg)
            out.append(f"NX2_STORE_D64(ctx.r1.u32, -200, ctx.{reg}.u64);")
            other = r.choice(["r%d" % r.randint(3, 10), "f%d" % r.randint(1, 8)])
            out.append(f"ctx.{other}.u64 = NX2_LOAD_D64(ctx.r1.u32, -200){' & 0xffff' if other[0] == 'r' else ''};")
            fresh.add(other)
        for _ in range(r.randint(3, 16)):
            kind = r.random()
            if kind < .55:
                assign(write())
            elif kind < .75:
                store()
            elif kind < .88:
                call()
            elif usable("r"):
                label += 1
                here = f"loc_{index}_{label}"
                before = set(fresh), set(steady)
                if r.random() < .4:       # a loop with a counter in memory
                    slot = 80 if style else 0x3000 + index*8
                    where = "ctx.r1.u32" if style else "0u"
                    out.append(f"NX2_STORE_D32({where}, {slot}, {r.randint(1, 4)}u);")
                    out.append(here + ":")
                    for _ in range(r.randint(1, 4)):
                        assign(write())
                        if r.random() < .3:
                            store()
                        if style and r.random() < .25:
                            call()
                    # What the top reads has to be there again.
                    for reg in sorted((before[0] | before[1]) - (fresh | steady) | (left & set(ALL_VOLATILE))):
                        assign(reg, "7")
                    out.append(f"NX2_STORE_D32({where}, {slot}, NX2_LOAD_D32({where}, {slot}) - 1u);")
                    out.append(f"if (NX2_LOAD_D32({where}, {slot}) - 1u < 9u) goto {here};")
                else:
                    x = r.choice(usable("r"))
                    was = set(left)
                    form = r.randint(0, 3)
                    if form == 0:         # a jump table, whose default goes on
                        out += [f"switch (ctx.{x}.u32 & 3) {{", "case 0:", f"\tgoto {here};", "case 2:", f"\tgoto {here};",
                                "default:", "\tbreak;", "}"]
                    elif form == 1:       # a hook in the middle of a function
                        out += [f"if (ctx.{x}.u32 & 1) {{", f"\tgoto {here};", "}", "else {", "}"]
                    else:
                        out.append(f"if (ctx.{x}.u32 & {r.choice((1, 2, 4))}) goto {here};")
                    for _ in range(r.randint(1, 4)):
                        assign(write()) if r.random() < .7 else call()
                    fresh &= before[0]
                    left |= was
                    steady &= before[1]
                    out.append(here + ":")
        for reg in ("r3", "r4", "f1"):
            if reg not in fresh or r.random() < .5:
                assign(reg)
        if style:
            out.append(f"ctx.r1.s64 = ctx.r1.s64 + {frame};")
            if style == 1:
                out += [f"ctx.f{k}.u64 = NX2_LOAD_D64(ctx.r1.u32, {-(33-ints[0])*8-(32-k)*8});" for k in floats]
                out.append("ctx.r12.u64 = NX2_LOAD_D32(ctx.r1.u32, -8);")
                out.append("ctx.lr = ctx.r12.u64;")
                out += [f"ctx.r{k}.u64 = NX2_LOAD_D64(ctx.r1.u32, {-(33-k)*8});" for k in ints]
            else:
                if floats:
                    out.append(f"ctx.r12.s64 = ctx.r1.s64 + {-(33-ints[0])*8};")
                    out.append(f"__restfpr_{floats[0]}(ctx, base);")
                out.append(f"__restgprlr_{ints[0]}(ctx, base);")
        out.append("return;")
        if not any("fn_" in line or "INDIRECT" in line for line in out):
            self.leaves[index] = set(re.findall(r"ctx\.(\w+)\.\w+ = ", "\n".join(out)))
        text = "\n".join(line if line.endswith(":") else "\t"+line for line in out)
        return f"DEFINE_REX_FUNC(fn_{index}) {{\n\tREX_FUNC_PROLOGUE();\n\tuint32_t ea{{}};\n{text}\n}}\n"

    def program(self):
        functions = self.helpers() + [self.function(i) for i in reversed(range(self.count))]
        names = [f"fn_{i}" for i in range(self.count) if i not in self.fragments]
        return functions, names


ALL_VOLATILE = [f"r{k}" for k in range(3, 11)] + [f"f{k}" for k in range(1, 9)]
MAIN = r'''
int fuel;
static uint8_t memory[2][65536+64];
template<class T> static uint64_t run(T* entry, unsigned seed, uint8_t* m, PPCContext& c) {
    uint64_t s = seed*0x9E3779B97F4A7C15ull+1;
    auto next = [&] { s ^= s<<13; s ^= s>>7; s ^= s<<17; return s; };
    for(int i=0;i<65536;i+=8){uint64_t v=next();std::memcpy(m+i,&v,8);}
    auto* regs = reinterpret_cast<uint64_t*>(&c);
    for(unsigned i=0;i<32;++i)regs[i]=next()&0xffffffffu;
    for(unsigned i=32;i<64;++i)regs[i]=std::bit_cast<uint64_t>(double(int(next()%2000))-1000.);
    c.r1.u64=0xf000;c.lr=0x82001000;
    fuel=4000;
    entry(c,m);
    return fuel;
}
int main() {
    int bad=0;unsigned done=0;
    for(unsigned f=0;f<count;++f)for(unsigned seed=1;seed<=40;++seed){
        static PPCContext a,b;
        const auto fa=run(before::table[f],seed,memory[0],a);
        const auto fb=run(after::table[f],seed,memory[1],b);
        if(int(fa)<=0)continue;     // ran too long and was cut off in the middle
        ++done;
        bool same=fa==fb && a.r1.u64==b.r1.u64 && a.r3.u64==b.r3.u64 && a.r4.u64==b.r4.u64 && a.f1.u64==b.f1.u64;
        same=same && !std::memcmp(&a.r14,&b.r14,18*8) && !std::memcmp(&a.f14,&b.f14,18*8);
        same=same && !std::memcmp(memory[0],memory[1],0x4000);
        if(!same && bad++<10)std::printf("function %u seed %u differs\n",f,seed);
    }
    std::printf("%u runs, %d different\n",done,bad);
    return bad || done<100;
}
'''


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--cxx", default="g++")
    cli.add_argument("--seeds", type=int, default=6)
    cli.add_argument("--first", type=int, default=1)
    args = cli.parse_args()
    changed = saved = elided = links = 0
    for seed in range(args.first, args.first+args.seeds):
        functions, names = Maker(seed).program()
        text = "\n".join(functions)
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder)/"part.cpp"
            source.write_text(text)
            (result,), total, _ = frame_registers.apply([source], folder, report=lambda _: None)
            changed += total["functions"]
            saved += total["saved"]
            elided += total["elided"]
            links += total["links"]
            declare = "".join(f"DEFINE_REX_FUNC({n});\n" for n in re.findall(r"DEFINE_REX_FUNC\((\w+)\) \{", text))
            table = "PPCFunc* const table[] = {" + ", ".join(names) + "};\n"
            both = PRELUDE + "".join(f"namespace {space} {{\n{declare}{table}{body}}}\n" for space, body in
                                     (("before", text), ("after", result.read_text())))
            program = Path(folder)/"both.cpp"
            program.write_text(both + f"constexpr unsigned count={len(names)};\n" + MAIN)
            exe = Path(folder)/"both.exe"
            subprocess.run([args.cxx, "-std=c++23", "-O1", "-w", "-ffp-contract=off", "-fno-strict-aliasing", "-fwrapv",
                            "-fno-delete-null-pointer-checks", str(program), "-o", str(exe)], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            if run.returncode:
                Path("frame-registers-failed.cpp").write_text(program.read_text())
                sys.exit(f"Seed {seed} failed with {run.returncode}\n{run.stdout}See frame-registers-failed.cpp")
            print(f"seed {seed}: {run.stdout.strip()}")
    if not (changed and saved and elided and links):
        sys.exit("The pass changed nothing")
    print(f"PASS  {changed} random functions rewritten, {saved} saved registers, {elided} context stores and {links} link saves removed")


if __name__ == "__main__":
    main()
