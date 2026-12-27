// SPDX-License-Identifier: MIT
/* No memory: each request from the probe until the card is joined refused once (what gives up gives everything back, and with memory again the
 * next try works), then one or all of them refused while frames go both ways: they may be lost, the link stays. Behind test_pci.c's helpers */
static int nomem_join(struct rtw_sta_bss *b)
{
	static const u8 key[16] = { 7, 7 }, gtk[16] = { 9 };
	int r;
	a_beacon();
	(r = rtw_sta_join(b)) || (r = rtw_sta_authenticated()) || (r = rtw_sta_associated(1, beacon + 36, 36)) || (r = rtw_sta_set_key(1, 0, key, NULL)) ||
	(r = rtw_sta_set_key(0, 1, gtk, NULL)) || (r = rtw_sta_authorize());
	return r;
}
static void nomem_end(void) { rtw_sta_stop(); rtw_os_bus_master(NULL, false); }
static void nomem_frames(u32 count)
{
	static u8 f[200] = { 0x88, 0x42, 0, 0, 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 9 };
	static u32 i;
	u8 eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	f[29] = 0x20; memcpy(f + 34, "\xaa\xaa\x03\0\0\0\x08\0", 8);
	rtw_os_lock();
	for (u32 k = 0; k < count; k++, i++) {
		put_unaligned_le16((u16)(i << 4), f + 22); f[26] = (u8)(i + 1); f[27] = (u8)((i + 1) >> 8); f[31] = (u8)((i + 1) >> 16);
		put_unaligned_le32(i, f + 42); for (u32 b = 4; b < 100; b++) f[42 + b] = (u8)(i * 7 + b);
		card_rx(0, 0, 4u << 16, 1u | 1u << 2, f, 42 + 100 + 8 + 4);
	}
	rtw_os_unlock();
	for (u32 k = 0; k < count; k++) rtw_sta_tx(eth, 60);
	card_time(3000);
}
static bool nomem_link(void)		/* frames go out and come in */
{
	for (int k = 0; k < 20; k++) {
		u32 in = rx_got, out = nsent;
		nomem_frames(5); all_heard();
		if (rx_got - in == 5 && nsent - out >= 5) return true;
		seconds(1, true, false);
	}
	return false;
}
static void test_nomem(struct rtw_sta_bss *b)
{
	host_quiet = 1;
	for (int what = 0; what < 2; what++) {
		int *fail = what ? &host_mem_fail : &host_dma_fail, k = 1, lived = 0, failed[3] = { 0 };
		for (; k < 20000; k += k < 60 ? 1 : 1 + k / 23) {
			int stage = 0; bool past;
			died = 0; __atomic_store_n(fail, k, __ATOMIC_RELAXED);
			if (probe() == 0) {
				stage = 1;
				if (rtw_sta_start(NULL) == 0) { stage = 2; if (nomem_join(b) == 0) stage = 3; nomem_end(); }
				past = __atomic_exchange_n(fail, 0, __ATOMIC_RELAXED) != 0;
				if (!past && stage < 3) {		/* the next try has its memory */
					died = 0; bool ok = rtw_sta_start(NULL) == 0;
					OK(ok); if (ok) { OK(nomem_join(b) == 0); nomem_end(); }
				}
				rtw_sta_remove();
			} else past = __atomic_exchange_n(fail, 0, __ATOMIC_RELAXED) != 0;
			if (stage < 3) failed[stage]++; else lived++;
			gone(__LINE__);
			if (past) break;
		}
		OK(k < 20000 && (!what || k > 10));
		printf("  %s: about %d requests until joined; one refused: %d times not recognised, %d not started, %d not joined, %d went on\n",
			what ? "ordinary memory" : "memory for the card", k, failed[0], failed[1], failed[2], lived);
		died = 0; OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); OK(nomem_join(b) == 0); OK(nomem_link());
		for (int i = 0; i < 20; i++) {
			__atomic_store_n(fail, i & 1 ? 1 + i : -1, __ATOMIC_RELAXED);
			nomem_frames(30); seconds(1, true, false);
			__atomic_store_n(fail, 0, __ATOMIC_RELAXED);
		}
		OK(!died); OK(nomem_link()); nomem_end(); rtw_sta_remove(); gone(__LINE__);
	}
	host_quiet = 0; rx_wrong = 0;
}
