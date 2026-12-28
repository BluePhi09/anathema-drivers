// SPDX-License-Identifier: MIT
// The interface is Anathema's own; idisp.cpp behind it is ported from Linux's i915 (MIT, Intel Corporation), notice there.
//
// idisp: Intel display output as portable code: finds the output the firmware lit, reads its EDID, computes and sets
// modes (PLL, DDI, DisplayPort training, watermarks), turns the output off and on, and handles vblank and hot plug
// interrupts. No IOKit and no OS calls: the kext (hw_intel.cpp), the host tests (idisp_test.cpp) and the Linux vfio
// harness (harness/) give it register access and a delay through IDIO. It knows nothing of a 3D driver: whoever owns
// the GGTT maps the pages of a surface and hands over its graphics address, and learns about vblanks from idIrq().
//
// Haswell is complete. Gen9 (Skylake .. Comet Lake) keeps the firmware's timing (idCanSetModes() is false): its tables and
// PLL maths (idisp_gen9.h) are not used yet. idisp_gen9.cpp turns its output off and on again for a sleeping display, with
// the clocks and power wells left running. NOT TESTED on hardware, so only after idGen9Arm(), which the kext asks for by flag.
#pragma once
#include "fbmode.h"

enum IDGen { kIDHaswell = 0, kIDGen9 };
enum IDLink { kIDHDMI = 0, kIDDVI = 1, kIDDP = 2, kIDMST = 3, kIDFDI = 4 };   // TRANS_DDI_FUNC_CTL's mode field

struct IDIO {
	void *ctx;
	uint32_t (*rd)(void *ctx, uint32_t reg);
	void (*wr)(void *ctx, uint32_t reg, uint32_t val);
	void (*delay)(void *ctx, uint32_t us);
	void (*log)(void *ctx, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
};

// what the monitor says about itself (EDID, for DisplayPort also DPCD)
struct IDSink {
	uint8_t  edid[512];        // up to 4 blocks; behind edidLen all 0
	uint32_t edidLen;
	bool     hdmi;             // has an HDMI vendor block: AVI infoframes and up to maxTMDS
	bool     fullRangeSel;     // takes the quantization range from the AVI infoframe
	uint32_t maxTMDSkHz;       // what the monitor (and the adapter) takes
	bool     hdmi2;            // says it takes more than HDMI 1.4 has: knows the video codes above 64
	bool     otherPin;         // the EDID answered on another port's DDC pins: maybe another monitor's
	uint8_t  dpcd[16];         // DisplayPort receiver capabilities, dpcd[0] = 0: none read
	uint8_t  pin;              // the DDC pins the EDID came over, 0: none
};

// a surface to scan out: XRGB8888, linear, in the GGTT
struct IDSurface { uint32_t ggtt, stride; };

// everything a mode set writes. Computed for a mode, or read back from what the firmware programmed, so that going
// back to the firmware's mode is the same code with other numbers.
struct IDState {
	uint32_t pclkKHz;                 // as the PLL really makes it
	uint32_t pll;                     // WRPLL_CTL value (HDMI, DVI)
	uint32_t clkSel;                  // PORT_CLK_SEL value
	uint32_t htotal, hblank, hsync, vtotal, vblank, vsync, pipesrc, mult;
	uint32_t funcCtl;                 // TRANS_DDI_FUNC_CTL
	uint32_t conf;                    // TRANSCONF without the enable bits
	uint32_t dataM, dataN, linkM, linkN, msa;
	uint32_t bufCtl, dpTpCtl;
	uint32_t trans[20];               // DDI_BUF_TRANS of the port
	uint32_t rateKHz, lanes;          // DisplayPort link: symbol clock, lane count
	bool     enhanced;
	uint32_t pfCtl, pfPos, pfSize;
	uint32_t planeCtl, planeStride, planeSurf, planeLinOff, planeOff;
	uint32_t wmPipe, wmLP[3], wmSpr[3], linetime;
	uint32_t dipCtl, avi[8];
};

// Gen9: every register of the running output, as read before it goes off (idisp_gen9.cpp has the list)
const uint32_t kIDGen9Regs = 180;
struct IDGen9Out {
	bool armed;                       // idGen9Arm(): this output can be switched
	bool silent;                      // the monitor didn't answer the last time: said once
	uint8_t offFails;                 // the pipe didn't stop: after two the output is left on
	uint8_t onFails;                  // since it last came on
	uint32_t v[kIDGen9Regs];
};

const uint32_t kIDOuts = 3;        // outputs driven at once: both have three pipes. Gen9 has a PLL for each beside the display clock's,
                                   // Haswell two for HDMI and DVI and one for all of DisplayPort

struct IDisp;
// what the chip has once, however many outputs run. The first output (its lead) holds it for the others
struct IDChip {
	IDIO io;
	IDGen gen;
	bool ultULX;                      // Haswell ULT/ULX: other PLL references, lower limits: not proven, not set
	uint32_t cdclkKHz;
	uint32_t cdclkSeen;               // Gen9: the rate it last ran at, for a start after a sleep that lost it
	uint16_t memLat[5];               // memory latency per watermark level, 0.1 us
	int pipes;                        // how many were running at the start
	IDisp *out[kIDOuts];              // all outputs, by their number, once there is more than one (idJoin); else empty
	uint32_t ctrl2;                   // Gen9 with several outputs: DPLL_CTRL2 as it should be, a word with bits of every port
	bool sagvOff;                     // Gen9: the memory's clock is told not to change while more than one pipe runs
	bool sagvNone;                    // the power controller doesn't know that request
	uint32_t irqBits;                 // enabled interrupt bits: DEIMR
	uint32_t hpdFor;                  // the pipes whose output wants the sockets' interrupt
	uint32_t irqHpd;                  // the sockets whose hot plug interrupt is on, as a mask (IDPlug)
	uint32_t plugSeen;                // sockets with an event nobody has looked at yet
	uint32_t irqs, irqsLooked;     // interrupts taken, and how many at the last idIrqCheck()
	uint32_t irqSaw[6];            // what idIrqCheck() found wrong: master, mask, enable, event of the pipe; mask, enable of the sockets
	uint64_t irqSince;             // a cause that doesn't clear: events since then (ms), too many a second turn the interrupt off
	uint32_t irqCount, irqAll;     // the display's, and all of them
	bool irqOff;
	uint8_t gtOff, gtPause;        // the 3D part is off after a storm: seconds until it gets another try, and how long the last pause was
	void (*gt)(void *ctx);            // the 3D driver's part of the interrupt: idIrq() calls it with the master bit off
	void *gtCtx;
	uint32_t gtIer;                // Gen9: the 3D driver's own enable word, kept while its part is off
};

// One output. Alone (lead nullptr) it is its own chip. A further one has the first as lead: what idChip() gives is
// the only true copy then, and its own IDChip part is worthless but for io, gen and ultULX, which never change
struct IDisp : IDChip {
	IDisp *lead;
	uint32_t num;                     // its place in IDChip::out; pipe, transcoder and Gen9's PLL and share of the data buffer follow from it
	int pipe, trans, ddi, link;       // the output found: pipe 0..2, transcoder 0..2 or 3 (eDP), port 0..4 (A..E)
	int wrpll;                        // the WRPLL it would like to use, 0 or 1; IDState::clkSel says which it has (pickPll)
	uint32_t lanesKeep;               // DDI_BUF_CTL bits of the board: lane reversal, DDI A's 4 lanes
	FBMode fwMode;
	IDState fw;                       // as the firmware left it
	IDState cur;                      // running now
	IDSink sink;
	IDGen9Out g9;
	bool on;
	bool underrun;                    // the FIFO ran empty in the frames after the last mode set
	bool dead;                        // the clock went away under a running pipe and doesn't come back: hands off
	bool cold;                        // nothing was running: no firmware mode to go back to
	bool asleep;                      // Gen9: idResume() is still due, the chip didn't answer it or not rightly. Every mode tries it first
	bool tight;                       // this output can't run beside the others, for want of memory speed or a PLL: said once
	bool cursor;                      // watermarks cover a 64 pixel cursor
	uint32_t dry;                  // Gen9: frames in which the FIFO ran empty, counted while vblanks are told
};

inline IDChip *idChip(IDisp *d) { return d->lead ? d->lead : d; }
inline const IDChip *idChip(const IDisp *d) { return d->lead ? d->lead : d; }

enum { kIDEvVblank = 1, kIDEvHotplug = 2, kIDEvUnderrun = 4, kIDEvStorm = 8, kIDEvGTStorm = 16, kIDEvVblank2 = 32 };
inline uint32_t idEvVblank(uint32_t num) { return num ? (uint32_t)kIDEvVblank2 << (num - 1) : (uint32_t)kIDEvVblank; }     // output num's

// ---- which socket has a monitor now, per generation. Sockets are a mask: bit n = port n (1 = B, 2 = C, 3 = D), as in ddi
struct IDPlug {
	uint32_t (*live)(IDisp *d);                 // sockets with something in them now. Reads only
	void     (*watch)(IDisp *d, uint32_t on);   // detection and its interrupt on at exactly these sockets, old events cleared; 0: off.
	                                            // Called with the chip's master interrupt off, and leaves that bit alone
	uint32_t (*event)(IDisp *d);                // in the interrupt: sockets that changed since, acknowledged. 0: none
};
const IDPlug *idPlug(const IDisp *d);           // nullptr: not known, the socket found at the start counts as plugged for ever
const uint32_t kIDSockets = 0xe;

// ---- pure maths (unit tested against i915's values)
struct IDPll { uint32_t ctl, kHz; };
bool idHswWrpll(uint32_t clockHz, IDPll *out, uint32_t maxPpm = 5000);
struct IDWm { uint32_t pipe, lp[3]; };
void idHswWatermarks(uint32_t pclkKHz, uint32_t htotal, uint32_t width, const uint16_t lat[5], bool cursor, IDWm *out);
void idHswLatencies(uint32_t sskpdLo, uint32_t sskpdHi, uint16_t lat[5]);
struct IDDpLink { uint32_t rateKHz, lanes; };
bool idDpPick(uint32_t pclkKHz, uint32_t maxRateKHz, uint32_t maxLanes, uint32_t skip, IDDpLink *out);
void idDpMN(uint32_t pclkKHz, const IDDpLink &l, uint32_t *dataM, uint32_t *dataN, uint32_t *linkM, uint32_t *linkN);
void idAviInfoframe(const FBMode &m, uint8_t vic, bool fullRangeSel, uint32_t dw[8]);

// ---- EDID (idisp_edid.cpp)
struct IDEdidWork { uint32_t room[128 * 7]; };     // shared/edid_modes.h's list, too large for a kernel stack
uint32_t idEdidModes(const uint8_t *e, uint32_t len, FBMode *out, uint32_t max, IDEdidWork *w);   // every progressive mode, preferred first
#ifndef KERNEL
inline uint32_t idEdidModes(const uint8_t *e, uint32_t len, FBMode *out, uint32_t max) { IDEdidWork w; return idEdidModes(e, len, out, max, &w); }
#endif
bool idEdidFirst(const uint8_t *e, uint32_t len, uint32_t *width, uint32_t *height);             // the size of the preferred one
uint8_t idAviVic(const IDSink &s, uint8_t vic);                                    // the code the AVI infoframe may name to this monitor
void idEdidSink(IDSink *s);
uint8_t idVic(const FBMode &m);                                                    // CTA-861 code, 0: none

// ---- the output
bool idProbe(IDisp *d);                    // finds the running output, reads its state back; writes nothing
bool idColdStart(IDisp *d);                // no usable output runs (after another driver, passthrough, or no monitor was on): turns
                                           // off what is half on, finds a port with a monitor and reads it; no mode is set yet.
                                           // true with sink.edidLen 0: no monitor now. false: the chip can't be used
bool idJoin(IDisp *d, IDisp *lead);        // d becomes the chip's next output, without a monitor. Gen9: only after idColdStart(lead)
                                           // and before its first mode. Haswell: whenever idCanSetModes(lead), also beside the firmware's
                                           // picture. false: this chip drives one. Calls for outputs of one chip must not overlap,
                                           // idIrq() excepted
bool idFwOnly(IDisp *d, IDisp *work);      // Haswell, the firmware lit several monitors, and d is one of them with its EDID read: the others
                                           // go off if all could be ours, and idCanSetModes(d) can be true. false: nothing has changed on
                                           // screen, or one of them didn't go off. work: room for one more
void idDetect(IDisp *d);                   // Haswell beside the firmware's picture: idPlugged() right from here on; waits 0.1 s
uint32_t idTaken(const IDisp *d);          // the sockets whose monitor another output has, as a mask
void idDrop(IDisp *d);                     // its monitor is gone for good: the socket is free for any output
bool idAnswers(IDisp *d);                      // the sockets' register can be read
bool idResume(IDisp *d);                   // before idSetPower(true) out of a system sleep: clocks and wells may be gone
uint32_t idPlugged(IDisp *d);              // the sockets with something in them now, as a mask
bool idFindMonitor(IDisp *d, uint32_t sockets);   // the first of these with a monitor that says what it is: ddi, link and sink are
                                           // its. For a copy of the output while that still runs elsewhere; false: d as before
bool idLinkLost(IDisp *d);                 // the DisplayPort monitor says that it has no link any more. Changes nothing
void idTake(IDisp *d, const IDisp *found); // the output, off, goes to the socket found. The firmware's mode belonged to another monitor: gone
void idAllOff(IDisp *d);                   // every pipe, port B..D and their PLLs off, whoever set them
bool idReadSink(IDisp *d);                 // EDID, adapter, DPCD
bool idCanSetModes(const IDisp *d);        // false: firmware timing only (eDP, FDI, MST, ULT, Gen9 with a firmware picture,
                                           // two pipes running, no certain EDID)
bool idModeOK(const IDisp *d, const FBMode &m);
bool idCompute(const IDisp *d, const FBMode &m, const IDSurface &s, IDState *out);
bool idSetMode(IDisp *d, IDState *s);      // false: the output didn't run and the firmware's mode is back
bool idRestoreFirmware(IDisp *d);
bool idRunning(IDisp *d, uint32_t *milliHz);   // the frame counter moves; measures the refresh rate
bool idSetPower(IDisp *d, bool on);         // false: came back with the firmware's mode and surface
bool idGen9Arm(IDisp *d);                  // Gen9: may idSetPower() switch this output? Only reads. false: says why
// Gen9, the firmware's picture for a start of our own: idFwKeep(), idColdStart(), and idFwBack() if nothing comes of that
bool idFwKeep(IDisp *d, IDisp *was);       // is that picture one we could bring back, and does its monitor say what it is? Changes
                                           // nothing on screen. true: `was` has all idFwBack() needs, d the monitor and the display clock
bool idFwBack(IDisp *d, const IDisp *was); // every output joined to d must be gone. false: it doesn't come, the output is off
bool idConnected(IDisp *d);
bool idClockOn(IDisp *d);                  // the running output's clock is on. Without it a read of a pipe's register may never
                                           // return: ask before touching one
void idIrqEnable(IDisp *d, bool vblank, bool hotplug);
void idIrqDisable(IDisp *d);
bool idIrqCheck(IDisp *d);                              // once a second: true if interrupts were lost for good and are on again
void idIrqGT(IDisp *d, void (*fn)(void *), void *ctx);    // the render engine's user interrupt on for fn; nullptr: off.
	                                                      // Gen9: fn switches its engine's causes itself, only the master bit is ours
uint32_t idIrq(IDisp *d, uint64_t ms = 0);  // ms: the time now. Once for all outputs of the chip; idEvVblank(num) says whose vblank.
                                                           // acknowledges, returns kIDEv*; 0: not ours
