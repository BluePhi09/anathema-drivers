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
void card_zero(int on) { all_zero = on; }		/* every register reads zero; what is written arrives */
void card_switch(int on) { rtw_os_lock(); R(0x60) = (R(0x60) & ~2u) | (on ? 2 : 0); rtw_os_unlock(); }
void card_unwired(void) { rtw_os_lock(); R(0x2d4) &= ~0xf0u; rtw_os_unlock(); }	/* the pin of the switch is no input any more */
int card_given_up(void) { return S.dead; }
void card_give_up(void) { rtw_os_lock(); S.dead = true; rtw_os_unlock(); }	/* as leave() in rtw89_sta.c does */
int card_join(void)			/* a link with keys */
{
	static const u8 key[16] = { 7, 7 };
	struct rtw_sta_bss b = { .channel = 36, .beacon_int = 100, .capability = 1, .ies = beacon + 36, .ies_len = 36 };
	memcpy(b.bssid, ap, 6);
	a_beacon();
	return rtw_sta_join(&b) || rtw_sta_authenticated() || rtw_sta_associated(1, beacon + 36, 36) || rtw_sta_set_key(1, 0, key, NULL) || rtw_sta_authorize();
}
