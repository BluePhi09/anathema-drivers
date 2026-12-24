/* host stand-in for tools/synccheck.cpp: the IOKit calls gpusync.cpp makes. SPDX-License-Identifier: MIT */
#pragma once
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
static inline void *IOMallocZero(size_t n) { return calloc(1, n); }
static inline void IOFree(void *p, size_t) { free(p); }
static inline void IOSleep(unsigned) {}
