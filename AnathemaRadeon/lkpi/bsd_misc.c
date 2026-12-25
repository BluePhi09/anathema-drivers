/* SPDX-License-Identifier: MIT */
/* The rest of the FreeBSD kernel the layer stands in for: the console under printf(9) (FreeBSD's own
 * subr_prf.c formats, cnputs hands each line to xb_log), panic, the kernel environment (empty: boot-args are
 * read through xb_boot_arg), random bytes, CPU feature words, and the sysctl tree (accepted and dropped). */
#include "xkpi.h"
#include <sys/cons.h>
#include <sys/msgbuf.h>
#include <sys/sysctl.h>
#include <sys/tty.h>
#include <sys/bus.h>
#include <sys/interrupt.h>
#include <machine/cpufunc.h>
#include <machine/md_var.h>
#include <machine/specialreg.h>
#include <machine/cputypes.h>

int cn_mute;
struct tty *constty;
struct msgbuf consmsgbuf;
int log_open;
struct proc *initproc;
struct sx proctree_lock;
struct mtx msgbuf_lock;

void
cnputs(const char *s)
{
	xb_log(s, strlen(s));
}

void
cnputc(int c)
{
	char ch = c;

	xb_log(&ch, 1);
}

void
cnputsn(const char *s, size_t n)
{
	xb_log(s, n);
}

/* A panic (BUG(), a failed assertion, an unimplemented stub) on a thread the kext started, outside any critical
 * section, spin lock or interrupt-off region, stops only that thread: it unwinds to its start (kthread) or to the
 * kext's guarded call (xb_guarded_call), and macOS keeps running. What that thread held stays held; the GPU needs
 * a reboot. Anywhere else it is XNU's panic. */
static void
contain(const char *msg)
{
	struct thread *td = curthread;

	if (td->td_critnest != 0 || td->td_md.md_spinlock_count != 0)
		return;
	printf("xkpi: PANIC contained, only this thread stops (reboot before the GPU is used again): %s\n", msg);
	xb_backtrace();
	xb_abort_thread();	/* returns only when it cannot */
}

void
panic(const char *fmt, ...)
{
	char buf[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	contain(buf);
	xb_panic(buf);
}

void
kassert_panic(const char *fmt, ...)
{
	char buf[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	contain(buf);
	xb_panic(buf);
}

/* the kernel environment is empty */
char *
kern_getenv(const char *name)
{
	return (NULL);
}

void
freeenv(char *env)
{
}

/* a stage gate may answer (xkpi_amdgpu.c: amdgpu asks "hw.amdgpu.used.<pci>" right after IP discovery) */
int (*xkpi_testenv_hook)(const char *name);

int
testenv(const char *name)
{
	return (xkpi_testenv_hook != NULL ? xkpi_testenv_hook(name) : 0);
}

int
getenv_int(const char *name, int *data)
{
	return (0);
}

int
getenv_long(const char *name, long *data)
{
	return (0);
}

int
getenv_string(const char *name, char *data, int size)
{
	return (0);
}

int
kern_setenv(const char *name, const char *value)
{
	return (-1);
}

void
arc4random_buf(void *ptr, size_t len)
{
	/* xb_random would be XNU's read_random; the stack only uses this for ids */
	uint8_t *p = ptr;
	uint64_t x = xb_uptime_ns() * 0x9e3779b97f4a7c15ULL;

	while (len--) {
		x ^= x << 13;
		x ^= x >> 7;
		x ^= x << 17;
		*p++ = (uint8_t)x;
	}
}

uint32_t
arc4random(void)
{
	uint32_t v;

	arc4random_buf(&v, sizeof(v));
	return (v);
}

/* CPU feature words as FreeBSD's identcpu fills them */
u_int cpu_feature, cpu_feature2, amd_feature, amd_feature2, cpu_stdext_feature, cpu_stdext_feature2;
u_int cpu_high, cpu_exthigh, cpu_id, cpu_procinfo, cpu_vendor_id;
char cpu_vendor[20];

void
xkpi_cpu_init(void)
{
	u_int r[4];

	do_cpuid(0, r);
	cpu_high = r[0];
	((u_int *)cpu_vendor)[0] = r[1];
	((u_int *)cpu_vendor)[1] = r[3];
	((u_int *)cpu_vendor)[2] = r[2];
	cpu_vendor_id = strcmp(cpu_vendor, "AuthenticAMD") == 0 ? CPU_VENDOR_AMD : CPU_VENDOR_INTEL;
	do_cpuid(1, r);
	cpu_id = r[0];
	cpu_procinfo = r[1];
	cpu_feature = r[3];
	cpu_feature2 = r[2];
	if (cpu_high >= 7) {
		cpuid_count(7, 0, r);
		cpu_stdext_feature = r[1];
		cpu_stdext_feature2 = r[2];
	}
	do_cpuid(0x80000000, r);
	cpu_exthigh = r[0];
	if (cpu_exthigh >= 0x80000001) {
		do_cpuid(0x80000001, r);
		amd_feature = r[3];
		amd_feature2 = r[2];
	}
}

/* sysctl: modules hang their knobs in the tree; there is no tree, the knobs keep their defaults */
struct sysctl_oid sysctl___kern, sysctl___hw, sysctl___dev, sysctl___compat, sysctl___debug;	/* compat.linuxkpi: linux_compat.c */

/* one node stands for every added one (kobject needs a non-NULL oid; nothing reads it) */
static struct sysctl_oid sysctl_sink;

struct sysctl_oid *
sysctl_add_oid(struct sysctl_ctx_list *clist, struct sysctl_oid_list *parent, int nbr, const char *name, int kind,
    void *arg1, intmax_t arg2, int (*handler)(SYSCTL_HANDLER_ARGS), const char *fmt, const char *descr,
    const char *label)
{
	return (&sysctl_sink);
}

/* the tree keeps no children: walking a node's list finds nothing */
struct sysctl_oid *
sysctl_oid_list_RB_MINMAX(struct sysctl_oid_list *head, int val)
{
	return (NULL);
}

struct sysctl_oid *
sysctl_oid_list_RB_NEXT(struct sysctl_oid *elm)
{
	return (NULL);
}

int
sysctl_ctx_init(struct sysctl_ctx_list *c)
{
	if (c != NULL)
		TAILQ_INIT(c);
	return (0);
}

int
sysctl_ctx_free(struct sysctl_ctx_list *c)
{
	return (0);
}

int
sysctl_remove_oid(struct sysctl_oid *oidp, int del, int recurse)
{
	return (0);
}

int
sysctl_remove_name(struct sysctl_oid *parent, const char *name, int del, int recurse)
{
	return (0);
}

int
priv_check(struct thread *td, int priv)
{
	return (EPERM);
}

/* the stubs build.py generates for imports nothing defines end up here */
void
xkpi_unimplemented(const char *name)
{
	panic("xkpi: unimplemented %s called", name);
}

/* software interrupts: subr_taskqueue's SYSINITs ask for swi taskqueues, which nothing here uses */
int
swi_add(struct intr_event **eventp, const char *name, driver_intr_t handler, void *arg, int pri,
    enum intr_type flags, void **cookiep)
{
	return (ENXIO);
}

void
swi_sched(void *cookie, int flags)
{
	panic("xkpi: swi_sched: software interrupt taskqueues are not supported");
}

void *net_epoch_preempt;
