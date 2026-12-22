#!/usr/bin/env python3
"""Name the functions behind "net.summyt.anathema.nvclean + N" lines of a panic.

usage: whereis.py <NVClean binary of the same build> <offset> [offset ...]     (decimal as printed, or 0x...)
SPDX-License-Identifier: MIT
"""
import bisect
import struct
import sys

d = open(sys.argv[1], 'rb').read()
n, o, syms = struct.unpack_from('<I', d, 16)[0], 32, []
for _ in range(n):
    cmd, size = struct.unpack_from('<II', d, o)
    if cmd == 2:
        so, cnt, st, _ = struct.unpack_from('<IIII', d, o + 8)
        for i in range(cnt):
            x, t, sect, _, v = struct.unpack_from('<IBBHQ', d, so + 16 * i)
            if sect and not t & 0xe0:
                syms.append((v, d[st + x:d.index(0, st + x)].decode(errors='replace')))
    o += size
syms.sort()
for a in sys.argv[2:]:
    v = int(a, 0)
    i = bisect.bisect_right(syms, (v, '\xff')) - 1
    print('%s: %s + 0x%x' % (a, syms[i][1], v - syms[i][0]) if i >= 0 else '%s: ?' % a)
