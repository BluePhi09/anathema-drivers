#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Aligns the string table of 64 bit Mach-O files to 8 bytes.  macOS 27's dyld refuses one that is not
("mis-aligned LINKEDIT string pool"), and llvm-install-name-tool leaves some that way.  The string table is the last
thing in an unsigned file, so it only has to move up by a few bytes.  usage: fix_linkedit.py FILE..."""
import struct
import sys


def fix(data):
    """the fixed bytes, or None if nothing needs doing"""
    if len(data) < 32 or struct.unpack_from('<I', data)[0] != 0xfeedfacf:
        return None
    off, symtab, linkedit = 32, None, None
    for _ in range(struct.unpack_from('<I', data, 16)[0]):
        cmd, size = struct.unpack_from('<II', data, off)
        if cmd == 0x2:
            symtab = off
        elif cmd == 0x19 and data[off + 8:off + 24].rstrip(b'\0') == b'__LINKEDIT':
            linkedit = off
        elif cmd == 0x1d:
            raise ValueError('signed file: align before signing')
        off += size
    if symtab is None or linkedit is None:
        return None
    stroff, strsize = struct.unpack_from('<II', data, symtab + 16)
    pad = -stroff % 8
    if not pad:
        return None
    fileoff, filesize = struct.unpack_from('<QQ', data, linkedit + 40)
    if not (fileoff <= stroff and stroff + strsize <= len(data) == fileoff + filesize):
        raise ValueError('the string table is not at the end of the file')
    out = bytearray(data[:stroff]) + bytes(pad) + data[stroff:]
    struct.pack_into('<I', out, symtab + 16, stroff + pad)
    struct.pack_into('<Q', out, linkedit + 48, filesize + pad)
    vmsize = struct.unpack_from('<Q', out, linkedit + 32)[0]
    struct.pack_into('<Q', out, linkedit + 32, max(vmsize, (filesize + pad + 0xfff) & ~0xfff))
    return bytes(out)


def main(paths):
    for path in paths:
        with open(path, 'rb') as f:
            out = fix(f.read())
        if out is not None:
            with open(path, 'r+b') as f:
                f.write(out)
            print('fix_linkedit: aligned', path)


if __name__ == '__main__':
    main(sys.argv[1:])
