#!/usr/bin/env python3
"""A folder with exactly the Debian packages of debian.lock, to build NVK in (build.sh). No root rights, no Debian needed.

rootfs.py make DIR DL    unpacks them into DIR; downloads go to DL. Every package is checked against its SHA-256.
rootfs.py lock           writes debian.lock again: WANTED below and what they depend on, as snapshot.debian.org had it on DATE.
                         A new lock is a new compiler and so other bytes: build twice and test on a card before it goes in.

The packages' own install scripts are not run: compilers and Python do not need them. SPDX-License-Identifier: MIT"""
import concurrent.futures, hashlib, io, lzma, os, re, subprocess, sys, tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
LOCK = os.path.join(HERE, 'debian.lock')
DATE = '20261220T000000Z'
SNAP = 'https://snapshot.debian.org/archive/debian'
WANTED = '''base-files bash tar gzip xz-utils coreutils dash findutils grep sed gawk diffutils libc-bin libc6-dev gcc g++ python3 python3-mako python3-yaml
python3-packaging meson ninja-build bison flex bindgen pkgconf glslang-tools clang-19 lld-19 llvm-19 llvm-19-dev libclang-19-dev
libclang-cpp19-dev libclc-19 libclc-19-dev llvm-spirv-19 libllvmspirvlib-19-dev spirv-tools libdrm-dev libelf-dev zlib1g-dev'''.split()
# newer than Debian 13's, which is too old for Mesa
FROM_SID = ['cbindgen']


def fetch(url, path, sha=None):
    if not (os.path.exists(path) and sha and hashlib.sha256(open(path, 'rb').read()).hexdigest() == sha):
        subprocess.run(['curl', '-fsSL', '--retry', '8', '--retry-all-errors', '-o', path + '.part', url], check=True)
        got = hashlib.sha256(open(path + '.part', 'rb').read()).hexdigest()
        if sha and got != sha:
            sys.exit(f'{url}: not the file expected ({got})')
        os.replace(path + '.part', path)
    return path


def packages(suite):
    r = subprocess.run(['curl', '-fsSL', '--retry', '8', '--retry-all-errors', f'{SNAP}/{DATE}/dists/{suite}/main/binary-amd64/Packages.xz'], check=True, capture_output=True)
    for para in lzma.decompress(r.stdout).decode().split('\n\n'):
        p = dict(re.findall(r'^([A-Za-z0-9-]+): (.*)$', para, re.M))
        if p:
            yield p


def lock():
    have, provides = {}, {}
    for p in packages('trixie'):
        have[p['Package']] = p
        for v in re.findall(r'(?:^|, )([a-z0-9.+-]+)', p.get('Provides', '')):
            provides.setdefault(v, p['Package'])
    for p in packages('sid'):
        if p['Package'] in FROM_SID:
            have[p['Package']] = p
    seen, todo = {}, WANTED + FROM_SID
    while todo:
        n = todo.pop()
        n = n if n in have else provides.get(n)
        if n is None or n in seen:
            continue
        p = seen[n] = have[n]
        for d in (p.get('Pre-Depends', '') + ', ' + p.get('Depends', '')).split(','):
            alt = [re.sub(r'[\s(:].*', '', a.strip()) for a in d.split('|') if a.strip()]
            pick = next((a for a in alt if a in have or a in provides), None)
            if pick:
                todo.append(pick)
            elif alt:
                sys.exit(f'{n} needs {d.strip()}, which is not there')
    with open(LOCK, 'w') as f:
        f.write(f'# written by rootfs.py lock: Debian packages, SHA-256 and place under {SNAP}/{DATE}/\n')
        for n in sorted(seen):
            f.write(f"{seen[n]['SHA256']} {seen[n]['Filename']}\n")
    print(len(seen), 'packages,', sum(int(p['Size']) for p in seen.values()) >> 20, 'MB')


def data_tar(deb):
    b = open(deb, 'rb').read()
    at = 8
    while at < len(b):
        name, size = b[at:at + 16].decode().strip().rstrip('/'), int(b[at + 48:at + 58])
        if name.startswith('data.tar'):
            return tarfile.open(fileobj=io.BytesIO(b[at + 60:at + 60 + size]))
        at += 60 + size + (size & 1)
    sys.exit(f'{deb}: no data.tar')


def make(root, dl):
    os.makedirs(dl, exist_ok=True)
    os.makedirs(root)
    want = [l.split() for l in open(LOCK) if not l.startswith('#')]
    with concurrent.futures.ThreadPoolExecutor(4) as ex:
        debs = list(ex.map(lambda w: fetch(f'{SNAP}/{DATE}/{w[1]}', os.path.join(dl, os.path.basename(w[1])), w[0]), want))
    # base-files first: it has the links /bin -> usr/bin and so on, which the others' files go through
    for d in sorted(debs, key=lambda d: not os.path.basename(d).startswith('base-files_')):
        with data_tar(d) as t:
            t.extractall(root, filter='tar')
    for link, to in (('cc', 'gcc'), ('c++', 'g++'), ('awk', 'gawk')):
        if not os.path.lexists(p := os.path.join(root, 'usr/bin', link)):
            os.symlink(to, p)
    for d in ('build', 'proc', 'dev', 'tmp', 'nvk'):
        os.makedirs(os.path.join(root, d), exist_ok=True)


if __name__ == '__main__':
    if sys.argv[1:] == ['lock']:
        lock()
    elif len(sys.argv) == 4 and sys.argv[1] == 'make':
        make(sys.argv[2], sys.argv[3])
    else:
        sys.exit(__doc__)
