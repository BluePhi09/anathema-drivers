#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Builds AnathemaRadeon.kext: drm-kmod's amdgpu (without DC), drm, ttm and dmabuf, unchanged, compiled as Mach-O
# against FreeBSD's sys/ and linuxkpi headers, on top of our own layer (lkpi/: the FreeBSD/Linux KPIs those headers
# call, xb/: the narrow bridge to XNU/IOKit). Linked with anathema-kextld. No firmware is built in.
#
# usage: build.py OUT
#   env DRMKMOD   drm-kmod checkout (master, Linux 6.14)
#       FBSD_SYS  freebsd-src/sys (sparse is enough, see README.md)
#       SDK       a macOS SDK with Kernel.framework's headers (tools/m27/kext/fetch_kernel_headers.py), or
#       XNU       xnu source tree, IOKIT_HEADERS include folder from thirdparty/fetch-iokit-headers.sh
#       JOBS      parallel compiles (default: all CPUs)
# The steps: shim headers (generated from FreeBSD's, see SHIMS), compile, check (no %gs access, no FreeBSD-side
# import that would bind to a same-named XNU function), panic stubs for every remaining function import
# (stubs.txt), link.
import hashlib, json, os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, '..', '..', '..', '..'))
sys.path[:0] = [HERE]
import fbsd_build as fb  # noqa: E402  (the drm-kmod Makefile parser)

# CONFIG_* for the kext: amd64, ACPI (VBIOS from VFCT), no display core, no fbdev/debugfs/i915/old chips
# no X86_PAT: amdgpu_bo_support_uswc() then says no and every GTT page stays write-back (XNU offers a kext no way
# to change the physmap's cache attributes; USWC on write-back pages would be a silent coherency bug)
KCONFIG = ['64BIT', 'X86', 'X86_64', 'AS_MOVNTDQA', 'SMP', 'PCI', 'ACPI', 'DMI', 'PM',
           'ARCH_HAVE_NMI_SAFE_CMPXCHG', 'NEED_SG_DMA_LENGTH', 'DRM_EXEC', 'DRM_GPUVM', 'DRM_CLIENT_DEFAULT="\\"\\""']
MODULES = ['dmabuf', 'ttm', 'drm', 'amd/amdgpu']
# what Linux's Kbuild only builds with CONFIG_DRM_AMDGPU_SI / _CIK / CONFIG_DRM_AMD_ISP (drm-kmod lists them always)
NOT_CONFIGURED = {'si.c', 'gmc_v6_0.c', 'gfx_v6_0.c', 'si_ih.c', 'si_dma.c', 'dce_v6_0.c', 'uvd_v3_1.c', 'si_dpm.c',
                  'si_smc.c', 'cik.c', 'cik_ih.c', 'dce_v8_0.c', 'gfx_v7_0.c', 'cik_sdma.c', 'uvd_v4_2.c', 'vce_v2_0.c',
                  'kv_dpm.c', 'kv_smc.c', 'amdgpu_isp.c', 'isp_v4_1_0.c', 'isp_v4_1_1.c'}
# drm-kmod files under GPL only (SPDX GPL-2.0 / GPL-2.0-or-later), left out so the kext has no GPL-only code; what
# else calls into them gets a panic stub like every other missing function. P1a reaches none of them (no DC, no fbdev).
GPL_ONLY = {'drm_hdcp_helper.c', 'drm_writeback.c', 'drm_gem_ttm_helper.c'}
# drm-kmod headers under GPL only: the compiler sees ours (own/) at their place through a VFS overlay and never opens them,
# also where the including file lies next to them (a -I would not do); check_licences() looks at what was really read
OWN_HEADERS = {'drivers/gpu/drm/amd/amdgpu/amdgpu_vkms.h': 'amdgpu_vkms.h',
               'drivers/gpu/drm/amd/include/ivsrcid/vcn/irqsrcs_vcn_5_0.h': 'irqsrcs_vcn_5_0.h',
               'include/drm/drm_gem_ttm_helper.h': 'drm_gem_ttm_helper.h',
               'include/drm/drm_format_helper.h': 'drm_format_helper.h'}
# files under a free licence that are nothing without those headers: the virtual display, and VCN and JPEG 5.0, which no chip
# we drive has. xkpi_absent.c defines the names the rest of amdgpu still takes from them.
NOT_BUILT = {'amdgpu_vkms.c', 'vcn_v5_0_0.c', 'vcn_v5_0_1.c', 'jpeg_v5_0_0.c', 'jpeg_v5_0_1.c'}
# single callers of amdgpu that reach a wrapper of xkpi_trace.c instead (drm-kmod's files stay as they are): {file: names}.
# In amdgpu_device.c the two register functions themselves move aside; everywhere else xkpi_trace.c's take their names.
RENAMES = {
    'amdgpu_device.c': {'amdgpu_device_rreg': 'xkpi_real_rreg', 'amdgpu_device_wreg': 'xkpi_real_wreg',
                        'amdgpu_sched_ops': 'xkpi_sched_ops',
                        'ttm_device_clear_dma_mappings': 'xkpi_clear_dma_mappings',
                        **{n: 'xkpi_s_' + n for n in ('amdgpu_ib_pool_init', 'amdgpu_ucode_create_bo',
                                                      'amdgpu_fence_driver_hw_init')}},
    'gmc_v9_0.c': {n: 'xkpi_s_' + n for n in ('amdgpu_bo_init', 'amdgpu_gart_table_vram_alloc')},
    'gmc_v11_0.c': {n: 'xkpi_s_' + n for n in ('amdgpu_bo_init', 'amdgpu_gart_table_vram_alloc')},
    'amdgpu_ttm.c': {**{n: 'xkpi_s_' + n for n in ('amdgpu_vram_mgr_init', 'amdgpu_gtt_mgr_init',
                                                   'amdgpu_doorbell_create_kernel_doorbells')},
                     'ttm_pool_alloc': 'xkpi_tt_alloc', 'ttm_pool_free': 'xkpi_tt_free'},
    # xkpi_apps.c and xkpi_sched.c: programs' memory, and jobs that never end
    'amdgpu_gem.c': {'amdgpu_bo_create_user': 'xkpi_bo_create_user', 'ttm_bo_put': 'xkpi_gem_bo_put'},
    'amdgpu_vm.c': {'amdgpu_gmc_flush_gpu_tlb_pasid': 'xkpi_flush_pasid', 'drm_sched_entity_destroy': 'xkpi_entity_destroy'},
    'amdgpu_gart.c': {'amdgpu_gmc_flush_gpu_tlb': 'xkpi_flush_vmid'},
    'amdgpu_vm_tlb_fence.c': {'amdgpu_gmc_flush_gpu_tlb_pasid': 'xkpi_flush_pasid'},
    'amdgpu_vm_pt.c': {'amdgpu_bo_create_vm': 'xkpi_bo_create_vm', 'amdgpu_bo_unref': 'xkpi_pt_unref'},
    'amdgpu_job.c': {'amdgpu_device_gpu_recover': 'xkpi_gpu_lost', 'drm_sched_stop': 'xkpi_sched_stop',
                     'drm_sched_entity_error': 'xkpi_entity_error',
                     'amdgpu_fence_driver_force_completion': 'xkpi_ring_done'},
    'sched_entity.c': {'drm_sched_rq_update_fifo_locked': 'xkpi_rq_update_fifo'},
    'amdgpu_ctx.c': {'drm_sched_entity_error': 'xkpi_entity_error', 'drm_sched_entity_fini': 'xkpi_entity_fini',
                     'drm_sched_entity_destroy': 'xkpi_entity_destroy'},
    'amdgpu_cs.c': {'amdgpu_ctx_get_entity': 'xkpi_ctx_get_entity',
                    'amdgpu_bo_create_list_entry_array': 'xkpi_bo_list_entries'},
}

# read before the file itself
FIRST = {'amdgpu_ids.c': 'own/tlb_seq.h'}


def env(name):
    v = os.environ.get(name)
    if not v:
        sys.exit(f'set {name} (see the usage at the top of {__file__})')
    return os.path.abspath(v)


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    return r.returncode, r.stdout + r.stderr


def fbsd_flags(obj, sysdir, shim):
    """The kmod.mk flags of the spike's Mach-O build: Apple target, soft-float, shims first."""
    f = ['clang', '-target', 'x86_64-apple-macos12', '-mkernel', '-c', '-O2', '-pipe', '-fno-strict-aliasing',
         '-nostdinc', '-std=gnu17', '-D_KERNEL', '-DKLD_MODULE', '-DHAVE_KERNEL_OPTION_HEADERS', '-fno-common',
         '-fno-omit-frame-pointer', '-mno-red-zone', '-mno-mmx', '-mno-sse', '-msoft-float', '-mno-aes', '-mno-avx',
         '-mno-x87', '-fno-asynchronous-unwind-tables', '-ffreestanding', '-fwrapv', '-fno-stack-protector', '-w',
         '-fms-extensions', '-Wno-error', '-fvisibility=hidden', '-Wno-int-conversion', '-Werror=implicit-function-declaration',
         '-D__FreeBSD__=16', '-U__APPLE__', '-U__MACH__', '-D__ELF__', '-DXKPI',
         '-I' + shim, '-I' + obj, '-I' + sysdir, '-I' + f'{sysdir}/contrib/ck/include',
         '-include', f'{obj}/opt_global.h', '-DLINUXKPI_VERSION=61400',
         '-include', f'{sysdir}/compat/linuxkpi/common/include/linux/compiler_types.h',
         '-include', f'{sysdir}/compat/linuxkpi/common/include/linux/kconfig.h']
    f += ['-DCONFIG_' + k for k in KCONFIG]
    return f + ['-MD', '-ivfsoverlay', overlay(shim)]


def overlay(shim):
    """the overlay for OWN_HEADERS; its name carries their content, so a change in own/ rebuilds everything"""
    drm, own = env('DRMKMOD'), os.path.join(HERE, 'own')
    h = hashlib.sha256()
    for rel, o in sorted(OWN_HEADERS.items()):
        if not os.path.exists(os.path.join(drm, rel)):
            sys.exit(f'OWN_HEADERS: {drm} has no {rel}')
        h.update(open(os.path.join(own, o), 'rb').read())
    roots = [{'name': os.path.dirname(os.path.join(drm, rel)), 'type': 'directory', 'contents': [
              {'name': os.path.basename(rel), 'type': 'file', 'external-contents': os.path.join(own, o)}]}
             for rel, o in sorted(OWN_HEADERS.items())]
    f = os.path.join(os.path.dirname(shim), f'overlay-{h.hexdigest()[:12]}.yaml')
    open(f, 'w').write(json.dumps({'version': 0, 'case-sensitive': True, 'roots': roots}))
    return f


def check_licences(objs):
    """no file the compiler read may say GPL without a choice ("GPL-2.0 OR MIT" is one)"""
    read, bad = set(), []
    for o in objs:
        d = o[:-2] + '.d'
        if not os.path.exists(d):
            sys.exit(f'{d} missing: cannot tell what {o} was built from')
        read |= {x for x in open(d).read().replace('\\\n', ' ').split() if not x.endswith(':') and os.path.isfile(x)}
    for f in sorted(read):
        head = open(f, errors='replace').read(6000)
        m = re.search(r'SPDX-License-Identifier:[ \t]*([^\n*]*)', head)
        if m and 'GPL' in m[1] and not re.search(r'\sOR\s', m[1], re.I):
            bad.append(f'{f}: {m[1].strip()}')
        elif not m and 'GNU General Public License' in head and 'Permission is hereby granted' not in head and 'Redistribution and use' not in head:
            bad.append(f'{f}: GPL text')
    if bad:
        sys.exit('GPL-only files in the build:\n  ' + '\n  '.join(bad))
    return len(read)


def compile_all(jobs, flags_of, out_tag, outdir, njobs):
    """jobs: (src, obj, extra); rebuilds everything when the flags changed."""
    stamp = os.path.join(outdir, f'.flags-{out_tag}')
    shim_dir = next((x[2:] for x in flags_of(None) if x.startswith('-I') and x.endswith('/shim')), None)
    shim_text = ''.join(open(os.path.join(d, f)).read() for d, _, fs in sorted(os.walk(shim_dir)) for f in sorted(fs)) if shim_dir else ''
    h = hashlib.sha256(json.dumps([flags_of(None), shim_text, [j[2] for j in jobs]]).encode()).hexdigest()
    fresh = not os.path.exists(stamp) or open(stamp).read() != h

    import glob
    ours = max(os.path.getmtime(h) for h in glob.glob(os.path.join(HERE, '*', '*.h')) + glob.glob(os.path.join(HERE, '*.h')))

    def one(j):
        src, o, extra = j
        dep = max(os.path.getmtime(src), ours if src.startswith(HERE) else 0)
        if not fresh and os.path.exists(o) and os.path.getmtime(o) >= dep:
            return None
        os.makedirs(os.path.dirname(o), exist_ok=True)
        rc, txt = run(flags_of(src) + extra + [src, '-o', o])
        return None if rc == 0 else (src, txt)
    with ThreadPoolExecutor(njobs) as ex:
        bad = [r for r in ex.map(one, jobs) if r]
    if not bad:
        open(stamp, 'w').write(h)
    return bad


def drmkmod_jobs(drm, sysdir, obj_root):
    fb.drm, fb.sysdir, fb.KCS = drm, sysdir, set(k.split('=')[0] for k in KCONFIG)
    jobs, per_mod_flags = [], {}
    for mod in MODULES:
        srcs, paths, cflags, per, _ = fb.parse(mod)
        obj = os.path.join(obj_root, mod.replace('/', '_'))
        os.makedirs(obj, exist_ok=True)
        fl = []
        for c in cflags:
            fl += [x.strip("'") for x in re.findall(r"'[^']*'|\S+", c.replace('${KCONFIG:C/(.*)/-DCONFIG_\\1/}', ''))]
        fl = [x for x in fl if '${' not in x] + ['-I' + f'{sysdir}/compat/linuxkpi/common/include',
                                                 '-I' + f'{sysdir}/compat/linuxkpi/dummy/include']
        per_mod_flags[mod] = fl
        for s in srcs:
            if not s.endswith('.c'):
                continue
            src = next((f'{p}/{s}' for p in paths if os.path.exists(f'{p}/{s}')), None)
            if not src:
                sys.exit(f'{mod}: {s} not found')
            if mod == 'amd/amdgpu' and ('/display/' in src or s in NOT_CONFIGURED):
                continue  # P1a: no display core (dc=0); the panel stays on GOP / the NVIDIA proxy
            if os.path.basename(s) in GPL_ONLY | NOT_BUILT:
                continue
            extra = []
            for v in per.get(s, []):
                extra += [e for e in v.replace('${FPUFLAGS}', '').split() if '${' not in e and e != '-msse']
            if mod in ('amd/amdgpu', 'drm'):
                extra += [f'-D{a}={b}' for a, b in RENAMES.get(os.path.basename(s), {}).items()]
                if os.path.basename(s) in FIRST:
                    extra += ['-include', os.path.join(HERE, FIRST[os.path.basename(s)])]
            jobs.append((mod, src, os.path.join(obj, s[:-2] + '.o'), fl + extra))
        # ours, built like the module they look into
        for src in {'drm': ['tests/selftest_drm.c'], 'amd/amdgpu': ['xkpi_amdgpu.c', 'xkpi_guard.c', 'xkpi_trace.c', 'xkpi_gate.c', 'xkpi_apps.c', 'xkpi_bomem.c', 'xkpi_sched.c', 'xkpi_block.c', 'xkpi_present.c', 'xkpi_sleep.c',
                                                                         'xkpi_absent.c', 'xkpi_regs_dcn35.c', 'xkpi_regs_dcn21.c',
                                                                         'xkpi_regs_dcn10.c']}.get(mod, []):
            jobs.append((mod, os.path.join(HERE, src), os.path.join(obj, 'x_' + os.path.basename(src)[:-2] + '.o'), fl))
    return jobs


# FreeBSD files the layer takes unchanged (sys/ relative): printf, sema, taskqueue, eventhandler, libkern
REUSE_SYS = ['kern/subr_prf.c', 'kern/kern_sema.c', 'kern/subr_taskqueue.c', 'kern/subr_eventhandler.c',
             'libkern/qsort.c', 'libkern/strtol.c', 'libkern/strtoul.c', 'libkern/strtoq.c', 'libkern/strtouq.c',
             'libkern/strnstr.c', 'libkern/strsep.c', 'libkern/bcd.c', 'libkern/strstr.c', 'libkern/strdup.c',
             'libkern/strndup.c', 'libkern/explicit_bzero.c', 'libkern/memmem.c', 'libkern/strcasestr.c',
             'libkern/strspn.c', 'libkern/strcspn.c', 'libkern/bsearch.c', 'libkern/asprintf.c',
             'kern/subr_scanf.c', 'kern/subr_sbuf.c']
# linuxkpi files taken unchanged (compat/linuxkpi/common/src); the rest of linuxkpi is ours (lkpi/lx_*.c, among them
# lx_idr.c, which includes linux_idr.c)
REUSE_LKPI = ['linux_work.c', 'linux_schedule.c', 'linux_lock.c', 'linux_kthread.c', 'linux_hrtimer.c',
              'linux_xarray.c', 'linux_radix.c', 'linux_seq_buf.c', 'linux_devres.c',
              'linux_shrinker.c', 'linux_compat.c', 'linux_slab.c', 'linux_kobject.c', 'linux_seq_file.c',
              'linux_dmi.c', 'linux_firmware.c']

# imports the FreeBSD side may take from XNU's kernel (or the host's libc): same name, same meaning
KERNEL_SAME = {'memcpy', 'memmove', 'memset', 'memcmp', 'bcmp', 'bcopy', 'bzero', '__bzero', 'strlen', 'strnlen',
               'strcmp', 'strncmp', 'strcpy', 'strncpy', 'strlcpy', 'strlcat', 'strchr', 'strrchr', 'strcat',
               'strncat', 'memchr', 'strcasecmp', 'strncasecmp'}
# imports of the FreeBSD side that bind to an Apple kext of the same ABI (ACPICA in AppleACPIPlatform)
APPLE_IMPORTS = {'AcpiGetTable'}
# functions referenced as pointers (handler tables) that may be panic stubs like the called ones
POINTER_STUBS = {'sysctl_handle_int', 'sysctl_handle_string', 'sysctl_handle_long', 'sysctl_handle_64',
                 'sysctl_handle_bool', 'sysctl_handle_opaque', 'sysctl_handle_8', 'sysctl_handle_16',
                 'sysctl_handle_32', 'sysctl_handle_counter_u64', 'sysctl_handle_uma_zone_cur',
                 # file ops of linux_compat.c's linuxfileops and knote filters: cdev/file paths, unused in P1a
                 'invfo_chmod', 'invfo_chown', 'invfo_sendfile', 'invfo_truncate', 'invfo_rdwr', 'invfo_kqfilter',
                 'knote_triv_copy', 'smp_no_rendezvous_barrier',
                 # vt(4) framebuffer hooks of the fbdev glue, and drm's in-kernel clients: no fbdev, no clients
                 'vt_fb_ioctl', 'vt_fb_mmap', 'vt_fb_postswitch', 'vt_resume', 'vt_suspend', 'drm_client_release'}


def imports_of(objs, macho):
    """{name: called_only} for every symbol the objects use but do not define (names without Mach-O's _).
    The names come from the symbol tables; the relocations only tell calls from other uses."""
    defined, undef, other = set(), set(), set()
    strip = (lambda n: n[1:] if n.startswith('_') else n) if macho else (lambda n: n)
    for o in objs:
        for l in subprocess.run(['llvm-nm', o], capture_output=True, text=True).stdout.splitlines():
            p = l.split()
            if len(p) == 3 and p[1] not in 'Uw':
                defined.add(strip(p[2]))
            elif len(p) == 2 and p[0] in 'Uw':
                undef.add(strip(p[1]))
        for l in subprocess.run(['llvm-objdump', '-r', o], capture_output=True, text=True).stdout.splitlines():
            p = l.split()
            if len(p) >= 3 and p[1] not in ('X86_64_RELOC_BRANCH', 'R_X86_64_PLT32'):
                other.add(strip(re.split(r'@|[+-]0x', p[2])[0]))
    return {n: n not in other for n in undef - defined}


def make_stubs(objs, macho, outdir, flags):
    """panic stubs for called-only imports; returns the stub object, or exits naming what must be defined"""
    imp = {n: c for n, c in imports_of(objs, macho).items() if not n.startswith('xb_')}  # xb_*: the bridge
    ext = KERNEL_SAME | APPLE_IMPORTS
    stubs = sorted(n for n, called in imp.items() if n not in ext and (called or n in POINTER_STUBS))
    bad = sorted(n for n, called in imp.items() if n not in ext and not called and n not in POINTER_STUBS)
    if bad:
        sys.exit('data or address-taken imports the layer must define:\n  ' + '\n  '.join(bad))
    src = os.path.join(outdir, 'stubs.c')
    with open(src, 'w') as f:
        f.write('/* generated by build.py: every import nothing defines; calling one panics with its name */\n')
        f.write('void xkpi_unimplemented(const char *name) __attribute__((noreturn));\n')
        for n in stubs:
            f.write(f'__attribute__((visibility("hidden"))) void {n}(void) {{ xkpi_unimplemented("{n}"); }}\n')
    open(os.path.join(outdir, 'stubs.txt'), 'w').write('\n'.join(stubs) + '\n')
    o = os.path.join(outdir, 'stubs.o')
    rc, txt = run(flags + ['-w', '-fno-builtin', src, '-o', o])
    if rc:
        sys.exit(txt)
    return o, stubs


def layer_sources(sysdir, tests):
    """(src, object name) of the FreeBSD side of the layer, lset_begin first and lset_end last."""
    ours = sorted(f for f in os.listdir(os.path.join(HERE, 'lkpi')) if f.endswith('.c') and not f.startswith('lset_'))
    srcs = [(os.path.join(HERE, 'lkpi', 'lset_begin.c'), 'lset_begin')]
    srcs += [(os.path.join(HERE, 'lkpi', f), 'x_' + f[:-2]) for f in ours]
    srcs += [(os.path.join(sysdir, r), 'f_' + os.path.basename(r)[:-2]) for r in REUSE_SYS]
    srcs += [(os.path.join(sysdir, 'compat/linuxkpi/common/src', r), 'l_' + r[:-2]) for r in REUSE_LKPI]
    if tests:
        srcs += [(os.path.join(HERE, 'tests', f), 't_' + f[:-2]) for f in sorted(os.listdir(os.path.join(HERE, 'tests')))
                 if f.startswith('selftest_') and f.endswith('.c') and f != 'selftest_drm.c']  # drm's: with drm
    return srcs + [(os.path.join(HERE, 'lkpi', 'lset_end.c'), 'lset_end')]


def layer_flags(base, sysdir, src):
    f = list(base) + ['-I' + f'{sysdir}/compat/linuxkpi/common/include', '-I' + f'{sysdir}/compat/linuxkpi/dummy/include']
    if '/tests/' not in src:  # FreeBSD builds linuxkpi itself without LINUXKPI_VERSION; only its users get one
        f.remove('-DLINUXKPI_VERSION=61400')
    if src.startswith(HERE):  # our own files: warnings on
        f = [x for x in f if x != '-w'] + ['-Wall', '-Wno-unused-function', '-Wno-unused-variable', '-Wno-pointer-sign',
                                           '-Wno-incompatible-pointer-types-discards-qualifiers']
    return f


def setup(out):
    drm, sysdir = env('DRMKMOD'), env('FBSD_SYS')
    obj_root, shim = os.path.join(out, 'obj'), os.path.join(out, 'shim')
    gen_dir = os.path.join(obj_root, 'gen')
    fb.drm, fb.sysdir = drm, sysdir
    if not os.path.exists(os.path.join(gen_dir, 'opt_global.h')):
        fb.gen(gen_dir)
    # printf(9) collects a line before it hands it to the console (one xb_log per line)
    open(os.path.join(gen_dir, 'opt_printf.h'), 'w').write('#define PRINTF_BUFR_SIZE 256\n')
    import shims
    shims.write(sysdir, shim)
    return drm, sysdir, obj_root, fbsd_flags(gen_dir, sysdir, shim)


def report_bad(out, name, bad):
    with open(os.path.join(out, f'failed-{name}.txt'), 'w') as f:
        for src, err in bad:
            errs = [l for l in err.splitlines() if 'error' in l]
            f.write(f'== {src}\n' + '\n'.join(errs[:30]) + f'\n{err[:3000]}\n')
    if bad:
        sys.exit(f'{name}: {len(bad)} files failed, see {out}/failed-{name}.txt')


def host_test(out, chip=False):
    """The layer and its self-tests as a Linux program on xb_host.c (pthreads), run once. chip: with amdgpu itself, on the
    pretend Cezanne (tests/cez/); the program is only built, tests/cez/README.md says how to run it."""
    drm, sysdir, obj_root, base = setup(out)
    hdir = os.path.join(out, 'host')
    os.makedirs(hdir, exist_ok=True)
    hbase = [x for x in base if x not in ('-mkernel',)]
    hbase[hbase.index('-target') + 1] = 'x86_64-unknown-linux-gnu'
    hbase += ['-fno-pic', '-g', '-U__linux__', '-U__linux', '-Ulinux', '-U__gnu_linux__']  # FreeBSD kernel code
    srcs = layer_sources(sysdir, tests=True)
    jobs = [(s, os.path.join(hdir, n + '.o'), []) for s, n in srcs]
    bad = compile_all(jobs, lambda src: layer_flags(hbase, sysdir, src) if src else hbase, 'host', hdir,
                      int(os.environ.get('JOBS', os.cpu_count())))
    report_bad(out, 'host', bad)
    objs = [o for _, o, _ in jobs]
    if chip:
        cjobs = [(s, o, e) for _, s, o, e in drmkmod_jobs(drm, sysdir, os.path.join(out, 'hostobj'))]
        report_bad(out, 'chip', compile_all(cjobs, lambda src: hbase, 'chip', os.path.join(out, 'hostobj'),
                                            int(os.environ.get('JOBS', os.cpu_count()))))
        objs[-1:-1] = [o for _, o, _ in cjobs]  # before lset_end
    # the layer defines malloc, printf, ... with FreeBSD's signatures: rename those libc also has
    libc_so = next((c for c in ('/usr/lib/libc.so.6', '/lib/x86_64-linux-gnu/libc.so.6', '/usr/lib/x86_64-linux-gnu/libc.so.6',
                                '/lib64/libc.so.6') if os.path.exists(c)), None) or sys.exit('no libc.so.6 found')
    libc = {t.split('@')[0] for t in subprocess.run(['nm', '-D', '--defined-only', libc_so],
                                                     capture_output=True, text=True).stdout.split()} | {'main', 'log'}
    defined = set()
    for o in objs:
        r = subprocess.run(['llvm-nm', '-g', '--defined-only', o], capture_output=True, text=True).stdout.split('\n')
        defined |= {l.split()[-1] for l in r if l.strip()}
    clash = sorted(d for d in defined if d in libc)
    ren = os.path.join(hdir, 'rename.txt')
    text = ''.join(f'{c} xkh_{c}\n' for c in clash)
    if not os.path.exists(ren) or open(ren).read() != text:
        open(ren, 'w').write(text)
    hobjs = []
    for o in objs:
        r = o[:-2] + '.r.o'
        if not os.path.exists(r) or os.path.getmtime(r) < max(os.path.getmtime(o), os.path.getmtime(ren)):
            subprocess.run(['llvm-objcopy', f'--redefine-syms={ren}', o, r], check=True)
        hobjs.append(r)
    stub_o, stubs = make_stubs(hobjs, False, hdir, [x for x in hbase if x != '-w'] + ['-c'])
    hobjs.insert(-1, stub_o)  # before lset_end
    if chip:
        return link_chip(out, hdir, drm, hobjs, len(stubs))
    exe = os.path.join(hdir, 'selftest')
    cc = ['clang', '-O1', '-g', '-fno-pic', '-no-pie', '-I' + os.path.join(HERE, 'xb')]
    rc, txt = run(cc + ['-o', exe, os.path.join(HERE, 'xb', 'xb_host.c'), os.path.join(HERE, 'tests', 'host_main.c')]
                  + hobjs + ['-lpthread'])
    if rc:
        sys.exit(txt)
    print(f'host: {len(objs)} objects, {len(clash)} names renamed, {len(stubs)} panic stubs; running {exe}')
    rc = subprocess.run([exe], timeout=300).returncode
    sys.exit(rc)


def link_chip(out, hdir, drm, hobjs, nstubs):
    cez = os.path.join(HERE, 'tests', 'cez')
    exe = os.path.join(out, 'cez')
    regs = os.path.join(hdir, 'cez_regs.h')
    sys.path[:0] = [cez]
    import gen_regs
    gen_regs.write(os.path.join(drm, 'drivers/gpu/drm/amd/include'), regs)
    rc, txt = run(['clang', '-O1', '-g', '-Wall', '-Wno-unused-function', '-fno-pic', '-no-pie', '-I' + os.path.join(HERE, 'xb'), '-I' + cez, '-I' + HERE, '-I' + hdir,
                   '-D__user=', '-idirafter', os.path.join(drm, 'include/uapi/drm'),                    '-o', exe] + [os.path.join(cez, f) for f in ('cez.c', 'cez_cp.c', 'cez_host.c', 'cez_vbios.c', 'cez_progs.c', 'cez_test.c')] + hobjs + ['-lpthread'])
    if rc:
        sys.exit(txt)
    print(f'chip test: {exe}, {len(hobjs)} objects, {nstubs} panic stubs')


# the XNU side: IOKit class, kmod info, the bridge, and the kernel services it reuses
XNU_SRCS = ['AnathemaRadeon.cpp', 'info.c', 'xb/xb_xnu.cpp', 'xb/aks.cpp']
# firmware the kext embeds when FIRMWARE is set (Krackan: GC 11.5.2, PSP 14.0.4, SDMA 6.1.2, VCN 4.0.5, VPE 6.1.3;
# SMU 14.0.4 has none, an APU takes it from the BIOS; DCN's DMCUB is not needed without DC)
# Strix Point (1002:150E): GC 11.5.0, PSP 14.0.0, SDMA 6.1.0, VCN 4.0.5, VPE 6.1.0; SMU 14.0.0 from the BIOS as well.
# RADEON_CHIPS=krackan,strix,green_sardine,... picks the sets (default krackan); amdgpu asks only for its own chip's names.
FW_SETS = {
    'krackan': ['gc_11_5_2_pfp', 'gc_11_5_2_me', 'gc_11_5_2_mec', 'gc_11_5_2_rlc', 'gc_11_5_2_imu', 'gc_11_5_2_mes_2',
                'gc_11_5_2_mes1', 'psp_14_0_4_toc', 'psp_14_0_4_ta', 'sdma_6_1_2', 'vcn_4_0_5', 'vpe_6_1_3'],
    'strix': ['gc_11_5_0_pfp', 'gc_11_5_0_me', 'gc_11_5_0_mec', 'gc_11_5_0_rlc', 'gc_11_5_0_imu', 'gc_11_5_0_mes_2',
              'gc_11_5_0_mes1', 'psp_14_0_0_toc', 'psp_14_0_0_ta', 'sdma_6_1_0', 'vcn_4_0_5', 'vpe_6_1_0'],
    # the Vega APUs, by amdgpu's names: green_sardine is Cezanne and Barcelo, renoir also Lucienne
    'raven': ['raven_ce', 'raven_pfp', 'raven_me', 'raven_mec', 'raven_mec2', 'raven_rlc', 'raven_sdma', 'raven_asd',
              'raven_ta', 'raven_kicker_rlc'],
    'raven2': ['raven2_ce', 'raven2_pfp', 'raven2_me', 'raven2_mec', 'raven2_mec2', 'raven2_rlc', 'raven2_sdma',
               'raven2_asd', 'raven2_ta'],
    'picasso': ['picasso_ce', 'picasso_pfp', 'picasso_me', 'picasso_mec', 'picasso_mec2', 'picasso_rlc',
                'picasso_sdma', 'picasso_asd', 'picasso_ta', 'picasso_rlc_am4'],
    'renoir': ['renoir_ce', 'renoir_pfp', 'renoir_me', 'renoir_mec', 'renoir_rlc', 'renoir_sdma', 'renoir_asd',
               'renoir_ta'],
    'green_sardine': ['green_sardine_ce', 'green_sardine_pfp', 'green_sardine_me', 'green_sardine_mec',
                      'green_sardine_rlc', 'green_sardine_sdma', 'green_sardine_asd', 'green_sardine_ta'],
}


def fw_files():
    chips = [c for c in os.environ.get('RADEON_CHIPS', 'krackan').split(',') if c]
    bad = [c for c in chips if c not in FW_SETS]
    if bad:
        sys.exit(f'RADEON_CHIPS: unknown {bad}, known {sorted(FW_SETS)}')
    out = []
    for c in chips:
        out += [n for n in FW_SETS[c] if n not in out]
    return out


FW_FILES = fw_files()


def xnu_flags():
    if os.environ.get('SDK'):  # the headers Apple gives kext writers, as the other kexts here use them (portable/build.sh)
        h = f'{env("SDK")}/System/Library/Frameworks/Kernel.framework/Headers'
        inc = [f'-I{h}', '-idirafter', f'{HERE}/include', '-include', os.path.join(HERE, '..', 'portable', 'xnu_trap.h')]
    else:
        xnu, iokit = env('XNU'), env('IOKIT_HEADERS')
        inc = [f'-I{HERE}/include', f'-I{xnu}/EXTERNAL_HEADERS', f'-I{xnu}/bsd', f'-I{xnu}/osfmk', f'-I{xnu}/libkern',
               f'-I{xnu}/iokit', f'-I{xnu}/pexpert', f'-I{iokit}', f'-I{xnu}/osfmk/libsa']
    c = ['clang', '-target', 'x86_64-apple-macos12', '-mkernel', '-nostdinc', '-fno-builtin', '-fno-common',
         '-fno-asynchronous-unwind-tables', '-DKERNEL', '-DAPPLE', '-DNeXT', '-O2', '-Wall', '-c'] + inc
    cxx = ['clang++'] + c[1:] + ['-fapple-kext', '-std=gnu++17', '-fno-rtti', '-fno-exceptions', '-fno-use-cxa-atexit',
                                 '-mllvm', '-disable-atexit-based-global-dtor-lowering']
    return c, cxx


def firmware_object(out, c):
    """an object with xb_fw_table: {name, data, size} of the files in FW_FILES (none without FIRMWARE)"""
    fwdir = os.environ.get('FIRMWARE')
    d = os.path.join(out, 'fw')
    subprocess.run(['rm', '-rf', d], check=True)	# never carry firmware over from an earlier build
    os.makedirs(d, exist_ok=True)
    names = []
    if not fwdir:
        if os.environ.get('REQUIRE_FIRMWARE'):
            sys.exit('REQUIRE_FIRMWARE is set but FIRMWARE is not: no kext without firmware for the hardware')
        sys.stderr.write('\n*** NO FIRMWARE EMBEDDED (FIRMWARE not set): fine for QEMU, every amdgpu stage on the hardware '
                         'fails at the first request_firmware ***\n\n')
    if fwdir:
        for n in FW_FILES:
            src = os.path.join(fwdir, 'amdgpu', n + '.bin')
            dst = os.path.join(d, n + '.bin')
            if os.path.exists(src):
                subprocess.run(['cp', src, dst], check=True)
            elif os.path.exists(src + '.zst'):
                subprocess.run(['zstd', '-q', '-d', '-f', src + '.zst', '-o', dst], check=True)
            elif os.path.exists(src + '.xz'):
                open(dst, 'wb').write(subprocess.run(['xz', '-d', '-c', src + '.xz'], check=True, capture_output=True).stdout)
            else:
                sys.exit(f'firmware {src} not found')
            names.append(n)
    asm = ['.section __TEXT,__const']
    for k, n in enumerate(names):
        asm += ['.p2align 12', f'_xb_fw_{k}:', f'.incbin "{os.path.join(d, n + ".bin")}"', f'_xb_fw_{k}_end:']
    asm += ['.section __DATA,__const', '.p2align 3', '.globl _xb_fw_table', '_xb_fw_table:']
    for k, n in enumerate(names):
        asm += [f'.quad L_xb_fw_name_{k}', f'.quad _xb_fw_{k}', f'.quad _xb_fw_{k}_end - _xb_fw_{k}']
    asm += ['.quad 0', '.quad 0', '.quad 0', '.section __TEXT,__cstring']
    for k, n in enumerate(names):
        asm += [f'L_xb_fw_name_{k}:', f'.asciz "amdgpu/{n}.bin"']
    import hashlib
    with open(os.path.join(out, 'firmware.txt'), 'w') as f:
        f.write(f'# firmware embedded in AnathemaRadeon.kext (FIRMWARE={fwdir or "-"}); DCN DMCUB is never embedded\n')
        for n in names:
            b = open(os.path.join(d, n + '.bin'), 'rb').read()
            f.write(f'{hashlib.sha256(b).hexdigest()}  {len(b):8d}  amdgpu/{n}.bin\n')
        if not names:
            f.write('NONE\n')
    s_ = os.path.join(d, 'fw.s')
    open(s_, 'w').write('\n'.join(asm) + '\n')
    o = os.path.join(d, 'fw.o')
    rc, txt = run([c[0], '-target', 'x86_64-apple-macos12', '-c', s_, '-o', o])
    if rc:
        sys.exit(txt)
    return o, names


def check_lset(binary):
    """the linker set section must start and end with the two markers (sysinit.c walks between them)"""
    import struct
    d = subprocess.run(['llvm-objdump', '-s', '--section=__xkpi_lset', binary], capture_output=True, text=True).stdout
    data = bytearray()
    for l in d.splitlines():
        p = l.split()
        if len(p) < 2 or not all(ch in '0123456789abcdef' for ch in p[0]):
            continue
        data += b''.join(bytes.fromhex(w) for w in p[1:5] if len(w) == 8 and all(ch in '0123456789abcdef' for ch in w))
    ents = [struct.unpack('<QQ', data[i:i + 16]) for i in range(0, len(data) - 15, 16)]
    zero = [i for i, e in enumerate(ents) if e == (0, 0)]
    if len(ents) < 2 or zero != [0, len(ents) - 1]:
        sys.exit(f'linker set section: markers at {zero} of {len(ents)} entries, expected first and last')


def link_kext(out, fbsd_objs, njobs):
    c, cxx = xnu_flags()
    xdir = os.path.join(out, 'xnu')
    os.makedirs(xdir, exist_ok=True)
    xobjs, bad = [], []
    for f in XNU_SRCS:
        src = os.path.normpath(os.path.join(HERE, f))
        o = os.path.join(xdir, os.path.basename(f) + '.o')
        rc, txt = run((cxx if f.endswith('.cpp') else c) + [src, '-o', o])
        if rc:
            bad.append((src, txt))
        xobjs.append(o)
    report_bad(out, 'xnu', bad)
    fw_o, fw_names = firmware_object(out, c)
    xobjs.append(fw_o)
    # one namespace in the kext: FreeBSD-side names the XNU side also uses (panic, ...) get a prefix
    ximp = set(imports_of(xobjs, True))
    fdef = set()
    for o in fbsd_objs:
        for l in subprocess.run(['llvm-nm', '--defined-only', o], capture_output=True, text=True).stdout.splitlines():
            p = l.split()
            if len(p) == 3 and p[1] in 'TDSBC':
                fdef.add(p[2][1:])
    clash = sorted((ximp & fdef) - {n for n in fdef if n.startswith('xb_') or n.startswith('xkpi_')})
    ldir = os.path.join(out, 'link')
    os.makedirs(ldir, exist_ok=True)
    ren = os.path.join(ldir, 'rename.txt')
    open(ren, 'w').write(''.join(f'_{n} _xkpi_bsd_{n}\n' for n in clash))
    robjs = []
    for o in fbsd_objs:
        r = os.path.join(ldir, os.path.basename(os.path.dirname(o)) + '__' + os.path.basename(o))
        subprocess.run(['llvm-objcopy', f'--redefine-syms={ren}', o, r], check=True)
        robjs.append(r)
    fb_base = fbsd_flags(os.path.join(out, 'obj', 'gen'), env('FBSD_SYS'), os.path.join(out, 'shim'))
    stub_o, stubs = make_stubs(robjs, True, ldir, [x for x in fb_base if x != '-w'])
    objs = robjs[:-1] + [stub_o] + xobjs + robjs[-1:]	# lset_end stays last
    kext = os.path.join(out, 'AnathemaRadeon.kext')
    subprocess.run(['rm', '-rf', kext], check=True)
    os.makedirs(os.path.join(kext, 'Contents', 'MacOS'))
    binary = os.path.join(kext, 'Contents', 'MacOS', 'AnathemaRadeon')
    ld = os.environ.get('KEXTLD') or os.path.join(REPO, 'target', 'release', 'anathema-kextld')
    rc, txt = run([ld, '-o', binary] + objs)
    if rc:
        sys.exit(txt)
    # every defined symbol (kextld keeps the local ones) with its offset in the kext, for symbolize.py
    nm = subprocess.run(['llvm-nm', '--defined-only', '-n', binary], capture_output=True, text=True, check=True).stdout
    with open(os.path.join(out, 'AnathemaRadeon.map'), 'w') as f:
        f.writelines(f'{p[0]} {p[2]}\n' for p in (l.split() for l in nm.splitlines()) if len(p) == 3)
    subprocess.run(['cp', os.path.join(HERE, 'Info.plist'), os.path.join(kext, 'Contents')], check=True)
    check_lset(binary)
    und = subprocess.run(['llvm-nm', '-u', binary], capture_output=True, text=True).stdout.split()
    print(f'kext: {kext} ({os.path.getsize(binary)} bytes), {len(stubs)} panic stubs, {len(clash)} names prefixed, '
          f'{len(und)} imports for the collection linker, firmware: {len(fw_names)} files')
    open(os.path.join(out, 'kext-imports.txt'), 'w').write('\n'.join(und) + '\n')


def main():
    if len(sys.argv) == 3 and sys.argv[1] == '--host-test':
        return host_test(os.path.abspath(sys.argv[2]))
    if len(sys.argv) == 3 and sys.argv[1] == '--chip-test':
        return host_test(os.path.abspath(sys.argv[2]), chip=True)
    out = os.path.abspath(sys.argv[1]) if len(sys.argv) == 2 else sys.exit('usage: build.py [--host-test] OUT')
    njobs = int(os.environ.get('JOBS', os.cpu_count()))
    drm, sysdir, obj_root, base = setup(out)
    jobs = drmkmod_jobs(drm, sysdir, obj_root)
    bad = compile_all([(s, o, e) for _, s, o, e in jobs], lambda src: base, 'drmkmod', obj_root, njobs)
    print(f'drm-kmod: {len(jobs)} files, {len(bad)} failed')
    report_bad(out, 'drmkmod', bad)
    ldir = os.path.join(out, 'layer')
    srcs = layer_sources(sysdir, tests=True)
    ljobs = [(s_, os.path.join(ldir, n + '.o'), []) for s_, n in srcs]
    bad = compile_all(ljobs, lambda src: layer_flags(base, sysdir, src) if src else base, 'layer', ldir, njobs)
    report_bad(out, 'layer', bad)
    objs = [o for _, o, _ in ljobs[:1]] + [o for _, _, o, _ in jobs] + [o for _, o, _ in ljobs[1:]]
    print(f'licences: {check_licences(objs)} files read by the compiler, none of them GPL only')
    gs = [o for o in objs if re.search(r'%gs(?!:0x100\b)', subprocess.run(['llvm-objdump', '-d', '--no-show-raw-insn', o],
                                                                        capture_output=True, text=True).stdout)]
    if gs:
        sys.exit('objects that touch %gs (XNU per-CPU data): ' + ' '.join(gs))
    link_kext(out, objs, njobs)


if __name__ == '__main__':
    main()
