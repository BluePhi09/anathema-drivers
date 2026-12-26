/*
 * ar9300_devid.h: the chip versions ah.c names. FreeBSD's file of this name asks to be used unmodified and has terms of its own for
 * programs, so this one was made anew: the values are those of ar9300/ar9300reg.h (ISC), under the names ah.c uses.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ATH9K_AR9300_DEVID_H
#define ATH9K_AR9300_DEVID_H
#define AR_SREV_VERSION_AR9330	0x200	/* HORNET */
#define AR_SREV_VERSION_AR9380	0x1c0	/* OSPREY; the AR9580 too */
#define AR_SREV_REVISION_AR9580_10	4	/* an AR9380 from this revision on is an AR9580 (AR_SREV_REVISION_AR9580_10 there) */
#define AR_SREV_VERSION_AR9485	0x240	/* POSEIDON */
#define AR_SREV_VERSION_AR9460	0x280	/* JUPITER */
#define AR_SREV_VERSION_QCA9565	0x2c0	/* APHRODITE */
#define AR_SREV_VERSION_AR9340	0x300	/* WASP */
#define AR_SREV_VERSION_QCA9550	0x400	/* SCORPION */
#define AR_SREV_VERSION_QCA9530	0x500	/* HONEYBEE */
#endif
