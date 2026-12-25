/*
 * rtw89_xnu.h: the IOKit side of the RTL8852CE driver (rtw89_xnu.cpp), for Rtw89Backend.cpp: the card's registers, its
 * interrupt, the card lock, DMA memory, the two worker threads, time.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef RTW89_XNU_H
#define RTW89_XNU_H
#include <stdint.h>
#include <stddef.h>

class IOPCIDevice;

/* SERVICE is called on the interrupt thread without the card lock: after each round of the driver's interrupt work, and
 * after rtw_xnu_kick(). One card at a time (rtw89_sta.c has one of everything): false for a second one */
void rtw_xnu_reserve(void);			/* the card was seen; its start may be minutes away */
bool rtw_xnu_attach(IOPCIDevice *pci, void (*service)(void *ctx), void *ctx);
void rtw_xnu_detach(void);              /* after rtw_sta_remove() */
void rtw_xnu_kick(void);                /* any thread, any lock held */
void rtw_xnu_run(bool on);              /* the timer that looks for work without an interrupt */

struct rtw_xnu_counts { uint32_t irqs, polled; bool msi; };
void rtw_xnu_counts(struct rtw_xnu_counts *c);

/* the firmware files of this build (fw_blob.py) */
struct rtw89_fw_image { const char *name; const uint8_t *data; uint32_t len; };
extern "C" const struct rtw89_fw_image rtw89_fw_images[];
/* 0 and the file (one of these, or read from the disk), named as in linux-firmware */
extern "C" int rtw_os_firmware(const char *name, const uint8_t **p, size_t *n);
#endif
