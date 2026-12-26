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
 * The register-level part of OpenBSD's amdgpio(4), without kernel
 * dependencies so test.cpp can run it against fake registers. The IOKit side
 * is in amdgpio.cpp.
 */
#pragma once
#include <stdint.h>

#define AMDGPIO_CONF_LEVEL		0x00000100
#define AMDGPIO_CONF_ACTLO		0x00000200
#define AMDGPIO_CONF_ACTBOTH		0x00000400
#define AMDGPIO_CONF_MASK		0x00000600
#define AMDGPIO_CONF_INT_EN		0x00000800
#define AMDGPIO_CONF_INT_MASK		0x00001000
#define AMDGPIO_CONF_RXSTATE		0x00010000
#define AMDGPIO_CONF_TXSTATE		0x00400000
#define AMDGPIO_CONF_TXSTATE_EN		0x00800000
#define AMDGPIO_CONF_INT_STS		0x10000000
/* cleared by writing a one; the name is AMD's (Processor Programming Reference) */
#define AMDGPIO_CONF_WAKE_STS		0x20000000
/* what the pin tells, the rest is how it is set up */
#define AMDGPIO_CONF_STATUS		(AMDGPIO_CONF_RXSTATE | \
    AMDGPIO_CONF_INT_STS | AMDGPIO_CONF_WAKE_STS)
#define AMDGPIO_IRQ_MASTER_EOI		0x20000000
#define AMDGPIO_IRQ_BITS		46
#define AMDGPIO_IRQ_PINS		4

#define AMDGPIO_IRQ_MASTER		0xfc
#define AMDGPIO_IRQ_STS			0x2f8

/* the master register sits where pin 63's would */
#define AMDGPIO_NO_PIN			63

/* the interrupt flags of an ACPI GpioInt descriptor (OpenBSD's dsdt.h) */
#define LR_GPIO_POLARITY	(3L << 1)
#define  LR_GPIO_ACTHI		(0L << 1)
#define  LR_GPIO_ACTLO		(1L << 1)
#define  LR_GPIO_ACTBOTH	(2L << 1)
#define LR_GPIO_MODE		(1L << 0)
#define  LR_GPIO_LEVEL		(0L << 0)
#define  LR_GPIO_EDGE		(1L << 0)

struct amdgpio_regs {
	uint32_t (*read)(void *, uint32_t);
	void (*write)(void *, uint32_t, uint32_t);
	void *ctx;
};

static inline uint32_t
amdgpio_read(const struct amdgpio_regs *r, uint32_t off)
{
	return r->read(r->ctx, off);
}

static inline void
amdgpio_write(const struct amdgpio_regs *r, uint32_t off, uint32_t v)
{
	r->write(r->ctx, off, v);
}

/*
 * amdgpio_intr_establish's register change: the trigger from the GpioInt
 * flags. Unlike OpenBSD this leaves the interrupt off: IOKit registers a
 * handler disabled and enables it later (amdgpio_intr_enable).
 */
static inline uint32_t
amdgpio_intr_conf(uint32_t reg, uint32_t flags)
{
	reg &= ~(AMDGPIO_CONF_MASK | AMDGPIO_CONF_LEVEL |
	    AMDGPIO_CONF_TXSTATE_EN | AMDGPIO_CONF_INT_MASK |
	    AMDGPIO_CONF_INT_EN);
	if ((flags & LR_GPIO_MODE) == 0)
		reg |= AMDGPIO_CONF_LEVEL;
	if ((flags & LR_GPIO_POLARITY) == LR_GPIO_ACTLO)
		reg |= AMDGPIO_CONF_ACTLO;
	if ((flags & LR_GPIO_POLARITY) == LR_GPIO_ACTBOTH)
		reg |= AMDGPIO_CONF_ACTBOTH;
	return reg;
}

/*
 * A read can give a wrong value, also several times in a row. A setting is
 * taken for true, and may be written back, only after this many equal reads.
 */
#ifndef AMDGPIO_SAME
#define AMDGPIO_SAME	24
#endif
#define AMDGPIO_READS	256		/* and this many at most */

/*
 * The bits of a register outside `ignore`, once they hold still. Returns 0 if
 * they don't, or if nothing but ones comes: the chip does not answer.
 */
static inline int
amdgpio_settled(const struct amdgpio_regs *r, uint32_t off, uint32_t ignore,
    uint32_t *settings)
{
	uint32_t last = amdgpio_read(r, off), v;
	int i, same = 1;

	for (i = 1; i < AMDGPIO_READS && same < AMDGPIO_SAME; i++) {
		v = amdgpio_read(r, off);
		if (((v ^ last) & ~ignore) == 0 &&
		    (v == 0xffffffff) == (last == 0xffffffff))
			same++;
		else
			same = 1;
		last = v;
	}
	if (same < AMDGPIO_SAME || last == 0xffffffff)
		return 0;
	*settings = last & ~ignore;
	return 1;
}

/*
 * Is v really what the register holds? Ends at the first read that says no,
 * so it may be asked at interrupt level.
 */
static inline int
amdgpio_holds(const struct amdgpio_regs *r, uint32_t off, uint32_t v)
{
	int i;

	for (i = 1; i < AMDGPIO_SAME; i++)
		if ((amdgpio_read(r, off) ^ v) & ~AMDGPIO_CONF_RXSTATE)
			return 0;
	return 1;
}

/*
 * Signal end of interrupt. The controller sends no other interrupt, of any
 * pin, before it has seen one; one too many only makes it look at its pins
 * again. eoi is the master register's settings with AMDGPIO_IRQ_MASTER_EOI,
 * 0 as long as they are not known: no pin of ours is open then.
 */
static inline void
amdgpio_eoi(const struct amdgpio_regs *r, uint32_t eoi)
{
	if (eoi)
		amdgpio_write(r, AMDGPIO_IRQ_MASTER, eoi);
}

/*
 * amdgpio_intr: one status bit for every four pins; pin_intr is called for
 * each pin of a group that has its bit, then the end of interrupt is
 * signalled. Returns whether pin_intr took any.
 */
static inline int
amdgpio_intr(const struct amdgpio_regs *r, uint32_t eoi, int npins,
    int (*pin_intr)(void *, int), void *arg)
{
	uint64_t status;
	int rc = 0, pin = 0;
	int i, j;

	status = amdgpio_read(r, AMDGPIO_IRQ_STS + 4);
	status <<= 32;
	status |= amdgpio_read(r, AMDGPIO_IRQ_STS);

	/* One status bit for every four pins */
	for (i = 0; i < AMDGPIO_IRQ_BITS; i++, pin += 4) {
		if (status & (1ULL << i)) {
			for (j = 0; j < AMDGPIO_IRQ_PINS; j++) {
				if (pin + j >= npins || pin + j == AMDGPIO_NO_PIN)
					continue;
				if (pin_intr(arg, pin + j))
					rc = 1;
			}
		}
	}

	amdgpio_eoi(r, eoi);

	return rc;
}
