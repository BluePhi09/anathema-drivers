/* host test: the device table and the firmware file names the backend picks, against what Linux 7.3.8 iwlwifi
 * loads for the same CSR_HW_REV / CSR_HW_RF_ID (iwl-drv.c iwl_drv_get_fwname_pre) and names in its log */
#include <stdio.h>
#include <string.h>
#include "../src/iwl/iwl_devices.h"

static int fails;

static void fw(uint16_t dev, uint32_t rev, uint32_t rf, const char *want)
{
	char buf[64];
	const char *got = iwl_fw_file_name(iwl_pci_lookup(dev), rev, rf, buf, sizeof buf);
	if ((want == NULL) != (got == NULL) || (want && strcmp(got, want))) {
		printf("FAIL fw %04x rev 0x%x rf 0x%x: %s, want %s\n", dev, rev, rf, got ? got : "(none)", want ? want : "(none)");
		fails++;
	}
}

static void name(uint16_t dev, uint16_t sub, uint32_t rf, const char *want)
{
	const char *got = iwl_dev_name(dev, sub, 0, rf);
	if (strcmp(got, want)) {
		printf("FAIL name %04x/%04x rf 0x%x: %s, want %s\n", dev, sub, rf, got, want);
		fails++;
	}
}

int main(void)
{
	static const uint16_t qu[] = { 0x02f0, 0x06f0, 0x34f0, 0x3df0, 0x4df0, 0x43f0, 0xa0f0 };
	for (unsigned i = 0; i < sizeof qu / sizeof qu[0]; i++) {
		const struct iwl_pci_dev *d = iwl_pci_lookup(qu[i]);
		if (!d || d->gen != IWL_GEN2 || !d->integrated || !d->xtal_latency) {
			printf("FAIL table %04x\n", qu[i]);
			fails++;
		}
		fw(qu[i], 0x331, 0x10a100, "iwlwifi-Qu-b0-hr-b0-77.ucode");
		fw(qu[i], 0x332, 0x10a100, "iwlwifi-Qu-c0-hr-b0-77.ucode");
		fw(qu[i], 0x351, 0x10a100, "iwlwifi-QuZ-a0-hr-b0-77.ucode");
		fw(qu[i], 0x354, 0x10c100, "iwlwifi-QuZ-a0-hr-b0-77.ucode");   /* QuZ: always a0; HR1 runs hr-b0 */
		fw(qu[i], 0x331, 0x105110, "iwlwifi-Qu-b0-jf-b0-77.ucode");     /* JF radio: a 9560, 9462 or 9461 */
		fw(qu[i], 0x332, 0x108110, "iwlwifi-Qu-c0-jf-b0-77.ucode");
		fw(qu[i], 0x354, 0x105110, "iwlwifi-QuZ-a0-jf-b0-77.ucode");
		fw(qu[i], 0x332, 0x10d000, NULL);                               /* GF radio: not with this MAC */
	}
	if (iwl_pci_lookup(0x2723)->integrated || !iwl_pci_lookup(0x2723)->bisr_workaround) {
		printf("FAIL table 2723\n");
		fails++;
	}
	if (iwl_pci_lookup(0x43f0)->ltr_delay != IWL_LTR_DELAY_2500US || !iwl_pci_lookup(0xa0f0)->low_latency_xtal ||
	    iwl_pci_lookup(0x34f0)->xtal_latency != 1820 || iwl_pci_lookup(0x02f0)->ltr_delay != IWL_LTR_DELAY_200US) {
		printf("FAIL latency rows\n");
		fails++;
	}
	/* the AX210 generation: the firmware by MAC (Ty, So, SoF) and radio, the PNVM only with the GF radio */
	static const uint16_t so[] = { 0x7af0, 0x7f70, 0x51f0, 0x51f1, 0x54f0, 0x7a70 };
	for (unsigned i = 0; i < sizeof so / sizeof so[0]; i++) {
		const struct iwl_pci_dev *d = iwl_pci_lookup(so[i]);
		if (!d || d->gen != IWL_GEN3 || !d->integrated || !!(d->flags & IWL_DEV_IMR) != (so[i] == 0x51f1 || so[i] == 0x7a70)) {
			printf("FAIL table %04x\n", so[i]);
			fails++;
		}
		fw(so[i], 0x370, 0x10d000, "iwlwifi-so-a0-gf-a0-77.ucode");
		fw(so[i], 0x430, 0x10d100, "iwlwifi-so-a0-gf-a0-77.ucode");
		fw(so[i], 0x372, 0x10a100, "iwlwifi-so-a0-hr-b0-77.ucode");
		fw(so[i], 0x370, 0x1010d000, "iwlwifi-so-a0-gf4-a0-77.ucode");   /* CDB: AX411, not embedded by default */
		fw(so[i], 0x370, 0x105110, NULL);
		fw(so[i], 0x340, 0x10a100, NULL);                                /* a 22000 MAC is not this generation's */
	}
	fw(0x2725, 0x420, 0x10d000, "iwlwifi-ty-a0-gf-a0-77.ucode");
	fw(0x7e40, 0x441, 0x10d000, "iwlwifi-ma-b0-gf-a0-89.ucode");           /* Meteor Lake: MLD API firmware */
	fw(0x7e40, 0x370, 0x10d000, NULL);                                     /* a So MAC wants another command set */
	fw(0x51f0, 0x441, 0x10d000, NULL);
	if (!(iwl_pci_lookup(0x7e40)->flags & IWL_DEV_MLD) || iwl_pci_lookup(0x51f0)->flags & IWL_DEV_MLD) {
		printf("FAIL MLD flag\n");
		fails++;
	}
	/* Wi-Fi 7: the FM radio only; a Bz MAC may have others (GF, WH), which we have no firmware interface for */
	fw(0x272b, 0x472, 0x112200, "iwlwifi-gl-c0-fm-c0-92.ucode");
	fw(0xa840, 0x461, 0x112200, "iwlwifi-bz-b0-fm-c0-93.ucode");
	fw(0x7740, 0x4b1, 0x112200, "iwlwifi-bz-b0-fm-c0-93.ucode");
	fw(0xa840, 0x461, 0x10d000, NULL);
	fw(0xa840, 0x461, 0x113100, NULL);
	fw(0xa840, 0x441, 0x112200, NULL);                                     /* no other MAC behind these ids, */
	fw(0x7e40, 0x461, 0x112200, NULL);                                     /* nor this MAC behind others */
	fw(0x2725, 0x472, 0x112200, NULL);
	name(0x272b, 0x00f4, 0x112200, "Intel Wi-Fi 7 BE200");
	name(0xa840, 0x00e4, 0x112200, "Intel Wi-Fi 7 BE201");
	{
		char b[64];
		const char *p = iwl_pnvm_file_name(iwl_pci_lookup(0x272b), 0x472, 0x112200, b, sizeof b);
		if (!p || strcmp(p, "iwlwifi-gl-c0-fm-c0.pnvm")) { printf("FAIL pnvm %s\n", p ? p : "(none)"); fails++; }
	}
	fw(0x2725, 0x340, 0x10a100, NULL);
	fw(0x2723, 0x420, 0x10d000, NULL);
	{
		char b[48];
		const struct iwl_pci_dev *d = iwl_pci_lookup(0x2725);
		const char *n = iwl_pnvm_file_name(d, 0x420, 0x10d000, b, sizeof b);
		if (!d || d->integrated || d->xtal_latency != 500 || !n || strcmp(n, "iwlwifi-ty-a0-gf-a0.pnvm")) {
			printf("FAIL 2725 row or PNVM name\n");
			fails++;
		}
		if (iwl_pnvm_file_name(iwl_pci_lookup(0x51f0), 0x370, 0x10a100, b, sizeof b) ||
		    iwl_pnvm_file_name(iwl_pci_lookup(0x2723), 0x340, 0x10a100, b, sizeof b)) {
			printf("FAIL PNVM name for a card without one\n");
			fails++;
		}
	}
	name(0x2725, 0x0024, 0x10d000, "Intel Wi-Fi 6E AX210");
	name(0x2725, 0x1674, 0x10d000, "Killer Wi-Fi 6E AX1675x");
	name(0x51f0, 0x0090, 0x10d000, "Intel Wi-Fi 6E AX211");
	name(0x54f0, 0x1672, 0x10d000, "Killer Wi-Fi 6E AX1675i");
	name(0x7af0, 0x0090, 0x1010d000, "Intel Wi-Fi 6E AX411");
	name(0x51f0, 0x0074, 0x10a100, "Intel Wi-Fi 6 AX201");
	name(0x54f0, 0x0274, 0x10a100, "Intel Wi-Fi 6 AX203");
	if (iwl_pci_lookup(0x1234)) {
		printf("FAIL unknown id found\n");
		fails++;
	}
	fw(0x2723, 0x340, 0x10a100, "iwlwifi-cc-a0-77.ucode");
	fw(0x2723, 0x300, 0x10a100, NULL);                                  /* unknown MAC type */
	name(0x2723, 0x0084, 0x10a100, "Intel Wi-Fi 6 AX200");
	name(0x2723, 0x1654, 0x10a100, "Killer Wi-Fi 6 AX1650x");
	name(0x02f0, 0x0074, 0x10a100, "Intel Wi-Fi 6 AX201");
	name(0xa0f0, 0x1651, 0x10a100, "Killer Wi-Fi 6 AX1650s");
	name(0x4df0, 0x0244, 0x10c100, "Intel Wi-Fi 6 AX101");
	name(0x06f0, 0x0274, 0x10a100, "Intel Wi-Fi 6 AX203");
	static const uint16_t g1[] = { 0x2526, 0x271b, 0x271c, 0x30dc, 0x31dc, 0x9df0, 0xa370 };
	for (unsigned i = 0; i < sizeof g1 / sizeof g1[0]; i++) {
		const struct iwl_pci_dev *d = iwl_pci_lookup(g1[i]);
		if (!d || d->gen != IWL_GEN1 || d->integrated != (i > 2) || !d->xtal_latency != (i <= 2)) {
			printf("FAIL table %04x\n", g1[i]);
			fails++;
		}
		fw(g1[i], 0x321, 0x105110, "iwlwifi-9260-th-b0-jf-b0-46.ucode");
		fw(g1[i], 0x312, 0x105110, "iwlwifi-9000-pu-b0-jf-b0-46.ucode");
		fw(g1[i], 0x312, 0x108110, "iwlwifi-9000-pu-b0-jf-b0-46.ucode");
		fw(g1[i], 0x310, 0x105110, NULL);                               /* A step: iwlwifi refuses it */
		fw(g1[i], 0x312, 0x10a100, NULL);                               /* HR radio: no such firmware */
	}
	/* the 8000 family: no radio id register, so the PCI id alone names the file and the product */
	static const uint16_t g8[] = { 0x24fd, 0x24f3, 0x24f4, 0x24f5, 0x24f6 };
	for (unsigned i = 0; i < 5; i++) {
		const struct iwl_pci_dev *d = iwl_pci_lookup(g8[i]);
		if (!d || d->gen != IWL_GEN1 || d->integrated || d->flags != IWL_DEV_8000 || d->ucode_api != 36) {
			printf("FAIL table %04x\n", g8[i]);
			fails++;
		}
		fw(g8[i], 0x230, 0, i ? "iwlwifi-8000C-36.ucode" : "iwlwifi-8265-36.ucode");
		fw(g8[i], 0x201, 0xffffffff, i ? "iwlwifi-8000C-36.ucode" : "iwlwifi-8265-36.ucode");
		name(g8[i], 0x0010, 0, i > 2 ? "Intel Wireless-AC 4165" : i ? "Intel Wireless-AC 8260" : "Intel Wireless-AC 8265");
		name(g8[i], 0x1550, 0, i > 2 ? "Intel Wireless-AC 4165" : i ? "Intel Wireless-AC 8260" : "Intel Wireless-AC 8265");
	}
	/* the 7000 family: the same, whatever the step and the radio id say */
	static const struct { uint16_t id; const char *file, *name; } g7[] = {
		{ 0x08b1, "iwlwifi-7260-17.ucode", "Intel Wireless-AC 7260" }, { 0x08b2, "iwlwifi-7260-17.ucode", "Intel Wireless-AC 7260" },
		{ 0x08b3, "iwlwifi-3160-17.ucode", "Intel Wireless-AC 3160" }, { 0x08b4, "iwlwifi-3160-17.ucode", "Intel Wireless-AC 3160" },
		{ 0x095a, "iwlwifi-7265-17.ucode", "Intel Wireless-AC 7265" }, { 0x095b, "iwlwifi-7265-17.ucode", "Intel Wireless-AC 7265" },
	};
	for (unsigned i = 0; i < 6; i++) {
		const struct iwl_pci_dev *d = iwl_pci_lookup(g7[i].id);
		if (!d || d->gen != IWL_GEN1 || d->integrated || d->flags != IWL_DEV_7000 || d->ucode_api != 17) {
			printf("FAIL table %04x\n", g7[i].id);
			fails++;
		}
		fw(g7[i].id, 0x144, 0, g7[i].file);
		fw(g7[i].id, 0x201, 0xffffffff, g7[i].file);
		name(g7[i].id, 0x0010, 0, g7[i].name);
		name(g7[i].id, 0x1550, 0, g7[i].name);
	}
	/* the 7265D: the 7265's ids, its own revision in whatever step; no other card has a name or file by that revision */
	for (unsigned i = 0; i < 6; i++) {
		const int d = g7[i].id >= 0x095a;
		fw(g7[i].id, 0x210, 0, d ? "iwlwifi-7265D-29.ucode" : g7[i].file);
		fw(g7[i].id, 0x21f, 0xffffffff, d ? "iwlwifi-7265D-29.ucode" : g7[i].file);
		if (strcmp(iwl_dev_name(g7[i].id, 0x1550, 0x210, 0), d ? "Intel Wireless-AC 7265D" : g7[i].name)) {
			printf("FAIL name %04x revision 0x210\n", g7[i].id);
			fails++;
		}
	}
	name(0x2526, 0x0014, 0x105110, "Intel Wireless-AC 9260");
	name(0x02f0, 0x0034, 0x105110, "Intel Wireless-AC 9560");
	name(0x34f0, 0x00a4, 0x108110, "Intel Wireless-AC 9462");
	name(0x9df0, 0x0034, 0x105110, "Intel Wireless-AC 9560");
	name(0x9df0, 0x00a4, 0x108110, "Intel Wireless-AC 9462");
	name(0x31dc, 0x0064, 0x108110, "Intel Wireless-AC 9461");
	name(0xa370, 0x1552, 0x105110, "Killer Wireless-AC 1550i");
	printf("%s: device table and firmware names\n", fails ? "FAILED" : "ok");
	return fails != 0;
}
