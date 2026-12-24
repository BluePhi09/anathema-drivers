// Work for all of Haswell's execution units at once: clears every register, all shared local memory and the URB, so that the next
// client finds nothing of the one before. SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
enum { EU_PAGES = 4, EU_THREADS = 140, EU_MARKS = 0x3000 };        // page 0: the tables, 1: programs, 2: descriptors and constants, 3: marks
// Writes the job: its commands to batch, what they need to b, EU_PAGES of zeroed memory that the client has at va (4 KB aligned). Returns the
// length of the commands in bytes. mark: not 0. random: where the tables go. looks: how often a thread looks whether the last one has started, before it gives up;
// rest: turns between two looks
uint32_t hgtClearJob(uint32_t *batch, uint32_t *b, uint32_t va, uint32_t mark, uint32_t looks, uint32_t rest, uint32_t random);
// After the job: how many hardware threads had it; both halves: 1 << 16 is added for each half slice whose local memory was cleared
uint32_t hgtClearSeen(const volatile uint32_t *b, uint32_t mark);
enum : uint32_t { EU_ALL = 2u << 16 | EU_THREADS };
