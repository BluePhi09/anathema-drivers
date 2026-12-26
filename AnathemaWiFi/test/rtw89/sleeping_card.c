/*
 * sleeping_card.c: the card of test_pci.c for test_sleep_start.cpp.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define main test_pci_main
#include "test_pci.c"
#undef main

/* as after it had no power */
void card_cold(void)
{
	rtw_os_lock();
	memset(card, 0, sizeof card);
	memset(txhw, 0, sizeof txhw); memset(rxhw, 0, sizeof rxhw);
	nrel = relout = 0;
	R(0x60) = 2; R(0xf0) = 1u << 12;
	R(0x04) = 1u << 17; R(0x08) = ~0u; R(0x0a) |= 0x20;
	rtw_os_unlock();
}
int card_begin(void)
{
	unsigned long t;
	if (!(host_fw_dir = getenv("RTW89_FW")))
		return 0;
	make_efuse();
	host_on_master = on_master; host_quiet = 1;
	rtw_lnx_start(); host_threads();
	pthread_create(&t, NULL, irq_thread_main, NULL);
	return 1;
}
void card_deaf(int on) { fw_fault = on; }		/* it takes no firmware */
int card_driver(void) { return S.hw != NULL; }		/* the driver has its memory */
int card_running(void) { return S.started; }
int card_given_back(void) { int was = bad; gone(__LINE__); return was == bad; }
unsigned card_complaints(void) { return faults + (unsigned)bad; }
void card_on_sleep(void (*f)(void)) { host_on_sleep = f; }
