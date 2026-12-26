/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2021 Alexander Motin <mav@FreeBSD.org>
 * Copyright 2019 Cisco Systems, Inc.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */
/* What the driver knows about the chip, from FreeBSD's sys/dev/vmd/vmd.c (their device table and register use). */
#pragma once
#include <stdint.h>
enum { kVMDBusRestrict = 1, kVMDVectorOffset = 2 };
static const struct { uint16_t device; uint8_t flags; } kVMDDevices[] = {
	{ 0x201d, 0 }, { 0x28c0, kVMDBusRestrict },
	{ 0x467f, kVMDBusRestrict | kVMDVectorOffset }, { 0x4c3d, kVMDBusRestrict | kVMDVectorOffset },
	{ 0x7d0b, kVMDBusRestrict | kVMDVectorOffset }, { 0x9a0b, kVMDBusRestrict | kVMDVectorOffset },
	{ 0xa77f, kVMDBusRestrict | kVMDVectorOffset }, { 0xad0b, kVMDBusRestrict | kVMDVectorOffset },
};
enum { kVMDCap = 0x40, kVMDCapRestrict = 1, kVMDConfig = 0x44, kVMDConfigBypassMSI = 2, kVMDOwnTable = 0x2000 };

static inline int vmdFlags(uint16_t device) {
	for (unsigned i = 0; i < sizeof kVMDDevices / sizeof *kVMDDevices; i++) if (kVMDDevices[i].device == device) return kVMDDevices[i].flags;
	return -1;
}
/* First bus number behind the VMD, or -1 if the chip says something nobody knows. */
static inline int vmdFirstBus(int flags, uint16_t cap, uint16_t config) {
	if (!(flags & kVMDBusRestrict) || !(cap & kVMDCapRestrict)) return 0;
	static const int16_t start[4] = { 0, 128, 224, -1 };
	return start[(config >> 8) & 3];
}
/* Last bus the config window has room for (1 MB each); -1 if there's none. */
static inline int vmdLastBus(int first, uint64_t window) {
	uint64_t n = window >> 20;
	if (first < 0 || !n) return -1;
	return first + n > 256 ? 255 : (int)(first + n - 1);
}
/* Place of a register in the config window, or ~0 if it's outside. */
static inline uint64_t vmdConfigAt(int first, int last, unsigned bus, unsigned dev, unsigned fn, unsigned reg) {
	if ((int)bus < first || (int)bus > last) return ~0ULL;
	return ((uint64_t)(bus - first) << 20) + (dev << 15) + (fn << 12) + reg;
}
/* A device's message carries the number of our vector in address bits 12-19; the data isn't looked at. */
static inline uint32_t vmdMessage(unsigned vector) { return 0xfee00000u | vector << 12; }
/* The vector (first..count-1) with the fewest users; route[] holds each child vector's choice, 0xff = free. */
static inline unsigned vmdPick(const uint8_t *route, unsigned n, unsigned first, unsigned count) {
	unsigned best = first, least = ~0u;
	for (unsigned k = first; k < count; k++) {
		unsigned users = 0;
		for (unsigned i = 0; i < n; i++) users += route[i] == k;
		if (users < least) { least = users; best = k; }
	}
	return best;
}
/* A 16-bit register that isn't all ones: the first value read twice in a row, or -1 when 16 reads give none (chip gone, or nonsense). */
template <class Read> static inline int vmdSteady(Read read) {
	uint16_t was = read();
	for (int i = 0; i < 15; i++) {
		const uint16_t now = read();
		if (now == was && now != 0xffff) return now;
		was = now;
	}
	return -1;
}
