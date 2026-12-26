// SPDX-License-Identifier: MIT
// The layouts are from the public descriptions: Microsoft's FAT and exFAT specifications, the UEFI specification (GPT), Apple's TN1150
// (HFS+) and Apple File System Reference. Every number comes from the card and may be nonsense: it only ever picks blocks to READ, add()
// keeps them inside the card, and REGION, ITEMS and the time limit keep them few.
#include "witness.h"

static uint32_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static bool is(const uint8_t *p, const char *s) { for (; *s; s++) if (*p++ != (uint8_t)*s) return false; return true; }

/* Each step is reversible, so one changed word always changes the sum. Not meant against somebody who wants to deceive. */
uint64_t SDWitness::sum(const uint8_t *p, uint32_t blocks)
{
	uint64_t h = blocks;
	for (uint32_t i = 0; i < blocks * SDCARD_BLOCK; i += 8) {
		h = (h ^ le64(p + i)) * 0x9e3779b97f4a7c15ULL;
		h ^= h >> 32;
	}
	return h;
}

void SDWitness::forget()
{
	fKnown = false; fItems = fTotal = fClock = fNextLarge = 0;
	for (int i = 0; i < SMALL; i++) fSmall[i].piece = fSmall[i].when = 0;
	for (int i = 0; i < LARGE; i++) fLarge[i] = 0;
}

/* Folders and tables move in small requests, contents of files in large ones: a long copy must not push the folders out. */
void SDWitness::used(uint64_t block, uint64_t count)
{
	if (!count || block + count > 1ULL << 32) return;
	uint32_t a = (uint32_t)(block / PIECE) + 1, z = (uint32_t)((block + count - 1) / PIECE) + 1;
	if (count > 128) {
		fLarge[fNextLarge++ % LARGE] = a;
		fLarge[fNextLarge++ % LARGE] = z;
		return;
	}
	for (uint32_t p = a; p <= z; p++) {
		int at = 0;
		for (int i = 0; i < SMALL; i++) {
			if (fSmall[i].piece == p) { at = i; break; }
			if (fSmall[i].when < fSmall[at].when) at = i;
		}
		fSmall[at].piece = p;
		fSmall[at].when = ++fClock;                     /* 2^32 small pieces are 16 TB: after that some are merely older than they say */
	}
}

/* Reads blocks into the set; the last ones read are then in fBuf. false: nothing (more) was read. */
bool SDWitness::add(uint64_t block, uint64_t count)
{
	uint64_t size = fCard->blocks();
	if (fError || fFull || !count || block >= size) return false;
	if (count > size - block) count = size - block;
	while (count) {
		uint32_t n = count < fMax ? (uint32_t)count : fMax;
		if (fItems == ITEMS || sdNow() > fEnd) { fFull = true; return false; }
		if ((fError = fCard->transfer(false, block, n))) return false;
		fItem[fItems].hash = sum(fBuf, n);
		fItem[fItems].block = (uint32_t)block;
		fItem[fItems++].count = n;
		fTotal += n; block += n; count -= n;
	}
	return true;
}

void SDWitness::region(uint64_t block, uint64_t count)
{
	if (count > fLeft) count = fLeft;
	fLeft -= (uint32_t)count;
	(void)add(block, count);
}

bool SDWitness::volume(uint64_t at)
{
	uint8_t b[SDCARD_BLOCK];
	if (!add(at, 8)) return false;
	uint32_t hint = le32(fBuf + SDCARD_BLOCK + 492);        /* FSInfo, if there is one: where the search for free clusters goes on */
	const uint8_t *vh = fBuf + 2 * SDCARD_BLOCK;

	if (is(vh, "H+") || is(vh, "HX")) {                     /* HFS+: header, journal info block, journal header */
		uint32_t unit = be32(vh + 40) / SDCARD_BLOCK, info = be32(vh + 12);
		if (!(be32(vh + 4) & 1 << 13) || !unit || !info) return true;
		if (!add(at + (uint64_t)info * unit, 1) || !(be32(fBuf) & 1)) return true;
		uint64_t journal = be64(fBuf + 36) / SDCARD_BLOCK;
		if (journal < 1ULL << 32) (void)add(at + journal, 8);
		return true;
	}
	if (is(fBuf + 32, "NXSB")) {
		uint32_t unit = le32(fBuf + 36) / SDCARD_BLOCK, n = le32(fBuf + 104);
		uint64_t base = le64(fBuf + 112);
		if (!(n >> 31) && base < 1ULL << 32) region(at + base * unit, (uint64_t)n * unit);
		return true;
	}

	for (int i = 0; i < SDCARD_BLOCK; i++) b[i] = fBuf[i];
	if (b[510] != 0x55 || b[511] != 0xaa) return false;
	if (is(b + 3, "EXFAT   ")) {
		if (b[108] < 9 || b[108] > 12 || b[109] > 25 - b[108]) return true;
		uint32_t sector = 1U << (b[108] - 9), cluster = sector << b[109], root = le32(b + 96);
		uint64_t heap = at + (uint64_t)le32(b + 88) * sector;
		if (root < 2) return true;
		uint32_t n = cluster < 128 ? cluster : 128;
		if (n > fMax) n = fMax;
		if (!add(heap + (uint64_t)(root - 2) * cluster, n)) return true;
		uint32_t first[2] = {}, bytes[2] = {}, maps = 0;
		for (uint32_t i = 0; i < n * SDCARD_BLOCK && fBuf[i] && maps < 2; i += 32)
			if (fBuf[i] == 0x81) { first[maps] = le32(fBuf + i + 20); bytes[maps++] = le32(fBuf + i + 24); }
		for (uint32_t i = 0; i < maps; i++)
			if (first[i] >= 2) region(heap + (uint64_t)(first[i] - 2) * cluster, ((uint64_t)bytes[i] + SDCARD_BLOCK - 1) / SDCARD_BLOCK);
		return true;
	}

	uint32_t sector = le16(b + 11) / SDCARD_BLOCK, cluster = b[13], reserved = le16(b + 14), tables = b[16];
	if (le16(b + 11) % SDCARD_BLOCK || !sector || sector > 8 || sector & (sector - 1) || !cluster || cluster & (cluster - 1) || !reserved || !tables || tables > 2)
		return false;                                   /* no FAT; perhaps a partition table */
	uint64_t fat = at + (uint64_t)reserved * sector, size = le16(b + 22);
	if (size) {                                             /* FAT12, FAT16: the root folder has a place of its own */
		region(fat, size * sector);
		(void)add(fat + size * tables * sector, (le16(b + 17) * 32 + SDCARD_BLOCK - 1) / SDCARD_BLOCK);
		return true;
	}
	size = (uint64_t)le32(b + 36) * sector;
	uint64_t root = le32(b + 44), data = fat + size * tables;
	if (root >= 2) (void)add(data + (root - 2) * cluster * sector, cluster * sector < 128 ? cluster * sector : 128);
	if (le16(b + 48) != 1 || sector != 1) { (void)add(at + (uint64_t)le16(b + 48) * sector, 1); hint = le32(fBuf + 492); }
	if (size <= fLeft) { region(fat, size); return true; }
	/* Longer than we may read: from its start, and from where the next file is going to be. */
	uint64_t half = fLeft / 2, next = hint / (SDCARD_BLOCK / 4);
	if (next < half || next >= size) next = half;
	region(fat, half);
	region(fat + next, size - next);
	return true;
}

void SDWitness::partitions()
{
	uint64_t start[VOLUMES];
	int n = 0;
	if (!fItems || fBuf[510] != 0x55 || fBuf[511] != 0xaa) return;     /* volume(0) found no volume: its blocks 0 to 7 are still there */
	bool gpt = false;
	for (int i = 0; i < 4; i++) {
		const uint8_t *e = fBuf + 446 + 16 * i;
		if (e[4] == 0xee) gpt = true;
		else if (e[4] && le32(e + 8)) start[n++] = le32(e + 8);
	}
	const uint8_t *head = fBuf + SDCARD_BLOCK;
	if (gpt && is(head, "EFI PART")) {
		uint64_t at = le64(head + 72);
		uint32_t size = le32(head + 84);
		n = 0;
		if (size >= 128 && size <= 4096 && add(at, 32))
			for (uint32_t i = 0; i + size <= 32 * SDCARD_BLOCK && n < VOLUMES; i += size)
				if (le64(fBuf + i) | le64(fBuf + i + 8)) start[n++] = le64(fBuf + i + 32);
	}
	for (int i = 0; i < n; i++) (void)volume(start[i]);
}

/* What macOS used lately, neighbours in one go, without what is in the set already. */
void SDWitness::recent()
{
	uint32_t n = 0;
	auto put = [&](uint32_t p) {
		if (!p) return;
		uint64_t a = (uint64_t)(p - 1) * PIECE;
		for (uint32_t i = 0; i < fItems; i++) if (a >= fItem[i].block && a + PIECE <= (uint64_t)fItem[i].block + fItem[i].count) return;
		uint32_t k = n++;
		for (; k && fSorted[k - 1] > p; k--) fSorted[k] = fSorted[k - 1];
		fSorted[k] = p;
	};
	for (int i = 0; i < SMALL; i++) put(fSmall[i].piece);
	for (int i = 0; i < LARGE; i++) put(fLarge[i]);
	for (uint32_t i = 0; i < n;) {
		uint32_t k = i + 1;
		while (k < n && fSorted[k] - fSorted[k - 1] <= 1 && (fSorted[k] - fSorted[i] + 1) * PIECE <= fMax) k++;
		if (!add((uint64_t)(fSorted[i] - 1) * PIECE, (fSorted[k - 1] - fSorted[i] + 1) * PIECE)) return;
		i = k;
	}
}

int SDWitness::take(SDCard *card, SDHost *host, uint32_t ms)
{
	fCard = card; fBuf = host->buffer(); fMax = host->maxBytes() / SDCARD_BLOCK;
	fEnd = sdNow() + ms * 1000ULL; fError = 0; fFull = false; fLeft = REGION;
	fKnown = false; fItems = fTotal = 0;
	if (!volume(0) && !fError) partitions();                /* a card without a partition table, or with one */
	recent();
	fKnown = !fError && fItems;
	return fError;
}

int SDWitness::check(SDCard *card, SDHost *host, uint32_t ms, bool *same, uint64_t *where)
{
	const uint8_t *buf = host->buffer();
	uint64_t end = sdNow() + ms * 1000ULL;
	*same = false; *where = 0;
	if (!fKnown) return SD_EINVAL;
	fKnown = false;                                         /* good for one sleep */
	for (uint32_t i = 0; i < fItems; i++) {
		*where = fItem[i].block;
		if (sdNow() > end) return SD_ETIMEDOUT;
		int e = card->transfer(false, fItem[i].block, fItem[i].count);
		if (e) return e;
		if (sum(buf, fItem[i].count) != fItem[i].hash) return SD_OK;
	}
	*same = true;
	return SD_OK;
}
