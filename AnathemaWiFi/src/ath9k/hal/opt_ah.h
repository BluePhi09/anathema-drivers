/* opt_ah.h: FreeBSD's kernel configuration makes this file; the hardware layer is built with these. SPDX-License-Identifier: BSD-3-Clause */
#define AH_SUPPORT_AR5416 1		/* 802.11n descriptors and rates */
#define AH_SUPPORT_AR9300 1
#ifndef _KERNEL
#define _KERNEL 1			/* ar9300desc.h hides its own functions without it */
#endif
