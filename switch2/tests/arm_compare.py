#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the translated functions of two private ARM builds in an emulator, on the
same random registers and memory, and compare what they leave behind.

    pip install unicorn
    python switch2/tests/arm_compare.py OLD.elf NEW.elf --generated generated --nm AARCH64_NM --names switch2/tools/hot_functions.txt

Use it after a change to the passes in switch2/tools. Services and calls through
a pointer are replaced by a stand-in that answers both builds alike. A function
that needs a sensible object often runs too long or faults. Those runs are only
counted. A reported difference is a reason to look, not proof of a fault: a
function may copy a stack slot that it never wrote, NaN bits depend on operand
order, and code after a call that never returns runs here.
"""
import argparse
import collections
import random
import re
import struct
import subprocess
import sys
import time
from pathlib import Path
from unicorn import *
from unicorn.arm64_const import *
BASE=0x1000000000;STACK=0x200000000;CTX=0x210000000;SP=0x7120f000
TABLE=0x82EF0000;CODE=0x82270000
OFF={'r3':0,'r0':8,'r1':16,'r2':24,**{f'r{i}':32+8*(i-4) for i in range(4,32)},'lr':256,'fpscr':324,**{f'f{i}':336+8*i for i in range(32)}}
SIZE=2688
def words(rng,n):
    out=[]
    for _ in range(n):
        k=rng.random()
        if k<.42:out.append(0x40000000+rng.randrange(0,0x40000,8))
        elif k<.80:out.append(rng.choice((0,0,1,1,2,3,4,5,8)))
        elif k<.93:out.append(struct.unpack('>I',struct.pack('>f',rng.choice((0.,1.,.5,-1.,2.,rng.uniform(-4,4)))))[0])
        else:out.append(rng.getrandbits(32))
    return struct.pack('>%dI'%n,*out)
TEMPLATE=[words(random.Random(100+i),1024) for i in range(97)]
class Build:
    def __init__(s,elf,translated,nm):
        s.uc=uc=Uc(UC_ARCH_ARM64,UC_MODE_ARM)
        d=open(elf,'rb').read();ph,=struct.unpack_from('<Q',d,32);n,=struct.unpack_from('<H',d,56)
        uc.mem_map(0,0x6000000)
        for i in range(n):
            t,fl,o,va,pa,fs,ms,al=struct.unpack_from('<IIQQQQQQ',d,ph+56*i)
            if t==1:uc.mem_write(va,d[o:o+fs])
        s.sym={};s.at={}
        for l in subprocess.run([nm,elf],capture_output=True,text=True).stdout.splitlines():
            a=l.split()
            if len(a)==3 and a[1] in 'TtWw':s.sym[a[2]]=int(a[0],16)
        s.stub={}
        T={s.sym['__imp__'+n] for n in translated if '__imp__'+n in s.sym}
        SVC=struct.pack('<II',0xd4000001,0xd65f03c0)
        for n,a in s.sym.items():
            if a in T:continue
            if n.startswith(('__imp__','band3_','nx2_','rexcrt_')) or n in('abort','__cxa_throw','__cxa_allocate_exception') or 'ResolveIndirectFunction' in n:
                s.stub[a]=n
        for a in s.stub:uc.mem_write(a,SVC)
        s.end=0x5fff000;s.generic=0x5fff010
        for a in(s.end,s.generic):uc.mem_write(a,SVC)
        s.stub[s.end]='END';s.stub[s.generic]='INDIRECT'
        uc.mem_map(STACK,0x400000);uc.mem_map(CTX,0x4000)
        s.pages={}
        uc.hook_add(UC_HOOK_MEM_UNMAPPED,s.fault);uc.hook_add(UC_HOOK_INTR,s.intr)
        v=uc.reg_read(UC_ARM64_REG_CPACR_EL1);uc.reg_write(UC_ARM64_REG_CPACR_EL1,v|(3<<20))
        s.tpidr=0x210002000
    def page(s,p,seed):
        g=(p-BASE)
        if TABLE<=g<TABLE+0x1400000:return struct.pack('<Q',s.generic)*512
        if 0x70000000<=g<0x72000000:return bytes(4096)if g<0x71000000 else TEMPLATE[(g>>12)*31%97]
        return TEMPLATE[((g>>12)*2654435761^seed)%97]
    def fault(s,uc,access,addr,size,value,user):
        if not BASE<=addr<BASE+0x100000000:return False
        for p in{addr&~4095,(addr+size-1)&~4095}:
            if p in s.pages:continue
            if len(s.pages)>600:return False
            uc.mem_map(p,4096);b=s.page(p,s.seed);uc.mem_write(p,b);s.pages[p]=b
        return True
    def get(s,r):return struct.unpack('<Q',s.uc.mem_read(CTX+OFF[r],8))[0]
    def put(s,r,v):s.uc.mem_write(CTX+OFF[r],struct.pack('<Q',v&(1<<64)-1))
    def intr(s,uc,no,user):
        pc=uc.reg_read(UC_ARM64_REG_PC)-4;n=s.stub.get(pc)
        if n is None:s.status='svc?';uc.emu_stop();return
        if n=='END':s.status='ok';uc.emu_stop();return
        if n in('abort','__cxa_throw'):s.status='abort';uc.emu_stop();return
        if 'ResolveIndirectFunction' in n:uc.reg_write(UC_ARM64_REG_X0,s.generic);return
        if n=='__cxa_allocate_exception':s.status='abort';uc.emu_stop();return
        if uc.reg_read(UC_ARM64_REG_X0)!=CTX:uc.reg_write(UC_ARM64_REG_X0,0);s.calls.append((n,));return
        a3=s.get('r3')&0xffffffff;r1=s.get('r1')&0xffffffff
        s.calls.append((n,a3,r1));
        if len(s.calls)>400:s.status='calls';uc.emu_stop();return
        h=random.Random(a3*1000003+len(s.calls))
        s.put('r3',h.choice((0,1,0x40000000+h.randrange(0,0x40000,8))));s.uc.mem_write(CTX+OFF['f1'],struct.pack('<d',h.choice((0.,1.,.25))))
        # an unknown callee changes what the ABI lets it change
        for r in('r0','r4','r5','r6','r7','r8','r9','r10','r11','r12'):s.put(r,0x1111)
        for r in('f0','f2','f3','f4','f5','f6','f7','f8','f9','f10','f11','f12','f13'):s.uc.mem_write(CTX+OFF[r],struct.pack('<d',3.))
    def run(s,name,seed):
        uc=s.uc
        for p in s.pages:uc.mem_unmap(p,4096)
        s.pages={};s.seed=seed;s.calls=[];s.status='limit'
        g=random.Random(seed*7919+13);c=bytearray(SIZE)
        def reg(r,v):struct.pack_into('<Q',c,OFF[r],v)
        for i in range(32):reg(f'r{i}',0x40000000+g.randrange(0,0x40000,8) if g.random()<.6 or i==3 else g.choice((0,1,2,3,7)))
        for i in range(32):struct.pack_into('<d',c,OFF[f'f{i}'],float(struct.unpack('f',struct.pack('f',g.choice((0.,1.,-1.,g.uniform(-3,3)))))[0]))
        for i in range(592,SIZE,4):struct.pack_into('<f',c,i,g.choice((0.,1.,g.uniform(-2,2))))
        reg('r1',SP);reg('r13',0x70001000);reg('r2',0x40010000);reg('lr',0x82271234)
        uc.mem_write(CTX,bytes(c))
        uc.reg_write(UC_ARM64_REG_SP,STACK+0x3f0000);uc.reg_write(UC_ARM64_REG_X0,CTX);uc.reg_write(UC_ARM64_REG_X1,BASE)
        uc.reg_write(UC_ARM64_REG_LR,s.end);uc.reg_write(UC_ARM64_REG_TPIDR_EL0,s.tpidr);uc.reg_write(UC_ARM64_REG_FPCR,0)
        try:uc.emu_start(s.sym['__imp__'+name],s.end+8,count=60000)
        except UcError as e:s.status='fault'
        f=bytes(uc.mem_read(CTX,SIZE))
        mem={}
        if s.status=='ok':
            for p,b in s.pages.items():
                if TABLE<=p-BASE<TABLE+0x1400000:continue
                n=bytes(uc.mem_read(p,4096))
                if p-BASE>=0x71000000 and p-BASE<0x72000000:
                    lo=SP-(p-BASE)
                    if lo>=4096:continue
                    if lo>0:n=bytes(lo)+n[lo:];b=bytes(lo)+b[lo:]
                if n!=b:mem[p-BASE]=n
        return s.status,f,mem,list(s.calls)
def main():
    cli=argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_argument("old");cli.add_argument("new")
    cli.add_argument("--generated",type=Path,required=True)
    cli.add_argument("--nm",default="aarch64-none-elf-nm")
    cli.add_argument("--names",type=Path,required=True)
    cli.add_argument("--seeds",type=int,default=3)
    cli.add_argument("--part",type=int,nargs=2,default=(0,1),metavar=("INDEX","COUNT"))
    args=cli.parse_args()
    translated=set(re.findall(r'\{ 0x[0-9A-F]+, (\w+) \}',(args.generated/"band3_init.cpp").read_text()))
    a,b=(Build(elf,translated,args.nm) for elf in (args.old,args.new))
    names=[n for n in args.names.read_text().split() if '__imp__'+n in a.sym and '__imp__'+n in b.sym]
    counts,found=collections.Counter(),[]
    keep=[f'r{i}' for i in (1,2,*range(13,32),3)]+[f'f{i}' for i in (*range(14,32),1)]
    start=time.time()
    for k,name in enumerate(names[args.part[0]::args.part[1]]):
        for seed in range(1,args.seeds+1):
            x,y=a.run(name,seed),b.run(name,seed)
            if x[0]!='ok' or y[0]!='ok':
                counts[x[0]+'/'+y[0]]+=1
                continue
            word=lambda state,r:struct.unpack_from('<Q',state,OFF[r])[0]
            why=[r for r in keep if word(x[1],r)!=word(y[1],r)]
            if x[2]!=y[2]:why.append('memory')
            if [c[:3] for c in x[3]]!=[c[:3] for c in y[3]]:why.append('calls')
            counts['different' if why else 'same']+=1
            if why:found.append((name,seed,*why))
        if k%500==499:print(k+1,round(time.time()-start),dict(counts),flush=True)
    for item in found:print(*item)
    print(dict(counts))


if __name__=='__main__':main()
