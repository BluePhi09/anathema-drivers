/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (C) 2005-2014, 2018-2026 Intel Corporation
 * Copyright (C) 2015-2017 Intel Deutschland GmbH
 *
 * Anathema: the device table and firmware naming; sources and licence in iwl_devices.h.
 */
#include <stdbool.h>
#include "iwl_devices.h"

/* pcie/drv.c's PCI table with the per-id configuration of cfg/22000.c (iwl_qu_mac_cfg, iwl_qu_medium_latency_mac_cfg,
 * iwl_qu_long_latency_mac_cfg, iwl_ax200_mac_cfg). The Qu ids are the chipset's CNVi (Comet Lake 02f0/06f0, Ice Lake
 * 34f0, 3df0, Jasper Lake 4df0, Tiger Lake 43f0/a0f0); which radio sits behind it comes from CSR_HW_RF_ID. */
static const struct iwl_pci_dev iwl_pci_devs[] = {
	/* device  gen       integ ltr_delay              lowlat bisr api  xtal */
	{ 0x2723, IWL_GEN2, 0, IWL_LTR_DELAY_NONE,   0, 1, 77, 0, 0 },       /* AX200 */
	{ 0x02f0, IWL_GEN2, 1, IWL_LTR_DELAY_200US,  0, 0, 77, 500, 0 },
	{ 0x06f0, IWL_GEN2, 1, IWL_LTR_DELAY_200US,  0, 0, 77, 500, 0 },
	{ 0x34f0, IWL_GEN2, 1, IWL_LTR_DELAY_1820US, 0, 0, 77, 1820, 0 },
	{ 0x3df0, IWL_GEN2, 1, IWL_LTR_DELAY_1820US, 0, 0, 77, 1820, 0 },
	{ 0x4df0, IWL_GEN2, 1, IWL_LTR_DELAY_1820US, 0, 0, 77, 1820, 0 },
	{ 0x43f0, IWL_GEN2, 1, IWL_LTR_DELAY_2500US, 1, 0, 77, 12000, 0 },
	{ 0xa0f0, IWL_GEN2, 1, IWL_LTR_DELAY_2500US, 1, 0, 77, 12000, 0 },
	/* the AX210 generation (cfg/ax210.c: iwl_ty_mac_cfg, iwl_so_mac_cfg, iwl_so_long_latency_mac_cfg and
	 * iwl_so_long_latency_imr_mac_cfg, iwl_ma_mac_cfg). 2725 is the discrete AX210 (Ty); the others are the CNVi
	 * of 12th to 14th generation Core (So) and Meteor Lake (Ma): AX211 with the GF radio, AX201/AX203/AX101 with an
	 * HR one. API 77 is the last So/Ty firmware with the MAC-context and station commands the AX200 code uses;
	 * Ma has the MLD API only. OpenBSD iwx(4) picks the same files. */
	{ 0x2725, IWL_GEN3, 0, IWL_LTR_DELAY_NONE,   0, 0, 77, 500, 0 },
	{ 0x7af0, IWL_GEN3, 1, IWL_LTR_DELAY_200US,  0, 0, 77, 500, 0 },
	{ 0x7f70, IWL_GEN3, 1, IWL_LTR_DELAY_200US,  0, 0, 77, 500, 0 },
	{ 0x51f0, IWL_GEN3, 1, IWL_LTR_DELAY_2500US, 1, 0, 77, 12000, 0 },
	{ 0x54f0, IWL_GEN3, 1, IWL_LTR_DELAY_2500US, 1, 0, 77, 12000, 0 },
	{ 0x51f1, IWL_GEN3, 1, IWL_LTR_DELAY_2500US, 1, 0, 77, 12000, IWL_DEV_IMR },
	{ 0x7a70, IWL_GEN3, 1, IWL_LTR_DELAY_2500US, 1, 0, 77, 12000, IWL_DEV_IMR },
	{ 0x7e40, IWL_GEN3, 1, IWL_LTR_DELAY_NONE,   0, 0, 89, 0, IWL_DEV_MLD },
	{ 0x2729, IWL_GEN3, 1, IWL_LTR_DELAY_NONE,   0, 0, 89, 0, IWL_DEV_MLD },
	/* Wi-Fi 7 (cfg/bz.c, pcie/drv.c): the BE200 card, and the BE201's MAC in Lunar, Arrow and Panther Lake with an FM
	 * radio. The newest firmware interface that still has the commands we send is 92 (Gl) and 93 (Bz). No real card has
	 * run this yet: anxwifi_intel_create() takes them with the boot argument anxwifi7=1 only */
	{ 0x272b, IWL_GEN3, 0, IWL_LTR_DELAY_NONE,   0, 0, 92, 0, IWL_DEV_MLD | IWL_DEV_BZ },
	{ 0xa840, IWL_GEN3, 1, IWL_LTR_DELAY_2500US, 1, 0, 93, 12000, IWL_DEV_MLD | IWL_DEV_BZ },
	{ 0x7740, IWL_GEN3, 1, IWL_LTR_DELAY_2500US, 1, 0, 93, 12000, IWL_DEV_MLD | IWL_DEV_BZ },
	{ 0x4d40, IWL_GEN3, 1, IWL_LTR_DELAY_2500US, 1, 0, 93, 12000, IWL_DEV_MLD | IWL_DEV_BZ },
	/* the 9000 family (cfg/9000.c, all that pcie/drv.c lists): the 9260 card, and the CNVi of Cannon/Whiskey/Coffee
	 * Lake (9df0, a370) and Gemini Lake (30dc, 31dc) with a 9560, 9462 or 9461 radio module */
	{ 0x2526, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 46, 0, 0 },
	{ 0x271b, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 46, 0, 0 },
	{ 0x271c, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 46, 0, 0 },
	{ 0x30dc, IWL_GEN1, 1, IWL_LTR_DELAY_NONE,   0, 0, 46, 2820, 0 },
	{ 0x31dc, IWL_GEN1, 1, IWL_LTR_DELAY_NONE,   0, 0, 46, 670, 0 },
	{ 0x9df0, IWL_GEN1, 1, IWL_LTR_DELAY_NONE,   0, 0, 46, 650, 0 },
	{ 0xa370, IWL_GEN1, 1, IWL_LTR_DELAY_NONE,   0, 0, 46, 650, 0 },
	/* the 8000 family (OpenBSD if_iwm.c iwm_attach): the 8265 and 8260 cards */
	{ 0x24fd, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 36, 0, IWL_DEV_8000 },
	{ 0x24f3, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 36, 0, IWL_DEV_8000 },
	{ 0x24f4, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 36, 0, IWL_DEV_8000 },
	/* the AC 4165, sold with the 8260's silicon (ids: OpenBSD and NetBSD pcidevs; if_iwm.c doesn't list them) */
	{ 0x24f5, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 36, 0, IWL_DEV_8000 },
	{ 0x24f6, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 36, 0, IWL_DEV_8000 },
	/* the 7000 family (OpenBSD if_iwm.c iwm_attach): 7260, 3160, 7265; the last file made for all three is version 17
	 * (the 7265D among the 095a and 095b takes 29: iwl_fw_file_name) */
	{ 0x08b1, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 17, 0, IWL_DEV_7000 },
	{ 0x08b2, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 17, 0, IWL_DEV_7000 },
	{ 0x08b3, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 17, 0, IWL_DEV_7000 },
	{ 0x08b4, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 17, 0, IWL_DEV_7000 },
	{ 0x095a, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 17, 0, IWL_DEV_7000 },
	{ 0x095b, IWL_GEN1, 0, IWL_LTR_DELAY_NONE,   0, 0, 17, 0, IWL_DEV_7000 },
};

const struct iwl_pci_dev *iwl_pci_lookup(uint16_t device)
{
	for (size_t i = 0; i < sizeof iwl_pci_devs / sizeof iwl_pci_devs[0]; i++)
		if (iwl_pci_devs[i].device == device)
			return &iwl_pci_devs[i];
	return NULL;
}

static size_t put(char *buf, size_t len, size_t o, const char *s)
{
	while (*s && o + 1 < len)
		buf[o++] = *s++;
	buf[o < len ? o : len - 1] = 0;
	return o;
}

/* iwl_drv_get_fwname_pre() for the MACs and radios this backend drives; the length written, 0: none */
static size_t fwname_pre(const struct iwl_pci_dev *d, uint32_t hw_rev, uint32_t hw_rf_id, char *buf, size_t len)
{
	char step[3] = { 0, '0', 0 };
	const char *mac;
	size_t o;

	if (!d || !buf || len < 48)
		return 0;
	step[0] = (char)('a' + IWL_HW_REV_STEP(hw_rev));
	/* no radio id register: the card says what it is by its PCI id. (The 8260's firmware is for step C only, which
	 * the backend checks on the device: CSR_HW_REV alone does not say) */
	if (d->flags & IWL_DEV_8000)
		return put(buf, len, 0, d->device == 0x24fd ? "iwlwifi-8265" : "iwlwifi-8000C");
	if (iwl_is_7265d(d->device, hw_rev))
		return put(buf, len, 0, "iwlwifi-7265D");
	if (d->flags & IWL_DEV_7000)
		return put(buf, len, 0, d->device >= 0x095a ? "iwlwifi-7265" : d->device >= 0x08b3 ? "iwlwifi-3160" : "iwlwifi-7260");
	if (d->gen == IWL_GEN1) {
		/* one file per MAC, whatever its step; iwlwifi refuses steps other than B and C, and these firmware files
		 * are for the JF radio only */
		uint32_t rf = IWL_HW_RFID_TYPE(hw_rf_id), st = IWL_HW_REV_STEP(hw_rev);
		if ((st != 1 && st != 2) || (rf != IWL_RF_TYPE_JF1 && rf != IWL_RF_TYPE_JF2) || d->ucode_api != 46)
			return 0;
		switch (IWL_HW_REV_TYPE(hw_rev)) {
		case IWL_MAC_TYPE_TH: return put(buf, len, 0, "iwlwifi-9260-th-b0-jf-b0");
		case IWL_MAC_TYPE_PU: return put(buf, len, 0, "iwlwifi-9000-pu-b0-jf-b0");
		}
		return 0;
	}
	switch (IWL_HW_REV_TYPE(hw_rev)) {
	case IWL_MAC_TYPE_CC:
		/* discrete, the radio is fixed: no RF part in the name */
		mac = NULL;
		break;
	case IWL_MAC_TYPE_QU:
		mac = "Qu";
		break;
	case IWL_MAC_TYPE_QUZ:
		mac = "QuZ";
		step[0] = 'a';                  /* every QuZ takes the A0 firmware */
		break;
	case IWL_MAC_TYPE_SO:
	case IWL_MAC_TYPE_SOF:
		mac = "so";
		step[0] = 'a';
		break;
	case IWL_MAC_TYPE_TY:
		mac = "ty";
		step[0] = 'a';
		break;
	case IWL_MAC_TYPE_MA:
		mac = "ma";                     /* by step: linux-firmware has ma-b0 */
		break;
	case IWL_MAC_TYPE_BZ:
	case IWL_MAC_TYPE_BZ_W:
		mac = "bz";
		break;
	case IWL_MAC_TYPE_GL:
		mac = "gl";
		break;
	default:
		return 0;
	}
	/* the MAC must be one of the row's transport generation */
	if ((d->gen == IWL_GEN3) != (IWL_HW_REV_TYPE(hw_rev) == IWL_MAC_TYPE_SO ||
	    IWL_HW_REV_TYPE(hw_rev) == IWL_MAC_TYPE_SOF || IWL_HW_REV_TYPE(hw_rev) == IWL_MAC_TYPE_TY ||
	    IWL_HW_REV_TYPE(hw_rev) == IWL_MAC_TYPE_MA || iwl_mac_is_bz(IWL_HW_REV_TYPE(hw_rev))))
		return 0;
	/* the file's API version and the row's commands go together: Ma, Bz and Gl only with an MLD row, So/Ty only
	 * without; and a Bz row is for nothing else */
	if (((d->flags & IWL_DEV_BZ) != 0) != iwl_mac_is_bz(IWL_HW_REV_TYPE(hw_rev)))
		return 0;
	if (d->gen == IWL_GEN3 && (IWL_HW_REV_TYPE(hw_rev) == IWL_MAC_TYPE_MA || (d->flags & IWL_DEV_BZ)) != ((d->flags & IWL_DEV_MLD) != 0))
		return 0;
	o = put(buf, len, 0, "iwlwifi-");
	if (!mac) {
		o = put(buf, len, o, "cc-a0");
	} else {
		/* the radio module behind the CNVi: HR (AX201, AX101, AX203) runs "hr-b0" firmware whatever its step,
		 * JF (9560, 9462, 9461; with the 22000 MACs) "jf-b0". There both are one firmware build, with the same
		 * versions of every command this backend sends. GF is the AX210 generation's */
		uint32_t rf = IWL_HW_RFID_TYPE(hw_rf_id);
		bool jf = d->gen == IWL_GEN2 && (rf == IWL_RF_TYPE_JF1 || rf == IWL_RF_TYPE_JF2);
		bool gf = d->gen == IWL_GEN3 && rf == IWL_RF_TYPE_GF;
		if (d->flags & IWL_DEV_BZ) {
			/* the FM radio (BE200, BE201) by its step; the others a Bz can have are not driven */
			const char rfStep[2] = { (char)('a' + IWL_HW_RFID_STEP(hw_rf_id)), 0 };
			if (rf != IWL_RF_TYPE_FM || IWL_HW_RFID_IS_CDB(hw_rf_id))
				return 0;
			o = put(buf, len, o, mac);
			o = put(buf, len, o, "-");
			o = put(buf, len, o, step);
			o = put(buf, len, o, "-fm-");
			o = put(buf, len, o, rfStep);
			return put(buf, len, o, "0");
		}
		if (!jf && !gf && rf != IWL_RF_TYPE_HR1 && rf != IWL_RF_TYPE_HR2)
			return 0;
		o = put(buf, len, o, mac);
		o = put(buf, len, o, "-");
		o = put(buf, len, o, step);
		o = put(buf, len, o, gf ? "-gf" : jf ? "-jf" : "-hr");
		if (IWL_HW_RFID_IS_CDB(hw_rf_id))
			o = put(buf, len, o, "4");
		o = put(buf, len, o, gf ? "-a0" : "-b0");
	}
	return o;
}

const char *iwl_fw_file_name(const struct iwl_pci_dev *d, uint32_t hw_rev, uint32_t hw_rf_id, char *buf, size_t len)
{
	char api[4];
	size_t o = fwname_pre(d, hw_rev, hw_rf_id, buf, len);
	unsigned v;

	if (!o)
		return NULL;
	v = iwl_is_7265d(d->device, hw_rev) ? 29 : d->ucode_api;
	api[0] = (char)('0' + v / 10 % 10);
	api[1] = (char)('0' + v % 10);
	api[2] = 0;
	o = put(buf, len, o, "-");
	o = put(buf, len, o, api);
	put(buf, len, o, ".ucode");
	return buf;
}

/* the platform NVM file (iwl_pnvm_get_from_fs: "<fwname_pre>.pnvm"); only the AX210 generation with the GF radio
 * takes it from a file (iwl_select_pnvm_source), others have none */
const char *iwl_pnvm_file_name(const struct iwl_pci_dev *d, uint32_t hw_rev, uint32_t hw_rf_id, char *buf, size_t len)
{
	size_t o = fwname_pre(d, hw_rev, hw_rf_id, buf, len);

	if (!o || d->gen != IWL_GEN3 || (IWL_HW_RFID_TYPE(hw_rf_id) != IWL_RF_TYPE_GF && !(d->flags & IWL_DEV_BZ)))
		return NULL;
	put(buf, len, o, ".pnvm");
	return buf;
}

/* the part of pcie/drv.c's dev-info table for these devices; Linux takes the last matching row, so the more
 * specific rows are tested first here */
const char *iwl_dev_name(uint16_t device, uint16_t subdevice, uint32_t hw_rev, uint32_t hw_rf_id)
{
	uint32_t rf = IWL_HW_RFID_TYPE(hw_rf_id);

	if (device == 0x24fd)
		return "Intel Wireless-AC 8265";
	if (device == 0x24f3 || device == 0x24f4)
		return "Intel Wireless-AC 8260";
	if (device == 0x24f5 || device == 0x24f6)
		return "Intel Wireless-AC 4165";
	if (device == 0x08b1 || device == 0x08b2)
		return "Intel Wireless-AC 7260";
	if (device == 0x08b3 || device == 0x08b4)
		return "Intel Wireless-AC 3160";
	if (device == 0x095a || device == 0x095b)
		return iwl_is_7265d(device, hw_rev) ? "Intel Wireless-AC 7265D" : "Intel Wireless-AC 7265";
	if (device == 0x2723 && subdevice == 0x1653)
		return "Killer Wi-Fi 6 AX1650w";
	if (device == 0x2723 && subdevice == 0x1654)
		return "Killer Wi-Fi 6 AX1650x";
	if (subdevice == 0x1651)
		return "Killer Wi-Fi 6 AX1650s";
	if (subdevice == 0x1652)
		return "Killer Wi-Fi 6 AX1650i";
	if (subdevice == 0x1550)
		return "Killer Wireless-AC 1550";
	if (subdevice == 0x1551)
		return "Killer Wireless-AC 1550s";
	if (subdevice == 0x1552)
		return "Killer Wireless-AC 1550i";
	if (device == 0x2723)
		return "Intel Wi-Fi 6 AX200";
	if (rf == IWL_RF_TYPE_JF2)
		return IWL_SUBDEVICE_RF_ID(subdevice) == IWL_RF_ID_JF ? "Intel Wireless-AC 9560" : "Intel Wireless-AC 9260";
	if (rf == IWL_RF_TYPE_JF1)
		return IWL_SUBDEVICE_RF_ID(subdevice) == IWL_RF_ID_JF1_DIV ? "Intel Wireless-AC 9462" :
		    "Intel Wireless-AC 9461";
	if (rf == IWL_RF_TYPE_FM)
		return device == 0x272b ? "Intel Wi-Fi 7 BE200" : "Intel Wi-Fi 7 BE201";
	if (rf == IWL_RF_TYPE_GF) {
		switch (subdevice) {
		case 0x1671: return "Killer Wi-Fi 6E AX1675s";
		case 0x1672: return "Killer Wi-Fi 6E AX1675i";
		case 0x1673: return "Killer Wi-Fi 6E AX1675w";
		case 0x1674: return "Killer Wi-Fi 6E AX1675x";
		case 0x1691: return "Killer Wi-Fi 6E AX1690s";
		case 0x1692: return "Killer Wi-Fi 6E AX1690i";
		}
		if (device == 0x2725)
			return "Intel Wi-Fi 6E AX210";
		if (IWL_HW_RFID_IS_CDB(hw_rf_id))
			return "Intel Wi-Fi 6E AX411";
		if (subdevice == 0x0294)
			return "Intel Wi-Fi 6E AX231";
		return "Intel Wi-Fi 6E AX211";
	}
	if (rf == IWL_RF_TYPE_HR2 && IWL_SUBDEVICE_BW_LIM(subdevice))
		return "Intel Wi-Fi 6 AX203";
	if (rf == IWL_RF_TYPE_HR1)
		return "Intel Wi-Fi 6 AX101";
	if (rf == IWL_RF_TYPE_HR2)
		return "Intel Wi-Fi 6 AX201";
	return "Intel Wi-Fi (unknown radio)";
}
