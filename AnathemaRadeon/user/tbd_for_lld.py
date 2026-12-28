#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# usage: tbd_for_lld.py SDK COPY   makes COPY, the same SDK without the targets ld64.lld does not know (arm64e.x1, in the
# macOS 27.3 SDK; seen with lld 18 and 22) in its text stubs. We only link x86_64, so nothing we use goes with them.
# SDK itself is only read: other builds may be using it at that moment.
import os, re, shutil, sys

X1 = r'arm64e\.x1-[a-z]+'
if len(sys.argv) != 3:
    sys.exit('usage: tbd_for_lld.py SDK COPY')
sdk, copy = map(os.path.realpath, sys.argv[1:3])
if os.path.exists(copy) or (copy + os.sep).startswith(sdk + os.sep):
    sys.exit(f'{copy}: must be a new folder outside the SDK')
part = copy + '.part'
shutil.rmtree(part, ignore_errors=True)
shutil.copytree(sdk, part, symlinks=True)
n = empty = 0
for root, _, files in os.walk(part):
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
os.rename(part, copy)
print(f'{n} stubs rewritten' + (f', {empty} lists with nothing but arm64e.x1 left as they were' if empty else ''))
