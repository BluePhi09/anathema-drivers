// A virtio GPU over a system sleep (S3). A sleeping machine's bus is reset, and with it, normally, the device: every 3D
// context is gone, and with them the textures and shaders of every open program. A device whose power register says
// No_Soft_Reset (PCI Power Management 1.2, 3.2.4: "no additional operating system intervention is required to
// preserve Device Context" from D3hot back to D0) can be put to rest with its state instead. QEMU offers that as the
// device property x-pcie-pm-no-soft-reset=on, behind a pcie-root-port.
// Here is what decides whether the state can be trusted, without IOKit, so that park_test.cpp can play the device.
// The queues are not the only way to the device: programs write their command rings straight into its mapped memory and
// don't stop for a sleep. In D3hot, and until the bus is on again after the wake, that memory isn't there: such a write
// is lost without a word, the ring's next tail goes past bytes that never came, and the host gives the ring up as
// broken. So the programs' mappings are held (who touches one waits) from before D3hot until the device is back.
// IO: cfg8, cfg16, setCfg16 (configuration space); status, setStatus, queueOn, queueAt (common configuration); ms (wait);
//     programs (false: hold the programs' mappings of device memory, true: let them go on)
#pragma once
#include <stdint.h>

enum { PARK_ACK = 1, PARK_DRIVER = 2, PARK_DRIVER_OK = 4, PARK_FEATURES_OK = 8, PARK_NEEDS_RESET = 0x40, PARK_FAILED = 0x80 };
enum { PARK_D3HOT = 3, PARK_NO_SOFT_RESET = 8, PARK_PME_STATUS = 0x8000 };

// the power register's place in configuration space, 0 when the device doesn't promise to keep its state
template <class IO> uint8_t parkOffered(IO &io)
{
	uint8_t p = io.cfg8(0x34) & 0xfc;
	for (int guard = 0; p && guard < 48; guard++) {
		if (io.cfg8(p) == 0x01) return p <= 0xf8 && (io.cfg16(p + 4) & PARK_NO_SOFT_RESET) ? (uint8_t)(p + 4) : 0;
		p = io.cfg8(p + 1) & 0xfc;
	}
	return 0;
}

// PME_Status is cleared by writing 1: never by accident
template <class IO> void parkPower(IO &io, uint8_t pmcsr, uint16_t state)
{
	io.setCfg16(pmcsr, (uint16_t)((io.cfg16(pmcsr) & ~(3 | PARK_PME_STATUS)) | state));
}

// to D3hot; nothing may be on the queues any more. False: the device stays in D0, and its state counts as lost
template <class IO> bool parkDown(IO &io, uint8_t pmcsr)
{
	if (!pmcsr) return false;
	io.programs(false);
	parkPower(io, pmcsr, PARK_D3HOT);
	if ((io.cfg16(pmcsr) & 3) == PARK_D3HOT) return true;
	parkPower(io, pmcsr, 0);
	io.programs(true);
	return false;
}

// Back to D0. Whether the state is still there is read from the device, not believed: one that was reset has status 0 and
// queues that are off. DRIVER_OK may be missing (turning bus mastering off takes it on some hosts) and is set again.
// False: the programs are still held, until the caller has set the device up again.
template <class IO> bool parkUp(IO &io, uint8_t pmcsr, const uint64_t *queues, int n)
{
	parkPower(io, pmcsr, 0);
	io.ms(10);                                               // the PCI specification's time from D3hot to D0
	if (io.cfg16(pmcsr) & 3) return false;
	io.busOn();
	uint8_t s = io.status(), want = PARK_ACK | PARK_DRIVER | PARK_FEATURES_OK;
	if ((s & want) != want || (s & (PARK_NEEDS_RESET | PARK_FAILED))) return false;
	for (int q = 0; q < n; q++)
		if (queues[q] && (!io.queueOn(q) || io.queueAt(q) != queues[q])) return false;
	if (!(s & PARK_DRIVER_OK)) io.setStatus(want | PARK_DRIVER_OK);
	if ((io.status() & (PARK_DRIVER_OK | PARK_NEEDS_RESET)) != PARK_DRIVER_OK) return false;
	io.programs(true);
	return true;
}
