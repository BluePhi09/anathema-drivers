/* AnathemaWiFi, stage 1: find an Intel Wi-Fi card, read what silicon and radio it has, and publish
 * that in the registry. It does not load firmware or create a network interface yet
 * (tools/m27/drivers/WIFI.md has the stages). */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>

#define CSR_HW_REV   0x028
#define CSR_HW_RF_ID 0x09c

class AnathemaWiFi : public IOService
{
	OSDeclareDefaultStructors(AnathemaWiFi)
public:
	bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(AnathemaWiFi, IOService)

static const struct { uint16_t id; const char *name; const char *family; } chips[] = {
	{ 0x08b1, "Wireless-AC 7260", "7000" }, { 0x08b2, "Wireless-AC 7260", "7000" },
	{ 0x095a, "Wireless-AC 7265", "7000" }, { 0x095b, "Wireless-AC 7265", "7000" },
	{ 0x24f3, "Wireless-AC 8260", "8000" }, { 0x24fd, "Wireless-AC 8265", "8000" },
	{ 0x2526, "Wireless-AC 9260", "9000" }, { 0x9df0, "Wireless-AC 9462/9560", "9000" },
	{ 0xa370, "Wireless-AC 9462/9560", "9000" }, { 0x31dc, "Wireless-AC 9462/9560", "9000" },
	{ 0x30dc, "Wireless-AC 9462/9560", "9000" },
	{ 0x2723, "Wi-Fi 6 AX200", "22000" }, { 0x02f0, "Wi-Fi 6 AX201", "22000" },
	{ 0x06f0, "Wi-Fi 6 AX201", "22000" }, { 0x34f0, "Wi-Fi 6 AX201", "22000" },
	{ 0x3df0, "Wi-Fi 6 AX201", "22000" }, { 0x43f0, "Wi-Fi 6 AX201", "22000" },
	{ 0x4df0, "Wi-Fi 6 AX201", "22000" }, { 0xa0f0, "Wi-Fi 6 AX201", "22000" },
	{ 0x2725, "Wi-Fi 6E AX210", "AX210" }, { 0x51f0, "Wi-Fi 6E AX211", "AX210" },
	{ 0x51f1, "Wi-Fi 6E AX211", "AX210" }, { 0x54f0, "Wi-Fi 6E AX211", "AX210" },
	{ 0x7a70, "Wi-Fi 6E AX211", "AX210" }, { 0x7af0, "Wi-Fi 6E AX211", "AX210" },
};

bool AnathemaWiFi::start(IOService *provider)
{
	if (!IOService::start(provider))
		return false;
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci)
		return false;

	uint16_t dev = pci->configRead16(kIOPCIConfigDeviceID);
	const char *name = "unknown device", *family = "?";
	for (unsigned i = 0; i < sizeof(chips) / sizeof(chips[0]); i++)
		if (pci->configRead16(kIOPCIConfigVendorID) == 0x8086 && chips[i].id == dev) {
			name = chips[i].name;
			family = chips[i].family;
		}

	pci->setMemoryEnable(true);
	IOMemoryMap *map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	if (!map || map->getLength() < 0x1000) {
		IOLog("AnathemaWiFi: %s (%04x): no usable BAR0\n", name, dev);
		OSSafeReleaseNULL(map);
		return false;
	}
	volatile uint8_t *regs = (volatile uint8_t *)map->getVirtualAddress();
	uint32_t rev = *(volatile uint32_t *)(regs + CSR_HW_REV);
	uint32_t rf = *(volatile uint32_t *)(regs + CSR_HW_RF_ID);
	map->release();

	IOLog("AnathemaWiFi: %s (%04x) hw_rev=0x%08x rf_id=0x%08x\n", name, dev, rev, rf);
	setProperty("Chip", name);
	setProperty("Family", family);
	setProperty("HardwareRevision", rev, 32);
	setProperty("RadioID", rf, 32);
	registerService();
	return true;
}
