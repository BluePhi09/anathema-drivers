#pragma once
#include <endian.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#include <bsd/sys/time.h>
static inline uint16_t le16dec(const void *p) { uint16_t v; memcpy(&v, p, 2); return le16toh(v); }
static inline uint32_t le32dec(const void *p) { uint32_t v; memcpy(&v, p, 4); return le32toh(v); }
static inline void le32enc(void *p, uint32_t v) { v = htole32(v); memcpy(p, &v, 4); }
#ifndef nitems
#define nitems(x) (sizeof(x) / sizeof((x)[0]))
#endif
#undef htole16
#define htole16(x) ((uint16_t)(x))      /* in constant initializers; the host is little-endian */
#define __unused __attribute__((unused))
