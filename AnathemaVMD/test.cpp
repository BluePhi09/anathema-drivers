// c++ -std=c++17 test.cpp -o /tmp/t && /tmp/t : the chip's arithmetic without a chip
#include "vmd_chip.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main() {
	assert(vmdFlags(0x9a0b) == 3 && vmdFlags(0x201d) == 0 && vmdFlags(0x06d2) == -1);
	assert(vmdFirstBus(3, 1, 0x200) == 224 && vmdFirstBus(3, 1, 0x100) == 128 && vmdFirstBus(3, 1, 0x300) == -1);
	assert(vmdFirstBus(3, 0, 0x200) == 0 && vmdFirstBus(0, 1, 0x200) == 0);        /* not restricted / a chip without the bit */
	assert(vmdLastBus(224, 32 << 20) == 255 && vmdLastBus(0, 32 << 20) == 31 && vmdLastBus(224, 64 << 20) == 255 && vmdLastBus(-1, 32 << 20) == -1 && vmdLastBus(0, 4096) == -1);
	assert(vmdConfigAt(224, 255, 225, 3, 2, 0x104) == (1u << 20) + (3 << 15) + (2 << 12) + 0x104);
	assert(vmdConfigAt(224, 255, 223, 0, 0, 0) == ~0ULL && vmdConfigAt(0, 31, 32, 0, 0, 0) == ~0ULL);
	assert(vmdMessage(1) == 0xfee01000 && vmdMessage(18) == 0xfee12000);
	uint8_t r[8]; memset(r, 0xff, 8);
	assert(vmdPick(r, 8, 1, 3) == 1); r[0] = 1; assert(vmdPick(r, 8, 1, 3) == 2); r[1] = 2; r[2] = 1; assert(vmdPick(r, 8, 1, 3) == 2);
	assert(vmdPick(r, 8, 1, 2) == 1);                                              /* only one: shared, never vector 0 */
	/* all ones and a single odd value are never taken; a chip that is gone ends the reading */
	static const uint16_t odd[] = { 0xffff, 0xffff, 0x1234, 0x0202, 0xffff, 0x0202, 0x0202, 0x5555 };
	unsigned at = 0; assert(vmdSteady([&] { return odd[at++]; }) == 0x0202 && at == 7);
	unsigned n = 0; assert(vmdSteady([&] { n++; return (uint16_t)0xffff; }) == -1 && n == 16);
	n = 0; assert(vmdSteady([&] { return (uint16_t)n++; }) == -1 && n == 16);
	assert(vmdSteady([] { return (uint16_t)0; }) == 0);
	puts("ok");
}
