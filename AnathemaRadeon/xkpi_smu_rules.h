/* SPDX-License-Identifier: MIT */
/* The only messages that may reach the power controller (SMU), each with the reason why the start needs it. Everything else,
 * above all what sets clocks, limits, voltages, fans, power tables or gives power hints, is answered "done" without being sent
 * (xkpi_trace.c, amdgpu_device_wreg). Numbers: rv_ppsmc.h (SMU 10) and smu_v12_0_ppsmc.h (SMU 12), which agree on all of these but
 * the last. A chip without a list (the 860M and 880M so far) is not filtered: whoever has one writes its list.
 * Plain C without kernel headers: tests/smu_rules.c runs it on the host. */
#ifndef XKPI_SMU_RULES_H
#define XKPI_SMU_RULES_H

struct xkpi_smu_rule {
	unsigned short msg;	/* 0 ends the list */
	const char *why;
};

#define XKPI_SMU_COMMON \
	{ 0x01, "TestMessage: is the controller there" }, \
	{ 0x02, "GetSmuVersion: checked at start, and picks Raven's RLC firmware" }, \
	{ 0x03, "GetDriverIfVersion: the layout of the table below" }, \
	{ 0x06, "PowerUpGfx: graphics has to have power before its registers are touched" }, \
	{ 0x08, "DisableGfxOff: it must not lose power while we use it" }, \
	{ 0x0e, "PowerUpSdma: the copy engine is without power after the BIOS" }, \
	{ 0x1a, "SetDriverDramAddrHigh: where the controller puts what it is asked for" }, \
	{ 0x1b, "SetDriverDramAddrLow: the same" }, \
	{ 0x1c, "TransferTableSmu2Dram: it hands out its clock list and readings; nothing goes in" }, \
	{ 0x2a, "GetGfxclkFrequency: reads" }, \
	{ 0x2b, "GetFclkFrequency: reads" }, \
	{ 0x2c, "GetMinGfxclkFrequency: reads" }, \
	{ 0x2d, "GetMaxGfxclkFrequency: reads" }

static const struct xkpi_smu_rule xkpi_smu12_rules[] = { XKPI_SMU_COMMON, { 0, 0 } };
/* 0x3d is PowerGateAtHub on SMU 12 */
static const struct xkpi_smu_rule xkpi_smu10_rules[] = { XKPI_SMU_COMMON, { 0x3d, "GetGfxBusy: reads" }, { 0, 0 } };

static inline int
xkpi_smu_allowed(const struct xkpi_smu_rule *r, unsigned int msg)
{
	if (r == 0)
		return (1);
	for (; r->msg != 0; r++)
		if (r->msg == msg)
			return (1);
	return (0);
}

/* The mailbox as amdgpu uses it on both: response := 0, argument, message, then wait for a response other than 0. A message that
 * is held back leaves the response register alone and is answered 1 (done) from here until the next exchange begins. */
struct xkpi_smu_box {
	unsigned int msg_reg, resp_reg;	/* 0: not known yet */
	int held;
	unsigned long long logged[4];	/* one line for each message number */
};

/* before a register write; 0: do not write. *first: this message is held back for the first time */
static inline int
xkpi_smu_write(struct xkpi_smu_box *b, const struct xkpi_smu_rule *r, unsigned int reg, unsigned int v, int *first)
{
	unsigned int n = v & 0xff;

	*first = 0;
	if (b->msg_reg == 0)
		return (1);
	if (reg == b->resp_reg)
		b->held = 0;
	if (reg != b->msg_reg || xkpi_smu_allowed(r, v))
		return (1);
	b->held = 1;
	*first = !(b->logged[n / 64] >> n % 64 & 1);
	b->logged[n / 64] |= 1ull << n % 64;
	return (0);
}

/* before a register read; 1: *v is the answer */
static inline int
xkpi_smu_read(const struct xkpi_smu_box *b, unsigned int reg, unsigned int *v)
{
	if (b->msg_reg == 0 || !b->held || reg != b->resp_reg)
		return (0);
	*v = 1;
	return (1);
}
#endif
