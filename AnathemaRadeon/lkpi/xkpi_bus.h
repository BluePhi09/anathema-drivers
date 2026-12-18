/* SPDX-License-Identifier: MIT */
/* our struct _device (FreeBSD keeps it private to subr_bus.c); the kobj header must come first */
#ifndef XKPI_BUS_H
#define XKPI_BUS_H
#include <sys/kobj.h>
#include "../xb/xb.h"

struct _device {
	KOBJ_FIELDS;
	device_t parent;
	const char *name;
	int unit;
	char nameunit[32];
	void *softc;
	void *ivars;
	devclass_t devclass;
	void *xb;			/* the bridge's PCI handle */
	struct xb_pci_info info;
};

void xkpi_bus_init(void);
device_t xkpi_pci_device(void *xb, const char *name, int unit);
void xkpi_pci_device_free(device_t d);
#endif
