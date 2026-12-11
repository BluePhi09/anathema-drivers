// AnathemaHDA: Anathema's own Intel High Definition Audio driver for macOS 27 on PCs.
// 27 ships no AppleHDA, so this drives the HDA controller itself and publishes one output engine through
// IOAudioFamily (still in 27's x86 KDK, and 27's CoreAudio still reads IOAudioEngine devices).
#pragma once
#include <IOKit/audio/IOAudioDevice.h>
#include <IOKit/audio/IOAudioEngine.h>
#include <IOKit/audio/IOAudioStream.h>
#include <IOKit/audio/IOAudioLevelControl.h>
#include <IOKit/audio/IOAudioToggleControl.h>
#include <IOKit/audio/IOAudioDefines.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOFilterInterruptEventSource.h>

#define ANA_HDA_MAX_PATHS 4
#define ANA_HDA_MAX_DEPTH 6

struct AnaHDAPath {
	UInt8 pin;		// pin complex node
	UInt8 dac;		// audio output converter at the far end
	UInt8 dev;		// pin default device (0 line out, 1 speaker, 2 headphone)
	UInt8 len;		// nodes in nodes[], pin first, dac last
	UInt8 nodes[ANA_HDA_MAX_DEPTH];
	UInt8 sel[ANA_HDA_MAX_DEPTH];	// connection index taken out of nodes[i] toward nodes[i+1]
};

class AnathemaHDAEngine;

class AnathemaHDADevice : public IOAudioDevice {
	OSDeclareDefaultStructors(AnathemaHDADevice)
	friend class AnathemaHDAEngine;

public:
	bool initHardware(IOService *provider) override;
	void stop(IOService *provider) override;
	void free() override;

	// codec access
	bool command(UInt32 verb, UInt32 *resp);
	UInt32 verb12(UInt8 nid, UInt16 verb, UInt8 payload);
	UInt32 verb4(UInt8 nid, UInt8 verb, UInt16 payload);
	UInt32 param(UInt8 nid, UInt8 p) { return verb12(nid, 0xF00, p); }

	// register access
	UInt8 r8(UInt32 o) { return *(volatile UInt8 *)(regs + o); }
	UInt16 r16(UInt32 o) { return *(volatile UInt16 *)(regs + o); }
	UInt32 r32(UInt32 o) { return *(volatile UInt32 *)(regs + o); }
	void w8(UInt32 o, UInt8 v) { *(volatile UInt8 *)(regs + o) = v; }
	void w16(UInt32 o, UInt16 v) { *(volatile UInt16 *)(regs + o) = v; }
	void w32(UInt32 o, UInt32 v) { *(volatile UInt32 *)(regs + o) = v; }

	UInt32 sd(UInt32 o) const { return 0x80 + 0x20 * outStream + o; }

	void setVolume(SInt32 v);
	void setMute(bool m);

private:
	bool resetController();
	bool setupRings();
	bool probeCodec(UInt8 cad);
	bool findPath(UInt8 pin, UInt8 dev, AnaHDAPath *out);
	bool walk(AnaHDAPath *p, UInt8 nid, int depth);
	int connections(UInt8 nid, UInt8 *list, int max);
	void programPaths();
	UInt32 ampCaps(UInt8 nid, bool output);
	void freeDMA(IOBufferMemoryDescriptor *&m);
	IOBufferMemoryDescriptor *allocDMA(UInt32 size, UInt64 *phys);

	IOPCIDevice *pci = nullptr;
	IOMemoryMap *map = nullptr;
	volatile UInt8 *regs = nullptr;
	UInt16 gcap = 0;
	UInt32 outStream = 0;	// stream descriptor index of the first output stream

	IOBufferMemoryDescriptor *ringMem = nullptr;	// CORB (1 KiB) then RIRB (2 KiB)
	UInt64 ringPhys = 0;
	volatile UInt32 *corb = nullptr;
	volatile UInt64 *rirb = nullptr;
	UInt16 corbEntries = 0, rirbEntries = 0, rirbRead = 0;
	bool immediate = false;	// CORB/RIRB failed, use the immediate command registers

	UInt8 cad = 0;
	UInt8 afg = 0;
	UInt8 firstNid = 0, numNids = 0;
	AnaHDAPath paths[ANA_HDA_MAX_PATHS];
	int npaths = 0;
	UInt8 volNid = 0;	// node whose output amp carries the volume
	UInt32 volCaps = 0;
	SInt32 volValue = 0;
	bool muted = false;

	AnathemaHDAEngine *engine = nullptr;
};

class AnathemaHDAEngine : public IOAudioEngine {
	OSDeclareDefaultStructors(AnathemaHDAEngine)

public:
	bool initWithDevice(AnathemaHDADevice *dev);
	bool initHardware(IOService *provider) override;
	void stop(IOService *provider) override;
	void free() override;

	UInt32 getCurrentSampleFrame() override;
	IOReturn performAudioEngineStart() override;
	IOReturn performAudioEngineStop() override;
	IOReturn performFormatChange(IOAudioStream *s, const IOAudioStreamFormat *f, const IOAudioSampleRate *r) override;
	IOReturn clipOutputSamples(const void *mixBuf, void *sampleBuf, UInt32 firstSampleFrame, UInt32 numSampleFrames,
				   const IOAudioStreamFormat *fmt, IOAudioStream *stream) override;

	static bool interruptFilter(OSObject *owner, IOFilterInterruptEventSource *src);
	static void interrupt(OSObject *owner, IOInterruptEventSource *src, int count);
	static IOReturn volumeChanged(OSObject *target, IOAudioControl *c, SInt32 oldV, SInt32 newV);
	static IOReturn muteChanged(OSObject *target, IOAudioControl *c, SInt32 oldV, SInt32 newV);

private:
	void stopStream();

	AnathemaHDADevice *hda = nullptr;
	IOBufferMemoryDescriptor *bufMem = nullptr;	// the sample buffer the controller DMAs from
	IOBufferMemoryDescriptor *bdlMem = nullptr;
	UInt64 bufPhys = 0, bdlPhys = 0;
	IOFilterInterruptEventSource *irq = nullptr;
	bool running = false;
	UInt32 wraps = 0;
	UInt32 clips = 0, mixNonZero = 0, outNonZero = 0;	// since the last start, logged at stop
};
