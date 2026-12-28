/* SPDX-License-Identifier: MIT */
/* xb: the bridge between the FreeBSD/Linux side of AnathemaRadeon (compiled against FreeBSD's sys/ and linuxkpi
 * headers, lkpi/) and XNU/IOKit (xb_xnu.cpp; xb_host.c for host tests). Only plain C types cross it, so neither
 * side needs the other's headers. Every function may block unless it says "any context". */
#ifndef XB_H
#define XB_H

#ifdef XB_STDINT
#include <stdint.h>
#include <stddef.h>
#endif

/* threads */
uint64_t xb_thread_id(void);		/* unique for the life of the system, never reused; any context */
int xb_cpu(void);			/* any context */
int xb_ncpus(void);			/* any context */
int xb_thread_start(void (*fn)(void *), void *arg, const char *name); /* 0 or -1 */
void xb_thread_exit(void) __attribute__((noreturn));
/* fn(arg) with a way out: xb_abort_thread on this thread returns here with *aborted = 1 and -1 */
int xb_guarded_call(int (*fn)(void *), void *arg, int *aborted);
/* unwinds the current thread to its kthread start or guarded call; returns only when it cannot (none, or
 * interrupts/preemption off, interrupt context): then the caller panics for real */
void xb_abort_thread(void);
void xb_yield(void);
void xb_preempt_disable(void);		/* any context */
void xb_preempt_enable(void);
unsigned long xb_intr_disable(void);	/* returns the previous state; any context */
void xb_intr_restore(unsigned long state);
int xb_in_interrupt(void);		/* any context */

/* waiting on an address, XNU's event model: xb_wait_prepare (assert_wait) registers the thread before the
 * condition is checked again, so a xb_wakeup in between is not lost; then xb_wait_block or xb_wait_cancel.
 * deadline_ns is absolute on the xb_uptime_ns clock, 0 = none. */
enum { XB_WOKEN = 0, XB_TIMEDOUT = 1, XB_INTERRUPTED = 2 };
void xb_wait_prepare(const void *chan, uint64_t deadline_ns);
int xb_wait_block(void);
void xb_wait_cancel(void);
int xb_wakeup(const void *chan, int one); /* 1 when a thread was waiting; any context */
int xb_wakeup_thread(const void *chan, uint64_t thread_id); /* 1 when that thread waited on chan */

/* a spin lock that disables interrupts while held; for the layer's own short critical sections */
void *xb_spin_new(void);
void xb_spin_free(void *s);
unsigned long xb_spin_lock(void *s);	/* any context */
void xb_spin_unlock(void *s, unsigned long state);

/* time */
uint64_t xb_uptime_ns(void);		/* monotonic; any context */
uint64_t xb_realtime_ns(void);		/* since 1970 */
void xb_delay_us(uint32_t us);		/* spins; any context */
void xb_sleep_ns(uint64_t ns);

/* memory: wired kernel memory, naturally aligned for power-of-two sizes up to a page (XNU's kalloc zones).
 * xb_alloc is zeroed when zero != 0. Never call it with interrupts off (XNU may block in it). */
void *xb_alloc(size_t size, int zero);
void xb_free(void *p, size_t size);
/* whole pages, physically contiguous when contig != 0, below max_phys; xb_pages_phys gives each page's address */
void *xb_pages_alloc(size_t size, int contig, uint64_t max_phys, void **handle);
void xb_pages_free(void *handle);
uint64_t xb_vtophys(const void *va);	/* 0 when not mapped */
void *xb_phys_to_virt(uint64_t pa);	/* through XNU's physmap; NULL when outside it */
void xb_physmap(uint64_t *base, uint64_t *size);	/* the physmap: va = base + pa for pa < size */
/* a kernel mapping of physical pages (each PAGE_SIZE); cache as below. NULL on failure */
void *xb_vmap(const uint64_t *phys, unsigned count, int cache, void **handle);
void xb_vunmap(void *handle);
/* the calling thread's task: copies (0 or EFAULT), and a mapping in it (task: its task_t; fixed: the wanted address, a free range, or
 * 0) of what xb_pages_alloc gave, by its handle: size bytes from its start. Never by physical address: macOS lets a program make a second
 * mapping of its own from any it has, which xb_user_unmap can't take back, and only through the handle does macOS know whose the
 * pages are (they stay that program's until it lets go of them; by address, xb_pages_free panics or gives them to somebody else).
 * The mapping goes with xb_user_unmap or with the task, whichever is first. */
int xb_copyin(const void *uaddr, void *kaddr, size_t len);
int xb_copyout(const void *kaddr, void *uaddr, size_t len);
void *xb_user_map(void *task, void *handle, size_t size, uint64_t fixed, uint64_t *addr);
void xb_user_unmap(void *handle);
uint64_t xb_mem_bytes(void);		/* installed memory */
void xb_on_all_cpus(void (*fn)(void *), void *arg);	/* runs fn on every CPU, interrupts off, and waits */

/* device memory (BAR) by physical address; cache: 0 uncached, 1 write-combining, 2 cached */
void *xb_iomap(uint64_t pa, uint64_t len, int cache, void **handle);
void xb_iounmap(void *handle);

/* log and panic */
void xb_log(const char *text, size_t len);	/* raw text, as printed */
void xb_log_durable(int on);	/* on: every xb_log is written back to RAM, so a machine reset does not lose it */
void xb_panic(const char *text) __attribute__((noreturn));
int xb_boot_arg(const char *name, char *buffer, size_t len);	/* length, -1 when absent */
void xb_backtrace(void);

/* the boot framebuffer XNU's console started on (PE_current_console): CPU physical address and size; -1 when
 * there is none */
int xb_boot_fb(uint64_t *phys, uint64_t *size, uint32_t *width, uint32_t *height, uint32_t *rowbytes,
    uint32_t *depth);

/* ACPI tables through the platform's ACPICA (AcpiGetTable); 0 on success */
int xb_acpi_table(const char *sig, uint32_t instance, const void **table, uint32_t *len);

/* firmware: the bytes of amdgpu/<name>, from the source the kext was given; 0 on success */
int xb_firmware(const char *name, const void **data, size_t *size);
void xb_firmware_release(const char *name, const void *data, size_t size);
int xb_firmware_count(void);	/* files the source has (embedded in the kext: build.py FIRMWARE=) */

/* the PCI function the kext attached to (one per kext instance; dev is xb's handle for it) */
struct xb_pci_info {
	uint16_t vendor, device, subvendor, subdevice;
	uint8_t revision, bus, slot, func;
	uint32_t class_code;
	uint64_t bar_phys[6], bar_len[6];	/* by BAR index (config offset 0x10 + 4*i); 64-bit BARs at the low index */
};
void xb_pci_info(void *dev, struct xb_pci_info *info);
uint32_t xb_pci_read(void *dev, uint16_t offset, int width);
void xb_pci_write(void *dev, uint16_t offset, int width, uint32_t value);
void xb_pci_enable(void *dev, int memory, int bus_master);
/* The card is lost until the PC restarts: the desktop drawn on it goes back to software (AnathemaMetalOff on the PCI function, which
 * AnathemaGA looks at). why: plain words for the log. The first call counts. Any thread that may sleep. */
void xb_pci_lost(void *dev, const char *why);
int xb_pci_has_mapper(void *dev);	/* an IOMMU translates this device's DMA (then bus != physical) */
/* the device's interrupt: MSI when it has one. handler runs in a thread (the work loop), never at interrupt
 * level; the source starts disabled. */
void *xb_irq_register(void *dev, void (*handler)(void *), void *arg, int *is_msi);
void xb_irq_enable(void *irq);
void xb_irq_disable(void *irq);
void xb_irq_free(void *irq);

#endif
