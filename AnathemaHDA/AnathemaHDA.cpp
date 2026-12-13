#include "AnathemaHDA.h"
#include <IOKit/IOLib.h>
#include <IOKit/audio/IOAudioBlitterLibDispatch.h>
#include <kern/clock.h>

OSDefineMetaClassAndStructors(AnathemaHDADevice, IOAudioDevice)
OSDefineMetaClassAndStructors(AnathemaHDAEngine, IOAudioEngine)

#define LOG(fmt, ...) IOLog("AnathemaHDA: " fmt "\n", ##__VA_ARGS__)

enum {
	GCAP = 0x00, GCTL = 0x08, STATESTS = 0x0E, INTCTL = 0x20,
	CORBLBASE = 0x40, CORBUBASE = 0x44, CORBWP = 0x48, CORBRP = 0x4A, CORBCTL = 0x4C, CORBSIZE = 0x4E,
	RIRBLBASE = 0x50, RIRBUBASE = 0x54, RIRBWP = 0x58, RINTCNT = 0x5A, RIRBCTL = 0x5C, RIRBSTS = 0x5D, RIRBSIZE = 0x5E,
	ICW = 0x60, IRR = 0x64, ICS = 0x68,
	// stream descriptor offsets
	SDCTL = 0x00, SDSTS = 0x03, SDLPIB = 0x04, SDCBL = 0x08, SDLVI = 0x0C, SDFMT = 0x12, SDBDPL = 0x18, SDBDPU = 0x1C,
};

static const UInt32 kFrames = 16384;
static const UInt32 kFrameBytes = 4;			// 16-bit stereo
static const UInt32 kBufferBytes = kFrames * kFrameBytes;
static const UInt16 kStreamFormat = 0x0011;		// 48 kHz, 16-bit, 2 channels
static const UInt8 kStreamTag = 1;

#define WAIT_FOR(cond) ({ int w_ = 1000; while (!(cond) && --w_) IODelay(10); (cond); })

// --- controller -------------------------------------------------------------

IOBufferMemoryDescriptor *AnathemaHDADevice::allocDMA(UInt32 size, UInt64 *phys)
{
	IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		kIODirectionInOut | kIOMemoryPhysicallyContiguous, size, 0x00000000FFFFF000ULL);
	if (!m)
		return nullptr;
	if (m->prepare() != kIOReturnSuccess) {
		m->release();
		return nullptr;
	}
	bzero(m->getBytesNoCopy(), size);
	IOByteCount len = 0;
	*phys = m->getPhysicalSegment(0, &len, kIOMemoryMapperNone);
	return m;
}

void AnathemaHDADevice::freeDMA(IOBufferMemoryDescriptor *&m)
{
	if (m) {
		m->complete();
		m->release();
		m = nullptr;
	}
}

bool AnathemaHDADevice::resetController()
{
	w32(GCTL, r32(GCTL) & ~1u);
	if (!WAIT_FOR(!(r32(GCTL) & 1)))
		return false;
	IODelay(200);
	w32(GCTL, r32(GCTL) | 1u);
	if (!WAIT_FOR(r32(GCTL) & 1))
		return false;
	IOSleep(2);	// codecs need 521 us to enumerate
	return true;
}

static UInt16 ringSize(UInt8 reg, UInt8 *sel)
{
	if (reg & 0x40) { *sel = 2; return 256; }
	if (reg & 0x20) { *sel = 1; return 16; }
	*sel = 0;
	return 2;
}

bool AnathemaHDADevice::setupRings()
{
	ringMem = allocDMA(4096, &ringPhys);
	if (!ringMem)
		return false;
	corb = (volatile UInt32 *)ringMem->getBytesNoCopy();
	rirb = (volatile UInt64 *)((UInt8 *)ringMem->getBytesNoCopy() + 1024);

	w8(CORBCTL, 0);
	w8(RIRBCTL, 0);
	UInt8 csel, rsel;
	corbEntries = ringSize(r8(CORBSIZE), &csel);
	rirbEntries = ringSize(r8(RIRBSIZE), &rsel);
	w8(CORBSIZE, csel);
	w8(RIRBSIZE, rsel);
	w32(CORBLBASE, (UInt32)ringPhys);
	w32(CORBUBASE, (UInt32)(ringPhys >> 32));
	w32(RIRBLBASE, (UInt32)(ringPhys + 1024));
	w32(RIRBUBASE, (UInt32)((ringPhys + 1024) >> 32));
	w16(CORBWP, 0);
	// the read pointer reset bit does not read back on every controller, so don't insist on it
	w16(CORBRP, 0x8000);
	WAIT_FOR(r16(CORBRP) & 0x8000);
	w16(CORBRP, 0);
	WAIT_FOR(!(r16(CORBRP) & 0x8000));
	w16(RIRBWP, 0x8000);
	rirbRead = 0;
	w16(RINTCNT, 0xFF);
	w8(CORBCTL, 0x02);
	w8(RIRBCTL, 0x02);
	return true;
}

bool AnathemaHDADevice::command(UInt32 v, UInt32 *resp)
{
	if (!immediate) {
		UInt16 wp = (r16(CORBWP) + 1) % corbEntries;
		corb[wp] = v;
		__asm__ volatile("sfence" ::: "memory");
		w16(CORBWP, wp);
		for (int i = 0; i < 1000; i++) {
			if ((r16(RIRBWP) & 0xFF) != rirbRead) {
				bool unsolicited = true;
				while ((r16(RIRBWP) & 0xFF) != rirbRead && unsolicited) {
					rirbRead = (rirbRead + 1) % rirbEntries;
					UInt64 e = rirb[rirbRead];
					unsolicited = (e >> 32) & 0x10;
					*resp = (UInt32)e;
				}
				w8(RIRBSTS, 0x05);
				if (!unsolicited)
					return true;
			}
			IODelay(10);
		}
		LOG("CORB/RIRB timed out, switching to immediate commands");
		immediate = true;
		w8(CORBCTL, 0);
		w8(RIRBCTL, 0);
	}
	if (!WAIT_FOR(!(r16(ICS) & 1)))
		return false;
	w16(ICS, 0x2);
	w32(ICW, v);
	w16(ICS, 0x1);
	if (!WAIT_FOR((r16(ICS) & 0x3) == 0x2))
		return false;
	*resp = r32(IRR);
	return true;
}

UInt32 AnathemaHDADevice::verb12(UInt8 nid, UInt16 v, UInt8 payload)
{
	UInt32 r = 0;
	return command(((UInt32)cad << 28) | ((UInt32)nid << 20) | ((UInt32)v << 8) | payload, &r) ? r : 0;
}

UInt32 AnathemaHDADevice::verb4(UInt8 nid, UInt8 v, UInt16 payload)
{
	UInt32 r = 0;
	return command(((UInt32)cad << 28) | ((UInt32)nid << 20) | ((UInt32)v << 16) | payload, &r) ? r : 0;
}

// --- codec ------------------------------------------------------------------

int AnathemaHDADevice::connections(UInt8 nid, UInt8 *list, int max)
{
	UInt32 len = param(nid, 0x0E);
	bool longForm = len & 0x80;
	len &= 0x7F;
	int per = longForm ? 2 : 4, shift = longForm ? 16 : 8, n = 0;
	UInt32 rangeBit = longForm ? 0x8000 : 0x80;
	UInt32 resp = 0, prev = 0;
	for (UInt32 i = 0; i < len && n < max; i++) {
		if (i % per == 0)
			resp = verb12(nid, 0xF02, (UInt8)i);
		UInt32 e = (resp >> ((i % per) * shift)) & ((1u << shift) - 1);
		UInt32 id = e & (rangeBit - 1);
		if (e & rangeBit) {
			for (UInt32 k = prev + 1; k <= id && n < max; k++)
				list[n++] = (UInt8)k;
		} else {
			list[n++] = (UInt8)id;
		}
		prev = id;
	}
	return n;
}

// depth-first from a pin toward an analog output converter
bool AnathemaHDADevice::walk(AnaHDAPath *p, UInt8 nid, int depth)
{
	if (depth >= ANA_HDA_MAX_DEPTH || nid < firstNid || nid >= firstNid + numNids)
		return false;
	UInt32 caps = param(nid, 0x09);
	UInt32 type = (caps >> 20) & 0xF;
	if (caps & 0x200)	// digital widget
		return false;
	p->nodes[depth] = nid;
	if (type == 0) {	// output converter
		p->dac = nid;
		p->len = (UInt8)(depth + 1);
		return true;
	}
	if (depth && type != 2 && type != 3)	// only pass through mixers and selectors
		return false;
	UInt8 list[32];
	int n = connections(nid, list, 32);
	for (int i = 0; i < n; i++) {
		p->sel[depth] = (UInt8)i;
		if (walk(p, list[i], depth + 1))
			return true;
	}
	return false;
}

bool AnathemaHDADevice::findPath(UInt8 pin, UInt8 dev, AnaHDAPath *out)
{
	bzero(out, sizeof(*out));
	out->pin = pin;
	out->dev = dev;
	return walk(out, pin, 0);
}

bool AnathemaHDADevice::probeCodec(UInt8 address)
{
	cad = address;
	UInt32 vendor = param(0, 0x00);
	if (!vendor || vendor == 0xFFFFFFFF)
		return false;
	UInt32 sub = param(0, 0x04);
	UInt8 start = (sub >> 16) & 0xFF, count = sub & 0xFF;
	LOG("codec %u vendor %08x revision %08x", cad, vendor, param(0, 0x02));

	afg = 0;
	for (int i = 0; i < count; i++)
		if ((param((UInt8)(start + i), 0x05) & 0xFF) == 0x01) {
			afg = (UInt8)(start + i);
			break;
		}
	if (!afg)
		return false;
	verb12(afg, 0x705, 0x00);
	IOSleep(10);
	sub = param(afg, 0x04);
	firstNid = (sub >> 16) & 0xFF;
	numNids = sub & 0xFF;

	npaths = 0;
	// speaker, line out, headphone, so the volume node comes from the main output
	static const UInt8 wanted[] = { 1, 0, 2 };
	for (int w = 0; w < 3; w++) {
		for (int i = 0; i < numNids; i++) {
			UInt8 nid = (UInt8)(firstNid + i);
			if (((param(nid, 0x09) >> 20) & 0xF) != 4)
				continue;
			UInt32 cfg = verb12(nid, 0xF1C, 0);
			if (w == 0)
				LOG("pin %02x default %08x caps %08x", nid, cfg, param(nid, 0x0C));
			if ((cfg >> 30) == 1 || ((cfg >> 20) & 0xF) != wanted[w] || !(param(nid, 0x0C) & 0x10))
				continue;
			if (npaths < ANA_HDA_MAX_PATHS && findPath(nid, wanted[w], &paths[npaths])) {
				LOG("output pin %02x -> dac %02x (device %u, %u nodes)", nid, paths[npaths].dac, wanted[w], paths[npaths].len);
				npaths++;
			}
		}
	}
	return npaths > 0;
}

UInt32 AnathemaHDADevice::ampCaps(UInt8 nid, bool output)
{
	UInt32 w = param(nid, 0x09);
	return param((w & 0x08) ? nid : afg, output ? 0x12 : 0x0D);
}

void AnathemaHDADevice::programPaths()
{
	volNid = 0;
	volCaps = 0;
	for (int i = 0; i < npaths; i++) {
		AnaHDAPath &p = paths[i];
		for (int d = 0; d < p.len; d++) {
			UInt8 nid = p.nodes[d];
			UInt32 w = param(nid, 0x09), type = (w >> 20) & 0xF;
			if (w & 0x400)
				verb12(nid, 0x705, 0x00);
			if (d + 1 < p.len && type != 2)	// mixers sum every input, they have no selector
				verb12(nid, 0x701, p.sel[d]);
			if (d + 1 < p.len && (w & 0x02)) {	// unmute this input at 0 dB
				UInt32 a = ampCaps(nid, false);
				verb4(nid, 0x3, (UInt16)(0x7000 | (p.sel[d] << 8) | (a & 0x7F)));
			}
			if (w & 0x04)	// unmute the output at 0 dB
				verb4(nid, 0x3, (UInt16)(0xB000 | (ampCaps(nid, true) & 0x7F)));
		}
		UInt32 pc = param(p.pin, 0x0C);
		verb12(p.pin, 0x707, (UInt8)(0x40 | (p.dev == 2 && (pc & 0x08) ? 0x80 : 0)));
		if (pc & 0x10000)
			verb12(p.pin, 0x70C, 0x02);	// EAPD
		verb4(p.dac, 0x2, kStreamFormat);
		verb12(p.dac, 0x706, kStreamTag << 4);
	}
	// volume: the first node on the main path with a variable output amp
	for (int d = npaths ? paths[0].len - 1 : -1; d >= 0; d--) {
		UInt8 nid = paths[0].nodes[d];
		if (!(param(nid, 0x09) & 0x04))
			continue;
		UInt32 a = ampCaps(nid, true);
		if ((a >> 8) & 0x7F) {
			volNid = nid;
			volCaps = a;
			break;
		}
	}
}

// the volume control is applied on the DAC side of every path
void AnathemaHDADevice::setVolume(SInt32 v)
{
	volValue = v;
	for (int i = 0; i < npaths; i++) {
		UInt8 nid = (i == 0) ? volNid : paths[i].dac;
		if (!nid || !(param(nid, 0x09) & 0x04))
			continue;
		SInt32 steps = (ampCaps(nid, true) >> 8) & 0x7F;
		SInt32 gain = v > steps ? steps : v;
		verb4(nid, 0x3, (UInt16)(0xB000 | (muted ? 0x80 : 0) | (gain & 0x7F)));
	}
}

void AnathemaHDADevice::setMute(bool m)
{
	muted = m;
	for (int i = 0; i < npaths; i++) {
		// pin widget output enable works on every codec, with or without a mute capable amp
		UInt32 pc = param(paths[i].pin, 0x0C);
		verb12(paths[i].pin, 0x707, m ? 0 : (UInt8)(0x40 | (paths[i].dev == 2 && (pc & 0x08) ? 0x80 : 0)));
	}
}

// --- device -----------------------------------------------------------------

bool AnathemaHDADevice::initHardware(IOService *provider)
{
	// the class match (0x0403) also hits GPU HDMI/DP audio functions (NVIDIA 10de, AMD/ATI 1002). Those have no
	// analog codec and are not supported (HDMI audio is a later step), so leave them alone instead of probing them
	IOPCIDevice *cand = OSDynamicCast(IOPCIDevice, provider);
	if (cand) {
		UInt16 v = cand->configRead16(kIOPCIConfigVendorID);
		if (v == 0x10de || v == 0x1002) {
			LOG("skipping GPU audio function %04x:%04x", v, cand->configRead16(kIOPCIConfigDeviceID));
			return false;
		}
	}
	if (!IOAudioDevice::initHardware(provider))
		return false;
	pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci)
		return false;
	pci->retain();
	pci->setMemoryEnable(true);
	pci->setBusMasterEnable(true);
	if (pci->configRead16(kIOPCIConfigVendorID) == 0x8086) {
		// as Linux's azx_init_pci: traffic class 0 and snooped DMA
		pci->configWrite8(0x44, (UInt8)(pci->configRead8(0x44) & ~0x07));
		pci->configWrite16(0x78, (UInt16)(pci->configRead16(0x78) & ~0x0800));
	}
	map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	if (!map)
		return false;
	regs = (volatile UInt8 *)map->getVirtualAddress();

	if (!resetController()) {
		LOG("controller reset failed");
		return false;
	}
	gcap = r16(GCAP);
	outStream = (gcap >> 8) & 0xF;
	if (!((gcap >> 12) & 0xF)) {
		LOG("no output streams");
		return false;
	}
	w32(INTCTL, 0);
	UInt16 present = r16(STATESTS);
	LOG("controller %04x:%04x gcap %04x codecs %04x", pci->configRead16(kIOPCIConfigVendorID),
	    pci->configRead16(kIOPCIConfigDeviceID), gcap, present);
	if (!present || !setupRings())
		return false;

	bool found = false;
	for (UInt8 i = 0; i < 15 && !found; i++)
		if (present & (1u << i))
			found = probeCodec(i);
	if (!found) {
		LOG("no codec with an analog output");
		return false;
	}
	programPaths();

	setDeviceName("Built-in Audio");
	setDeviceShortName("Built-in");
	setManufacturerName("Anathema");
	setDeviceTransportType(kIOAudioDeviceTransportTypeBuiltIn);

	engine = new AnathemaHDAEngine;
	if (!engine || !engine->initWithDevice(this))
		return false;
	if (activateAudioEngine(engine) != kIOReturnSuccess) {
		LOG("engine activation failed");
		return false;
	}
	LOG("ready, %d output(s)", npaths);
	return true;
}

void AnathemaHDADevice::stop(IOService *provider)
{
	IOAudioDevice::stop(provider);
	if (regs) {
		w32(INTCTL, 0);
		w8(CORBCTL, 0);
		w8(RIRBCTL, 0);
	}
}

void AnathemaHDADevice::free()
{
	OSSafeReleaseNULL(engine);
	freeDMA(ringMem);
	OSSafeReleaseNULL(map);
	OSSafeReleaseNULL(pci);
	IOAudioDevice::free();
}

// --- engine -----------------------------------------------------------------

bool AnathemaHDAEngine::initWithDevice(AnathemaHDADevice *dev)
{
	if (!IOAudioEngine::init(nullptr))
		return false;
	hda = dev;
	return true;
}

bool AnathemaHDAEngine::initHardware(IOService *provider)
{
	if (!IOAudioEngine::initHardware(provider))
		return false;
	bufMem = hda->allocDMA(kBufferBytes, &bufPhys);
	bdlMem = hda->allocDMA(4096, &bdlPhys);
	if (!bufMem || !bdlMem)
		return false;

	// two halves, interrupt when the second one finishes (the ring wraps)
	UInt32 *bdl = (UInt32 *)bdlMem->getBytesNoCopy();
	for (int i = 0; i < 2; i++) {
		UInt64 a = bufPhys + i * (kBufferBytes / 2);
		bdl[i * 4 + 0] = (UInt32)a;
		bdl[i * 4 + 1] = (UInt32)(a >> 32);
		bdl[i * 4 + 2] = kBufferBytes / 2;
		bdl[i * 4 + 3] = i == 1;
	}

	IOAudioSampleRate rate = { 48000, 0 };
	setSampleRate(&rate);
	setNumSampleFramesPerBuffer(kFrames);
	setSampleOffset(64);
	setClockIsStable(true);
	setDescription("Built-in Output");

	IOAudioStream *stream = new IOAudioStream;
	if (!stream || !stream->initWithAudioEngine(this, kIOAudioStreamDirectionOutput, 1)) {
		OSSafeReleaseNULL(stream);
		return false;
	}
	IOAudioStreamFormat fmt = {};
	fmt.fNumChannels = 2;
	fmt.fSampleFormat = kIOAudioStreamSampleFormatLinearPCM;
	fmt.fNumericRepresentation = kIOAudioStreamNumericRepresentationSignedInt;
	fmt.fBitDepth = 16;
	fmt.fBitWidth = 16;
	fmt.fAlignment = kIOAudioStreamAlignmentLowByte;
	fmt.fByteOrder = kIOAudioStreamByteOrderLittleEndian;
	fmt.fIsMixable = true;
	stream->setSampleBuffer(bufMem->getBytesNoCopy(), kBufferBytes);
	stream->addAvailableFormat(&fmt, &rate, &rate);
	stream->setFormat(&fmt);
	IOReturn r = addAudioStream(stream);
	stream->release();
	if (r != kIOReturnSuccess)
		return false;

	if (hda->volNid) {
		SInt32 steps = (hda->volCaps >> 8) & 0x7F, zero = hda->volCaps & 0x7F;
		SInt32 stepQ = ((hda->volCaps >> 16) & 0x7F) + 1;	// quarter dB per step
		IOFixed minDB = -zero * stepQ * (65536 / 4), maxDB = (steps - zero) * stepQ * (65536 / 4);
		IOAudioLevelControl *vol = IOAudioLevelControl::createVolumeControl(zero, 0, steps, minDB, maxDB,
			kIOAudioControlChannelIDAll, kIOAudioControlChannelNameAll, 0, kIOAudioControlUsageOutput);
		if (vol) {
			vol->setValueChangeHandler((IOAudioControl::IntValueChangeHandler)volumeChanged, this);
			addDefaultAudioControl(vol);
			vol->release();
		}
		hda->volValue = zero;
	}
	IOAudioToggleControl *mute = IOAudioToggleControl::createMuteControl(false, kIOAudioControlChannelIDAll,
		kIOAudioControlChannelNameAll, 0, kIOAudioControlUsageOutput);
	if (mute) {
		mute->setValueChangeHandler((IOAudioControl::IntValueChangeHandler)muteChanged, this);
		addDefaultAudioControl(mute);
		mute->release();
	}

	// prefer MSI, legacy INTx lines are often shared and badly routed on PCs
	int index = 0, type = 0;
	for (int i = 0; hda->pci->getInterruptType(i, &type) == kIOReturnSuccess; i++)
		if (type & kIOInterruptTypePCIMessaged) {
			index = i;
			break;
		}
	irq = IOFilterInterruptEventSource::filterInterruptEventSource(this, interrupt, interruptFilter, hda->pci, index);
	if (!irq || getWorkLoop()->addEventSource(irq) != kIOReturnSuccess) {
		LOG("no interrupt");
		return false;
	}
	irq->enable();
	return true;
}

// runs in primary interrupt context so the wrap timestamp is accurate
bool AnathemaHDAEngine::interruptFilter(OSObject *owner, IOFilterInterruptEventSource *)
{
	AnathemaHDAEngine *e = (AnathemaHDAEngine *)owner;
	UInt32 sts = e->hda->sd(SDSTS);
	UInt8 s = e->hda->r8(sts);
	if (s & 0x1C) {
		e->hda->w8(sts, s & 0x1C);
		if ((s & 0x04) && e->running) {
			e->wraps++;
			e->takeTimeStamp();
		}
	}
	return false;
}

void AnathemaHDAEngine::interrupt(OSObject *, IOInterruptEventSource *, int) {}

void AnathemaHDAEngine::stopStream()
{
	UInt32 ctl = hda->sd(SDCTL);
	hda->w8(ctl, hda->r8(ctl) & ~0x1Eu);
	WAIT_FOR(!(hda->r8(ctl) & 0x02));
}

IOReturn AnathemaHDAEngine::performAudioEngineStart()
{
	UInt32 ctl = hda->sd(SDCTL);
	stopStream();
	hda->w8(ctl, 0x01);
	WAIT_FOR(hda->r8(ctl) & 0x01);
	hda->w8(ctl, 0x00);
	if (!WAIT_FOR(!(hda->r8(ctl) & 0x01)))
		return kIOReturnTimeout;
	hda->w8(hda->sd(SDSTS), 0x1C);
	hda->w32(hda->sd(SDCBL), kBufferBytes);
	hda->w16(hda->sd(SDLVI), 1);
	hda->w16(hda->sd(SDFMT), kStreamFormat);
	hda->w32(hda->sd(SDBDPL), (UInt32)bdlPhys);
	hda->w32(hda->sd(SDBDPU), (UInt32)(bdlPhys >> 32));
	hda->w8(ctl + 2, kStreamTag << 4);
	hda->w32(INTCTL, 0x80000000u | (1u << hda->outStream));

	running = true;
	clips = mixNonZero = outNonZero = 0;
	takeTimeStamp(false);
	hda->w8(ctl, 0x06);	// run + interrupt on completion
	LOG("start, SDCTL %08x SDSTS %02x", hda->r32(ctl), hda->r8(hda->sd(SDSTS)));
	return kIOReturnSuccess;
}

IOReturn AnathemaHDAEngine::performAudioEngineStop()
{
	running = false;
	LOG("stop at LPIB %u after %u wraps", hda->r32(hda->sd(SDLPIB)), wraps);
	LOG("clip calls %u, nonzero samples: mix %u, out %u", clips, mixNonZero, outNonZero);
	stopStream();
	hda->w32(INTCTL, 0);
	return kIOReturnSuccess;
}

UInt32 AnathemaHDAEngine::getCurrentSampleFrame()
{
	return (hda->r32(hda->sd(SDLPIB)) % kBufferBytes) / kFrameBytes;
}

IOReturn AnathemaHDAEngine::performFormatChange(IOAudioStream *, const IOAudioStreamFormat *, const IOAudioSampleRate *)
{
	return kIOReturnSuccess;	// only one format is offered
}

IOReturn AnathemaHDAEngine::clipOutputSamples(const void *mixBuf, void *sampleBuf, UInt32 first, UInt32 frames,
					      const IOAudioStreamFormat *fmt, IOAudioStream *)
{
	UInt32 at = first * fmt->fNumChannels;
	UInt32 n = frames * fmt->fNumChannels;
	IOAF_Float32ToNativeInt16((const float *)mixBuf + at, (SInt16 *)sampleBuf + at, n);
	clips++;
	for (UInt32 i = at; i < at + n; i++) {	// compared as integers: no float math needed
		mixNonZero += (((const UInt32 *)mixBuf)[i] & 0x7FFFFFFF) != 0;
		outNonZero += ((const SInt16 *)sampleBuf)[i] != 0;
	}
	return kIOReturnSuccess;
}

IOReturn AnathemaHDAEngine::volumeChanged(OSObject *target, IOAudioControl *, SInt32, SInt32 v)
{
	LOG("volume %d", (int)v);
	((AnathemaHDAEngine *)target)->hda->setVolume(v);
	return kIOReturnSuccess;
}

IOReturn AnathemaHDAEngine::muteChanged(OSObject *target, IOAudioControl *, SInt32, SInt32 v)
{
	LOG("mute %d", (int)v);
	((AnathemaHDAEngine *)target)->hda->setMute(v != 0);
	return kIOReturnSuccess;
}

void AnathemaHDAEngine::stop(IOService *provider)
{
	if (irq) {
		irq->disable();
		getWorkLoop()->removeEventSource(irq);
	}
	IOAudioEngine::stop(provider);
}

void AnathemaHDAEngine::free()
{
	OSSafeReleaseNULL(irq);
	if (hda) {
		hda->freeDMA(bufMem);
		hda->freeDMA(bdlMem);
	}
	IOAudioEngine::free();
}
