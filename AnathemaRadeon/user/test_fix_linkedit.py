#!/usr/bin/env python3
# host test of fix_linkedit.py on a made-up two-command file
import struct
from fix_linkedit import fix

strings = b'\0_a\0'
head = 32 + 24 + 72
linkedit_off = head
stroff = linkedit_off + 4
seg = struct.pack('<II16sQQQQIIII', 0x19, 72, b'__LINKEDIT', 0x1000, 0x1000, linkedit_off, 4 + len(strings), 1, 1, 0, 0)
sym = struct.pack('<IIIIII', 2, 24, linkedit_off, 0, stroff, len(strings))
data = struct.pack('<IIIIIIII', 0xfeedfacf, 0, 0, 6, 2, 96, 0, 0) + sym + seg + b'\0' * 4 + strings
assert stroff % 8 == 4
out = fix(data)
new = struct.unpack_from('<I', out, 32 + 16)[0]
assert new % 8 == 0 and out[new:] == strings and len(out) == len(data) + 4
assert struct.unpack_from('<Q', out, 56 + 48)[0] == 4 + len(strings) + 4
assert fix(out) is None and fix(b'not a mach-o file, too short or not') is None
print('fix_linkedit: ok')
