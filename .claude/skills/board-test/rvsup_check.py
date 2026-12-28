#!/usr/bin/env python3
"""rvsup_check.py REPO_ROOT RV_SUP_ELF FDE_OBJ: what a RISC-V guest in user mode
runs of rv_sup's flash part (libsupc++, the unwinder; not the frame lookup,
which is gated) may call in rv_sup's SRAM or own flash code only gate
functions (export table), and read in SRAM only the runtime's data."""
import sys,subprocess,re
R,E,F=sys.argv[1:4]
def nm(f,*a): return subprocess.run(['riscv-none-elf-nm',*a,f],capture_output=True,text=True).stdout
S={}
for l in nm(E).splitlines():
    f=l.split()
    if len(f)==3: S[f[2]]=int(f[0],16)
fde={l.split()[-1] for l in nm(F,'--defined-only').splitlines()}
lo,hi=S['__rv_xsup'],S['__rv_xsup_end']
exp=set(re.findall(r'X \((\w+)\)',open(R+'/tests/rp2350-unix-mixt/shared/rv_sup_exports.h').read()))
gates={S[n] for n in exp if n in S and 0x2007C000<=S[n]<0x2007E000}
ok=set(range(S['__rv_urt_data'],S['__rv_urt_data_end']+1))|{S['_ZN10__cxxabiv119__terminate_handlerE'],S['_ZN10__cxxabiv120__unexpected_handlerE']}
d=subprocess.run(['riscv-none-elf-objdump','-d','-j','.xip',E],capture_output=True,text=True).stdout
bad=set(); func=''; skip=True
for l in d.splitlines():
    m=re.match(r'^([0-9a-f]+) <(.*)>:',l)
    if m:
        a=int(m.group(1),16); func=m.group(2); skip = lo<=a<hi or func in fde; continue
    if skip: continue
    m=re.search(r'\s(jal|j|call|tail)\s+.*?([0-9a-f]{8}) <([^>+]+)',l)
    if m:
        t=int(m.group(2),16)
        if (0x2007C000<=t<0x2007E000 or lo<=t<hi) and t not in gates: bad.add(('call',func,m.group(3)))
    m=re.search(r'# ([0-9a-f]{8}) <([^>]+)>',l)
    if m:
        t=int(m.group(1),16)
        if 0x2007C000<=t<0x2007E000 and t not in ok and t not in gates: bad.add(('data',func,m.group(2)))
print(len(bad),'problems'); [print(b) for b in sorted(bad)]
