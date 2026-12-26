// SPDX-License-Identifier: MIT
// Watches the Intel cards' own settings memory (EEPROM or flash): how often the driver reads it, and whether it ever tells the card to write or erase it.
// Nothing brings those settings back, so such a command is counted and not carried out. Included by harness.cpp.
static unsigned nvmReads, nvmWrites, nvmAt; static unsigned nvmBadOf100; static uint32_t nvmOdd; static uint16_t nvmId;
static struct { bool sk, cs, started; unsigned n; uint32_t bits; bool open; } wire3;   // Microwire: the EEPROM's own view of clock, select and data
static void nvmBad(const char *what, uint64_t v) { if (!nvmWrites++ || getenv("NVM")) check(false, "the card is told to %s its settings memory (%llx)", what, (unsigned long long)v); }
static bool nvmWired() { return nvmId >= 0x1000 && nvmId <= 0x1028; }
static bool nvmPch() { return nvmId == 0x156f || nvmId == 0x15b7 || nvmId == 0x15bb || !strcmp(chip->name, "i219"); }
static bool nvmLpt() { return nvmId == 0x153a; }
// the registers whose wrong answer could matter: control and status of the memory's interface
static bool nvmReg(unsigned b, uint32_t off) {
	if (nvmPch()) return b == regs && off >= 0xe000 && off < 0xe020;
	if (nvmLpt()) return b != regs || off == 0x10;
	return b == regs && (off == 0x10 || off == 0x14 || off == 0x12010 || off == 0x12014 || off == 0x10010 || off == 0x10014);
}
static void nvmWire(uint32_t v) {
	bool sk = v & 1, cs = v & 2, di = v & 4;
	if (!cs) { wire3.started = false; wire3.n = wire3.bits = 0; }
	else if (sk && !wire3.sk) {
		if (!wire3.started) wire3.started = di;
		else {
			wire3.bits = wire3.bits << 1 | di; unsigned a = wire3.n < 40 ? ++wire3.n : 40;
			if (a == 2 && wire3.bits == 2) nvmReads++;
			if (a == 8 && wire3.bits >> 6 != 2) { uint32_t op = wire3.bits >> 6, sub = wire3.bits >> 4 & 3; if (!op && sub == 3) { wire3.open = true; nvmBad("allow writing", wire3.bits); } else if (!op && !sub) wire3.open = false; else nvmBad(wire3.open ? "write or erase (and allowed it before)" : "write or erase (not allowed before)", wire3.bits); }
		}
	}
	wire3.sk = sk; wire3.cs = cs;
}
static bool nvmWrite(unsigned b, uint32_t off, int size, uint64_t v) {   // true: not to be carried out
	if (nvmPch()) {
		if (b != regs || off > 0xe006 || off + size <= 0xe006) return false;
		uint32_t c = (uint32_t)(v >> (8 * (0xe006 - off))); if (!(c & 1)) return false;
		if (c >> 1 & (nvmPch() ? 15 : 3)) { nvmBad("write or erase", v); return true; } nvmReads++; return false;
	}
	if (nvmLpt()) {
		if (b == regs || off > 6 || off + size <= 6) return false;
		uint32_t c = (uint32_t)(v >> (8 * (6 - off))); if (!(c & 1)) return false;
		if (c >> 1 & 3) { nvmBad("write or erase", v); return true; } nvmReads++; return false;
	}
	if (b != regs) return false;
	if (nvmWired()) { if (off == 0x10) nvmWire((uint32_t)v); return false; }
	if (chip->vendor != 0x8086) return false;
	bool ix = !strcmp(chip->name, "ix"), old = nvmId == 0x10d3;
	if (off == (ix ? 0x10014u : 0x14u) || off == 0x12014) nvmReads++;
	if ((off == (ix ? 0x10018u : 0x102cu) || off == 0x12018) && !(ix && off == 0x12018)) { nvmBad("write", v); return true; }
	if ((off == 0x10 && !ix || off == 0x12010 || ix && off == 0x10010) && (v & (old ? 1u << 19 : 1u << 23))) { nvmBad("copy its shadow memory into", v); return true; }
	return false;
}
