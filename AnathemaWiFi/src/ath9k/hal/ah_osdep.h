/*
 * ah_osdep.h: what Atheros's hardware layer (this directory, unmodified but where marked ANX) asks of the operating system, for
 * macOS's kernel and for the host tests. FreeBSD has a file of this name; this one is ours.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef _ATH_AH_OSDEP_H_
#define _ATH_AH_OSDEP_H_
#include <sys/types.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <stdbool.h>

typedef void *HAL_SOFTC;
typedef int HAL_BUS_TAG;
typedef void *HAL_BUS_HANDLE;
typedef uint32_t HAL_DMA_ADDR;		/* the chips have 32 address lines */

#ifndef _BYTE_ORDER
#define _LITTLE_ENDIAN 1234
#define _BIG_ENDIAN 4321
#define _BYTE_ORDER _LITTLE_ENDIAN
#endif
#ifndef __packed
#define __packed __attribute__((packed))
#endif
#ifndef __printflike
#define __printflike(a, b) __attribute__((format(printf, a, b)))
#endif
#ifndef __offsetof
#define __offsetof(t, f) offsetof(t, f)
#endif
#ifndef nitems
#define nitems(x) (sizeof(x) / sizeof((x)[0]))
#endif
#ifndef howmany
#define howmany(x, y) (((x) + ((y) - 1)) / (y))
#endif
#ifndef roundup
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#endif
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#ifndef __va_list
#define __va_list va_list
#endif
#define __bswap16(x) __builtin_bswap16(x)
#define __bswap32(x) __builtin_bswap32(x)

/* FreeBSD collects the chips and radios in linker sets; here there is one chip family, and its radios are part of it */
struct ath_hal_chip;
struct ath_hal_rf;
extern struct ath_hal_chip *const ath9k_ah_chips[1];
extern struct ath_hal_rf *const ath9k_ah_rfs[1];
#define OS_DATA_SET(set, item) __typeof__(ath9k_##set) ath9k_##set = { &item }
#define OS_SET_DECLARE(set, type) struct ath9k_##set##_unused
#define OS_SET_FOREACH(p, set) for ((p) = ath9k_##set; (p) < ath9k_##set + 1 && *(p) != NULL; (p)++)

/* a broken promise inside the hardware layer is logged, never a panic */
void ath9k_os_broken(const char *what);
#define KASSERT(e, m) do { if (!(e)) ath9k_os_broken(#e); } while (0)
int printf(const char *, ...);
int snprintf(char *, size_t, const char *, ...);

void ath9k_os_delay_us(unsigned us);
#define OS_DELAY(n) ath9k_os_delay_us((unsigned)(n))
#define OS_INLINE __inline
#define OS_MEMZERO(a, n) memset((a), 0, (n))
#define OS_MEMCPY(d, s, n) memcpy(d, s, n)
#define OS_MEMCMP(a, b, n) memcmp((a), (b), (n))
#undef abs
#define abs(a) __builtin_abs(a)

struct ath_hal;
#define OS_REG_UNSWAPPED(r) (0)
#define OS_REG_WRITE_BUFFER_ENABLE(ah) do { } while (0)
#define OS_REG_WRITE_BUFFER_DISABLE(ah) do { } while (0)
#define OS_REG_WRITE_BUFFER_FLUSH(ah) do { } while (0)
#define OS_BUS_BARRIER(ah, start, len, t) __sync_synchronize()
#define OS_BUS_BARRIER_REG(ah, reg, t) __sync_synchronize()
#define OS_REG_WRITE(ah, reg, val) ath_hal_reg_write(ah, reg, val)
#define OS_REG_READ(ah, reg) ath_hal_reg_read(ah, reg)
void ath_hal_reg_write(struct ath_hal *ah, u_int reg, u_int32_t val);
u_int32_t ath_hal_reg_read(struct ath_hal *ah, u_int reg);
#define OS_MARK(ah, id, v)
#endif
