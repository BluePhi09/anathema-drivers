/* SPDX-License-Identifier: MIT */
/* Data the FreeBSD/Linux code expects from the kernel, and the small functions without a home elsewhere. */
#include "xkpi.h"
#include <sys/bus.h>
#include <sys/sysctl.h>
#include <sys/vnode.h>
#include <sys/capsicum.h>
#include <sys/linker.h>
#include <vm/vm.h>
#include <vm/pmap.h>
#include <machine/md_var.h>

/* FreeBSD's direct map is XNU's physmap: PHYS_TO_DMAP(pa) = physmap_base + pa */
struct kva_layout_s kva_layout;
vm_paddr_t dmaplimit;

void
xkpi_dmap_init(void)
{
	uint64_t base, size;

	xb_physmap(&base, &size);
	kva_layout.dmap_low = base;
	kva_layout.dmap_high = base + size;
	dmaplimit = size;
}

u_int cpu_clflush_line_size = 64;
const char osrelease[] = "16.0-ANATHEMA";
device_t root_bus;
struct sysctl_oid_list sysctl__children;
struct vnodeop_desc vop_stat_desc, vop_unlock_desc;
const cap_rights_t cap_no_rights;
linker_file_t __this_linker_file;
caddr_t preload_kmdp;

/* the loader's metadata: only the EFI framebuffer is answered, and only what the display guard set
 * (xkpi_amdgpu.c), which amdgpu's stolen-memory sizing reads (amdgpu_gmc_efifb_size) */
#include <sys/linker.h>
#include <machine/metadata.h>
#include "xkpi_fbguard.h"

static struct efi_fb guard_efifb;

void
xkpi_fbguard_set_efifb(uint64_t fb_addr, uint64_t fb_size, uint32_t width, uint32_t height, uint32_t stride)
{
	bzero(&guard_efifb, sizeof(guard_efifb));
	guard_efifb.fb_addr = fb_addr;
	guard_efifb.fb_size = fb_size;
	guard_efifb.fb_width = width;
	guard_efifb.fb_height = height;
	guard_efifb.fb_stride = stride;
}

caddr_t
preload_search_info(caddr_t mod, int inf)
{
	if (inf == (MODINFO_METADATA | MODINFOMD_EFI_FB) && guard_efifb.fb_size != 0)
		return ((caddr_t)&guard_efifb);
	return (NULL);
}

void
local_bh_disable(void)
{
}

void
local_bh_enable(void)
{
}

/* vt(4)'s console device: drm-kmod's register/unregister_fictitious_range freeze and unfreeze its framebuffer
 * (linux_fb.c). There is no vt here: an empty device without a driver (freeze then does nothing) whose softc is a
 * framebuffer nobody draws to (unfreeze clears a flag on it). */
#include <sys/fbio.h>
#include <dev/vt/vt.h>

static struct fb_info vt_fb;
static struct vt_device vt_dev = { .vd_softc = &vt_fb };
struct vt_device *main_vd = &vt_dev;

/* ---- character devices: made (drm and linuxkpi make /dev nodes) but not published; nothing opens them ---- */
#include <sys/conf.h>

MALLOC_DEFINE(M_XKPI_CDEV, "xkpi_cdev", "unpublished cdevs");

/* the devsw's d_devs list is how linuxkpi finds a cdev again (linux_find_cdev), so it is kept as make_dev does */
static struct mtx devmtx;
MTX_SYSINIT(xkpi_devmtx, &devmtx, "xkpi cdev", MTX_DEF);

void
make_dev_args_init_impl(struct make_dev_args *args, size_t sz)
{
	bzero(args, sz);
	args->mda_size = sz;
}

static struct cdev *
cdev_new(const char *fmt, va_list ap)
{
	struct cdev *d = malloc(sizeof(*d), M_XKPI_CDEV, M_WAITOK | M_ZERO);

	vsnprintf(d->si_name, sizeof(d->si_name), fmt, ap);
	return (d);
}

int
make_dev_s(struct make_dev_args *args, struct cdev **cdev, const char *fmt, ...)
{
	struct cdev *d;
	va_list ap;

	va_start(ap, fmt);
	d = cdev_new(fmt, ap);
	va_end(ap);
	d->si_devsw = args->mda_devsw;
	d->si_drv1 = args->mda_si_drv1;
	d->si_drv2 = args->mda_si_drv2;
	if (d->si_devsw != NULL) {
		mtx_lock(&devmtx);
		LIST_INSERT_HEAD(&d->si_devsw->d_devs, d, si_list);
		mtx_unlock(&devmtx);
	}
	*cdev = d;
	return (0);
}

int
make_dev_alias_p(int flags, struct cdev **cdev, struct cdev *pdev, const char *fmt, ...)
{
	struct cdev *d;
	va_list ap;

	va_start(ap, fmt);
	d = cdev_new(fmt, ap);
	va_end(ap);
	d->si_devsw = pdev->si_devsw;
	d->si_drv1 = pdev->si_drv1;
	d->si_drv2 = pdev->si_drv2;
	d->si_flags |= SI_ALIAS;	/* not on the devsw's list, as with make_dev_alias */
	*cdev = d;
	return (0);
}

void
destroy_dev(struct cdev *dev)
{
	if (dev->si_devsw != NULL && !(dev->si_flags & SI_ALIAS)) {
		mtx_lock(&devmtx);
		LIST_REMOVE(dev, si_list);
		mtx_unlock(&devmtx);
	}
	free(dev, M_XKPI_CDEV);
}

const char *
devtoname(struct cdev *dev)
{
	return (dev->si_name);
}

dev_t
dev2udev(struct cdev *dev)
{
	return ((dev_t)(uintptr_t)dev);
}

void
dev_lock(void)
{
	mtx_lock(&devmtx);
}

void
dev_unlock(void)
{
	mtx_unlock(&devmtx);
}

/* ---- stand-ins with an honest answer, so amdgpu's init never meets a panic stub here ---- */
#include <linux/debugfs.h>
#include <linux/err.h>
#include <vm/vm_pageout.h>

/* no debugfs: what Linux returns when it is not built in */
struct dentry *
debugfs_create_dir(const char *name, struct dentry *parent)
{
	return (ERR_PTR(-ENODEV));
}

struct dentry *
debugfs_create_file(const char *name, umode_t mode, struct dentry *parent, void *data,
    const struct file_operations *fops)
{
	return (ERR_PTR(-ENODEV));
}

void
debugfs_create_atomic_t(const char *name, umode_t mode, struct dentry *parent, atomic_t *value)
{
}

void
debugfs_remove(struct dentry *dentry)
{
}

/* the kext is soft-float: no FPU state to save around "FPU" sections */
void
lkpi_kernel_fpu_begin(void)
{
}

void
lkpi_kernel_fpu_end(void)
{
}

int
power_profile_get_state(void)
{
	return (0);	/* POWER_PROFILE_PERFORMANCE */
}

/* at most maxpps events per second, as kern_time.c's (a negative maxpps: no limit, 0: none) */
int
eventratecheck(struct timeval *lasttime, int *curpps, int maxpps)
{
	struct timeval now;

	getmicrouptime(&now);
	if (lasttime->tv_sec != now.tv_sec || (lasttime->tv_sec == 0 && lasttime->tv_usec == 0)) {
		*lasttime = now;
		*curpps = 1;
		return (maxpps != 0);
	}
	(*curpps)++;
	return (maxpps < 0 || *curpps <= maxpps);
}

/* an allocation that may sleep failed: give the system a moment, as vm_wait does */
void
vm_wait(vm_object_t obj)
{
	pause("vmwait", hz / 100);
}

/* drm's in-kernel clients (fbdev emulation) are not built (no DRM_CLIENT): none can start (drm's types stay
 * opaque here, the layer does not include drm's headers) */
int
drm_client_init(void *dev, void *client, const char *name, const void *funcs)
{
	return (-ENODEV);
}

void
drm_client_register(void *client)
{
}

/* ---- reached on the init path (reach.py), answered instead of stubbed ---- */
#include <vm/vm_phys.h>
#include <linux/i2c.h>
#include <linux/shmem_fs.h>

/* drm-kmod registers the VRAM aperture as fictitious pages for mmap of BOs (register_fictitious_range, after
 * every ip_init); nothing maps BOs to userland here */
int
vm_phys_fictitious_reg_range(vm_paddr_t start, vm_paddr_t end, vm_memattr_t memattr)
{
	printf("xkpi: fictitious range %#jx-%#jx accepted (no userland mappings in P1a)\n", (uintmax_t)start,
	    (uintmax_t)end);
	return (0);
}

void
vm_phys_fictitious_unreg_range(vm_paddr_t start, vm_paddr_t end)
{
}

/* i2c (atombios i2c buses, the FRU EEPROM): adapters are accepted, every transfer fails */
int
lkpi_i2c_add_adapter(struct i2c_adapter *adapter)
{
	return (0);
}

int
lkpi_i2c_bit_add_bus(struct i2c_adapter *adapter)
{
	return (0);
}

int
lkpi_i2c_del_adapter(struct i2c_adapter *adapter)
{
	return (0);
}

int
lkpi_i2cbb_transfer(struct i2c_adapter *adapter, struct i2c_msg *msgs, int nmsgs)
{
	return (-EIO);
}

/* user memory of the calling task: only the gate's threads (xkpi_gate.c) have any */
int
copyin(const void *uaddr, void *kaddr, size_t len)
{
	return (xb_copyin(uaddr, kaddr, len));
}

int
copyout(const void *kaddr, void *uaddr, size_t len)
{
	return (xb_copyout(kaddr, uaddr, len));
}

/* TTM unmaps a moved BO from every process; a BO that user space has mapped is pinned and does not move (xkpi_gate.c) */
void
lkpi_unmap_mapping_range(void *obj, loff_t const holebegin, loff_t const holelen, int even_cows)
{
}

/* TTM swaps BOs out to shmem under memory pressure: no shmem here, the swapout fails and TTM keeps the pages */
struct linux_file *
linux_shmem_file_setup(const char *name, loff_t size, unsigned long flags)
{
	printf("xkpi: shmem file %s (%jd bytes) refused: TTM swapout is not supported\n", name, (intmax_t)size);
	return (ERR_PTR(-ENOMEM));
}

struct linux_file *
linux_shmem_file_setup_with_mnt(struct vfsmount *mount, const char *name, loff_t size, unsigned long flags)
{
	return (linux_shmem_file_setup(name, size, flags));
}

struct page *
linux_shmem_read_mapping_page_gfp(vm_object_t obj, int pindex, gfp_t gfp)
{
	return (ERR_PTR(-ENOMEM));
}

/* the SMU reports a thermal emergency (smu_swctf_delayed_work_handler): macOS is not shut down from here */
void
shutdown_nice(int howto)
{
	printf("xkpi: *** GPU THERMAL EMERGENCY: amdgpu asks for a shutdown (%#x); not done, shut down by hand ***\n",
	    howto);
}
