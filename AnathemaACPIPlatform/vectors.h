// Which interrupt numbers a controller gets that registers with the platform. No kernel dependencies:
// tests/vectors_test.cpp.
#pragma once
#include <stdint.h>

enum { kAnFirstMessaged = 0x70 };   // where a controller goes that leaves the choice to us

enum AnVectorVerdict {
    kAnVectorsGiven,        // as asked, or the first free numbers for one that asked for none
    kAnVectorsMoved,        // it left the choice to us, and the processors have no free numbers for it
    kAnVectorsShared,       // as asked: numbers no processor has, which somebody may have been given before
    kAnVectorsRefused,      // it insists on a processor's number that another controller has
};

/* `owner` has an entry for each number a processor can be interrupted with, set once somebody has it. `beyond` is the
 * first number from `vectors` on that was never given away. No interrupt comes in under those, but a controller whose
 * messages end in a device (which fires an interrupt of its own for them) needs numbers too. Two that name the same
 * ones there do each other no harm.
 *
 * *first = 0 leaves the choice to us. IOPCIFamily's message controller names its numbers, 0x70 to 0x1ff, so a counter
 * that knew only its own choices gave the next controller 0x70 again, and it got every message of the PC's drives. */
template <class Controller>
static AnVectorVerdict anClaimVectors(Controller **owner, uint32_t vectors, uint32_t *beyond, Controller *ic,
                                      uint32_t *first, uint32_t count) {
    if (!count) return kAnVectorsGiven;
    AnVectorVerdict verdict = kAnVectorsGiven;
    uint64_t at = *first, end;
    if (!at) {
        uint32_t run = 0;
        for (uint32_t v = kAnFirstMessaged; v < vectors && run < count; v++) {
            run = owner[v] ? 0 : run + 1;
            if (run == count) at = v + 1 - count;
        }
        if (!at) { at = *beyond; verdict = kAnVectorsMoved; }
    }
    end = at + count;
    if (end > 0xffffffff) return kAnVectorsRefused;
    if (*first >= vectors && at < *beyond) verdict = kAnVectorsShared;
    for (uint64_t v = at; v < end && v < vectors; v++) if (owner[v] && owner[v] != ic) return kAnVectorsRefused;
    for (uint64_t v = at; v < end && v < vectors; v++) owner[v] = ic;
    if (end > *beyond) *beyond = (uint32_t)end;
    *first = (uint32_t)at;
    return verdict;
}
