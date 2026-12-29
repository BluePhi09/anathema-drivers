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
#include <sys/proc.h>
#include "../shared/pci_back.h"
#include "../shared/irq_storm.h"
#include "azalia/azalia.h"
#include "hdmi.h"

class AnathemaHDAEngine;

// engines: analog output, S/PDIF, one for every input jack, one for every screen with sound, and a line out that has a
// converter of its own
#define ANA_HDA_INPUTS	4
#define ANA_HDA_SCREENS	4
enum AnaHDAKind { kAnaHDAOutput, kAnaHDADigital, kAnaHDAInput, kAnaHDAScreen = kAnaHDAInput + ANA_HDA_INPUTS,
		  kAnaHDALine = kAnaHDAScreen + ANA_HDA_SCREENS };
#define ANA_HDA_ENGINES	(kAnaHDALine + 1)

// what an analog output can play through, each with a volume of its own
enum AnaHDAWay { kAnaHDASpeakers, kAnaHDAHeadphones, kAnaHDALineOut, kAnaHDAWays };

#ifndef ANA_HDA_READ
#define ANA_HDA_READ(v) (v)	// test/ lets the chip give wrong answers here
#endif

class AnathemaHDADevice : public IOAudioDevice {
	OSDeclareDefaultStructors(AnathemaHDADevice)
	friend class AnathemaHDAEngine;

public:
	bool initHardware(IOService *provider) override;
	void stop(IOService *provider) override;
	void detach(IOService *provider) override;
	void free() override;
	IOReturn performPowerStateChange(IOAudioDevicePowerState from, IOAudioDevicePowerState to, UInt32 *microseconds) override;

	// one verb to the codec; azalia's azalia_comresp ends here. A spare one may stay unanswered without the driver
	// taking the command rings for broken: the display codec must not cost the analog one anything
	bool command(UInt32 verb, UInt32 *resp, bool spare = false);

	// register access
	UInt8 r8(UInt32 o) { return ANA_HDA_READ(*(volatile UInt8 *)(regs + o)); }
	UInt16 r16(UInt32 o) { return ANA_HDA_READ(*(volatile UInt16 *)(regs + o)); }
	UInt32 r32(UInt32 o) { return ANA_HDA_READ(*(volatile UInt32 *)(regs + o)); }
	void w8(UInt32 o, UInt8 v) { *(volatile UInt8 *)(regs + o) = v; }
	void w16(UInt32 o, UInt16 v) { *(volatile UInt16 *)(regs + o) = v; }
	void w32(UInt32 o, UInt32 v) { *(volatile UInt32 *)(regs + o) = v; }

	// false: the codec did not take it, and the old value stands
	bool setVolume(AnaHDAWay way, SInt32 steps);
	bool setMute(bool line, bool m);
	bool connectOutputs();		// where split: each converter to the stream of the engine it belongs to
	bool setInput(int index, SInt32 gain, bool mute);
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

	struct Screen {
		int pin;		// place in hdmi.pins
		UInt64 until;		// not there: kept until then, 0: there
		AnaHDMIScreen is;
	};

	void setUpPCI();
	bool resetController();
	void stopDMA();
	UInt32 pipes();
	void streamsToLink();
	bool ringsAnswer();
	void checkRings();
	bool setupRings();
	bool pollRing(UInt32 *resp, UInt32 from = 0);
	bool openCodec();
	bool openCodecs();
	bool missing() const { return !codecOpen && unheard; }
	void lookForCodec();
	void forget();
	bool offer(bool running);
	bool audioRuns();
	static void codecTimer(OSObject *owner, IOTimerEventSource *src);
	void openHDMI();
	bool wakeHDMI(bool ok);
	void screensChanged();
	bool showScreen(int pin, const AnaHDMIScreen &is);
	void dropScreen(int slot);
	void dropEngine(int at);
	static bool hdmiCommand(void *to, UInt32 verb, UInt32 *resp);
	static void screenTimer(OSObject *owner, IOTimerEventSource *src);
	static void silentTimer(OSObject *owner, IOTimerEventSource *src);
	void eapdToVerb();
	void setUpRouting();
	void askForJackEvents();
	bool wakeCodec();
	bool bringBack(int times);
	void lookAgain();
	bool goOn();
	void rest();
	void endRest();
	void quiet();
	static void ringsTimer(OSObject *owner, IOTimerEventSource *src);
	static void againTimer(OSObject *owner, IOTimerEventSource *src);
	bool muteAmp(nid_t nid, bool output, int index, bool mute);
	bool settled(bool answered) const;
	bool applyVolume();
	bool setOutputPin(nid_t pin, bool on);
	bool applyOutput();
	bool routeInput(nid_t from, nid_t pin, int depth);
	bool present(nid_t pin);
	bool headphonesIn();
	void lookAtLine();
	bool canSplit();
	bool lineShown() const { return engines[kAnaHDALine] != nullptr; }
	bool lineOwn() const;
	bool routeLine();
	bool sounds(AnaHDAWay way) const;
	void jacksChanged(bool first);
	void showLine();
	bool publish(AnaHDAKind kind, int jack);
	bool setUpInterrupt();
	void tearDownInterrupt();
	static bool interruptFilter(OSObject *owner, IOFilterInterruptEventSource *src);
	static void interrupt(OSObject *owner, IOInterruptEventSource *src, int count);
	static void jackTimer(OSObject *owner, IOTimerEventSource *src);
	void streamInterrupt(UInt32 index, bool on);
	static void freeDMA(IOBufferMemoryDescriptor *&m);
	IOBufferMemoryDescriptor *allocDMA(UInt32 size, UInt64 *phys);

	IOPCIDevice *pci = nullptr;
	IOMemoryMap *map = nullptr;
	volatile UInt8 *regs = nullptr;
	UInt16 gcap = 0;
	UInt32 intctl = 0;
	IOFilterInterruptEventSource *irq = nullptr;
	IOTimerEventSource *jackDelay = nullptr;
	IOTimerEventSource *screenDelay = nullptr;
	IOTimerEventSource *silentDelay = nullptr;	// a stream that has just started: does it move?
	IOTimerEventSource *again = nullptr;	// after a stuck interrupt, or for a codec that was lost

	IOTimerEventSource *codecDelay = nullptr;	// a codec that was silent at the start: does it answer now?
	IOTimerEventSource *ringsDelay = nullptr;	// immediate commands in use: do the rings answer again?

	IOLock *cmdLock = nullptr;
	IOBufferMemoryDescriptor *ringMem = nullptr;	// CORB (1 KiB) then RIRB (2 KiB)
	UInt64 ringPhys = 0;
	volatile UInt32 *corb = nullptr;
	volatile UInt64 *rirb = nullptr;
	UInt16 corbEntries = 0, rirbEntries = 0, corbWrite = 0, rirbRead = 0;
	UInt8 ringSizes[2] = {};
	bool pch = false;	// one of the ids that are matched whatever their class is (kPCH)
	bool ungated = false;	// its resets need clock saving off, checkRings() found
	bool gateTold = false;
	bool immediate = false;	// CORB/RIRB failed, use the immediate command registers
	UInt32 ringTries = 0;	// since the start or the last wake
	bool asleep = false;	// nobody there to talk to: asleep, or did not come back
	bool waking = false;
	struct AnaPCIBack back = {};	// what macOS wrote into its configuration space
	bool lost = false;	// not asleep but gone: looked for again
	UInt32 tries = 0;
	bool over = false;	// stopped for good
	volatile bool stuck = false;	// an interrupt that stayed up
	UInt32 stuckPause = 0;
	struct AnaStorm storm = {};	// interrupts without end
	bool resting = false;	// its messages are off, the timer looks instead
	UInt16 msiControl = 0;	// and what they were
	UInt32 restMs = 0;
	UInt64 restUntil = 0;
	UInt32 unanswered = 0;	// verbs in a row
	UInt32 unsol[16];	// unsolicited responses not looked at yet
	UInt8 unsolFrom[16] = {};	// and the codecs they came from
	UInt32 unsolWrite = 0, unsolRead = 0;

	codec_t codec;
	bool codecOpen = false;
	UInt16 unheard = 0;	// codecs that did not answer when they were opened; all of them if none showed up
	UInt32 looks = 0;	// how often they were looked for since the start or the last wake

	// output: the pins of each way, and the one that the built-in output plays through now
	nid_t outPins[kAnaHDAWays][8];
	int nOut[kAnaHDAWays] = {};
	AnaHDAWay way = kAnaHDASpeakers;
	bool muted = false;
	SInt32 volumes[kAnaHDAWays] = {};
	// a PC with a speaker inside and a line out
	bool lineIn = false;	// its jack's last answer; true for one that cannot tell and has a device of its own
	bool lineEmpty = false;	// its jack has said "empty" once: then "plugged in" can be believed
	bool lineUsed = false;	// somebody has chosen the line out as a device: it plays only its own sound
	bool split = false;	// the line out has converters of its own, and is a device while something is plugged in
	uint32_t lineDacs = 0;	// which of the group's
	bool lineMuted = false;
	UInt64 lineGone = 0;	// when its device went
	UInt32 connected[HDA_MAX_CHANNELS] = {};	// what each converter of the group was told
	uint32_t volCaps = 0;	// amplifier that the volume control moves, 0: none

	// input
	Input inputs[ANA_HDA_INPUTS];
	int nInputs = 0;
	uint32_t adcCaps = 0;

	// screens: the display codec beside the analog one, or alone
	AnaHDMICodec hdmi;
	bool mixed = false;	// more than one codec has been spoken to: look at who answers
	Screen screens[ANA_HDA_SCREENS] = {};
	int unread = 0;		// looks in a row that found a description being written

	AnathemaHDAEngine *engines[ANA_HDA_ENGINES] = {};
};

class AnathemaHDAEngine : public IOAudioEngine {
	OSDeclareDefaultStructors(AnathemaHDAEngine)
	friend class AnathemaHDADevice;

public:
	bool initWithDevice(AnathemaHDADevice *dev, AnaHDAKind kind, int jack, UInt32 sdIndex, UInt8 tag);
	bool initHardware(IOService *provider) override;
	void free() override;
	void setIndex(UInt32 index) override;

	UInt32 getCurrentSampleFrame() override;
	IOReturn performAudioEngineStart() override;
	IOReturn begin();
	IOReturn refused = kIOReturnSuccess;	// why the last start failed
	IOReturn performAudioEngineStop() override;
	IOReturn performFormatChange(IOAudioStream *s, const IOAudioStreamFormat *f, const IOAudioSampleRate *r) override;
	IOReturn clipOutputSamples(const void *mixBuf, void *sampleBuf, UInt32 firstSampleFrame, UInt32 numSampleFrames,
				   const IOAudioStreamFormat *fmt, IOAudioStream *stream) override;
	IOReturn convertInputSamples(const void *sampleBuf, void *destBuf, UInt32 firstSampleFrame, UInt32 numSampleFrames,
				     const IOAudioStreamFormat *fmt, IOAudioStream *stream) override;

	void streamInterrupt();		// in interrupt context
	bool connectScreen();		// the way from the stream to the screen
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
	AnaHDAWay way() const { return kind == kAnaHDALine ? kAnaHDALineOut : hda->way; }
	bool mine() const { return (kind != kAnaHDAScreen && kind != kAnaHDALine) || hda->engines[kind + jack] == this; }

	static IOReturn volumeChanged(OSObject *target, IOAudioControl *c, SInt32 oldV, SInt32 newV);
	static IOReturn muteChanged(OSObject *target, IOAudioControl *c, SInt32 oldV, SInt32 newV);

	AnathemaHDADevice *hda = nullptr;
	AnaHDAKind kind = kAnaHDAOutput;
	int jack = 0;		// input or screen: which
	char screenName[17] = {};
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
	bool fresh = false;	// started, and not looked at yet by silentTimer()
	UInt32 wraps = 0, fifoErrors = 0;
};
