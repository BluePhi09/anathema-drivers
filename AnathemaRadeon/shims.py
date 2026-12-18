# SPDX-License-Identifier: MIT
# Shim headers for compiling FreeBSD/linuxkpi code as a Mach-O kext under XNU. They are generated from FreeBSD's own
# headers (BSD-2-Clause) at build time, each edit asserted, so a FreeBSD update fails loudly instead of silently.
# What they change and why:
#  - sys/linker_set.h: ELF sections named after the set do not exist in Mach-O (16-character names, no
#    __start_/__stop_ symbols). Every set entry becomes a {set name, pointer} pair in one section __DATA,__xkpi_lset
#    that lkpi/sysinit.c walks between two marker objects linked first and last.
#  - machine/pcpu.h, machine/pcpu_aux.h: FreeBSD reads curthread and per-CPU fields through %gs, which on XNU points
#    at XNU's own cpu_data: a silent wrong value. They go through xkpi_curthread()/xkpi_pcpu() instead; build.py
#    rejects any object that still touches %gs.
#  - sys/systm.h, sys/module.h: ELF data section names (.data.read_mostly, .data) become __DATA,__data.
#  - sys/pcpu.h: DPCPU variables (a linker set copied per CPU) become arrays indexed by CPU number.
#  - linux/jiffies.h: jiffies is read from the clock (there is no hardclock to advance a variable).
import os

LSET = '''struct __xkpi_lset { const char *set; const void *item; };
#define __MAKE_SET_QV(set, sym, qv)					\\
	static const struct __xkpi_lset					\\
	__set_##set##_sym_##sym __section("__DATA,__xkpi_lset")		\\
	__used = { #set, &(sym) }
'''


DPCPU = '''
#ifdef _KERNEL
/* xkpi shim (see shims.py): per-CPU variables are arrays, reached through a pointer */
#define XKPI_DPCPU_MAX 64
#undef DPCPU_DECLARE
#undef DPCPU_DEFINE
#undef DPCPU_DEFINE_STATIC
#undef DPCPU_PTR
#undef DPCPU_ID_PTR
/* a pointer to the array, so a declaration works with an incomplete type (sys/epoch.h) */
#define DPCPU_DECLARE(t, n)	extern t *DPCPU_NAME(n)
#define DPCPU_DEFINE(t, n)	\\
    static t xkpi_dpcpu_##n[XKPI_DPCPU_MAX]; t *DPCPU_NAME(n) = xkpi_dpcpu_##n
#define DPCPU_DEFINE_STATIC(t, n) \\
    static t xkpi_dpcpu_##n[XKPI_DPCPU_MAX]; static t *DPCPU_NAME(n) = xkpi_dpcpu_##n
#define DPCPU_PTR(n)		(&DPCPU_NAME(n)[curcpu])
#define DPCPU_ID_PTR(i, n)	(&DPCPU_NAME(n)[(i)])
#endif
'''


def edit(text, old, new, path, count=1):
    n = text.count(old)
    if n != count:
        raise SystemExit(f'shims: {path}: expected {count}x {old!r}, found {n}')
    return text.replace(old, new)


def write(sysdir, shim):
    files = {}
    p = 'sys/linker_set.h'
    t = open(f'{sysdir}/{p}').read()
    start = t.index('#define __MAKE_SET_QV(set, sym, qv)')
    end = t.index('#define __MAKE_SET(set, sym)')
    t = t[:start] + LSET + t[end:]
    # SET_BEGIN/SET_FOREACH still name __start_set_*: iterating a set fails the link (no such symbol)
    files[p] = t

    p = 'sys/module.h'
    files[p] = edit(open(f'{sysdir}/{p}').read(), '__section(".data")', '__section("__DATA,__data")', p, 2)

    p = 'sys/systm.h'
    t = open(f'{sysdir}/{p}').read()
    for s in ('.data.read_mostly', '.data.read_frequently', '.data.exclusive_cache_line'):
        t = edit(t, f'__section("{s}")', '__section("__DATA,__data")', p)
    files[p] = t

    p = 'sys/pcpu.h'
    t = open(f'{sysdir}/{p}').read()
    # DPCPU: FreeBSD copies a linker set per CPU; here every per-CPU variable is an array indexed by CPU number
    t = t.rstrip()
    if not t.endswith('#endif /* !_SYS_PCPU_H_ */'):
        raise SystemExit(f'shims: {p}: unexpected end')
    t = t[:-len('#endif /* !_SYS_PCPU_H_ */')] + DPCPU + '#endif /* !_SYS_PCPU_H_ */\n'
    files[p] = t

    p = 'compat/linuxkpi/common/include/linux/jiffies.h'
    t = open(f'{sysdir}/{p}').read()
    # jiffies is a variable hardclock() advances; without a hardclock it is read from the clock
    t = edit(t, 'extern unsigned long jiffies;', 'unsigned long xkpi_jiffies(void);\n#define jiffies (xkpi_jiffies())\n/* */', p)
    files['linux/jiffies.h'] = t

    # machine/: wrap with #include_next and replace the %gs accessors afterwards
    files['machine/pcpu.h'] = '''/* xkpi shim: per-CPU access without %gs (see shims.py) */
#include_next <machine/pcpu.h>
#ifdef _KERNEL
struct pcpu *xkpi_pcpu(void);
#undef get_pcpu
#undef __PCPU_PTR
#undef __PCPU_GET
#undef __PCPU_ADD
#undef __PCPU_SET
#define get_pcpu()		(xkpi_pcpu())
#define __PCPU_PTR(name)	(&xkpi_pcpu()->name)
#define __PCPU_GET(name)	(xkpi_pcpu()->name)
#define __PCPU_ADD(name, val)	do { xkpi_pcpu()->name += (val); } while (0)
#define __PCPU_SET(name, val)	do { xkpi_pcpu()->name = (val); } while (0)
#endif
'''
    files['machine/pcpu_aux.h'] = '''/* xkpi shim: curthread without %gs (see shims.py) */
#include_next <machine/pcpu_aux.h>
struct thread *xkpi_curthread(void) __pure2;
#undef curthread
#define curthread (xkpi_curthread())
'''
    for rel, text in files.items():
        dst = os.path.join(shim, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if not os.path.exists(dst) or open(dst).read() != text:
            open(dst, 'w').write(text)
