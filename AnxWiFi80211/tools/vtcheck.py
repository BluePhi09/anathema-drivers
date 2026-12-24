#!/usr/bin/env python3
"""vtcheck.py OBJ CLASS TSV: compare the vtable our compiler emitted for CLASS (a subclass of the spec's class)
with the spec's slot table, slot by slot. Exit 1 on any mismatch.
  - a slot the spec marks pure must be ours (an override in CLASS);
  - a slot we override must have the same method name as the spec's slot;
  - every other slot must name exactly the spec's symbol, except SDK `_RESERVED` placeholders that 27.3 has
    since given real methods (the kext-collection linker fills those from the parent's vtable)."""
import subprocess, sys, re, os
obj, cls, tsv = sys.argv[1:4]
here = os.path.dirname(os.path.abspath(__file__))
mine = {}
for l in subprocess.run([sys.executable, os.path.join(here, 'vtdump.py'), obj, cls], capture_output=True, text=True, check=True).stdout.split('\n'):
    if l.strip():
        i, s = l.split('\t'); mine[int(i)] = s
spec = [l.rstrip('\n').split('\t') for l in open(tsv) if not l.startswith('#') and l.strip()]
def name_of(sym):
    m = re.match(r'__ZNK?(\d+)', sym)
    if not m: return None
    n = int(m.group(1)); rest = sym[m.end() + n:]
    m2 = re.match(r'(\d+)', rest)
    if rest.startswith(('D0', 'D1')): return '~'
    return rest[len(m2.group(1)):len(m2.group(1)) + int(m2.group(1))] if m2 else None
bad = filled = ours = 0
for r in spec:
    slot, ssym, sig = int(r[0]), r[3], r[4]
    m = mine.get(slot, '?')
    own = re.match(r'__ZNK?%d%s' % (len(cls), cls), m) is not None
    if ssym == '___cxa_pure_virtual':
        if not own: bad += 1; print('slot %d: spec pure (%s) but ours is %s' % (slot, sig, m))
        else: ours += 1
    elif own:
        ours += 1
        sn = sig.split('(')[0].strip()
        if sn.startswith('~'): sn = '~'
        if name_of(m) != sn: bad += 1; print('slot %d: we override %s, spec slot is %s' % (slot, m, sig))
    elif m != ssym:
        if '_RESERVED' in m: filled += 1
        else: bad += 1; print('slot %d: ours %s, spec %s' % (slot, m, ssym))
if len(mine) != len(spec): bad += 1; print('slot count: ours %d, spec %d' % (len(mine), len(spec)))
print('%s: %d slots, %d ours, %d reserved-in-SDK filled at link time, %d mismatches' % (cls, len(spec), ours, filled, bad))
sys.exit(1 if bad else 0)
