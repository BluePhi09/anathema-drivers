/* SPDX-License-Identifier: MIT */
/* Just enough newbus for linuxkpi: devices, devclasses, and the kobj method calls the PCI inlines make on a
 * device's parent (PCI_READ_CONFIG, BUS_READ_IVAR, ...). struct _device and struct devclass are private to
 * FreeBSD's subr_bus.c, so they are ours here; only the kobj header (ops) must come first. A PCI device made by
 * xkpi_pci_device() hangs below one bus device whose methods go to the XNU bridge. */
#include "xkpi.h"
#include <sys/bus.h>
#include <sys/rman.h>
#include <machine/resource.h>
#include <sys/kobj.h>
#include <dev/pci/pcivar.h>
#include <dev/pci/pcireg.h>
#include "xkpi_bus.h"

MALLOC_DEFINE(M_XKPI_BUS, "xkpi_bus", "newbus stand-in");

struct devclass {
	const char *name;
	device_t devs[8];
};

static struct devclass classes[16];
static struct sx bus_topo;
static int bus_topo_ready;

/* ---- kobj: method descriptors and lookup ---- */

static int xkpi_no_method(void) { return (ENXIO); }

#define DESC(n) struct kobjop_desc n##_desc = { 0, { &n##_desc, (kobjop_t)xkpi_no_method } }
DESC(bus_read_ivar);
DESC(pci_read_config);
DESC(pci_write_config);
DESC(pci_enable_busmaster);
DESC(pci_disable_busmaster);
DESC(pci_enable_io);
DESC(pci_find_cap);
DESC(pci_find_extcap);
DESC(pci_release_msi);
DESC(pci_set_powerstate);

static int
pcib_read_ivar(device_t bus, device_t child, int which, uintptr_t *result)
{
	struct xb_pci_info *i = &child->info;

	switch (which) {
	case PCI_IVAR_VENDOR: *result = i->vendor; break;
	case PCI_IVAR_DEVICE: *result = i->device; break;
	case PCI_IVAR_SUBVENDOR: *result = i->subvendor; break;
	case PCI_IVAR_SUBDEVICE: *result = i->subdevice; break;
	case PCI_IVAR_REVID: *result = i->revision; break;
	case PCI_IVAR_CLASS: *result = (i->class_code >> 16) & 0xff; break;
	case PCI_IVAR_SUBCLASS: *result = (i->class_code >> 8) & 0xff; break;
	case PCI_IVAR_PROGIF: *result = i->class_code & 0xff; break;
	case PCI_IVAR_DOMAIN: *result = 0; break;
	case PCI_IVAR_BUS: *result = i->bus; break;
	case PCI_IVAR_SLOT: *result = i->slot; break;
	case PCI_IVAR_FUNCTION: *result = i->func; break;
	case PCI_IVAR_DEVID: *result = (uint32_t)i->device << 16 | i->vendor; break;
	case PCI_IVAR_CMDREG: *result = xb_pci_read(child->xb, PCIR_COMMAND, 2); break;
	case PCI_IVAR_IRQ: *result = 255; break;
	case PCI_IVAR_ETHADDR: return (EINVAL);
	default:
		printf("xkpi: pci ivar %d not supported\n", which);
		return (ENOENT);
	}
	return (0);
}

static uint32_t
pcib_read_config(device_t bus, device_t child, int reg, int width)
{
	return (xb_pci_read(child->xb, reg, width));
}

static void
pcib_write_config(device_t bus, device_t child, int reg, uint32_t val, int width)
{
	xb_pci_write(child->xb, reg, width, val);
}

static int
pcib_enable_busmaster(device_t bus, device_t child)
{
	xb_pci_enable(child->xb, 1, 1);
	return (0);
}

/* P1a keeps bus mastering on: pci_disable_device() on amdgpu's error and remove paths would clear it, and the
 * panel may still be scanned out through this function (GOP / NVIDIA proxy). Logged, not done. */
static int
pcib_disable_busmaster(device_t bus, device_t child)
{
	printf("xkpi: %s: bus master stays on (disable requested)\n", child->nameunit);
	return (0);
}

static int
pcib_enable_io(device_t bus, device_t child, int space)
{
	if (space == SYS_RES_MEMORY)
		xb_pci_enable(child->xb, 1, (xb_pci_read(child->xb, PCIR_COMMAND, 2) & PCIM_CMD_BUSMASTEREN) != 0);
	return (0);
}

/* walks the capability list (or the extended one) like pci_find_cap */
static int
pcib_find_cap(device_t bus, device_t child, int capability, int *capreg)
{
	int ptr, n = 0;

	if (!(xb_pci_read(child->xb, PCIR_STATUS, 2) & PCIM_STATUS_CAPPRESENT))
		return (ENXIO);
	for (ptr = xb_pci_read(child->xb, PCIR_CAP_PTR, 1); ptr != 0 && n < 48; n++) {
		if (xb_pci_read(child->xb, ptr + PCICAP_ID, 1) == capability) {
			if (capreg != NULL)
				*capreg = ptr;
			return (0);
		}
		ptr = xb_pci_read(child->xb, ptr + PCICAP_NEXTPTR, 1);
	}
	return (ENOENT);
}

static int
pcib_find_extcap(device_t bus, device_t child, int capability, int *capreg)
{
	uint32_t ecap;
	int ptr = PCIR_EXTCAP, n = 0;

	for (; ptr != 0 && n < 256; n++) {
		ecap = xb_pci_read(child->xb, ptr, 4);
		if (ecap == 0xffffffff || ecap == 0)
			return (ENOENT);
		if (PCI_EXTCAP_ID(ecap) == capability) {
			if (capreg != NULL)
				*capreg = ptr;
			return (0);
		}
		ptr = PCI_EXTCAP_NEXTPTR(ecap);
	}
	return (ENOENT);
}

static int
pcib_release_msi(device_t bus, device_t child)
{
	return (0);
}

/* power states: the function stays in D0; asking for another one is refused, not pretended */
static int
pcib_set_powerstate(device_t bus, device_t child, int state)
{
	return (state == PCI_POWERSTATE_D0 ? 0 : EOPNOTSUPP);
}

static const struct kobj_method pcib_methods[] = {
	{ &bus_read_ivar_desc, (kobjop_t)pcib_read_ivar },
	{ &pci_read_config_desc, (kobjop_t)pcib_read_config },
	{ &pci_write_config_desc, (kobjop_t)pcib_write_config },
	{ &pci_enable_busmaster_desc, (kobjop_t)pcib_enable_busmaster },
	{ &pci_disable_busmaster_desc, (kobjop_t)pcib_disable_busmaster },
	{ &pci_enable_io_desc, (kobjop_t)pcib_enable_io },
	{ &pci_find_cap_desc, (kobjop_t)pcib_find_cap },
	{ &pci_find_extcap_desc, (kobjop_t)pcib_find_extcap },
	{ &pci_release_msi_desc, (kobjop_t)pcib_release_msi },
	{ &pci_set_powerstate_desc, (kobjop_t)pcib_set_powerstate },
	{ NULL, NULL }
};

static struct kobj_class pcib_class = { .name = "xkpi_pcib", .methods = pcib_methods };
static const struct kobj_method null_method = { NULL, NULL };
static struct kobj_ops pcib_ops;
static struct kobj_class plain_class = { .name = "xkpi_device", .methods = NULL };
static struct kobj_ops plain_ops;

kobj_method_t *
kobj_lookup_method(kobj_class_t cls, kobj_method_t **cep, kobjop_desc_t desc)
{
	kobj_method_t *m;

	for (m = cls->methods; m != NULL && m->desc != NULL; m++)
		if (m->desc == desc) {
			if (cep != NULL)
				*cep = m;
			return (m);
		}
	printf("xkpi: kobj method %p not provided by %s\n", desc, cls->name);
	return (&desc->deflt);
}

int
kobj_error_method(void)
{
	return (ENXIO);
}

/* ---- devices ---- */

static struct _device pcib;

void
xkpi_bus_init(void)
{
	int i;

	for (i = 0; i < KOBJ_CACHE_SIZE; i++) {
		pcib_ops.cache[i] = &null_method;
		plain_ops.cache[i] = &null_method;
	}
	pcib_ops.cls = &pcib_class;
	plain_ops.cls = &plain_class;
	pcib.ops = &pcib_ops;
	strlcpy(pcib.nameunit, "pci0", sizeof(pcib.nameunit));
	pcib.name = "pci";
	sx_init(&bus_topo, "xkpi bus_topo");
	bus_topo_ready = 1;
	root_bus = &pcib;
}

device_t
xkpi_pci_device(void *xb, const char *name, int unit)
{
	device_t d = malloc(sizeof(*d), M_XKPI_BUS, M_WAITOK | M_ZERO);

	d->ops = &plain_ops;
	d->parent = &pcib;
	d->name = name;
	d->unit = unit;
	snprintf(d->nameunit, sizeof(d->nameunit), "%s%d", name, unit);
	d->xb = xb;
	xb_pci_info(xb, &d->info);
	return (d);
}

void
xkpi_pci_device_free(device_t d)
{
	free(d, M_XKPI_BUS);
}

device_t device_get_parent(device_t dev) { return (dev->parent); }
const char *device_get_nameunit(device_t dev) { return (dev->nameunit); }
const char *device_get_name(device_t dev) { return (dev->name); }
int device_get_unit(device_t dev) { return (dev->unit); }
void *device_get_softc(device_t dev) { return (dev->softc); }
void device_set_softc(device_t dev, void *softc) { dev->softc = softc; }
void *device_get_ivars(device_t dev) { return (dev->ivars); }
void device_set_ivars(device_t dev, void *ivars) { dev->ivars = ivars; }
devclass_t device_get_devclass(device_t dev) { return (dev->devclass); }
driver_t *device_get_driver(device_t dev) { return (NULL); }
void device_set_desc(device_t dev, const char *desc) { }
void device_set_desc_copy(device_t dev, const char *desc) { }

int
device_printf(device_t dev, const char *fmt, ...)
{
	va_list ap;
	int r;

	r = printf("%s: ", dev != NULL ? dev->nameunit : "?");
	va_start(ap, fmt);
	r += vprintf(fmt, ap);
	va_end(ap);
	return (r);
}

int
device_print_prettyname(device_t dev)
{
	return (printf("%s: ", dev->nameunit));
}

devclass_t
devclass_find(const char *name)
{
	int i;

	for (i = 0; i < nitems(classes); i++)
		if (classes[i].name != NULL && strcmp(classes[i].name, name) == 0)
			return (&classes[i]);
	return (NULL);
}

devclass_t
devclass_create(const char *name)
{
	devclass_t dc = devclass_find(name);
	int i;

	if (dc != NULL)
		return (dc);
	for (i = 0; i < nitems(classes); i++)
		if (classes[i].name == NULL) {
			classes[i].name = name;
			return (&classes[i]);
		}
	panic("xkpi: too many devclasses");
}

device_t
devclass_get_device(devclass_t dc, int unit)
{
	return (dc != NULL && unit >= 0 && unit < nitems(dc->devs) ? dc->devs[unit] : NULL);
}

void
devctl_notify(const char *system, const char *subsystem, const char *type, const char *data)
{
}

void
bus_topo_lock(void)
{
	sx_xlock(&bus_topo);
}

void
bus_topo_unlock(void)
{
	sx_xunlock(&bus_topo);
}

/* children: linuxkpi's device_add() gives every Linux class device (drm minors, ...) a newbus child */
static struct mtx children_lock;
MTX_SYSINIT(xkpi_children, &children_lock, "xkpi children", MTX_DEF);
static struct { const char *name; int next; } units[16];

device_t
device_add_child(device_t parent, const char *name, int unit)
{
	device_t d = malloc(sizeof(*d), M_XKPI_BUS, M_WAITOK | M_ZERO);
	int i;

	if (unit < 0) {
		mtx_lock(&children_lock);
		for (i = 0; i < nitems(units) && units[i].name != NULL && strcmp(units[i].name, name) != 0; i++)
			;
		if (i == nitems(units))
			panic("xkpi: too many device names");
		units[i].name = name;
		unit = units[i].next++;
		mtx_unlock(&children_lock);
	}
	d->ops = &plain_ops;
	d->parent = parent;
	d->name = name;
	d->unit = unit;
	snprintf(d->nameunit, sizeof(d->nameunit), "%s%d", name != NULL ? name : "?", unit);
	if (parent != NULL)
		d->xb = parent->xb;
	return (d);
}

int
device_delete_child(device_t parent, device_t child)
{
	free(child, M_XKPI_BUS);
	return (0);
}
