/* SPDX-License-Identifier: MIT */
/* The machine around the pretend Cezanne: xb_host.c, with real "physical" memory (a memfd, mapped at its own address, so that a
 * page can be shown to a program at a second place), the chip's BARs and its interrupt. Every access of the driver to the
 * register and doorbell BARs is caught (the pages have no rights) and decoded, so nothing gets past the model whatever way it takes. */
#define xb_pages_alloc	theirs_pages_alloc
#define xb_pages_free	theirs_pages_free
#define xb_vtophys	theirs_vtophys
#define xb_physmap	theirs_physmap
#define xb_vmap		theirs_vmap
#define xb_vunmap	theirs_vunmap
#define xb_user_map	theirs_user_map
#define xb_user_unmap	theirs_user_unmap
#define xb_mem_bytes	theirs_mem_bytes
#define xb_acpi_table	theirs_acpi_table
#define AcpiGetTable	theirs_AcpiGetTable
#define xb_boot_fb	theirs_boot_fb
#define xb_pci_info(d, i)	theirs_pci_info(d, i)
#define xb_pci_enable	theirs_pci_enable
#define xb_irq_register	theirs_irq_register
#define xb_irq_enable	theirs_irq_enable
#define xb_irq_disable	theirs_irq_disable
#define xb_irq_free	theirs_irq_free
#define xb_panic	theirs_panic
#define xb_ncpus	theirs_ncpus
#define xb_cpu	theirs_cpu
#define xb_copyin	theirs_copyin
#define xb_copyout	theirs_copyout
#define xb_backtrace	theirs_backtrace
#include "../../xb/xb_host.c"
#undef xb_pages_alloc
#undef xb_pages_free
#undef xb_vtophys
#undef xb_physmap
#undef xb_vmap
#undef xb_vunmap
#undef xb_user_map
#undef xb_user_unmap
#undef xb_mem_bytes
#undef xb_acpi_table
#undef AcpiGetTable
#undef xb_boot_fb
#undef xb_pci_info
#undef xb_pci_enable
#undef xb_irq_register
#undef xb_irq_enable
#undef xb_irq_disable
#undef xb_irq_free
#undef xb_panic
#undef xb_ncpus
#undef xb_cpu
#undef xb_copyin
#undef xb_copyout
#undef xb_backtrace
#include <errno.h>
#include <signal.h>
#include <ucontext.h>
#include <asm/prctl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include "cez_host.h"

#define RAM	0x1000000000ull		/* bus address = address in this process */
#define VRAM	0x3000000000ull
#define BAR0	0x3100000000ull
#define BAR2	0x3200000000ull
#define BAR5	0x3300000000ull
#define VMAPS	0x4000000000ull
#define USERS	0x5000000000ull
enum { RAM_PAGES = 1 << 19, NVMAP = 4096 };	/* 2 GiB */

static int ram_fd, vram_fd;
static uint8_t used[RAM_PAGES];		/* 1: the driver's, 2: given back, but a program still maps it */
static uint16_t shown[RAM_PAGES];	/* mappings in programs */
static uint8_t kmapped[RAM_PAGES];	/* the kernel's own by physical address (xb_vmap) */
static unsigned long live;
static pthread_mutex_t mem_lock = PTHREAD_MUTEX_INITIALIZER, chip_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t chip_cv = PTHREAD_COND_INITIALIZER, irq_cv = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t irq_lock = PTHREAD_MUTEX_INITIALIZER;
static struct cez *chip;
static uintptr_t at_pc, at_bp;		/* the driver's code at the registers now, for the reports */
static int kicked, irq_pending, irq_on, verbose;
static unsigned int nerr;
static void (*irq_fn)(void *);
static void *irq_arg;
int cez_host_expect_panic;

static void
frames(uintptr_t pc, uintptr_t bp)
{
	int i;

	fprintf(stderr, "code %#lx", (unsigned long)pc);
	for (i = 0; i < 14 && bp > 4096 && (bp & 7) == 0; i++) {
		uintptr_t *f = (uintptr_t *)bp;

		if (f[1] < 0x400000 || f[1] > 0x10000000)
			break;
		fprintf(stderr, " %#lx", (unsigned long)f[1] - 1);
		if (f[0] <= bp)
			break;
		bp = f[0];
	}
	fprintf(stderr, "\n");
}

static void
host_panic(const char *s)
{
	if (cez_host_expect_panic) {
		printf("PANIC, as expected: %s\n", s);
		fflush(stdout);
		_exit(42);
	}
	fprintf(stderr, "PANIC: %s\n", s);
	frames(0, (uintptr_t)__builtin_frame_address(0));
	_exit(3);
}

/* ---- pages ---- */

struct pg { size_t first, n; };

void *
xb_pages_alloc(size_t size, int contig, uint64_t max_phys, void **handle)
{
	static size_t hint;
	size_t n = (size + 4095) / 4096, i, run = 0, tried;
	struct pg *h;

	pthread_mutex_lock(&mem_lock);
	for (tried = 0, i = hint; tried < 2 * (size_t)RAM_PAGES; tried++, i++) {
		if (i >= RAM_PAGES)
			i = run = 0;
		run = used[i] ? 0 : run + 1;
		if (run == n)
			break;
	}
	if (run != n) {
		pthread_mutex_unlock(&mem_lock);
		return (NULL);
	}
	h = malloc(sizeof(*h));
	h->first = i + 1 - n;
	h->n = n;
	memset(used + h->first, 1, n);
	hint = i + 1;		/* freed pages come back late: a use after free meets nobody else's data, but an unused page */
	live += n;
	pthread_mutex_unlock(&mem_lock);
	*handle = h;
	return ((void *)(uintptr_t)(RAM + h->first * 4096));
}

void
xb_pages_free(void *handle)
{
	struct pg *h = handle;
	size_t i;

	pthread_mutex_lock(&chip_lock);
	at_pc = (uintptr_t)__builtin_return_address(0);
	at_bp = *(uintptr_t *)__builtin_frame_address(0);
	for (i = 0; i < h->n; i++)
		cez_page_freed(chip, RAM + (h->first + i) * 4096);
	at_pc = 0;
	pthread_mutex_unlock(&chip_lock);
	pthread_mutex_lock(&mem_lock);
	for (i = h->first; i < h->first + h->n; i++) {
		if (kmapped[i] != 0) {	/* macOS counts these mappings as it does a program's */
			fprintf(stderr, "page %zu of %zu\n", i - h->first, h->n);
			host_panic("pmap_recycle_page: page is referenced (the kernel still maps it)");
		}
		if (shown[i] != 0)		/* mapped through its owner, so macOS keeps the page for whoever still maps it */
			used[i] = 2;
		else
			used[i] = 0;
	}
	live -= h->n;
	pthread_mutex_unlock(&mem_lock);
	for (i = h->first; i < h->first + h->n; i++)
		if (used[i] == 0)
			madvise((void *)(uintptr_t)(RAM + i * 4096), 4096, MADV_REMOVE);
	free(h);
}

uint64_t cez_host_vram(void) { return (VRAM); }
unsigned long cez_host_pages(void) { return (live); }

static struct vm_area { uintptr_t va; unsigned n; uint64_t *pa; } areas[NVMAP];

uint64_t
xb_vtophys(const void *va)
{
	uintptr_t a = (uintptr_t)va;
	int i;

	if (a >= VMAPS && a < USERS)
		for (i = 0; i < NVMAP; i++)
			if (areas[i].pa != NULL && a >= areas[i].va && a < areas[i].va + areas[i].n * 4096ull)
				return (areas[i].pa[(a - areas[i].va) / 4096] + (a & 4095));
	return (a);
}

void xb_physmap(uint64_t *base, uint64_t *size) { *base = 0; *size = 1ULL << 47; }

static int
map_page(uintptr_t at, uint64_t pa, int prot)
{
	int fd = pa >= VRAM && pa < VRAM + CEZ_VRAM ? vram_fd : ram_fd;

	if (fd == ram_fd && (pa < RAM || pa >= RAM + (uint64_t)RAM_PAGES * 4096))
		return (-1);
	return (mmap((void *)at, 4096, prot, MAP_SHARED | MAP_FIXED, fd, (off_t)(pa - (fd == ram_fd ? RAM : VRAM))) == MAP_FAILED ? -1 : 0);
}

void *
xb_vmap(const uint64_t *phys, unsigned count, int cache, void **handle)
{
	static uintptr_t next = VMAPS;
	uintptr_t va;
	unsigned i;
	int k;

	pthread_mutex_lock(&mem_lock);
	va = next;
	next += (count + 1) * 4096ull;
	for (i = 0; i < count; i++)
		if (phys[i] >= RAM && phys[i] < RAM + (uint64_t)RAM_PAGES * 4096)
			kmapped[(phys[i] - RAM) / 4096]++;
	for (k = 0; k < NVMAP && areas[k].pa != NULL; k++)
		;
	if (k == NVMAP)
		host_panic("too many vmaps for the test");
	areas[k].va = va;
	areas[k].n = count;
	areas[k].pa = malloc(count * 8);
	memcpy(areas[k].pa, phys, count * 8);
	pthread_mutex_unlock(&mem_lock);
	for (i = 0; i < count; i++)
		if (map_page(va + i * 4096ull, phys[i], PROT_READ | PROT_WRITE) != 0)
			return (NULL);
	*handle = &areas[k];
	return ((void *)va);
}

void
xb_vunmap(void *handle)
{
	struct vm_area *a = handle;
	unsigned i;

	if (a == NULL)
		return;
	munmap((void *)a->va, a->n * 4096ull);
	pthread_mutex_lock(&mem_lock);
	for (i = 0; i < a->n; i++)
		if (a->pa[i] >= RAM && a->pa[i] < RAM + (uint64_t)RAM_PAGES * 4096)
			kmapped[(a->pa[i] - RAM) / 4096]--;
	free(a->pa);
	a->pa = NULL;
	pthread_mutex_unlock(&mem_lock);
}

uint64_t xb_mem_bytes(void) { return (4ull << 30); }

/* CEZ_CPUS: fewer processors than the PC has; the layer makes as many worker threads */
int
xb_ncpus(void)
{
	static int n;

	if (n == 0)
		n = getenv("CEZ_CPUS") != NULL ? atoi(getenv("CEZ_CPUS")) : theirs_ncpus();
	return (n);
}

int xb_cpu(void) { return (theirs_cpu() % xb_ncpus()); }
uint64_t cez_host_mem(void) { return (4096); }

/* ---- programs ---- */

static struct umapping { uintptr_t va; size_t n; uint64_t *pa; int driver; } umaps[1024];

static struct umapping *
show(const uint64_t *phys, size_t n, uintptr_t at, int driver)
{
	static uintptr_t next = USERS;
	struct umapping *u = NULL;
	size_t i;

	pthread_mutex_lock(&mem_lock);
	for (i = 0; i < 1024 && u == NULL; i++)
		if (umaps[i].pa == NULL)
			u = &umaps[i];
	if (u != NULL) {
		u->va = at ? at : next;
		if (!at)
			next += (n + 16) * 4096;
		u->n = n;
		u->driver = driver;
		u->pa = malloc(n * 8);
		memcpy(u->pa, phys, n * 8);
		for (i = 0; i < n; i++) {
			if (phys[i] >= RAM && phys[i] < RAM + (uint64_t)RAM_PAGES * 4096)
				shown[(phys[i] - RAM) / 4096]++;
			map_page(u->va + i * 4096, phys[i], PROT_READ | PROT_WRITE);
		}
	}
	pthread_mutex_unlock(&mem_lock);
	return (u);
}

static void
hide(struct umapping *u)
{
	size_t i;

	pthread_mutex_lock(&mem_lock);
	munmap((void *)u->va, u->n * 4096);
	for (i = 0; i < u->n; i++)
		if (u->pa[i] >= RAM && u->pa[i] < RAM + (uint64_t)RAM_PAGES * 4096) {
			size_t k = (u->pa[i] - RAM) / 4096;

			if (--shown[k] == 0 && used[k] == 2)
				used[k] = 0;
		}
	free(u->pa);
	u->pa = NULL;
	pthread_mutex_unlock(&mem_lock);
}

void *
xb_user_map(void *task, void *handle, size_t size, uint64_t fixed, uint64_t *addr)
{
	struct pg *h = handle;
	uint64_t *pa = malloc(h->n * 8);
	struct umapping *u;
	size_t i;

	for (i = 0; i < h->n; i++)
		pa[i] = RAM + (h->first + i) * 4096;
	u = size <= h->n * 4096 ? show(pa, size / 4096, (uintptr_t)fixed, 1) : NULL;
	free(pa);
	if (u != NULL)
		*addr = u->va;
	return (u);
}

void xb_user_unmap(void *handle) { hide(handle); }

void *
cez_prog_remap(void *addr, size_t len)
{
	uint64_t *pa = malloc(len / 4096 * 8);
	struct umapping *u = NULL;
	size_t i;

	for (i = 0; i < 1024; i++)
		if (umaps[i].pa != NULL && (uintptr_t)addr >= umaps[i].va && (uintptr_t)addr + len <= umaps[i].va + umaps[i].n * 4096) {
			memcpy(pa, umaps[i].pa + ((uintptr_t)addr - umaps[i].va) / 4096, len / 4096 * 8);
			u = show(pa, len / 4096, 0, 0);
			break;
		}
	free(pa);
	return (u != NULL ? (void *)u->va : NULL);
}

void
cez_prog_unmap(void *addr, size_t len)
{
	size_t i;

	for (i = 0; i < 1024; i++)
		if (umaps[i].pa != NULL && !umaps[i].driver && (addr == NULL || umaps[i].va == (uintptr_t)addr))
			hide(&umaps[i]);
}

void cez_prog_exit(void) { cez_prog_unmap(NULL, 0); }

/* ---- the chip ---- */

static int
chip_dma(void *ctx, uint64_t pa, void *buf, unsigned len, int write)
{
	size_t first = (pa - RAM) / 4096, last = (pa + len - 1 - RAM) / 4096;

	if (pa < RAM || last >= RAM_PAGES || used[first] != 1 || used[last] != 1)
		return (-1);
	if (write)
		memcpy((void *)(uintptr_t)pa, buf, len);
	else
		memcpy(buf, (void *)(uintptr_t)pa, len);
	return (0);
}

static void
chip_irq(void *ctx)
{
	pthread_mutex_lock(&irq_lock);
	irq_pending = 1;
	pthread_cond_signal(&irq_cv);
	pthread_mutex_unlock(&irq_lock);
}

static void
chip_error(void *ctx, const char *text)
{
	if (nerr++ < 60) {
		printf("CHIP ERROR: %s\n", text);
		if (at_pc != 0)
			frames(at_pc, at_bp);
	}
	if (nerr == 1 && getenv("CEZ_STOP") != NULL)
		abort();
}

static void chip_kick(void *ctx) { kicked = 1; pthread_cond_signal(&chip_cv); }
static uint64_t chip_now(void *ctx) { return (xb_uptime_ns()); }

static void *
chip_thread(void *arg)
{
	int r = 0;

	pthread_mutex_lock(&chip_lock);
	for (;;) {
		if (r == 0 && !kicked)
			pthread_cond_wait(&chip_cv, &chip_lock);
		kicked = 0;
		r = cez_run(chip);
		if (r != 0) {		/* let the processor at the registers in between */
			pthread_mutex_unlock(&chip_lock);
			usleep(r == 2 ? 50 : 0);
			pthread_mutex_lock(&chip_lock);
		}
	}
	return (NULL);
}

static void *
irq_thread(void *arg)
{
	void *jmp[5];

	pthread_mutex_lock(&irq_lock);
	for (;;) {
		while (!irq_pending || !irq_on || irq_fn == NULL)
			pthread_cond_wait(&irq_cv, &irq_lock);
		irq_pending = 0;
		pthread_mutex_unlock(&irq_lock);
		my_frame = jmp;
		if (__builtin_setjmp(jmp) == 0)
			irq_fn(irq_arg);
		my_frame = NULL;
		pthread_mutex_lock(&irq_lock);
	}
	return (NULL);
}

/* the moves a compiler makes of readl and writel; anything else stops the test */
static void
trap(int sig, siginfo_t *si, void *uc)
{
	static const int regs[16] = { REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI, REG_R8, REG_R9, REG_R10,
	    REG_R11, REG_R12, REG_R13, REG_R14, REG_R15 };
	greg_t *g = ((ucontext_t *)uc)->uc_mcontext.gregs;
	const uint8_t *ip = (const uint8_t *)g[REG_RIP], *s = ip;
	uint64_t a = (uint64_t)si->si_addr, v = 0;
	int size = 4, rex = 0, w16 = 0, op, modrm, reg, write, imm = 0, xchg = 0;
	uint32_t off;

	if (a == 0x100) {	/* FreeBSD's barrier, lock addl $0,%gs:0x100: XNU has its per-CPU data there, a Linux thread nothing */
		static uint8_t gs[4096];

		syscall(SYS_arch_prctl, ARCH_SET_GS, gs);
		return;
	}
	if (!(a >= BAR5 && a < BAR5 + CEZ_MMIO) && !(a >= BAR2 && a < BAR2 + CEZ_DOORBELL)) {
		fprintf(stderr, "fault at %#llx\n", (unsigned long long)a);
		frames((uintptr_t)ip, (uintptr_t)g[REG_RBP]);
		_exit(3);
	}
	if (*ip == 0xf0)
		ip++;
	if (*ip == 0x66)
		w16 = 1, ip++;
	if ((*ip & 0xf0) == 0x40)
		rex = *ip++;
	op = *ip++;
	switch (op) {
	case 0x89: write = 1; break;
	case 0x8b: write = 0; break;
	case 0xc7: write = 1, imm = 1; break;
	case 0x87: write = 1, xchg = 1; break;
	default:
		fprintf(stderr, "register access with an unknown instruction: %02x %02x %02x %02x at %p\n", s[0], s[1], s[2], s[3], (void *)s);
		_exit(3);
	}
	size = rex & 8 ? 8 : w16 ? 2 : 4;
	modrm = *ip++;
	reg = (modrm >> 3 & 7) | (rex & 4) << 1;
	if ((modrm & 7) == 4) {
		int sib = *ip++;

		if ((sib & 7) == 5 && modrm >> 6 == 0)
			ip += 4;
	} else if ((modrm & 0xc7) == 5)
		ip += 4;
	ip += modrm >> 6 == 1 ? 1 : modrm >> 6 == 2 ? 4 : 0;
	if (imm) {
		int32_t x = 0;

		memcpy(&x, ip, size == 2 ? 2 : 4);
		ip += size == 2 ? 2 : 4;
		v = (uint64_t)(int64_t)x;
	} else
		v = (uint64_t)g[regs[reg]];
	if (size == 4)
		v &= 0xffffffff;
	pthread_mutex_lock(&chip_lock);
	at_pc = (uintptr_t)s;
	at_bp = (uintptr_t)g[REG_RBP];
	if (a >= BAR5) {
		off = (uint32_t)(a - BAR5);
		if (size != 4 || (off & 3)) {
			printf("CHIP ERROR: register %#x touched with %d bytes\n", off, size);
			nerr++;
		} else if (write && !xchg)
			cez_mmio_write(chip, off, (uint32_t)v);
		else
			g[regs[reg]] = cez_mmio_read(chip, off);
	} else if (write)
		cez_doorbell(chip, (uint32_t)(a - BAR2), v, size);
	else
		g[regs[reg]] = 0;
	at_pc = 0;
	pthread_mutex_unlock(&chip_lock);
	g[REG_RIP] = (greg_t)(uintptr_t)ip;
}

/* kill -USR1: where a thread is */
static void
where(int sig, siginfo_t *si, void *uc)
{
	greg_t *g = ((ucontext_t *)uc)->uc_mcontext.gregs;

	uintptr_t *sp = (uintptr_t *)g[REG_RSP], me = (uintptr_t)xb_thread_id();
	char s[600];
	int i, k, n;

	/* the C library keeps no frame pointers: every address on the stack that looks like code of ours */
	n = snprintf(s, sizeof(s), "code %#lx", (unsigned long)g[REG_RIP]);
	for (i = k = 0; i < 1200 && k < 22; i++)
		if (sp[i] > 0x401000 && sp[i] < 0x790000 && n < 560)
			n += snprintf(s + n, sizeof(s) - (size_t)n, " %#lx", (unsigned long)sp[i] - 1), k++;
	snprintf(s + n, sizeof(s) - (size_t)n, "\n");
	(void)me;
	if (write(2, s, strlen(s)) < 0)
		_exit(4);
}

void cez_host_lock(void) { pthread_mutex_lock(&chip_lock); }
void cez_host_unlock(void) { pthread_mutex_unlock(&chip_lock); }
struct cez *cez_host_chip(void) { return (chip); }
void *cez_host_pci(void) { return (&xb_host_pci); }
int cez_host_software(void) { return (xb_host_lost); }
unsigned int cez_host_errors(void) { return (nerr); }

static void *
fixed(uint64_t at, size_t len, int prot, int fd)
{
	void *p = mmap((void *)(uintptr_t)at, len, prot, MAP_FIXED_NOREPLACE | (fd < 0 ? MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE : MAP_SHARED), fd, 0);

	if (p == MAP_FAILED) {
		perror("mmap");
		exit(2);
	}
	return (p);
}

void
cez_host_start(void)
{
	static const struct cez_ops ops = { chip_dma, chip_irq, chip_error, chip_kick, chip_now };
	struct sigaction sa = { .sa_sigaction = trap, .sa_flags = SA_SIGINFO | SA_NODEFER };
	pthread_t t;
	uint8_t *cfg = xb_host_pci.cfg;

	ram_fd = memfd_create("ram", 0);
	vram_fd = memfd_create("vram", 0);
	if (ftruncate(ram_fd, (off_t)RAM_PAGES * 4096) != 0 || ftruncate(vram_fd, CEZ_VRAM) != 0)
		exit(2);
	fixed(RAM, (size_t)RAM_PAGES * 4096, PROT_READ | PROT_WRITE, ram_fd);
	fixed(VRAM, CEZ_VRAM, PROT_READ | PROT_WRITE, vram_fd);
	fixed(BAR0, CEZ_BAR0, PROT_READ | PROT_WRITE, vram_fd);
	fixed(BAR2, CEZ_DOORBELL, PROT_NONE, -1);
	fixed(BAR5, CEZ_MMIO, PROT_NONE, -1);
	chip = cez_new(&ops, NULL, (uint8_t *)(uintptr_t)VRAM, VRAM);
	sigaction(SIGSEGV, &sa, NULL);
	sa.sa_sigaction = where;
	sigaction(SIGUSR1, &sa, NULL);
	sigaction(SIGABRT, &sa, NULL);	/* the C library found its heap damaged: who freed it */
	pthread_create(&t, NULL, chip_thread, NULL);
	pthread_create(&t, NULL, irq_thread, NULL);
	memcpy(cfg, "\x02\x10\x38\x16", 4);
	cfg[0x08] = 0xc4;
	cfg[0x0b] = 0x03;
	memcpy(cfg + 0x2c, "\x43\x10\x7f\x10", 4);
}

void
xb_pci_info(void *dev, struct xb_pci_info *info)
{
	struct fake_pci *p = dev;

	memset(info, 0, sizeof(*info));
	memcpy(&info->vendor, p->cfg + 0, 2);
	memcpy(&info->device, p->cfg + 2, 2);
	memcpy(&info->subvendor, p->cfg + 0x2c, 2);
	memcpy(&info->subdevice, p->cfg + 0x2e, 2);
	info->revision = p->cfg[8];
	info->class_code = p->cfg[9] | p->cfg[10] << 8 | p->cfg[11] << 16;
	info->bus = 8;
	info->bar_phys[0] = BAR0, info->bar_len[0] = CEZ_BAR0;
	info->bar_phys[2] = BAR2, info->bar_len[2] = CEZ_DOORBELL;
	info->bar_phys[5] = BAR5, info->bar_len[5] = CEZ_MMIO;
}

void xb_pci_enable(void *dev, int memory, int bus_master) { }

void *
xb_irq_register(void *dev, void (*handler)(void *), void *arg, int *is_msi)
{
	*is_msi = 1;
	irq_arg = arg;
	irq_fn = handler;
	return ((void *)1);
}

void
xb_irq_enable(void *irq)
{
	pthread_mutex_lock(&irq_lock);
	irq_on = 1;
	pthread_cond_signal(&irq_cv);
	pthread_mutex_unlock(&irq_lock);
}

void xb_irq_disable(void *irq) { irq_on = 0; }
void xb_irq_free(void *irq) { irq_on = 0; irq_fn = NULL; }

int
xb_boot_fb(uint64_t *phys, uint64_t *size, uint32_t *w, uint32_t *h, uint32_t *row, uint32_t *depth)
{
	*phys = BAR0;
	*w = 1920;
	*h = 1080;
	*row = 1920 * 4;
	*depth = 32;
	*size = 1920 * 1080 * 4;
	return (0);
}

/* the BIOS tables: cez_vbios.c makes an own small image, no AMD data */
const void *cez_vfct(uint32_t *len);
int
xb_acpi_table(const char *sig, uint32_t instance, const void **table, uint32_t *len)
{
	if (memcmp(sig, "VFCT", 4) != 0 || instance > 1)
		return (-1);
	*table = cez_vfct(len);
	return (0);
}

uint32_t
AcpiGetTable(char *sig, uint32_t instance, void **table)
{
	uint32_t len;

	return (xb_acpi_table(sig, instance, (const void **)table, &len) == 0 ? 0 : 5);
}

void xb_panic(const char *text) { host_panic(text); _exit(3); }
void xb_backtrace(void) { frames(0, (uintptr_t)__builtin_frame_address(0)); }

/* Kernel and programs share this process's addresses. A program's are its stack, what it was mapped, and one array it may name here: the
 * kernel's own memory is as unreachable for a copy as in macOS. A bad address is an error, not a crash. */
static uintptr_t prog_mem;
static size_t prog_len;
void cez_prog_memory(void *p, size_t len) { prog_mem = (uintptr_t)p; prog_len = len; }

static int
across(void *mine, uintptr_t theirs, size_t len, int out)
{
	struct iovec l = { mine, len }, r = { (void *)theirs, len };

	if (len == 0)
		return (0);
	if (!(theirs >= USERS && theirs < USERS + (1ull << 40)) && theirs < 0x7ff000000000ull && (theirs < prog_mem ||
	    len > prog_len || theirs - prog_mem > prog_len - len))
		return (14);
	return ((out ? process_vm_writev(getpid(), &l, 1, &r, 1, 0) : process_vm_readv(getpid(), &l, 1, &r, 1, 0)) == (ssize_t)len ? 0 : 14);
}

int xb_copyin(const void *u, void *k, size_t len) { return (across(k, (uintptr_t)u, len, 0)); }
int xb_copyout(const void *k, void *u, size_t len) { return (across((void *)(uintptr_t)k, (uintptr_t)u, len, 1)); }
