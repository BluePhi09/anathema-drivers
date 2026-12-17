/* AnathemaIX: what OpenBSD's ixgbe shared code (ix/) takes from the OpenBSD kernel, in macOS kernel terms.
 * ix/ixgbe.h includes this in place of its OpenBSD system headers. */
#ifndef ANATHEMA_IX_OSDEP_H
#define ANATHEMA_IX_OSDEP_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sys/types.h>
#include <libkern/libkern.h>
#include <libkern/OSByteOrder.h>
#include <IOKit/IOLib.h>

#ifndef __packed
#define __packed            __attribute__((__packed__))
#endif
#ifndef __aligned
#define __aligned(x)        __attribute__((__aligned__(x)))
#endif

#ifndef MIN
#define MIN(a, b)           (((a) < (b)) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b)           (((a) > (b)) ? (a) : (b))
#endif

#define htole16(x)          OSSwapHostToLittleInt16(x)
#define htole32(x)          OSSwapHostToLittleInt32(x)
#define htole64(x)          OSSwapHostToLittleInt64(x)
#define letoh16(x)          OSSwapLittleToHostInt16(x)
#define letoh32(x)          OSSwapLittleToHostInt32(x)
#define letoh64(x)          OSSwapLittleToHostInt64(x)
#define htobe16(x)          OSSwapHostToBigInt16(x)
#define htobe32(x)          OSSwapHostToBigInt32(x)
#define betoh16(x)          OSSwapBigToHostInt16(x)
#define betoh32(x)          OSSwapBigToHostInt32(x)
#define __be16              uint16_t
#define __be32              uint32_t

/* OpenBSD's mutex, only used by the E610 admin command lock in ixgbe_type.h (E610 is not built): no-ops */
struct mutex { void *unused; };
#define IPL_NET             0
#define MTX_DUPOK           0
#define MTX_NOWITNESS       0
#define mtx_init_flags(m, ipl, name, flags) ((void)(m))
#define mtx_enter(m)        ((void)(m))
#define mtx_leave(m)        ((void)(m))

#define ETHER_ADDR_LEN      6
#define ETHER_CRC_LEN       4
#define ETHER_HDR_LEN       14
#define ETHER_MAX_LEN       1518
#define ETHERMTU            1500
#define ETHERTYPE_VLAN      0x8100

#endif
