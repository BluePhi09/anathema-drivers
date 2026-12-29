// The backlight PWM in Intel's PCH, for a laptop's own panel where the firmware's ACPI tables offer no brightness.
// Registers: Intel's manuals for Haswell (vol 2c, SBLC_PWM_CTL1/2, BLC_PWM_CTL/DATA) and Skylake/Kaby Lake (vol 2c and vol 12,
// "Backlight"). Everything here is arithmetic and register order; test: panel_pwm_test.cpp.
//
// The rules: the firmware's frequency stays, only the duty changes. A lit panel never gets less than 1/20 of the period.
// A register that reads all ones is a chip that is gone: nothing is written. After a loss of power the registers read 0:
// then all of them are put back as the firmware had them. Period and duty share a register, so no write is ever half done.
#pragma once
#include <stdint.h>

struct PanelIO {
	void *c;
	uint32_t (*rd)(void *c, uint32_t reg);
	void (*wr)(void *c, uint32_t reg, uint32_t value);
};

struct PanelPWM {
	enum : uint32_t { CPU_CTL = 0x48250, CPU_DATA = 0x48254, PP_STATUS = 0xC7200, CTL1 = 0xC8250, CTL2 = 0xC8254,
	                  ON = 1u << 31, OVERRIDE = 1u << 30, POLARITY = 1u << 29, GONE = ~0u, LEVELS = 100 };
	PanelIO io;
	bool haswell;
	uint32_t ctl1, cpuCtl, cpuData;      // as the firmware left them
	uint32_t period, firmware;           // the firmware's period and duty
	uint32_t wrote;                      // the duty last written, GONE: none yet
	uint32_t level;                      // 0..LEVELS, what the panel is to show while lit

	// Which PCH it is, by its LPC bridge (00:1f.0; the ids are OpenBSD's pcidevs). The processor's name doesn't tell: an 8th
	// generation laptop may have the 200 series (9d4e, known) or the 300 series (9d84, a303 and up). No public manual
	// describes the 300 series' backlight registers, and later chips lay them out differently: those get no slider.
	static bool known(bool haswell, uint32_t id)
	{
		if ((id & 0xffff) != 0x8086) return false;
		const uint32_t family = id >> 16 & 0xffe0;
		if (haswell) return family == 0x8c40 || family == 0x9c40;                 // 8 series
		return family == 0xa140 || family == 0x9d40 || family == 0xa2c0;          // 100 and 200 series
	}

	// Slider steps are even for the eye when the light goes with their square.
	static uint32_t duty(uint32_t level, uint32_t period)
	{
		if (level > LEVELS) level = LEVELS;
		const uint32_t least = (period + 19) / 20;
		return least + (uint32_t)((uint64_t)(period - least) * level * level / (LEVELS * LEVELS));
	}
	static uint32_t levelOf(uint32_t d, uint32_t period)
	{
		uint32_t l = 0;
		while (l < LEVELS && duty(l, period) < d) l++;
		return l;
	}

	// The CPU's register counts on Haswell until the override bit is set
	bool byCPU(uint32_t c1) const { return haswell && !(c1 & OVERRIDE); }

	// nullptr: this PWM lights the panel, and its state is noted. Else why it is left alone. Writes nothing.
	const char *take(const PanelIO &with, bool isHaswell, uint32_t pch)
	{
		io = with;
		haswell = isHaswell;
		wrote = GONE;
		if (!known(haswell, pch)) return "no public description of this chipset's backlight registers";
		const uint32_t pp = io.rd(io.c, PP_STATUS);
		ctl1 = io.rd(io.c, CTL1);
		const uint32_t c2 = io.rd(io.c, CTL2);
		if (pp == GONE || ctl1 == GONE || c2 == GONE) return "the registers don't answer";
		if (!(pp & ON)) return "the panel has no power";
		if (!(ctl1 & ON)) return "the firmware doesn't use this PWM";
		ctl1 &= haswell ? ON | OVERRIDE | POLARITY : ON | POLARITY;             // the rest must be written as 0
		period = c2 >> 16;
		if (!period) return "the PWM has no frequency";
		firmware = c2 & 0xffff;
		cpuCtl = cpuData = 0;
		if (byCPU(ctl1)) {
			cpuCtl = io.rd(io.c, CPU_CTL);
			cpuData = io.rd(io.c, CPU_DATA);
			if (cpuCtl == GONE || cpuData == GONE) return "the registers don't answer";
			if (!(cpuCtl & ON)) return "the firmware doesn't use this PWM";
			firmware = cpuData & 0xffff;
		}
		if (!firmware) return "the panel is lit without this PWM";
		level = levelOf(firmware, period);
		return nullptr;
	}

	// The duty now, and whether somebody else has set it since our last write. False: the chip doesn't say.
	bool look(uint32_t *now, bool *others)
	{
		const uint32_t c1 = io.rd(io.c, CTL1), c2 = io.rd(io.c, CTL2);
		if (c1 == GONE || c2 == GONE || !(c2 >> 16) || !(c1 & ON)) return false;
		uint32_t d = c2;
		if (byCPU(c1) && (d = io.rd(io.c, CPU_DATA)) == GONE) return false;
		d &= 0xffff;
		*others = d != wrote;
		*now = levelOf(d > c2 >> 16 ? c2 >> 16 : d, c2 >> 16);
		return true;
	}

	// Frequency and duty first, then the enable bit, as the manual orders it. False: the chip is gone.
	bool write(uint32_t want, bool exact)
	{
		uint32_t c1 = io.rd(io.c, CTL1);
		const uint32_t c2 = io.rd(io.c, CTL2);
		if (c1 == GONE || c2 == GONE) return false;
		uint32_t p = c2 >> 16;
		const bool lost = !p;
		if (lost) p = period;
		if (!exact && want) want = duty(level, p);                               // the firmware may have changed the frequency
		if (want > p) want = p;
		const bool enable = lost || !(c1 & ON);
		if (enable) c1 = ctl1;
		if (byCPU(c1)) {
			const uint32_t cc = io.rd(io.c, CPU_CTL), data = io.rd(io.c, CPU_DATA);
			if (cc == GONE || data == GONE) return false;
			if (lost) io.wr(io.c, CTL2, p << 16 | (firmware > p ? p : firmware));
			io.wr(io.c, CPU_DATA, ((lost ? cpuData : data) & 0xffff0000) | want);   // only whole words are allowed here
			if (!(cc & ON)) io.wr(io.c, CPU_CTL, cpuCtl);
		} else {
			io.wr(io.c, CTL2, p << 16 | want);
		}
		if (enable) io.wr(io.c, CTL1, c1);
		wrote = want;
		return true;
	}

	// 0 is written only for a display that is off
	bool show(bool lit) { return write(lit, false); }
	// as we found it
	bool giveBack() { return wrote == GONE || write(firmware, true); }
};
