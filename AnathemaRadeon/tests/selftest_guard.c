/* SPDX-License-Identifier: MIT */
/* Self-test of the display guard's plan (lkpi/fbguard.c) and of the EFI framebuffer answer amdgpu reads. */
#include "../lkpi/xkpi.h"
#include <sys/linker.h>
#include <machine/metadata.h>
#include "../lkpi/xkpi_fbguard.h"
#include <sys/fbio.h>
#include <dev/vt/vt.h>
#include <vm/vm.h>
#include <vm/vm_phys.h>

extern struct vt_device *main_vd;
int lkpi_i2cbb_transfer(void *adapter, void *msgs, int nmsgs);
void *linux_shmem_file_setup(const char *name, long long size, unsigned long flags);
#include "selftest.h"

#define MiB (1ULL << 20)

static void
base(struct xkpi_fbguard_in *in)
{
	memset(in, 0, sizeof(*in));
	in->fb_base_mc = 0x8000000000ULL;	/* Krackan: VRAM at MC 0x80_0000_0000 */
	in->aper_base = 0x70000000ULL;		/* a carve-out somewhere in RAM */
	in->vram_size = 512 * MiB;
}

static struct xkpi_pipe
pipe(uint64_t addr, uint32_t pitch, uint32_t w, uint32_t h, uint32_t format)
{
	struct xkpi_pipe p = { 1, 0, addr, pitch, w, h, format };

	return (p);
}

int
xkpi_selftest_guard(void)
{
	struct xkpi_fbguard_in in;
	struct xkpi_fbguard_out out;
	struct xkpi_pipe a[XKPI_FBGUARD_PIPES], b[XKPI_FBGUARD_PIPES];
	struct efi_fb *fb;

	st_fail = st_ok = 0;

	/* the GOP picture on pipe 0 at VRAM offset 0, 2880x1800 ARGB8888 */
	base(&in);
	in.pipe[0] = pipe(in.fb_base_mc, 2880, 2880, 1800, 8);
	ST(xkpi_fbguard_plan(&in, &out) && out.scanning == 1);
	ST(out.reserve_end == roundup2(2880ULL * 1800 * 4, PAGE_SIZE));

	/* not at offset 0: the reservation reaches its end */
	in.pipe[0].addr = in.fb_base_mc + 32 * MiB;
	ST(xkpi_fbguard_plan(&in, &out) && out.reserve_end == roundup2(32 * MiB + 2880ULL * 1800 * 4, PAGE_SIZE));

	/* a boot framebuffer larger than the scanout (stride, double buffer) wins */
	in.gop_addr = in.aper_base + 40 * MiB;
	in.gop_size = 20 * MiB;
	ST(xkpi_fbguard_plan(&in, &out) && out.reserve_end == 60 * MiB);

	/* a boot framebuffer outside the carve-out (another GPU's) is ignored */
	in.gop_addr = 0x4000000000ULL;
	ST(xkpi_fbguard_plan(&in, &out) && out.reserve_end == roundup2(32 * MiB + 2880ULL * 1800 * 4, PAGE_SIZE));

	/* scanout from system memory: nothing of VRAM to keep */
	base(&in);
	in.pipe[1] = pipe(0x123400000ULL, 1920, 1920, 1080, 8);
	ST(xkpi_fbguard_plan(&in, &out) && out.reserve_end == 0 && out.scanning == 1);

	/* blanked or stopped pipes do not count; nothing scanning at all is fine */
	base(&in);
	in.pipe[2] = pipe(in.fb_base_mc + 400 * MiB, 4096, 4096, 2160, 8);
	in.pipe[2].hubp_blank = 1;
	in.pipe[3] = pipe(in.fb_base_mc + 400 * MiB, 4096, 4096, 2160, 8);
	in.pipe[3].otg_enabled = 0;
	ST(xkpi_fbguard_plan(&in, &out) && out.reserve_end == 0 && out.scanning == 0);

	/* refusals: a pipe without geometry, a surface near the end of VRAM (amdgpu would reserve nothing), beyond */
	base(&in);
	in.pipe[0] = pipe(in.fb_base_mc, 0, 2880, 1800, 8);
	ST(!xkpi_fbguard_plan(&in, &out));
	in.pipe[0] = pipe(in.fb_base_mc + 490 * MiB, 2880, 2880, 1800, 8);
	ST(!xkpi_fbguard_plan(&in, &out));
	in.pipe[0] = pipe(in.fb_base_mc + 510 * MiB, 2880, 2880, 1800, 8);
	ST(!xkpi_fbguard_plan(&in, &out));
	in.vram_size = 0;
	ST(!xkpi_fbguard_plan(&in, &out));

	/* an unknown format is counted at 8 bytes per pixel */
	base(&in);
	in.pipe[0] = pipe(in.fb_base_mc, 1000, 1000, 1000, 99);
	ST(xkpi_fbguard_plan(&in, &out) && out.reserve_end == roundup2(8000000ULL, PAGE_SIZE));
	ST(xkpi_fbguard_bpp(3) == 2 && xkpi_fbguard_bpp(10) == 4 && xkpi_fbguard_bpp(24) == 8);

	/* the laptop (radeon=discovery log): pipe 0 1920x1200 ARGB8888, PITCH register 1919, surface at MC
	 * 0x80_0000_0000; GOP framebuffer 0xc0000000+0x8ca000 seen through BAR0 0xc0000000+256 MiB, carve-out at
	 * CPU 0x8_6000_0000. Before the fix: pitch read as 1919 (0x8c9000) and GOP not counted. */
	base(&in);
	in.aper_base = 0x860000000ULL;
	in.bar0_base = 0xc0000000ULL;
	in.bar0_size = 256 * MiB;
	in.pipe[0] = xkpi_fbguard_decode(0, 8, 1200 << 16 | 1920, 1919, 0, 0x80, 1);
	ST(in.pipe[0].pitch == 1920 && in.pipe[0].width == 1920 && in.pipe[0].height == 1200 &&
	    in.pipe[0].addr == 0x8000000000ULL && in.pipe[0].otg_enabled && !in.pipe[0].hubp_blank);
	ST(xkpi_fbguard_plan(&in, &out) && out.reserve_end == 0x8ca000);
	in.gop_addr = 0xc0000000ULL;
	in.gop_size = 0x8ca000;
	ST(xkpi_fbguard_plan(&in, &out) && out.gop_counted && out.reserve_end == 0x8ca000);
	ST(strstr(out.why, "boot framebuffer included") != NULL);
	/* a larger boot framebuffer through BAR0 wins; one outside both windows is not counted, and said so */
	in.gop_size = 16 * MiB;
	ST(xkpi_fbguard_plan(&in, &out) && out.gop_counted && out.reserve_end == 16 * MiB);
	in.gop_addr = 0x4000000000ULL;
	ST(xkpi_fbguard_plan(&in, &out) && !out.gop_counted && out.reserve_end == 0x8ca000);
	ST(strstr(out.why, "not counted") != NULL);
	/* a pitch register below the width is no picture the plan can size */
	in.pipe[0] = xkpi_fbguard_decode(0, 8, 1200 << 16 | 1920, 100, 0, 0x80, 1);
	ST(!xkpi_fbguard_plan(&in, &out));

	/* before/after comparison */
	memset(a, 0, sizeof(a));
	a[0] = pipe(0x8000000000ULL, 2880, 2880, 1800, 8);
	memcpy(b, a, sizeof(b));
	ST(xkpi_fbguard_same(a, b));
	b[0].addr += PAGE_SIZE;
	ST(!xkpi_fbguard_same(a, b));
	b[0] = a[0];
	b[1].otg_enabled = 1;
	ST(!xkpi_fbguard_same(a, b));

	/* a chip another start left running: values of the real 1002:1638 */
	ST(!xkpi_fbguard_used(1, 0) && xkpi_fbguard_used(1, 0xffffff) && !xkpi_fbguard_used(0, 0xffffff));

	/* the answer amdgpu_gmc_efifb_size reads */
	ST(preload_search_info(preload_kmdp, MODINFO_METADATA | MODINFOMD_EFI_FB) == NULL);
	xkpi_fbguard_set_efifb(0x70000000ULL, 21 * MiB, 2880, 1800, 2880);
	fb = (struct efi_fb *)preload_search_info(preload_kmdp, MODINFO_METADATA | MODINFOMD_EFI_FB);
	ST(fb != NULL && fb->fb_addr == 0x70000000ULL && fb->fb_size == 21 * MiB && fb->fb_stride == 2880);
	ST(preload_search_info(preload_kmdp, MODINFO_METADATA | MODINFOMD_VBE_FB) == NULL);
	xkpi_fbguard_set_efifb(0, 0, 0, 0, 0);
	ST(preload_search_info(preload_kmdp, MODINFO_METADATA | MODINFOMD_EFI_FB) == NULL);

	/* what register/unregister_fictitious_range and the i2c/shmem paths of amdgpu's init meet */
	ST(main_vd != NULL && main_vd->vd_driver == NULL && main_vd->vd_softc != NULL);
	ST(vm_phys_fictitious_reg_range(0x70000000ULL, 0x90000000ULL, VM_MEMATTR_WRITE_COMBINING) == 0);
	vm_phys_fictitious_unreg_range(0x70000000ULL, 0x90000000ULL);
	ST(lkpi_i2cbb_transfer(NULL, NULL, 1) == -EIO);
	ST((uintptr_t)linux_shmem_file_setup("st", 4096, 0) >= (uintptr_t)-4095);

	printf("selftest guard: %d ok, %d failed\n", st_ok, st_fail);
	return (st_fail);
}
