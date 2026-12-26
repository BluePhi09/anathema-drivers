// SPDX-License-Identifier: MIT
// What the portable part of AnathemaSD wants from its surroundings: AnathemaSD.cpp in macOS, tests/test_sd.cpp on a desk.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifndef UINT_MAX
#define UINT_MAX 0xffffffffU
#endif

enum { SD_OK = 0, SD_EIO = 5, SD_ENXIO = 6, SD_EINVAL = 22, SD_EROFS = 30, SD_ETIMEDOUT = 60 };

struct sd_os;                                                    // one per slot, belongs to the caller
uint32_t sdRead(struct sd_os *os, uint32_t reg, int bytes);
void sdWrite(struct sd_os *os, uint32_t reg, int bytes, uint32_t value);
uint32_t sdCfgRead(struct sd_os *os, uint32_t reg, int bytes);
void sdCfgWrite(struct sd_os *os, uint32_t reg, int bytes, uint32_t value);
void sdDelay(uint32_t us);                                       // busy, short
void sdSleep(uint32_t ms);
uint64_t sdNow(void);                                            // microseconds, never backwards
void sdWaitIrq(struct sd_os *os, uint32_t ms);                   // until the interrupt, `ms` at most: the caller looks at the registers itself
bool sdHurry(struct sd_os *os);                                  // sleep or removal waits and has waited long: end now, whatever comes of it
void sdLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
