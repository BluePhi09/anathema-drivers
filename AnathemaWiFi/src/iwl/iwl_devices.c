/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (C) 2005-2014, 2018-2026 Intel Corporation
 * Copyright (C) 2015-2017 Intel Deutschland GmbH
 *
 * Anathema: the device table and firmware naming; sources and licence in iwl_devices.h.
 */
#include "iwl_devices.h"

/* pcie/drv.c's PCI table with the per-id configuration of cfg/22000.c (iwl_qu_mac_cfg, iwl_qu_medium_latency_mac_cfg,
 * iwl_qu_long_latency_mac_cfg, iwl_ax200_mac_cfg). The Qu ids are the chipset's CNVi (Comet Lake 02f0/06f0, Ice Lake
 * 34f0, 3df0, Jasper Lake 4df0, Tiger Lake 43f0/a0f0); which radio sits behind it comes from CSR_HW_RF_ID. */
static const struct iwl_pci_dev iwl_pci_devs[] = {
	/* device  gen       integ ltr_delay              lowlat bisr api  xtal */
	{ 0x2723, IWL_GEN2, 0, IWL_LTR_DELAY_NONE,   0, 1, 77, 0 },       /* AX200 */
	{ 0x02f0, IWL_GEN2, 1, IWL_LTR_DELAY_200US,  0, 0, 77, 500 },
	{ 0x06f0, IWL_GEN2, 1, IWL_LTR_DELAY_200US,  0, 0, 77, 500 },
	{ 0x34f0, IWL_GEN2, 1, IWL_LTR_DELAY_1820US, 0, 0, 77, 1820 },
	{ 0x3df0, IWL_GEN2, 1, IWL_LTR_DELAY_1820US, 0, 0, 77, 1820 },
	{ 0x4df0, IWL_GEN2, 1, IWL_LTR_DELAY_1820US, 0, 0, 77, 1820 },
	{ 0x43f0, IWL_GEN2, 1, IWL_LTR_DELAY_2500US, 1, 0, 77, 12000 },
	{ 0xa0f0, IWL_GEN2, 1, IWL_LTR_DELAY_2500US, 1, 0, 77, 12000 },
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

/* iwl_drv_get_fwname_pre() for the gen2 MACs this backend drives, plus "-<api>.ucode" */
const char *iwl_fw_file_name(const struct iwl_pci_dev *d, uint32_t hw_rev, uint32_t hw_rf_id, char *buf, size_t len)
{
	char step[3] = { 0, '0', 0 }, api[4];
	const char *mac;
	size_t o;

	if (!d || !buf || len < 48)
		return NULL;
	step[0] = (char)('a' + IWL_HW_REV_STEP(hw_rev));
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
	default:
		return NULL;
	}
	o = put(buf, len, 0, "iwlwifi-");
	if (!mac) {
		o = put(buf, len, o, "cc-a0");
	} else {
		/* the HR radio (AX201, AX101, AX203) runs "hr-b0" firmware whatever its step. JF (9461/9462/9560 on
		 * Qu) would be "jf-b0", not supported here yet */
		uint32_t rf = IWL_HW_RFID_TYPE(hw_rf_id);
		if (rf != IWL_RF_TYPE_HR1 && rf != IWL_RF_TYPE_HR2)
			return NULL;
		o = put(buf, len, o, mac);
		o = put(buf, len, o, "-");
		o = put(buf, len, o, step);
		o = put(buf, len, o, "-hr");
		if (IWL_HW_RFID_IS_CDB(hw_rf_id))
			o = put(buf, len, o, "4");
		o = put(buf, len, o, "-b0");
	}
	api[0] = (char)('0' + d->ucode_api / 10 % 10);
	api[1] = (char)('0' + d->ucode_api % 10);
	api[2] = 0;
	o = put(buf, len, o, "-");
	o = put(buf, len, o, api);
	put(buf, len, o, ".ucode");
	return buf;
}

/* the part of pcie/drv.c's dev-info table for these devices; Linux takes the last matching row, so the more
 * specific rows are tested first here */
const char *iwl_dev_name(uint16_t device, uint16_t subdevice, uint32_t hw_rf_id)
{
	uint32_t rf = IWL_HW_RFID_TYPE(hw_rf_id);

	if (device == 0x2723 && subdevice == 0x1653)
		return "Killer Wi-Fi 6 AX1650w";
	if (device == 0x2723 && subdevice == 0x1654)
		return "Killer Wi-Fi 6 AX1650x";
	if (subdevice == 0x1651)
		return "Killer Wi-Fi 6 AX1650s";
	if (subdevice == 0x1652)
		return "Killer Wi-Fi 6 AX1650i";
	if (device == 0x2723)
		return "Intel Wi-Fi 6 AX200";
	if (rf == IWL_RF_TYPE_HR2 && IWL_SUBDEVICE_BW_LIM(subdevice))
		return "Intel Wi-Fi 6 AX203";
	if (rf == IWL_RF_TYPE_HR1)
		return "Intel Wi-Fi 6 AX101";
	if (rf == IWL_RF_TYPE_HR2)
		return "Intel Wi-Fi 6 AX201";
	return "Intel Wi-Fi (unknown radio)";
}
