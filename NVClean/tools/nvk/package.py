#!/usr/bin/env python3
"""package.py licences BUILD MESA RUST DIR [LIBRARY]   which licences the files have that the driver was compiled from (ninja's own record of what the
                                          compilers read), and their texts into DIR. Ends with an error at a file whose licence is not
                                          known here, or that is GPL only. RUST -: no Rust in it. LIBRARY: another driver of Mesa than NVK
package.py files PKG [COMPONENT]                      the installed files as JSON, for an updater: path, sha256, size, mode, owner, cdhash

SPDX-License-Identifier: MIT"""
import hashlib, json, os, re, shutil, struct, subprocess, sys

# Texts instead of an SPDX line, as they stand in Mesa's files
TEXTS = [
    ('MIT', r'Permission is hereby granted, free of charge, to any person obtaining a copy'),
    ('MIT', r'\bLicense: MIT\b|MIT [Ll]icen[sc]e|[Ll]icensed under (the )?MIT'),
    ('Apache-2.0', r'Licensed under the Apache License, Version 2\.0'),
    ('BSL-1.0', r'Boost Software License'),
    ('BSD-3-Clause', r'Redistribution and use in source and binary forms(.|\n)*(Neither the name|names? of)'),
    ('BSD-2-Clause', r'Redistribution and use in source and binary forms'),
    ('HPND-sell-variant', r'Permission to use, copy, modify, distribute, and sell this software and its documentation for any purpose is hereby granted without fee'),
    ('SGI-B-2.0', r'SGI Free Software (B License|License B),? Version 2\.0'),
    ('public domain', r'[Pp]ublic domain|No copyright claimed on this file'),
]
# What a file may be under to go into the driver. "WITH Linux-syscall-note": the kernel's interface headers, which any program may use.
FINE = {'MIT', 'Apache-2.0', 'BSL-1.0', 'BSD-2-Clause', 'BSD-3-Clause', 'ISC', 'CC0-1.0', 'Zlib', 'Unlicense', 'Unicode-DFS-2016', 'public domain', 'SGI-B-2.0', 'HPND-sell-variant',
        'GPL-2.0 WITH Linux-syscall-note', 'GPL-2.0-only WITH Linux-syscall-note', 'Apache-2.0 WITH LLVM-exception'}
# Files that name no licence, looked at by hand for Mesa 41b693e: a new one stops the build. Mesa's docs/license.rst: MIT, unless a file says otherwise.
MESA = 'MIT (Mesa as a whole, no line in the file)'
BY_HAND = {'src/util/blake3/': 'CC0-1.0 OR Apache-2.0'}  # BLAKE3 1.8.2, its own LICENSE files upstream
for d, names in {
    'bin': 'git_sha1_gen.py',
    'src/compiler/libcl': 'stdalign.h stdbool.h stddef.h',
    'src/compiler/nir': 'nir_inline_helpers.h nir_shader_bisect.c',
    'src/nouveau/compiler': 'nak/sm30_instr_latencies.rs ' + ' '.join(f'latencies/sm100/{r}_{k}.csv' for r in ('pred', 'reg', 'upred', 'ureg') for k in ('raw', 'war', 'waw')),
    'src/nouveau/drm/nvif': 'cl0080.h class.h ioctl.h',
    'src/nouveau/headers': 'class_parser.py nv_device_info.h nv_push.c nv_push.h nv_push_class_dump_h.py nvtypes.h util.py',
    'src/nouveau/nil': 'cbindgen.toml',
    'src/nouveau/vulkan': '00-nvk-defaults.conf rust/cbindgen.toml',
    'src/nouveau/winsys': 'nouveau_bo.h nouveau_context.h nouveau_device.c nouveau_device.h nouveau_private.h',
    'src/util': '00-mesa-defaults.conf shader_stats.xml format/u_format.yaml format/u_format_etc.c',
    'src/vulkan': 'runtime/vk_graphics_state.c util/vk_extensions.py',
    # hasvk, Mesa 6ba18df: lists of chips, registers and counters, and one small file of Intel's
    'include/pci_ids': 'crocus_pci_ids.h i915_pci_ids.h iris_pci_ids.h',
    'src/intel/common': 'intel_debug_identifier.c intel_debug_identifier.h',
    'src/intel/compiler/gen': 'pre_xe.json xe.json',
    'src/intel/dev': 'mesa_defs.json',
    'src/intel/genxml': ' '.join(f'{g}.xml' for g in 'gen40 gen45 gen50 gen60 gen70 gen75 gen80 gen90 gen110 gen120 gen125 gen125_rt xe2 xe2_rt xe3 xe3_rt xe3p xe3p_rt'.split()),
    'src/intel/perf': ' '.join(f'oa-{g}.xml' for g in ('acmgt1 acmgt2 acmgt3 adl arlgt1 arlgt2 bdw bmg bxt cflgt2 cflgt3 chv dg1 ehl glk hsw icl kblgt2 kblgt3 lnl mtlgt2 mtlgt3 ptl rkl '
                                                       'sklgt2 sklgt3 sklgt4 tglgt1 tglgt2').split()),
    'src/intel/vulkan_hasvk': '00-hasvk-defaults.conf',
}.items():
    BY_HAND.update({f'{d}/{n}': MESA for n in names.split()})
BY_HAND['src/intel/isl/isl_format_layout.csv'] = 'MIT'  # the whole text is there, with other line ends


def licence(path):
    t = open(path, 'rb').read(200000).decode('latin-1')
    m = re.search(r'SPDX-License-Identifier:\s*\(?([^*\n]+?)\)?\s*(\*/|-->|#|$)', t, re.M)
    if m:
        return m.group(1).strip()
    head = re.sub(r'\n[ \t]*(\*|//|#|;)*[ \t]*', ' ', t[:12000])
    return next((n for n, p in TEXTS if re.search(p, head)), None)


def fine(spdx):
    if spdx == MESA:
        return True
    return any(a.strip(' ()') in FINE for a in re.split(r'\bOR\b|/', spdx)) if ' AND ' not in spdx else all(fine(x) for x in spdx.split(' AND '))


def licences(build, mesa, rust, out, target='src/nouveau/vulkan/libvulkan_nouveau.dylib'):
    build, mesa = os.path.realpath(build), os.path.realpath(mesa)
    ninja = lambda *a: subprocess.run(['ninja', '-C', build, *a], check=True, capture_output=True, text=True).stdout.splitlines()
    inputs = {l.strip() for l in ninja('-t', 'inputs', target)}
    read, use = set(inputs), False
    for l in ninja('-t', 'deps'):
        if not l.startswith(' '):
            use = l.split(':')[0] in inputs
        elif use and l.strip():
            read.add(l.strip())
    count, bad, crates = {}, [], set()
    for p in sorted({os.path.realpath(os.path.join(build, f)) for f in read}):
        # the sources of Mesa; what the build made of them has their licence, headers of the system and of Rust are not part of the driver
        if not p.startswith(mesa + '/') or not os.path.isfile(p):
            continue
        r = os.path.relpath(p, mesa)
        if r.startswith('subprojects/'):
            crates.add(r.split('/')[1])
            continue
        l = licence(p) or BY_HAND.get(r) or next((v for k, v in BY_HAND.items() if k.endswith('/') and r.startswith(k)), None)
        count.setdefault(l, []).append(r)
        if l and l.startswith('BSD-') and not p.endswith('.h') or l == 'BSD-2-Clause':  # these want their notice beside the binary
            m = re.search(r'/\*(?:(?!\*/).)*Redistribution(?:(?!\*/).)*\*/', open(p, encoding='utf-8').read(), re.S)
            with open(os.path.join(out, f'mesa-{os.path.basename(p)}.txt'), 'w') as f:
                f.write(m.group(0) + '\n')
        if l == 'HPND-sell-variant':
            m = re.search(r'/\*(?:(?!\*/).)*Permission to use, copy(?:(?!\*/).)*\*/', open(p, encoding='utf-8').read(), re.S)
            with open(os.path.join(out, f'mesa-{os.path.basename(p)}.txt'), 'w') as f:
                f.write(m.group(0) + '\n')
        if not l or not fine(l):
            bad.append(f'{r}: {l}')
    for c in sorted(crates):
        d = os.path.join(mesa, 'subprojects', c)
        texts = [n for n in sorted(os.listdir(d)) if re.match(r'(LICEN[SC]E|COPYING|UNLICENSE)', n)]
        name = re.search(r'^license\s*=\s*"([^"]+)"', open(os.path.join(d, 'Cargo.toml')).read(), re.M).group(1) if os.path.exists(os.path.join(d, 'Cargo.toml')) else None
        count.setdefault(f'{name} (crate)', []).append(c)
        if not name or not fine(name) or not texts:
            bad.append(f'crate {c}: {name}, texts {texts}')
        for t in texts:
            shutil.copyfile(os.path.join(d, t), os.path.join(out, f'crate-{c}-{t}'))
    print('files the driver was compiled from, by licence:')
    for l, fs in sorted(count.items(), key=lambda x: (x[0] is not None, -len(x[1]))):
        print(f'{len(fs):6} {l}' + (': ' + ' '.join(fs) if len(fs) <= 40 or not l else ''))
    with open(os.path.join(out, 'mesa-license.rst'), 'wb') as f:
        f.write(open(os.path.join(mesa, 'docs/license.rst'), 'rb').read())
    for n in ('MIT', 'Apache-2.0', 'BSL-1.0', 'SGI-B-2.0'):
        shutil.copyfile(os.path.join(mesa, 'licenses', n), os.path.join(out, f'mesa-{n}'))
    for n in ('COPYRIGHT', 'LICENSE-MIT', 'LICENSE-APACHE') if rust != '-' else ():
        shutil.copyfile(os.path.join(rust, n), os.path.join(out, f'rust-{n}'))
    if bad:
        sys.exit('not known, or not allowed:\n  ' + '\n  '.join(bad))


def cdhash(b):
    if b[:4] != b'\xcf\xfa\xed\xfe':
        return None
    at = 32
    for _ in range(struct.unpack_from('<I', b, 16)[0]):
        cmd, size = struct.unpack_from('<II', b, at)
        if cmd == 0x1d:  # LC_CODE_SIGNATURE
            off = struct.unpack_from('<I', b, at + 8)[0]
            for i in range(struct.unpack_from('>I', b, off + 8)[0]):
                kind, o = struct.unpack_from('>II', b, off + 12 + 8 * i)
                if kind == 0:
                    n = struct.unpack_from('>I', b, off + o + 4)[0]
                    assert b[off + o + 37] == 2, 'the code directory is not SHA-256'
                    return hashlib.sha256(b[off + o:off + o + n]).hexdigest()[:40]
        at += size
    sys.exit('a Mach-O file without a signature')


def files(pkg, component='nvk'):
    out = []
    for d, _, fs in os.walk(pkg):
        for f in fs:
            p = os.path.join(d, f)
            b = open(p, 'rb').read()
            e = {'path': '/' + os.path.relpath(p, pkg), 'sha256': hashlib.sha256(b).hexdigest(), 'size': len(b), 'mode': f'{os.stat(p).st_mode & 0o7777:o}', 'owner': '0:0', 'component': component}
            if (c := cdhash(b)):
                e['cdhash'] = c
            out.append(e)
    print('[\n' + ',\n'.join('  ' + json.dumps(e) for e in sorted(out, key=lambda e: e['path'])) + '\n]')


if __name__ == '__main__':
    if sys.argv[1:2] == ['licences'] and len(sys.argv) in (6, 7):
        licences(*sys.argv[2:])
    elif sys.argv[1:2] == ['files'] and len(sys.argv) in (3, 4):
        files(*sys.argv[2:])
    else:
        sys.exit(__doc__)
