/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (C) 2020-2025 Intel Corporation
 *
 * Anathema: the iwlwifi PNVM file reader (pnvm.c, after Linux 7.3.8 iwlwifi fw/pnvm.c, GPL-2.0 OR BSD-3-Clause used
 * under BSD-3-Clause; terms in ../iwl_api.h). Plain C: the kext and the host test build the same file.
 */
#ifndef ANX_IWL_PNVM_H
#define ANX_IWL_PNVM_H
#include <stdint.h>
#include <stddef.h>

#define IWL_PNVM_MAX_SEGS               64      /* IPC_DRAM_MAP_ENTRY_NUM_MAX */
struct iwl_pnvm_seg { const uint8_t *data; uint32_t len; };
struct iwl_pnvm {
	struct iwl_pnvm_seg seg[IWL_PNVM_MAX_SEGS];
	unsigned n;
	uint32_t total;
	uint32_t version;
};
enum { IWL_PNVM_OK = 0, IWL_PNVM_NONE = -1, IWL_PNVM_BAD = -2 };
#ifdef __cplusplus
extern "C"
#endif
/* the section for this card: its SKU id (from ALIVE) and MAC and RF types; NONE when the file has no such section */
int iwl_pnvm_find(const void *file, size_t len, const uint32_t sku[3], uint16_t mac_type, uint16_t rf_type,
    struct iwl_pnvm *out);

#endif
