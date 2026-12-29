/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (C) 2005-2014, 2018-2026 Intel Corporation
 * Copyright (C) 2015-2017 Intel Deutschland GmbH
 *
 * Anathema: which Intel Wi-Fi devices the backend knows, and how it names their firmware. Collected from Linux
 * 7.3.8 drivers/net/wireless/intel/iwlwifi: the PCI table and dev-info table of pcie/drv.c, the per-family
 * configuration of cfg/9000.c, cfg/22000.c, cfg/ax210.c, cfg/rf-jf.c, cfg/rf-hr.c and cfg/rf-gf.c, fw/pnvm.c (when a PNVM file is used), iwl_drv_get_fwname_pre() of iwl-drv.c, and the CSR_HW_REV /
 * CSR_HW_RF_ID field layout of iwl-csr.h. Those files carry "SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause";
 * Anathema uses them under BSD-3-Clause (the full terms are in iwl_api.h). Plain C, no allocation: the kext and the
 * host test (test/test_devices.c) build the same file.
 *
 * Other generations add their rows to iwl_pci_devs[] in iwl_devices.c with their own `gen`; anxwifi_intel_create()
 * builds the gen2 backend (IwlBackend.cpp) only for gen2 rows.
 */
#ifndef ANATHEMA_IWL_DEVICES_H
#define ANATHEMA_IWL_DEVICES_H
#include <stdint.h>
#include <stddef.h>

/* transport generations: gen1 (7000-9000, no context info), gen2 (22000: AX200, AX201; context info),
 * gen3 (AX210 and later: context info v2, image loader) */
enum { IWL_GEN1 = 1, IWL_GEN2 = 2, IWL_GEN3 = 3 };

/* SOC_CONFIGURATION_CMD LTR apply delay codes (fw/api/system.h, IWL_CFG_TRANS_LTR_DELAY_*) */
enum { IWL_LTR_DELAY_NONE = 0, IWL_LTR_DELAY_200US = 1, IWL_LTR_DELAY_2500US = 2, IWL_LTR_DELAY_1820US = 3 };

struct iwl_pci_dev {
	uint16_t device;          /* PCI device id (vendor 0x8086) */
	uint8_t gen;              /* IWL_GEN* */
	uint8_t integrated;       /* the MAC is in the chipset (CNVi): LTR through HPM registers, SoC config not discrete */
	uint8_t ltr_delay;        /* integrated: IWL_LTR_DELAY_* the platform needs */
	uint8_t low_latency_xtal; /* integrated: the platform's crystal needs the low-latency flag */
	uint8_t bisr_workaround;  /* wait 2 ms before INIT_DONE (the TOP FSM may still be in the previous reset) */
	uint8_t ucode_api;        /* the firmware API version the backend speaks (file name suffix) */
	uint16_t xtal_latency;    /* crystal start-up latency, microseconds */
	uint8_t flags;            /* IWL_DEV_* */
};

/* iwl_pci_dev.flags (IMR, MLD: gen3) */
#define IWL_DEV_IMR     0x01      /* the platform has an IMR region (iwl_mac_cfg.imr_enabled) */
#define IWL_DEV_MLD     0x02      /* the firmware has the MLD API only (MAC/LINK/STA_CONFIG, no MAC_CONTEXT/ADD_STA) */
#define IWL_DEV_BZ      0x04      /* a Bz or Gl MAC (BE200, BE201) */
#define IWL_DEV_8000    0x08      /* gen1: the 8000 family (8260, 8265); opt-in, never run on a real card */
#define IWL_DEV_7000    0x10      /* gen1: the 7000 family (7260, 3160, 7265, 7265D); opt-in, never run on a real card */

/* CSR_HW_REV: bits 4..15 MAC type, bits 0..3 step (8000 family and later) */
#define IWL_HW_REV_TYPE(v)      (((v) & 0x000fff0) >> 4)
#define IWL_HW_REV_STEP(v)      ((v) & 0xf)
#define IWL_MAC_TYPE_7265D      0x21
/* CSR_HW_RF_ID */
#define IWL_HW_RFID_STEP(v)     (((v) & 0x0000f00) >> 8)
#define IWL_HW_RFID_TYPE(v)     (((v) & 0x0fff000) >> 12)
#define IWL_HW_RFID_IS_CDB(v)   (((v) & 0x10000000) >> 28)
/* the subsystem id says how the module is built */
#define IWL_SUBDEVICE_BW_LIM(s) (((s) & 0x0200) >> 9)
#define IWL_SUBDEVICE_RF_ID(s)  (((s) & 0x00f0) >> 4)
#define IWL_RF_ID_JF            0x3
#define IWL_RF_ID_JF1_DIV       0xa

#define IWL_MAC_TYPE_PU         0x31
#define IWL_MAC_TYPE_TH         0x32
#define IWL_MAC_TYPE_QU         0x33
#define IWL_MAC_TYPE_CC         0x34
#define IWL_MAC_TYPE_QUZ        0x35
#define IWL_MAC_TYPE_SO         0x37
#define IWL_MAC_TYPE_TY         0x42
#define IWL_MAC_TYPE_SOF        0x43
#define IWL_MAC_TYPE_MA         0x44
#define IWL_MAC_TYPE_BZ         0x46
#define IWL_MAC_TYPE_GL         0x47
#define IWL_MAC_TYPE_BZ_W       0x4b
#define IWL_RF_TYPE_FM          0x112
#define IWL_RF_TYPE_GF          0x10d
#define IWL_RF_TYPE_JF2         0x105
#define IWL_RF_TYPE_JF1         0x108
#define IWL_RF_TYPE_HR2         0x10a
#define IWL_RF_TYPE_HR1         0x10c

/* the MACs with the transport of the Bz family: other bits to wake, start and stop them */
static inline int iwl_mac_is_bz(uint32_t type)
{
	return type == IWL_MAC_TYPE_BZ || type == IWL_MAC_TYPE_GL || type == IWL_MAC_TYPE_BZ_W;
}

#ifdef __cplusplus
extern "C" {
#endif
/* the row for this PCI device id, or NULL */
const struct iwl_pci_dev *iwl_pci_lookup(uint16_t device);
/* the firmware file for this chip, e.g. "iwlwifi-QuZ-a0-hr-b0-77.ucode", written to buf (at least 48 bytes);
 * NULL when the backend has no firmware for the MAC/RF combination */
const char *iwl_fw_file_name(const struct iwl_pci_dev *d, uint32_t hw_rev, uint32_t hw_rf_id, char *buf, size_t len);
/* the PNVM file for this chip, e.g. "iwlwifi-ty-a0-gf-a0.pnvm"; NULL when it has none */
const char *iwl_pnvm_file_name(const struct iwl_pci_dev *d, uint32_t hw_rev, uint32_t hw_rf_id, char *buf, size_t len);
/* the product name, e.g. "Intel Wi-Fi 6 AX201" */
/* the 7265D has the 7265's PCI ids (iwm_attach): only the revision tells, and it takes another firmware */
static inline int iwl_is_7265d(uint16_t device, uint32_t hw_rev)
{
	return (device == 0x095a || device == 0x095b) && IWL_HW_REV_TYPE(hw_rev) == IWL_MAC_TYPE_7265D;
}

/* hw_rev 0: not read yet */
const char *iwl_dev_name(uint16_t device, uint16_t subdevice, uint32_t hw_rev, uint32_t hw_rf_id);
#ifdef __cplusplus
}
#endif

#endif
