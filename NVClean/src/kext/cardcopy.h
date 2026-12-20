// cardcopy.h: the card's copy engine brings a frame from its IOSurface's pages to the lit surface, for scanpipe.cpp.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_CARDCOPY_H
#define NVCLEAN_CARDCOPY_H
#include <stdint.h>
class IOMemoryDescriptor;

struct CardCopy;
// NULL: the card takes no work, or something failed (the log says what); the processor copies then.
CardCopy *card_copy_create(uint32_t width, uint32_t height, uint32_t pitch);
void card_copy_destroy(CardCopy *c);
// The whole picture, lit surface's size, stride bytes a row from offset off of md. Returns when it is there. false:
// nothing is known to be there, copy by processor. One thread only. The pages of md stay wired for a while (the last
// few surfaces are kept mapped).
bool card_copy(CardCopy *c, IOMemoryDescriptor *md, uint64_t off, uint32_t stride);
bool card_copy_dead(const CardCopy *c);     // it failed once: never again in this run
#endif
