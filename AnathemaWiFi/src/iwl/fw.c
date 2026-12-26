#include "fw.h"

#define FW_MAGIC 0x0a4c5749u  /* "IWL\n" */
#define HDR_LEN 88            /* zero, magic, name[64], ver, build, 8 unused */

enum {
	TLV_SEC_RT = 19,
	TLV_PHY_SKU = 23,
	TLV_SECURE_SEC_RT = 24,
	TLV_NUM_OF_CPU = 27,
	TLV_API_CHANGES = 29,
	TLV_ENABLED_CAPA = 30,
	TLV_N_SCAN_CHANNELS = 31,
	TLV_FW_VERSION = 36,
	TLV_CMD_VERSIONS = 48,
	TLV_IML = 52,
};

static uint32_t le32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int iwl_fw_parse(const void *buf, size_t len, struct iwl_fw *fw)
{
	const uint8_t *p = buf, *end = p + len;
	unsigned part = 0;

	for (size_t i = 0; i < sizeof(*fw); i++)
		((uint8_t *)fw)[i] = 0;
	if (len < HDR_LEN)
		return IWL_FW_SHORT;
	if (le32(p) != 0 || le32(p + 4) != FW_MAGIC)
		return IWL_FW_MAGIC;
	for (int i = 0; i < 64; i++)
		fw->name[i] = (char)p[8 + i];
	fw->ver = le32(p + 72);
	fw->build = le32(p + 76);
	p += HDR_LEN;

	while (end - p >= 8) {
		uint32_t type = le32(p), n = le32(p + 4);
		const uint8_t *d = p + 8;

		if (n > (size_t)(end - d))
			return IWL_FW_TLV;
		fw->n_tlv++;
		switch (type) {
		case TLV_SEC_RT:
		case TLV_SECURE_SEC_RT:
			if (n < 4)
				return IWL_FW_TLV;
			if (le32(d) == IWL_SEP_CPU1_CPU2) {
				part = 1;
			} else if (le32(d) == IWL_SEP_PAGING) {
				part = 2;
			} else {
				if (fw->n_rt == IWL_FW_MAX_SECTIONS ||
				    (part == 0 ? fw->n_lmac : part == 1 ? fw->n_umac : fw->n_paging) == IWL_FW_MAX_PART)
					return IWL_FW_SECTIONS;
				fw->rt[fw->n_rt].addr = le32(d);
				fw->rt[fw->n_rt].data = d + 4;
				fw->rt[fw->n_rt].len = n - 4;
				fw->n_rt++;
				if (part == 0) fw->n_lmac++;
				else if (part == 1) fw->n_umac++;
				else fw->n_paging++;
			}
			break;
		case TLV_API_CHANGES:
		case TLV_ENABLED_CAPA:
			if (n == 8 && le32(d) < 8)
				(type == TLV_API_CHANGES ? fw->api : fw->capa)[le32(d)] = le32(d + 4);
			break;
		case TLV_FW_VERSION:
			if (n >= 12) {
				fw->major = le32(d);
				fw->minor = le32(d + 4);
				fw->local = le32(d + 8);
			}
			break;
		case TLV_CMD_VERSIONS:
			fw->cmd_ver = d;
			fw->cmd_ver_len = n;
			break;
		case TLV_IML:
			fw->iml = d;
			fw->iml_len = n;
			break;
		case TLV_NUM_OF_CPU:
			if (n >= 4) fw->num_cpu = le32(d);
			break;
		case TLV_PHY_SKU:
			if (n >= 4) fw->phy_sku = le32(d);
			break;
		case TLV_N_SCAN_CHANNELS:
			if (n >= 4) fw->n_scan_channels = le32(d);
			break;
		}
		/* TLVs are padded to 4 bytes; the last one may omit the padding */
		uint64_t step = 8 + (((uint64_t)n + 3) & ~3ull);
		if (step > (uint64_t)(end - p))
			break;
		p += step;
	}
	return IWL_FW_OK;
}

uint8_t iwl_fw_cmd_version(const struct iwl_fw *fw, uint8_t group, uint8_t cmd, uint8_t def)
{
	for (uint32_t i = 0; i + 4 <= fw->cmd_ver_len; i += 4)
		if (fw->cmd_ver[i] == cmd && fw->cmd_ver[i + 1] == group && fw->cmd_ver[i + 2] != 99)
			return fw->cmd_ver[i + 2];
	return def;
}

uint8_t iwl_fw_notif_version(const struct iwl_fw *fw, uint8_t group, uint8_t cmd, uint8_t def)
{
	for (uint32_t i = 0; i + 4 <= fw->cmd_ver_len; i += 4)
		if (fw->cmd_ver[i] == cmd && fw->cmd_ver[i + 1] == group && fw->cmd_ver[i + 3] != 99)
			return fw->cmd_ver[i + 3];
	return def;
}
