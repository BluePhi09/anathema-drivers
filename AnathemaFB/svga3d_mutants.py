#!/usr/bin/env python3
# Takes one check at a time out of svga3d_check.h and wants svga3d_check_test.cpp to notice, with a printed FAIL.
# Use: svga3d_mutants.py EMPTY-FOLDER [compiler]. The unchanged file has to pass first.
# SPDX-License-Identifier: MIT
import os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
here = os.path.dirname(os.path.abspath(__file__)); out = sys.argv[1]; cxx = sys.argv[2] if len(sys.argv) > 2 else 'clang++'
src = open(here + '/svga3d_check.h').read()
def run(n, text):
    d = f'{out}/m{n}'; os.makedirs(d, exist_ok=True)
    open(d + '/svga3d_check.h', 'w').write(text)
    open(d + '/t.cpp', 'w').write(open(here + '/svga3d_check_test.cpp').read())
    c = subprocess.run([cxx, '-std=gnu++17', '-O0', '-w', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I' + d, '-I' + here, d + '/t.cpp', '-o', d + '/t'], capture_output=True, text=True)
    if c.returncode: return 'BUILD', c.stderr[:300]
    try: r = subprocess.run([d + '/t'], capture_output=True, text=True, timeout=300, env=dict(os.environ, ROUNDS='40'))
    except subprocess.TimeoutExpired: return 'TIME', ''
    f = [l for l in (r.stdout + r.stderr).splitlines() if 'FAIL ' in l or 'runtime error' in l or 'ERROR: AddressSanitizer' in l]
    return ('pass' if r.returncode == 0 else 'caught' if f else 'NO REASON'), (f[0][:150] if f else '')
M = []                                                   # (name, text)
def mut(name, a, b, i): M.append((name, src[:a] + b + src[b_end(a, i):]))
def b_end(a, i): return a + i
line = lambda p: src.count('\n', 0, p) + 1
start = src.index('template <class Host> struct S3Check')
# 1. every refusal: its condition never holds
for m in re.finditer(r'if \(((?:[^()]|\((?:[^()]|\((?:[^()]|\([^()]*\))*\))*\))*)\) (?:return no\(|no\(ANSVGA)', src[start:]):
    parts = re.split(r' \|\| ', m[1]) if not re.search(r'\([^()]*\|\|', m[1]) else [m[1]]
    p = start + m.start(1)
    for q in parts:
        M.append((f'line {line(p)}: without "{q}"', src[:p] + 'false' + src[p + len(q):])); p += len(q) + 4
# 2. every "condition || no(...)" in the helpers and commands: always true
for m in re.finditer(r'\|\| no\(ANSVGA_WHY_\w+\)', src[start:]):
    M.append((f'line {line(start + m.start())}: "{m[0]}" always lets through', src[:start + m.start()] + '|| true' + src[start + m.end():]))
# 3. each range/box/image/sub/buffer/elements call in a command
body = src.index('	bool command(')
for m in re.finditer(r'(?<![\w>.])(range|box|image|sub|buffer|elements|idOrNone|stage)\((?:[^()]|\((?:[^()]|\([^()]*\))*\))*\)', src[body:]):
    if src[body + m.start() - 5:body + m.start()] == 'bool ': continue
    M.append((f'line {line(body + m.start())}: without {m[0][:60]}', src[:body + m.start()] + 'true' + src[body + m.end():]))
# 4. references, undo, seq
for a, b in [('ref(o);\n		*s =', '*s ='), ('*u.s = u.was; unref(o);', '*u.s = u.was;'), ('*u.s = u.was; unref(o);', 'unref(o);'), ('unref(undo[i].was.o)', '(void)i'), ('S3Obj *bo = o->bo; host.dead(o); o = bo;', 'host.dead(o); o = nullptr;'),
             ('handle = o->id;', ''), ('if (o->bo) o->bo->seq = seq;', ''), ('c->cid = x->id;', ''), ('if (id >= x->need[t]) x->need[t] = id + 1;', ''), ('set(&x->shader[i], o, c->shid)', 'false'),
             ('host.release(c->page[t][p], S3_PAGE * sizeof(S3Slot));', ''), ('if (e == ~0u && b < layers) e = layers - b;', ''), ('if (c == ~0u && a < o->mips) c = o->mips - a;', '')]:
    assert src.count(a) == 1, a
    M.append((f'{a[:50]!r} -> {b[:30]!r}', src.replace(a, b)))
first = run('ok', src); print('unchanged:', *first)
if first[0] != 'pass': sys.exit(1)
with ThreadPoolExecutor(int(os.environ.get('JOBS', '6'))) as ex: res = list(ex.map(lambda t: run(t[0], t[1][1]), enumerate(M)))
bad = 0
for (name, _), (r, why) in zip(M, res):
    if r != 'caught': bad += 1; print(r, '|', name, why)
    elif os.environ.get('V'): print('caught |', name, '|', why)
print(f'{len(M)} mutants, {len(M) - bad} caught, {bad} not')
sys.exit(bad != 0)
