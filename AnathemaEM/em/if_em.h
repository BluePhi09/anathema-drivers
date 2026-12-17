/**************************************************************************

Copyright (c) 2001-2003, Intel Corporation
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

 1. Redistributions of source code must retain the above copyright notice,
    this list of conditions and the following disclaimer.

 2. Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.

 3. Neither the name of the Intel Corporation nor the names of its
    contributors may be used to endorse or promote products derived from
    this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.

***************************************************************************/

/* $FreeBSD: if_em.h,v 1.26 2004/09/01 23:22:41 pdeuskar Exp $ */
/* $OpenBSD: if_em.h,v 1.84 2026/03/04 14:15:36 bluhm Exp $ */

/*
 * AnathemaEM: OpenBSD's if_em.h cut down to what the shared code (if_em_hw.c)
 * and AnathemaEM.cpp take from it, plus what both take from the OpenBSD
 * kernel, in macOS kernel terms. OpenBSD's softc, queue, ring and DMA
 * structures are not here: AnathemaEM.cpp has them in IOKit form, and
 * struct em_softc / struct em_queue below keep only the members the shared
 * code reads (hw, num_queues, queues, me). The parts kept from OpenBSD's
 * file are marked "OpenBSD:".
 */

#ifndef _EM_H_DEFINED_
#define _EM_H_DEFINED_

#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#include <sys/systm.h>
#include <libkern/libkern.h>
#include <IOKit/IOLib.h>

/* ---- the OpenBSD kernel, in macOS terms */

/*
 * bus_space: with tag 0 (memory) a handle is the kernel virtual address of the mapped BAR; with tag EM_BUS_IO (I/O
 * space, the 82540's family, whose global reset em_reset_hw issues through the I/O BAR) it is the BAR's first port
 */
typedef int		bus_space_tag_t;
typedef uintptr_t	bus_space_handle_t;
typedef uint64_t	bus_size_t;
typedef uint64_t	bus_addr_t;

#define EM_BUS_IO	1

static inline uint32_t
em_bus_read_4(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o)
{
	uint32_t v;

	if (t != EM_BUS_IO)
		return *(volatile uint32_t *)(h + o);
	__asm__ volatile("inl %w1, %0" : "=a"(v) : "Nd"((uint16_t)(h + o)));
	return v;
}

static inline void
em_bus_write_4(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o, uint32_t v)
{
	if (t != EM_BUS_IO)
		*(volatile uint32_t *)(h + o) = v;
	else
		__asm__ volatile("outl %0, %w1" : : "a"(v), "Nd"((uint16_t)(h + o)));
}

#define bus_space_read_4(t, h, o)	em_bus_read_4((t), (h), (o))
#define bus_space_read_2(t, h, o)	(*(volatile uint16_t *)((h) + (o)))
#define bus_space_write_4(t, h, o, v)	em_bus_write_4((t), (h), (o), (uint32_t)(v))
#define bus_space_write_2(t, h, o, v)	(*(volatile uint16_t *)((h) + (o)) = (uint16_t)(v))
#define bus_space_write_1(t, h, o, v)	(*(volatile uint8_t *)((h) + (o)) = (uint8_t)(v))

/*
 * busy waits in microseconds, as OpenBSD's DELAY() and delay(); if_em_osdep.h
 * builds usec_delay and msec_delay on DELAY (macOS's own DELAY is replaced)
 */
#undef DELAY
#define DELAY(us)		IODelay(us)
#define delay(us)		IODelay(us)

/* OpenBSD checks these only in DIAGNOSTIC kernels */
#undef KASSERT
#define KASSERT(e)		((void)0)

#define ETHER_ADDR_LEN		6
#define ETHER_CRC_LEN		4
#define ETHER_MIN_LEN		64
#define ETHER_MAX_LEN		1518
#define ETHERTYPE_VLAN		0x8100

/*
 * The RTL8211 PHY registers the shared code uses for the EP80579 (not a part
 * AnathemaEM matches), as OpenBSD's dev/mii/rgephyreg.h numbers them; that
 * header itself is not carried here.
 */
#define RGEPHY_CR		0x10	/* PHY specific control */
#define RGEPHY_CR_ASSERT_CRS	0x0800
#define RGEPHY_CR_MDI_MASK	0x0060
#define RGEPHY_SR		0x11	/* PHY specific status */
#define RGEPHY_LC		0x18	/* LED control */
#define RGEPHY_LC_RX		0x0002
#define RGEPHY_LC_DUPLEX	0x0004
#define RGEPHY_LC_LINK		0x0008
#define RGEPHY_LC_P2		0x1A	/* LED control, page 2 */
#define RGEPHY_LC_PULSE_42MS	0x2000
#define RGEPHY_PS		0x1F	/* page select */
#define RGEPHY_PS_PAGE_2	0x0002

/* ---- OpenBSD: if_em.h */

#define FALSE			0
#define TRUE			1

#define DO_AUTO_NEG			1
#define WAIT_FOR_AUTO_NEG_DEFAULT	0

#define AUTONEG_ADV_DEFAULT	(ADVERTISE_10_HALF | ADVERTISE_10_FULL | \
				 ADVERTISE_100_HALF | ADVERTISE_100_FULL | \
				 ADVERTISE_1000_FULL)

#define EM_ROUNDUP(size, unit) (((size) + (unit) - 1) & ~((unit) - 1))

#define MAX_NUM_MULTICAST_ADDRESSES	128

#define EM_TIDV				64
#define EM_TADV				64
#define EM_RDTR				0
#define EM_RADV				64

#define EM_TX_TIMEOUT			5	/* set to 5 seconds */

#define EM_FLASH			0x0014 /* Flash memory on ICH8 */

#define PCICFG_DESC_RING_STATUS		0xe4
#define FLUSH_DESC_REQUIRED		0x100

#define MAX_INTS_PER_SEC	8000
#define DEFAULT_ITR		1000000000/(MAX_INTS_PER_SEC * 256)

#define EM_RXBUFFER_2048	2048
#define EM_RXBUFFER_8192	8192

#define SPEED_MODE_BIT (1<<21)		/* On PCI-E MACs only */

#define FOREACH_QUEUE(_sc, _que)				\
	for ((_que) = (_sc)->queues;				\
	     (_que) < ((_sc)->queues + (_sc)->num_queues);	\
	     (_que)++)

#include "if_em_hw.h"

/* AnathemaEM: the members of OpenBSD's em_queue and em_softc the shared code uses */
struct em_queue {
	uint32_t		 me;	/* queue index, also msix vector */
};

struct em_softc {
	struct em_hw		 hw;
	u_int			 num_queues;
	struct em_queue		*queues;
};

#endif /* _EM_H_DEFINED_ */
