/* SPDX-License-Identifier: MIT */
/* Linux PCI drivers on one XNU PCI function: pci_register_driver records the driver; xkpi_pci_attach (called by
 * the kext once IOKit gave it the function) builds the device_t and struct pci_dev the way linux_pci.c does,
 * finds the matching id_table entry and calls probe. BARs, interrupts (MSI preferred, handler in a thread),
 * ioremap, the ROM, ACPI tables and firmware go to the XNU bridge. */
#include "xkpi.h"
#include "xkpi_steps.h"
#include <sys/bus.h>
#include <sys/firmware.h>
#include <dev/pci/pcivar.h>
#include <dev/pci/pcireg.h>
#include <vm/vm.h>
#include <vm/pmap.h>
#include <linux/pci.h>
#include <linux/interrupt.h>
#include <linux/device.h>
#include <linux/kobject.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/acpi.h>
#include <linux/dmi.h>
#include <contrib/dev/acpica/include/acpi.h>
#include "xkpi_bus.h"

MALLOC_DEFINE(M_XKPI_PCI, "xkpi_pci", "linux pci devices");

#define XKPI_IRQ	100	/* the Linux irq number of our one device's interrupt */

extern const struct kobj_type linux_dev_ktype;
extern struct device linux_root_device;

static LIST_HEAD(drivers);
/* QEMU tests only (xkpi_amdgpu.c, radeon_test_*): present another device id, or one BAR at another index */
static uint16_t test_device;
static int test_bar_to, test_bar_from = -1;

void
xkpi_pci_test_override(uint16_t device, int bar_to, int bar_from)
{
	test_device = device;
	test_bar_to = bar_to;
	test_bar_from = bar_from;
}
static struct pci_dev *the_pdev;
static device_t the_dev;

int
linux_pci_register_driver(struct pci_driver *pdrv)
{
	pdrv->isdrm = false;
	list_add_tail(&pdrv->node, &drivers);
	printf("xkpi: pci driver %s registered\n", pdrv->name);
	return (0);
}

int
linux_pci_register_drm_driver(struct pci_driver *pdrv)
{
	int r = linux_pci_register_driver(pdrv);

	pdrv->isdrm = true;
	return (r);
}

void
linux_pci_unregister_driver(struct pci_driver *pdrv)
{
	if (the_pdev != NULL && the_pdev->pdrv == pdrv && pdrv->remove != NULL)
		pdrv->remove(the_pdev);
	list_del(&pdrv->node);
}

void
linux_pci_unregister_drm_driver(struct pci_driver *pdrv)
{
	linux_pci_unregister_driver(pdrv);
}

static const struct pci_device_id *
match(const struct pci_device_id *id, const struct xb_pci_info *i)
{
	for (; id->vendor != 0 || id->class_mask != 0; id++) {
		if (id->vendor != PCI_ANY_ID && id->vendor != i->vendor)
			continue;
		if (id->device != PCI_ANY_ID && id->device != i->device)
			continue;
		if (id->subvendor != PCI_ANY_ID && id->subvendor != i->subvendor)
			continue;
		if (id->subdevice != PCI_ANY_ID && id->subdevice != i->subdevice)
			continue;
		if (((id->class ^ i->class_code) & id->class_mask) != 0)
			continue;
		return (id);
	}
	return (NULL);
}

/* the parts of lkpi_pci_dev_init_common and linux_pci_attach_device that apply here */
static struct pci_dev *
pdev_new(device_t dev)
{
	struct pci_dev *pdev = malloc(sizeof(*pdev), M_XKPI_PCI, M_WAITOK | M_ZERO);
	struct xb_pci_info *i = &dev->info;
	int cap;

	if (kobject_init_and_add(&pdev->dev.kobj, &linux_dev_ktype, &linux_root_device.kobj, "%s",
	    device_get_nameunit(dev)) != 0)
		printf("xkpi: kobject_init_and_add failed\n");
	pdev->devfn = PCI_DEVFN(i->slot, i->func);
	pdev->vendor = i->vendor;
	pdev->device = i->device;
	pdev->subsystem_vendor = i->subvendor;
	pdev->subsystem_device = i->subdevice;
	pdev->class = i->class_code;
	pdev->revision = i->revision;
	pdev->path_name = kasprintf(GFP_KERNEL, "0000:%02x:%02x.%d", i->bus, i->slot, i->func);
	pdev->bus = malloc(sizeof(*pdev->bus), M_XKPI_PCI, M_WAITOK | M_ZERO);
	pdev->bus->number = i->bus;
	pdev->bus->domain = 0;
	pdev->bus->self = NULL;		/* no upstream bridge is shadowed: pci_upstream_bridge() says none */
	pdev->msi_cap = pci_find_cap(dev, PCIY_MSI, &cap) == 0 ? cap : 0;
	pdev->msix_cap = pci_find_cap(dev, PCIY_MSIX, &cap) == 0 ? cap : 0;
	pdev->dev.bsddev = dev;
	pdev->dev.parent = &linux_root_device;
	pdev->dev.irq = XKPI_IRQ;
	pdev->irq = XKPI_IRQ;
	TAILQ_INIT(&pdev->mmio);
	spin_lock_init(&pdev->pcie_cap_lock);
	spin_lock_init(&pdev->dev.devres_lock);
	INIT_LIST_HEAD(&pdev->dev.devres_head);
	INIT_LIST_HEAD(&pdev->dev.irqents);
	INIT_LIST_HEAD(&pdev->links);
	linux_dma_tag_init(&pdev->dev, DMA_BIT_MASK(64));
	linux_dma_tag_init_coherent(&pdev->dev, DMA_BIT_MASK(32));
	return (pdev);
}

/* 0 when a driver took the device; a negative errno from probe, or -ENODEV. With only != NULL just that driver
 * is tried (the self-test's, while amdgpu's class-wide id_table would match too). */
int
xkpi_pci_attach_driver(void *xb, struct pci_driver *only)
{
	struct pci_driver *pdrv;
	const struct pci_device_id *id = NULL;
	int r;

	if (the_pdev != NULL)
		return (-EBUSY);
	if (xb_pci_has_mapper(xb)) {
		printf("xkpi: the device's DMA goes through an IOMMU; not supported (bus addresses are physical)\n");
		return (-ENODEV);
	}
	the_dev = xkpi_pci_device(xb, "amdgpu", 0);
	if (test_device != 0) {
		printf("xkpi: TEST: device %04x presented as %04x\n", the_dev->info.device, test_device);
		the_dev->info.device = test_device;
	}
	if (test_bar_from >= 0 && test_bar_from < 6 && test_bar_to >= 0 && test_bar_to < 6) {
		printf("xkpi: TEST: BAR %d presented as BAR %d\n", test_bar_from, test_bar_to);
		the_dev->info.bar_phys[test_bar_to] = the_dev->info.bar_phys[test_bar_from];
		the_dev->info.bar_len[test_bar_to] = the_dev->info.bar_len[test_bar_from];
	}
	list_for_each_entry(pdrv, &drivers, node)
		if ((only == NULL || pdrv == only) && (id = match(pdrv->id_table, &the_dev->info)) != NULL)
			break;
	if (id == NULL) {
		printf("xkpi: no driver for %04x:%04x class %06x\n", the_dev->info.vendor, the_dev->info.device,
		    the_dev->info.class_code);
		xkpi_pci_device_free(the_dev);
		the_dev = NULL;
		return (-ENODEV);
	}
	the_pdev = pdev_new(the_dev);
	the_pdev->pdrv = pdrv;
	linux_set_current(curthread);
	printf("xkpi: %s probes %04x:%04x (driver_data %#lx)\n", pdrv->name, the_dev->info.vendor,
	    the_dev->info.device, (u_long)id->driver_data);
	r = pdrv->probe(the_pdev, id);
	if (r != 0) {
		printf("xkpi: %s probe returned %d\n", pdrv->name, r);
		the_pdev = NULL;	/* left allocated: probe may still hold references */
	}
	return (r);
}

int
xkpi_pci_attach(void *xb)
{
	return (xkpi_pci_attach_driver(xb, NULL));
}

struct pci_dev *
xkpi_pci_attached(void)
{
	return (the_pdev);
}

/* the kext's stop: the driver's remove, then nothing is left that runs */
void
xkpi_pci_detach(void)
{
	if (the_pdev != NULL && the_pdev->pdrv->remove != NULL)
		the_pdev->pdrv->remove(the_pdev);
	the_pdev = NULL;
	if (the_dev != NULL)
		xkpi_pci_device_free(the_dev);
	the_dev = NULL;
}

bool
is_pci_device(device_t dev)
{
	return (dev == the_dev);
}

struct pci_dev *
lkpinew_pci_dev(device_t dev)
{
	return (pdev_new(dev));
}

/* other functions of the system (the root port, the host bridge) are not reachable: amdgpu copes with NULL */
struct pci_dev *
lkpi_pci_get_domain_bus_and_slot(int domain, unsigned int bus, unsigned int devfn)
{
	if (the_pdev != NULL && bus == the_dev->info.bus && devfn == the_pdev->devfn)
		return (the_pdev);
	return (NULL);
}

struct pci_dev *
lkpi_pci_get_base_class(unsigned int class, struct pci_dev *from)
{
	if (from == NULL && the_pdev != NULL && (the_pdev->class >> 16) == class)
		return (the_pdev);
	return (NULL);
}

static int
bar_ok(struct pci_dev *pdev, int bar)
{
	return (bar >= 0 && bar < 6 && pdev->dev.bsddev != NULL);
}

resource_size_t
pci_resource_start(struct pci_dev *pdev, int bar)
{
	return (bar_ok(pdev, bar) ? pdev->dev.bsddev->info.bar_phys[bar] : 0);
}

resource_size_t
pci_resource_len(struct pci_dev *pdev, int bar)
{
	return (bar_ok(pdev, bar) ? pdev->dev.bsddev->info.bar_len[bar] : 0);
}

/* FreeBSD's (device_t) versions, which linuxkpi's pci_save_state() calls: config space stays as it is */
void
(pci_save_state)(device_t dev)
{
}

void
(pci_restore_state)(device_t dev)
{
}

bool
pci_device_is_present(struct pci_dev *pdev)
{
	return (xb_pci_read(pdev->dev.bsddev->xb, PCIR_VENDOR, 2) != 0xffff);
}

int
pci_get_max_payload(device_t dev)
{
	int cap;

	if (pci_find_cap(dev, PCIY_EXPRESS, &cap) != 0)
		return (128);
	return (128 << (pci_read_config(dev, cap + PCIER_DEVICE_CTL, 2) & PCIEM_CTL_MAX_PAYLOAD) >> 5);
}

/* the ROM is not mapped: amdgpu takes the VBIOS from ACPI VFCT (or VRAM) first */
void *
linuxkpi_pci_map_rom(struct pci_dev *pdev, size_t *size)
{
	*size = 0;
	return (NULL);
}

void
linuxkpi_pci_unmap_rom(struct pci_dev *pdev, void *rom)
{
}

/* ---- interrupts: one vector, delivered in a thread ---- */

struct xkpi_irq {
	void *xb;
	irq_handler_t handler, thread_handler;
	void *arg;
	int enabled;
};

static struct xkpi_irq the_irq;
unsigned int xkpi_irq_count;	/* deliveries since boot, for the stage's summary (xkpi_trace.c) */

int
pci_alloc_irq_vectors(struct pci_dev *pdev, int minv, int maxv, unsigned int flags)
{
	if (minv > 1)
		return (-ENOSPC);
	if (!(flags & (PCI_IRQ_MSI | PCI_IRQ_MSIX | PCI_IRQ_INTX)))
		return (-EINVAL);
	/* which kind it becomes (MSI when the function has one) is decided by XNU at request_irq */
	pdev->msi_enabled = true;
	pdev->dev.irq_start = XKPI_IRQ;
	pdev->dev.irq_end = XKPI_IRQ + 1;
	pdev->irq = XKPI_IRQ;
	return (1);
}

static void
irq_thread(void *arg)
{
	struct xkpi_irq *i = arg;
	irqreturn_t r;

	if (xkpi_irq_count++ == 0)
		printf("xkpi: the first interrupt arrived\n");
	r = i->handler(XKPI_IRQ, i->arg);
	if (r == IRQ_WAKE_THREAD && i->thread_handler != NULL)
		i->thread_handler(XKPI_IRQ, i->arg);
}

int
lkpi_request_irq(struct device *dev, unsigned int irq, irq_handler_t handler, irq_handler_t thread_handler,
    unsigned long flags, const char *name, void *arg)
{
	int msi = 0, cap;

	if (irq != XKPI_IRQ || the_dev == NULL || the_irq.xb != NULL)
		return (-EINVAL);
	the_irq.handler = handler;
	the_irq.thread_handler = thread_handler;
	the_irq.arg = arg;
	xkpi_step("irq-request");
	the_irq.xb = xb_irq_register(the_dev->xb, irq_thread, &the_irq, &msi);
	if (the_irq.xb == NULL)
		return (-ENXIO);
	printf("xkpi: irq %u for %s: %s\n", irq, name, msi ? "MSI" : "pin");
	xkpi_step("irq-enable");
	xb_irq_enable(the_irq.xb);
	the_irq.enabled = 1;
	/* what XNU made of it in the function itself: without one of the enable bits no message ever leaves the device */
	if (pci_find_cap(the_dev, PCIY_MSI, &cap) == 0)
		printf("xkpi: MSI %s, address %#x\n", pci_read_config(the_dev, cap + PCIR_MSI_CTRL, 2) & PCIM_MSICTRL_MSI_ENABLE ?
		    "on" : "off", pci_read_config(the_dev, cap + PCIR_MSI_ADDR, 4));
	if (pci_find_cap(the_dev, PCIY_MSIX, &cap) == 0)
		printf("xkpi: MSI-X %s\n", pci_read_config(the_dev, cap + PCIR_MSIX_CTRL, 2) & PCIM_MSIXCTRL_MSIX_ENABLE ? "on" : "off");
	return (0);
}

void
lkpi_free_irq(unsigned int irq, void *arg)
{
	if (irq != XKPI_IRQ || the_irq.xb == NULL)
		return;
	xb_irq_free(the_irq.xb);
	bzero(&the_irq, sizeof(the_irq));
}

int
lkpi_enable_irq(unsigned int irq)
{
	if (irq != XKPI_IRQ || the_irq.xb == NULL)
		return (-EINVAL);
	xb_irq_enable(the_irq.xb);
	return (0);
}

void
lkpi_disable_irq(unsigned int irq)
{
	if (irq == XKPI_IRQ && the_irq.xb != NULL)
		xb_irq_disable(the_irq.xb);
}

/* ---- ioremap ---- */

struct iomapping {
	struct iomapping *next;
	void *va;
	void *handle;
};

static struct iomapping *iomaps;
static struct mtx iomaps_lock;
MTX_SYSINIT(xkpi_iomaps, &iomaps_lock, "xkpi iomaps", MTX_DEF);

void *
_ioremap_attr(vm_paddr_t phys_addr, unsigned long size, int attr)
{
	struct iomapping *m;
	int cache = attr == VM_MEMATTR_WRITE_COMBINING ? 1 : attr == VM_MEMATTR_WRITE_BACK ? 2 : 0;
	int vram;

	/* an absent BAR (address or length 0) is no mapping, not physical page 0 */
	if (phys_addr == 0 || size == 0) {
		printf("xkpi: ioremap %#jx+%#lx refused\n", (uintmax_t)phys_addr, size);
		return (NULL);
	}
	vram = cache == 1 && size >= (16UL << 20);
	if (xkpi_steps_on())
		printf("xkpi: ioremap %#jx+%#lx cache %d\n", (uintmax_t)phys_addr, size, cache);
	if (vram)
		xkpi_step("vram-map");
	m = malloc(sizeof(*m), M_XKPI_PCI, M_WAITOK);
	m->va = xb_iomap(phys_addr, size, cache, &m->handle);
	if (m->va == NULL) {
		printf("xkpi: ioremap %#jx+%#lx (attr %d) failed\n", (uintmax_t)phys_addr, size, attr);
		free(m, M_XKPI_PCI);
		return (NULL);
	}
	mtx_lock(&iomaps_lock);
	m->next = iomaps;
	iomaps = m;
	mtx_unlock(&iomaps_lock);
	if (vram)
		xkpi_step("vram-mapped");
	return (m->va);
}

void
iounmap(void *addr)
{
	struct iomapping **p, *m = NULL;

	mtx_lock(&iomaps_lock);
	for (p = &iomaps; *p != NULL; p = &(*p)->next)
		if ((*p)->va == addr) {
			m = *p;
			*p = m->next;
			break;
		}
	mtx_unlock(&iomaps_lock);
	if (m == NULL) {
		printf("xkpi: iounmap(%p): not mapped here\n", addr);
		return;
	}
	xb_iounmap(m->handle);
	free(m, M_XKPI_PCI);
}

/* write-combining comes from the mapping (xb_iomap), not from MTRRs */
int
lkpi_arch_phys_wc_add(unsigned long base, unsigned long size)
{
	return (0);
}

void
lkpi_arch_phys_wc_del(int reg)
{
}

int
linux_dev_to_node(struct device *dev)
{
	return (-1);
}

/* ---- ACPI: the tables (VFCT for the VBIOS) through the platform's ACPICA; no namespace objects ---- */

/* AcpiGetTable itself is AppleACPIPlatform's (same ACPICA call, imported by name; build.py: APPLE_IMPORTS) */

ACPI_STATUS
AcpiGetHandle(ACPI_HANDLE parent, const char *path, ACPI_HANDLE *ret)
{
	return (AE_NOT_FOUND);
}

ACPI_STATUS
AcpiEvaluateObject(ACPI_HANDLE object, ACPI_STRING path, ACPI_OBJECT_LIST *params, ACPI_BUFFER *ret)
{
	return (AE_NOT_FOUND);
}

ACPI_STATUS
AcpiGetName(ACPI_HANDLE object, UINT32 type, ACPI_BUFFER *ret)
{
	return (AE_NOT_FOUND);
}

const char *
AcpiFormatException(ACPI_STATUS status)
{
	return (status == AE_OK ? "AE_OK" : status == AE_NOT_FOUND ? "AE_NOT_FOUND" : "AE_ERROR");
}

void
AcpiOsFree(void *p)
{
}

ACPI_HANDLE
bsd_acpi_get_handle(device_t bsddev)
{
	return (NULL);
}

union acpi_object *
acpi_evaluate_dsm_typed(ACPI_HANDLE handle, const guid_t *guid, int rev, int func,
    union acpi_object *argv4, ACPI_OBJECT_TYPE type)
{
	return (NULL);
}

int
register_acpi_notifier(struct notifier_block *nb)
{
	return (0);
}

int
unregister_acpi_notifier(struct notifier_block *nb)
{
	return (0);
}

struct acpi_device *
lkpi_acpi_dev_get_first_match_dev(const char *hid, const char *uid, int64_t hrv)
{
	return (NULL);
}

/* ---- firmware(9) for linux_firmware.c: amdgpu/<file> from the kext's firmware source ---- */

const struct firmware *
firmware_get_flags(const char *name, uint32_t flags)
{
	struct firmware *fw;
	const void *data;
	size_t size;

	if (strncmp(name, "amdgpu/", 7) != 0)
		return (NULL);
	/* P1a never starts the display core: no DCN/DMCUB firmware, whatever was built in */
	if (strncmp(name, "amdgpu/dcn", 10) == 0) {
		printf("xkpi: firmware %s refused (no display core in P1a)\n", name);
		return (NULL);
	}
	if (xb_firmware(name, &data, &size) != 0)
		return (NULL);
	fw = malloc(sizeof(*fw), M_XKPI_PCI, M_WAITOK | M_ZERO);
	fw->name = strdup(name, M_XKPI_PCI);
	fw->data = data;
	fw->datasize = size;
	return (fw);
}

const struct firmware *
firmware_get(const char *name)
{
	return (firmware_get_flags(name, 0));
}

void
firmware_put(const struct firmware *fw, int flags)
{
	if (fw == NULL)
		return;
	xb_firmware_release(fw->name, fw->data, fw->datasize);
	free(__DECONST(char *, fw->name), M_XKPI_PCI);
	free(__DECONST(struct firmware *, fw), M_XKPI_PCI);
}
