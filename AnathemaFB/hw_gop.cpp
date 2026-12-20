// A real PC's screen as the firmware left it (boot-arg anfbgop=1, AMD Strix Point only so far): the GOP framebuffer,
// one mode, no register touched. It exists so IOPresentment finds an IOFramebuffer that is not IONDRVFramebuffer; the
// picture still gets there by the display pipe's copy. AnathemaRadeon drives the same PCI device's engines and keeps
// its own match category.
#include <IOKit/IOPlatformExpert.h>
#include <pexpert/pexpert.h>
#include "hw.h"

bool gopProbe(FBHW *h)
{
	uint32_t on = 0;
	if (!PE_parse_boot_argn("anfbgop", &on, sizeof on) || !on) return false;
	PE_Video v = {};
	if (IOService::getPlatform()->getConsoleInfo(&v) != kIOReturnSuccess) return false;
	uint64_t a = (uint64_t)v.v_baseAddr & ~3ULL;   // the low bits are flags
	uint32_t w = (uint32_t)v.v_width, ht = (uint32_t)v.v_height, row = (uint32_t)v.v_rowBytes;
	if (!a || a >= 0xffff800000000000ULL || v.v_depth != 32 || !w || !ht || row < w * 4) {
		FB_LOG("gop: no usable firmware screen (%ux%u, %u bytes/row, depth %u)", w, ht, row, (unsigned)v.v_depth);
		return false;
	}
	h->apertureBase = a;
	h->apertureLen = (uint64_t)row * ht;
	h->surfOffset = 0;
	h->surfMax = h->apertureLen;
	h->stride = row;
	FBMode m = {};
	m.hActive = m.srcW = w;
	m.vActive = m.srcH = ht;
	m.preferred = 1;
	m.hBlank = (uint16_t)(w / 5); m.vBlank = (uint16_t)(ht / 25 + 3);
	m.pclkKHz = (uint32_t)((uint64_t)(w + m.hBlank) * (ht + m.vBlank) * 60 / 1000);
	h->native = h->modes[0] = m;
	h->modeCount = 1;
	h->curMode = 0;
	FB_LOG("gop: %ux%u, %u bytes/row at 0x%llx", w, ht, row, (unsigned long long)a);
	return true;
}
