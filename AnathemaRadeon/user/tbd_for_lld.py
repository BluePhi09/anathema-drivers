#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# usage: tbd_for_lld.py SDK   removes the targets ld64.lld does not know (arm64e.x1, in the macOS 27.3 SDK; seen with lld
# 18 and 22) from the SDK's text stubs, in place. We only link x86_64, so nothing we use goes with them.
import os, re, sys

X1 = r'arm64e\.x1-[a-z]+'
n = empty = 0
for root, _, files in os.walk(sys.argv[1]):
    for f in files:
        p = os.path.join(root, f)
        if not f.endswith('.tbd') or os.path.islink(p):
            continue
        with open(p) as h:
            s = h.read()
        t = re.sub(X1 + r'\s*,\s*', '', s)
        t = re.sub(r',\s*' + X1 + r'(?=\s*\])', '', t)
        empty += len(re.findall(r'\[\s*' + X1 + r'\s*\]', t))
        if t != s:
            with open(p, 'w') as h:
                h.write(t)
            n += 1
print(f'{n} stubs rewritten' + (f', {empty} lists with nothing but arm64e.x1 left as they were' if empty else ''))
