/*	$OpenBSD: if_re_pci.c,v 1.59 2024/08/31 16:23:09 deraadt Exp $	*/

/*
 * Copyright (c) 2005 Peter Valchev <pvalchev@openbsd.org>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * PCI front-end for the Realtek 8169
 *
 * AnathemaRE: the chip-facing part of OpenBSD's re_pci_attach() at the
 * revision above. Mapping the BAR, choosing MSI and attaching the interrupt
 * are IOPCIDevice's work in AnathemaRE.cpp; it calls this afterwards.
 * OpenBSD also writes RL_PME_EN into config space for wake-on-LAN, which the
 * macOS side does not offer, so that write is left out.
 */

#include <IOKit/IOLib.h>
#include "re_var.h"

#define PCI_PCIE_LCSR		0x10		/* link control (low half of LCSR) */
#define PCI_PCIE_LCSR_ASPM_L0S	0x0001
#define PCI_PCIE_LCSR_ASPM_L1	0x0002
#define PCI_PCIE_LCSR_ECPM	0x0100

void
re_pci_setup(struct rl_softc *sc, int msi, int pcie_offset,
    uint16_t (*cfg_read16)(void *, int), void (*cfg_write16)(void *, int, uint16_t), void *cfg_ctx)
{
	uint16_t	reg;

	if (msi)
		sc->rl_flags |= RL_FLAG_MSI;

	/*
	 * PCI Express check.
	 */
	if (pcie_offset) {
		/* Disable PCIe ASPM and ECPM. */
		reg = cfg_read16(cfg_ctx, pcie_offset + PCI_PCIE_LCSR);
		reg &= ~(PCI_PCIE_LCSR_ASPM_L0S | PCI_PCIE_LCSR_ASPM_L1 |
		    PCI_PCIE_LCSR_ECPM);
		cfg_write16(cfg_ctx, pcie_offset + PCI_PCIE_LCSR, reg);
		sc->rl_flags |= RL_FLAG_PCIE;
	}

	if (sc->sc_product != RT_DEVICEID_8139) {
		u_int8_t	cfg;

		CSR_WRITE_1(sc, RL_EECMD, RL_EE_MODE);
		cfg = CSR_READ_1(sc, RL_CFG2);
		if (sc->rl_flags & RL_FLAG_MSI) {
			cfg |= RL_CFG2_MSI;
			CSR_WRITE_1(sc, RL_CFG2, cfg);
		} else {
			if ((cfg & RL_CFG2_MSI) != 0) {
				cfg &= ~RL_CFG2_MSI;
				CSR_WRITE_1(sc, RL_CFG2, cfg);
			}
		}
		CSR_WRITE_1(sc, RL_EECMD, RL_EEMODE_OFF);
	}
}
