#include "AnathemaHDA.h"
#include "../shared/anx_off.h"
#include "../shared/dma_low.h"
#include "../shared/pci_again.h"
#include <IOKit/IOLib.h>
#include <IOKit/audio/IOAudioBlitterLibDispatch.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>

OSDefineMetaClassAndStructors(AnathemaHDADevice, IOAudioDevice)
OSDefineMetaClassAndStructors(AnathemaHDAEngine, IOAudioEngine)

#define LOG(fmt, ...) IOLog("AnathemaHDA: " fmt "\n", ##__VA_ARGS__)

// registers and their bits are in azalia/azalia.h (HDA_*)
static const UInt32 kFrames = 16384;
static const UInt8 kJackTag = 0x10;		// unsolicited responses we ask for; azalia has 1 and 2
static const UInt32 kJackSettleMs = 150;	// a plug being pushed in makes and breaks contact
static const UInt32 kLineAgainMs = 2000;		// a loose plug must not make devices come and go all the time
static const UInt32 kScreenGoneMs = 2000;	// a change of resolution takes the screen away for a moment
static const UInt32 kScreenAgainMs = 300;	// its description is being written
static const int kUnreadLooks = 10;
static const UInt32 kSilentMs = 200;	// a stream on the link has long moved by then
static const int kMicBoostSteps = 2;		// of the pin's own steps (10 dB each on Realtek's)
static const SInt32 kStartQuarterDB = -80;	// volume before macOS has set one: -20 dB

static const UInt32 kGiveUp = 8;		// verbs without an answer in a row: a codec that is gone would hold up the wake for 10 s

static const UInt32 kStuckMs = 10, kStuckMostMs = 1000;
static const UInt32 kPollMs = 10, kRestMs = 1000, kRestMostMs = 16000;	// interrupts without end
static const UInt32 kAgainMs = 1000;		// after 1, 2, 4, 8 and 16 s it is looked for again
static const UInt32 kAgainTimes = 5;
static const UInt32 kSlowMs = 60000, kSlowTimes = 10;	// a codec that was silent from the start: then once a minute, this often
static const UInt32 kRingsMs = 2000;		// after a time-out the rings are tried again, as often; then the jacks are asked instead

// on the controller, left by a driver that was unloaded for the next one
static const char kWasHere[] = "AnathemaHDA was here";

// 10 ms at most. A chip that answers does so in the first; without one no processor should be kept busy for the rest
static inline void waitStep(int i)
{
	if (i < 100)
		IODelay(10);
	else
		IOSleep(1);
}
static const int kWaitSteps = 109;
// what was seen counts: asked once more, one wrong answer would undo it
#define WAIT_FOR(cond) ({ bool is_ = (cond); for (int w_ = 0; w_ < kWaitSteps && !is_; w_++) { waitStep(w_); is_ = (cond); } is_; })

// --- what azalia/ needs from us -----------------------------------------------

extern "C" int azalia_codec_find_defdac(codec_t *, int, int);	// azalia.h leaves it out

extern "C" void *az_alloc(size_t size)
{
	// OpenBSD's gives a pointer for 0 bytes too, and azalia takes NULL for a failure
	UInt64 *p = (UInt64 *)IOMalloc(size + 16);
	if (!p)
		return nullptr;
	bzero(p, size + 16);
	p[0] = size + 16;
	return p + 2;
}

extern "C" void az_free(void *v)
{
	if (v)
		IOFree((UInt64 *)v - 2, (vm_size_t)((UInt64 *)v)[-2]);
}

extern "C" int azalia_comresp(const codec_t *codec, nid_t nid, uint32_t control, uint32_t param, uint32_t *result)
{
	UInt32 r = 0;
	AnathemaHDADevice *hda = (AnathemaHDADevice *)codec->az;
	if (!hda->command(((UInt32)codec->address << 28) | ((UInt32)nid << 20) | (control << 8) | param, &r))
		return ETIMEDOUT;
	if (result)
		*result = r;
	return 0;
}

// --- controller -------------------------------------------------------------

IOBufferMemoryDescriptor *AnathemaHDADevice::allocDMA(UInt32 size, UInt64 *phys)
{
	IOBufferMemoryDescriptor *m = anaDmaBelow(ANA_DMA_4G, size);
	if (!m)
		return nullptr;
	if (m->prepare() != kIOReturnSuccess) {
		m->release();
		return nullptr;
	}
	bzero(m->getBytesNoCopy(), size);
	IOByteCount len = 0;
	*phys = m->getPhysicalSegment(0, &len, kIOMemoryMapperNone);
	if (!anaDmaIsBelow(ANA_DMA_4G, *phys, size)) {
		LOG("DMA memory out of the controller's reach: 0x%llx", *phys);
		m->complete();
		m->release();
		return nullptr;
	}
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

// HD Audio in Intel's 700 series on-package chipset: 8086:51c8 to 51cf (763122-001, "Device and Revision ID"). With its
// sound processor on, the firmware gives it class 0401 (764889-001 p. 164: the sub class is the firmware's to write), which
// says nothing about what it is, so Info.plist matches these ids and no other device of that class. FreeBSD's hdac_probe
// takes the ids it knows the same way. Page numbers below are the PDF's
static const UInt32 kPCH = 0x51c88086, kPCHMask = 0xfff8ffff;
enum { kLLCH = 0x14, kPipesId = 3, kPPCTL = 4, kCGCTL = 0x48, kMiscGating = 0x40 };

static UInt32 streamsOf(UInt16 cap)	// as many as INTCTL has bits for
{
	return IOMin(30, HDA_GCAP_ISS(cap) + HDA_GCAP_OSS(cap) + HDA_GCAP_BSS(cap));
}

// The rings' and every stream's RUN bit have to read 0 before the reset bit is cleared (764889 p. 198); FreeBSD's
// hdac_reset stops them too. The firmware may have left them on
void AnathemaHDADevice::stopDMA()
{
	UInt32 g = r32(HDA_GCTL), left = 0;
	if (g == 0xffffffff || !(g & HDA_GCTL_CRST))	// no power, or in reset
		return;
	w8(HDA_CORBCTL, 0);
	w8(HDA_RIRBCTL, 0);
	for (UInt32 i = 0, n = streamsOf(r16(HDA_GCAP)); i < n; i++) {
		UInt32 ctl = HDA_SD_BASE + 0x20 * i + HDA_SD_CTL;
		if (!(r8(ctl) & HDA_SD_CTL_RUN))
			continue;
		w8(ctl, 0);
		if (!WAIT_FOR(!(r8(ctl) & HDA_SD_CTL_RUN)))
			left |= 1u << i;
	}
	if (!WAIT_FOR(!(r8(HDA_CORBCTL) & HDA_CORBCTL_CORBRUN) && !(r8(HDA_RIRBCTL) & HDA_RIRBCTL_RIRBDMAEN)) || left)
		LOG("does not stop before the reset: CORBCTL %02x, RIRBCTL %02x, streams %08x", r8(HDA_CORBCTL), r8(HDA_RIRBCTL), left);
}

bool AnathemaHDADevice::resetController()
{
	UInt32 gating = ungated ? pci->configRead32(kCGCTL) : 0;
	bool hold = gating != 0xffffffff && (gating & kMiscGating), ok;

	stopDMA();
	if (hold)
		pci->configWrite32(kCGCTL, gating & ~kMiscGating);
	w32(HDA_GCTL, r32(HDA_GCTL) & ~HDA_GCTL_CRST);
	if ((ok = WAIT_FOR(!(r32(HDA_GCTL) & HDA_GCTL_CRST)))) {
		IODelay(200);
		w32(HDA_GCTL, r32(HDA_GCTL) | HDA_GCTL_CRST);
		if ((ok = WAIT_FOR(r32(HDA_GCTL) & HDA_GCTL_CRST)))
			IOSleep(2);	// codecs need 521 us to enumerate
	}
	if (hold)
		pci->configWrite32(kCGCTL, gating);
	if (ok && pch)
		streamsToLink();
	return ok;
}

// The registers of the processing pipes, 0: it has none. Found through the list of extras (764889 p. 200 and 261)
UInt32 AnathemaHDADevice::pipes()
{
	UInt32 at = r16(kLLCH);
	for (int i = 0; i < 16 && at >= 0x80 && !(at & 3) && at + 8 <= map->getLength(); i++) {
		UInt32 head = r32(at);
		if (head == 0xffffffff)
			break;
		if (((head >> 16) & 0xfff) == kPipesId)
			return at;
		at = head & 0xffff;
	}
	return 0;
}

// A stream whose bit is set in PPCTL goes to the sound processor instead of the link, and without its firmware nowhere
// (764889 p. 262). 0 is the register's default and sends them all past it. The bits may only change with the stream
// stopped and reset
void AnathemaHDADevice::streamsToLink()
{
	UInt32 at = pipes(), was = at ? r32(at + kPPCTL) : 0;
	if (!was || was == 0xffffffff)
		return;
	for (UInt32 i = 0, n = IOMin(16, streamsOf(r16(HDA_GCAP))); i < n; i++) {
		UInt32 ctl = HDA_SD_BASE + 0x20 * i + HDA_SD_CTL;
		if (!(was & (1u << i)))
			continue;
		w8(ctl, HDA_SD_CTL_SRST);
		WAIT_FOR(r8(ctl) & HDA_SD_CTL_SRST);
		w8(ctl, 0);
		WAIT_FOR(!(r8(ctl) & HDA_SD_CTL_SRST));
	}
	w32(at + kPPCTL, 0);
	LOG("the sound processor had the streams, now the link has them (PPCTL %08x, was %08x)", r32(at + kPPCTL), was);
}

bool AnathemaHDADevice::ringsAnswer()
{
	UInt32 there = r16(HDA_STATESTS) & 0x7fff, id = 0;
	return there && command((UInt32)__builtin_ctz(there) << 28 | CORB_GET_PARAMETER << 8 | COP_VENDOR_ID, &id, true);
}

// Rings that stay silent after a reset: perhaps the reset got lost. Once more with clock saving off, which 335193 p. 255
// leaves to the driver (config 48h, bit 6). 764889 does not describe that register for this chip and no public document
// asks for this, so a controller that answers never has it written. Without success the immediate commands are tried
void AnathemaHDADevice::checkRings()
{
	if (!pch || ringsAnswer() || ungated || r32(HDA_GCTL) == 0xffffffff)
		return;
	ungated = true;
	bool ok = resetController();
	w32(HDA_INTCTL, 0);
	ungated = setupRings() && ok && ringsAnswer();
	if (!gateTold)
		LOG("the rings were silent after the reset; with clock saving off (48h: %08x) they %s", pci->configRead32(kCGCTL),
		    ungated ? "answer" : "still are");
	gateTold = true;
}

static UInt16 ringSize(UInt8 reg, UInt8 *sel)
{
	if (reg & HDA_CORBSIZE_CORBSZCAP_256) { *sel = HDA_CORBSIZE_CORBSIZE_256; return 256; }
	if (reg & HDA_CORBSIZE_CORBSZCAP_16) { *sel = HDA_CORBSIZE_CORBSIZE_16; return 16; }
	*sel = HDA_CORBSIZE_CORBSIZE_2;
	return 2;
}

bool AnathemaHDADevice::setupRings()
{
	if (!ringMem)	// kept over a system sleep
		ringMem = allocDMA(4096, &ringPhys);
	if (!ringMem)
		return false;
	corb = (volatile UInt32 *)ringMem->getBytesNoCopy();
	rirb = (volatile UInt64 *)((UInt8 *)ringMem->getBytesNoCopy() + 1024);

	w8(HDA_CORBCTL, 0);
	w8(HDA_RIRBCTL, 0);
	UInt8 csel, rsel;
	if (!ringSizes[0]) {	// what it can do stays the same over a sleep
		ringSizes[0] = r8(HDA_CORBSIZE);
		ringSizes[1] = r8(HDA_RIRBSIZE);
	}
	corbEntries = ringSize(ringSizes[0], &csel);
	rirbEntries = ringSize(ringSizes[1], &rsel);
	w8(HDA_CORBSIZE, csel);
	w8(HDA_RIRBSIZE, rsel);
	w32(HDA_CORBLBASE, (UInt32)ringPhys);
	w32(HDA_CORBUBASE, (UInt32)(ringPhys >> 32));
	w32(HDA_RIRBLBASE, (UInt32)(ringPhys + 1024));
	w32(HDA_RIRBUBASE, (UInt32)((ringPhys + 1024) >> 32));
	w16(HDA_CORBWP, corbWrite = 0);
	// the read pointer reset bit does not read back on every controller, so don't insist on it
	w16(HDA_CORBRP, HDA_CORBRP_CORBRPRST);
	WAIT_FOR(r16(HDA_CORBRP) & HDA_CORBRP_CORBRPRST);
	w16(HDA_CORBRP, 0);
	WAIT_FOR(!(r16(HDA_CORBRP) & HDA_CORBRP_CORBRPRST));
	w16(HDA_RIRBWP, HDA_RIRBWP_RIRBWPRST);
	rirbRead = 0;
	w16(HDA_RINTCNT, 1);	// an unsolicited response is to be heard of at once
	w8(HDA_CORBCTL, HDA_CORBCTL_CORBRUN);
	w8(HDA_RIRBCTL, HDA_RIRBCTL_RIRBDMAEN | HDA_RIRBCTL_RINTCTL);
	return true;
}

// takes what has arrived: unsolicited responses are kept for later, an answer is returned. With cmdLock held.
// An answer that the display codec gave too late is not the analog codec's, nor the other way round
bool AnathemaHDADevice::pollRing(UInt32 *resp, UInt32 from)
{
	for (;;) {
		UInt16 raw = r16(HDA_RIRBWP), wp = raw & HDA_RIRBWP_RIRBWP;
		// twice the same: after one wrong answer an old response would be taken for this one
		if (raw == 0xffff || (wp != rirbRead && r16(HDA_RIRBWP) != raw) || wp >= rirbEntries || wp == rirbRead)	// all ones: the controller has no power
			return false;
		rirbRead = (rirbRead + 1) % rirbEntries;
		UInt64 e = rirb[rirbRead];
		if ((e >> 32) & RIRB_RESP_UNSOL) {
			unsolFrom[unsolWrite % 16] = RIRB_RESP_CODEC(e >> 32);
			unsol[unsolWrite++ % 16] = (UInt32)e;
		} else if (mixed && RIRB_RESP_CODEC(e >> 32) != from) {
			continue;
		} else if (resp) {
			*resp = (UInt32)e;
			return true;
		}
	}
}

bool AnathemaHDADevice::command(UInt32 v, UInt32 *resp, bool spare)
{
	bool ok = false;

	// a volume set meanwhile is kept, and wakeCodec() gives it to the codec
	if (asleep)
		return false;
	IOLockLock(cmdLock);
	if (!immediate) {
		UInt32 late;
		while (pollRing(&late, v >> 28))	// an answer to a command that was given up
			;
		UInt16 wp = corbWrite = (corbWrite + 1) % corbEntries;	// not asked of the chip: a wrong answer would send old verbs again
		corb[wp] = v;
		__asm__ volatile("sfence" ::: "memory");
		w16(HDA_CORBWP, wp);
		for (int i = 0; i < kWaitSteps && !ok; i++) {
			w8(HDA_RIRBSTS, HDA_RIRBSTS_RIRBOIS | HDA_RIRBSTS_RINTFL);
			if (!(ok = pollRing(resp, v >> 28)))
				waitStep(i);
		}
		if (!ok && !spare) {
			if (!looks)
				LOG("CORB/RIRB timed out, switching to immediate commands");
			immediate = true;
			w8(HDA_CORBCTL, 0);
			w8(HDA_RIRBCTL, 0);
			if (ringsDelay && !waking)	// the jacks' reports come by the rings only
				ringsDelay->setTimeoutMS(kRingsMs);
		}
	}
	if (!ok && immediate && WAIT_FOR(!(r16(HDA_IRS) & HDA_IRS_ICB))) {
		w16(HDA_IRS, HDA_IRS_IRV);
		w32(HDA_IC, v);
		w16(HDA_IRS, HDA_IRS_ICB);
		if ((ok = WAIT_FOR((r16(HDA_IRS) & (HDA_IRS_IRV | HDA_IRS_ICB)) == HDA_IRS_IRV)))
			*resp = r32(HDA_IR);
		else
			w16(HDA_IRS, HDA_IRS_IRV);	// give it up, or it counts as busy for every later command
	}
	bool more = unsolRead != unsolWrite;
	IOLockUnlock(cmdLock);
	if (ok)
		unanswered = 0;
	else if (!spare && (++unanswered >= kGiveUp || r32(HDA_GCTL) == 0xffffffff) && (waking || irq) && !asleep) {
		asleep = true;
		if (!waking) {	// in use: on battery or by a fault its power went
			LOG("the codec does not answer any more (GCTL %08x)", r32(HDA_GCTL));
			lookAgain();
		}
	}
	if (more && irq)	// its interrupt has been answered here
		irq->signalInterrupt();
	return ok;
}

// --- interrupts ---------------------------------------------------------------

// in primary interrupt context, so that the time stamps are accurate
bool AnathemaHDADevice::interruptFilter(OSObject *owner, IOFilterInterruptEventSource *)
{
	AnathemaHDADevice *d = (AnathemaHDADevice *)owner;
	bool codecToo = false;

	anaCame(&d->storm);
	// a message is sent when the status goes from nothing to something, so leave nothing behind
	for (int i = 0; i < 8; i++) {
		UInt32 raw = d->r32(HDA_INTSTS), sts = raw & d->intctl;
		if (raw == 0xFFFFFFFF || !(sts & (HDA_INTSTS_SIS | HDA_INTSTS_CIS)))	// all ones: it has no power
			return codecToo || (!d->asleep && !d->resting && d->storm.came - d->storm.seen >= ANA_STORM_IDLE);
		for (int k = 0; k < ANA_HDA_ENGINES; k++)
			if (d->engines[k] && (sts & (1u << d->engines[k]->index)))
				d->engines[k]->streamInterrupt();
		if (sts & HDA_INTSTS_CIS) {
			d->w8(HDA_RIRBSTS, HDA_RIRBSTS_RIRBOIS | HDA_RIRBSTS_RINTFL);
			codecToo = true;
		}
	}
	// a line that stays up would keep a processor here for ever: off, and on again after a pause that grows
	d->w32(HDA_INTCTL, 0);
	d->stuck = true;
	return true;
}

// on the work loop: what the codec had to say unasked
void AnathemaHDADevice::interrupt(OSObject *owner, IOInterruptEventSource *, int)
{
	AnathemaHDADevice *d = (AnathemaHDADevice *)owner;
	bool jacks = false, screens = false;

	if (d->asleep)
		return;
	if (d->stuck) {
		d->stuck = false;
		if (!d->stuckPause)
			LOG("an interrupt does not go away: pauses from now on");
		d->stuckPause = d->stuckPause ? IOMin(d->stuckPause * 2, kStuckMostMs) : kStuckMs;
		d->again->setTimeoutMS(d->stuckPause);
	}
	IOLockLock(d->cmdLock);
	d->pollRing(nullptr);
	IOLockUnlock(d->cmdLock);
	bool spoke = d->unsolRead != d->unsolWrite;
	while (d->unsolRead != d->unsolWrite) {
		UInt32 at = d->unsolRead++ % 16;
		int t = RIRB_UNSOL_TAG(d->unsol[at]);
		if (d->hdmi.there() && d->unsolFrom[at] == d->hdmi.address) {
			d->hdmi.unsolicited(d->unsol[at]);
			screens = true;
			continue;
		}
		if (t == AZ_TAG_SPKR || t == AZ_TAG_PLAYVOL)
			azalia_unsol_event(&d->codec, t);
		jacks |= t == kJackTag || t == AZ_TAG_SPKR;
	}
	if (jacks)
		d->jackDelay->setTimeoutMS(kJackSettleMs);
	if (screens)
		d->screenDelay->setTimeoutMS(kJackSettleMs);
	if (!d->resting && anaStorm(&d->storm, spoke))
		d->rest();
}

// Interrupts without end, 20000 a second kept 2.7 processors busy: its messages go off for a while that grows, and the
// timer looks after the streams and the codec, so the sound goes on.
void AnathemaHDADevice::rest()
{
	UInt64 now = anaNow();

	if (!restMs)
		LOG("interrupts without end, doing without them for now");
	restMs = restMs && now - restUntil < 60000000000ULL ? IOMin(restMs * 2, kRestMostMs) : kRestMs;
	restUntil = now + restMs * 1000000ULL;
	resting = true;
	w32(HDA_INTCTL, 0);	// first: with its messages off it would use the wired line
	anaPCIMute(pci, true, &msiControl);
	again->setTimeoutMS(kPollMs);
}

// the caller switches HDA_INTCTL on again, if it wants to
void AnathemaHDADevice::endRest()
{
	if (!resting)
		return;
	anaPCIMute(pci, false, &msiControl);
	resting = false;
	anaStormFrom(&storm);
}

void AnathemaHDADevice::jackTimer(OSObject *owner, IOTimerEventSource *)
{
	AnathemaHDADevice *d = (AnathemaHDADevice *)owner;

	if (!d->asleep) {	// a pin that doesn't answer counts as plugged in
		d->jacksChanged(false);
		d->showLine();
	}
}

// One lost answer is no reason to do without the rings for good: no jack would report a plug any more until the next
// sleep. If they stay silent the jacks are asked at every turn.
void AnathemaHDADevice::ringsTimer(OSObject *owner, IOTimerEventSource *)
{
	AnathemaHDADevice *d = (AnathemaHDADevice *)owner;

	if (d->asleep || !d->immediate)
		return;
	if (d->ringTries < kAgainTimes) {
		d->ringTries++;
		IOLockLock(d->cmdLock);
		d->immediate = !d->setupRings();
		IOLockUnlock(d->cmdLock);
		if (!d->immediate && d->ringsAnswer() && !d->immediate) {
			LOG("CORB/RIRB answer again");
			d->jackDelay->setTimeoutMS(kJackSettleMs);	// what was plugged in meanwhile
			return;
		}
		IOLockLock(d->cmdLock);
		d->immediate = true;
		d->w8(HDA_CORBCTL, 0);
		d->w8(HDA_RIRBCTL, 0);
		IOLockUnlock(d->cmdLock);
	}
	jackTimer(d, nullptr);
	if (!d->asleep)
		d->ringsDelay->setTimeoutMS(kRingsMs);
}

void AnathemaHDADevice::lookAgain()
{
	w32(HDA_INTCTL, 0);
	lost = true;
	tries = 0;
	again->setTimeoutMS(kAgainMs);
}

void AnathemaHDADevice::againTimer(OSObject *owner, IOTimerEventSource *)
{
	AnathemaHDADevice *d = (AnathemaHDADevice *)owner;

	if (!d->asleep && d->resting && anaNow() < d->restUntil) {
		if (interruptFilter(d, d->irq))
			interrupt(d, d->irq, 1);
		if (!d->asleep)		// else it was lost just now, and the timer is set for that
			d->again->setTimeoutMS(kPollMs);
	} else if (!d->asleep) {
		d->endRest();
		d->w32(HDA_INTCTL, d->intctl);	// after a stuck interrupt too
	} else if (d->lost) {
		if (!d->goOn() && ++d->tries < kAgainTimes)
			d->again->setTimeoutMS(kAgainMs << d->tries);
	}
}

bool AnathemaHDADevice::goOn()
{
	if (!bringBack(1))
		return false;
	for (int i = 0; i < ANA_HDA_ENGINES; i++)	// what played goes on
		if (engines[i] && engines[i]->running)
			engines[i]->performAudioEngineStart();
	return true;
}

// Nobody answered when macOS started, only later: the start does not wait for it, this timer looks again. Between two
// looks nothing is held, and nothing but the timer is left to cancel
void AnathemaHDADevice::codecTimer(OSObject *owner, IOTimerEventSource *)
{
	AnathemaHDADevice *d = (AnathemaHDADevice *)owner;

	if (d->over || d->isInactive() || !d->missing())
		return;
	d->looks++;
	d->lookForCodec();
	if (!d->missing())
		d->looks = 0;
	else if (d->looks < kAgainTimes)
		d->codecDelay->setTimeoutMS(kAgainMs << d->looks);
	else if (d->looks < kAgainTimes + kSlowTimes)
		d->codecDelay->setTimeoutMS(kSlowMs);
	else
		LOG("still no codec that can be used: not looked for any more until the next sleep");
}

// on the work loop: the link, the rings, all codecs and their engines from nothing
void AnathemaHDADevice::lookForCodec()
{
	if (pci->configRead32(kIOPCIConfigVendorID) == 0xffffffff)
		return;
	if (hdmi.there()) {	// the screens' sound is not disturbed before the other codec answers, and not while it plays
		UInt32 id = 0;
		bool speaks = false;
		for (UInt32 a = 0; a < HDA_MAX_CODECS && !asleep && !speaks; a++)
			speaks = (unheard & (1u << a)) && command(a << 28 | CORB_GET_PARAMETER << 8 | COP_VENDOR_ID, &id, true);
		if (!speaks)
			return;
		for (int i = 0; i < ANA_HDA_ENGINES; i++)
			if (engines[i] && engines[i]->running) {
				looks--;
				return;
			}
		screenDelay->cancelTimeout();
		again->cancelTimeout();
		forget();
	}
	if (anaPCIBack(&back, pci, kIOPCIConfigBaseAddress0, false))
		LOG("its addresses were lost, written back");
	setUpPCI();
	waking = true;	// a codec that falls silent on the way is given up soon, and looked for by codecTimer()
	UInt16 before = unheard;
	bool ok = resetController();
	w32(HDA_INTCTL, 0);
	unsolRead = unsolWrite;
	immediate = asleep = false;
	unanswered = ringTries = 0;
	if (ok && (ok = setupRings())) {
		checkRings();
		ok = openCodecs() && !asleep;
	}
	waking = false;
	if (ok) {
		stuck = false;
		endRest();
		intctl = HDA_INTCTL_GIE | HDA_INTCTL_CIE;
		w32(HDA_INTCTL, intctl);
		w32(HDA_GCTL, r32(HDA_GCTL) | HDA_GCTL_CRST | HDA_GCTL_UNSOL);
		if (codecOpen)
			LOG("the codec that was silent at the start answers now");
		if ((ok = offer(pci->getProperty(kWasHere) || audioRuns())))
			anaPCIBackKeep(&back, pci, kIOPCIConfigBaseAddress0);
	}
	if (ok)
		return;
	unheard |= before;	// whatever it was, silence again or no memory: the next look may do better
	forget();
	w32(HDA_INTCTL, 0);
	asleep = true;
}

// as before the first codec was opened
void AnathemaHDADevice::forget()
{
	for (int i = 0; i < ANA_HDA_ENGINES; i++)
		if (engines[i])
			dropEngine(i);
	if (codecOpen)
		azalia_codec_delete(&codec);
	codecOpen = false;
	hdmi.npins = 0;
	bzero(nOut, sizeof(nOut));
	nInputs = 0;
	way = kAnaHDASpeakers;
	bzero(connected, sizeof(connected));
	lineIn = lineEmpty = lineUsed = lineMuted = split = false;
	lineDacs = 0;
	lineGone = 0;
}

void AnathemaHDADevice::tearDownInterrupt()
{
	if (regs)
		w32(HDA_INTCTL, 0);
	if (irq) {
		irq->disable();
		getWorkLoop()->removeEventSource(irq);
		OSSafeReleaseNULL(irq);
	}
	if (jackDelay) {
		jackDelay->cancelTimeout();
		getWorkLoop()->removeEventSource(jackDelay);
		OSSafeReleaseNULL(jackDelay);
	}
	if (ringsDelay) {
		ringsDelay->cancelTimeout();
		getWorkLoop()->removeEventSource(ringsDelay);
		OSSafeReleaseNULL(ringsDelay);
	}
	if (codecDelay) {
		codecDelay->cancelTimeout();
		getWorkLoop()->removeEventSource(codecDelay);
		OSSafeReleaseNULL(codecDelay);
	}
	if (again) {
		again->cancelTimeout();
		getWorkLoop()->removeEventSource(again);
		OSSafeReleaseNULL(again);
	}
	if (screenDelay) {
		screenDelay->cancelTimeout();
		getWorkLoop()->removeEventSource(screenDelay);
		OSSafeReleaseNULL(screenDelay);
	}
	if (silentDelay) {
		silentDelay->cancelTimeout();
		getWorkLoop()->removeEventSource(silentDelay);
		OSSafeReleaseNULL(silentDelay);
	}
	endRest();	// now nothing can ask for another; the next driver finds its messages as we did
}

void AnathemaHDADevice::streamInterrupt(UInt32 index, bool on)
{
	intctl = on ? intctl | (1u << index) : intctl & ~(1u << index);
	if (!resting)
		w32(HDA_INTCTL, intctl);
}

bool AnathemaHDADevice::setUpInterrupt()
{
	// prefer MSI, legacy INTx lines are often shared and badly routed on PCs
	int index = 0, type = 0;
	for (int i = 0; pci->getInterruptType(i, &type) == kIOReturnSuccess; i++)
		if (type & kIOInterruptTypePCIMessaged) {
			index = i;
			break;
		}
	irq = IOFilterInterruptEventSource::filterInterruptEventSource(this, interrupt, interruptFilter, pci, index);
	jackDelay = IOTimerEventSource::timerEventSource(this, jackTimer);
	screenDelay = IOTimerEventSource::timerEventSource(this, screenTimer);
	silentDelay = IOTimerEventSource::timerEventSource(this, silentTimer);
	again = IOTimerEventSource::timerEventSource(this, againTimer);
	ringsDelay = IOTimerEventSource::timerEventSource(this, ringsTimer);
	codecDelay = IOTimerEventSource::timerEventSource(this, codecTimer);
	if (!ringsDelay || getWorkLoop()->addEventSource(ringsDelay) != kIOReturnSuccess ||
	    !codecDelay || getWorkLoop()->addEventSource(codecDelay) != kIOReturnSuccess)
		return false;
	if (!irq || !jackDelay || !screenDelay || !silentDelay || !again || getWorkLoop()->addEventSource(again) != kIOReturnSuccess ||
	    getWorkLoop()->addEventSource(irq) != kIOReturnSuccess ||
	    getWorkLoop()->addEventSource(jackDelay) != kIOReturnSuccess ||
	    getWorkLoop()->addEventSource(screenDelay) != kIOReturnSuccess ||
	    getWorkLoop()->addEventSource(silentDelay) != kIOReturnSuccess)
		return false;
	stuckPause = restMs = 0;
	anaStormFrom(&storm);
	irq->enable();
	intctl = HDA_INTCTL_GIE | HDA_INTCTL_CIE;
	w32(HDA_INTCTL, intctl);
	w32(HDA_GCTL, r32(HDA_GCTL) | HDA_GCTL_CRST | HDA_GCTL_UNSOL);
	return true;
}

// --- codec --------------------------------------------------------------------

// the first codec with analog jacks; one for screens is openHDMI's
bool AnathemaHDADevice::openCodec()
{
	UInt16 there = r16(HDA_STATESTS) & HDA_STATESTS_SDIWAKE;
	const bool rings = !immediate;

	unheard = there ? 0 : HDA_STATESTS_SDIWAKE;
	if (!looks)
		LOG("controller %04x:%04x gcap %04x codecs %04x", pci->configRead16(kIOPCIConfigVendorID),
		    pci->configRead16(kIOPCIConfigDeviceID), gcap, there);
	for (int a = 0; a < HDA_MAX_CODECS; a++) {
		if (!(there & (1u << a)))
			continue;
		bzero(&codec, sizeof(codec));
		codec.az = (struct azalia_t *)this;
		codec.address = a;
		codec.subid = pci->configRead32(kIOPCIConfigSubSystemVendorID);
		unanswered = 0;
		int err = azalia_codec_init(&codec);
		if (!err && codec.codec_type == AZ_CODEC_TYPE_ANALOG && codec.dacs.ngroups > 0 && !azalia_mixer_default(&codec)) {
			LOG("codec %d: %s (%08x, subsystem %08x)", a, codec.name ? codec.name : "unknown", codec.vid, codec.subid);
			codecOpen = true;
			return true;
		}
		if (err && unanswered)
			unheard |= 1u << a;
		if (!looks)
			LOG("codec %d (%08x) is not used: %s", a, codec.vid, err ? "it did not start" : "no analog output");
		azalia_codec_delete(&codec);
		if (rings && immediate)		// a silent one must not cost the next one, which may be the screens', the rings
			immediate = !setupRings();
	}
	return false;
}

// Some Realtek codecs can have the external amplifier's power (EAPD) taken out of the pin verb's hands by a bit of a
// processing coefficient, in the vendor widget 0x20: azalia turns EAPD on, and speakers and jack stay silent. Clear, the
// verb controls it. Bit 1 of coefficient 7 of the ALC898, ALC1150, ALC1200, ALC1220 (under both its ids) is known from
// Linux only, sound/hda/codecs/realtek/realtek.c (alc_fill_eapd_coef); OpenBSD does not touch it. That fact is all that
// was taken: this code is ours. Bit 15 of coefficient 4 of the ALC269VC comes from the description of our simulated one;
// what older revisions under the same id keep there is not known, they are left alone. Wanted after every reset.
void AnathemaHDADevice::eapdToVerb()
{
	static const struct { uint32_t vid, index, taken; } known[] = {
		{ 0x10ec0269, 4, 0x8000 }, { 0x10ec0899, 7, 2 }, { 0x10ec0900, 7, 2 }, { 0x10ec0b00, 7, 2 },
		{ 0x10ec1168, 7, 2 }, { 0x10ec1220, 7, 2 }
	};
	const nid_t vendor = 0x20;

	for (auto &k : known) {
		if (codec.vid != k.vid)
			continue;
		uint32_t rev = 0;
		if (k.vid == 0x10ec0269 && (azalia_comresp(&codec, CORB_NID_ROOT, CORB_GET_PARAMETER, COP_REVISION_ID, &rev) ||
		    COP_RID_REVISION(rev) != 2))
			return;
		// written from what was read, so only from an answer that came twice, and looked at again afterwards.
		// The index moves on with every access
		uint32_t last = ~0u, v = 0;
		bool told = false;
		for (int i = 0; i < 8; i++, last = v) {
			if (azalia_comresp(&codec, vendor, CORB_SET_COEFFICIENT_INDEX, k.index, nullptr) ||
			    azalia_comresp(&codec, vendor, CORB_GET_PROCESSING_COEFFICIENT, 0, &v))
				return;
			if (v > 0xffff || v != last)
				continue;
			if (!(v & k.taken))
				return;
			azalia_comresp(&codec, vendor, CORB_SET_COEFFICIENT_INDEX, k.index, nullptr);
			azalia_comresp(&codec, vendor, CORB_SET_PROCESSING_COEFFICIENT, v & ~k.taken, nullptr);
			if (!told)
				LOG("coefficient %u was %04x: EAPD given back to the pins", k.index, v);
			told = true;
			v = ~0u;
		}
		return;
	}
}

// false: the codec did not answer
bool AnathemaHDADevice::muteAmp(nid_t nid, bool output, int index, bool mute)
{
	uint32_t caps = output ? codec.w[nid].outamp_cap : codec.w[nid].inamp_cap;
	static const uint32_t side[2][2] = { { CORB_GAGM_LEFT, CORB_AGM_LEFT }, { CORB_GAGM_RIGHT, CORB_AGM_RIGHT } };
	bool ok = true;

	if (!(codec.w[nid].widgetcap & (output ? COP_AWCAP_OUTAMP : COP_AWCAP_INAMP)) || !(caps & COP_AMPCAP_MUTE))
		return true;
	for (int s = 0; s < WIDGET_CHANNELS(&codec.w[nid]); s++) {
		uint32_t v = 0;
		// its gain has to be known: written as 0 it would stay there
		if (azalia_comresp(&codec, nid, CORB_GET_AMPLIFIER_GAIN_MUTE,
				   (output ? CORB_GAGM_OUTPUT : CORB_GAGM_INPUT | index) | side[s][0], &v) ||
		    azalia_comresp(&codec, nid, CORB_SET_AMPLIFIER_GAIN_MUTE,
				   (output ? CORB_AGM_OUTPUT : CORB_AGM_INPUT | (index << CORB_AGM_INDEX_SHIFT)) | side[s][1] |
				   CORB_GAGM_GAIN(v) | (mute ? CORB_AGM_MUTE : 0), nullptr))
			ok = false;
	}
	return ok;
}

// sorts the jacks into what macOS is shown, and undoes what a mixer(1) user would have set up by hand
void AnathemaHDADevice::setUpRouting()
{
	auto add = [&](AnaHDAWay to, nid_t pin) {
		for (int i = 0; i < nOut[to]; i++)
			if (outPins[to][i] == pin)
				return;
		if (nOut[to] < 8)
			outPins[to][nOut[to]++] = pin;
	};
	for (int i = 0; i < codec.nopins; i++) {
		nid_t pin = codec.opins[i].nid;
		const widget_t *w = &codec.w[pin];
		LOG("output pin %02x (%s, %08x) <- dac %02x", pin, w->name, w->d.pin.config, codec.opins[i].conv);
		if (w->d.pin.device == CORB_CD_HEADPHONE)
			add(kAnaHDAHeadphones, pin);
		else if (w->d.pin.device == CORB_CD_LINEOUT || w->d.pin.device == CORB_CD_SPEAKER)
			add(w->d.pin.device == CORB_CD_LINEOUT ? kAnaHDALineOut : kAnaHDASpeakers, pin);
	}
	if (codec.speaker != -1)
		add(kAnaHDASpeakers, codec.speaker);
	if (codec.speaker2 != -1)
		add(kAnaHDASpeakers, codec.speaker2);
	for (int i = 0; i < nOut[kAnaHDAHeadphones]; i++) {
		mixer_ctrl_t mc = {};
		nid_t pin = outPins[kAnaHDAHeadphones][i];
		mc.type = AUDIO_MIXER_ENUM;
		mc.un.ord = 1;
		if (codec.w[pin].d.pin.cap & COP_PINCAP_HEADPHONE)
			azalia_mixer_set(&codec, pin, MI_TARGET_PINBOOST, &mc);
	}

	// azalia leaves every input audible in the outputs: no microphone in the speakers here
	nid_t i;
	FOR_EACH_WIDGET(&codec, i) {
		const widget_t *w = &codec.w[i];
		if (w->type != COP_AWTYPE_AUDIO_MIXER || w->mixer_class == AZ_CLASS_RECORD)
			continue;
		for (int k = 0; k < w->nconnections; k++)
			if (i == codec.input_mixer || (codec.input_mixer != -1 && w->connections[k] == codec.input_mixer))
				muteAmp(i, false, k, true);
	}

	// the amplifier that the volume control moves
	for (int k = 0; k < codec.playvols.nslaves; k++) {
		uint32_t caps = codec.w[codec.playvols.slaves[k]].outamp_cap;
		if ((codec.playvols.cur & (1 << k)) && COP_AMPCAP_NUMSTEPS(caps)) {
			volCaps = caps;
			break;
		}
	}
	SInt32 start = (SInt32)COP_AMPCAP_OFFSET(volCaps) + kStartQuarterDB / (SInt32)(COP_AMPCAP_STEPSIZE(volCaps) + 1);
	for (int i = 0; i < kAnaHDAWays; i++)
		volumes[i] = start < 0 ? COP_AMPCAP_OFFSET(volCaps) : start;
	split = canSplit();
	applyVolume();
	// azalia mutes the speakers by itself for every jack; here a line out has its own rules
	for (int i = 0; nOut[kAnaHDASpeakers] && i < codec.nsense_pins; i++)
		if (codec.w[codec.sense_pins[i]].d.pin.device == CORB_CD_LINEOUT)
			codec.spkr_muters &= ~(1 << i);

	if (codec.adcs.ngroups < 1 || (codec.w[codec.adcs.groups[0].conv[0]].widgetcap & COP_AWCAP_DIGITAL))
		return;
	adcCaps = codec.w[codec.adcs.groups[0].conv[0]].inamp_cap;
	bool rearMic = false, builtIn = false;
	auto addInput = [&](nid_t pin) {
		const widget_t *w = &codec.w[pin];
		// one ADC that hears it is enough: the first of a laptop's ALC256, 257 or 294 hears only the internal microphone
		const convgroup_t *g = &codec.adcs.groups[0];
		bool heard = false;
		for (int k = 0; k < g->nconv && !heard; k++)
			heard = azalia_codec_fnode(&codec, pin, g->conv[k], 0) >= 0;
		if (nInputs >= ANA_HDA_INPUTS || !heard)
			return;
		int side = CORB_CD_LOC_GEO(w->d.pin.config);
		bool mic = w->d.pin.device == CORB_CD_MICIN;
		Input &in = inputs[nInputs];
		in.pin = pin;
		in.gain = COP_AMPCAP_OFFSET(adcCaps);
		if (mic && CORB_CD_PORT(w->d.pin.config) == CORB_CD_FIXED) {
			in.code = kIOAudioSelectorControlSelectionValueInternalMicrophone;
			in.name = builtIn ? "Internal Microphone 2" : "Internal Microphone";
			builtIn = true;
		} else if (!mic) {
			in.code = kIOAudioSelectorControlSelectionValueLine;
			in.name = "Line In";
		} else if (side == CORB_CD_REAR && !rearMic) {
			in.code = kIOAudioSelectorControlSelectionValueExternalMicrophone;
			in.name = "Microphone (rear)";
			rearMic = true;
		} else {
			in.code = kIOAudioSelectorControlSelectionValueExternalMicrophone;
			in.name = side == CORB_CD_FRONT ? "Microphone (front)" : "Microphone";
		}
		LOG("input pin %02x (%s, %08x): %s", pin, w->name, w->d.pin.config, in.name);
		nInputs++;
		mixer_ctrl_t mc = {};
		mc.type = AUDIO_MIXER_VALUE;
		mc.un.value.num_channels = 2;
		int steps = COP_AMPCAP_NUMSTEPS(w->inamp_cap);
		if (steps && (w->widgetcap & COP_AWCAP_INAMP)) {
			int max = AUDIO_MAX_GAIN - AUDIO_MAX_GAIN % steps, boost = mic ? IOMin(kMicBoostSteps, steps) : 0;
			mc.un.value.level[0] = mc.un.value.level[1] = (u_char)(boost * max / steps);
			azalia_mixer_set(&codec, pin, 0, &mc);
		}
	};
	// what is built in comes first: macOS starts with the first input
	for (int fixed = 1; fixed >= 0; fixed--) {
		for (int k = 0; k < codec.nipins; k++) {
			const widget_t *w = &codec.w[codec.ipins[k].nid];
			if ((CORB_CD_PORT(w->d.pin.config) == CORB_CD_FIXED) == !!fixed &&
			    (w->d.pin.device == CORB_CD_MICIN || w->d.pin.device == CORB_CD_LINEIN))
				addInput(w->nid);
		}
	}
}

// --- what plays -----------------------------------------------------------------

// Can the line out be a device beside the built-in output? Only with a speaker inside (without one there is nothing to
// tell apart), in stereo, and if its converters serve nothing else and are where the volume is set.
bool AnathemaHDADevice::canSplit()
{
	const convgroup_t *g = &codec.dacs.groups[0];
	uint32_t of[kAnaHDAWays] = {}, steps = COP_AMPCAP_NUMSTEPS(volCaps);
	auto dacs = [&](AnaHDAWay w) {
		of[w] = 0;
		for (int i = 0; i < nOut[w]; i++) {
			int dac = azalia_codec_find_defdac(&codec, outPins[w][i], 0), k = 0;
			while (k < g->nconv && g->conv[k] != dac)
				k++;
			if (k == g->nconv)
				return false;
			of[w] |= 1u << k;
		}
		return true;
	};

	lineDacs = 0;
	if (!nOut[kAnaHDASpeakers] || !nOut[kAnaHDALineOut] || codec.nout_jacks >= 3 || !steps ||
	    !dacs(kAnaHDASpeakers) || !dacs(kAnaHDALineOut) || (of[kAnaHDASpeakers] & of[kAnaHDALineOut]))
		return false;
	for (int i = 0; i < g->nconv; i++)
		if (COP_AMPCAP_NUMSTEPS(codec.w[g->conv[i]].outamp_cap) != steps)
			return false;
	for (int k = 0; k < codec.playvols.nslaves; k++) {
		const widget_t *w = &codec.w[codec.playvols.slaves[k]];
		if ((codec.playvols.cur & (1 << k)) && w->type != COP_AWTYPE_AUDIO_OUTPUT &&
		    (COP_AMPCAP_NUMSTEPS(w->outamp_cap) || (w->type != COP_AWTYPE_PIN_COMPLEX && (w->outamp_cap & COP_AMPCAP_MUTE))))
			return false;
	}
	// headphones that azalia gave the line out's converter: to another one, if they reach it
	for (int i = 0; i < nOut[kAnaHDAHeadphones]; i++) {
		widget_t *w = &codec.w[outPins[kAnaHDAHeadphones][i]];
		bool own = false;
		for (int c = -1; c < w->nconnections && !own; c++) {
			int dac = azalia_codec_find_defdac(&codec, c < 0 ? w->nid : w->connections[c], c < 0 ? 0 : 1);
			for (int k = 0; k < g->nconv; k++)
				own |= g->conv[k] == dac && !(of[kAnaHDALineOut] & (1u << k));
			if (own && c >= 0) {
				if (azalia_comresp(&codec, w->nid, CORB_SET_CONNECTION_SELECT_CONTROL, c, nullptr))
					return false;
				w->selected = c;
			}
		}
		if (!own)
			return false;
	}
	lineDacs = of[kAnaHDALineOut];
	return true;
}

// May macOS be told that a setting is done? Yes too if the codec sleeps or is being looked for: it gets what is kept here
// when it comes back. No if it did not answer although it is there, or is given up.
bool AnathemaHDADevice::settled(bool answered) const
{
	return answered || (asleep && !over && (!lost || tries < kAgainTimes));
}

bool AnathemaHDADevice::setVolume(AnaHDAWay of, SInt32 v)
{
	SInt32 was = volumes[of];

	volumes[of] = v;
	if (settled(applyVolume()))
		return true;
	volumes[of] = was;	// what macOS goes on showing
	applyVolume();
	return false;
}

bool AnathemaHDADevice::applyVolume()
{
	SInt32 steps = COP_AMPCAP_NUMSTEPS(volCaps);
	const convgroup_t *g = &codec.dacs.groups[0];
	bool ok = true;

	if (!steps)
		return true;
	// azalia counts in 255ths, of which a whole number make one of the amplifier's steps
	mixer_ctrl_t mc = {};
	mc.type = AUDIO_MIXER_VALUE;
	mc.un.value.num_channels = 2;
	auto level = [&](AnaHDAWay of) {
		mc.un.value.level[0] = mc.un.value.level[1] = (u_char)(IOMin(volumes[of], steps) * (AUDIO_MAX_GAIN / steps));
	};
	level(way);
	if (!split)
		ok = !azalia_mixer_set(&codec, codec.playvols.master, MI_TARGET_PLAYVOL, &mc);
	// the DACs of the surround jacks are not in azalia's group
	for (int i = split ? 0 : 1; i < g->nconv; i++) {
		if (split)
			level(lineOwn() && (lineDacs & (1u << i)) ? kAnaHDALineOut : way);
		if (COP_AMPCAP_NUMSTEPS(codec.w[g->conv[i]].outamp_cap) == (uint32_t)steps &&
		    azalia_mixer_set(&codec, g->conv[i], MI_TARGET_OUTAMP, &mc))
			ok = false;
	}
	return ok;
}

bool AnathemaHDADevice::setOutputPin(nid_t pin, bool on)
{
	const widget_t *w = &codec.w[pin];

	if ((w->widgetcap & COP_AWCAP_OUTAMP) && (w->outamp_cap & COP_AMPCAP_MUTE))
		return muteAmp(pin, true, 0, !on);
	uint32_t v = 0;
	if (azalia_comresp(&codec, pin, CORB_GET_PIN_WIDGET_CONTROL, 0, &v))
		return false;
	v = on ? v | CORB_PWC_OUTPUT : v & ~CORB_PWC_OUTPUT;
	return !azalia_comresp(&codec, pin, CORB_SET_PIN_WIDGET_CONTROL, v & 0xff, nullptr);
}

// Does the line out play its own sound? A jack that has never said "empty" may have had speakers in it since the start:
// they play what the built-in output plays, as with one converter, until somebody chooses the line out. From then on the
// two are apart: whoever goes back to the speakers wants only those.
bool AnathemaHDADevice::lineOwn() const
{
	return lineShown() && (lineEmpty || lineUsed);
}

// the line out goes over to its own sound or back: silent in between
bool AnathemaHDADevice::routeLine()
{
	for (int i = 0; i < nOut[kAnaHDALineOut]; i++)
		setOutputPin(outPins[kAnaHDALineOut][i], false);
	bool ok = connectOutputs();
	applyVolume();
	applyOutput();
	return ok;
}

// is this way heard now, if nothing is muted
bool AnathemaHDADevice::sounds(AnaHDAWay w) const
{
	if (w == kAnaHDALineOut && lineOwn())
		return true;
	if (w == way)
		return true;
	// A jack may be wrong, and then the PC would be silent: "empty" leaves the line out playing beside the speakers, and
	// "plugged in" silences them only if the jack has ever said something else.
	return (way == kAnaHDASpeakers && w == kAnaHDALineOut) || (way == kAnaHDALineOut && w == kAnaHDASpeakers && !lineEmpty);
}

bool AnathemaHDADevice::applyOutput()
{
	bool ok = true;
	auto on = [&](int w) { return sounds((AnaHDAWay)w) && !(w == kAnaHDALineOut && lineOwn() ? lineMuted : muted); };

	// the pins that go silent first
	for (int pass = 0; pass < 2; pass++)
		for (int w = 0; w < kAnaHDAWays; w++)
			for (int i = 0; on(w) == !!pass && i < nOut[w]; i++)
				ok = setOutputPin(outPins[w][i], pass) && ok;
	// a codec whose pins cannot mute does it at the DAC
	bool changed = false;
	if (split) {
		const convgroup_t *g = &codec.dacs.groups[0];
		for (int i = 0; i < g->nconv; i++)
			if (codec.w[g->conv[i]].outamp_cap & COP_AMPCAP_MUTE) {
				ok = muteAmp(g->conv[i], true, 0, lineOwn() && (lineDacs & (1u << i)) ? lineMuted : muted) && ok;
				changed = true;
			}
	} else {
		for (int k = 0; k < codec.playvols.nslaves; k++) {
			nid_t nid = codec.playvols.slaves[k];
			if ((codec.playvols.cur & (1 << k)) && codec.w[nid].type != COP_AWTYPE_PIN_COMPLEX &&
			    (codec.w[nid].outamp_cap & COP_AMPCAP_MUTE)) {
				ok = muteAmp(nid, true, 0, muted) && ok;
				changed = true;
			}
		}
	}
	if (changed && (!muted || (lineOwn() && !lineMuted)))
		ok = applyVolume() && ok;	// azalia does not move an amplifier that is muted
	return ok;
}

bool AnathemaHDADevice::setMute(bool line, bool m)
{
	bool &now = line ? lineMuted : muted, was = now;

	now = m;
	if (settled(applyOutput()))
		return true;
	now = was;
	applyOutput();
	return false;
}

bool AnathemaHDADevice::connectOutputs()
{
	const convgroup_t *g = &codec.dacs.groups[0];
	bool ok = true;

	for (int i = 0; i < g->nconv; i++) {
		const AnathemaHDAEngine *e = engines[lineOwn() && (lineDacs & (1u << i)) ? kAnaHDALine : kAnaHDAOutput];
		uint16_t fmt = 0;
		UInt32 want = 0;
		if (e && e->running && !azalia_params2fmt(e->rate, e->bits, e->channels, &fmt))
			want = (UInt32)e->tag << 20 | fmt;	// always the first two channels
		if (want == connected[i])	// the other device may be playing
			continue;
		connected[i] = ~0U;
		if ((!want || !azalia_comresp(&codec, g->conv[i], CORB_SET_CONVERTER_FORMAT, fmt, nullptr)) &&
		    !azalia_comresp(&codec, g->conv[i], CORB_SET_CONVERTER_STREAM_CHANNEL, want >> 16, nullptr))
			connected[i] = want;
		else
			ok = false;
	}
	return ok;
}

// --- what records -----------------------------------------------------------------

// opens the way from an ADC back to one pin and closes the others
bool AnathemaHDADevice::routeInput(nid_t from, nid_t pin, int depth)
{
	const widget_t *w = &codec.w[from];
	int hop = -1;

	if (from == pin)
		return true;
	if (depth > 4)
		return false;
	for (int i = 0; i < w->nconnections && hop < 0; i++)
		if (w->connections[i] == pin)
			hop = i;
	for (int i = 0; i < w->nconnections && hop < 0; i++)
		if (w->connections[i] != codec.input_mixer && azalia_widget_enabled(&codec, w->connections[i]) &&
		    azalia_codec_fnode(&codec, pin, w->connections[i], 1) >= 0)
			hop = i;
	if (hop < 0)
		return false;
	if (w->type == COP_AWTYPE_AUDIO_MIXER) {
		for (int i = 0; i < w->nconnections; i++)
			muteAmp(from, false, i, i != hop);
	} else if (w->nconnections > 1) {
		azalia_comresp(&codec, from, CORB_SET_CONNECTION_SELECT_CONTROL, hop, nullptr);
	}
	return routeInput(w->connections[hop], pin, depth + 1);
}

nid_t AnathemaHDADevice::openInput(int i)
{
	const convgroup_t *g = &codec.adcs.groups[0];

	for (int k = 0; k < g->nconv; k++) {
		bool taken = false;
		for (int o = 0; o < nInputs; o++)
			taken |= inputs[o].adc == g->conv[k];
		if (taken || !routeInput(g->conv[k], inputs[i].pin, 0))
			continue;
		inputs[i].adc = g->conv[k];
		setInput(i, inputs[i].gain, inputs[i].muted);
		LOG("%s records through adc %02x", inputs[i].name, g->conv[k]);
		return g->conv[k];
	}
	LOG("%s: every adc is in use", inputs[i].name);
	return 0;
}

void AnathemaHDADevice::closeInput(int i)
{
	inputs[i].adc = 0;
}

bool AnathemaHDADevice::setInput(int i, SInt32 gain, bool mute)
{
	nid_t adc = inputs[i].adc;
	const Input was = inputs[i];

	inputs[i].gain = IOMin(gain, (SInt32)COP_AMPCAP_NUMSTEPS(adcCaps));
	inputs[i].muted = mute;
	if (!adc || !(codec.w[adc].widgetcap & COP_AWCAP_INAMP))	// openInput() gives it to the ADC
		return true;
	if (settled(!azalia_comresp(&codec, adc, CORB_SET_AMPLIFIER_GAIN_MUTE, CORB_AGM_INPUT | CORB_AGM_LEFT | CORB_AGM_RIGHT |
		       (inputs[i].gain & CORB_AGM_GAIN_MASK) |
		       (mute && (adcCaps & COP_AMPCAP_MUTE) ? CORB_AGM_MUTE : 0), nullptr)))
		return true;
	inputs[i].gain = was.gain;
	inputs[i].muted = was.muted;
	return false;
}

// --- jacks ----------------------------------------------------------------------

// a jack that cannot tell counts as plugged in
bool AnathemaHDADevice::present(nid_t pin)
{
	uint32_t v = 0;

	for (int i = 0; i < codec.nsense_pins; i++)
		if (codec.sense_pins[i] == pin)
			return azalia_comresp(&codec, pin, CORB_GET_PIN_SENSE, 0, &v) || (v & CORB_PS_PRESENCE);
	return true;
}

bool AnathemaHDADevice::headphonesIn()
{
	for (int i = 0; i < nOut[kAnaHDAHeadphones]; i++)
		if (present(outPins[kAnaHDAHeadphones][i]))
			return true;
	return false;
}

// Is something in the line out? No answer changes nothing: it would silence the speakers or make a device. A jack that
// cannot tell gets its device, but no device of its own means that the speakers are what is there for sure.
void AnathemaHDADevice::lookAtLine()
{
	bool in = false, empty = false, silent = false, blind = false;

	for (int i = 0; i < nOut[kAnaHDALineOut]; i++) {
		nid_t pin = outPins[kAnaHDALineOut][i];
		bool tells = false;
		uint32_t v = 0;
		for (int k = 0; k < codec.nsense_pins; k++)
			tells |= codec.sense_pins[k] == pin;
		if (!tells)
			blind = true;
		else if (azalia_comresp(&codec, pin, CORB_GET_PIN_SENSE, 0, &v))
			silent = true;
		else
			(v & CORB_PS_PRESENCE ? in : empty) = true;
	}
	if (silent && !in)
		return;
	lineIn = in || (blind && split);
	lineEmpty |= empty && !in;
}

void AnathemaHDADevice::jacksChanged(bool first)
{
	static const char *const in[] = { "out", "in" };
	static const char *const plays[] = { "speakers play", "headphones play", "line outs play" };
	bool hp = headphonesIn(), was = lineIn, both = nOut[kAnaHDASpeakers] && nOut[kAnaHDALineOut];
	AnaHDAWay want = nOut[kAnaHDASpeakers] ? kAnaHDASpeakers : kAnaHDALineOut;

	if (both) {
		lookAtLine();
		if (first || lineIn != was)
			LOG("line out: %s", lineIn ? "plugged in" : "empty");
		if (lineIn && !split)
			want = kAnaHDALineOut;
	}
	if ((hp && nOut[kAnaHDAHeadphones]) || !nOut[want])
		want = kAnaHDAHeadphones;
	if (first || want != way) {
		if (nOut[kAnaHDAHeadphones] || both)
			LOG("headphones %s: the %s", in[hp], plays[want]);
		// silent in between, and at the other one's own volume before it is heard
		bool m = muted;
		muted = true;
		applyOutput();
		way = want;
		applyVolume();
		muted = m;
		applyOutput();
		if (engines[kAnaHDAOutput])
			engines[kAnaHDAOutput]->showOutput();
	} else {
		applyOutput();	// azalia switches the speakers at every event of a headphone jack, even when they are muted
	}
	for (int i = 0; i < nInputs; i++) {
		bool p = present(inputs[i].pin);
		if (first || p != inputs[i].present)
			LOG("%s %s", inputs[i].name, in[p]);
		inputs[i].present = p;
	}
}

// on the work loop: the line out as a device, while something is plugged in
void AnathemaHDADevice::showLine()
{
	UInt64 now = anaNow();

	if (!split || !irq || lineIn == lineShown())
		return;
	if (lineIn && lineGone && now - lineGone < kLineAgainMs * 1000000ULL) {
		jackDelay->setTimeoutMS(kLineAgainMs - (UInt32)((now - lineGone) / 1000000));
		return;
	}
	for (int i = 0; i < nOut[kAnaHDALineOut]; i++)	// silent until it has the right stream and volume
		setOutputPin(outPins[kAnaHDALineOut][i], false);
	if (!lineIn) {
		dropEngine(kAnaHDALine);
		lineGone = now;
	} else if (!publish(kAnaHDALine, 0)) {
		LOG("no stream is free for the line out");
	}
	LOG("the line out is %s", lineShown() ? "a device now" : "no device now");
	routeLine();
}

void AnathemaHDADevice::askForJackEvents()
{
	for (int i = 0; i < codec.nsense_pins; i++)	// azalia has asked for those that mute a speaker
		if (!(codec.spkr_muters & (1 << i)) && (codec.w[codec.sense_pins[i]].widgetcap & COP_AWCAP_UNSOL))
			azalia_comresp(&codec, codec.sense_pins[i], CORB_SET_UNSOLICITED_RESPONSE,
				       CORB_UNSOL_ENABLE | kJackTag, nullptr);
}

// --- screens --------------------------------------------------------------------

bool AnathemaHDADevice::hdmiCommand(void *to, UInt32 v, UInt32 *resp)
{
	return ((AnathemaHDADevice *)to)->command(v, resp, true);
}

// the display codec, on a controller of its own or beside the analog codec: the first with a pin for a screen
void AnathemaHDADevice::openHDMI()
{
	UInt16 there = r16(HDA_STATESTS) & HDA_STATESTS_SDIWAKE & ~unheard;

	for (int a = 0; a < HDA_MAX_CODECS && !hdmi.there(); a++)
		if ((there & (1u << a)) && !(codecOpen && a == codec.address)) {
			mixed = true;
			hdmi.open((UInt8)a, hdmiCommand, this);
		}
}

bool AnathemaHDADevice::wakeHDMI(bool ok)
{
	if (!hdmi.there())
		return false;
	hdmi.alive = false;
	return ok && (r16(HDA_STATESTS) & (1u << hdmi.address)) && hdmi.wake();
}

void AnathemaHDADevice::screenTimer(OSObject *owner, IOTimerEventSource *)
{
	AnathemaHDADevice *d = (AnathemaHDADevice *)owner;

	if (!d->asleep)
		d->screensChanged();
}

// a stream that nobody takes stands still without any error, and all else looks well
void AnathemaHDADevice::silentTimer(OSObject *owner, IOTimerEventSource *)
{
	AnathemaHDADevice *d = (AnathemaHDADevice *)owner;

	if (d->asleep || d->r32(HDA_GCTL) == 0xffffffff)
		return;
	for (int i = 0; i < ANA_HDA_ENGINES; i++) {
		AnathemaHDAEngine *e = d->engines[i];
		if (!e || !e->running || !e->fresh)
			continue;
		e->fresh = false;
		if (e->wraps || d->r32(e->sd(HDA_SD_LPIB)))
			continue;
		UInt32 at = d->pch ? d->pipes() : 0, dsp = at ? d->r32(at + kPPCTL) : 0;
		LOG("%s is silent: its stream %u stands still, %s (CTL %02x, PPCTL %08x)", e->sourceName(), e->index,
		    e->index < 16 && (dsp & (1u << e->index)) ? "the sound processor has it, not the link" : "the controller does not play it",
		    d->r8(e->sd(HDA_SD_CTL)), dsp);
	}
}

bool AnathemaHDADevice::showScreen(int pin, const AnaHDMIScreen &is)
{
	int s = 0;

	while (s < ANA_HDA_SCREENS && engines[kAnaHDAScreen + s])
		s++;
	if (s == ANA_HDA_SCREENS || !hdmi.take(pin))
		return false;
	screens[s].pin = pin;
	screens[s].until = 0;
	screens[s].is = is;
	if (!publish(kAnaHDAScreen, s)) {
		hdmi.leave(pin);
		return false;
	}
	LOG("%s (%s, pin %02x, converter %02x) is an output now", is.name, is.dp ? "DisplayPort" : "HDMI", hdmi.pins[pin].nid, hdmi.pins[pin].conv);
	return true;
}

// on the work loop
void AnathemaHDADevice::dropScreen(int s)
{
	LOG("%s is gone", screens[s].is.name);
	dropEngine(kAnaHDAScreen + s);
}

void AnathemaHDADevice::dropEngine(int at)
{
	AnathemaHDAEngine *e = engines[at];

	e->stopAudioEngine();
	irq->disable();		// its filter may be looking at the engine right now
	engines[at] = nullptr;
	irq->enable();
	if (e->kind == kAnaHDAScreen)
		hdmi.leave(screens[e->jack].pin);
	for (unsigned i = 0; audioEngines && i < audioEngines->getCount(); i++)
		if (audioEngines->getObject(i) == e) {
			audioEngines->removeObject(i);
			break;
		}
	e->terminate();
	e->release();
}

// an output for every screen that takes sound, and none for a screen that is gone
void AnathemaHDADevice::screensChanged()
{
	UInt32 again = 0;
	bool writing = false;
	UInt64 now, grace = 0;

	clock_get_uptime(&now);
	nanoseconds_to_absolutetime(kScreenGoneMs * 1000000ULL, &grace);
	for (int i = 0; i < hdmi.npins; i++) {
		int s = 0;
		bool event = hdmi.pins[i].event;
		AnaHDMIScreen is;
		while (s < ANA_HDA_SCREENS && !(engines[kAnaHDAScreen + s] && screens[s].pin == i))
			s++;
		hdmi.pins[i].event = false;
		int there = hdmi.look(i, &is);
		writing |= there < 0;
		if (s < ANA_HDA_SCREENS) {
			Screen &old = screens[s];
			if (there > 0 && !memcmp(&is, &old.is, sizeof(is))) {
				// the display engine may have been set up anew: tell it again
				if ((event || old.until) && engines[kAnaHDAScreen + s]->running)
					engines[kAnaHDAScreen + s]->connectScreen();
				old.until = 0;
				continue;
			}
			if (there <= 0 && hdmi.alive && (!old.until || now < old.until)) {
				old.until = old.until ? old.until : now + grace;
				again = kScreenAgainMs;
				continue;
			}
			dropScreen(s);
			again = kScreenAgainMs;	// another one may have waited for its converter or stream
		}
		if (there > 0 && !showScreen(i, is))
			LOG("%s: no stream or converter is free for it", is.name);
	}
	unread = writing ? unread + 1 : 0;
	if (unread == kUnreadLooks)
		LOG("a screen's description cannot be read");
	if (again || (unread && unread < kUnreadLooks))
		screenDelay->setTimeoutMS(kScreenAgainMs);
}

// --- device -----------------------------------------------------------------

// a stream descriptor and a stream tag for each engine; inputs and outputs have their own of both
bool AnathemaHDADevice::publish(AnaHDAKind kind, int jack)
{
	UInt32 nin = HDA_GCAP_ISS(gcap), nout = HDA_GCAP_OSS(gcap), n = kind == kAnaHDAInput ? jack : kind, at = kind + jack;

	if (kind == kAnaHDAScreen || kind == kAnaHDALine)	// the first free one behind what is always there
		for (n = !codecOpen ? 0 : codec.dacs.ngroups > 1 ? 2 : 1;; n++) {
			bool taken = false;
			for (int i = kAnaHDAScreen; i < ANA_HDA_ENGINES; i++)
				taken |= engines[i] && engines[i]->tag == n + 1;
			if (!taken)
				break;
		}

	if (n >= (kind == kAnaHDAInput ? nin : nout))
		return false;
	AnathemaHDAEngine *e = new AnathemaHDAEngine;
	if (!e || !e->initWithDevice(this, kind, jack, kind == kAnaHDAInput ? n : nin + n, (UInt8)(n + 1))) {
		OSSafeReleaseNULL(e);
		return false;
	}
	engines[at] = e;
	if (activateAudioEngine(e) != kIOReturnSuccess) {
		LOG("engine %u did not start", at);
		engines[at] = nullptr;
		e->release();
		return false;
	}
	return true;
}

// the mainboard's sound of AMD's SB600 to SB950 (boards for AMD FX), 1002:4383: ATI's vendor number, but no graphics card
static const UInt32 kSBx00 = 0x43831002;

void AnathemaHDADevice::setUpPCI()
{
	pci->setMemoryEnable(true);
	pci->setBusMasterEnable(true);
	if (pci->configRead16(kIOPCIConfigVendorID) == 0x8086) {
		// as azalia_configure_pci: traffic class 0 and snooped DMA
		pci->configWrite8(0x44, (UInt8)(pci->configRead8(0x44) & ~0x07));
		pci->configWrite8(0x79, (UInt8)(pci->configRead8(0x79) & 0xf7));
	} else {
		// also from there: without it the controller may read rings and sound that are still in the processor's cache
		switch (pci->configRead32(kIOPCIConfigVendorID)) {
		case 0x14571022: case 0x14871022: case 0x157a1022: case 0x15e31022: case 0x780d1022: case kSBx00:
			pci->configWrite8(0x44, (UInt8)(pci->configRead8(0x44) & ~0x07));
			pci->configWrite8(0x42, (UInt8)((pci->configRead8(0x42) & 0xf8) | 0x02));
			if (!looks)
				LOG("AMD controller: snooping %s", (pci->configRead8(0x42) & 0x07) == 0x02 ? "on" : "refused");
			break;
		}
	}
}

bool AnathemaHDADevice::initHardware(IOService *provider)
{
	if (anxOff("hda"))
		return false;
	// the class match (0x0403) also hits GPU HDMI/DP audio functions (NVIDIA 10de, AMD/ATI 1002). None has been tried
	// on a real card yet, so they are left alone; anahda_gpu=1 takes NVIDIA's, whose codec answers the standard verbs
	IOPCIDevice *cand = OSDynamicCast(IOPCIDevice, provider);
	if (cand) {
		UInt16 v = cand->configRead16(kIOPCIConfigVendorID);
		UInt32 gpu = 0;
		if ((v == 0x10de && !(PE_parse_boot_argn("anahda_gpu", &gpu, sizeof(gpu)) && gpu)) ||
		    (v == 0x1002 && cand->configRead32(kIOPCIConfigVendorID) != kSBx00)) {
			LOG("skipping GPU audio function %04x:%04x", v, cand->configRead16(kIOPCIConfigDeviceID));
			return false;
		}
	}
	if (!IOAudioDevice::initHardware(provider)) {
		LOG("the audio family refused the start");
		return false;
	}
	pci = OSDynamicCast(IOPCIDevice, provider);
	cmdLock = IOLockAlloc();
	if (!pci || !cmdLock) {
		LOG("no PCI device or no lock");
		pci = nullptr;	// not retained yet: free() must not give it back
		return false;
	}
	pci->retain();
	pch = (pci->configRead32(kIOPCIConfigVendorID) & kPCHMask) == kPCH;
	setUpPCI();
	map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	if (!map) {
		LOG("the registers cannot be mapped");
		return false;
	}
	regs = (volatile UInt8 *)map->getVirtualAddress();

	// its class does not promise anything: version 1.x and an output, or it is left as it is (764889 p. 195-196)
	if (pch && (r8(HDA_VMAJ) != 1 || r16(HDA_GCAP) == 0xffff || !HDA_GCAP_OSS(r16(HDA_GCAP)))) {
		LOG("not an HD Audio controller: GCAP %04x, version %u", r16(HDA_GCAP), r8(HDA_VMAJ));
		regs = nullptr;
		pci->setBusMasterEnable(false);
		return false;
	}
	if (!resetController()) {
		LOG("controller reset failed");
		return false;
	}
	gcap = r16(HDA_GCAP);
	w32(HDA_INTCTL, 0);
	if (!HDA_GCAP_OSS(gcap) || !setupRings()) {
		LOG("no output stream or no command rings");
		return false;
	}
	checkRings();
	bool there = openCodecs();
	if (!there && !missing()) {
		LOG("no codec with an analog output or a pin for a screen");
		return false;
	}
	if (!setUpInterrupt() || (there && !offer(pci->getProperty(kWasHere)))) {
		LOG("no interrupt or no output engine");
		deactivateAllAudioEngines();
		tearDownInterrupt();
		return false;
	}
	anaPCIBackKeep(&back, pci, kIOPCIConfigBaseAddress0);
	if (missing()) {
		LOG("a codec does not answer (STATESTS %04x): looked for again by itself", r16(HDA_STATESTS));
		if (!there) {
			w32(HDA_INTCTL, 0);
			asleep = true;
		}
		codecDelay->setTimeoutMS(kAgainMs);
	}
	return true;
}

bool AnathemaHDADevice::openCodecs()
{
	if (openCodec()) {
		eapdToVerb();
		setUpRouting();
		jacksChanged(true);
		askForJackEvents();
	}
	openHDMI();
	return codecOpen || hdmi.there();
}

// Is macOS's sound server up? Drivers start long before it. Asked once, and only for a codec found late that has S/PDIF
bool AnathemaHDADevice::audioRuns()
{
	if (!codecOpen || codec.dacs.ngroups < 2)
		return false;
	for (int pid = 1; pid < 100000; pid++) {
		char name[32] = "";
		proc_name(pid, name, sizeof(name));
		if (!strcmp(name, "coreaudiod"))
			return true;
	}
	return false;
}

// the engines of what was found. running: macOS's sound is up already
bool AnathemaHDADevice::offer(bool running)
{
	bool analog = codecOpen, digital = analog && codec.dacs.ngroups > 1;

	setDeviceName(analog ? "Built-in Audio" : "Screen Audio");
	setDeviceShortName(analog ? "Built-in" : "Screen");
	setManufacturerName("Anathema");
	if (analog && codec.name)
		setDeviceModelName(codec.name);
	setDeviceTransportType(analog ? kIOAudioDeviceTransportTypeBuiltIn : kIOAudioDeviceTransportTypeHdmi);

	// With no choice of the user's, macOS plays through the first output it finds when it starts, but through the one that
	// came last when they come while it runs. So after an unload the built-in output comes behind S/PDIF, or S/PDIF would
	// have the sound and the line out be silent
	if (digital && running)
		publish(kAnaHDADigital, 0);
	if (analog && !publish(kAnaHDAOutput, 0))
		return false;
	for (int i = 0; i < nInputs; i++)
		publish(kAnaHDAInput, i);
	if (digital && !running)
		publish(kAnaHDADigital, 0);
	LOG("ready: %d line outs or speakers, %d headphones, %d inputs%s", nOut[kAnaHDASpeakers] + nOut[kAnaHDALineOut], nOut[kAnaHDAHeadphones], nInputs,
	    engines[kAnaHDADigital] ? ", S/PDIF" : "");
	if (split)
		jackDelay->setTimeoutMS(kJackSettleMs);
	if (hdmi.there())
		screenDelay->setTimeoutMS(kJackSettleMs);
	if (immediate)
		ringsDelay->setTimeoutMS(kRingsMs);
	return true;
}

// after its power was gone: what openCodec and initHardware did, with the volumes macOS has set since
bool AnathemaHDADevice::wakeCodec()
{
	uint32_t vid = 0;
	bool wasSplit = split;
	if (azalia_comresp(&codec, CORB_NID_ROOT, CORB_GET_PARAMETER, COP_VENDOR_ID, &vid) || vid != codec.vid)
		return false;
	if (azalia_resume_codec(&codec) || azalia_mixer_default(&codec))
		return false;
	eapdToVerb();
	SInt32 volume[kAnaHDAWays];
	bcopy(volumes, volume, sizeof(volume));
	Input was[ANA_HDA_INPUTS];
	bcopy(inputs, was, sizeof(was));
	bzero(nOut, sizeof(nOut));
	memset(connected, 0xff, sizeof(connected));
	nInputs = 0;
	setUpRouting();
	bcopy(volume, volumes, sizeof(volume));
	for (int i = 0; i < nInputs; i++) {
		inputs[i].gain = was[i].gain;
		inputs[i].muted = was[i].muted;
	}
	jacksChanged(true);	// plugs may have moved in the meantime
	askForJackEvents();
	return !asleep && split == wasSplit;	// else a verb failed on the way
}

// the link, the rings and the codec from nothing
bool AnathemaHDADevice::bringBack(int times)
{
	// Its addresses can be lost too: with the power while it was in use, or because it was not there yet when macOS wrote
	// them back after a sleep. Not while macOS is still waking (times 3), that is macOS's own work then.
	if (times == 1 && anaPCIBack(&back, pci, kIOPCIConfigBaseAddress0, false))
		LOG("its addresses were lost, written back");
	setUpPCI();
	bool ok = false;
	waking = true;
	for (int i = 0; i < times && !ok; i++) {
		ok = resetController();
		w32(HDA_INTCTL, 0);
		unsolRead = unsolWrite;
		immediate = asleep = false;
		unanswered = 0;
		UInt16 bit = 1u << (codecOpen ? codec.address : hdmi.address);
		if (!ok || !(pch || (r16(HDA_STATESTS) & bit)) || !(ok = setupRings())) {
			ok = false;
			continue;
		}
		checkRings();
		ok = (r16(HDA_STATESTS) & bit) && (codecOpen ? wakeCodec() : wakeHDMI(true));
	}
	waking = false;
	if (codecOpen)
		wakeHDMI(ok);
	asleep = !ok;	// then nothing waits for it
	lost = !ok;
	if (ok) {
		stuck = false;
		endRest();
		w32(HDA_INTCTL, intctl);
		w32(HDA_GCTL, r32(HDA_GCTL) | HDA_GCTL_CRST | HDA_GCTL_UNSOL);
		anaPCIBackKeep(&back, pci, kIOPCIConfigBaseAddress0);
		LOG("wake: codec %d set up again", codecOpen ? codec.address : hdmi.address);
		ringTries = 0;
		if (immediate)
			ringsDelay->setTimeoutMS(kRingsMs);
		if (split)	// the line out's plug may have moved
			jackDelay->setTimeoutMS(kJackSettleMs);
		if (hdmi.there())	// a graphics driver needs its time after a wake, and the output should not go meanwhile
			screenDelay->setTimeoutMS(kScreenGoneMs);
	}
	return ok;
}

// System sleep takes the controller's and the codec's power. The family stops the engines before this and starts them
// again after it, which programs the streams; the link, the rings and the codec are set up here. Idle and active are
// the same to us.
IOReturn AnathemaHDADevice::performPowerStateChange(IOAudioDevicePowerState from, IOAudioDevicePowerState to, UInt32 *)
{
	if (!irq || (from == kIOAudioDeviceSleep) == (to == kIOAudioDeviceSleep))
		return kIOReturnSuccess;
	if (to == kIOAudioDeviceSleep) {
		jackDelay->cancelTimeout();
		screenDelay->cancelTimeout();
		silentDelay->cancelTimeout();
		ringsDelay->cancelTimeout();
		again->cancelTimeout();
		codecDelay->cancelTimeout();
		lost = false;
		w32(HDA_INTCTL, 0);
		endRest();	// macOS keeps its configuration space over the sleep
		w32(HDA_GCTL, r32(HDA_GCTL) & ~HDA_GCTL_UNSOL);
		w8(HDA_CORBCTL, 0);
		w8(HDA_RIRBCTL, 0);
		asleep = true;	// a verb from now on would only time out, and leave us with immediate commands
		return kIOReturnSuccess;
	}
	if (missing()) {	// it may have been the sleep that it needed
		looks = 0;
		codecDelay->setTimeoutMS(kAgainMs);
	}
	if (!codecOpen && !hdmi.there())
		return kIOReturnSuccess;	// nothing to bring back
	if (!bringBack(3)) {
		LOG("wake: the codec did not come back (GCTL %08x, STATESTS %04x)", r32(HDA_GCTL), r16(HDA_STATESTS));
		lookAgain();
	}
	return kIOReturnSuccess;	// an error here would hold up the machine's wake
}

void AnathemaHDADevice::stop(IOService *provider)
{
	IOAudioDevice::stop(provider);
	tearDownInterrupt();
	quiet();
	provider->setProperty(kWasHere, true);
}

void AnathemaHDADevice::detach(IOService *provider)
{
	IOAudioDevice::detach(provider);
	anaPCIAgain(this, provider);
}

// it writes no answer and no sound any more into memory that goes, and nobody waits for it: also after a start that
// failed, for which only free() is called
void AnathemaHDADevice::quiet()
{
	asleep = true;
	if (!regs || over)
		return;
	over = true;
	w32(HDA_INTCTL, 0);
	stopDMA();
	w32(HDA_GCTL, 0);	// reset: the streams stop too, even one that ignored its own switch
	WAIT_FOR(!(r32(HDA_GCTL) & HDA_GCTL_CRST));
	pci->setBusMasterEnable(false);
}

void AnathemaHDADevice::free()
{
	quiet();
	for (int i = 0; i < ANA_HDA_ENGINES; i++)
		OSSafeReleaseNULL(engines[i]);
	if (codecOpen)
		azalia_codec_delete(&codec);
	freeDMA(ringMem);
	if (cmdLock)
		IOLockFree(cmdLock);
	OSSafeReleaseNULL(map);
	OSSafeReleaseNULL(pci);
	IOAudioDevice::free();
}

// --- engine -----------------------------------------------------------------

bool AnathemaHDAEngine::initWithDevice(AnathemaHDADevice *dev, AnaHDAKind k, int j, UInt32 sdIndex, UInt8 streamTag)
{
	if (!IOAudioEngine::init(nullptr))
		return false;
	hda = dev;
	kind = k;
	jack = j;
	index = sdIndex;
	tag = streamTag;
	if (k == kAnaHDAScreen)
		strlcpy(screenName, dev->screens[j].is.name, sizeof(screenName));
	return true;
}

// macOS remembers a device by this number: a screen keeps its pin's, however many came and went before it, and so do
// the others, in whatever order they come
void AnathemaHDAEngine::setIndex(UInt32 i)
{
	IOAudioEngine::setIndex(kind == kAnaHDAScreen ? 16 + (UInt32)hda->screens[jack].pin : kind == kAnaHDALine ? 15 : kind == kAnaHDAOutput ? 0 :
				 input() ? 1 + (UInt32)jack : 1 + (UInt32)hda->nInputs);
}

const char *AnathemaHDAEngine::name() const
{
	return input() ? hda->inputs[jack].name : kind == kAnaHDAScreen ? screenName : kind == kAnaHDADigital ? "S/PDIF Output" :
	       kind == kAnaHDALine ? "Line Out" : "Built-in Output";
}

// System Settings lists a built-in device once for each source it has, all under the name of the one in use: so there
// is only ever the one in use
// The line out as an output of its own says "external speaker": measured, macOS 27.3 then makes it the default output the first time
// something is plugged in. With "line" it stays with the inner speaker until somebody chooses the line out once.
UInt32 AnathemaHDAEngine::sourceCode() const
{
	return input() ? hda->inputs[jack].code : kind == kAnaHDALine ? kIOAudioSelectorControlSelectionValueExternalSpeaker :
	       hda->way == kAnaHDALineOut ? kIOAudioSelectorControlSelectionValueLine :
	       hda->way == kAnaHDAHeadphones ? kIOAudioSelectorControlSelectionValueHeadphones : kIOAudioSelectorControlSelectionValueInternalSpeaker;
}

const char *AnathemaHDAEngine::sourceName() const
{
	return kind != kAnaHDAOutput ? name() : hda->way == kAnaHDAHeadphones ? "Headphones" : hda->way == kAnaHDALineOut ? "Line Out" : "Internal Speakers";
}

// every rate and size all converters of the group have: stereo, and 5.1 where there are the jacks for it
bool AnathemaHDAEngine::addFormats(IOAudioStream *stream)
{
	static const struct { uint32_t bit; UInt32 rate; } rates[] = {
		{ COP_PCM_R441, 44100 }, { COP_PCM_R480, 48000 }, { COP_PCM_R882, 88200 },
		{ COP_PCM_R960, 96000 }, { COP_PCM_R1764, 176400 }, { COP_PCM_R1920, 192000 } };
	codec_t *c = &hda->codec;
	const convgroup_t *g = kind == kAnaHDAScreen ? nullptr : input() ? &c->adcs.groups[0] : &c->dacs.groups[kind == kAnaHDADigital ? 1 : 0];
	// a screen: 48 kHz, which every one with sound takes
	uint32_t pcm = g ? c->w[g->conv[0]].d.audio.bits_rates : COP_PCM_R480 | COP_PCM_B16 | (hda->screens[jack].is.b24 ? COP_PCM_B24 : 0);
	IOAudioStreamFormat chosen = {};
	IOAudioSampleRate chosenRate = { 0, 0 };

	for (UInt32 ch = 2; ch <= 6; ch += 4) {
		if (ch == 6 && (kind != kAnaHDAOutput || g->nconv < 3 || c->nout_jacks < 3))
			break;
		for (UInt32 b = 16; b <= 24; b += 8) {
			if (!(pcm & (b == 16 ? COP_PCM_B16 : COP_PCM_B24)))
				continue;
			IOAudioStreamFormat fmt = {};
			fmt.fNumChannels = ch;
			fmt.fSampleFormat = kIOAudioStreamSampleFormatLinearPCM;
			fmt.fNumericRepresentation = kIOAudioStreamNumericRepresentationSignedInt;
			fmt.fBitDepth = (UInt8)b;
			fmt.fBitWidth = b == 16 ? 16 : 32;
			fmt.fAlignment = kIOAudioStreamAlignmentHighByte;
			fmt.fByteOrder = kIOAudioStreamByteOrderLittleEndian;
			fmt.fIsMixable = true;
			for (unsigned r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
				if (!(pcm & rates[r].bit))
					continue;
				IOAudioSampleRate sr = { rates[r].rate, 0 };
				stream->addAvailableFormat(&fmt, &sr, &sr);
				// 48 kHz stereo at the larger sample size to begin with
				if (ch == 2 && (!chosenRate.whole || sr.whole == 48000)) {
					chosen = fmt;
					chosenRate = sr;
				}
				channels = IOMax(channels, ch);	// for the buffer's size
			}
		}
	}
	if (!chosenRate.whole)
		return false;
	setSampleRate(&chosenRate);
	rate = chosenRate.whole;
	bufBytes = kFrames * channels * 4;
	bufMem = hda->allocDMA(bufBytes, &bufPhys);
	bdlMem = hda->allocDMA(4096, &bdlPhys);
	if (!bufMem || !bdlMem)
		return false;
	stream->setSampleBuffer(bufMem->getBytesNoCopy(), bufBytes);
	channels = chosen.fNumChannels;
	bits = chosen.fBitDepth;
	frameBytes = channels * chosen.fBitWidth / 8;
	return stream->setFormat(&chosen) == kIOReturnSuccess;
}

bool AnathemaHDAEngine::addControl(IOAudioControl *c, IOAudioControl::IntValueChangeHandler h)
{
	if (!c)
		return false;
	c->setValueChangeHandler(h, this);
	addDefaultAudioControl(c);
	c->release();
	return true;
}

static IOFixed stepsToDB(uint32_t caps, SInt32 steps)
{
	return (steps - (SInt32)COP_AMPCAP_OFFSET(caps)) * (SInt32)(COP_AMPCAP_STEPSIZE(caps) + 1) * (65536 / 4);
}

bool AnathemaHDAEngine::addControls()
{
	uint32_t caps = input() ? hda->adcCaps : hda->volCaps;
	SInt32 steps = COP_AMPCAP_NUMSTEPS(caps);
	UInt32 usage = input() ? kIOAudioControlUsageInput : kIOAudioControlUsageOutput;

	// none for S/PDIF or a screen, not even a source that says so: macOS takes one for better than a line out and makes it the
	// default output, whether or not anything listens there
	if (kind == kAnaHDADigital || kind == kAnaHDAScreen)
		return true;
	if (steps)
		level = IOAudioLevelControl::createVolumeControl(input() ? hda->inputs[jack].gain : hda->volumes[way()],
				0, steps, stepsToDB(caps, 0), stepsToDB(caps, steps), kIOAudioControlChannelIDAll,
				kIOAudioControlChannelNameAll, 0, usage);
	if (level) {
		level->retain();
		addControl(level, volumeChanged);
	}
	if (!input() || (caps & COP_AMPCAP_MUTE))
		addControl(IOAudioToggleControl::createMuteControl(kind == kAnaHDALine && hda->lineMuted, kIOAudioControlChannelIDAll,
				kIOAudioControlChannelNameAll, 0, usage), muteChanged);
	// The same for a line out whose jack has never said "empty": it may always say "plugged in", and must not become the
	// default output with nothing there. Who has loudspeakers there chooses it once.
	if (kind == kAnaHDALine && !hda->lineEmpty)
		return true;
	source = input() ? IOAudioSelectorControl::createInputSelector(sourceCode(), kIOAudioControlChannelIDAll,
								       kIOAudioControlChannelNameAll) :
			   IOAudioSelectorControl::createOutputSelector(sourceCode(), kIOAudioControlChannelIDAll,
									kIOAudioControlChannelNameAll);
	if (source) {
		source->addAvailableSelection(sourceCode(), sourceName());
		addDefaultAudioControl(source);
	}
	return true;
}

bool AnathemaHDAEngine::initHardware(IOService *provider)
{
	if (!IOAudioEngine::initHardware(provider))
		return false;
	setNumSampleFramesPerBuffer(kFrames);
	setClockIsStable(true);
	setDescription(name());

	IOAudioStream *stream = new IOAudioStream;
	if (!stream || !stream->initWithAudioEngine(this, input() ? kIOAudioStreamDirectionInput :
						    kIOAudioStreamDirectionOutput, 1)) {
		OSSafeReleaseNULL(stream);
		return false;
	}
	bool ok = addFormats(stream) && addAudioStream(stream) == kIOReturnSuccess;
	stream->release();
	setSampleOffset(64);
	return ok && addControls();
}

void AnathemaHDAEngine::showOutput()
{
	SInt32 was = source ? source->getIntValue() : 0, now = (SInt32)sourceCode();
	OSNumber *n;

	if (source && was != now && (n = OSNumber::withNumber((UInt32)now, 32))) {
		source->addAvailableSelection(now, sourceName());
		source->hardwareValueChanged(n);
		source->removeAvailableSelection(was);
		n->release();
	}
	if (level && (n = OSNumber::withNumber((UInt32)hda->volumes[way()], 32))) {
		level->hardwareValueChanged(n);
		n->release();
	}
}

// the ring's second half has finished: in interrupt context
void AnathemaHDAEngine::streamInterrupt()
{
	UInt8 s = hda->r8(sd(HDA_SD_STS));

	hda->w8(sd(HDA_SD_STS), s & (HDA_SD_STS_DESE | HDA_SD_STS_FIFOE | HDA_SD_STS_BCIS));
	if (s & (HDA_SD_STS_DESE | HDA_SD_STS_FIFOE))
		fifoErrors++;
	if ((s & HDA_SD_STS_BCIS) && running) {
		// The interrupt may be late, and CoreAudio takes the time stamp for the moment the buffer started over:
		// go back by as much as the stream has moved on since. The position may also still be short of the end.
		SInt64 frames = hda->r32(sd(HDA_SD_LPIB)) / frameBytes;
		if (frames > kFrames)	// no position in this ring
			frames = 0;
		if (frames > kFrames / 2)
			frames -= kFrames;
		UInt64 off = 0;
		AbsoluteTime t;
		nanoseconds_to_absolutetime((UInt64)(frames < 0 ? -frames : frames) * 1000000000ULL / rate, &off);
		clock_get_uptime(&t);
		t = frames < 0 ? t + off : t - off;
		takeTimeStamp(true, &t);
		wraps++;
	}
}

void AnathemaHDAEngine::stopStream()
{
	UInt32 ctl = sd(HDA_SD_CTL);

	hda->w8(ctl, hda->r8(ctl) & ~(HDA_SD_CTL_DEIE | HDA_SD_CTL_FEIE | HDA_SD_CTL_IOCE | HDA_SD_CTL_RUN));
	WAIT_FOR(!(hda->r8(ctl) & HDA_SD_CTL_RUN));
}

bool AnathemaHDAEngine::connectScreen()
{
	uint16_t fmt = 0;

	return !azalia_params2fmt(rate, bits, channels, &fmt) &&
	       hda->hdmi.start(hda->screens[jack].pin, &hda->screens[jack].is, fmt, tag);
}

IOReturn AnathemaHDAEngine::performAudioEngineStart()
{
	IOReturn r = begin();

	if (r && r != refused)	// once for each reason: macOS may ask again and again
		LOG("%s does not start: %x", sourceName(), r);
	refused = r;
	return r;
}

IOReturn AnathemaHDAEngine::begin()
{
	UInt32 ctl = sd(HDA_SD_CTL), bytes = kFrames * frameBytes;
	uint16_t fmt = 0;

	if (hda->asleep || !mine()) {	// the codec did not come back, or the screen is gone
		if (hda->lost && hda->tries >= kAgainTimes) {	// given up: somebody wants sound, so one more look
			hda->tries = kAgainTimes - 1;
			hda->again->setTimeoutMS(1);
		}
		return kIOReturnOffline;
	}
	if (azalia_params2fmt(rate, bits, channels, &fmt))
		return kIOReturnUnsupported;
	UInt32 g = hda->r32(HDA_GCTL);
	if (g == 0xffffffff || !(g & HDA_GCTL_CRST))
		g = hda->r32(HDA_GCTL);
	if (!running && (g == 0xffffffff || !(g & HDA_GCTL_CRST))) {	// its power went while nothing played, so nobody saw it
		LOG("the controller was reset or is gone (GCTL %08x)", g);
		hda->asleep = true;
		hda->lookAgain();
		if (!hda->goOn())
			return kIOReturnOffline;
	}
	stopStream();
	hda->w8(ctl, HDA_SD_CTL_SRST);
	WAIT_FOR(hda->r8(ctl) & HDA_SD_CTL_SRST);
	hda->w8(ctl, 0);
	if (!WAIT_FOR(!(hda->r8(ctl) & HDA_SD_CTL_SRST)))
		return kIOReturnTimeout;

	// two halves, interrupt when the second one finishes (the ring wraps)
	bdlist_entry_t *bdl = (bdlist_entry_t *)bdlMem->getBytesNoCopy();
	for (int i = 0; i < 2; i++) {
		UInt64 a = bufPhys + i * (bytes / 2);
		bdl[i].low = (UInt32)a;
		bdl[i].high = (UInt32)(a >> 32);
		bdl[i].length = bytes / 2;
		bdl[i].flags = i ? BDLIST_ENTRY_IOC : 0;
	}
	__asm__ volatile("sfence" ::: "memory");
	hda->w8(sd(HDA_SD_STS), HDA_SD_STS_DESE | HDA_SD_STS_FIFOE | HDA_SD_STS_BCIS);
	hda->w32(sd(HDA_SD_CBL), bytes);
	hda->w16(sd(HDA_SD_LVI), 1);
	hda->w16(sd(HDA_SD_FMT), fmt);
	hda->w32(sd(HDA_SD_BDPL), (UInt32)bdlPhys);
	hda->w32(sd(HDA_SD_BDPU), (UInt32)(bdlPhys >> 32));
	hda->w8(sd(HDA_SD_CTL2), (UInt8)(tag << HDA_SD_CTL2_STRM_SHIFT));

	codec_t *c = &hda->codec;
	if (input()) {	// one ADC for this jack; azalia would give the stream to all of them
		nid_t adc = hda->openInput(jack);
		if (!adc)
			return kIOReturnBusy;
		azalia_comresp(c, adc, CORB_SET_CONVERTER_FORMAT, fmt, nullptr);
		azalia_comresp(c, adc, CORB_SET_CONVERTER_STREAM_CHANNEL, (uint32_t)tag << 4, nullptr);
	} else if (kind == kAnaHDAScreen) {
		if (!connectScreen())
			return kIOReturnError;
	} else if (hda->split && kind != kAnaHDADigital) {
		running = true;
		bool first = kind == kAnaHDALine && !hda->lineOwn();
		if (first)
			hda->lineUsed = true;
		if (!(first ? hda->routeLine() : hda->connectOutputs())) {
			running = false;
			if (first) {
				hda->lineUsed = false;
				hda->routeLine();
			}
			return kIOReturnError;
		}
	} else {
		c->dacs.cur = kind == kAnaHDADigital ? 1 : 0;
		if (azalia_codec_connect_stream(c, AUMODE_PLAY, tag, fmt))
			return kIOReturnError;
	}

	wraps = fifoErrors = 0;
	running = fresh = true;
	hda->streamInterrupt(index, true);
	hda->w8(ctl, HDA_SD_CTL_DEIE | HDA_SD_CTL_FEIE | HDA_SD_CTL_IOCE | HDA_SD_CTL_RUN);
	takeTimeStamp(false);
	hda->silentDelay->setTimeoutMS(kSilentMs);
	LOG("%s starts: %u Hz, %u bits, %u channels (format %04x)", sourceName(), rate, bits, channels, fmt);
	return kIOReturnSuccess;
}

IOReturn AnathemaHDAEngine::performAudioEngineStop()
{
	codec_t *c = &hda->codec;

	if (!mine())	// stopped when the screen went; the stream may be another engine's by now
		return kIOReturnSuccess;
	running = false;
	stopStream();
	hda->streamInterrupt(index, false);
	if (input()) {
		if (hda->inputs[jack].adc)
			azalia_comresp(c, hda->inputs[jack].adc, CORB_SET_CONVERTER_STREAM_CHANNEL, 0, nullptr);
		hda->closeInput(jack);
	} else if (kind == kAnaHDAScreen) {
		hda->hdmi.stop(hda->screens[jack].pin);
	} else if (hda->split && kind != kAnaHDADigital) {
		hda->connectOutputs();
	} else {
		c->dacs.cur = kind == kAnaHDADigital ? 1 : 0;
		azalia_codec_disconnect_stream(c, AUMODE_PLAY);
	}
	LOG("%s stops after %u turns of the buffer, %u FIFO or descriptor errors", sourceName(), wraps, fifoErrors);
	if (input()) {	// tells a dead jack from a program that macOS gives silence to
		UInt32 peak = 0;
		for (UInt32 i = 0; i < kFrames * channels; i++) {
			SInt32 v = frameBytes == channels * 2 ? ((SInt16 *)bufMem->getBytesNoCopy())[i] * 65536 :
								((SInt32 *)bufMem->getBytesNoCopy())[i];
			peak = IOMax(peak, (UInt32)(v < 0 ? -(SInt64)v : v));
		}
		LOG("the last buffer recorded peaks at %u.%02u%% of full scale", (UInt32)((UInt64)peak * 100 >> 31),
		    (UInt32)(((UInt64)peak * 10000 >> 31) % 100));
	}
	return kIOReturnSuccess;
}

UInt32 AnathemaHDAEngine::getCurrentSampleFrame()
{
	return (hda->r32(sd(HDA_SD_LPIB)) / frameBytes) % kFrames;
}

// the engine is stopped here; the next start uses it
IOReturn AnathemaHDAEngine::performFormatChange(IOAudioStream *, const IOAudioStreamFormat *f, const IOAudioSampleRate *r)
{
	if (f) {
		channels = f->fNumChannels;
		bits = f->fBitDepth;
		frameBytes = channels * f->fBitWidth / 8;
	}
	if (r)
		rate = r->whole;
	return kIOReturnSuccess;
}

IOReturn AnathemaHDAEngine::clipOutputSamples(const void *mixBuf, void *sampleBuf, UInt32 first, UInt32 frames,
					      const IOAudioStreamFormat *fmt, IOAudioStream *)
{
	UInt32 at = first * fmt->fNumChannels, n = frames * fmt->fNumChannels;

	if (fmt->fBitWidth == 16)
		IOAF_Float32ToNativeInt16((const float *)mixBuf + at, (SInt16 *)sampleBuf + at, n);
	else
		IOAF_Float32ToNativeInt32((const float *)mixBuf + at, (SInt32 *)sampleBuf + at, n);
	return kIOReturnSuccess;
}

IOReturn AnathemaHDAEngine::convertInputSamples(const void *sampleBuf, void *destBuf, UInt32 first, UInt32 frames,
						const IOAudioStreamFormat *fmt, IOAudioStream *)
{
	UInt32 at = first * fmt->fNumChannels, n = frames * fmt->fNumChannels;

	if (fmt->fBitWidth == 16)
		IOAF_NativeInt16ToFloat32((const SInt16 *)sampleBuf + at, (float *)destBuf, n);
	else
		IOAF_NativeInt32ToFloat32((const SInt32 *)sampleBuf + at, (float *)destBuf, n);
	return kIOReturnSuccess;
}

IOReturn AnathemaHDAEngine::volumeChanged(OSObject *target, IOAudioControl *, SInt32, SInt32 v)
{
	AnathemaHDAEngine *e = (AnathemaHDAEngine *)target;

	bool ok = e->input() ? e->hda->setInput(e->jack, v, e->hda->inputs[e->jack].muted) : e->hda->setVolume(e->way(), v);
	LOG("%s: volume %d%s", e->sourceName(), (int)v, ok ? "" : " refused, the codec does not answer");
	return ok ? kIOReturnSuccess : kIOReturnNotResponding;	// then macOS keeps the old value
}

IOReturn AnathemaHDAEngine::muteChanged(OSObject *target, IOAudioControl *, SInt32, SInt32 v)
{
	AnathemaHDAEngine *e = (AnathemaHDAEngine *)target;

	bool ok = e->input() ? e->hda->setInput(e->jack, e->hda->inputs[e->jack].gain, v != 0) :
			       e->hda->setMute(e->kind == kAnaHDALine, v != 0);
	LOG("%s: mute %d%s", e->sourceName(), (int)v, ok ? "" : " refused, the codec does not answer");
	return ok ? kIOReturnSuccess : kIOReturnNotResponding;
}

void AnathemaHDAEngine::free()
{
	OSSafeReleaseNULL(source);
	OSSafeReleaseNULL(level);
	if (hda) {
		hda->freeDMA(bufMem);
		hda->freeDMA(bdlMem);
	}
	IOAudioEngine::free();
}
