// SPDX-License-Identifier: MIT
#include "colour_screen.h"
#include "svga_core.h"
#include "card_read.h"
#include <libkern/c++/OSMetaClass.h>
#include <libkern/OSAtomic.h>

#define CS_LOG(fmt, ...) IOLog("%s: colours: " fmt "\n", who, ##__VA_ARGS__)

OSDefineMetaClassAndStructors(AnathemaFBAperture, IOMemoryDescriptor)
OSDefineMetaClassAndStructors(AnathemaFBColourScreen, OSObject)

AnathemaFBAperture *AnathemaFBAperture::make(IOMemoryDescriptor *range, IOByteCount bytes)
{
	AnathemaFBAperture *a = OSTypeAlloc(AnathemaFBAperture);
	if (!a) return nullptr;
	if (!a->init()) { a->release(); return nullptr; }
	a->_flags = kIOMemoryTypePhysical64 | kIODirectionInOut | kIOMemoryMapperNone;
	a->_length = bytes;
	// a range of its own: Apple's boot driver hands out a part of the whole video memory's descriptor, whose memory object is as
	// long as that, and xnu exchanges only two objects of the same length
	IOByteCount n = 0;
	const addr64_t at = range->getPhysicalSegment(0, &n, kIOMemoryMapperNone);
	if (at && n >= a->_length && !(at & PAGE_MASK)) a->plain = IODeviceMemory::withRange((IOPhysicalAddress)at, (IOPhysicalLength)a->_length);
	if (!a->plain) { a->release(); return nullptr; }
	// not kIOMapUnique: that would be a memory object of its own, and the exchange would miss macOS's mappings
	a->lock = IOLockAlloc();
	if (a->lock) a->mine = a->plain->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
	if (!a->mine) { a->release(); return nullptr; }
	a->plain->retain();
	a->gave[a->gaves++] = a->plain;
	return a;
}

void AnathemaFBAperture::free()
{
	bool used = out;                             // the way back failed: the pager would destroy the object macOS still draws into
	OSSafeReleaseNULL(mine);
	while (gaves) { IOMemoryDescriptor *d = gave[--gaves]; used |= d != plain && d->getRetainCount() > 1; d->release(); }
	if (!used) OSSafeReleaseNULL(plain);         // else left behind: a mapping made after a way back needs its pager and does not hold it
	if (lock) IOLockFree(lock);
	IOMemoryDescriptor::free();
}

// Empties the page tables of all mappings; who touches one again gets it back by a page fault. The flag that does it is taken
// back at once, and for a task: without one xnu faults the kernel's mappings in with its memory lock held, and with its block
// standing that waits for itself for ever.
void AnathemaFBAperture::flush()
{
	bool seen = false;
	for (uint32_t i = 0; i <= gaves; i++) {
		IOMemoryDescriptor *d = i < gaves ? gave[i] : now();     // the last exchange may have given `mine` one that nobody else got
		if (i == gaves && seen) break;
		seen |= d == now();
		d->redirect(nullptr, true);
		d->redirect(kernel_task, false);
	}
}

addr64_t AnathemaFBAperture::getPhysicalSegment(IOByteCount offset, IOByteCount *length, IOOptionBits options)
{
	return plain->getPhysicalSegment(offset, length, options);
}

IOMemoryMap *AnathemaFBAperture::makeMapping(IOMemoryDescriptor *, task_t task, IOVirtualAddress at, IOOptionBits options,
                                             IOByteCount offset, IOByteCount length)
{
	IOLockLock(lock);
	IOMemoryDescriptor *d = now();
	uint32_t i = 0;
	while (i < gaves && gave[i] != d) i++;
	if (i == gaves && gaves < kGave) { d->retain(); gave[gaves++] = d; }
	// a mapping nobody could take the memory from later is not made (16 WindowServers that each started with a table in use)
	IOMemoryMap *m = i < kGave ? d->makeMapping(d, task, at, options, offset, length) : nullptr;
	IOLockUnlock(lock);
	return m;
}

bool AnathemaFBColourScreen::wanted()
{
	uint32_t n = 1;
	return !PE_parse_boot_argn("ancolour", &n, sizeof(n)) || n;
}

AnathemaFBColourScreen *AnathemaFBColourScreen::make(IOService *owner, const char *who)
{
	if (!wanted()) return nullptr;
	AnathemaFBColourScreen *s = OSTypeAlloc(AnathemaFBColourScreen);
	if (!s) return nullptr;
	if (!s->init()) { s->release(); return nullptr; }
	s->who = who;
	s->owner = owner;
	s->awake = true;
	s->rules.init();
	s->use.identity();
	s->lock = IOLockAlloc();
	s->loop = IOWorkLoop::workLoop();
	s->timer = IOTimerEventSource::timerEventSource(s, tick);
	if (!s->lock || !s->loop || !s->timer || s->loop->addEventSource(s->timer) != kIOReturnSuccess) { s->release(); return nullptr; }
	return s;
}

void AnathemaFBColourScreen::free()
{
	if (timer) { timer->cancelTimeout(); if (loop) loop->removeEventSource(timer); }
	OSSafeReleaseNULL(timer);
	OSSafeReleaseNULL(loop);
	drop();
	OSSafeReleaseNULL(aper);
	if (lock) IOLockFree(lock);
	OSObject::free();
}

static uint64_t nowUS()
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000;
}

IOReturn AnathemaFBColourScreen::setTable(uint32_t channels, uint32_t count, uint32_t width, const void *data)
{
	IOLockLock(lock);                            // no memory is asked for: a table that ends an inversion must always get in
	const bool ok = rules.set(channels, count, width, data, current_task() == kernel_task, nowUS());
	const FBColour &next = rules.next;
	const bool changes = next.active;
	if (ok) { fresh = true; tries = 0; }
	const bool say = logged < 6 || (ok && changes != said) || (!ok && logged < 40);
	if (say) { logged++; said = changes; }
	const uint32_t low = next.lut[0][0] | next.lut[1][0] | next.lut[2][0], high = next.lut[0][255] | next.lut[1][255] | next.lut[2][255];
	IOLockUnlock(lock);
	if (ok) timer->setTimeoutUS(1);
	if (say) CS_LOG("table %u x %u of %u bits: %s, black to %06x, white to %06x", channels, count, width,
	                !ok ? "refused" : changes ? "changes the picture" : "changes nothing", low, high);
	return ok ? kIOReturnSuccess : kIOReturnBadArgument;
}

void AnathemaFBColourScreen::tick(OSObject *me, IOTimerEventSource *t)
{
	AnathemaFBColourScreen *s = (AnathemaFBColourScreen *)me;
	if (!s->awake || (!s->aper && !s->load)) return;     // the next mode, or waking, starts the timer again
	const uint64_t t0 = mach_absolute_time();
	IOLockLock(s->lock);
	if (s->rules.tooDark(nowUS())) { s->fresh = true; IOLog("%s: colours: the table was black for too long, the one before it counts\n", s->who); }
	const bool all = s->fresh;
	if (all) { s->use = s->rules.next; s->fresh = false; }
	const uint64_t age = s->rules.age(nowUS());
	IOLockUnlock(s->lock);
	if (s->byChip(all) || !s->aper) return;
	bool changed = false;
	switch (s->policy.next(s->use.bytes, age)) {
	case FBColourPolicy::kOn:
		if (s->on()) { s->policy.on = true; s->policy.failed = 0; }
		else s->policy.failed++;
		break;
	case FBColourPolicy::kOff:                   // only once every row went out plain, and never to a card that does not answer
		changed = s->look(all, kPassUS);
		if (s->cut || s->due || t0 < s->backAt) break;
		if (s->answers()) s->policy.on = !s->off(true);
		if (s->policy.on) clock_interval_to_deadline(1, kSecondScale, &s->backAt);     // the copying goes on meanwhile
		break;
	case FBColourPolicy::kLook: changed = s->look(all, kPassUS); break;
	case FBColourPolicy::kNothing: break;
	}
	uint32_t us = s->policy.waitUS(s->use.bytes, age);
	if (s->policy.on) {
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		us = s->pace.sleepUS(changed, ns / 1000);
		if (ns > 100000000) us = (uint32_t)(ns < 1000000000 ? ns / 250 : 4000000);     // a card this slow: a fifth of a processor
	}
	if (us) t->setTimeoutUS(us);
}

bool AnathemaFBColourScreen::byChip(bool all)
{
	if (!load) return false;
	const int r = load(chip, use.active ? &use : nullptr, all);
	if (r == kNever) {
		CS_LOG("the chip does not keep a colour table: the picture is copied through ours");
		load = nullptr;
		return false;
	}
	IOLockLock(lock);
	if (r == kLater) fresh = true;
	const bool wait = fresh ? tries++ < 10 : use.active;       // an output that stays dark: whoever turns it on says so
	const uint32_t us = r == kLater ? 200000 : fresh ? 1 : 1000000;
	IOLockUnlock(lock);
	if (wait) timer->setTimeoutUS(us);
	return true;
}

void AnathemaFBColourScreen::hardware(int (*f)(void *, const AnaRamp *, bool), void *ctx) { chip = ctx; load = f; }

void AnathemaFBColourScreen::again()
{
	IOLockLock(lock);
	fresh = true;
	tries = 0;
	IOLockUnlock(lock);
	timer->setTimeoutUS(1);
}

// Does the card keep what is written to it? A dead link reads as ones and drops writes. Nobody else writes through `screen`.
bool AnathemaFBColourScreen::answers()
{
	volatile uint32_t *a = (volatile uint32_t *)screen->getVirtualAddress();
	const uint32_t was = *a, v = was ^ 1u << 24;
	*a = v;
	OSSynchronizeIO();
	const bool ok = *a == v;
	*a = was;
	return ok;
}

// xnu logs an exchange that failed inside and reports success, so look: does a byte the screen does not show come back?
bool AnathemaFBColourScreen::onCard()
{
	volatile uint32_t *a = (volatile uint32_t *)aper->mine->getVirtualAddress(), *b = (volatile uint32_t *)screen->getVirtualAddress();
	const uint32_t was = *a;
	bool same = true;
	for (uint32_t i = 1; i <= 4 && same; i++) {     // four values, macOS may draw this pixel at the same time
		const uint32_t v = (was & 0xffffff) | ((was >> 24) ^ i) << 24;
		*a = v;
		OSSynchronizeIO();
		same = *b >> 24 == v >> 24;
	}
	*a = was;
	return same;
}

// Puts `with` behind every mapping of the aperture. Everybody who draws waits meanwhile; readBack: what the screen shows is
// copied into `sent` and the RAM in that time.
// The order matters. xnu's own block comes first: who touches the memory from then on waits without holding anything. It does
// not empty the page tables for a card's memory, flush does. The flag on the descriptors that flush uses must never stand
// while others run: a page fault that got past xnu's block sleeps on it and holds the memory object, the exchange waits for
// that fault without end, and the flag was to be taken back only after the exchange. Nobody could draw any more.
// Such a fault can still enter the old memory into a page table until the exchange, hence the last flush.
bool AnathemaFBColourScreen::exchange(IOMemoryDescriptor *with, bool readBack)
{
	IOLockLock(aper->lock);
	aper->mine->redirect((IOMemoryDescriptor *)nullptr, 0, 0ULL);
	aper->flush();
	if (readBack) {
		const uint8_t *from = (const uint8_t *)screen->getVirtualAddress();
		uint8_t *to = (uint8_t *)ram->getBytesNoCopy();      // the RAM until the exchange, the card's memory after it
		for (uint32_t y = 0; y < h; y++) {
			cardRead(sent + (size_t)y * w, from + (size_t)y * stride, (size_t)w * 4);
			memcpy(to + (size_t)y * stride, sent + (size_t)y * w, (size_t)w * 4);
		}
	}
	aper->flush();
	aper->mine->retain();
	const IOReturn rc = aper->mine->redirect(with, 0, 0ULL);
	if (rc == kIOReturnSuccess) aper->mine->release();    // else xnu's makeMapping has let go of it once
	aper->flush();
	IOLockUnlock(aper->lock);
	const bool done = onCard() != (with == ram);
	if (done) aper->out = with == ram;
	if (!done) CS_LOG("the memory was not exchanged: 0x%x", rc);
	return done;
}

bool AnathemaFBColourScreen::on()
{
	const size_t bytes = (size_t)aper->getLength(), pixels = (size_t)w * h * 4;
	if (bytes < (size_t)stride * h) return false;
	ram = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut | kIOMemoryPageable | kIOMemoryKernelUserShared, bytes, page_size);
	sent = (uint32_t *)IOMallocAligned(pixels, 64);
	line = (uint32_t *)IOMallocAligned((size_t)w * 4, 64);
	screen = aper->plain->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapUnique | kIOMapWriteCombineCache);
	const uint64_t t0 = mach_absolute_time();
	if (!ram || !sent || !line || !screen || !onCard() || !exchange(ram, true)) {
		CS_LOG("no table: memory %d, copy %d, screen %d", ram != nullptr, sent != nullptr, screen != nullptr);
		drop();
		return false;
	}
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	look(true, kPassUS);                         // on a slow card the rest follows with the timer
	owner->setProperty("AnathemaFBColourTable", true);
	CS_LOG("table in use, %ux%u, drawing stood still for %llu us", w, h, (unsigned long long)(ns / 1000));
	return true;
}

// false: the memory stays exchanged, and what macOS draws keeps going through the table that changes nothing
bool AnathemaFBColourScreen::off(bool show)
{
	// Never for aper->plain: for a physical range xnu builds a new descriptor and faults it in during the exchange. That fails,
	// and freeing the descriptor then waits for the request this very thread holds: macOS stands still. The card's memory object
	// is behind the RAM's own mapping now, so a descriptor over that address gives back the very object the RAM was exchanged
	// for. (Not another mapping of the card: its pager would later destroy the object it was made with, whoever has that then.)
	IOMemoryDescriptor *card = IOMemoryDescriptor::withAddressRange((IOVirtualAddress)ram->getBytesNoCopy(), aper->plain->getLength(), kIODirectionInOut, kernel_task);
	const bool done = card && exchange(card, false);
	OSSafeReleaseNULL(card);                     // `mine` holds it
	if (!done) return false;
	// what was drawn between the last look and the exchange; behind the RAM's own mapping is the RAM again
	const uint8_t *from = (const uint8_t *)ram->getBytesNoCopy();
	uint8_t *to = (uint8_t *)screen->getVirtualAddress();
	for (uint32_t y = 0; show && y < h; y++) {
		const uint32_t *a = (const uint32_t *)(from + (size_t)y * stride), *b = sent + (size_t)y * w;
		if (!svgaSame(a, b, w))
			for (uint32_t x = 0; x < w; x++) if (a[x] != b[x]) ((volatile uint32_t *)(to + (size_t)y * stride))[x] = a[x];
	}
	drop();
	owner->setProperty("AnathemaFBColourTable", false);
	CS_LOG("table no longer in use");
	return true;
}

void AnathemaFBColourScreen::drop()
{
	if (sent) IOFreeAligned(sent, (size_t)w * h * 4);
	if (line) IOFreeAligned(line, (size_t)w * 4);
	sent = line = nullptr;
	OSSafeReleaseNULL(screen);
	OSSafeReleaseNULL(ram);
}

// Brings what macOS drew since the last look to the screen. all: every pixel (another table, or the card forgot).
// A card that answers slowly (its link failing, say) must not take a processor, nor hold up a mode change for seconds: after
// limitUS the pass ends (cut), and the next one goes on below it.
bool AnathemaFBColourScreen::look(bool all, uint32_t limitUS)
{
	const uint8_t *from = (const uint8_t *)aper->mine->getVirtualAddress();
	uint8_t *to = (uint8_t *)screen->getVirtualAddress();
	const uint32_t bands = (h + kBand - 1) / kBand;
	const uint64_t t0 = mach_absolute_time();
	bool changed = false;
	if (all) due = bands;                        // so many bands are written even if macOS drew nothing in them
	if (band >= bands) band = 0;
	cut = false;
	for (uint32_t n = 0; n < bands; n++) {
		const uint32_t y0 = band * kBand, rows = h - y0 < kBand ? h - y0 : kBand;
		SvgaRect r;
		bool hit = svgaChanged(from + (size_t)y0 * stride, stride, sent + (size_t)y0 * w, w, rows, &r, 1) != 0;
		if (due) { due--; r = { 0, 0, w, rows }; hit = true; }
		for (uint32_t y = r.y; hit && y < r.y + r.h; y++) {
			use.row(line, sent + (size_t)(y0 + y) * w + r.x, r.w);
			memcpy(to + (size_t)(y0 + y) * stride + (size_t)r.x * 4, line, (size_t)r.w * 4);
		}
		changed |= hit;
		band = band + 1 < bands ? band + 1 : 0;
		if (!hit) continue;
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		if (ns / 1000 >= limitUS && n + 1 < bands) { cut = true; break; }
	}
	return changed;
}

struct ColourMode { uint64_t bytes; uint32_t w, h, stride; };

IODeviceMemory *AnathemaFBColourScreen::aperture(IODeviceMemory *range, uint64_t bytes, uint32_t width, uint32_t height, uint32_t rowBytes)
{
	if (!range) return nullptr;
	ColourMode m = { bytes, width, height, rowBytes };
	AnathemaFBAperture *a = nullptr;
	loop->runAction(setOnLoop, this, range, &m, &a);
	if (!a) return range;
	range->release();
	return (IODeviceMemory *)(IOMemoryDescriptor *)a;     // as IODeviceMemory::withRange does: that class has no members
}

// WindowServer does not map the aperture but the video memory (kIOFBVRAMMemory), on its own thread: it gets the same object,
// if the picture lies at the start of that memory. A kernel thread asks only to hold back or let through the mappings of the
// range itself around sleep (IOMemoryDescriptor::redirect): it gets that range.
IODeviceMemory *AnathemaFBColourScreen::vram(IODeviceMemory *whole)
{
	if (!whole || current_task() == kernel_task) return whole;
	AnathemaFBAperture *a = nullptr;
	loop->runAction(vramOnLoop, this, whole, &a);
	if (!a) return whole;
	whole->release();
	return (IODeviceMemory *)(IOMemoryDescriptor *)a;
}

IOReturn AnathemaFBColourScreen::vramOnLoop(OSObject *me, void *whole, void *out, void *, void *)
{
	AnathemaFBColourScreen *s = (AnathemaFBColourScreen *)me;
	IOMemoryDescriptor *d = (IOMemoryDescriptor *)whole;
	if (!s->aper || s->aper->getLength() > d->getLength() || s->aper->getPhysicalSegment(0, nullptr) != d->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone)) return kIOReturnUnsupported;
	s->aper->retain();
	*(AnathemaFBAperture **)out = s->aper;
	return kIOReturnSuccess;
}

// WindowServer maps the video memory once, before the first mode change, and draws every later mode through that mapping: the
// object must outlive the modes, and be as long as the longest of them. A new mode only changes where the picture lies in it.
IOReturn AnathemaFBColourScreen::setOnLoop(OSObject *me, void *range, void *mode, void *out, void *)
{
	AnathemaFBColourScreen *s = (AnathemaFBColourScreen *)me;
	const ColourMode *m = (const ColourMode *)mode;
	IOMemoryDescriptor *d = (IOMemoryDescriptor *)range;
	const IOByteCount bytes = m->bytes < d->getLength() ? m->bytes : d->getLength();
	const bool fits = m->w && m->h && m->stride >= m->w * 4 && (uint64_t)m->stride * m->h <= bytes;
	if (!s->aper || !fits || s->aper->plain->getLength() != bytes || s->aper->getPhysicalSegment(0, nullptr) != d->getPhysicalSegment(0, nullptr)) {
		if (s->policy.on) s->off(false);         // other memory: the old picture has no place on the screen any more
		s->drop();
		s->policy.on = false;
		s->policy.failed = 0;
		OSSafeReleaseNULL(s->aper);
		s->w = m->w; s->h = m->h; s->stride = m->stride;
		if (fits) s->aper = AnathemaFBAperture::make(d, bytes);
		if (s->aper) s->timer->setTimeoutUS(FBColourPolicy::kStandUS);
	} else if (s->w != m->w || s->h != m->h || s->stride != m->stride) {
		s->shape(m->w, m->h, m->stride);
	}
	if (s->aper) { s->aper->retain(); *(AnathemaFBAperture **)out = s->aper; }
	return kIOReturnSuccess;
}

// The new mode's picture in the same memory. With a table in use the memory stays exchanged, the copies get the new size.
void AnathemaFBColourScreen::shape(uint32_t nw, uint32_t nh, uint32_t ns)
{
	if (policy.on) {
		uint32_t *a = (uint32_t *)IOMallocAligned((size_t)nw * nh * 4, 64), *b = (uint32_t *)IOMallocAligned((size_t)nw * 4, 64);
		if (a && b) {
			IOFreeAligned(sent, (size_t)w * h * 4);
			IOFreeAligned(line, (size_t)w * 4);
			sent = a; line = b;
		} else {
			if (a) IOFreeAligned(a, (size_t)nw * nh * 4);
			if (b) IOFreeAligned(b, (size_t)nw * 4);
			if (!off(false)) return;         // neither works: the old shape stays, a wrong picture inside the same memory
			policy.on = false;
		}
	}
	w = nw; h = nh; stride = ns;
	again();
}

IOReturn AnathemaFBColourScreen::wakeOnLoop(OSObject *me, void *on, void *, void *, void *)
{
	AnathemaFBColourScreen *s = (AnathemaFBColourScreen *)me;
	s->awake = on != nullptr;
	if (!s->awake) return kIOReturnSuccess;
	IOLockLock(s->lock);
	s->rules.awake();
	IOLockUnlock(s->lock);
	s->again();                                  // the card may have forgotten its picture
	return kIOReturnSuccess;
}

IOReturn AnathemaFBColourScreen::stopOnLoop(OSObject *me, void *, void *, void *, void *)
{
	AnathemaFBColourScreen *s = (AnathemaFBColourScreen *)me;
	s->timer->cancelTimeout();
	if (s->load) s->load(s->chip, nullptr, true);
	s->load = nullptr;
	if (s->policy.on) { s->use.identity(); s->look(true, kLastUS); s->off(true); s->policy.on = false; s->drop(); }
	OSSafeReleaseNULL(s->aper);
	return kIOReturnSuccess;
}

void AnathemaFBColourScreen::setAwake(bool yes) { loop->runAction(wakeOnLoop, this, yes ? this : nullptr); }

void AnathemaFBColourScreen::setLit(bool yes)
{
	IOLockLock(lock);
	const bool back = rules.setLit(yes, nowUS());
	IOLockUnlock(lock);
	if (back || (yes && load)) again();
}

void AnathemaFBColourScreen::stop() { loop->runAction(stopOnLoop, this); }
