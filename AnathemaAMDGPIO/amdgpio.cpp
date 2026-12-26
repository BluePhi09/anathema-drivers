/*	$OpenBSD: amdgpio.c,v 1.12 2025/06/16 15:44:35 kettenis Exp $	*/
/*
 * Copyright (c) 2016 Mark Kettenis
 * Copyright (c) 2019 James Hastings
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
/*
 * AnathemaAMDGPIO: OpenBSD's amdgpio(4) for macOS 27 (IOKit). The GPIO
 * controller of AMD's FCH (ACPI AMDI0030, AMD0030); on Ryzen laptops the I2C
 * HID touchpad's interrupt is a GpioInt on it.
 *
 * Where OpenBSD hangs a handler on a pin with acpi_gpio's intr_establish,
 * this driver is an IOInterruptController: a client puts the controller's
 * InterruptControllerName (a property of this service) into its own
 * IOInterruptControllers and { pin, GpioInt interrupt flags } (two 32-bit
 * words) into its IOInterruptSpecifiers, then uses IOInterruptEventSource as
 * with any interrupt. AnathemaI2CHID does so.
 *
 * Differences from OpenBSD, and why:
 * - IOKit registers a handler disabled and enables it on its own, so
 *   intr_establish's register change leaves the interrupt off; enabling is
 *   amdgpio_intr_enable.
 * - IOKit masks a level interrupt while its handler's work loop runs (the
 *   I2C read cannot happen at interrupt level) and unmasks it after. That
 *   mask is the pin's interrupt mask bit alone, so an edge that comes
 *   meanwhile is latched and not lost; amdgpio_intr_disable clears the enable
 *   bit too and is used for unhandled pins, as in OpenBSD.
 * - The controller's own interrupt is taken when the first client asks for a
 *   pin, not at start: AMD desktops have this controller too, without a
 *   client, and there the driver leaves pins and interrupt alone.
 * - A pin whose handler is masked is left alone in the interrupt routine
 *   instead of being called.
 * - It stays: clients hold pins, and IOKit has no way to take an interrupt
 *   controller back. An unload is refused.
 * - A register that reads as all ones is a chip that does not answer: no
 *   client is called for it.
 * - OpenBSD changes a register by reading it and writing it back. One wrong
 *   read would then stay in the pin for good, so here a pin's settings are
 *   read once, until they hold still (amdgpio_settled), and kept; every write
 *   is made from what was kept. The same for the master register. As long as
 *   they are not known the pin stays off, and each enable looks again.
 * - Read and write of pins (acpi_gpio read_pin, write_pin) are not ported:
 *   nothing here uses them yet.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOInterruptController.h>
#include <IOKit/IOInterrupts.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include "amdgpio.h"

enum { kMaxPins = 184 };

class AnathemaAMDGPIO : public IOInterruptController {
	OSDeclareDefaultStructors(AnathemaAMDGPIO)

	IOMemoryMap *sc_map;
	volatile uint8_t *sc_base;
	/*
	 * a pin's register, and that its mask agrees with the kernel's notes
	 * (interruptDisabledSoft, interruptDisabledHard); taken at interrupt
	 * level, no call out with it held
	 */
	IOSimpleLock *sc_lock;
	IOLock *sc_first;		/* two clients may be the first one */
	const OSSymbol *sc_name;
	int sc_npins;
	bool sc_asleep;
	bool sc_established;		/* the controller's own interrupt is taken */
	uint32_t sc_count;		/* interrupts so far */
	uint32_t sc_pin_count[kMaxPins];
	uint32_t sc_flags[kMaxPins];	/* GpioInt flags of each pin's handler */
	bool sc_missed[kMaxPins];	/* an edge came while disabled */
	bool sc_known[kMaxPins];	/* sc_pin_cfg is */
	/* what the pin is set to, without AMDGPIO_CONF_STATUS (sc_lock) */
	uint32_t sc_pin_cfg[kMaxPins];
	uint32_t sc_eoi;		/* see amdgpio_eoi */
	int sc_strange;			/* pins without a client it may still
					 * look at in this interrupt */
	struct amdgpio_regs sc_regs;

	uint32_t
	read4(uint32_t off)
	{
		return *(volatile uint32_t *)(sc_base + off);
	}
	void
	write4(uint32_t off, uint32_t v)
	{
		*(volatile uint32_t *)(sc_base + off) = v;
	}
	static uint32_t
	read4_cb(void *c, uint32_t off)
	{
		return ((AnathemaAMDGPIO *)c)->read4(off);
	}
	static void
	write4_cb(void *c, uint32_t off, uint32_t v)
	{
		((AnathemaAMDGPIO *)c)->write4(off, v);
	}

	/*
	 * Write a pin's settings, with sc_lock held. A one written to the
	 * status bit clears it. An edge pin's is only for pin_wanted to clear,
	 * before the client is called: an edge that comes later has to stay.
	 * A level pin says it again by itself.
	 */
	void
	write_pin(int pin, uint32_t status = 0)
	{
		if (!sc_known[pin])
			return;
		if (!(sc_flags[pin] & LR_GPIO_MODE))
			status |= AMDGPIO_CONF_INT_STS;
		write4(pin * 4, sc_pin_cfg[pin] | status);
	}

	/* change a pin's settings, safe against the interrupt routine */
	void
	update4(int pin, uint32_t clear, uint32_t set)
	{
		IOInterruptState s = IOSimpleLockLockDisableInterrupt(sc_lock);
		sc_pin_cfg[pin] = (sc_pin_cfg[pin] & ~clear) | set;
		write_pin(pin);
		IOSimpleLockUnlockEnableInterrupt(sc_lock, s);
	}

	/* the pin and flags a client asks for, -1 if it is no pin of ours */
	int
	specifier(IOService *nub, int source, uint32_t *flags)
	{
		OSArray *specs = OSDynamicCast(OSArray,
		    nub->getProperty(gIOInterruptSpecifiersKey));
		OSData *d = specs ?
		    OSDynamicCast(OSData, specs->getObject(source)) : nullptr;
		if (!d || d->getLength() < 4)
			return -1;
		const uint32_t *w = (const uint32_t *)d->getBytesNoCopy();
		int pin = (int)w[0];
		*flags = d->getLength() >= 8 ? w[1] : LR_GPIO_LEVEL;
		if (pin < 0 || pin >= sc_npins || pin == AMDGPIO_NO_PIN)
			return -1;
		return pin;
	}

	bool pin_wanted(int pin);
	bool learn(int pin);
	void pin_call(int pin);
	int amdgpio_pin_intr(int pin);
	void amdgpio_missed();
	static int
	pin_intr_cb(void *arg, int pin)
	{
		return ((AnathemaAMDGPIO *)arg)->amdgpio_pin_intr(pin);
	}

	void amdgpio_restore();
	void report();

public:
	bool start(IOService *provider) override;
	bool terminate(IOOptionBits) override { return false; }
	void free(void) override;
	IOReturn setPowerState(unsigned long state, IOService *) override;
	bool
	serializeProperties(OSSerialize *s) const override
	{
		const_cast<AnathemaAMDGPIO *>(this)->report();
		return IOInterruptController::serializeProperties(s);
	}

	IOReturn registerInterrupt(IOService *nub, int source, void *target,
	    IOInterruptHandler handler, void *refCon) override;
	IOReturn getInterruptType(IOService *nub, int source,
	    int *interruptType) override;
	IOInterruptAction getInterruptHandlerAddress(void) override;
	IOReturn handleInterrupt(void *refCon, IOService *nub,
	    int source) override;
	bool
	vectorCanBeShared(IOInterruptVectorNumber, IOInterruptVector *) override
	{
		return false;
	}
	void initVector(IOInterruptVectorNumber, IOInterruptVector *) override;
	int getVectorType(IOInterruptVectorNumber, IOInterruptVector *) override;
	void disableVectorHard(IOInterruptVectorNumber,
	    IOInterruptVector *) override;
	void enableVector(IOInterruptVectorNumber, IOInterruptVector *) override;
	IOReturn enableInterrupt(IOService *nub, int source) override;
	IOReturn disableInterrupt(IOService *nub, int source) override;
};

OSDefineMetaClassAndStructors(AnathemaAMDGPIO, IOInterruptController)

bool
AnathemaAMDGPIO::start(IOService *provider)
{
	IOACPIPlatformDevice *acpi =
	    OSDynamicCast(IOACPIPlatformDevice, provider);
	UInt32 uid;
	char name[48];

	if (!acpi || !IOService::start(provider))
		return false;

	if (acpi->evaluateInteger("_UID", &uid) != kIOReturnSuccess) {
		IOLog("AnathemaAMDGPIO: %s: can't find uid\n",
		    provider->getName());
		return false;
	}

	switch (uid) {
	case 0:
		sc_npins = 184;
		break;
	default:
		IOLog("AnathemaAMDGPIO: %s: uid %u not supported\n",
		    provider->getName(), (unsigned)uid);
		return false;
	}

	sc_map = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
	if (!sc_map) {
		IOLog("AnathemaAMDGPIO: %s: can't map registers\n",
		    provider->getName());
		return false;
	}
	if (sc_map->getLength() < AMDGPIO_IRQ_STS + 8) {
		IOLog("AnathemaAMDGPIO: %s: only 0x%llx bytes of registers\n",
		    provider->getName(),
		    (unsigned long long)sc_map->getLength());
		return false;
	}
	sc_base = (volatile uint8_t *)sc_map->getVirtualAddress();
	sc_regs = { read4_cb, write4_cb, this };

	sc_lock = IOSimpleLockAlloc();
	vectors = IONew(IOInterruptVector, sc_npins);
	if (vectors)
		bzero(vectors, sc_npins * sizeof(IOInterruptVector));
	sc_first = IOLockAlloc();
	if (!sc_lock || !vectors || !sc_first)
		return false;
	for (int i = 0; i < sc_npins; i++)
		if (!(vectors[i].interruptLock = IOLockAlloc()))
			return false;

	/* one name per controller: a machine may have more than one */
	snprintf(name, sizeof(name), "AnathemaAMDGPIO@%llx",
	    provider->getRegistryEntryID());
	sc_name = OSSymbol::withCString(name);
	if (!sc_name)
		return false;

	if (getPlatform()->registerInterruptController(
	    const_cast<OSSymbol *>(sc_name), this) != kIOReturnSuccess)
		return false;
	setProperty("InterruptControllerName", const_cast<OSSymbol *>(sc_name));

	static IOPMPowerState states[2] = {
		{kIOPMPowerStateVersion1, 0, 0, 0},
		{kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn,
		    kIOPMPowerOn},
	};
	PMinit();
	provider->joinPMtree(this);
	registerPowerDriver(this, states, 2);
	makeUsable();

	IOLog("AnathemaAMDGPIO: %s uid %u addr 0x%llx/0x%llx, %d pins\n",
	    provider->getName(), (unsigned)uid,
	    (unsigned long long)sc_map->getPhysicalAddress(),
	    (unsigned long long)sc_map->getLength(), sc_npins);
	registerService();
	return true;
}

/* after a start that failed; one that worked is for ever */
void
AnathemaAMDGPIO::free(void)
{
	if (vectors) {
		for (int i = 0; i < sc_npins; i++)
			if (vectors[i].interruptLock)
				IOLockFree(vectors[i].interruptLock);
		IODelete(vectors, IOInterruptVector, sc_npins);
		vectors = nullptr;
	}
	if (sc_first)
		IOLockFree(sc_first);
	if (sc_lock)
		IOSimpleLockFree(sc_lock);
	OSSafeReleaseNULL(sc_name);
	OSSafeReleaseNULL(sc_map);
	IOInterruptController::free();
}

/* amdgpio_activate: DVACT_SUSPEND and DVACT_RESUME */
IOReturn
AnathemaAMDGPIO::setPowerState(unsigned long state, IOService *)
{
	if (!state && !sc_asleep) {
		sc_asleep = true;
	} else if (state && sc_asleep) {
		amdgpio_restore();
		sc_asleep = false;
	}
	return IOPMAckImplied;
}

/*
 * Nothing is saved before the sleep: what a pin is set to is known, the mask
 * of a client that enables it meanwhile or is awake before us included.
 */
void
AnathemaAMDGPIO::amdgpio_restore()
{
	int pin;

	for (pin = 0; pin < sc_npins; pin++) {
		if (pin == AMDGPIO_NO_PIN || !vectors[pin].interruptRegistered)
			continue;
		IOInterruptState s = IOSimpleLockLockDisableInterrupt(sc_lock);
		write_pin(pin);
		IOSimpleLockUnlockEnableInterrupt(sc_lock, s);
	}
	amdgpio_eoi(&sc_regs, sc_eoi);	/* one may have been due before */
}

IOReturn
AnathemaAMDGPIO::registerInterrupt(IOService *nub, int source, void *target,
    IOInterruptHandler handler, void *refCon)
{
	uint32_t flags;
	int pin = specifier(nub, source, &flags);

	if (pin < 0)
		return kIOReturnBadArgument;
	IOLockLock(sc_first);
	IOReturn e = kIOReturnSuccess;
	if (!sc_established) {
		e = getProvider()->registerInterrupt(0, this,
		    getInterruptHandlerAddress(), nullptr);
		if (e == kIOReturnSuccess) {
			sc_established = true;
			getProvider()->enableInterrupt(0);
		}
	}
	IOLockUnlock(sc_first);
	if (e != kIOReturnSuccess) {
		IOLog("AnathemaAMDGPIO: %s: can't establish interrupt: "
		    "0x%x\n", getProvider()->getName(), e);
		return e;
	}
	sc_flags[pin] = flags;
	IOReturn r = IOInterruptController::registerInterrupt(nub, source,
	    target, handler, refCon);
	IOLog("AnathemaAMDGPIO: pin %d (%s, %s) for %s: 0x%x\n", pin,
	    (flags & LR_GPIO_MODE) ? "edge" : "level",
	    (flags & LR_GPIO_POLARITY) == LR_GPIO_ACTLO ? "active low" :
	    (flags & LR_GPIO_POLARITY) == LR_GPIO_ACTBOTH ? "both" :
	    "active high", nub->getName(), r);
	if (r == kIOReturnSuccess && !sc_known[pin])
		IOLog("AnathemaAMDGPIO: pin %d does not say how it is set up, "
		    "off until it does\n", pin);
	return r;
}

/* asked before the handler is registered, so from the specifier itself */
IOReturn
AnathemaAMDGPIO::getInterruptType(IOService *nub, int source,
    int *interruptType)
{
	uint32_t flags;

	if (!interruptType || specifier(nub, source, &flags) < 0)
		return kIOReturnBadArgument;
	*interruptType = (flags & LR_GPIO_MODE) ? kIOInterruptTypeEdge :
	    kIOInterruptTypeLevel;
	return kIOReturnSuccess;
}

int
AnathemaAMDGPIO::getVectorType(IOInterruptVectorNumber pin,
    IOInterruptVector *)
{
	return (sc_flags[pin] & LR_GPIO_MODE) ? kIOInterruptTypeEdge :
	    kIOInterruptTypeLevel;
}

/*
 * Are the settings of the pin and of the master register known? If not, read
 * them, at most AMDGPIO_READS times each and without the lock. A pin that
 * becomes known is turned off, for enableInterrupt to open it.
 */
bool
AnathemaAMDGPIO::learn(int pin)
{
	uint32_t master, cfg;

	if (sc_known[pin])
		return true;
	if (!sc_eoi) {
		if (!amdgpio_settled(&sc_regs, AMDGPIO_IRQ_MASTER,
		    AMDGPIO_IRQ_MASTER_EOI, &master))
			return false;
		sc_eoi = master | AMDGPIO_IRQ_MASTER_EOI;
	}
	if (!amdgpio_settled(&sc_regs, pin * 4, AMDGPIO_CONF_STATUS, &cfg))
		return false;
	IOInterruptState s = IOSimpleLockLockDisableInterrupt(sc_lock);
	if (!sc_known[pin]) {
		sc_pin_cfg[pin] = amdgpio_intr_conf(cfg, sc_flags[pin]);
		sc_known[pin] = true;
		/* what it latched so far was for nobody */
		write_pin(pin, AMDGPIO_CONF_INT_STS);
	}
	IOSimpleLockUnlockEnableInterrupt(sc_lock, s);
	return true;
}

/* amdgpio_intr_establish, without enabling the interrupt */
void
AnathemaAMDGPIO::initVector(IOInterruptVectorNumber pin, IOInterruptVector *)
{
	IOInterruptState s = IOSimpleLockLockDisableInterrupt(sc_lock);
	sc_missed[pin] = false;		/* the last client's */
	sc_pin_cfg[pin] = amdgpio_intr_conf(sc_pin_cfg[pin], sc_flags[pin]);
	write_pin(pin, AMDGPIO_CONF_INT_STS);
	IOSimpleLockUnlockEnableInterrupt(sc_lock, s);
	learn(pin);
}

/* amdgpio_intr_enable */
void
AnathemaAMDGPIO::enableVector(IOInterruptVectorNumber pin,
    IOInterruptVector *)
{
	update4(pin, 0, AMDGPIO_CONF_INT_MASK | AMDGPIO_CONF_INT_EN);
}

/* masked only: the pin keeps latching edges meanwhile */
void
AnathemaAMDGPIO::disableVectorHard(IOInterruptVectorNumber pin,
    IOInterruptVector *)
{
	update4(pin, AMDGPIO_CONF_INT_MASK, 0);
}

/* the way from a client's interrupt to its vector, as IOKit goes it itself */
struct AnInterruptSources : IOService {
	static IOInterruptVectorNumber
	vector(IOService *nub, int source)
	{
		return *(const IOInterruptVectorNumber *)
		    (nub->*&AnInterruptSources::_interruptSources)[source]
		    .vectorData->getBytesNoCopy();
	}
};

/*
 * IOInterruptController's own clears the soft mark and then looks whether the
 * interrupt routine is at work. On x86 the look can be over before the other
 * CPU sees the mark: it then masks the pin, and nobody unmasks it any more.
 * An edge that came meanwhile has been taken from the pin and is not repeated:
 * the interrupt routine is sent for once more, and finds it in the notes.
 *
 * The end of interrupt is written here too. It is the interrupt routine's, but
 * if that one got lost the routine never runs again, for no pin, and a client
 * that enables its pin once more is the only one left to say it. The pin is
 * written whatever the notes say, for a write can get lost as well.
 */
IOReturn
AnathemaAMDGPIO::enableInterrupt(IOService *nub, int source)
{
	IOInterruptVectorNumber pin = AnInterruptSources::vector(nub, source);
	IOInterruptVector *vector = &vectors[pin];

	bool known = learn(pin);
	IOInterruptState s = IOSimpleLockLockDisableInterrupt(sc_lock);
	if (vector->interruptDisabledSoft) {
		vector->interruptDisabledSoft = 0;
		if (known) {
			vector->interruptDisabledHard = 0;
			sc_pin_cfg[pin] |=
			    AMDGPIO_CONF_INT_MASK | AMDGPIO_CONF_INT_EN;
			write_pin(pin);
			amdgpio_eoi(&sc_regs, sc_eoi);
		}
	}
	bool again = sc_missed[pin];
	IOSimpleLockUnlockEnableInterrupt(sc_lock, s);
	if (again)
		getProvider()->causeInterrupt(0);
	return kIOReturnSuccess;
}

/* the mark has to be out before IOKit's looks for a handler at work */
IOReturn
AnathemaAMDGPIO::disableInterrupt(IOService *nub, int source)
{
	vectors[AnInterruptSources::vector(nub, source)]
	    .interruptDisabledSoft = 1;
	__asm__ volatile("mfence" ::: "memory");
	return IOInterruptController::disableInterrupt(nub, source);
}

/*
 * Is the pin's client to be called now? If it has disabled the pin, mask it.
 * unregisterInterrupt takes the soft mark away before the handler, but masks
 * the pin first: a late interrupt of a masked pin is nobody's.
 */
bool
AnathemaAMDGPIO::pin_wanted(int pin)
{
	IOInterruptVector *vector = &vectors[pin];
	IOInterruptState s = IOSimpleLockLockDisableInterrupt(sc_lock);
	uint32_t reg = read4(pin * 4);
	if (reg == 0xffffffff) {	/* no answer: a missed edge stays noted */
		IOSimpleLockUnlockEnableInterrupt(sc_lock, s);
		return false;
	}
	bool open = sc_pin_cfg[pin] & AMDGPIO_CONF_INT_MASK;
	bool wanted = open && !vector->interruptDisabledSoft;

	if (wanted) {
		sc_missed[pin] = false;
		if (sc_flags[pin] & LR_GPIO_MODE)
			write_pin(pin, (reg & AMDGPIO_CONF_WAKE_STS) |
			    AMDGPIO_CONF_INT_STS);
	}
	if (open && !wanted) {
		vector->interruptDisabledHard = 1;
		if (sc_flags[pin] & LR_GPIO_MODE)
			sc_missed[pin] = true;
		sc_pin_cfg[pin] &= ~AMDGPIO_CONF_INT_MASK;
		write_pin(pin, (reg & AMDGPIO_CONF_WAKE_STS) |
		    AMDGPIO_CONF_INT_STS);
	}
	IOSimpleLockUnlockEnableInterrupt(sc_lock, s);
	return wanted;
}

void
AnathemaAMDGPIO::pin_call(int pin)
{
	IOInterruptVector *vector = &vectors[pin];

	vector->interruptActive = 1;
	__asm__ volatile("mfence" ::: "memory");
	if (pin_wanted(pin)) {
		vector->handler(vector->target, vector->refCon,
		    vector->nub, vector->source);
		/*
		 * IOInterruptEventSource disables a level interrupt until its
		 * work loop has run: it would come back at once if left
		 * unmasked.
		 */
		if (!(sc_flags[pin] & LR_GPIO_MODE))
			pin_wanted(pin);
	}
	vector->interruptActive = 0;
}

/* the edges enableInterrupt has sent for */
void
AnathemaAMDGPIO::amdgpio_missed()
{
	for (int pin = 0; pin < sc_npins; pin++)
		if (sc_missed[pin] && !vectors[pin].interruptDisabledSoft)
			pin_call(pin);
}

int
AnathemaAMDGPIO::amdgpio_pin_intr(int pin)
{
	IOInterruptVector *vector = &vectors[pin];
	uint32_t reg;
	int rc = 0;

	reg = read4(pin * 4);
	if (!(reg & AMDGPIO_CONF_INT_STS) || reg == 0xffffffff)
		return 0;

	sc_pin_count[pin]++;
	if (vector->interruptRegistered && sc_known[pin]) {
		if (!(sc_pin_cfg[pin] & AMDGPIO_CONF_INT_MASK)) {
			/*
			 * masked: enableInterrupt brings it back. If the pin
			 * says it is not, that write got lost.
			 */
			if (reg & AMDGPIO_CONF_INT_MASK)
				update4(pin, 0, 0);
			return 0;
		}
		pin_call(pin);

		/* Clear a level interrupt */
		update4(pin, 0, 0);
		rc = 1;
	} else if ((reg & (AMDGPIO_CONF_INT_MASK | AMDGPIO_CONF_INT_EN)) &&
	    sc_strange > 0) {
		/*
		 * Mask unhandled interrupt. The pin may belong to the firmware
		 * or another driver: only what it surely holds is written back.
		 */
		sc_strange--;
		if (!amdgpio_holds(&sc_regs, pin * 4, reg))
			return 0;
		IOInterruptState s = IOSimpleLockLockDisableInterrupt(sc_lock);
		if (!vector->interruptRegistered || !sc_known[pin])	/* nor since */
			write4(pin * 4, reg &
			    ~(AMDGPIO_CONF_INT_MASK | AMDGPIO_CONF_INT_EN));
		IOSimpleLockUnlockEnableInterrupt(sc_lock, s);
	}

	return rc;
}

IOInterruptAction
AnathemaAMDGPIO::getInterruptHandlerAddress(void)
{
	return OSMemberFunctionCast(IOInterruptAction, this,
	    &AnathemaAMDGPIO::handleInterrupt);
}

/* amdgpio_intr, at interrupt level: the controller's line is shared */
IOReturn
AnathemaAMDGPIO::handleInterrupt(void *, IOService *, int)
{
	sc_count++;
	sc_strange = 4;			/* the others at the next one */
	amdgpio_intr(&sc_regs, sc_eoi, sc_npins, pin_intr_cb, this);
	amdgpio_missed();
	return kIOReturnSuccess;
}

/* "AnathemaAMDGPIO state": what a report needs when a touchpad stays dead */
void
AnathemaAMDGPIO::report()
{
	char s[400];
	size_t n;

	n = snprintf(s, sizeof(s), "%s, %u interrupts",
	    sc_established ? "in use" : "no client, left alone",
	    (unsigned)sc_count);
	for (int pin = 0; sc_base && vectors && pin < sc_npins && n < sizeof(s) - 80; pin++) {
		if (pin == AMDGPIO_NO_PIN ||
		    (!vectors[pin].interruptRegistered && !sc_pin_count[pin]))
			continue;
		n += snprintf(s + n, sizeof(s) - n,
		    "; pin %d%s: %u interrupts, register 0x%08x", pin,
		    vectors[pin].interruptRegistered ? "" : " (no client)",
		    (unsigned)sc_pin_count[pin],
		    sc_asleep ? 0 : (unsigned)read4(pin * 4));
	}
	setProperty("AnathemaAMDGPIO state", s);
}
