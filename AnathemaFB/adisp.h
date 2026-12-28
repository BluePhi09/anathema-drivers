// SPDX-License-Identifier: MIT
// adisp: AMD display output as portable code, the counterpart of idisp for Intel: no IOKit and no OS calls. The kext, the
// host test (adisp_test.cpp) and a Linux vfio program give it register access and a delay through ADIO.
// So far: takes over the one output the firmware lit (reads only), flips its plane to another picture and back, and tells
// from the display block itself what is on the screen: the address in use, the frame counter, underflow, the CRC.
// It sets no timing, no clock and no link. DCN 2.1 only (Renoir, Lucienne, Cezanne, Barcelo).
// Register numbers: AMD's dcn_2_1_0_offset.h and dcn_2_1_0_sh_mask.h (MIT, Copyright (C) 2019 Advanced Micro Devices, Inc.).
#pragma once
#include "fbmode.h"

struct ADIO {
	void *ctx;
	uint32_t (*rd)(void *ctx, uint32_t dword);            // a dword offset in the register BAR (BAR5)
	void (*wr)(void *ctx, uint32_t dword, uint32_t val);
	void (*delay)(void *ctx, uint32_t us);
};

struct ADisp {
	ADIO io;
	uint32_t base;            // the display block's segment 2, from IP discovery (Cezanne: 0x34c0)
	int pipe;                 // HUBP and OTG 0..3
	FBMode mode;              // the firmware's timing; pclkKHz only after adMeasure
	uint32_t measuredKHz;     // what adMeasure counted, also where it took the firmware's number
	uint32_t strideBytes;
	uint64_t fwAddr;          // the firmware's picture, address as the GPU sees it
	uint32_t fwFlip;          // its FLIP_CONTROL
	uint32_t fwLamp;          // the backlight's switch as the firmware left it (PWRSEQ_CNTL)
	uint64_t shown;           // asked for last
	bool taken;               // adTakeOver went well
	bool dead;                // gone, or doesn't do what it is told: no more writes
};

enum ADResult { kADOk = 0, kADGone, kADNoPicture, kADNotPlain, kADStuck, kADBusy, kADBadArg };

ADResult adTakeOver(ADisp *d);                                  // writes nothing. d->io and d->base are set by the caller
ADResult adMeasure(ADisp *d, uint64_t (*nowUs)(void *ctx));     // the refresh rate: counted frames, and the firmware's pixel clock if it fits them. Sets mode.pclkKHz
ADResult adFlip(ADisp *d, uint64_t addr);                       // at the next vertical blank. kADBusy: the last one isn't through
bool adFlipDone(ADisp *d);                                      // the asked for picture is the one being scanned out
bool adSteady(ADisp *d);                                        // no flip under way, and the registers that tell of flips give sense
ADResult adFlipWait(ADisp *d, uint32_t us);                     // kADStuck: went back to the firmware's picture, dead
void adHome(ADisp *d);                                          // the firmware's picture again
struct ADState { uint64_t inUse; uint32_t frame; bool blank, running, underflow; };
ADResult adState(ADisp *d, ADState *s);
void adUnderflowClear(ADisp *d);
bool adLamp(ADisp *d, bool on);                                 // the backlight off, or as the firmware had it. The level isn't touched. false: not done, ask again
bool adLampLeft(ADisp *d);                                      // the backlight is off the way adLamp leaves it, not the way a reset or the firmware does
ADResult adCrc(ADisp *d, uint32_t *rg, uint32_t *b);            // of a whole frame as it leaves for the encoder
