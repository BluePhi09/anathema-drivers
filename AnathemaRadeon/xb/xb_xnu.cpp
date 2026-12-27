// SPDX-License-Identifier: MIT
// xb on XNU: the bridge of xb.h over the kernel and IOKit. PCI, interrupts and spin locks reuse the kernel
// services of xb/ (aks.cpp, used by the MT7925 kext); the PCI handle (void *dev) is an aks_device.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <mach/vm_param.h>
#include <kern/clock.h>
#include <kern/debug.h>
#include <pexpert/pexpert.h>
#include <libkern/OSDebug.h>
#include "aks.h"

extern "C" {
#include "xb.h"

// in the kernel's symbol table, not in the headers a kext sees
extern vm_offset_t physmap_base, physmap_max;
extern unsigned int real_ncpus;
extern void *kernel_pmap;	// pmap_t
ppnum_t pmap_find_phys(void *map, addr64_t va);
kern_return_t clear_wait(thread_t thread, wait_result_t result);
void _disable_preemption(void);
void _enable_preemption(void);
boolean_t ml_set_interrupts_enabled(boolean_t enable);
boolean_t ml_at_interrupt_context(void);
boolean_t preemption_enabled(void);
int cpu_number(void);
void mp_rendezvous_no_intrs(void (*action)(void *), void *arg);
kern_return_t thread_wakeup_prim(event_t event, boolean_t one_thread, wait_result_t result);
uint64_t thread_tid(thread_t thread);
void delay_for_interval(uint32_t interval, uint32_t scale_factor);
// AppleACPIPlatform's ACPICA
typedef struct { char Signature[4]; uint32_t Length; } xb_acpi_header;
uint32_t AcpiGetTable(char *signature, uint32_t instance, xb_acpi_header **table);
}

// ---- threads ----

struct xb_start {
	void (*fn)(void *);
	void *arg;
	void *jmp[5];		// __builtin_setjmp: the way out for xb_thread_exit
	uint64_t tid;
	xb_start *next;
};

static xb_start *starts;
static IOSimpleLock *starts_lock;

// a frame to unwind to: the start of a kthread, or a guarded call (xb_guarded_call), per thread
static void
frame_push(xb_start *s)
{
	IOInterruptState st;

	s->tid = thread_tid(current_thread());
	st = IOSimpleLockLockDisableInterrupt(starts_lock);
	s->next = starts;
	starts = s;
	IOSimpleLockUnlockEnableInterrupt(starts_lock, st);
}

static void
frame_pop(xb_start *s)
{
	IOInterruptState st = IOSimpleLockLockDisableInterrupt(starts_lock);

	for (xb_start **pp = &starts; *pp; pp = &(*pp)->next)
		if (*pp == s) {
			*pp = s->next;
			break;
		}
	IOSimpleLockUnlockEnableInterrupt(starts_lock, st);
}

static xb_start *
frame_find(void)
{
	uint64_t tid = thread_tid(current_thread());
	xb_start *s;
	IOInterruptState st = IOSimpleLockLockDisableInterrupt(starts_lock);

	for (s = starts; s && s->tid != tid; s = s->next)
		;
	IOSimpleLockUnlockEnableInterrupt(starts_lock, st);
	return s;
}

static void
start_trampoline(void *p, wait_result_t)
{
	xb_start *s = (xb_start *)p;

	frame_push(s);
	if (__builtin_setjmp(s->jmp) == 0)
		s->fn(s->arg);
	frame_pop(s);
	IOFree(s, sizeof(*s));
	// returning from the continuation ends the thread
}

extern "C" {

void
xb_xnu_init(void)
{
	if (starts_lock == NULL)
		starts_lock = IOSimpleLockAlloc();
}

uint64_t xb_thread_id(void) { return thread_tid(current_thread()); }
int xb_cpu(void) { return cpu_number(); }
int xb_ncpus(void) { return (int)real_ncpus; }

int
xb_thread_start(void (*fn)(void *), void *arg, const char *name)
{
	xb_start *s = (xb_start *)IOMallocZero(sizeof(*s));
	thread_t t;

	if (s == NULL)
		return -1;
	s->fn = fn;
	s->arg = arg;
	if (kernel_thread_start(start_trampoline, s, &t) != KERN_SUCCESS) {
		IOFree(s, sizeof(*s));
		return -1;
	}
	thread_deallocate(t);
	return 0;
}

// unwinds to start_trampoline, which returns and so ends the thread (FreeBSD's kthread_exit never returns)
void
xb_thread_exit(void)
{
	xb_start *s = frame_find();

	if (s == NULL)
		panic("xb_thread_exit: thread %llu was not started by xb_thread_start", thread_tid(current_thread()));
	__builtin_longjmp(s->jmp, 1);
}

int
xb_guarded_call(int (*fn)(void *), void *arg, int *aborted)
{
	xb_start frame;
	int r;

	bzero(&frame, sizeof(frame));
	*aborted = 0;
	frame_push(&frame);
	if (__builtin_setjmp(frame.jmp) == 0)
		r = fn(arg);
	else {
		*aborted = 1;
		r = -1;
	}
	frame_pop(&frame);
	return r;
}

// unwinds this thread to its frame instead of a kernel panic; only where that leaves the CPU sane
void
xb_abort_thread(void)
{
	xb_start *s;

	if (!ml_get_interrupts_enabled() || !preemption_enabled() || ml_at_interrupt_context())
		return;
	if ((s = frame_find()) == NULL)
		return;
	__builtin_longjmp(s->jmp, 1);
}

void xb_yield(void) { thread_block(THREAD_CONTINUE_NULL); }
void xb_preempt_disable(void) { _disable_preemption(); }
void xb_preempt_enable(void) { _enable_preemption(); }
unsigned long xb_intr_disable(void) { return ml_set_interrupts_enabled(FALSE); }
void xb_intr_restore(unsigned long state) { ml_set_interrupts_enabled((boolean_t)state); }
int xb_in_interrupt(void) { return ml_at_interrupt_context(); }

// ---- waiting ----

void
xb_wait_prepare(const void *chan, uint64_t deadline_ns)
{
	if (deadline_ns) {
		uint64_t abs;

		nanoseconds_to_absolutetime(deadline_ns, &abs);
		assert_wait_deadline((event_t)chan, THREAD_UNINT, abs);
	} else
		assert_wait((event_t)chan, THREAD_UNINT);
}

int
xb_wait_block(void)
{
	switch (thread_block(THREAD_CONTINUE_NULL)) {
	case THREAD_AWAKENED: return XB_WOKEN;
	case THREAD_TIMED_OUT: return XB_TIMEDOUT;
	default: return XB_INTERRUPTED;
	}
}

void xb_wait_cancel(void) { clear_wait(current_thread(), THREAD_AWAKENED); }

int
xb_wakeup(const void *chan, int one)
{
	return thread_wakeup_prim((event_t)chan, one ? TRUE : FALSE, THREAD_AWAKENED) == KERN_SUCCESS;
}

// shortcut: not needed by anything the kext runs (sleepq_remove only); upgrade with a thread_t table if it is
int
xb_wakeup_thread(const void *chan, uint64_t thread_id)
{
	panic("xb_wakeup_thread is not supported on XNU");
}

void *xb_spin_new(void) { return aks_spin_new(); }
void xb_spin_free(void *s) { aks_spin_free(s); }
unsigned long xb_spin_lock(void *s) { return aks_spin_lock(s); }
void xb_spin_unlock(void *s, unsigned long state) { aks_spin_unlock(s, state); }

// ---- time ----

uint64_t xb_uptime_ns(void) { return aks_uptime_ns(); }

uint64_t
xb_realtime_ns(void)
{
	clock_sec_t s;
	clock_nsec_t ns;

	clock_get_calendar_nanotime(&s, &ns);
	return (uint64_t)s * 1000000000ULL + ns;
}

void xb_delay_us(uint32_t us) { IODelay(us); }

void
xb_sleep_ns(uint64_t ns)
{
	while (ns > 0) {
		uint32_t chunk = ns > 1000000000ULL ? 1000000000U : (uint32_t)ns;

		delay_for_interval(chunk, 1);
		ns -= chunk;
	}
}

// ---- memory ----

// power-of-two sizes come naturally aligned (Linux's kmalloc promises it); the rule must be the same in xb_free
static bool
aligned_kind(size_t size)
{
	return size >= 32 && (size & (size - 1)) == 0;
}

void *
xb_alloc(size_t size, int zero)
{
	void *p;

	if (!ml_get_interrupts_enabled())
		panic("xb_alloc(%lu) with interrupts off", size);
	if (aligned_kind(size))
		p = IOMallocAligned(size, size < PAGE_SIZE ? size : PAGE_SIZE);
	else
		p = IOMalloc(size);
	if (p != NULL && zero)
		bzero(p, size);
	return p;
}

void
xb_free(void *p, size_t size)
{
	if (aligned_kind(size))
		IOFreeAligned(p, size);
	else
		IOFree(p, size);
}

void *
xb_pages_alloc(size_t size, int contig, uint64_t max_phys, void **handle)
{
	uint64_t mask = max_phys & ~(uint64_t)(PAGE_SIZE - 1);
	IOBufferMemoryDescriptor *b;

	// as aks_dma_alloc: one page below 4 GiB only keeps its limit through the contiguous allocator
	if (contig && size <= PAGE_SIZE && max_phys < 0xffffffffULL)
		mask &= ~(uint64_t)(2 * PAGE_SIZE - 1);
	b = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | (contig ? kIOMemoryPhysicallyContiguous : 0), size, mask);
	if (b == NULL)
		return NULL;
	*handle = b;
	return b->getBytesNoCopy();
}

void xb_pages_free(void *handle) { ((IOBufferMemoryDescriptor *)handle)->release(); }

uint64_t
xb_vtophys(const void *va)
{
	ppnum_t pn = pmap_find_phys(kernel_pmap, (addr64_t)va);

	return pn ? ((uint64_t)pn << PAGE_SHIFT) | ((uintptr_t)va & PAGE_MASK) : 0;
}

void *
xb_phys_to_virt(uint64_t pa)
{
	return pa < physmap_max - physmap_base ? (void *)(physmap_base + pa) : NULL;
}

void
xb_physmap(uint64_t *base, uint64_t *size)
{
	*base = physmap_base;
	*size = physmap_max - physmap_base;
}

static IOOptionBits
cache_option(int cache)
{
	return cache == 1 ? kIOMapWriteCombineCache : cache == 2 ? kIOMapDefaultCache : kIOMapInhibitCache;
}

void *
xb_vmap(const uint64_t *phys, unsigned count, int cache, void **handle)
{
	IOAddressRange *r = (IOAddressRange *)IOMallocZero(count * sizeof(*r));
	IOMemoryDescriptor *md;
	IOMemoryMap *map = NULL;

	if (r == NULL)
		return NULL;
	for (unsigned i = 0; i < count; i++) {
		r[i].address = phys[i];
		r[i].length = PAGE_SIZE;
	}
	md = IOMemoryDescriptor::withAddressRanges(r, count, kIODirectionInOut | kIOMemoryTypePhysical64, NULL);
	IOFree(r, count * sizeof(*r));
	if (md != NULL) {
		map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | cache_option(cache));
		md->release();	// the map keeps it
	}
	if (map == NULL)
		return NULL;
	*handle = map;
	return (void *)map->getVirtualAddress();
}

void xb_vunmap(void *handle) { ((IOMemoryMap *)handle)->release(); }

int xb_copyin(const void *uaddr, void *kaddr, size_t len) { return copyin((user_addr_t)uaddr, kaddr, len); }
int xb_copyout(const void *kaddr, void *uaddr, size_t len) { return copyout(kaddr, (user_addr_t)uaddr, len); }

void *
xb_user_map(void *task, void *handle, size_t size, uint64_t fixed, uint64_t *addr)
{
	IOBufferMemoryDescriptor *b = (IOBufferMemoryDescriptor *)handle;
	IOMemoryMap *map;

	if (size == 0 || size > b->getLength())
		return NULL;
	map = b->createMappingInTask((task_t)task, fixed, (fixed ? 0 : kIOMapAnywhere) | kIOMapCopybackCache, 0, size);
	if (map == NULL)
		return NULL;
	*addr = map->getAddress();
	return map;	// it holds the descriptor, too
}

void
xb_user_unmap(void *handle)
{
	IOMemoryMap *map = (IOMemoryMap *)handle;

	map->unmap();	// now, whoever else holds the map
	map->release();
}

uint64_t xb_mem_bytes(void) { return max_mem; }	// mach/vm_param.h
void xb_on_all_cpus(void (*fn)(void *), void *arg) { mp_rendezvous_no_intrs(fn, arg); }

void *
xb_iomap(uint64_t pa, uint64_t len, int cache, void **handle)
{
	IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(pa, len, kIODirectionInOut);
	IOMemoryMap *map;

	if (md == NULL)
		return NULL;
	map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | cache_option(cache));
	md->release();
	if (map == NULL)
		return NULL;
	*handle = map;
	return (void *)map->getVirtualAddress();
}

void xb_iounmap(void *handle) { ((IOMemoryMap *)handle)->release(); }

// ---- log, boot-args, ACPI ----

static volatile int log_durable;
void xb_log_durable(int on) { log_durable = on; }

void
xb_log(const char *text, size_t len)
{
	IOLog("%.*s", (int)len, text);
	// the message buffer is ordinary cached memory: a reset throws dirty lines away and the loader then saves a log that ends
	// too early (seen on the laptop). Slow, so only while a hardware stage runs
	if (log_durable)
		__asm__ volatile("mfence; wbinvd; mfence" ::: "memory");
}
void xb_panic(const char *text) { panic("AnathemaRadeon: %s", text); }
void xb_backtrace(void) { OSReportWithBacktrace("AnathemaRadeon: backtrace"); }
int xb_boot_arg(const char *name, char *buffer, size_t len) { return aks_boot_arg(name, buffer, len); }

int
xb_boot_fb(uint64_t *phys, uint64_t *size, uint32_t *width, uint32_t *height, uint32_t *rowbytes, uint32_t *depth)
{
	PE_Video v;
	uint64_t a;

	bzero(&v, sizeof(v));
	if (PE_current_console(&v) != 0 || v.v_baseAddr == 0 || v.v_rowBytes == 0 || v.v_height == 0)
		return -1;
	// 64 bits on LP64. Anathema's loader passes GOP's address as it is (boot_data.rs); XNU hands it back with bit 0
	// set (seen on the laptop: 0xc0000001 for a framebuffer at 0xc0000000): the low bits are flags, not address
	a = (uint64_t)v.v_baseAddr & ~(uint64_t)3;
	if (a >= 0xffff800000000000ULL)	// a kernel mapping of it, not the physical address
		a = xb_vtophys((const void *)a);
	if (a == 0)
		return -1;
	*phys = a;
	// the picture starts v_offset into the memory: the whole span from the base has to stay put
	*size = v.v_offset + (v.v_length ? v.v_length : (uint64_t)v.v_rowBytes * v.v_height);
	*width = (uint32_t)v.v_width;
	*height = (uint32_t)v.v_height;
	*rowbytes = (uint32_t)v.v_rowBytes;
	*depth = (uint32_t)v.v_depth;
	return 0;
}

int
xb_acpi_table(const char *sig, uint32_t instance, const void **table, uint32_t *len)
{
	xb_acpi_header *h = NULL;

	if (AcpiGetTable((char *)sig, instance, &h) != 0 || h == NULL)
		return -1;
	*table = h;
	*len = h->Length;
	return 0;
}

// ---- PCI (dev is an aks_device) ----

void
xb_pci_info(void *dev, struct xb_pci_info *info)
{
	aks_device *d = (aks_device *)dev;
	IOPCIDevice *p = d->pci;

	bzero(info, sizeof(*info));
	info->vendor = p->configRead16(kIOPCIConfigVendorID);
	info->device = p->configRead16(kIOPCIConfigDeviceID);
	info->subvendor = p->configRead16(kIOPCIConfigSubSystemVendorID);
	info->subdevice = p->configRead16(kIOPCIConfigSubSystemID);
	info->revision = p->configRead8(kIOPCIConfigRevisionID);
	info->class_code = p->configRead32(kIOPCIConfigRevisionID) >> 8;
	info->bus = p->getBusNumber();
	info->slot = p->getDeviceNumber();
	info->func = p->getFunctionNumber();
	for (int i = 0; i < 6; i++) {
		IODeviceMemory *m = p->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0 + 4 * i);

		if (m != NULL) {
			info->bar_phys[i] = m->getPhysicalAddress();
			info->bar_len[i] = m->getLength();
		}
	}
}

uint32_t xb_pci_read(void *dev, uint16_t offset, int width) { return aks_pci_read((aks_device *)dev, offset, (uint8_t)width); }
void xb_pci_write(void *dev, uint16_t offset, int width, uint32_t value) { aks_pci_write((aks_device *)dev, offset, (uint8_t)width, value); }
void xb_pci_enable(void *dev, int memory, int bus_master) { aks_pci_enable((aks_device *)dev, memory, bus_master); }

// As NVClean's and AnathemaHSW's nvc_accel_mark_off: the accelerators on the card lose the Metal layer's name and the pipes, and AnathemaGA
// sees the mark at every open and at the end of its start. The names go before the mark: once AnathemaGA sees it, it may name the layer
// again for programs drawn by the processor (AnathemaMetalApps), and that name stays.
static void
desktop_names_off(IOPCIDevice *pci)
{
	OSIterator *it = pci->getChildIterator(gIOServicePlane);

	while (IORegistryEntry *e = it ? OSDynamicCast(IORegistryEntry, it->getNextObject()) : NULL) {
		if (!e->metaCast("AnathemaGA") || e->getProperty("AnathemaMetalApps"))
			continue;
		e->removeProperty("MetalPluginName");
		e->removeProperty("MetalPluginClassName");
		e->removeProperty("IOAccelDisplayPipeCapabilities");
	}
	OSSafeReleaseNULL(it);
}

void
xb_pci_lost(void *dev, const char *why)
{
	static volatile UInt32 marked;
	IOPCIDevice *pci = ((aks_device *)dev)->pci;

	if (!OSCompareAndSwap(0, 1, &marked) || pci->getProperty("AnathemaMetalOff"))
		return;		// the second one: AnathemaGA or the Metal layer gave the card up before, with its own reason
	pci->setProperty("AnathemaMetalOffWhy", why);
	desktop_names_off(pci);
	pci->setProperty("AnathemaMetalOff", true);
	pci->setProperty("AnathemaMetal", false);
	desktop_names_off(pci);	// an AnathemaGA that was starting in between
	IOLog("AnathemaRadeon: the desktop is drawn in software until the PC restarts: %s\n", why);
}

int
xb_pci_has_mapper(void *dev)
{
	IOMapper *m = IOMapper::copyMapperForDevice(((aks_device *)dev)->pci);
	int has = m != NULL;

	OSSafeReleaseNULL(m);
	return has;
}

void *
xb_irq_register(void *dev, void (*handler)(void *), void *arg, int *is_msi)
{
	aks_irq *i = aks_irq_register((aks_device *)dev, 1, NULL, handler, arg);

	if (i != NULL)
		*is_msi = aks_irq_is_msi(i);
	return i;
}

void xb_irq_enable(void *irq) { aks_irq_enable((aks_irq *)irq); }
void xb_irq_disable(void *irq) { aks_irq_disable((aks_irq *)irq); }
void xb_irq_free(void *irq) { aks_irq_free((aks_irq *)irq); }

}

// ---- firmware: the table build.py embeds (empty without FIRMWARE) ----

struct xb_fw_entry {
	const char *name;
	const void *data;
	uint64_t size;
};

extern "C" const xb_fw_entry xb_fw_table[];

extern "C" int
xb_firmware(const char *name, const void **data, size_t *size)
{
	for (const xb_fw_entry *e = xb_fw_table; e->name != NULL; e++)
		if (strcmp(e->name, name) == 0) {
			*data = e->data;
			*size = e->size;
			return 0;
		}
	return -1;
}

extern "C" int
xb_firmware_count(void)
{
	int n = 0;

	for (const xb_fw_entry *e = xb_fw_table; e->name != NULL; e++)
		n++;
	return n;
}

extern "C" void
xb_firmware_release(const char *name, const void *data, size_t size)
{
}
