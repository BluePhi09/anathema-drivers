/*
 * fake_card.h: an Intel card for the host tests that is only its registers (plain memory, ready bits set), with small
 * made-up firmware files, one per transport generation. Include after IwlBackend.cpp.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
struct FakeCard { const char *name; uint16_t device; uint32_t hwRev, rfId; };
static const FakeCard kCards[] = {
	{ "9260", 0x2526, 0x321, 0x105110 }, { "AX200", 0x2723, 0x340, 0x10a100 }, { "AX210", 0x2725, 0x420, 0x10d000 },
};

static uint8_t fakeFw[2048];
static uint32_t fakeFwLen;
static char fakeFwName[64];



static void fw32(uint32_t v) { memcpy(fakeFw + fakeFwLen, &v, 4); fakeFwLen += 4; }
static void fwTlv(uint32_t type, uint32_t len, uint32_t first) { fw32(type); fw32(len); fw32(first); memset(fakeFw + fakeFwLen, 0x5a, len - 4); fakeFwLen += len - 4; }

static void makeFirmware()
{
	memset(fakeFw, 0, sizeof fakeFw);
	fakeFwLen = 4; fw32(0x0a4c5749);
	fakeFwLen = 72; fw32(77);
	fakeFwLen = 88;
	fwTlv(19, 68, 0x1000); fwTlv(19, 8, IWL_SEP_CPU1_CPU2); fwTlv(19, 68, 0x2000); fwTlv(19, 8, IWL_SEP_PAGING);
	fwTlv(19, 68, 0x3000); fwTlv(19, 68, 0x4000);
	fwTlv(20, 68, 0x1000);          /* gen1: the INIT image */
	fwTlv(52, 64, 0);               /* gen3: the image loader */
	KIT_CHECK(fakeFwLen == 572, "firmware of %u bytes", fakeFwLen);
}

static IOPCIDevice *fakePci(const FakeCard &c)
{
	auto *p = new IOPCIDevice;
	p->configWrite16(kIOPCIConfigVendorID, 0x8086); p->configWrite16(kIOPCIConfigDeviceID, c.device);
	p->configWrite16(kIOPCIConfigSubSystemID, 0x14);
	static uint8_t regs[0x4000] __attribute__((aligned(4096)));
	kitRegs = regs; kitRegsLen = sizeof regs;
	memset(regs, 0, sizeof regs);
	auto set = [&](uint32_t r, uint32_t v) { memcpy(regs + r, &v, 4); };
	set(CSR_HW_REV, c.hwRev); set(CSR_HW_RF_ID, c.rfId);
	set(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY | CSR_GP_CNTRL_REG_FLAG_HW_RF_KILL_SW);
	set(CSR_MAC_ADDR0_OTP, 0x02112233); set(CSR_MAC_ADDR1_OTP, 0x4455);
	makeFirmware();
	iwl_fw_file_name(iwl_pci_lookup(c.device), c.hwRev, c.rfId, fakeFwName, sizeof fakeFwName);
	return p;
}

struct FakeClient : WiFiBackendClient {
	unsigned packets = 0, fatal = 0, downs = 0; uint32_t state = 0; int reason = 0; uint8_t last[4096]; size_t lastLen = 0;
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t s, int r) override { state = s; reason = r; downs += s == kLinkDown; }
	void wifiRxPacket(const uint8_t *f, size_t n) override { packets++; lastLen = n; memcpy(last, f, n < sizeof last ? n : sizeof last); }
	void wifiFatalError(int) override { fatal++; }
};

/* shared/fw_file.h: the files a driver without firmware in it reads from the disk */
extern "C" bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
extern "C" bool anx_fw_need(const char *const *, unsigned) { return true; }

/* the length is for makeFirmware()'s sections: 88 bytes of head, then what it writes */
extern "C" {
const struct anx_iwl_fw_image anx_iwl_fw_images[1] = { { fakeFwName, fakeFw, 572 } };
const unsigned int anx_iwl_fw_count = 1;
}
