// Intel RST metadata: what a member drive says about its array, and where a byte of the array lies.
// Layout, field names, checksum and the place of a block in a stripe are taken over from FreeBSD's graid(8), sys/geom/raid/md_intel.c,
// tr_raid0.c and tr_raid1.c (freebsd-src cf678cafceedbc4029c506edec5c6f793ea26655). Changed for Anathema: read only; every number from the
// drive is checked before it is used; only whole, healthy mirrors of two and stripes, everything else is refused.
// No kernel calls in here: the kext and the host test (tests/) use the same file.
//
// SPDX-License-Identifier: BSD-2-Clause
//
// Copyright (c) 2010 Alexander Motin <mav@FreeBSD.org>
// Copyright (c) 2000 - 2008 Søren Schmidt <sos@FreeBSD.org>
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions
// are met:
// 1. Redistributions of source code must retain the above copyright
//    notice, this list of conditions and the following disclaimer.
// 2. Redistributions in binary form must reproduce the above copyright
//    notice, this list of conditions and the following disclaimer in the
//    documentation and/or other materials provided with the distribution.
//
// THIS SOFTWARE IS PROVIDED BY THE AUTHORS AND CONTRIBUTORS ``AS IS'' AND
// ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHORS OR CONTRIBUTORS BE LIABLE
// FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
// DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
// OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
// HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
// LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
// OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
// SUCH DAMAGE.

#pragma once
#include <stdint.h>
#include <string.h>

namespace imsm {

enum { SECTOR = 512, META_MAX = 16 * 1024, MAX_DISKS = 8, MAX_VOLUMES = 2, SERIAL = 16,
       CONF = 216, DISK = 48, VOL = 112, MAP = 48 };        // bytes of the fixed parts
enum { ST_LAST_SHUTDOWN_DIRTY = 0x10, ST_CURRENTLY_HIDDEN = 0x40, ST_MAP_STATE_UNINIT = 0x100, ST_CLONE = 0xc00 };
enum { F_SPARE = 1, F_ASSIGNED = 2, F_FAILED = 4, F_DISABLED = 0x80 };
// RAID0, 1, 10, 1E, 5, EXT_STRIP, 2TB_DISK, 2TB, PM, CHECKSUM. Not: clone-and-go (recovery volumes), NVM cache, bad block log
static const uint32_t ATTRIBUTES = 0x0000005f | 0x04000000 | 0x20000000 | 0x40000000 | 0x80000000;

struct Volume {
	char name[17];
	uint64_t bytes;                             // of the array
	uint64_t offset;                            // on each member, bytes
	uint64_t strip;                             // bytes, stripes only
	uint8_t level, disks;                       // 0 or 1
	uint8_t disk[MAX_DISKS];                    // place in the array -> place in the table of drives
};
struct Array {
	uint32_t id, generation;
	uint8_t disks, volumes, self;               // self: this drive's place in the table
	Volume vol[MAX_VOLUMES];
};

static inline uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint32_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static inline uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }

// The first sector lies two before the end of the drive. false: no mark. size: bytes of all of it, 0 if that can't be true.
static inline bool marked(const uint8_t *anchor, uint32_t *size)
{
	if (memcmp(anchor, "Intel Raid ISM Cfg Sig. ", 24)) return false;
	*size = le32(anchor + 36);
	if (*size < CONF || *size > META_MAX || *size % 4) *size = 0;
	return true;
}
// what doesn't fit into the first sector lies just BEFORE it on the drive
static inline uint32_t restSectors(uint32_t size) { return (size - 1) / SECTOR; }

// The table holds the last 16 characters of a drive's serial number, shorter ones end in zeros. A drive pads its number with blanks at either
// end; without these the two must be alike, character by character. Both as in FreeBSD: g_raid_md_get_label() and intel_meta_find_disk() in
// md_intel.c, on a number whose ends cam_strvis_sbuf() in sys/cam/cam.c has freed from blanks (the rule is from there, no code).
// If a firmware changes blanks INSIDE a number, its array is refused here. No such drive has been seen, and no source says how they do it.
static inline bool sameSerial(const uint8_t *table, const char *drive)
{
	uint32_t n = 0, k = 0;
	while (*drive == ' ') drive++;
	while (drive[n]) n++;
	while (n && drive[n - 1] == ' ') n--;
	while (k < SERIAL && table[k]) k++;
	if (k < 4) return false;                    // nothing that names one drive
	const uint32_t cut = n > SERIAL ? n - SERIAL : 0;
	return n - cut == k && !memcmp(table, drive + cut, k);
}

// meta: `size` bytes, the first sector first, then the rest. sectors: of the drive. nullptr: good, a is filled in; else why not.
static inline const char *parse(const uint8_t *meta, uint32_t size, uint64_t sectors, const char *serial, Array *a)
{
	uint32_t sum = 0;
	memset(a, 0, sizeof *a);
	if (size < CONF || size > META_MAX || size % 4 || le32(meta + 36) != size) return "metadata of an impossible size";
	for (uint32_t i = 0; i < size; i += 4) sum += le32(meta + i);
	if (sum - le32(meta + 32) != le32(meta + 32)) return "wrong checksum";
	if (memcmp(meta + 24, "1.", 2) || memcmp(meta + 24, "1.3.00", 6) > 0) return "unknown version";
	if (le32(meta + 52) & ~ATTRIBUTES) return "an attribute that isn't known here";
	if (le32(meta + 72)) return "has a log of bad blocks";
	a->id = le32(meta + 40);
	a->generation = le32(meta + 44);
	a->disks = meta[56];
	a->volumes = meta[57];
	if (!a->disks || a->disks > MAX_DISKS || !a->volumes || a->volumes > MAX_VOLUMES) return "a number of drives or volumes that isn't supported";
	uint32_t at = CONF + a->disks * DISK, mine = 0;
	if (at > size) return "metadata is cut off";
	for (uint32_t i = 0; i < a->disks; i++) {
		const uint8_t *d = meta + CONF + i * DISK;
		const uint32_t f = le32(d + 24);
		if (sameSerial(d, serial)) { a->self = (uint8_t)i; mine++; }
		if (f & F_FAILED) return "a drive of the array has failed";
		if (f & (F_SPARE | F_DISABLED) || !(f & F_ASSIGNED)) return "has a spare or unused drive";
	}
	if (mine != 1) return "this drive isn't in the array's table (or twice)";
	const uint8_t *me = meta + CONF + a->self * DISK;
	if ((le32(me + 16) | (uint64_t)le32(me + 32) << 32) != sectors) return "the drive has another size than the array's table says";
	const uint64_t usable = sectors - 2 - restSectors(size);
	uint64_t from[MAX_VOLUMES], to[MAX_VOLUMES];
	uint32_t used = 0;
	for (uint32_t v = 0; v < a->volumes; v++) {
		const uint8_t *q = meta + at, *m = q + VOL;
		Volume *o = &a->vol[v];
		if (size - at < VOL + MAP) return "metadata is cut off";
		if (q[88] || le32(q + 80) || le32(q + 96)) return "is being rebuilt, checked or changed";
		if (le32(q + 24) & (ST_MAP_STATE_UNINIT | ST_CLONE | ST_CURRENTLY_HIDDEN)) return "a kind of volume that isn't supported";
		if (q[90] || le32(q + 24) & ST_LAST_SHUTDOWN_DIRTY) return "wasn't shut down cleanly";
		if (q[91] || le16(q + 94)) return "has file system or block errors on record";
		if (m[14]) return "isn't healthy (degraded, failed or never set up)";
		const uint64_t total = le64(q + 16), off = le32(m) | (uint64_t)le32(m + 20) << 32, dsk = le32(m + 4) | (uint64_t)le32(m + 24) << 32;
		const uint32_t strip = le16(m + 12), n = m[16];
		if (n > a->disks || size - at - VOL - MAP < n * 4u) return "metadata is cut off";
		for (uint32_t i = 0; i < n; i++) {
			const uint32_t x = le32(m + MAP + i * 4);
			if (x >= a->disks) return "is being rebuilt, or names a drive that isn't there";     // the rebuild mark is a high bit
			for (uint32_t j = 0; j < i; j++) if (o->disk[j] == x) return "names a drive twice";
			o->disk[i] = (uint8_t)x;
			used |= 1u << x;
		}
		o->level = m[15];
		o->disks = (uint8_t)n;
		if (!total || total > ~0ull / SECTOR || !dsk || off >= usable || dsk > usable - off) return "volume lies outside the drive";
		if (o->level == 1 && n == 2 && m[17] == 2) {
			if (total > dsk) return "volume is larger than its drives";
		} else if (o->level == 0 && n >= 2 && m[17] == 1) {
			if (strip < 4 || strip & (strip - 1)) return "a strip size that isn't supported";
			const uint64_t row = (uint64_t)strip * n, rows = total / row + (total % row != 0);
			if (rows > dsk / strip) return "volume is larger than its drives";
		} else return "a RAID level that isn't supported";
		from[v] = off; to[v] = off + dsk;
		for (uint32_t w = 0; w < v; w++) if (from[v] < to[w] && from[w] < to[v]) return "volumes overlap";
		memcpy(o->name, q, 16);
		for (char *c = o->name; *c; c++) if (*c < ' ' || *c > '~' || *c == '/') *c = '_';
		o->bytes = total * SECTOR;
		o->offset = off * SECTOR;
		o->strip = (uint64_t)strip * SECTOR;
		at += VOL + MAP + n * 4;
	}
	if (used != (1u << a->disks) - 1) return "has a spare or unused drive";
	return nullptr;
}

// Where byte `at` of the volume lies: which member (place in the table of drives), where on it; returns how many bytes follow there.
static inline uint64_t place(const Volume *v, uint64_t at, uint8_t *disk, uint64_t *where)
{
	if (v->level == 1) {
		*disk = v->disk[0];
		*where = v->offset + at;
		return v->bytes - at;
	}
	const uint64_t nstripe = at / v->strip, start = at % v->strip;
	*disk = v->disk[nstripe % v->disks];
	*where = v->offset + nstripe / v->disks * v->strip + start;
	const uint64_t n = v->strip - start;
	return n < v->bytes - at ? n : v->bytes - at;
}

}
