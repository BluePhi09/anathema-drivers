/* SPDX-License-Identifier: MIT */
/* Self-test of drm's core on the layer, in the kernel (radeon=selftest): a minimal DRM driver takes the PCI
 * function (QEMU's ati-vga), allocates a drm_device, registers it (minors, cdevs, sysfs/kobjects, idr) and
 * unregisters it again. Built with drm's flags (build.py). */
#include <drm/drm_drv.h>
#include <drm/drm_device.h>
#include <drm/drm_file.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_managed.h>
#include <linux/pci.h>
#include <linux/firmware.h>
#include "selftest.h"

int xkpi_pci_attach_driver(void *xb, struct pci_driver *only);
void xkpi_pci_detach(void);

static const struct drm_driver st_drm_driver = {
	.driver_features = 0,
	.name = "xkpist",
	.desc = "xkpi self-test",
	.major = 1,
};

struct st_dev {
	struct drm_device drm;
};

static int st_registered;

static int
st_drm_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct st_dev *s;
	int r;

	s = devm_drm_dev_alloc(&pdev->dev, &st_drm_driver, struct st_dev, drm);
	ST(!IS_ERR(s));
	if (IS_ERR(s))
		return (PTR_ERR(s));
	pci_set_drvdata(pdev, &s->drm);
	/* whether this build embedded firmware (FIRMWARE=): reported, not asserted */
	{
		const struct firmware *fw;

		if (request_firmware(&fw, "amdgpu/psp_14_0_4_toc.bin", &pdev->dev) == 0) {
			printf("selftest drm: embedded firmware reachable (psp_14_0_4_toc %zu bytes)\n", fw->size);
			release_firmware(fw);
		} else
			printf("selftest drm: no firmware embedded\n");
	}
	r = drm_dev_register(&s->drm, 0);
	ST(r == 0);
	st_registered = r == 0;
	return (r);
}

static void
st_drm_remove(struct pci_dev *pdev)
{
	struct drm_device *d = pci_get_drvdata(pdev);

	if (d != NULL && st_registered)
		drm_dev_unregister(d);
	st_registered = 0;
}

static const struct pci_device_id st_drm_ids[] = {
	{ PCI_DEVICE(0x1002, PCI_ANY_ID) },
	{ 0 }
};

static struct pci_driver st_drm_pci = {
	.name = "xkpist",
	.id_table = st_drm_ids,
	.probe = st_drm_probe,
	.remove = st_drm_remove,
};

int
xkpi_selftest_drm(void *xb)
{
	st_fail = st_ok = 0;
	ST(pci_register_driver(&st_drm_pci) == 0);
	ST(xkpi_pci_attach_driver(xb, &st_drm_pci) == 0);
	ST(st_registered);
	xkpi_pci_detach();
	pci_unregister_driver(&st_drm_pci);
	printf("selftest drm: %d ok, %d failed\n", st_ok, st_fail);
	return (st_fail);
}
