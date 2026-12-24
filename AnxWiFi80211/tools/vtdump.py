#!/usr/bin/env python3
"""vtdump.py OBJ CLASS: print the slots of __ZTV<len><CLASS> in a Mach-O x86_64 object as `slot<TAB>symbol`.
Reads our own compiled objects only (llvm-nm for symbol addresses, llvm-objdump -r for the vtable relocations)."""
import subprocess, sys, re
obj, cls = sys.argv[1], sys.argv[2]
tv = '__ZTV%d%s' % (len(cls), cls)
nm = subprocess.run(['llvm-nm', '-n', '--defined-only', obj], capture_output=True, text=True).stdout.split('\n')
syms = [(int(l.split()[0], 16), l.split()[2]) for l in nm if len(l.split()) == 3]
start = next(a for a, n in syms if n == tv)
later = sorted(a for a, n in syms if a > start)
# section of the vtable: assume __const of __DATA_CONST / __DATA; relocs are per section with section offsets
sec = subprocess.run(['llvm-objdump', '-h', obj], capture_output=True, text=True).stdout
secs = []
for l in sec.split('\n'):
    p = l.split()
    if len(p) >= 4 and re.match(r'^\d+$', p[0]):
        secs.append((p[1], int(p[3], 16), int(p[2], 16)))
name, base, size = next(s for s in secs if s[1] <= start < s[1] + s[2])
end = min([a for a in later] + [base + size])
# llvm-readobj, not llvm-objdump -r: the latter was seen to drop some relocation entries
rel = subprocess.run(['llvm-readobj', '--relocations', obj], capture_output=True, text=True).stdout
cur, out = None, {}
for l in rel.split('\n'):
    m = re.match(r'\s*Section (\S+) \{', l)
    if m: cur = m.group(1); continue
    p = l.split()
    if cur == name.split(',')[-1] and len(p) == 7 and p[0].startswith('0x'):
        off = int(p[0], 16) + base
        if start + 16 <= off < end: out[(off - start - 16) // 8] = p[6]
for i in range(max(out) + 1):
    print('%d\t%s' % (i, out.get(i, '?')))
