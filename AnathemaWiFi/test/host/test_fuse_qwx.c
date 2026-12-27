/*
 * if_qwx_pci.c's reset at power-up and the register of the fuse power: the voltage for blowing fuses goes off, and an answer
 * that cannot be right is never written back but fails the power-up, after the card's own reset.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/queue.h>
#define PAGE_SIZE 4096
#include "../../src/qwx/if_qwx_pci.c"
#undef printf
#undef free
#undef malloc

static int bad, reads, writes;
static uint32_t ans[2], wrote;
void qwx_os_printf(const char *f, ...) { }
void qwx_os_delay(uint32_t us) { }
static uint32_t rd(struct qwx_softc *sc, uint32_t r) { return r == WLAON_QFPROM_PWR_CTRL_REG ? ans[reads++ & 1] : 0; }
static void wr(struct qwx_softc *sc, uint32_t r, uint32_t v)
{
	if (r == WLAON_QFPROM_PWR_CTRL_REG) { writes++; wrote = v; }
}
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)

int main(void)
{
	static const struct { uint32_t a, b; int writes; uint32_t v; bool fails; } t[] = {
		{ 0x00000004, 0x00000004, 1, 0x00000000, false },	/* on: off, the rest as it was */
		{ 0x12340077, 0x12340077, 1, 0x12340073, false },
		{ 0x12340073, 0x12340073, 0, 0, false },		/* off already */
		{ 0x00000000, 0x00000000, 0, 0, false },
		{ 0xffffffff, 0xffffffff, 0, 0, true },			/* the card does not answer */
		{ 0xffffffff, 0x00000004, 0, 0, true },
		{ 0x00000004, 0xffffffff, 0, 0, true },
		{ 0x00000000, 0x00000004, 0, 0, true },
		{ 0xdead0004, 0x00000004, 0, 0, true },			/* one odd answer */
	};
	struct qwx_pci_softc *psc = calloc(1, sizeof *psc);
	struct qwx_softc *sc = (struct qwx_softc *)psc;
	struct qwx_pci_ops ops = { .window_read32 = rd, .window_write32 = wr };
	psc->sc_regs = calloc(1, ATH11K_PCI_WINDOW_START);
	psc->sc_mapsize = ATH11K_PCI_WINDOW_START;	/* (outside of it nothing is read or written) */
	psc->sc_pci_ops = &ops;
	volatile uint32_t *window = (volatile uint32_t *)(psc->sc_regs + ATH11K_PCI_WINDOW_REG_ADDRESS);
	for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
		reads = writes = 0; *window = 0; ans[0] = t[i].a; ans[1] = t[i].b;
		int e = qwx_pci_sw_reset(sc, true);
		T(!!e == t[i].fails, "0x%x, 0x%x: the reset says %d", t[i].a, t[i].b, e);
		T(writes == t[i].writes && (!writes || wrote == t[i].v), "0x%x, 0x%x: written %d times, 0x%x", t[i].a, t[i].b, writes, wrote);
		T(*window, "0x%x, 0x%x: the card's own reset is left out", t[i].a, t[i].b);	/* (the last thing it does) */
		if (t[i].fails) {	/* and nothing more is done with the card (what comes next is not linked in here) */
			reads = 0;
			T(qwx_pci_power_up(sc) == EIO && !writes, "0x%x, 0x%x: the power-up goes on", t[i].a, t[i].b);
		}
	}
	reads = writes = 0; ans[0] = ans[1] = 4;
	T(!qwx_pci_sw_reset(sc, false) && !reads && !writes, "powering down touches the fuse power");
	if (!bad) puts("test_fuse_qwx: ok");
	return bad != 0;
}
