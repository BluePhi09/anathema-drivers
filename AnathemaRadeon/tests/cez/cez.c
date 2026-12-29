/* SPDX-License-Identifier: MIT */
/* The pretend Cezanne's registers, memory and page tables, interrupt ring, security processor (PSP) and power controller (SMU).
 * The command processors are in cez_cp.c. File names in comments are amdgpu's, all MIT-licensed. */
#define CEZ_REG_TABLE
#include "cez_int.h"

#define HUB(p) { p##_MC_VM_FB_LOCATION_BASE, p##_MC_VM_FB_LOCATION_TOP, p##_MC_VM_FB_OFFSET, p##_MC_VM_SYSTEM_APERTURE_LOW_ADDR, \
	p##_MC_VM_SYSTEM_APERTURE_HIGH_ADDR, p##_MC_VM_MX_L1_TLB_CNTL, p##_VM_CONTEXT0_CNTL, p##_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32, \
	p##_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32, p##_VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32, p##_VM_INVALIDATE_ENG0_SEM, \
	p##_VM_INVALIDATE_ENG0_REQ, p##_VM_INVALIDATE_ENG0_ACK, p##_VM_L2_PROTECTION_FAULT_STATUS, \
	p##_VM_L2_PROTECTION_FAULT_ADDR_LO32, p##_VM_L2_PROTECTION_FAULT_ADDR_HI32 }
const struct hub cez_hubs[2] = { HUB(GC), HUB(MMHUB) };

void
cez_err(struct cez *c, const char *fmt, ...)
{
	char s[300];
	va_list ap;

	c->st.errors++;
	va_start(ap, fmt);
	vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	c->op.error(c->ctx, s);
}

const char *
cez_reg_name(uint32_t reg)
{
	unsigned int i;

	for (i = 0; i < sizeof(cez_regdefs) / sizeof(cez_regdefs[0]); i++)
		if (cez_regdefs[i].reg == reg)
			return (cez_regdefs[i].name);
	return ("(no such register)");
}

/* ---- memory ---- */

/* bus address: the carve-out or the machine's memory */
static int
phys(struct cez *c, uint64_t pa, void *buf, uint32_t len, int write)
{
	if (pa >= c->fb_pa && pa + len <= c->fb_pa + CEZ_VRAM) {
		if (write)
			memcpy(c->vram + (pa - c->fb_pa), buf, len);
		else
			memcpy(buf, c->vram + (pa - c->fb_pa), len);
		return (0);
	}
	return (c->op.dma(c->ctx, pa, buf, len, write));
}

enum { PTE_VALID = 1, PTE_SYSTEM = 2, PTE_SNOOP = 4, PTE_EXEC = 16, PTE_READ = 32, PTE_WRITE = 64 };
#define PDE_IS_PTE (1ull << 54)

static uint64_t
reg64(struct cez *c, uint32_t lo)
{
	return (c->r[lo] | (uint64_t)c->r[lo + 1] << 32);
}

/* one entry of a page table: tables lie in the carve-out unless their pointer says system memory */
static int
entry(struct cez *c, uint64_t dir, uint64_t idx, uint64_t *e)
{
	uint64_t a = (dir & 0x0000ffffffffffc0ull) + idx * 8;

	if (!(dir & PTE_SYSTEM) && (a < c->fb_pa || a + 8 > c->fb_pa + CEZ_VRAM)) {
		cez_err(c, "page table at %#llx is not in the carve-out", (unsigned long long)a);
		return (-1);
	}
	if (phys(c, a, e, 8, 0) != 0) {
		cez_err(c, "page table at %#llx is not memory", (unsigned long long)a);
		return (-1);
	}
	return (0);
}

/* the walk of GMC 9 (gmc_v9_0.c, gfxhub_v1_0.c): context 0 is one flat table for the GART, the others four levels of 9 bits */
static uint64_t
walk(struct cez *c, int hub, int vmid, uint64_t va)
{
	const struct hub *h = &cez_hubs[hub];
	uint32_t cntl = c->r[h->ctx0 + vmid];
	uint64_t start = reg64(c, h->ctx0_start + 2 * vmid) << 12, end = reg64(c, h->ctx0_end + 2 * vmid) << 12;
	uint64_t dir = reg64(c, h->ctx0_base + 2 * vmid), e, off;
	int depth = cntl >> 1 & 3, bits = (cntl >> 3 & 15) + 9, l;

	if (!(cntl & 1) || va < start || va > (end | 0xfff) || !(dir & PTE_VALID))
		return (0);
	off = (va - start) >> 12;
	for (l = depth; l >= 0; l--) {
		int sh = l == 0 ? 0 : bits + 9 * (l - 1);
		uint64_t idx = l == depth ? off >> sh : off >> sh & ((1u << (l == 0 ? bits : 9)) - 1);

		if (entry(c, dir, idx, &e) != 0 || !(e & PTE_VALID))
			return (0);
		if (l == 0)
			return (e & ~PDE_IS_PTE);
		if (e & PDE_IS_PTE)	/* a big page: the rest of the address goes on top */
			return ((e & ~PDE_IS_PTE) + ((off & ((1ull << sh) - 1)) << 12));
		dir = e;
	}
	return (0);
}

static void
vm_fault(struct cez *c, int hub, int vmid, uint64_t va, int write, int perm, const char *who)
{
	const struct hub *h = &cez_hubs[hub];
	uint32_t d[4] = { (uint32_t)(va >> 12), (uint32_t)(va >> 44 & 0xf) | (write ? 0x20 : 0), 0, 0 };

	c->r[h->f_stat] = 1 | (perm ? 1 << 4 : 0) | (write ? 1 << 18 : 0) | (uint32_t)vmid << 20;
	c->r[h->f_lo] = (uint32_t)(va >> 12);
	c->r[h->f_hi] = (uint32_t)(va >> 44);
	if (vmid == 0)
		cez_err(c, "%s: %s at %#llx in the driver's own address space: %s", who, write ? "write" : "read", (unsigned long long)va,
		    perm ? "not allowed" : "no page");
	c->st.vm_faults++;
	if (!c->quiet) {
		c->quiet = 1;
		cez_iv(c, hub == HUB_GFX ? 0x1b : 0x12, 0, 0, vmid, d);	/* UTCL2, VMC (soc15_ih_clientid.h) */
		c->quiet = 0;
	}
}

int
cez_vm(struct cez *c, int hub, int vmid, uint64_t va, void *buf, uint32_t len, int write, const char *who)
{
	const struct hub *h = &cez_hubs[hub];
	uint64_t fb = (uint64_t)(c->r[h->fb_base] & 0xffffff) << 24, top = ((uint64_t)(c->r[h->fb_top] & 0xffffff) << 24) + 0xffffff;
	uint8_t *p = buf;

	va &= 0xffffffffffffull;
	while (len > 0) {
		uint32_t n = 4096 - (va & 4095);
		uint64_t pte, pa;
		struct tlb *t;

		if (n > len)
			n = len;
		if (vmid == 0 && va >= fb && va <= top) {
			if (va < (uint64_t)c->r[h->sys_lo] << 18 || va > ((uint64_t)c->r[h->sys_hi] << 18 | 0x3ffff)) {
				cez_err(c, "%s: %#llx is outside the system aperture", who, (unsigned long long)va);
				return (-1);
			}
			pa = va - fb + c->fb_pa;
			if (pa + n > c->fb_pa + CEZ_VRAM) {
				cez_err(c, "%s: %#llx is beyond the carve-out", who, (unsigned long long)va);
				return (-1);
			}
		} else {
			pte = walk(c, hub, vmid, va);
			t = &c->tlb[(va >> 12 ^ vmid << 7 ^ hub << 11) % TLB];
			if (t->valid && t->vpn == va >> 12 && t->hub == hub && t->vmid == vmid && t->valid == 2) {
				cez_err(c, "%s: VMID %d uses page %#llx, which was given back, without an invalidation before", who, vmid,
				    (unsigned long long)va);
				return (-1);
			}
			if (t->valid && t->vpn == va >> 12 && t->hub == hub && t->vmid == vmid && t->pte != pte)
				cez_err(c, "%s: VMID %d page %#llx: the table was changed from %#llx to %#llx without an invalidation", who, vmid,
				    (unsigned long long)va, (unsigned long long)t->pte, (unsigned long long)pte);
			if (!(pte & PTE_VALID)) {
				vm_fault(c, hub, vmid, va, write, 0, who);
				return (-1);
			}
			if (!(pte & (write ? PTE_WRITE : PTE_READ))) {
				vm_fault(c, hub, vmid, va, write, 1, who);
				return (-1);
			}
			*t = (struct tlb){ va >> 12, pte, (uint8_t)hub, (uint8_t)vmid, 1 };
			pa = (pte & 0x0000fffffffff000ull) + (va & 4095);
			if (!(pte & PTE_SYSTEM)) {
				if (pa < c->fb_pa || pa + n > c->fb_pa + CEZ_VRAM) {
					cez_err(c, "%s: VMID %d page %#llx: %#llx is said to be in the carve-out and is not", who, vmid,
					    (unsigned long long)va, (unsigned long long)pa);
					return (-1);
				}
			} else if (!(pte & PTE_SNOOP))
				cez_err(c, "%s: VMID %d page %#llx: system memory without the snoop bit", who, vmid, (unsigned long long)va);
		}
		if (phys(c, pa, p, n, write) != 0) {
			cez_err(c, "%s: VMID %d page %#llx leads to %#llx, which is not the driver's memory", who, vmid, (unsigned long long)va,
			    (unsigned long long)pa);
			return (-1);
		}
		p += n;
		va += n;
		len -= n;
	}
	return (0);
}

void
cez_flush(struct cez *c, int hub, int vmid)
{
	int i;

	for (i = 0; i < TLB; i++)
		if (c->tlb[i].hub == hub && (vmid < 0 || c->tlb[i].vmid == vmid))
			c->tlb[i].valid = 0;
}

/* A translation of a VMID with nothing to do may stay: amdgpu invalidates it before the next job gets that VMID (amdgpu_ids.c,
 * tlb_seq), and the model watches that it does. One the chip may use this moment is an error. */
void
cez_page_freed(struct cez *c, uint64_t pa)
{
	const struct ring *r;
	int i;

	for (i = 0; i < TLB; i++) {
		struct tlb *t = &c->tlb[i];

		if (t->valid != 1 || !(t->pte & PTE_SYSTEM) || (t->pte & 0x0000fffffffff000ull) != pa)
			continue;
		r = cez_vmid_busy(c, t->vmid);
		if (t->vmid == 0 || r != NULL)
			cez_err(c, "page %#llx was given back while VMID %d still reaches it at %#llx (%s ring, hung %d, waiting %d)",
			    (unsigned long long)pa, t->vmid, (unsigned long long)t->vpn << 12, r ? r->name : "any", r ? r->hung : 0, r ? r->waiting : 0);
		t->valid = 2;
	}
}

/* ---- interrupts (vega10_ih.c) ---- */

static int
ih_mem(struct cez *c, uint64_t a, void *p, uint32_t len)
{
	if ((c->r[OSSSYS_IH_RB_CNTL] >> 28 & 7) == 1) {		/* bus address */
		if (phys(c, a, p, len, 1) == 0)
			return (0);
		cez_err(c, "interrupt ring: %#llx is not the driver's memory", (unsigned long long)a);
		return (-1);
	}
	return (cez_vm(c, HUB_MM, 0, a, p, len, 1, "interrupt ring"));
}

void
cez_iv(struct cez *c, int client, int src, int ringid, int vmid, const uint32_t *data)
{
	uint32_t cntl = c->r[OSSSYS_IH_RB_CNTL], size = 4u << (cntl >> 1 & 31), next, iv[8] = { 0 };
	uint64_t base = (uint64_t)c->r[OSSSYS_IH_RB_BASE] << 8 | (uint64_t)(c->r[OSSSYS_IH_RB_BASE_HI] & 0xff) << 40, now = c->op.now_ns(c->ctx) / 10;

	if (!(cntl & 1))
		return;
	next = (c->ih_wptr + 32) % size;
	if (next == c->r[OSSSYS_IH_RB_RPTR]) {
		cez_err(c, "interrupt ring overflow");
		return;
	}
	iv[0] = client | src << 8 | ringid << 16 | (uint32_t)vmid << 24 | (uint32_t)(client == 0x12) << 31;
	iv[1] = (uint32_t)now;
	iv[2] = (uint32_t)(now >> 32) & 0xffff;
	iv[3] = vmid == 0 ? 0 : c->r[(client == 0x12 ? OSSSYS_IH_VMID_0_LUT_MM : OSSSYS_IH_VMID_0_LUT) + vmid];
	if (data != NULL)
		memcpy(iv + 4, data, 16);
	if (ih_mem(c, base + c->ih_wptr, iv, 32) != 0)
		return;
	c->ih_wptr = next;
	c->r[OSSSYS_IH_RB_WPTR] = next;
	if (cntl & 1 << 8)
		ih_mem(c, (uint64_t)(c->r[OSSSYS_IH_RB_WPTR_ADDR_HI] & 0xffff) << 32 | c->r[OSSSYS_IH_RB_WPTR_ADDR_LO], &next, 4);
	if (cntl & 1 << 17) {
		c->st.irqs++;
		if (!(c->how & CEZ_NO_IRQ)) c->op.irq(c->ctx);
	}
}

static void
ih_rptr(struct cez *c, uint32_t v)
{
	uint32_t size = 4u << (c->r[OSSSYS_IH_RB_CNTL] >> 1 & 31), w = c->ih_wptr, r = c->r[OSSSYS_IH_RB_RPTR];

	if ((v & 31) != 0 || v >= size || (v - r) % size > (w - r) % size)
		cez_err(c, "interrupt ring: entries up to %#x are said to be read, written are %#x to %#x", v, r, w);
	c->r[OSSSYS_IH_RB_RPTR] = v;
	if (v != w && (c->r[OSSSYS_IH_RB_CNTL] & 1 << 17))	/* more came while the driver looked */
		if (!(c->how & CEZ_NO_IRQ)) c->op.irq(c->ctx);
}

/* ---- the power controller (smu_v12_0.c, renoir_ppt.c) ---- */

static void
smu_message(struct cez *c, uint32_t msg, int way)
{
	uint32_t arg = c->r[MP_MP1_SMN_C2PMSG_82], out = arg;

	if (c->st.nsmu < 1024)
		c->st.smu[c->st.nsmu++] = (struct cez_smu_msg){ (uint8_t)msg, (uint8_t)way, arg };
	if (c->r[MP_MP1_SMN_C2PMSG_90] != 0)
		cez_err(c, "SMU message %#x sent before the answer register was cleared", msg);
	if (c->how & CEZ_SMU_DEAD)
		return;
	switch (msg) {
	case 0x02: out = 0x00405800; break;	/* version */
	case 0x03: out = 14; break;		/* SMU12_DRIVER_IF_VERSION */
	case 0x06: c->off[B_GC] = 0; break;
	case 0x0e: c->off[B_SDMA0] = 0; break;
	case 0x0f: c->off[B_SDMA0] = 1; break;
	case 0x1a: c->smu_table[1] = arg; break;	/* table address */
	case 0x1b: c->smu_table[0] = arg; break;
	case 0x1c: {
		static const uint8_t zero[4096];
		uint32_t dpm[2 * 40], i;

		cez_vm(c, HUB_MM, 0, (uint64_t)c->smu_table[1] << 32 | c->smu_table[0], (void *)zero, 256, 1, "SMU table");
		for (i = 0; i < 40; i++) {	/* DpmClocks_t: frequency in MHz, voltage in mV */
			dpm[2 * i] = 400 + 200 * (i & 7);
			dpm[2 * i + 1] = 700;
		}
		if ((arg & 0xffff) == 4)
			cez_vm(c, HUB_MM, 0, (uint64_t)c->smu_table[1] << 32 | c->smu_table[0], dpm, sizeof(dpm), 1, "SMU table");
		break;
	}
	case 0x2a: case 0x2b: case 0x2c: out = 400; break;
	case 0x2d: out = 2000; break;
	case 0x1e: c->st.mode2_resets++; break;	/* GfxDeviceDriverReset */
	}
	c->r[MP_MP1_SMN_C2PMSG_82] = out;
	c->smu_busy = 3;	/* polls until it answers */
}

/* ---- the security processor (psp_v12_0.c, psp_gfx_if.h) ---- */

static void
psp_run(struct cez *c)
{
	uint32_t wptr = c->r[MP_MP0_SMN_C2PMSG_67], f[16], cmd[256], resp[4] = { 0 }, status = 0;
	uint64_t a;

	if (c->how & CEZ_PSP_STUCK)
		return;
	while (c->psp_rptr != wptr) {
		if (cez_vm(c, HUB_MM, 0, c->psp_ring + c->psp_rptr * 4, f, sizeof(f), 0, "PSP ring") != 0)
			return;
		c->psp_rptr = (c->psp_rptr + 16) % (c->psp_size / 4);
		a = (uint64_t)f[1] << 32 | f[0];
		if ((a & 4095) != 0 || cez_vm(c, HUB_MM, 0, a, cmd, sizeof(cmd), 0, "PSP command") != 0) {
			cez_err(c, "PSP: command buffer %#llx", (unsigned long long)a);
			return;
		}
		switch (cmd[2]) {
		case 1: case 4: case 6: {		/* LOAD_TA, LOAD_ASD, LOAD_IP_FW: address, size (and type) */
			uint64_t fw = (uint64_t)cmd[8] << 32 | cmd[7];
			uint32_t n = cmd[9], left, sum = 0, b[1024], i;

			if (cmd[2] == 6 && !c->tmr)
				cez_err(c, "PSP: firmware before SETUP_TMR");
			if ((fw & 4095) != 0 || n == 0)
				cez_err(c, "PSP: image at %#llx, %u bytes", (unsigned long long)fw, n);
			for (left = n; left >= 4096; left -= 4096, fw += 4096)
				if (cez_vm(c, HUB_MM, 0, fw, b, 4096, 0, "PSP image") == 0)
					for (i = 0; i < 1024; i++)
						sum |= b[i];
			if (n >= 4096 && sum == 0)
				cez_err(c, "PSP: image of type %u is all zero", cmd[10]);
			if (cmd[2] == 6 && cmd[10] < 128 && !c->fw[cmd[10]]) {
				c->fw[cmd[10]] = 1;
				c->st.fw_types++;
			}
			resp[1] = 1;	/* session */
			break;
		}
		case 5: c->tmr = 1; break;
		case 7: c->tmr = 0; break;
		case 2: case 3: break;
		default:
			status = 0xffff000a;	/* unknown command: psp_v12's callers expect an error, not silence */
		}
		cmd[216] = status;
		cmd[217] = resp[1];
		cmd[218] = cmd[7];
		cmd[219] = cmd[8];
		cez_vm(c, HUB_MM, 0, a + 864, &cmd[216], 16, 1, "PSP answer");
		cez_vm(c, HUB_MM, 0, (uint64_t)f[4] << 32 | f[3], &f[5], 4, 1, "PSP fence");
	}
}

static void
psp_control(struct cez *c, uint32_t v)
{
	if ((v & 0x80000000) || (c->how & CEZ_PSP_DEAD))
		return;
	switch (v >> 16 & 0x7fff) {
	case 1: case 2:		/* a ring of this kind */
		c->psp_ring = (uint64_t)c->r[MP_MP0_SMN_C2PMSG_70] << 32 | c->r[MP_MP0_SMN_C2PMSG_69];
		c->psp_size = c->r[MP_MP0_SMN_C2PMSG_71];
		c->psp_rptr = 0;
		c->r[MP_MP0_SMN_C2PMSG_67] = 0;
		if ((c->psp_ring & 4095) != 0 || c->psp_size == 0 || c->psp_size % 64 != 0)
			cez_err(c, "PSP ring at %#llx, %u bytes", (unsigned long long)c->psp_ring, c->psp_size);
		break;
	case 3:			/* DESTROY_RINGS */
		c->psp_size = 0;
		break;
	}
	c->r[MP_MP0_SMN_C2PMSG_64] = 0x80000000;
}

/* ---- registers ---- */

/* what has a second copy for each queue or VMID, chosen by GRBM_GFX_CNTL (soc15_grbm_select) */
static uint32_t *
banked(struct cez *c, uint32_t reg)
{
	uint32_t s = c->r[GC_GRBM_GFX_CNTL];

	if (reg >= HQD_FIRST && reg < HQD_LAST)
		return (&c->hq[s >> 2 & 3][s & 3][s >> 8 & 7].hqd[reg - HQD_FIRST]);
	switch (reg) {
	case GC_SH_MEM_BASES: return (&c->sh_mem[s >> 4 & 15][0]);
	case GC_SH_MEM_CONFIG: return (&c->sh_mem[s >> 4 & 15][1]);
	}
	return (NULL);
}

static uint32_t smn_to_reg(uint32_t a);

static int
usable(struct cez *c, uint32_t reg, const char *what)
{
	/* a page at the end of the BAR where the driver put the HDP flush registers (nbio_v7_0_remap_hdp_registers) */
	if (reg != 0 && (reg * 4 == c->r[NBIO_REMAP_HDP_MEM_FLUSH_CNTL] || reg * 4 == c->r[NBIO_REMAP_HDP_REG_FLUSH_CNTL]))
		return (1);
	if (reg >= NREG || !c->blk[reg]) {
		cez_err(c, "%s register %#x: there is none", what, reg);
		return (0);
	}
	if (c->off[c->blk[reg] - 1]) {
		cez_err(c, "%s %s (%#x): block %s has no power", what, cez_reg_name(reg), reg, cez_block_names[c->blk[reg] - 1]);
		return (0);
	}
	return (1);
}

static uint32_t
vram_index(struct cez *c)
{
	return ((c->mm_index & 0x7fffffff) | (c->mm_index_hi & 1) << 31);
}

uint32_t
cez_rreg(struct cez *c, uint32_t reg)
{
	uint32_t *b, r;

	if (!usable(c, reg, "read"))
		return (0xffffffff);
	if ((b = banked(c, reg)) != NULL)
		return (*b);
	switch (reg) {
	case NBIO_MM_DATA:
		if (c->mm_index & 0x80000000) {
			if (vram_index(c) >= CEZ_VRAM) {
				cez_err(c, "MM_DATA: beyond the carve-out");
				return (0xffffffff);
			}
			memcpy(&r, c->vram + vram_index(c), 4);
			return (r);
		}
		return (cez_rreg(c, c->mm_index / 4));
	case NBIO_PCIE_DATA2:
		if (c->pcie_index == 0x03b10024)	/* MP1_FIRMWARE_FLAGS: it runs (smu_v12_0_check_fw_status) */
			return (1);
		r = smn_to_reg(c->pcie_index);
		return (r ? cez_rreg(c, r) : 0);
	case MP_MP1_SMN_C2PMSG_90:
		if (c->smu_busy > 0 && --c->smu_busy == 0)
			c->r[reg] = 1;
		return (c->r[reg]);
	case GC_SQ_IND_DATA:
		return (0);
	case 0x16a26:
	case GC_RLC_GPU_CLOCK_COUNT_LSB: return ((uint32_t)(c->op.now_ns(c->ctx) / 10));
	case 0x16a25:
	case GC_RLC_GPU_CLOCK_COUNT_MSB: return ((uint32_t)(c->op.now_ns(c->ctx) / 10 >> 32));
	}
	return (c->r[reg]);
}

static int
hub_write(struct cez *c, int hub, uint32_t reg, uint32_t v)
{
	const struct hub *h = &cez_hubs[hub];

	if (reg >= h->req && reg < h->req + 18) {
		uint32_t i, ids = v & 0xffff;

		for (i = 0; i < 16; i++)
			if (ids >> i & 1)
				cez_flush(c, hub, (int)i);
		c->r[h->ack + (reg - h->req)] |= ids;
		if (ids == 0)
			cez_err(c, "TLB invalidation for no VMID");
		return (1);
	}
	if (reg == h->l1 && !(v & 1)) {		/* the caches are off, nothing is kept (gfxhub_v1_0_gart_disable) */
		cez_flush(c, hub, -1);
		return (0);
	}
	if (reg >= h->ack && reg < h->ack + 18) {
		cez_err(c, "write to %s, which is read-only", cez_reg_name(reg));
		return (1);
	}
	if (reg >= h->sem && reg < h->sem + 18) {	/* reading 1 takes it; writing 0 gives it back */
		c->r[reg] = 1;
		return (1);
	}
	return (0);
}

static void
smu_or_store(struct cez *c, uint32_t reg, uint32_t v, int way)
{
	if (reg == MP_MP1_SMN_C2PMSG_66) {
		c->r[reg] = v;
		smu_message(c, v & 0xffff, way);
	} else
		cez_wreg(c, reg, v);
}

/* system management network addresses that reach a register of BAR 5 as well: MP0 and MP1 (renoir_ip_offset.h, segment 3) */
static uint32_t
smn_to_reg(uint32_t a)
{
	if (a >= 0x03b10000 && a < 0x03b11000)
		return (0x16000 + (a - 0x03b10000) / 4);
	if (a >= 0x03810000 && a < 0x03811000)
		return (0x16000 + (a - 0x03810000) / 4);
	if (a < CEZ_MMIO)
		return (a / 4);
	return (0);
}

void
cez_wreg(struct cez *c, uint32_t reg, uint32_t v)
{
	uint32_t *b, r;
	uint32_t s = c->r[GC_GRBM_GFX_CNTL];

	if (!usable(c, reg, "write"))
		return;
	if (!c->blk[reg])
		return;
	if (c->blk[reg] == B_DCN + 1) {
		cez_err(c, "write to the display: %s = %#x", cez_reg_name(reg), v);
		return;
	}
	if (reg != NBIO_MM_INDEX && reg != NBIO_MM_INDEX_HI && reg != NBIO_PCIE_INDEX2)
		c->st.writes++;
	if (hub_write(c, HUB_GFX, reg, v) || hub_write(c, HUB_MM, reg, v))
		return;
	if ((b = banked(c, reg)) != NULL) {
		int me = s >> 2 & 3, pipe = s & 3, q = s >> 8 & 7;

		*b = v;
		if (reg == GC_CP_HQD_ACTIVE)
			cez_queue_map(c, me, pipe, q, v & 1);
		if (reg == GC_CP_HQD_DEQUEUE_REQUEST && v != 0)
			cez_queue_reset(c, me, pipe, q);
		return;
	}
	switch (reg) {
	case NBIO_MM_INDEX: c->mm_index = v; return;
	case NBIO_MM_INDEX_HI: c->mm_index_hi = v; return;
	case NBIO_MM_DATA:
		if (!(c->mm_index & 0x80000000))
			smu_or_store(c, c->mm_index / 4, v, 1);
		else if (vram_index(c) < CEZ_VRAM)
			memcpy(c->vram + vram_index(c), &v, 4);
		else
			cez_err(c, "MM_DATA: beyond the carve-out");
		return;
	case NBIO_PCIE_INDEX2: c->pcie_index = v; c->r[reg] = v; return;
	case NBIO_PCIE_DATA2:
		if ((r = smn_to_reg(c->pcie_index)) != 0)
			smu_or_store(c, r, v, 1);
		return;
	case NBIO_GPU_HDP_FLUSH_REQ: c->r[reg] = v; c->r[NBIO_GPU_HDP_FLUSH_DONE] = v; return;
	case MP_MP1_SMN_C2PMSG_66: c->r[reg] = v; smu_message(c, v & 0xffff, 0); return;
	case MP_MP0_SMN_C2PMSG_64: c->r[reg] = v; psp_control(c, v); return;
	case MP_MP0_SMN_C2PMSG_67:
		c->r[reg] = v;
		if (c->psp_size == 0 || v >= c->psp_size / 4 || v % 16 != 0)
			cez_err(c, "PSP: write pointer %#x in a ring of %u bytes", v, c->psp_size);
		else
			psp_run(c);
		return;
	case OSSSYS_IH_RB_RPTR:
		if (c->r[OSSSYS_IH_RB_CNTL] & 1)
			ih_rptr(c, v);
		else
			c->r[reg] = v;
		return;
	case OSSSYS_IH_RB_WPTR: c->r[reg] = v; c->ih_wptr = v; return;
	case GC_RLC_SAFE_MODE: c->r[reg] = v & ~1u; return;	/* the firmware takes the command at once */
	case GC_SQ_CMD:
		if ((v & 7) == 3 && !(c->how & CEZ_SOFT_FAILS))
			cez_kill_vmid(c, v & 1 << 7 ? (int)(v >> 28) : -1);
		return;
	case GC_CP_VMID_RESET: c->r[reg] = v; cez_vmid_reset(c, v & 0xffff); return;
	case GC_GRBM_SOFT_RESET: s = v & ~c->r[reg]; c->r[reg] = v; if (s & (1 | 1 << 16)) cez_grbm_reset(c, s); return;
	}
	c->r[reg] = v;
	if (reg == GC_CP_MEC_CNTL)
		c->op.kick(c->ctx);
	if (c->blk[reg] == B_GC + 1 && (reg == GC_CP_ME_CNTL || (reg >= GC_CP_RB0_BASE && reg <= GC_CP_RB0_CNTL + 0x20) ||
	    reg == GC_CP_RB_DOORBELL_CONTROL || reg == GC_CP_RB0_BASE_HI))
		cez_gfx_setup(c);
	if (c->blk[reg] == B_SDMA0 + 1)
		cez_sdma_setup(c);
}

uint32_t
cez_mmio_read(struct cez *c, uint32_t off)
{
	return (c->how & CEZ_GONE ? ~0u : cez_rreg(c, off / 4));
}

void
cez_mmio_write(struct cez *c, uint32_t off, uint32_t v)
{
	if (!(c->how & CEZ_GONE))
		cez_wreg(c, off / 4, v);
}

void
cez_doorbell(struct cez *c, uint32_t off, uint64_t v, int size)
{
	uint32_t ih = c->r[OSSSYS_IH_DOORBELL_RPTR];

	if (c->how & CEZ_GONE)
		return;
	if (!(c->r[NBIO_RCC_DOORBELL_APER_EN] & 1))
		cez_err(c, "doorbell %#x while the aperture is shut", off);
	if ((ih & 1 << 28) && (ih & 0x3ffffff) * 4 == off) {
		ih_rptr(c, (uint32_t)v);
		return;
	}
	if (size != 8)
		cez_err(c, "doorbell %#x: %d bytes, the queues take 8", off, size);
	cez_ring_doorbell(c, off, v);
}

void cez_break(struct cez *c, unsigned int how) { c->how = how; }
const struct cez_stats *cez_stats(struct cez *c) { return (&c->st); }

/* ---- what the BIOS leaves ---- */

/* the block table (discovery.h): amdgpu_discovery.c reads it from the last 64 KiB of the carve-out */
static void
discovery(struct cez *c)
{
	/* hardware id, version, revision, bases: as Linux shows them for a real Cezanne (Ryzen 9 5900HX, sysfs ip_discovery) */
	static const struct { uint16_t hw; uint8_t ver[3], nbase; uint32_t base[6]; } ip[] = {
		{ 11, { 9, 3, 0 }, 3, { 0x2000, 0xa000, 0x2402c00 } },		/* GC */
		{ 34, { 1, 5, 0 }, 2, { 0x1a000, 0x2408800 } },			/* MMHUB */
		{ 35, { 1, 5, 0 }, 2, { 0xc20, 0x2408c00 } },			/* ATHUB */
		{ 40, { 4, 3, 0 }, 2, { 0x10a0, 0x240a000 } },			/* OSSSYS */
		{ 41, { 4, 1, 2 }, 2, { 0xf20, 0x240a400 } },			/* HDP */
		{ 42, { 4, 1, 2 }, 2, { 0x1260, 0x240a800 } },			/* SDMA0 */
		{ 46, { 3, 5, 2 }, 2, { 0x7000, 0x240b800 } },			/* DF */
		{ 108, { 2, 5, 0 }, 6, { 0, 0x14, 0xd20, 0x10400, 0x241b000, 0x4040000 } },	/* NBIF */
		{ 255, { 12, 0, 1 }, 5, { 0x16000, 0x243fc00, 0xdc0000, 0xe00000, 0xe40000 } },	/* MP0 */
		{ 1, { 12, 0, 1 }, 5, { 0x16000, 0x243fc00, 0xdc0000, 0xe00000, 0xe40000 } },	/* MP1 */
		{ 3, { 10, 1, 1 }, 2, { 0x16600, 0x2400c00 } },			/* THM */
		{ 4, { 10, 0, 2 }, 4, { 0x16800, 0x16a00, 0x2401000, 0x440000 } },	/* SMUIO */
		{ 150, { 7, 6, 0 }, 2, { 0x14000, 0x2425800 } },		/* UMC */
		{ 271, { 2, 1, 0 }, 5, { 0x12, 0xc0, 0x34c0, 0x9000, 0x2403c00 } },	/* DMU: the display */
		{ 12, { 2, 2, 0 }, 3, { 0x7800, 0x7e00, 0x2403000 } },		/* VCN */
	};
	uint8_t *t = c->vram + CEZ_VRAM - (64 << 10), *p, *h, *g;
	unsigned int i, k, n = sizeof(ip) / sizeof(ip[0]);
	uint16_t sum;
	static const uint32_t gc[19] = { 1, 4, 4, 2, 0, 256, 32, 32, 1792, 1024, 1, 64, 10, 32, 128, 1, 1, 1, 0 };	/* gc_info_v1_0 */

#define P16(q, v) do { uint16_t x_ = (uint16_t)(v); memcpy(q, &x_, 2); } while (0)
#define P32(q, v) do { uint32_t x_ = (uint32_t)(v); memcpy(q, &x_, 4); } while (0)
	memset(t, 0, 10 << 10);
	P32(t, 0x28211407);
	P16(t + 4, 1);
	h = t + 64;			/* the header and its six tables end before */
	P32(h, 0x53445049);		/* "IPDS" */
	P16(h + 4, 1);
	P16(h + 12, 1);			/* one die */
	P16(h + 14, 0);
	P16(h + 16, h + 80 - t);
	p = h + 80;
	P16(p, 0);
	P16(p + 2, n);
	p += 4;
	for (i = 0; i < n; i++) {
		P16(p, ip[i].hw);
		p[2] = 0;
		p[3] = ip[i].nbase;
		memcpy(p + 4, ip[i].ver, 3);
		p[7] = 0;
		for (k = 0; k < ip[i].nbase; k++)
			P32(p + 8 + 4 * k, ip[i].base[k]);
		p += 8 + 4 * ip[i].nbase;
	}
	P16(h + 6, p - h);
	for (sum = 0, i = 0; i < p - h; i++)
		sum += h[i];
	P16(t + 12, h - t);
	P16(t + 14, sum);
	P16(t + 16, p - h);
	g = p;
	P32(g, 0x4347);			/* "GC" */
	P16(g + 4, 1);
	P32(g + 8, 12 + sizeof(gc));
	memcpy(g + 12, gc, sizeof(gc));
	for (sum = 0, i = 0; i < 12 + sizeof(gc); i++)
		sum += g[i];
	P16(t + 20, g - t);
	P16(t + 22, sum);
	P16(t + 24, 12 + sizeof(gc));
	p = g + 12 + sizeof(gc);
	P16(t + 10, p - t);
	for (sum = 0, i = 10; i < p - t; i++)
		sum += t[i];
	P16(t + 8, sum);
}

static void
power_on(struct cez *c)
{
	const uint64_t fb_pa = c->fb_pa;
	unsigned int i;

	for (i = 0; i < sizeof(cez_regdefs) / sizeof(cez_regdefs[0]); i++)
		c->blk[cez_regdefs[i].reg] = cez_regdefs[i].block + 1;
	c->blk[0x16a25] = c->blk[0x16a26] = B_SMUIO + 1;	/* GOLDEN_TSC_COUNT_*_Renoir: named in gfx_v9_0.c only */
	c->blk[0x161b9] = c->blk[0x161ba] = B_MP + 1;	/* MP0_MISC_CGTT_CTRL0, _LIGHT_SLEEP_CTRL: named in soc15.c only */
	c->off[B_SDMA0] = 1;
	c->r[NBIO_RCC_CONFIG_MEMSIZE] = CEZ_VRAM >> 20;
	c->r[NBIO_BIOS_SCRATCH_7] = 1 << 9;		/* the BIOS has set the chip up */
	c->r[MP_MP0_SMN_C2PMSG_33] = 0x80000000;	/* the BIOS has finished */
	c->r[MP_MP0_SMN_C2PMSG_35] = 0x80000000;
	c->r[MP_MP0_SMN_C2PMSG_58] = 0x00110034;
	c->r[MP_MP0_SMN_C2PMSG_81] = 0x1234;		/* the secure system runs */
	for (i = 0; i < 2; i++) {
		c->r[cez_hubs[i].fb_base] = 0xf400;
		c->r[cez_hubs[i].fb_top] = 0xf400 + (CEZ_VRAM >> 24) - 1;
		c->r[cez_hubs[i].fb_off] = (uint32_t)(fb_pa >> 24);
	}
	c->r[GC_GB_ADDR_CONFIG] = 0x24000042;
	for (i = 0; i < 18; i++)
		c->r[cez_hubs[0].sem + i] = c->r[cez_hubs[1].sem + i] = 1;
	/* the firmware's picture: pipe 0 shows 1920x1080 from the start of the carve-out, the others are blank */
	c->r[DCN_OTG0_OTG_CONTROL] = 1;
	c->r[DCN_HUBP1_DCHUBP_CNTL] = c->r[DCN_HUBP2_DCHUBP_CNTL] = c->r[DCN_HUBP3_DCHUBP_CNTL] = 1;
	c->r[DCN_HUBP0_DCSURF_SURFACE_CONFIG] = 8;
	c->r[DCN_HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION] = 1080 << 16 | 1920;
	c->r[DCN_HUBPREQ0_DCSURF_SURFACE_PITCH] = 1919;
	c->r[DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH] = 0xf4;
	discovery(c);
}

struct cez *
cez_new(const struct cez_ops *ops, void *ctx, uint8_t *vram, uint64_t fb_pa)
{
	struct cez *c = calloc(1, sizeof(*c));

	c->op = *ops;
	c->ctx = ctx;
	c->vram = vram;
	c->fb_pa = fb_pa;
	power_on(c);
	return (c);
}

void
cez_power_lost(struct cez *c)
{
	struct cez *n = cez_new(&c->op, c->ctx, c->vram, c->fb_pa);

	n->st = c->st;
	n->how = c->how;
	if (c->how & CEZ_NO_POST)
		n->r[NBIO_BIOS_SCRATCH_7] = 0;
	*c = *n;
	free(n);
}
