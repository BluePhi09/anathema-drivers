#!/usr/bin/env python3
"""Set the symbol count of one kext in an Anathema kernel collection (xkc.bin) to 0, in place.

usage: kc_nosyms.py <collection> <bundle id>

During a panic xnu looks up the name of every return address in the kext's symbol table. In the collection that table
is not where the kext's header says, so the lookup faults again and the rest of the backtrace is lost. With no symbols
the kernel prints "<bundle id> + <offset>" instead; tools/whereis.py turns the offset into a function. Nothing at run
time uses the table: the collection is already linked. Only this kext's header changes.
SPDX-License-Identifier: MIT
"""
import struct
import sys

MH_KEXT_BUNDLE, LC_SEGMENT_64, LC_SYMTAB = 11, 0x19, 0x2
path, bundle = sys.argv[1], sys.argv[2].encode() + b'\0'
d = bytearray(open(path, 'rb').read())

found = []
i = d.find(b'\xcf\xfa\xed\xfe')
while i >= 0:
    ftype, n, size = struct.unpack_from('<III', d, i + 12)
    if ftype == MH_KEXT_BUNDLE and n < 64 and size < 0x8000:
        o, lo, hi, symtab = i + 32, None, 0, None
        for _ in range(n):
            cmd, cs = struct.unpack_from('<II', d, o)
            if cmd == LC_SEGMENT_64:
                va, vs = struct.unpack_from('<QQ', d, o + 24)
                seg = bytes(d[o + 8:o + 24]).rstrip(b'\0')
                if seg == b'__TEXT':
                    lo = va
                if seg != b'__LINKEDIT':
                    hi = max(hi, va + vs)
            elif cmd == LC_SYMTAB:
                symtab = o
            o += cs
        # the image that holds the bundle id (its kmod_info)
        if lo is not None and symtab and d.find(bundle, i, i + hi - lo) >= 0:
            found.append((i, symtab))
    i = d.find(b'\xcf\xfa\xed\xfe', i + 4)
if len(found) != 1:
    sys.exit('%d images with the id %s in %s' % (len(found), sys.argv[2], path))
at, q = found[0]
print('%s at 0x%x: %d symbols hidden from the panic lookup' % (sys.argv[2], at, struct.unpack_from('<I', d, q + 12)[0]))
with open(path, 'r+b') as f:
    f.seek(q + 12)
    f.write(b'\0\0\0\0')
