/* Kernel services for drivers written in Rust: a C ABI over IOKit, implemented in xb/aks.cpp.
 * Every function may block unless it says otherwise. */
#ifndef ANATHEMA_KERNEL_SERVICES_H
#define ANATHEMA_KERNEL_SERVICES_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct aks_device aks_device; /* a PCI function and its work loop */
typedef struct aks_dma aks_dma;
typedef struct aks_irq aks_irq;
typedef struct aks_timer aks_timer;
typedef struct aks_eth aks_eth; /* the IOEthernetController the driver sits behind */

/* log, panic, heap. aks_log is safe at interrupt level only as far as IOLog is: do not call it from a filter. */
void aks_log(const char *text, size_t len);
void aks_panic(const char *text, size_t len) __attribute__((noreturn));
void *aks_alloc(size_t size, size_t align);
void aks_free(void *p, size_t size, size_t align);

/* every kernel thread's stack size (kernel_stack_size: 16 KiB, or kernel_stack_pages=N pages), and the bytes
 * left below the caller on the current thread's kernel stack (ml_stack_remaining; thread context only) */
size_t aks_kernel_stack_size(void);
size_t aks_stack_remaining(void);

/* time. aks_delay_us spins and is safe anywhere; aks_sleep_ms blocks. */
uint64_t aks_uptime_ns(void);
void aks_sleep_ms(uint32_t ms);
void aks_delay_us(uint32_t us);

/* cryptographic random bytes from the kernel's generator (read_random) */
void aks_random(void *buffer, size_t len);
/* a boot argument as a string (PE_parse_boot_arg_str, so digits stay text): its length, -1 when absent. The
 * value is cut at len - 1 bytes and NUL-terminated. */
int aks_boot_arg(const char *name, char *buffer, size_t len);

/* locks: a mutex (thread context) and a spin lock that disables interrupts (usable in a filter) */
void *aks_mutex_new(void);
void aks_mutex_free(void *m);
void aks_mutex_lock(void *m);
void aks_mutex_unlock(void *m);
void *aks_spin_new(void);
void aks_spin_free(void *s);
uint64_t aks_spin_lock(void *s); /* returns the interrupt state for unlock */
void aks_spin_unlock(void *s, uint64_t state);

/* PCI configuration space, offsets up to 4095 */
uint32_t aks_pci_read(aks_device *d, uint16_t offset, uint8_t width); /* width 1, 2 or 4 bytes */
void aks_pci_write(aks_device *d, uint16_t offset, uint8_t width, uint32_t value);
void aks_pci_enable(aks_device *d, int memory, int bus_master);
void aks_pci_location(aks_device *d, uint8_t *bus, uint8_t *device, uint8_t *function);

/* Secondary Bus Reset of the bridge above the function, for devices without a function reset. Refuses when the
 * secondary bus holds another function. Saves the function's configuration (IOPCIDevice::saveDeviceState), pulses
 * Bridge Control bit 6 for 2 ms, waits until the function answers (at most 1 s, from 100 ms on), and restores
 * it. 0 on success; the report says what was seen, also on failure. */
typedef struct aks_bus_reset {
	uint8_t bus, device, function; /* the bridge */
	uint8_t others; /* other functions found on its secondary bus */
	uint16_t bridge_control; /* before the reset */
	uint16_t bridge_link_control; /* PCIe Link Control of the bridge, 0xffff without a PCIe capability */
	uint32_t id_after; /* the function's vendor/device dword after the reset */
	uint32_t waited_ms; /* after deasserting the reset */
	int32_t saved, restored; /* IOReturn of saveDeviceState and restoreDeviceState */
} aks_bus_reset;
/* -1 no bridge above, -2 not a type 1 header, -3 bridge's secondary bus is not the function's,
 * -4 other functions on the bus, -5 save failed, -6 function did not answer, -7 restore failed */
int aks_pci_bus_reset(aks_device *d, aks_bus_reset *report);

/* maps the memory BAR at config offset `reg` (0x10, 0x14, ...); the mapping lasts until the driver stops.
 * 0 on success */
int aks_bar_map(aks_device *d, uint8_t reg, void **virt, uint64_t *len);

/* zeroed, wired, physically contiguous memory at or below `max_address`, aligned to `align` (a power of two),
 * with the address the device must be given (through the IOMMU's mapper when the device has one) */
aks_dma *aks_dma_alloc(aks_device *d, size_t size, size_t align, uint64_t max_address);
void *aks_dma_virt(aks_dma *b);
uint64_t aks_dma_bus(aks_dma *b);
void aks_dma_free(aks_dma *b);

/* interrupt: MSI when prefer_msi and the function has one, else its pin. `filter` (may be NULL) runs at
 * interrupt level and returns nonzero when the device raised it; `handler` then runs on the work loop.
 * The source starts disabled. */
aks_irq *aks_irq_register(aks_device *d, int prefer_msi, int (*filter)(void *ctx), void (*handler)(void *ctx),
    void *ctx);
int aks_irq_is_msi(aks_irq *i);
void aks_irq_enable(aks_irq *i);
void aks_irq_disable(aks_irq *i);
void aks_irq_free(aks_irq *i);

/* one-shot timer on the work loop */
aks_timer *aks_timer_new(aks_device *d, void (*fire)(void *ctx), void *ctx);
void aks_timer_arm_ms(aks_timer *t, uint32_t ms);
void aks_timer_cancel(aks_timer *t);
void aks_timer_free(aks_timer *t);

/* network side: hand a received Ethernet frame (without FCS) to the stack, report the link. Work-loop or
 * thread context. */
void aks_eth_rx(aks_eth *e, const uint8_t *frame, size_t len);
void aks_eth_link(aks_eth *e, int up, uint32_t mbit);

/* What the Rust driver exports; AnathemaRustEthernet calls these. rk_start returns the driver's state or NULL
 * to refuse the device. rk_tx gets one Ethernet frame, valid during the call; nonzero means dropped. */
void *rk_start(aks_device *d, aks_eth *e);
void rk_stop(void *driver);
void rk_mac(void *driver, uint8_t mac[6]);
int rk_enable(void *driver);
void rk_disable(void *driver);
int rk_tx(void *driver, const uint8_t *frame, size_t len);

#ifdef __cplusplus
}
#endif
#endif
