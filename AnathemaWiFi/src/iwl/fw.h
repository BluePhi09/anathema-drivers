/* Reader for Intel's iwlwifi .ucode container (the "TLV" format). Plain C, no allocation,
 * so the kext and the host test build the same file. */
#ifndef ANATHEMA_IWL_FW_H
#define ANATHEMA_IWL_FW_H
#include <stdint.h>
#include <stddef.h>

#define IWL_FW_MAX_SECTIONS 80      /* all three parts together: the BE200's and BE201's files have 69 and 71 */
#define IWL_FW_MAX_PART     64      /* one part: the entries each list of the context info has (IWL_MAX_DRAM_ENTRY) */

/* a section whose load address is one of these is a marker, not code */
#define IWL_SEP_CPU1_CPU2 0xffffccccu
#define IWL_SEP_PAGING    0xaaaabbbbu

struct iwl_fw_section {
	uint32_t addr;        /* device address */
	const uint8_t *data;  /* points into the file buffer */
	uint32_t len;
};

struct iwl_fw {
	char name[65];
	uint32_t ver, build;
	uint32_t major, minor, local;
	uint32_t num_cpu, phy_sku, n_scan_channels;
	uint32_t capa[8], api[8];                  /* 256-bit capability and API bitmaps */
	struct iwl_fw_section rt[IWL_FW_MAX_SECTIONS]; /* runtime image, in file order */
	unsigned n_rt;
	unsigned n_lmac, n_umac, n_paging;         /* split of rt at the two separators */
	unsigned n_tlv;
	const uint8_t *cmd_ver;                    /* TLV 48: 4-byte entries (cmd, group, command and notification version) */
	uint32_t cmd_ver_len;
	const uint8_t *iml;                        /* the image loader (AX210 generation; NULL elsewhere) */
	uint32_t iml_len;
};

enum iwl_fw_error {
	IWL_FW_OK = 0,
	IWL_FW_SHORT = -1,
	IWL_FW_MAGIC = -2,
	IWL_FW_TLV = -3,
	IWL_FW_SECTIONS = -4,
};

#ifdef __cplusplus
extern "C"
#endif
int iwl_fw_parse(const void *buf, size_t len, struct iwl_fw *fw);
#ifdef __cplusplus
extern "C"
#endif
/* the version of a command the firmware takes (its TLV 48), or def when it does not say */
uint8_t iwl_fw_cmd_version(const struct iwl_fw *fw, uint8_t group, uint8_t cmd, uint8_t def);
#ifdef __cplusplus
extern "C"
#endif
/* the same for the answer or notification with this id */
uint8_t iwl_fw_notif_version(const struct iwl_fw *fw, uint8_t group, uint8_t cmd, uint8_t def);

/* the firmware files embedded at build time (fw_blob.py writes the table; never committed) */
struct anx_iwl_fw_image {
	const char *name;             /* e.g. "iwlwifi-QuZ-a0-hr-b0-77.ucode" */
	const unsigned char *data;
	unsigned int len;
};
#ifdef __cplusplus
extern "C" {
#endif
extern const struct anx_iwl_fw_image anx_iwl_fw_images[];
extern const unsigned int anx_iwl_fw_count;
#ifdef __cplusplus
}
#endif

#endif
