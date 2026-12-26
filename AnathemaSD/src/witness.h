// SPDX-License-Identifier: MIT
// Was the card written somewhere else while this PC slept? Its ID says only that it is the same card. So the driver reads a bounded
// set of blocks as its last act before sleep, reads them again before macOS gets anything after waking, and compares.
//
// macOS's picture of a card can only be wrong about blocks it has read or written, and whoever adds, enlarges or deletes a file changes:
//   FAT          the file allocation table (always read: the first 4 MB of the tables of a card), mostly also FSInfo
//   exFAT        the allocation bitmap
//   HFS+         the volume header at the latest when it is unmounted, before that the journal's header
//   APFS         the ring of checkpoint descriptors, with every transaction
// Those are looked up on the card itself, whatever macOS has read. A change that takes or frees no space (new name, new date, contents
// of the same length, an empty file) shows on FAT and exFAT only in the folder's own blocks: the root folder is always in the set, others
// as long as they are among the last 512 pieces of 4 KB that macOS moved in small requests.
#pragma once
#include "sdcard.h"

class SDWitness {
public:
	enum { SMALL = 512, LARGE = 32, ITEMS = 768, PIECE = 8, REGION = 8192, VOLUMES = 8 };
	void forget();                                          // another medium: nothing used yet, nothing known
	void used(uint64_t block, uint64_t count);              // macOS read or wrote these
	int  take(SDCard *card, SDHost *host, uint32_t ms);     // before sleep; what `ms` isn't enough for stays out
	int  check(SDCard *card, SDHost *host, uint32_t ms, bool *same, uint64_t *where);
	uint32_t blocks() const { return fTotal; }              // how many are in the set
private:
	struct Item { uint64_t hash; uint32_t block, count; };
	struct Used { uint32_t piece, when; };
	bool add(uint64_t block, uint64_t count);
	void region(uint64_t block, uint64_t count);
	bool volume(uint64_t at);
	void partitions();
	void recent();
	static uint64_t sum(const uint8_t *p, uint32_t blocks);

	SDCard *fCard; const uint8_t *fBuf; uint32_t fMax;      // only during take()
	uint64_t fEnd; int fError; bool fFull;
	uint32_t fLeft;                                         // blocks that regions may still have
	bool fKnown;
	uint32_t fItems, fTotal, fClock, fNextLarge;
	Item fItem[ITEMS];
	Used fSmall[SMALL];
	uint32_t fLarge[LARGE], fSorted[SMALL + LARGE];         // numbers of pieces + 1; 0: none
};
