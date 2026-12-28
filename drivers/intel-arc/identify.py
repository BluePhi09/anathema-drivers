#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Linux display inventory. No root, PCI configuration reads or register access."""
from pathlib import Path
import json
def read(p):
    try:
        return p.read_text().strip()
    except OSError:
        return ''
def inventory(root):
    for p in sorted(root.iterdir()):
        if not read(p/'class').startswith('0x03') or read(p/'vendor')!='0x8086':
            continue
        device=read(p/'device').removeprefix('0x')
        family={'56a5':'DG2 A380','7d55':'Meteor Lake Arc'}.get(device,'outside probe scope')
        sizes={}
        for i,line in enumerate(read(p/'resource').splitlines()[:6]):
            first,last,flags=[int(n,16) for n in line.split()]
            if flags & 0x200 and last>first:
                sizes[str(i)]=last-first+1
        yield dict(pci='8086:'+device, family=family, revision=read(p/'revision'),
                   boot_vga=read(p/'boot_vga'), bar_bytes=sizes,
                   driver=(p/'driver').resolve().name if (p/'driver').exists() else None)
if __name__=='__main__':
    print(json.dumps(list(inventory(Path('/sys/bus/pci/devices'))),indent=2))
