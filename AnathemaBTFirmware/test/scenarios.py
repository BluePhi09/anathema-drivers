#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""One line per chip we can think of, from the names of the files: `scenarios.py DIR` (DIR: linux-firmware's intel/ibt-* and
rtl_bt/*, links included). maker, then key=value for model_set(); file= is what an Intel chip must get."""
import os, re, sys

D = sys.argv[1]
names = sorted(os.listdir(D))
def unpack(v):          # the inverse of pack(): (x & 0x0f000000) >> 16 | (x & 0xf) << 12 | (x & 0xff0) >> 4
    return (v & 0x0f00) << 16 | v >> 12 | (v & 0xff) << 4

for n in names:
    if n[:-4] + '-iml.sfi' in names:
        continue        # needs an intermediate loader first, which we do not have: refused
    b = open(f'{D}/{n}', 'rb').read()
    if m := re.fullmatch(r'ibt-hw-37\.(\d)\.(\w+)-fw-(\w+)\.(\w+)\.(\w+)\.(\w+)\.(\w+)\.bseq', n):
        v = [0, 0x37] + [int(x, 16) for x in m.groups()] + [0]
        print('intel', 'kind=7260 vid=0x8087', 'pid=0x07dc' if v[2] == 7 else 'pid=0x0a2a', 'version=' + bytes(v).hex(), f'file={D}/{n}')
    elif m := re.fullmatch(r'ibt-hw-37\.(\d)\.bseq', n):
        v = [0, 0x37, int(m[1]), 9, 9, 9, 9, 9, 9, 0]
        print('intel', 'kind=7260 vid=0x8087 pid=0x0a2a', 'version=' + bytes(v).hex(), f'file={D}/{n}')
    elif m := re.fullmatch(r'ibt-(11|12)-(\d+)\.sfi', n):
        v = [0, 0x37, int(m[1]), 1, 6, 1, 0, 0, 0, 0]
        print('intel', 'kind=8260 vid=0x8087 pid=0x0a2b', 'version=' + bytes(v).hex(), f'revid={m[2]}', f'file={D}/{n}')
    elif m := re.fullmatch(r'ibt-(17|18|19|20)-(\d+)-(\d+)\.sfi', n):
        v = [0, 0x37, int(m[1]), int(m[2]), 6, int(m[3]), 0, 0, 0, 0]
        print('intel', 'kind=8260 vid=0x8087 pid=0x0026', 'version=' + bytes(v).hex(), f'file={D}/{n}')
    elif m := re.fullmatch(r'ibt-(\w{4})-(\w{4})\.sfi', n):
        top, rf = unpack(int(m[1], 16)), unpack(int(m[2], 16))
        for sbe in (0, 1):
            print('intel', 'kind=tlv vid=0x8087 pid=0x0032', f'cnvi_top={top:#x} cnvr_top={rf:#x} cnvi_bt=0x173700 sbe={sbe}', f'file={D}/{n}')

chips = '''8723 b 6 rtl8723b|8723 d 8 rtl8723d|8821 a 6 rtl8821a|8821 c 8 rtl8821c|8761 a 6 rtl8761a|8761 b a rtl8761bu|1200 b 6 rtl8723a
8822 c a rtl8822cu|8822 b 7 rtl8822b|8852 a b rtl8852au|8852 b b rtl8852bu|8852 c c rtl8852cu|8851 b c rtl8851bu|8922 a c rtl8922au|8852 87 c rtl8852btu'''
for c in re.split(r'[|\n]', chips):
    lmp, rev, ver, name = c.split()
    for rom in range(8):
        print('rtl', f'kind=rtl vid=0x0bda pid=0x8771 lmp=0x{lmp} hci_rev=0x{rev} hci_ver=0x{ver} rom={rom}')
