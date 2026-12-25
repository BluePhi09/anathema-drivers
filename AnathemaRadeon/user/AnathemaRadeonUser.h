/* SPDX-License-Identifier: MIT */
/* The interface between AnathemaRadeon.kext and user space (radeonapps=1): amdgpu's own DRM ioctls, carried by an IOUserClient of
 * the service class "AnathemaRadeon" instead of a /dev/dri node. One connection is one open of the render node: its own GEM
 * handles, contexts, sync objects and GPU address space. user/andrm.c is the client side. */
#ifndef ANATHEMA_RADEON_USER_H
#define ANATHEMA_RADEON_USER_H
#if defined(_KERNEL) && !defined(KERNEL)
#include <sys/types.h>	/* the FreeBSD side of the kext: the types are here */
#else
#include <stdint.h>
#endif

#define ANRADEON_SERVICE "AnathemaRadeon"
#define ANRADEON_ABI 1

enum {
	/* out: struct anradeon_info (structure output) */
	ANRADEON_INFO = 0,
	/* in: command (BSD encoding, as FreeBSD's and Darwin's <sys/ioccom.h>), address of the argument; out: 0 or a positive errno
	 * in FreeBSD's numbers. The waiting commands return after ANRADEON_WAIT_NS at the latest, as timed out: the caller asks
	 * again until its own deadline has passed, so a process waiting for a hung GPU can still be killed */
	ANRADEON_IOCTL = 1,
	/* in: offset from AMDGPU_GEM_MMAP, size, wanted address (0: anywhere); out: errno as above, address */
	ANRADEON_MMAP = 2,
	/* in: address of a mapping made by ANRADEON_MMAP, whole mappings only; out: errno */
	ANRADEON_MUNMAP = 3,
	ANRADEON_SELECTORS
};

#define ANRADEON_WAIT_NS 250000000ull

struct anradeon_info {
	uint32_t abi;
	uint16_t vendor, device, subvendor, subdevice;
	uint8_t revision, bus, slot, func;
};
#endif
