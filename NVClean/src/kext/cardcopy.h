// cardcopy.h: the card's copy engine brings a frame from its IOSurface's pages to the lit surface, for scanpipe.cpp.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_CARDCOPY_H
#define NVCLEAN_CARDCOPY_H
#include <stdint.h>
class IOMemoryDescriptor;

struct CardCopy;
struct nvc_accel_conn;
// NULL: the card takes no work, or something failed (the log says what); the processor copies then.
// head: the screen whose lit surface it is.
CardCopy *card_copy_create(int head, uint32_t width, uint32_t height, uint32_t pitch);
void card_copy_destroy(CardCopy *c);
// Surface sid's picture is in memory that connection from has mapped at va (accel.h, nvc_accel_bo_at): shown from there until
// it is cleared. owner: whose it is. The caller keeps from alive and its mappings unchanged meanwhile.
int card_twin_set(CardCopy *c, const void *owner, uint32_t sid, nvc_accel_conn *from, uint64_t va, uint64_t size, uint32_t pitch);
void card_twin_clear(CardCopy *c, const void *owner, uint32_t sid);     // sid 0: all of the owner's
// c gets the twin that another screen's copy has of the surface. 0: it has it.
int card_twin_share(CardCopy *c, CardCopy *from, uint32_t sid);
bool card_twin_known(const CardCopy *c, uint32_t sid);       // there may be one, from or for this surface; takes no lock
bool card_twin_is_set(CardCopy *c, uint32_t sid);
// The surface's own pages are older than its picture. After a failure that holds until the owner clears the twin, which it
// does when it has written the picture into the pages.
bool card_twin_stale(CardCopy *c, uint32_t sid);
// The whole picture, lit surface's size, stride bytes a row from offset off of md. Returns when it is there. false:
// nothing is known to be there, copy by processor. One thread only. The pages of md stay wired for a while (the last
// few surfaces are kept mapped).
// *twin: it came from the surface's twin.
// to: where in the lit memory the picture goes (0, or nvc_display_second).
bool card_copy(CardCopy *c, uint32_t sid, IOMemoryDescriptor *md, uint64_t off, uint32_t stride, uint64_t to, bool *twin);
// Why the last card_copy that took kCopyLongNs or more did: the longest time this thread itself did not run meanwhile (the processor was busy
// elsewhere, or the whole VM stood still), and whose work was out on the card (nvc_card_busy). Returns how long it took, once; 0: none was long.
static const uint64_t kCopyLongNs = 300000000ULL;
uint64_t card_copy_long(CardCopy *c, uint64_t *awayNs, char *who, size_t n);
// The lit surface has another size from now on. Twins made for the one before are gone: a smaller one would be read past its end.
void card_copy_resize(CardCopy *c, uint32_t width, uint32_t height, uint32_t pitch);
uint64_t card_copy_limit_ns(void);          // how long card_copy may take; whoever waits for its thread waits longer
bool card_copy_dead(const CardCopy *c);     // it failed once: never again in this run
#endif
