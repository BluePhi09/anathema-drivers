// AnathemaHDA: Anathema's own Intel High Definition Audio driver for macOS 27 on PCs.
// 27 ships no AppleHDA, so this drives the HDA controller itself and publishes audio engines through IOAudioFamily
// (still in 27's x86 KDK, and 27's CoreAudio still reads IOAudioEngine devices).
//
// The codec side (which widgets there are, which DAC belongs to which jack, pin set-up, quirks, amplifiers) is
// OpenBSD's azalia(4), in azalia/. This file and AnathemaHDA.cpp are ours: the controller, the engines, and the
// choices macOS wants made, such as which jack plays and which one records.
#pragma once
#include <IOKit/audio/IOAudioDevice.h>
#include <IOKit/audio/IOAudioEngine.h>
#include <IOKit/audio/IOAudioStream.h>
#include <IOKit/audio/IOAudioLevelControl.h>
#include <IOKit/audio/IOAudioSelectorControl.h>
#include <IOKit/audio/IOAudioToggleControl.h>
#include <IOKit/audio/IOAudioDefines.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLocks.h>
#include "azalia/azalia.h"

class AnathemaHDAEngine;

enum AnaHDAKind { kAnaHDAOutput, kAnaHDADigital, kAnaHDAInput };

// engines: analog output, S/PDIF, and one for every input jack
#define ANA_HDA_INPUTS	4
#define ANA_HDA_ENGINES	(kAnaHDAInput + ANA_HDA_INPUTS)

class AnathemaHDADevice : public IOAudioDevice {
	OSDeclareDefaultStructors(AnathemaHDADevice)
	friend class AnathemaHDAEngine;

public:
	bool initHardware(IOService *provider) override;
	void stop(IOService *provider) override;
	void free() override;
	IOReturn performPowerStateChange(IOAudioDevicePowerState from, IOAudioDevicePowerState to, UInt32 *microseconds) override;

	// one verb to the codec; azalia's azalia_comresp ends here
	bool command(UInt32 verb, UInt32 *resp);

	// register access
	UInt8 r8(UInt32 o) { return *(volatile UInt8 *)(regs + o); }
	UInt16 r16(UInt32 o) { return *(volatile UInt16 *)(regs + o); }
	UInt32 r32(UInt32 o) { return *(volatile UInt32 *)(regs + o); }
	void w8(UInt32 o, UInt8 v) { *(volatile UInt8 *)(regs + o) = v; }
	void w16(UInt32 o, UInt16 v) { *(volatile UInt16 *)(regs + o) = v; }
	void w32(UInt32 o, UInt32 v) { *(volatile UInt32 *)(regs + o) = v; }

	void setVolume(SInt32 steps);
	void setMute(bool m);
	void setInput(int index, SInt32 gain, bool mute);
	nid_t openInput(int index);	// an ADC that now listens to that jack, 0: none is free
	void closeInput(int index);

private:
	struct Input {
		nid_t pin;
		UInt32 code;		// its kind, as IOAudioSelectorControl has them
		const char *name;
		bool present;
		nid_t adc;		// while it records
		SInt32 gain;
		bool muted;
	};

	void setUpPCI();
	bool resetController();
	bool setupRings();
	bool pollRing(UInt32 *resp);
	bool openCodec();
	void eapdToVerb();
	void setUpRouting();
	void askForJackEvents();
	bool wakeCodec();
	void muteAmp(nid_t nid, bool output, int index, bool mute);
	void setOutputPin(nid_t pin, bool on);
	void applyOutput();
	bool routeInput(nid_t from, nid_t pin, int depth);
	bool present(nid_t pin);
	bool headphonesIn();
	bool onlySpeakers() const;
	void jacksChanged(bool first);
	bool publish(AnaHDAKind kind, int jack);
	bool setUpInterrupt();
	void tearDownInterrupt();
	static bool interruptFilter(OSObject *owner, IOFilterInterruptEventSource *src);
	static void interrupt(OSObject *owner, IOInterruptEventSource *src, int count);
	static void jackTimer(OSObject *owner, IOTimerEventSource *src);
	void streamInterrupt(UInt32 index, bool on);
	void freeDMA(IOBufferMemoryDescriptor *&m);
	IOBufferMemoryDescriptor *allocDMA(UInt32 size, UInt64 *phys);

	IOPCIDevice *pci = nullptr;
	IOMemoryMap *map = nullptr;
	volatile UInt8 *regs = nullptr;
	UInt16 gcap = 0;
	UInt32 intctl = 0;
	IOFilterInterruptEventSource *irq = nullptr;
	IOTimerEventSource *jackDelay = nullptr;

	IOLock *cmdLock = nullptr;
	IOBufferMemoryDescriptor *ringMem = nullptr;	// CORB (1 KiB) then RIRB (2 KiB)
	UInt64 ringPhys = 0;
	volatile UInt32 *corb = nullptr;
	volatile UInt64 *rirb = nullptr;
	UInt16 corbEntries = 0, rirbEntries = 0, rirbRead = 0;
	bool immediate = false;	// CORB/RIRB failed, use the immediate command registers
	bool asleep = false;	// nobody there to talk to: asleep, or did not come back
	bool waking = false;
	UInt32 unanswered = 0;	// verbs in a row
	UInt32 unsol[16];	// unsolicited responses not looked at yet
	UInt32 unsolWrite = 0, unsolRead = 0;

	codec_t codec;
	bool codecOpen = false;

	// output: line outs and speakers on one side, headphones on the other
	nid_t mainPins[8], hpPins[4];
	int nMain = 0, nHP = 0;
	bool useHP = false;
	bool muted = false;
	SInt32 volumes[2] = {};	// line out, headphones: each keeps its own
	uint32_t volCaps = 0;	// amplifier that the volume control moves, 0: none

	// input
	Input inputs[ANA_HDA_INPUTS];
	int nInputs = 0;
	uint32_t adcCaps = 0;

	AnathemaHDAEngine *engines[ANA_HDA_ENGINES] = {};
};

class AnathemaHDAEngine : public IOAudioEngine {
	OSDeclareDefaultStructors(AnathemaHDAEngine)
	friend class AnathemaHDADevice;

public:
	bool initWithDevice(AnathemaHDADevice *dev, AnaHDAKind kind, int jack, UInt32 sdIndex, UInt8 tag);
	bool initHardware(IOService *provider) override;
	void free() override;

	UInt32 getCurrentSampleFrame() override;
	IOReturn performAudioEngineStart() override;
	IOReturn performAudioEngineStop() override;
	IOReturn performFormatChange(IOAudioStream *s, const IOAudioStreamFormat *f, const IOAudioSampleRate *r) override;
	IOReturn clipOutputSamples(const void *mixBuf, void *sampleBuf, UInt32 firstSampleFrame, UInt32 numSampleFrames,
				   const IOAudioStreamFormat *fmt, IOAudioStream *stream) override;
	IOReturn convertInputSamples(const void *sampleBuf, void *destBuf, UInt32 firstSampleFrame, UInt32 numSampleFrames,
				     const IOAudioStreamFormat *fmt, IOAudioStream *stream) override;

	void streamInterrupt();		// in interrupt context
	void showOutput();		// another jack plays now: its name and its volume

private:
	const char *name() const;
	UInt32 sourceCode() const;
	const char *sourceName() const;
	bool addFormats(IOAudioStream *stream);
	bool addControls();
	bool addControl(IOAudioControl *c, IOAudioControl::IntValueChangeHandler h);
	void stopStream();
	UInt32 sd(UInt32 o) const { return 0x80 + 0x20 * index + o; }
	bool input() const { return kind == kAnaHDAInput; }

	static IOReturn volumeChanged(OSObject *target, IOAudioControl *c, SInt32 oldV, SInt32 newV);
	static IOReturn muteChanged(OSObject *target, IOAudioControl *c, SInt32 oldV, SInt32 newV);

	AnathemaHDADevice *hda = nullptr;
	AnaHDAKind kind = kAnaHDAOutput;
	int jack = 0;		// input: which
	UInt32 index = 0;	// stream descriptor
	UInt8 tag = 0;
	IOBufferMemoryDescriptor *bufMem = nullptr;	// the sample buffer the controller DMAs from or to
	IOBufferMemoryDescriptor *bdlMem = nullptr;
	UInt64 bufPhys = 0, bdlPhys = 0;
	UInt32 bufBytes = 0;
	IOAudioSelectorControl *source = nullptr;
	IOAudioLevelControl *level = nullptr;
	UInt32 rate = 48000;
	UInt32 bits = 16, channels = 2;
	UInt32 frameBytes = 4;
	bool running = false;
	UInt32 wraps = 0, fifoErrors = 0;
};
