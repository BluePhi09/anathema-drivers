// user_copy.h against a small model of the kernel: a program's addresses are RAM or a device's pages, and the kernel's map of
// physical memory covers RAM only (using it for more is a panic).
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int IOReturn;
typedef const void *task_t;
typedef uint64_t user_addr_t;
typedef unsigned long vm_size_t;
typedef uint64_t IOByteCount;
enum { kIOReturnSuccess = 0, kIOReturnVMError = 0x2c8, kIOReturnNotPrivileged = 0x2c1, kIODirectionOut = 2 };

static int bad, panics;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static int progA, progB;
static task_t now = &progA;
static task_t current_task() { return now; }
static uint8_t mem[0x3000];                                      // page 1: RAM, page 2: a device's
static bool isMapped(uint64_t a, uint64_t n) { return a >= 0x1000 && n <= 0x2000 && a + n <= 0x3000; }

int copyin(user_addr_t a, void *d, vm_size_t n)
{
	if (!isMapped(a, n)) return 14;
	memcpy(d, mem + a, n);
	return 0;
}

struct IOMemoryDescriptor {
	uint64_t at, size;
	static IOMemoryDescriptor *withAddressRange(uint64_t a, uint64_t n, int, task_t)
	{
		static IOMemoryDescriptor d;
		d.at = a; d.size = n;
		return &d;
	}
	IOReturn prepare() { return isMapped(at, size) ? kIOReturnSuccess : kIOReturnVMError; }
	IOByteCount readBytes(uint64_t, void *d, uint64_t n)
	{
		if (at + n > 0x2000) { panics++; return 0; }
		memcpy(d, mem + at, n);
		return n;
	}
	void complete() {}
	void release() {}
};

#include "user_copy.h"

int main()
{
	for (unsigned i = 0; i < sizeof mem; i++) mem[i] = (uint8_t)(i * 7 + (i >> 8));
	uint8_t b[64];
	CHECK(vgFromUser(&progA, 0x1010, b, 64) == kIOReturnSuccess && !memcmp(b, mem + 0x1010, 64));
	CHECK(vgFromUser(&progA, 0x2010, b, 64) == kIOReturnSuccess && !memcmp(b, mem + 0x2010, 64));     // a device's page
	CHECK(vgFromUser(&progA, 0x1fe0, b, 64) == kIOReturnSuccess && !memcmp(b, mem + 0x1fe0, 64));     // half of it
	CHECK(vgFromUser(&progA, 0x2fe0, b, 64) == kIOReturnVMError);
	CHECK(vgFromUser(&progA, ~0ull - 8, b, 64) == kIOReturnVMError);
	CHECK(vgFromUser(&progA, 0, nullptr, 0) == kIOReturnSuccess);
	now = &progB;                                                // another program has the connection: not its addresses
	CHECK(vgFromUser(&progA, 0x1010, b, 64) == kIOReturnNotPrivileged);
	CHECK(panics == 0);
	if (!bad) printf("user_copy: ok\n");
	return bad != 0;
}
