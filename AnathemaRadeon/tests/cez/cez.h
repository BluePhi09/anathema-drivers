/* SPDX-License-Identifier: MIT */
/* A pretend Cezanne (Ryzen 5000 APU, 1002:1638): what AMD's driver needs to see of the chip, and nothing it would forgive that the
 * chip would not. No AMD code in it; facts are read from the MIT-licensed amdgpu files named beside them. One thread at a time: the
 * user of the model holds a lock around every call. The same file serves the host test (cez_host.c) and the QEMU device. */
#ifndef CEZ_H
#define CEZ_H
#include <stdint.h>
#include <stddef.h>

struct cez;

struct cez_ops {
	/* memory of the machine, by the address the chip puts on the bus; -1: nothing there the chip may touch */
	int (*dma)(void *ctx, uint64_t pa, void *buf, unsigned int len, int write);
	void (*irq)(void *ctx);				/* the message-signalled interrupt */
	void (*error)(void *ctx, const char *text);	/* the driver did what the chip would not accept */
	void (*kick)(void *ctx);			/* a ring may have work: call cez_run soon */
	uint64_t (*now_ns)(void *ctx);
};

enum { CEZ_VRAM = 512 << 20, CEZ_BAR0 = 256 << 20, CEZ_DOORBELL = 2 << 20, CEZ_MMIO = 512 << 10 };

/* faults to act out, for the tests */
enum {
	CEZ_SOFT_FAILS = 1,	/* killing a shader's waves (SQ_CMD) does not help */
	CEZ_RING_FAILS = 2,	/* nor does resetting its queue */
	CEZ_SMU_DEAD = 4,	/* the power controller never answers */
	CEZ_BLOCK_FAILS = 8,	/* the graphics block's own reset (GRBM_SOFT_RESET) changes nothing */
	CEZ_GONE = 16,		/* the chip answers nothing: every read is all ones */
	CEZ_DEAF = 32,		/* no ring starts work any more */
	CEZ_PSP_DEAD = 128,	/* the security processor answers nothing */
	CEZ_PSP_STUCK = 256,	/* it sets up its ring, but takes no command from it: no firmware is loaded */
	CEZ_NO_POST = 512,	/* the PC's firmware has not set the chip up: cez_power_lost with it */
	CEZ_NO_IRQ = 64,	/* the interrupt doesn't arrive, though the chip notes it in memory */
};

/* vram: CEZ_VRAM bytes the chip and the BARs share; fb_pa: where the processor sees that memory (the carve-out) */
struct cez *cez_new(const struct cez_ops *ops, void *ctx, uint8_t *vram, uint64_t fb_pa);
uint32_t cez_mmio_read(struct cez *c, uint32_t off);
void cez_mmio_write(struct cez *c, uint32_t off, uint32_t v);
void cez_doorbell(struct cez *c, uint32_t off, uint64_t v, int size);
/* runs the rings a little; 1: more to do at once, 2: something waits (call again after a moment), 0: idle */
int cez_run(struct cez *c);
/* the machine took this page back: an error if the chip still has a translation to it */
void cez_page_freed(struct cez *c, uint64_t pa);
void cez_break(struct cez *c, unsigned int how);
/* the PC slept and the chip had no power: as after the PC's start, with the firmware's part done again. Its memory (the carve-out) stays */
void cez_power_lost(struct cez *c);

struct cez_smu_msg { uint8_t msg, way; uint32_t arg; };	/* way 0: the register itself, 1: through an index/data pair */
struct cez_stats {
	unsigned int errors, vm_faults, priv_faults, irqs, waves_killed, queue_resets, gfx_resets, mode2_resets, writes;
	unsigned int ibs[16];	/* by VMID */
	unsigned int nsmu;
	struct cez_smu_msg smu[1024];
	unsigned int fw_types;	/* images the PSP took */
	int hung;		/* rings standing in an endless shader now */
};
const struct cez_stats *cez_stats(struct cez *c);
void cez_dump(struct cez *c, void (*print)(const char *));	/* the rings' state */
#endif
