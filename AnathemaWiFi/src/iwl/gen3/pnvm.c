/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (C) 2020-2025 Intel Corporation
 *
 * Anathema: finds a card's section in an iwlwifi .pnvm file (the platform NVM of the AX210 generation: regulatory and
 * calibration data per SKU), after Linux 7.3.8 drivers/net/wireless/intel/iwlwifi/fw/pnvm.c
 * (GPL-2.0 OR BSD-3-Clause, used under BSD-3-Clause; terms in ../iwl_api.h): iwl_pnvm_parse() and
 * iwl_pnvm_handle_section(). Plain C, no allocation: the kext and the host test build the same file.
 */
#include <stddef.h>
#include <stdint.h>
#include "pnvm.h"

enum { TLV_SEC_RT = 19, TLV_HW_TYPE = 58, TLV_PNVM_VERSION = 62, TLV_PNVM_SKU = 64 };
#define PNVM_SEPARATOR 0xddddeeeeu      /* a deprecated marker in place of a section's offset word */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* one section, from just after its SKU TLV up to the next one: IWL_PNVM_OK when it is for this MAC and radio */
static int pnvm_section(const uint8_t *p, size_t len, uint16_t mac_type, uint16_t rf_type, struct iwl_pnvm *out)
{
	int hw_match = 0;

	out->n = 0;
	out->total = 0;
	out->version = 0;
	while (len >= 8) {
		uint32_t type = rd32(p), n = rd32(p + 4);
		const uint8_t *d = p + 8;

		if (n > len - 8)
			return IWL_PNVM_BAD;
		if (type == TLV_PNVM_SKU)
			break;                  /* the next section */
		if (type == TLV_PNVM_VERSION && n >= 4) {
			out->version = rd32(d);
		} else if (type == TLV_HW_TYPE && n >= 4) {
			if (rd16(d) == mac_type && rd16(d + 2) == rf_type)
				hw_match = 1;
		} else if (type == TLV_SEC_RT && n >= 4 && rd32(d) != PNVM_SEPARATOR) {
			if (out->n == IWL_PNVM_MAX_SEGS)
				return IWL_PNVM_BAD;
			out->seg[out->n].data = d + 4;      /* after the offset word */
			out->seg[out->n].len = n - 4;
			out->total += n - 4;
			out->n++;
		}
		size_t step = 8 + (((size_t)n + 3) & ~(size_t)3);
		if (step > len)
			break;                  /* the last TLV may lack its padding */
		p += step;
		len -= step;
	}
	return hw_match && out->n ? IWL_PNVM_OK : IWL_PNVM_NONE;
}

int iwl_pnvm_find(const void *file, size_t len, const uint32_t sku[3], uint16_t mac_type, uint16_t rf_type,
    struct iwl_pnvm *out)
{
	const uint8_t *p = file;

	if (!file || !out)
		return IWL_PNVM_BAD;
	while (len >= 8) {
		uint32_t type = rd32(p), n = rd32(p + 4);
		size_t step = 8 + (((size_t)n + 3) & ~(size_t)3);

		if (n > len - 8)
			return IWL_PNVM_BAD;
		if (type == TLV_PNVM_SKU && n >= 12 && rd32(p + 8) == sku[0] && rd32(p + 12) == sku[1] &&
		    rd32(p + 16) == sku[2] && step <= len) {
			int r = pnvm_section(p + step, len - step, mac_type, rf_type, out);
			if (r != IWL_PNVM_NONE)
				return r;       /* found, or broken; a section of another radio: look on */
		}
		if (step > len)
			break;
		p += step;
		len -= step;
	}
	return IWL_PNVM_NONE;
}
