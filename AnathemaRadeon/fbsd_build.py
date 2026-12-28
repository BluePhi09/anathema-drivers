#!/usr/bin/env python3
# Spike: übersetzt die drm-kmod-Module (amdgpu, drm, ttm, dmabuf) wie FreeBSDs bsd.kmod.mk für amd64, ohne bmake,
# nur um Objekte für Symbol- und Größenzählung zu bekommen (kein ladbares .ko).
# usage: fbsd_build.py DRMKMOD SYSDIR OUT [module...]
import os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

if __name__ == '__main__':
    drm, sysdir, out = map(os.path.abspath, sys.argv[1:4])
    mods = sys.argv[4:] or ['dmabuf', 'ttm', 'drm', 'amd/amdgpu']

def kconfig():
    txt = open(os.environ.get('KCONFIG_MK', f'{drm}/kconfig.mk')).read()
    on, active, stack = [], True, []
    for raw in joined(txt):
        l = raw.strip()
        if l.startswith('.if'):
            stack.append(active); active = active and cond(l[3:], set(x.split('=')[0] for x in on))
        elif l.startswith('.else'):
            active = (not active) and stack[-1]
        elif l.startswith('.endif'):
            active = stack.pop()
        elif active and re.match(r'KCONFIG\+?=', l):
            on += l.split('=', 1)[1].split()
    return on

def joined(txt):
    buf = ''
    for l in txt.splitlines():
        l = re.sub(r'(^|\s)#.*', '', l) if not l.lstrip().startswith('.') else l
        if l.endswith('\\'):
            buf += l[:-1] + ' '; continue
        yield buf + l; buf = ''

def cond(c, kc):
    c = c.strip()
    hit = lambda pat: any(__import__('fnmatch').fnmatchcase(k, pat) for k in kc)
    c = re.sub(r'!empty\(KCONFIG:M([\w*]+)\)', lambda m: str(hit(m.group(1))), c)
    c = re.sub(r'empty\(KCONFIG:M([\w*]+)\)', lambda m: str(not hit(m.group(1))), c)
    c = re.sub(r'empty\(NO_FBDEV\)', 'True', c)
    c = c.replace('${MACHINE_CPUARCH}', '"amd64"').replace('${MACHINE_ARCH}', '"amd64"')
    c = re.sub(r'\$\{MACHINE_ARCH:M[^}]*\}', '""', c)
    c = re.sub(r'\$\{COMPILER_TYPE\}', '"clang"', c).replace('${COMPILER_VERSION}', '230105')
    c = re.sub(r'defined\(\w+\)', 'False', c)
    c = re.sub(r'exists\([^)]*\)', 'True', c)
    c = c.replace('||', ' or ').replace('&&', ' and ').replace('!', ' not ').replace(' not =', '!=')
    c = re.sub(r'\b(\w+)\b(?=\s*==)', r'"\1"', c) if False else c
    try:
        return bool(eval(c.replace('clang', '"clang"') if 'COMPILER' in c else c))
    except Exception:
        return False

if __name__ == '__main__':
    KC = kconfig()
    KCS = set(x.split('=')[0] for x in KC)

def parse(mod):
    d = f'{drm}/{mod}'
    V = {'.CURDIR': d, 'SYSDIR': sysdir, 'SRCTOP': os.path.dirname(sysdir)}
    srcs, paths, cflags, per = [], [], [], {}
    active, stack = True, []
    def sub(s):
        for _ in range(5):
            s = re.sub(r'\$\{([\w.]+)((?::H)*)\}', lambda m: hmod(V.get(m.group(1), ''), m.group(2)), s)
        return s
    def hmod(v, h):
        for _ in range(h.count(':H')): v = os.path.dirname(v)
        return v
    txt = open(f'{d}/Makefile').read()
    for raw in joined(txt):
        l = raw.strip()
        if l.startswith('.if'):
            stack.append(active); active = active and cond(l[3:], KCS); continue
        if l.startswith('.elif'):
            prev = stack[-1]; active = prev and not active and cond(l[5:], KCS); continue
        if l.startswith('.else'):
            active = (not active) and stack[-1]; continue
        if l.startswith('.endif'):
            active = stack.pop(); continue
        if not active or l.startswith('.include') or not l:
            continue
        m = re.match(r'([\w.]+(?:\.[\w-]+)*)\s*([+?]?=)\s*(.*)', l)
        if not m:
            continue
        k, op, v = m.groups()
        v = sub(v)
        if k == '.PATH:' or k.startswith('.PATH'):
            paths += v.split(); continue
        if k == 'SRCS':
            srcs += v.split() if op == '+=' else (srcs.clear() or v.split()); continue
        if k == 'CFLAGS':
            cflags += [v]; continue
        if k.startswith('CFLAGS.') or k.startswith('CWARNFLAGS.'):
            f = k.split('.', 1)[1]
            per.setdefault(f, []).append(v); continue
        V[k] = v if op != '+=' else (V.get(k, '') + ' ' + v).strip()
    for l in txt.splitlines():
        m = re.match(r'\.PATH:\s*(.*)', l)
    # .PATH lines with continuation
    for raw in joined(txt):
        m = re.match(r'\s*\.PATH:\s*(.*)', raw)
        if m: paths += sub(m.group(1)).split()
    return srcs, list(dict.fromkeys(paths + [d])), cflags, per, V

def gen(obj):
    os.makedirs(obj, exist_ok=True)
    for n, t in (('machine', 'amd64/include'), ('x86', 'x86/include'), ('i386', 'i386/include')):
        p = f'{obj}/{n}'
        if not os.path.exists(p): os.symlink(f'{sysdir}/{t}', p)
    for m in ['dev/fb/fb_if.m', 'compat/linuxkpi/common/src/lkpi_iic_if.m', 'dev/pci/pci_iov_if.m', 'kern/bus_if.m', 'kern/device_if.m', 'kern/msi_if.m', 'kern/pic_if.m', 'kern/linker_if.m', 'dev/pci/pci_if.m',
              'dev/pci/pcib_if.m', 'dev/acpica/acpi_if.m', 'dev/acpica/acpi_bus_if.m', 'dev/iicbus/iicbus_if.m',
              'dev/iicbus/iicbb_if.m', 'dev/backlight/backlight_if.m', 'kern/cpufreq_if.m']:
        subprocess.run(['awk', '-f', f'{sysdir}/tools/makeobjops.awk', f'{sysdir}/{m}', '-h'], cwd=obj, check=True)
    for o in ('-h', '-p', '-q'):
        subprocess.run(['awk', '-f', f'{sysdir}/tools/vnode_if.awk', f'{sysdir}/kern/vnode_if.src', o], cwd=obj, check=True)
    for o in ['opt_global.h', 'opt_acpi.h', 'opt_syscons.h', 'opt_splash.h', 'opt_teken.h', 'opt_ddb.h', 'opt_stack.h', 'opt_wlan.h', 'opt_inet.h', 'opt_inet6.h', 'opt_usb.h']:
        open(f'{obj}/{o}', 'a').close()
    with open(f'{obj}/opt_global.h', 'w') as f:
        f.write('#define SMP 1\n#define VIMAGE 1\n')

BASE = ['clang', '-target', 'x86_64-unknown-freebsd16.0', '-c', '-O2', '-pipe', '-fno-strict-aliasing', '-nostdinc', '-std=gnu17',
        '-D_KERNEL', '-DKLD_MODULE', '-DHAVE_KERNEL_OPTION_HEADERS', '-fno-common', '-fno-omit-frame-pointer',
        '-mcmodel=kernel', '-mno-red-zone', '-mno-mmx', '-mno-sse', '-msoft-float', '-mno-aes', '-mno-avx'] + (['-mno-x87'] if os.environ.get('SOFTFLOAT') else []) + [
        '-fno-asynchronous-unwind-tables', '-ffreestanding', '-fwrapv', '-fstack-protector-strong', '-w',
        '-fms-extensions', '-Wno-error', '-Wno-int-conversion']

def build(mod):
    srcs, paths, cflags, per, V = parse(mod)
    obj = f'{out}/{mod.replace("/", "_")}'
    gen(obj)
    flags = BASE + ['-I' + obj, '-I' + sysdir, '-I' + f'{sysdir}/contrib/ck/include', '-include', f'{obj}/opt_global.h']
    flags += ([] if os.environ.get('NO_LKV') else [f'-DLINUXKPI_VERSION=61400']) + ['-include', f'{sysdir}/compat/linuxkpi/common/include/linux/compiler_types.h',
              '-include', f'{sysdir}/compat/linuxkpi/common/include/linux/kconfig.h']
    for c in cflags:
        flags += [x.strip("'") for x in re.findall(r"'[^']*'|\S+", c.replace('${KCONFIG:C/(.*)/-DCONFIG_\\1/}', ' '.join('-DCONFIG_' + k for k in KC)))]
    flags += ['-DCONFIG_' + k for k in KC]
    flags = [f for f in flags if '${' not in f] + ['-I' + f'{sysdir}/compat/linuxkpi/common/include', '-I' + f'{sysdir}/compat/linuxkpi/dummy/include']
    if os.environ.get('MACHO'):  # Mach-O-Versuch: gleiche FreeBSD-Header, aber Apple-Ziel wie unsere Kexts
        flags = [f for f in flags if f not in ('-mcmodel=kernel', '-fstack-protector-strong')]
        flags[flags.index('-target') + 1] = 'x86_64-apple-macos12'
        flags = flags[:1] + ['-I' + os.environ['MACHO_SHIM']] + flags[1:] if os.environ.get('MACHO_SHIM') else flags
        flags += ['-mkernel', '-fno-stack-protector', '-D__FreeBSD__=16', '-U__APPLE__', '-U__MACH__', '-D__ELF__']
    jobs = []
    for s in srcs:
        if not s.endswith('.c'): continue
        src = next((f'{p}/{s}' for p in paths if os.path.exists(f'{p}/{s}')), None)
        if not src:
            print('missing', mod, s); continue
        extra = []
        for v in per.get(s, []):
            extra += v.replace('${FPUFLAGS}', '' if os.environ.get('SOFTFLOAT') else '-msse').split()
        extra = [e for e in extra if '${' not in e and not (os.environ.get('SOFTFLOAT') and e == '-msse')]
        jobs.append((src, f'{obj}/{s[:-2]}.o', extra))
    if os.environ.get('PRINTCMD'):
        for src, o, extra in jobs:
            if os.path.basename(src) == os.environ['PRINTCMD']:
                print('CMD', __import__('json').dumps(flags + extra + [src, '-o', o]))
        return []
    def one(j):
        src, o, extra = j
        if os.path.exists(o): return None
        r = subprocess.run(flags + extra + [src, '-o', o], capture_output=True, text=True)
        return None if r.returncode == 0 else (src, r.stderr)
    with ThreadPoolExecutor(os.cpu_count()) as ex:
        bad = [r for r in ex.map(one, jobs) if r]
    print(f'{mod}: {len(jobs)} files, {len(bad)} failed')
    with open(f'{obj}/failed.txt', 'w') as f:
        for src, err in bad:
            f.write(f'== {src}\n{err[:3000]}\n')
    return bad

if __name__ == '__main__':
    for m in mods:
        build(m)
