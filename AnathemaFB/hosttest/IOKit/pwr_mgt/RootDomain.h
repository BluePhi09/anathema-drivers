#pragma once
// (after hw_virtio.cpp's own names for the assertion's types)
enum { kIOPMDriverAssertionCPUBit = 1 };
struct IOPMrootDomain {
	bool on = false;
	uint64_t createPMAssertion(uint64_t, uint32_t level, IOPCIDevice *, const char *) { on = level != 0; return 1; }
	int setPMAssertionLevel(uint64_t, uint32_t level) { on = level != 0; return 0; }
	int releasePMAssertion(uint64_t) { on = false; return 0; }
};
class IOService { public: static IOPMrootDomain *getPMRootDomain() { static IOPMrootDomain d; return &d; } };
