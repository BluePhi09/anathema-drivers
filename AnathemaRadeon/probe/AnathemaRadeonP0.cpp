// SPDX-License-Identifier: MIT
// AnathemaRadeonP0: first step towards an AMD Radeon driver (P0). Matches every AMD display-class
// PCI function, reads what amdgpu reads before it initialises anything, logs it and publishes it as properties:
// PCI ids, BARs, VRAM size, the IP discovery table (block versions), the firmware files amdgpu would request and the
// VBIOS from ACPI VFCT. It never initialises the GPU and keeps no mapping after start().
//
// Writes: none by default. BAR5 is mapped read-only and the table is read through the BAR0 aperture when it lies inside.
// boot-arg radeonprobe=mmindex additionally allows the MM_INDEX/MM_DATA window (two index registers, restored
// afterwards), which is how amdgpu itself reads the table (amdgpu_device_mm_access); radeonprobe=off skips everything.
// Only IOService/IORegistry calls, no IOPCIDevice virtuals: the ids come from the nub's properties, the BARs by tag.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>

extern "C" {
#include "radeon_probe.h"
#ifndef RADEON_P0_APERTURE_ONLY
// ACPICA inside AppleACPIPlatform (exported); the pointer stays owned by ACPICA
uint32_t AcpiGetTable(char *signature, uint32_t instance, void **table);
#endif
}

#define LOG(fmt, ...) IOLog("AnathemaRadeonP0: " fmt "\n", ##__VA_ARGS__)

class AnathemaRadeonP0 : public IOService {
	OSDeclareDefaultStructors(AnathemaRadeonP0)
public:
	bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(AnathemaRadeonP0, IOService)

namespace {
struct Regs {
	volatile UInt32 *base;
	UInt32 dwords;
	IODeviceMemory *bar0mem;  // not mapped as a whole; aper() maps the one window it needs
};

UInt32 prop32(IOService *s, const char *key)
{
	OSData *d = OSDynamicCast(OSData, s->getProperty(key));
	UInt32 v = 0;
	if (d && d->getLength() >= 4) memcpy(&v, d->getBytesNoCopy(), 4);
	return v;
}

uint32_t rd(void *c, uint32_t reg)
{
	Regs *r = (Regs *)c;
	return reg < r->dwords ? r->base[reg] : ~0u;
}

#ifndef RADEON_P0_APERTURE_ONLY
void wr(void *c, uint32_t reg, uint32_t v)
{
	Regs *r = (Regs *)c;
	if (reg < r->dwords) r->base[reg] = v;
}
#endif

void sleepms(void *, unsigned ms) { IOSleep(ms); }

int aper(void *c, uint64_t pos, uint8_t *buf, size_t len)
{
	Regs *r = (Regs *)c;
	if (!r->bar0mem) return -1;
	const uint64_t size = r->bar0mem->getLength();
	if (pos > size || len > size - pos) return -1;
	IOMemoryMap *m = r->bar0mem->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly, pos, len);
	if (!m) return -1;
	volatile UInt32 *p = (volatile UInt32 *)m->getVirtualAddress();
	if (!p || m->getLength() < len) { m->release(); return -1; }
	for (size_t i = 0; i < len / 4; i++) {
		UInt32 v = p[i];
		memcpy(buf + 4 * i, &v, 4);
	}
	m->release();
	return 0;
}

IODeviceMemory *barMemory(IOService *pci, UInt8 reg)
{
	for (UInt32 i = 0; i < pci->getDeviceMemoryCount(); i++) {
		IODeviceMemory *m = pci->getDeviceMemoryWithIndex(i);
		if (m && (m->getTag() & 0xff) == reg) return m;  // tag = Open Firmware phys.hi, low byte = BAR register
	}
	return nullptr;
}

struct FwCtx { OSArray *list; char line[160]; size_t at; };

void fwOne(void *c, const char *block, const char *file)
{
	FwCtx *f = (FwCtx *)c;
	char s[64];
	snprintf(s, sizeof(s), "amdgpu/%s.bin", file);
	if (f->list) {
		if (OSString *o = OSString::withCString(s)) { f->list->setObject(o); o->release(); }
	}
	int n = snprintf(f->line + f->at, sizeof(f->line) - f->at, " %s", file);
	if (n > 0 && f->at + n < sizeof(f->line) - 1) f->at += n;
	else {
		LOG("  fw%s", f->line);
		n = snprintf(f->line, sizeof(f->line), " %s", file);
		f->at = n > 0 && (size_t)n < sizeof(f->line) ? (size_t)n : 0;
	}
	(void)block;
}
} // namespace

bool AnathemaRadeonP0::start(IOService *provider)
{
	if (!IOService::start(provider)) return false;
	char arg[16] = "";
	PE_parse_boot_argn("radeonprobe", arg, sizeof(arg));
	if (!strncmp(arg, "off", sizeof(arg))) return false;
#ifdef RADEON_P0_APERTURE_ONLY
	constexpr bool allowIndex = false, bar2 = false;
	constexpr auto writeReg = nullptr;
#else
	bool allowIndex = !strncmp(arg, "mmindex", sizeof(arg));
	// bar2: registers from BAR2 (amdgpu's layout before Bonaire); only so QEMU's ati-vga runs the read path, read-only
	bool bar2 = !strncmp(arg, "bar2", sizeof(arg));
	auto writeReg = allowIndex ? wr : nullptr;
#endif

	UInt32 vendor = prop32(provider, "vendor-id") & 0xffff, device = prop32(provider, "device-id") & 0xffff;
	UInt32 rev = prop32(provider, "revision-id") & 0xff, cls = prop32(provider, "class-code");
	UInt32 ssid = prop32(provider, "subsystem-id") & 0xffff, ssvid = prop32(provider, "subsystem-vendor-id") & 0xffff;
	UInt32 hi = prop32(provider, "reg");  // Open Firmware phys.hi: bus << 16 | dev << 11 | fn << 8
	UInt32 bus = (hi >> 16) & 0xff, dev = (hi >> 11) & 0x1f, fn = (hi >> 8) & 7;
	LOG("%02x:%02x.%x %04x:%04x rev %02x class %06x subsys %04x:%04x, %u BARs, mode %s", bus, dev, fn, vendor, device, rev,
	    cls, ssvid, ssid, provider->getDeviceMemoryCount(), allowIndex ? "mmindex" : bar2 ? "read-only, registers in BAR2 (test)" : "read-only");
	char s[200];
	for (UInt32 i = 0; i < provider->getDeviceMemoryCount(); i++) {
		IODeviceMemory *m = provider->getDeviceMemoryWithIndex(i);
		if (m) LOG("  BAR 0x%02x: 0x%llx, %llu KiB", (unsigned)(m->getTag() & 0xff), (unsigned long long)m->getPhysicalAddress(),
		           (unsigned long long)m->getLength() >> 10);
	}
	snprintf(s, sizeof(s), "%04x:%04x rev %02x at %02x:%02x.%x", vendor, device, rev, bus, dev, fn);
	setProperty("PCIDevice", s);

	// amdgpu: registers in BAR5 from Bonaire (GFX7) on, BAR2 before; P0 only reads GFX9+ discovery, so BAR5 or nothing
	IODeviceMemory *m5 = barMemory(provider, bar2 ? 0x18 : 0x24);
	if (!m5) {
		LOG("no BAR5 (register BAR of GFX7+): not a GPU this probe reads, detaching");
		return false;
	}
	IOMemoryMap *mmio = m5->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | (allowIndex ? 0 : kIOMapReadOnly));
	if (!mmio) {
		LOG("BAR5 map failed, detaching");
		return false;
	}
	Regs regs = { (volatile UInt32 *)mmio->getVirtualAddress(), (UInt32)(mmio->getLength() / 4), barMemory(provider, 0x10) };
	if (!regs.base || !regs.dwords) { mmio->release(); return false; }
	rp_mmio ops = { &regs, rd, writeReg, aper, sleepms, allowIndex };

	uint8_t *bin = (uint8_t *)IOMalloc(RP_DISCOVERY_TMR_SIZE);
	rp_result *res = (rp_result *)IOMalloc(sizeof(rp_result));
	uint32_t mb = 0, msg = 0;
	char err[120] = "";
	if (!bin || !res) snprintf(err, sizeof(err), "discovery allocation failed");
	int src = bin && res ? rp_read_discovery(&ops, bin, RP_DISCOVERY_TMR_SIZE, &mb, &msg, err, sizeof(err)) : -12;
	uint32_t discv = rd(&regs, RP_mmIP_DISCOVERY_VERSION);
	int r = src > 0 ? rp_parse_discovery(bin, RP_DISCOVERY_TMR_SIZE, res, err, sizeof(err)) : src;
	rp_mp0 mp{};
	bool sample = !r && src == RP_SRC_APERTURE && !bar2 && !strncmp(arg, "mp0", sizeof(arg));
	int status = sample ? rp_xtx_mp0(&ops, regs.dwords, vendor, device, res, &mp) : -22;
	rp_dcn_snapshot snap{};
	bool dcn = !r && src == RP_SRC_APERTURE && !bar2 && !strncmp(arg, "dcn32", sizeof(arg));
	int ds = dcn ? rp_xtx_snapshot(&ops, regs.dwords, vendor, device, res, &snap) : -22;
	mmio->release();  // nothing below touches the GPU
	if (dcn && !ds) {
		const rp_display &display = snap.masks;
		for (unsigned i = 0; i < 4; ++i)
			LOG("DCN32 pipe%u OTG=0x%08x HUBP=0x%08x", i, snap.otg[i], snap.hubp[i]);
		for (unsigned i = 0; i < 5; ++i)
			LOG("DCN32 HPD%u STATUS=0x%08x CONTROL=0x%08x", i, snap.hpd_status[i], snap.hpd_control[i]);
		LOG("DCN32 timing %#x blank %#x HPD enabled %#x sense %#x delayed %#x",
		    display.timing, display.blank, display.enabled, display.sense, display.delayed);
	} else if (dcn) LOG("DCN32 snapshot unavailable (%d)", ds);
	if (sample && !status) {
		setProperty("MP0C2PMSG35", mp.boot, 32);
		setProperty("MP0C2PMSG81", mp.counter, 32);
		LOG("MP0 C2PMSG_35 0x%08x, C2PMSG_81 0x%08x", mp.boot, mp.counter);
	} else if (sample) LOG("MP0 snapshot unavailable (%d)", status);
	LOG("VRAM %u MiB (RCC_CONFIG_MEMSIZE), C2PMSG_33 0x%08x, IP_DISCOVERY_VERSION 0x%08x", mb, msg, discv);
	setProperty("VRAMMiB", mb, 32);
	if (src <= 0) LOG("discovery table not read (%d): %s", src, err);
	else if (r) LOG("discovery table via %s rejected (%d): %s", src == RP_SRC_APERTURE ? "BAR0" : "MM_INDEX", r, err);
	else {
		LOG("discovery table via %s: binary v%u.%u, %u bytes, ip table v%u, %u die(s), %d blocks", src == RP_SRC_APERTURE ? "BAR0" : "MM_INDEX",
		    res->bin_major, res->bin_minor, res->bin_size, res->ip_version, res->num_dies, res->count);
		OSArray *ips = OSArray::withCapacity(res->count);
		for (int i = 0; i < res->count; i++) {
			const rp_block *b = &res->block[i];
			snprintf(s, sizeof(s), "%s(%u) die%u #%u %u.%u.%u var %u sub %u harvest %u base 0x%x/%u", rp_hw_name(b->hw_id), b->hw_id,
			         b->die, b->instance, b->major, b->minor, b->revision, b->variant, b->subrev, b->harvest, b->base0, b->num_base);
			LOG("  %s", s);
			if (ips) {
				if (OSString *o = OSString::withCString(s)) { ips->setObject(o); o->release(); }
			}
		}
		if (ips) { setProperty("IPDiscovery", ips); ips->release(); }
		static const struct { unsigned id; const char *n; } key[] = { {11, "GC"}, {271, "DCN"}, {255, "PSP"}, {1, "SMU"},
		                                                              {42, "SDMA"}, {12, "VCN"}, {21, "VPE"}, {108, "NBIF"} };
		int at = 0;
		s[0] = 0;
		for (auto &k : key) {
			int v = rp_version(res, k.id);
			if (v < 0) continue;
			int written = snprintf(s + at, sizeof(s) - at, "%s %d.%d.%d ", k.n, v >> 16, (v >> 8) & 0xff, v & 0xff);
			if (written < 0 || (size_t)written >= sizeof(s) - at) break;
			at += written;
		}
		LOG("versions: %s", s);
		setProperty("Versions", s);
		FwCtx f = { OSArray::withCapacity(16), "", 0 };
		int n = rp_firmware(res, fwOne, &f);
		if (f.at) LOG("  fw%s", f.line);
		LOG("firmware: %d files amdgpu would request (gc/psp/smu/sdma/vcn/vpe by IP version, dcn by DMUB table)", n);
		if (f.list) { setProperty("Firmware", f.list); f.list->release(); }
	}

#ifdef RADEON_P0_APERTURE_ONLY
	setProperty("ProbeMode", "aperture-only");
#else
	// VBIOS: ACPI VFCT through ACPICA in AppleACPIPlatform, the same call as amdgpu_acpi_vfct_bios (acpi_get_table)
	void *vfct = nullptr;
	uint32_t st = AcpiGetTable((char *)"VFCT", 1, &vfct);
	if (st || !vfct) LOG("VFCT: no table (ACPI status 0x%x)", st);
	else {
		uint32_t tlen; memcpy(&tlen, (uint8_t *)vfct + 4, 4);
		const uint8_t *img; uint32_t len;
		int v = rp_vfct_find((const uint8_t *)vfct, tlen, bus, dev, fn, vendor, device, &img, &len);
		if (v) LOG("VFCT: %u bytes, no image for this function (%d)", tlen, v);
		else {
			snprintf(s, sizeof(s), "VFCT %u bytes, ATOM %s, fnv1a 0x%08x", len, rp_atom_valid(img, len) ? "ok" : "INVALID", rp_fnv1a(img, len));
			LOG("VBIOS: %s", s);
			setProperty("VBIOS", s);
		}
	}
#endif
	if (bin) IOFree(bin, RP_DISCOVERY_TMR_SIZE);
	if (res) IOFree(res, sizeof(rp_result));
	setProperty("Result", src > 0 && !r ? "ok" : err);
	registerService();
	return true;
}
