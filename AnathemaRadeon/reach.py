#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Which panic stubs can the kext reach? A static reference graph over the linked objects (build.py's OUT/link and
# OUT/xnu): an edge for every relocation from the symbol it sits in to the symbol it names (calls, function pointers
# in tables, data). Roots: the kext's entry (xkpi_main), the layer's start, every linker-set entry (sysinits,
# modules). Cut: IP blocks of other chips (CUT_BLOCKS) and tables only userland reaches (CUT_TABLES). It
# over-approximates (a table reached means all its functions are), so what it calls reachable is worth a look, and
# what it calls unreachable is not on any path from the roots.
# usage: reach.py OUT [STUB...]   prints each reachable stub with one shortest path
import collections, os, re, subprocess, sys

# the blocks amdgpu adds on Krackan for the P1a stages (discovery logs: soc21_common gmc_v11_0 ih_v6_1 psp smu
# gfx_v11_0 sdma_v6_0 vcn_v4_0_5 [jpeg vpe masked off] mes_v11_0)
KEEP_BLOCKS = {'soc21_common_ip_block', 'gmc_v11_0_ip_block', 'ih_v6_1_ip_block', 'psp_v13_0_ip_block',
               'psp_v13_0_4_ip_block', 'psp_v14_0_ip_block', 'smu_v14_0_ip_block', 'gfx_v11_0_ip_block',
               'sdma_v6_0_ip_block', 'mes_v11_0_ip_block', 'vcn_v4_0_5_ip_block'}
# entry tables only userland reaches (ioctls, file operations): no /dev node is published
CUT_TABLES = {'amdgpu_ioctls_kms', 'drm_ioctls', 'amdgpu_driver_kms_fops', 'drm_stub_fops', 'linuxfileops',
              'linux_dev_fops', 'drm_fops', 'dma_buf_fops', 'sync_file_fops',
              # Linux' own way into suspend/resume: here xkpi_sleep.c calls amdgpu_device_suspend/_resume itself (radeonsleep=3)
              'amdgpu_pm_ops'}


def objects(out):
    return [os.path.join(out, 'link', f) for f in sorted(os.listdir(os.path.join(out, 'link'))) if f.endswith('.o')] + \
           [os.path.join(out, 'xnu', f) for f in sorted(os.listdir(os.path.join(out, 'xnu'))) if f.endswith('.o')]


def parse(o):
    sects = []  # (name, vma, size)
    for l in subprocess.run(['llvm-objdump', '-h', o], capture_output=True, text=True).stdout.splitlines():
        p = l.split()
        if len(p) >= 4 and p[0].isdigit():
            sects.append((p[1], int(p[3], 16), int(p[2], 16)))
    syms = []  # (addr, name, local, sectname)
    for l in subprocess.run(['llvm-objdump', '--syms', o], capture_output=True, text=True).stdout.splitlines():
        m = re.match(r'([0-9a-f]{16}) (.{7}) (\S+)\s+(?:\.hidden\s+)?(\S+)$', l)
        if not m or m.group(3) == '*UND*':
            continue
        syms.append((int(m.group(1), 16), m.group(4), 'l' in m.group(2)[:1], m.group(3)))
    rel = []  # (abs address, target)
    cur, used = None, collections.Counter()
    for l in subprocess.run(['llvm-objdump', '-r', o], capture_output=True, text=True).stdout.splitlines():
        m = re.match(r'RELOCATION RECORDS FOR \[(.*)\]:', l)
        if m:
            name = m.group(1)
            cands = [s for s in sects if s[0] == name]
            cur = cands[used[name]] if used[name] < len(cands) else None
            used[name] += 1
            continue
        p = l.split()
        if cur and len(p) >= 3 and re.fullmatch(r'[0-9a-f]+', p[0]):
            rel.append((cur[1] + int(p[0], 16), re.split(r'@|[+-]0x', p[2])[0]))
    return sects, syms, rel


def main():
    out = sys.argv[1]
    stubs = set(open(os.path.join(out, 'link', 'stubs.txt')).read().split())
    graph = collections.defaultdict(set)
    roots = set()
    defined_global = {}
    per_obj = []
    for o in objects(out):
        sects, syms, rel = parse(o)
        per_obj.append((o, sects, syms, rel))
        for a, n, loc, s in syms:
            if not loc:
                defined_global[n] = n
    for o, sects, syms, rel in per_obj:
        base = os.path.basename(o)

        def node(name, loc):
            return f'{base}:{name}' if loc else name
        local_names = {n for a, n, loc, s in syms if loc}
        by_sect = collections.defaultdict(list)
        for a, n, loc, s in syms:
            for sn, vma, size in sects:
                if vma <= a < vma + size or (size == 0 and a == vma):
                    by_sect[(sn, vma)].append((a, node(n, loc)))
                    break
        for k in by_sect:
            by_sect[k].sort()
        for k, lst in by_sect.items():
            if k[0] == '__xkpi_lset':	# only the sets the layer runs (sysctl and module metadata it does not)
                roots.update(n for a, n in lst if '__set_sysinit_set_sym' in n or '__set_sysuninit_set_sym' in n)
        for addr, target in rel:
            src = None
            for (sn, vma), lst in by_sect.items():
                size = next(s[2] for s in sects if s[0] == sn and s[1] == vma)
                if vma <= addr < vma + size:
                    before = [n for a, n in lst if a <= addr]
                    src = before[-1] if before else f'{base}:<{sn}>'
                    break
            if src is None:
                continue
            if target in local_names:
                dst = node(target, True)
            elif any(target == s[0] for s in sects):	# a section-relative reference: all of that section
                for (sn, vma), lst in by_sect.items():
                    if sn == target:
                        graph[src].update(n for a, n in lst)
                continue
            else:
                dst = target
            graph[src].add(dst)
    # what the gate lets programs call (xkpi_gate.h); the ioctl tables themselves stay cut
    roots.update({'_amdgpu_drm_ioctl', '_drm_ioctl', '_drm_release', '_drm_version', '_drm_getclient', '_drm_getcap', '_drm_gem_close_ioctl', '_amdgpu_gem_create_ioctl', '_amdgpu_gem_mmap_ioctl', '_amdgpu_ctx_ioctl', '_amdgpu_bo_list_ioctl', '_amdgpu_cs_ioctl', '_amdgpu_info_ioctl', '_amdgpu_gem_metadata_ioctl', '_amdgpu_gem_wait_idle_ioctl', '_amdgpu_gem_va_ioctl', '_amdgpu_cs_wait_ioctl', '_amdgpu_cs_wait_fences_ioctl', '_amdgpu_gem_op_ioctl', '_amdgpu_vm_ioctl', '_amdgpu_cs_fence_to_handle_ioctl', '_drm_syncobj_create_ioctl', '_drm_syncobj_destroy_ioctl', '_drm_syncobj_wait_ioctl', '_drm_syncobj_reset_ioctl', '_drm_syncobj_signal_ioctl', '_drm_syncobj_timeline_wait_ioctl', '_drm_syncobj_query_ioctl', '_drm_syncobj_transfer_ioctl', '_drm_syncobj_timeline_signal_ioctl'})
    roots.update({'_xkpi_gate_open', '_xkpi_gate_close', '_xkpi_gate_ioctl', '_xkpi_gate_mmap', '_xkpi_gate_munmap', '_xkpi_pc_sleeps', '_xkpi_wake', '_xkpi_awake_call', '_xkpi_main', '_xkpi_init', '_xkpi_selftest_bsd', '_xkpi_selftest_linux', '_xkpi_selftest_drm'})

    def plain(n):
        n = n.split(':')[-1]
        return n[1:] if n.startswith('_') else n

    def cut(n):
        p = plain(n)
        return (p.endswith('_ip_block') and p not in KEEP_BLOCKS) or p in CUT_TABLES
    parent = {r: None for r in roots}
    q = collections.deque(roots)
    while q:
        n = q.popleft()
        for d in graph.get(n, ()):
            if d not in parent and not cut(d):
                parent[d] = n
                q.append(d)
    want = set(sys.argv[2:]) or stubs
    hit = sorted(s for s in want if '_' + s in parent)
    print(f'{len(hit)} of {len(want)} stubs reachable ({len(parent)} symbols reached)')
    for s in hit:
        path, n = [], '_' + s
        while n is not None:
            path.append(plain(n))
            n = parent[n]
        print(f'{s}:  ' + ' <- '.join(path[:9]) + (' <- ...' if len(path) > 9 else ''))


if __name__ == '__main__':
    main()
