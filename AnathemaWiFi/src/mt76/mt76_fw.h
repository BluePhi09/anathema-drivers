/* SPDX-License-Identifier: ISC */
/*
 * Reader for MediaTek's connac2 firmware files: the ROM patch (WIFI_*_patch_mcu_*_hdr.bin) and the RAM code
 * (WIFI_RAM_CODE_*.bin). Plain C, no allocation, so the kext and the host test build the same file.
 * See mt76_fw.c for origin and licence.
 */
#ifndef ANX_MT76_FW_H
#define ANX_MT76_FW_H
#include <stddef.h>
#include <stdint.h>

#define MT76_FW_MAX_CHUNKS 16

struct mt76_fw_chunk {
	uint32_t addr, len;
	uint32_t mode;             /* DL_MODE_*: what the download request says */
	int patch_start;           /* announce with PATCH_START_REQ, not TARGET_ADDRESS_LEN_REQ */
	const uint8_t *data;       /* points into the file buffer */
};
struct mt76_fw_image {
	char version[24];
	char build[17];
	unsigned n;
	struct mt76_fw_chunk c[MT76_FW_MAX_CHUNKS];
	uint32_t start_addr;       /* RAM code: FW_START_REQ's address when OVERRIDE */
	uint32_t start_option;
	const uint8_t *clc;        /* RAM code: the country records, not downloaded (NULL: none) */
	uint32_t clc_len;
};
enum { MT76_FW_OK = 0, MT76_FW_SHORT = -1, MT76_FW_FORMAT = -2, MT76_FW_RANGE = -3, MT76_FW_CHUNKS = -4 };

#ifdef __cplusplus
extern "C" {
#endif
int mt76_fw_parse_patch(const uint8_t *d, size_t len, struct mt76_fw_image *img);
int mt76_fw_parse_ram(const uint8_t *d, size_t len, struct mt76_fw_image *img);
#ifdef __cplusplus
}
#endif
#endif
