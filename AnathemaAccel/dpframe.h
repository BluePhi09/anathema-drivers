// The rules by which a display pipe shows its frames (AnathemaGA.cpp), apart from the kernel's calls. Header-only so the host
// test (faulttest.cpp) checks the code the kext runs.
#pragma once
#include <stdint.h>

// A bool the family returns in a register: only the low byte counts, the rest is whatever was there.
static inline bool anaFamilyBool(uintptr_t r) { return (r & 0xff) != 0; }
