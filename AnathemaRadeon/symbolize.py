#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Names the kext frames of a panic backtrace: symbolize.py KEXT.map LOAD_ADDRESS < serial.log
# KEXT.map: build.py's OUT/AnathemaRadeon.map (llvm-nm of the kext); LOAD_ADDRESS: the kext's line in the
# collection's map (xkc*.raw.map / the link log), e.g. 0xffffff8003178000. Only addresses inside the kext are named.
import bisect, re, sys

syms = []
for l in open(sys.argv[1]):
    a, n = l.split(None, 1)
    syms.append((int(a, 16), n.strip()))
syms.sort()
addrs = [a for a, _ in syms]
load = int(sys.argv[2], 16)
for line in sys.stdin:
    line = line.rstrip('\n')
    out = line
    for m in re.finditer(r'0x(ffffff[0-9a-f]{10})', line):
        off = int(m.group(1), 16) - load
        if 0 <= off < (1 << 28):
            i = bisect.bisect_right(addrs, off) - 1
            if i >= 0:
                out += f'   <{syms[i][1]}+{off - syms[i][0]:#x}>'
    print(out)
