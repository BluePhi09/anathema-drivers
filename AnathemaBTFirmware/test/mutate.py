#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Mistakes put into the core one by one; the host test has to notice each. mutate.py FIRMWARE [jobs]; ONLY=mtk or ONLY=qca: that maker's alone"""
import os, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
C, I, R, T, Q = 'btfw.c', 'btfw_intel.c', 'btfw_rtl.c', 'btfw_mtk.c', 'btfw_qca.c'
M = [
    (C, 'b->evt_len > want', 'b->evt_len > want + 1'),
    (C, ' && btfw_le16(b->evt + 3) == opcode', ''),
    (C, 'if (vendor && b->evt[0] == 0xff)', 'if (vendor && b->evt[0] == 0xfe)'),
    (C, 'if (now >= end)', 'if (0)'),
    (C, 'product == 0x07dc || ', ''),
    (I, 'i + l > len', 'i + l > len + 1'),
    (I, '(x & 0xf) << 12', '(x & 0xf) << 11'),
    (I, 'if (v[9] > 0)', 'if (v[9] > 0x40)'),
    (I, 'if (hw[4] == 0x23)', 'if (hw[4] == 0x24)'),
    (I, 'if (v[BOOT_PARAMS_CCE])', 'if (0)'),
    (I, 'cce || sbe > 1', 'cce'),
    (I, 'image != 1 || cce', 'image != 1'),
    (I, 'if (image == 3)', 'if (image == 2)'),
    (I, 'manufacturer(b, 0, r ? 2 : 0)', 'manufacturer(b, 0, 0)'),
    (I, 'manufacturer(b, 0, 1);  ', 'manufacturer(b, 0, 0);  '),
    (I, ' || memcmp(b->evt + 2, e + 2, n - 2)', ''),
    (I, 'len - i - 3 < p[i + 2]', '0'),
    (I, 'len - i - 4 < p[i + 3]', '0'),
    (I, 'b->files[0], &p, &len) || !len || bseq(b, p, len, false) < 0', 'b->files[0], &p, &len)'),
    (I, 'btfw_le16(in + 3) == 0xfc09 && in[5]', '0'),
    (I, '*body = RSA_LEN + ECDSA_LEN;', '*body = RSA_LEN;'),
    (I, 'if (len - i - 3 < fw[i + 2])', 'if (0)'),
    (I, 'return boot ? 0 : -1;', '*boot_param = boot ? *boot_param : 0; return 0;'),
    (I, 'btfw_le16(fw + i) == 0xfc0e && fw[i + 2] >= 4', 'btfw_le16(fw + i) == 0xfc0e'),
    (I, '{ 388, 2, 128 }', '{ 384, 2, 128 }'),
    (I, '{ 868, 2, 96 }', '{ 868, 3, 96 }'),
    (I, 'if (ready && ready % 4 == 0)', 'if (ready)'),
    (I, 'uint8_t reset[8] = { 0, 0, 0, 1,', 'uint8_t reset[8] = { 0, 0, 1, 1,'),
    (I, 'n = vendor_event(b, 0x02, BTFW_CMD_MS);', 'n = 0;'),
    (I, 'send_ddc(b, p, len) < 0', 'send_ddc(b, p, len) < -1'),
    (I, 'if (n > 255 || n > len - i)', 'if (n > 255)'),
    (R, '{ 0x8761, 0x0b, 0x0a, false, false, "rtl8761bu"', '{ 0x8761, 0x0b, 0x0a, false, false, "rtl8761a"'),
    (R, 'true,  "rtl8822b"', 'false, "rtl8822b"'),
    (R, 'case 3: case 14: return 0x8761;', 'case 3: return 0x8761; case 14: return 0x8822;'),
    (R, 'p < header + n)', 'p + 300 < header + n)'),
    (R, 'n > len - o', '0'),
    (R, 'if (n < 4 || o > len', 'if (o > len'),
    (R, 'memcpy(p + n - 4, fw + 8, 4);', 'memcpy(p + n - 4, fw + o + n - 4, 4);'),
    (R, 'if (len < V1_HEADER + 8u * (size_t)num)', 'if (0)'),
    (R, 'if (n > end - p)', 'if (0)'),
    (R, 'if (sl > send - s)', 'if (0)'),
    (R, '(prio < 0 || pr == prio)', '(prio < 0 || pr == 255 - prio)'),
    (R, 'out += n; ', 'out += n - n % 2; '),
    (R, 'what != 1 && what != 2', 'what != 1'),
    (R, 'if (v[1]) {', 'if (0) {'),
    (R, 'i += PIECE) {', 'i += PIECE - 1) {'),
    (R, 'index == 0x7f ? 1', 'index == 0x7f ? 0'),
    (R, 'bool last = len - i < PIECE;', 'bool last = len - i <= PIECE;'),
    (R, 'if (e != 2 || r[0])', 'if (e != 2)'),
    (R, '	b->ops->release(patch, room);\n', ''),
    (R, 'kind || lmp != b->lmp_subversion', 'kind'),
    (T, 'a[3] == op)', 'a[3])'),
    (T, 'n >= 7 && ', ''),
    (T, 'a[1] == n - 2 && ', ''),
    (T, 'b->ops->now_ms(b->ctx) >= end', 'b->ops->now_ms(b->ctx) >= end + 100000'),
    (T, ' && (version & 0xff) <= 1', ''),
    (T, 'id == 0x7961 && !first', 'id == 0x7961'),
    (T, 'flavor & 0x80', 'flavor & 0x40'),
    (T, '!file || !b->ops->known(b->ctx, file)', '!file'),
    (T, ' || n > SECTIONS_MAX', ''),
    (T, 'len < HEADER + GLOBAL + (size_t)n * MAP', '0'),
    (T, 'at > len || ', ''),
    (T, ' || size > len - at', ''),
    (T, 'r < 0 || r == HAVE)', 'r < 0)'),
    (T, 'if (r != HAVE_BUSY)', 'if (1)'),
    (T, 'if (i == 19)', 'if (i == 1 << 20)'),
    (T, 'left == n ? 3 : 2', '2'),
    (T, 'first ? 1 : left', 'first ? 2 : left'),
    (T, 'if (btfw_le32(map + MAP_SPEC + 4))', 'if (1)'),
    (T, 'uput(b, REG_RST_V3, v | 1)', '0'),
    (T, 'uput(b, REG_RST, v | 1)', '0'),
    (T, 'r = wmt(b, OP_FUNC, 0, &on, 1);', 'r = on - 1;'),
    (T, 'if (r > 0) {', 'if (r > 9) {'),
    (T, 'r = m >= 1 && !state[0] ? 0 : -1;', 'r = -1;'),
    (T, 'a[7] != 4 || a[8] != 4 : a[6]', 'a[6] : a[6]'),
    (T, '\t\tsubsystem_reset(b);\n', '\t\tif (r == 12345)\n\t\t\tsubsystem_reset(b);\n'),
    (C, 'b->maker == BTFW_INTEL || b->maker == BTFW_REALTEK) &&', '1) &&'),
    (Q, 'b->release > 1', 'b->release > 2'),
    (Q, 'have && !memcmp(last, to, len)', 'have'),
    (Q, 'if (n != (int)len) {', 'if (n < 0) {'),
    (Q, '{ 26, 40, 19 }', '{ 40, 26, 19 }'),
    (Q, 'v[VERSION_CLOCK] < sizeof mhz ? mhz[v[VERSION_CLOCK]] : 0', 'mhz[v[VERSION_CLOCK] % 3]'),
    (Q, 'b->ops->known(b->ctx, b->files[0]) && ', ''),
    (Q, ' && b->ops->known(b->ctx, b->files[1])', ''),
    (Q, 'btfw_le32(v + 4)', 'btfw_le32(v + 8)'),
    (Q, '\t\t} while (n == (int)l && at < len);', '\t\t} while (at < len);'),
    (Q, 'if (n == HEAD)\n', ''),
    (Q, 'if (l && n == (int)l)', 'if (1)'),
    (Q, 'len - at < PIECE ? len - at : PIECE', 'len - at < PIECE + 4 ? len - at : PIECE + 4'),
    (Q, 'plen <= HEAD + 8', 'plen <= HEAD - 8'),
    (Q, 'slen <= HEAD)', 'slen < HEAD)'),
    (Q, 'if (rom != b->chip)', 'if (0)'),
    (Q, 'build <= b->build', 'build < b->build'),
    (Q, 'if (!(state & STATE_PATCHED))', 'if (1)'),
    (Q, 'if (send(b, b->files[0], patch, plen))', 'if (send(b, b->files[0], patch, plen) == 7)'),
    (Q, 'if (send(b, b->files[1], settings, slen))', 'if (send(b, b->files[1], settings, slen) == 7)'),
    (Q, '(state & STATE_MODE) == STATE_NORMAL || ', ''),
    (Q, 'STATE_MODE = 0x3f', 'STATE_MODE = 0x7f'),
    (Q, 'if (tell(b, REQ_FINISH) < 0)', 'if (0)'),
    (Q, '!ready && i < 3', '!ready && i < 1'),
]
ONLY = [i for i, m in enumerate(M) if os.environ.get('ONLY', '') in ('', m[0][5:8])]

def one(i):
    f, a, b = M[i]
    d = tempfile.mkdtemp(prefix='btfw-mut-')
    try:
        shutil.copytree(os.path.dirname(HERE), d + '/k', ignore=shutil.ignore_patterns('*.kext', '*.o'))
        s = open(f'{d}/k/{f}').read()
        if s.count(a) != 1:
            return i, 'NOT APPLICABLE'
        open(f'{d}/k/{f}', 'w').write(s.replace(a, b))
        try:
            r = subprocess.run(['nice', '-n', '19', f'{d}/k/test/run.sh', sys.argv[1]], capture_output=True, text=True, errors='replace', timeout=900)
        except subprocess.TimeoutExpired:
            return i, 'caught (never ends)'
        if 'error:' in r.stderr and 'runtime error' not in r.stderr and 'Sanitizer' not in r.stderr:
            return i, 'DOES NOT COMPILE'
        return i, 'caught' if r.returncode else 'MISSED'
    finally:
        shutil.rmtree(d)

if __name__ == '__main__':
    os.environ.setdefault('ASAN_OPTIONS', 'halt_on_error=1')
    bad = 0
    with ThreadPoolExecutor(int(sys.argv[2]) if len(sys.argv) > 2 else 4) as p:
        for i, r in p.map(one, ONLY):
            if not r.startswith('caught'):
                bad += 1
                print(f'{r}: {M[i][0]}: {M[i][1]!r} -> {M[i][2]!r}')
    print(f'{len(ONLY) - bad} of {len(ONLY)} caught')
    sys.exit(bad != 0)
