#!/usr/bin/env python3
# Takes one check at a time out of svga3d_check.h and wants svga3d_check_test.cpp to notice, with a printed FAIL.
# Use: svga3d_mutants.py EMPTY-FOLDER [compiler]. The unchanged file has to pass first.
# SPDX-License-Identifier: MIT
import os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
here = os.path.dirname(os.path.abspath(__file__)); out = sys.argv[1]; cxx = sys.argv[2] if len(sys.argv) > 2 else 'clang++'
src = open(here + '/svga3d_check.h').read()
ALONE = '>= ~0u /* each wait alone */) isLost("no answer");'      # the test leaves out what only the shared silence can do
def run(n, text, name='svga3d_check', header=None):
    d = f'{out}/m{n}'; os.makedirs(d, exist_ok=True)
    open(d + f'/{header or name}.h', 'w').write(text)
    if header: open(d + f'/{name}.h', 'w').write(obj)
    open(d + '/t.cpp', 'w').write(open(here + f'/{name}_test.cpp').read())
    c = subprocess.run([cxx, '-std=gnu++17', '-O0', '-w', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I' + d, '-I' + here, d + '/t.cpp', '-o', d + '/t'], capture_output=True, text=True)
    if c.returncode: return 'BUILD', c.stderr[:300]
    try: r = subprocess.run([d + '/t'], capture_output=True, text=True, timeout=300, env=dict(os.environ, ROUNDS='40', **({'ALONE': '1'} if ALONE in text else {})))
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
# 5. the card's report (tested by svga3d_objects_test.cpp; the changed header lies beside it)
for a, b in [('v == ~0u ? 0 : v < most ? v : most', 'v < most ? v : most'), ('v == ~0u ? 0 : v < most ? v : most', 'v == ~0u ? 0 : v'), ('r.caps2 == ~0u || ', ''), ('!r.mobMax || ', ''), ('r.mobMax == ~0u || ', ''),
             ('top(SVGA3D_DEVCAP_3D, 1) != 1 || ', ''), (' || top(SVGA3D_DEVCAP_DXCONTEXT, 1) != 1', ''), ('if (!kb || kb == ~0u) return false;', ''), ('top(SVGA3D_DEVCAP_DX_MAX_VERTEXBUFFERS, SVGA3D_DX_MAX_VERTEXBUFFERS)', '32'),
             ('top(SVGA3D_DEVCAP_DX_MAX_CONSTANT_BUFFERS, SVGA3D_DX_MAX_CONSTBUFFERS)', '16'), ('l->memory / 2 - 1 < r.mobMax ? l->memory / 2 - 1 : r.mobMax', 'r.mobMax'), ('l->memory / 2 - 1 < r.mobMax ? l->memory / 2 - 1 : r.mobMax', 'l->memory / 2 - 1'),
             ('l->memory / 2 - 1 < r.mobMax ? l->memory / 2 - 1', 'l->memory / 2 < r.mobMax ? l->memory / 2'), ('return l->vb && ', 'return ')]:
    assert src.count(a) == 1, a
    M.append((f'report: {a[:60]!r} -> {b[:30]!r}', src.replace(a, b), 'svga3d_objects', 'svga3d_check'))
# 6. making objects: every refusal and every way back
obj = open(here + '/svga3d_objects.h').read()
for m in re.finditer(r'if \(((?:[^()]|\((?:[^()]|\([^()]*\))*\))*)\) (?:return|\{)', obj):
    if obj[m.start(1):m.end(1)] in ('r == S3_OK',): continue
    M.append((f'objects line {obj.count(chr(10), 0, m.start()) + 1}: without "{m[1]}"', obj[:m.start(1)] + 'false' + obj[m.end(1):], 'svga3d_objects'))
for a, b in [('h.unid(S3_BO, o->id);', ''), ('h.unpages(p); h.uncharge(bytes);', 'h.uncharge(bytes);'), ('h.unpages(p); h.uncharge(bytes);', 'h.unpages(p);'), ('h.strand(bytes); ', ''), ('if (r != S3_LOST) h.unid', 'h.unid'),
             ('if (r != S3_LOST) h.unid(S3_SURFACE, o->id);', ''), ('if (e == S3_LOST) r = e;', ''), ('if (e == S3_REFUSED) return r;', 'if (e == S3_REFUSED) r = S3_LOST;'),
             ('		const uint64_t now = h.done();\n		if (h.refused(number)) return S3_REFUSED;\n', '		if (h.refused(number)) return S3_REFUSED;\n		const uint64_t now = h.done();\n'), ('!lim.surface', '')][:-1]:
    assert obj.count(a) == 1, a
    M.append((f'objects: {a[:50]!r} -> {b[:30]!r}', obj.replace(a, b), 'svga3d_objects'))
# 7. waits: each one counts the ms its naps took, not the naps
card = open(here + '/svga3d_card.h').read()
for text, name in ((obj, 'svga3d_objects'), (card, 'svga3d_card')):
    waits = list(re.finditer(r'still \+= [^;]*;', text)); assert len(waits) >= 2, name
    for m in waits:
        call = re.search(r'\w+\.nap\(\w*\)', m[0])
        new = text[:m.start()] + (call[0] + '; ' if call else '') + 'still++;' + text[m.end():]
        # with work under way the card's shared silence ends a wait at the same moment: each wait's own count is tried without it
        new = new.replace('>= S3_WAIT_MS) isLost("no answer");', ALONE)
        M.append((f'{name} line {text.count(chr(10), 0, m.start()) + 1}: counts naps, not ms', new, name))
for a, b in [('>= S3_WAIT_MS) isLost("no answer");', '>= ~0u) isLost("no answer");'), ('if (done != was || done == sent) quiet = 0;', 'if (done == sent) quiet = 0;'),
             ('gap < S3_NAP_MOST ? (uint32_t)gap : (uint32_t)S3_NAP_MOST', '(uint32_t)gap')]:
    assert card.count(a) == 1, a
    M.append((f'card: {a[:50]!r} -> {b[:30]!r}', card.replace(a, b), 'svga3d_card'))
first = run('ok', src); print('unchanged:', *first)
second = run('ok2', obj, 'svga3d_objects'); print('unchanged objects:', *second)
third = run('ok3', card, 'svga3d_card'); print('unchanged card:', *third)
fourth = run('ok4', card.replace('>= S3_WAIT_MS) isLost("no answer");', ALONE), 'svga3d_card'); print('each wait alone:', *fourth)
if not first[0] == second[0] == third[0] == fourth[0] == 'pass': sys.exit(1)
with ThreadPoolExecutor(int(os.environ.get('JOBS', '6'))) as ex: res = list(ex.map(lambda t: run(t[0], *t[1][1:]), enumerate(M)))
bad = 0
for (name, *_), (r, why) in zip(M, res):
    if r != 'caught': bad += 1; print(r, '|', name, why)
    elif os.environ.get('V'): print('caught |', name, '|', why)
print(f'{len(M)} mutants, {len(M) - bad} caught, {bad} not')
sys.exit(bad != 0)
