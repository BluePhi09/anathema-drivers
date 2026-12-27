// Display modes, shared by the kext, the host tests and the vfio harness (no IOKit here).
#pragma once
#include <stdint.h>
#include <stddef.h>

// a display mode: the timing the link runs at, plus the source size scanned out of memory. For a scaled mode
// (src smaller than active) the pipe's panel fitter / scaler stretches the source to the native timing.
struct FBMode {
	uint32_t srcW, srcH;           // framebuffer size
	uint32_t pclkKHz;              // pixel clock of the timing
	uint16_t hActive, hBlank, hSyncOff, hSyncW;
	uint16_t vActive, vBlank, vSyncOff, vSyncW;
	uint8_t  hSyncPos, vSyncPos;   // sync polarity, 1 = positive
	uint8_t  scaled;               // 1: src != active, needs the pipe scaler
	uint8_t  preferred;            // 1: EDID preferred / boot mode
	uint8_t  sharp;                // 1: macOS draws everything at twice the size on it (kDisplayModeValidForHiResFlag)
	uint32_t refreshMilliHz() const {
		uint64_t t = (uint64_t)(hActive + hBlank) * (vActive + vBlank);
		return t ? (uint32_t)((uint64_t)pclkKHz * 1000000ULL / t) : 60000;
	}
};

#define FB_MAX_MODES 64
