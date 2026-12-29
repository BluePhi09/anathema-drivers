/*
 * test_rtw89.c: the parts of the RTL8852CE driver, with -DCARD_8852A of the RTL8852AE one, that need no card. Realtek's own
 * code runs here, over a made-up bus that keeps the commands it would send. RTW89_FW=dir with the chip's firmware file adds the
 * tests that need it.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/rtw89/rtw89_sta.c"		/* with its static functions */
#include "../../src/rtw89/linux/core.h"
#include "../../src/rtw89/linux/fw.h"
#include "../../src/rtw89/linux/mac.h"
#include "../../src/rtw89/linux/cam.h"
#include "../../src/rtw89/linux/efuse.h"
#include "../../src/rtw89/linux/phy.h"
#include "../../src/rtw89/linux/rtw8852c.h"
#include "../../src/rtw89/linux/rtw8852a.h"
#include "../../src/rtw89/linux/reg.h"
#ifdef CARD_8852A			/* 80 MHz and Wi-Fi 6 without the 6 GHz band; the driver puts the CCMP header into each frame */
enum { COUNTS_BEACONS = 0, WIDE = 80, IV = 8, FW_MINOR = 13, TXEN = R_AX_CTN_TXEN, TXEN_ALL = B_AX_CTN_TXEN_ALL_MASK };
#define EFUSE struct rtw8852a_efuse
#define DRIVER rtw_pci_driver_rtw89_8852ae_driver
#else
enum { COUNTS_BEACONS = 1, WIDE = 160, IV = 0, FW_MINOR = 27, TXEN = R_AX_CTN_DRV_TXEN, TXEN_ALL = B_AX_CTN_TXEN_ALL_MASK_V1 };
#define EFUSE struct rtw8852c_efuse
#define DRIVER rtw_pci_driver_rtw89_8852ce_driver
#endif
#include "os_host.h"
int printf(const char *, ...); void exit(int) __attribute__((noreturn)); char *getenv(const char *); int usleep(unsigned);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);

static int bad, checks;
#define OK(c) do { checks++; if (!(c)) { bad++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)

/* ---- the made-up bus ---- */
static u32 regs[0x40000 / 4];
static u8 efuse_phy[2048];
static struct { u8 d[4096]; unsigned n; u8 cat, cls, func; } cmd[512];
static unsigned ncmd, nframes;
static struct rtw89_dev *dev;
static struct { struct rtw89_tx_desc_info di; u8 d[2400]; unsigned n; } frame[64];

static u32 rd32(struct rtw89_dev *d, u32 a)
{
	if (a == 0x30) {				/* efuse: address in, ready bit and byte out */
		u32 v = regs[a / 4], o = v >> 16 & 0x7ff;
		return (v & 0x7ff0000) | 1u << 29 | efuse_phy[o];
	}
	if (a == 0x1174c)				/* the serial bus to the radio: done, not busy */
		return 1u << 26;
	if (a == R_AX_LTE_CTRL)				/* the memory shared with the bluetooth side: ready */
		return regs[a / 4] | 1u << 29;
	return a < sizeof regs ? regs[a / 4] : 0;
}
static void wr32(struct rtw89_dev *d, u32 a, u32 v)
{
	if (a == 0x270)					/* the serial bus to the crystal's registers, and the second efuse behind it: empty */
		v = u32_get_bits(v, B_AX_WL_XTAL_SI_MODE_MASK) != XTAL_SI_NORMAL_READ ? v & 0x7fffffff : (v & 0x7fff00ff) | ((v & 0xff) == XTAL_SI_READ_VAL ? 0xff00 : (v & 0xff) == XTAL_SI_CTRL ? XTAL_SI_RDY << 8 : 0);
	if (a < sizeof regs)
		regs[a / 4] = v;
#ifdef CARD_8852A			/* who may send is asked of the firmware, through the mailbox */
	if (a == 0x8160 && (v & 0xff) && (regs[0x8140 / 4] & 0x7f) == RTW89_FWCMD_H2CREG_FUNC_SCH_TX_EN) {
		u32 mask = regs[0x8144 / 4] & 0xffff;
		regs[TXEN / 4] = (regs[TXEN / 4] & ~mask) | (regs[0x8140 / 4] >> 16 & mask);
		regs[0x8150 / 4] = RTW89_FWCMD_C2HREG_FUNC_TX_PAUSE_RPT | 2u << 8;
		regs[0x8160 / 4] = 0; regs[0x8164 / 4] = 1;
	}
#endif
}
static u8 rd8(struct rtw89_dev *d, u32 a) { return (u8)(rd32(d, a & ~3u) >> 8 * (a & 3)); }
static u16 rd16(struct rtw89_dev *d, u32 a) { return (u16)(rd32(d, a & ~3u) >> 8 * (a & 2)); }
static void wr8(struct rtw89_dev *d, u32 a, u8 v) { u32 s = 8 * (a & 3); wr32(d, a & ~3u, (regs[a / 4 % 0x10000] & ~(0xffu << s)) | (u32)v << s); }
static void wr16(struct rtw89_dev *d, u32 a, u16 v) { u32 s = 8 * (a & 2); wr32(d, a & ~3u, (regs[a / 4 % 0x10000] & ~(0xffffu << s)) | (u32)v << s); }
static void on_old_key_out(void);
/* a card that keeps its frames for a while, and is told of commands and flushes (test_sending.c) */
static void (*card_take)(struct sk_buff *, bool encrypt), (*card_told)(const u8 *body, u8 cls, u8 func, u8 number), (*card_flush)(bool drop);
static bool (*card_idle)(void); static u32 (*card_back)(void);
static u32 (*card_room)(void);
static int tx_write(struct rtw89_dev *d, struct rtw89_core_tx_request *r)
{
	struct sk_buff *s = r->skb;
	if (r->tx_type == RTW89_CORE_TX_TYPE_FWCMD) {
		const struct fwcmd_hdr *h = (void *)s->data;
		unsigned i = ncmd++ % ARRAY_SIZE(cmd);
		cmd[i].n = s->len < 4096 ? s->len : 4096;
		memcpy(cmd[i].d, s->data, cmd[i].n);
		cmd[i].cat = le32_get_bits(h->hdr0, H2C_HDR_CAT);
		cmd[i].cls = le32_get_bits(h->hdr0, H2C_HDR_CLASS);
		cmd[i].func = le32_get_bits(h->hdr0, H2C_HDR_FUNC);
		if (cmd[i].cat == H2C_CAT_MAC && cmd[i].cls == H2C_CL_MAC_ADDR_CAM_UPDATE)
			on_old_key_out();
		if (card_told && cmd[i].cat == H2C_CAT_MAC)
			card_told(cmd[i].d + 8, cmd[i].cls, cmd[i].func, le32_get_bits(h->hdr0, H2C_HDR_H2C_SEQ));
	} else if (card_take) {
		nframes++;
		card_take(s, r->desc_info.sec_en);
		return 0;
	} else {
		unsigned i = nframes++ % ARRAY_SIZE(frame);
		frame[i].di = r->desc_info;
		frame[i].n = s->len < 2400 ? s->len : 2400;
		memcpy(frame[i].d, s->data, frame[i].n);
		ieee80211_free_txskb(d->hw, s);			/* and it's out */
		return 0;
	}
	kfree_skb(s);
	return 0;
}
static void nop_kick(struct rtw89_dev *d, u8 c) {}
static void nop_flush(struct rtw89_dev *d, u32 q, bool drop) { if (card_flush) card_flush(drop); }
static bool idle(struct rtw89_dev *d) { return !card_idle || card_idle(); }
static u32 taken(struct rtw89_dev *d) { return card_back ? card_back() : 0; }
static void nop(struct rtw89_dev *d) {}
static int zero(struct rtw89_dev *d) { return 0; }
static void nop_b(struct rtw89_dev *d, bool b) {}
static u32 room(struct rtw89_dev *d, u8 c) { return card_room && c != 12 /* commands */ ? card_room() : 64; }
static u32 cfg32(struct rtw89_dev *d, u32 a) { return 0; }
static const struct rtw89_hci_ops bus = { .tx_write = tx_write, .tx_kick_off = nop_kick, .flush_queues = nop_flush, .tx_idle = idle, .take_back = taken, .reset = nop,
	.start = zero, .stop = nop, .pause = nop_b, .switch_mode = nop_b, .recalc_int_mit = nop, .read8 = rd8, .read16 = rd16, .read32 = rd32,
	.write8 = wr8, .write16 = wr16, .write32 = wr32, .read32_pci_cfg = cfg32, .mac_pre_init = zero, .mac_pre_deinit = zero,
	.mac_post_init = zero, .deinit = zero, .check_and_reclaim_tx_resource = room, .dump_err_status = nop, .recovery_start = nop,
	.recovery_complete = nop, .ctrl_txdma_ch = nop_b, .ctrl_txdma_fw_ch = nop_b, .ctrl_trxhci = nop_b, .poll_txdma_ch_idle = zero,
	.clr_idx_all = nop, .disable_intr = nop, .enable_intr = nop, .rst_bdram = zero };

/* answers whatever the driver waits for, as firmware that is always content */
static bool acks = true;
static void *firmware_thread(void *x)
{
	for (;;) {
		rtw_os_lock();
		if (dev && acks) {
			struct rtw89_completion_data ok = { .err = false };
			struct rtw89_wait_info *w = &dev->mac.fw_ofld_wait;
			int c = atomic_read(&w->cond);
			if (c != RTW89_WAIT_COND_IDLE)
				rtw89_complete_cond(w, (unsigned)c, &ok);
		}
		rtw_os_unlock();
		usleep(100);
	}
	return x;
}

/* ---- helpers ---- */
static int cmp_u32(const void *a, const void *b) { u32 x = *(const u32 *)a, y = *(const u32 *)b; return x < y ? -1 : x > y; }
static int ran[4], order;
static struct work_struct w1; static struct delayed_work w2; static struct wiphy_work w3;
static void f1(struct work_struct *w) { ran[0] = ++order; if (order < 3) queue_work(NULL, w); }
static void f2(struct work_struct *w) { ran[1] = ++order; }
static void f3(struct wiphy *w, struct wiphy_work *x) { OK(rtw_wiphy_held()); OK(w == rtw_wiphy); ran[2]++; }

static void test_helpers(void)
{
	unsigned long m[3] = { 0, 1ul << 63, 1 }, z[2] = { ~0ul, 7 };
	u32 v[97];
	struct completion c;
	struct sk_buff *a, *b;
	u64 t;
	OK(find_first_bit(m, 192) == 127); OK(find_next_bit(m, 192, 128) == 128); OK(find_next_bit(m, 192, 129) == 192);
	OK(find_first_bit(m, 100) == 100); OK(find_first_zero_bit(z, 128) == 67); OK(find_first_zero_bit(z, 66) == 66);
	OK(bitmap_weight(z, 128) == 67); OK(bitmap_weight(z, 65) == 65);
	bitmap_fill(m, 70); OK(m[0] == ~0ul && m[1] == 0x3f);
	for (int n = 0; n < 97; n++) {
		bool sorted = true;
		for (int i = 0; i < n; i++)
			v[i] = rtw_os_random() % 50;
		sort(v, (size_t)n, 4, cmp_u32, NULL);
		for (int i = 1; i < n; i++)
			sorted &= v[i - 1] <= v[i];
		OK(sorted);
	}
	OK(memchr_inv("aaab", 'a', 4) && !memchr_inv("aaaa", 'a', 4));
	OK(rounddown(17, 4) == 16 && roundup(17, 4) == 20 && DIV_ROUND_CLOSEST(-7, 2) == -4 && DIV_ROUND_CLOSEST(7, 2) == 4);
	OK(FIELD_GET(GENMASK(11, 4), 0xabcd) == 0xbc && u32_encode_bits(5, GENMASK(10, 8)) == 0x500);
	OK(sign_extend32(0x80, 7) == -128 && fls(0) == 0 && fls(0x10) == 5);

	rtw_os_lock();
	a = dev_alloc_skb(100); b = dev_alloc_skb(3000);
	OK(a && b && a->len == 0 && skb_headroom(a) == NET_SKB_PAD && skb_tailroom(b) >= 3000);
	memcpy(skb_put(a, 5), "hello", 5); memcpy(skb_push(a, 2), ">>", 2);
	OK(dma_map_single(NULL, a->data, a->len, DMA_TO_DEVICE) == a->dma + NET_SKB_PAD - 2);
	OK(dma_map_single(NULL, v, 4, DMA_TO_DEVICE) == 0);		/* no DMA memory: refused, not guessed */
	kfree_skb(b);
	b = skb_copy(a, 0); OK(b->len == 7 && !memcmp(b->data, ">>hello", 7)); kfree_skb(b);
	b = dev_alloc_skb(40000); OK(b && dma_map_single(NULL, b->data, 40000, DMA_TO_DEVICE)); kfree_skb(b);
	kfree_skb(a);
	OK(rtw_skb_outstanding() == 0);

	init_completion(&c); t = rtw_os_now_ns();
	OK(wait_for_completion_timeout(&c, 20) == 0 && rtw_os_now_ns() - t >= 20000000);
	complete(&c); OK(wait_for_completion_timeout(&c, 20) > 0 && !completion_done(&c));
	complete_all(&c); OK(wait_for_completion_timeout(&c, 1) > 0 && completion_done(&c));

	INIT_WORK(&w1, f1); INIT_DELAYED_WORK(&w2, f2); wiphy_work_init(&w3, f3);
	queue_work(NULL, &w1); OK(!queue_work(NULL, &w1)); queue_delayed_work(NULL, &w2, 100000); wiphy_work_queue(NULL, &w3);
	flush_work(&w1); while (w1.pending) flush_work(&w1);
	OK(ran[0] == 3 && ran[1] == 0);
	flush_work(&w2.work); OK(ran[1] == 4);
	rtw_work_flush(&w3.w); OK(ran[2] == 1);
	queue_delayed_work(NULL, &w2, 100000); OK(cancel_delayed_work_sync(&w2) && !cancel_delayed_work_sync(&w2) && ran[1] == 4);
	rtw_os_unlock();
}

static void test_numbers(void)
{
	struct rate_info he = { .flags = RATE_INFO_FLAGS_HE_MCS, .mcs = 11, .nss = 2, .bw = RATE_INFO_BW_160 };
	struct rate_info vht = { .flags = RATE_INFO_FLAGS_VHT_MCS | RATE_INFO_FLAGS_SHORT_GI, .mcs = 9, .nss = 2, .bw = RATE_INFO_BW_80 };
	struct rate_info ht = { .flags = RATE_INFO_FLAGS_MCS, .mcs = 15 };
	static const u8 ies[] = { 0, 2, 'a', 'b', 3, 1, 11, 255, 3, 35, 1, 2, 61, 1 };
	unsigned n;
	OK(cfg80211_calculate_bitrate(&he) / 10 == 2401); OK(cfg80211_calculate_bitrate(&vht) == 8666); OK(cfg80211_calculate_bitrate(&ht) == 1300);
	OK(ieee80211_channel_to_frequency(1, 0) == 2412 && ieee80211_channel_to_frequency(14, 0) == 2484 && ieee80211_channel_to_frequency(165, 1) == 5825);
	OK(ieee80211_channel_to_frequency(5, NL80211_BAND_6GHZ) == 5975 && ieee80211_frequency_to_channel(5825) == 165 && ieee80211_frequency_to_channel(2437) == 6);
	OK(ieee80211_hdrlen(0x0008) == 24 && ieee80211_hdrlen(0x0088) == 26 && ieee80211_hdrlen(0x0388) == 32 && ieee80211_hdrlen(0x8088) == 30);
	OK(ieee80211_hdrlen(0x00d4) == 10 && ieee80211_hdrlen(0x00c4) == 10 && ieee80211_hdrlen(0x0084) == 16 && ieee80211_hdrlen(0x0080) == 24);
	OK(cfg80211_get_ies_channel_number(ies, sizeof ies, NL80211_BAND_2GHZ) == 11 && cfg80211_get_ies_channel_number(ies, sizeof ies, NL80211_BAND_5GHZ) == -1);
	OK(find_ext(35, ies, sizeof ies, &n) && n == 2 && !find_ext(36, ies, sizeof ies, &n));
	OK(mcs_map(0xfffa, 0xfffe) == 0xfffe && mcs_streams(0xfffa) == 2 && ieee80211_sn_less(4095, 0) && !ieee80211_sn_less(0, 4095));
	/* PPE thresholds: two streams, one resource unit size: 7 + 2 x 1 x 6 = 19 bits */
	{ u8 phy[11] = { [6] = 0x80 }, p[1] = { 1 | 1 << 3 }; OK(ppe_len(phy, p) == 3); phy[6] = 0; OK(ppe_len(phy, p) == 0); }
}

/* ---- the world table, in the driver's own channel list ---- */
static void test_channels(void)
{
	static const u8 may[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 }, listen[] = { 12, 13, 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108,
		112, 116, 120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165 };
	struct wiphy *w = S.hw->wiphy;
	int free_n = 0, listen_n = 0, radar = 0;
	OK(!w->bands[NL80211_BAND_6GHZ] == (WIDE == 80));
	for (int b = 0; b < NUM_NL80211_BANDS; b++)
		for (int i = 0; w->bands[b] && i < w->bands[b]->n_channels; i++) {
			struct ieee80211_channel *c = &w->bands[b]->channels[i];
			bool m = false, l = false;
			for (unsigned k = 0; k < sizeof may; k++) m |= b == 0 && may[k] == c->hw_value;
			for (unsigned k = 0; k < sizeof listen; k++) l |= b < 2 && listen[k] == c->hw_value;
			OK(!(c->flags & IEEE80211_CHAN_DISABLED) == (m || l));
			OK(!(c->flags & IEEE80211_CHAN_NO_IR) == !l);
			OK(!!(c->flags & IEEE80211_CHAN_RADAR) == (l && c->hw_value >= 52 && c->hw_value <= 144));
			free_n += m; listen_n += l; radar += !!(c->flags & IEEE80211_CHAN_RADAR);
		}
	OK(free_n == 11 && listen_n == 27 && radar == 16);
	OK(rtw_sta_channel_rule(14) == 0 && rtw_sta_channel_rule(6) == 2 && rtw_sta_channel_rule(100) == 1 && rtw_sta_channel_rule(169) == 0);
	OK(range_allowed(5210, 80) && range_allowed(5250, 160) && !range_allowed(5815, 160) && !range_allowed(5855, 80) && !range_allowed(5710 + 40, 80));
	/* another country's visit by the driver must not open anything */
	{ struct regulatory_request r = { { 'U', 'S' }, NL80211_REGDOM_SET_BY_USER }; w->reg_notifier(w, &r); }
	OK(!channel_at(5845) && !channel_at(5865) && !channel_at(5955) && !channel_at(2484) && channel_at(5180));
	{ struct regulatory_request r = { { '0', '0' }, NL80211_REGDOM_SET_BY_CORE }; w->reg_notifier(w, &r); }
}

/* the station capabilities as they go on the air, against bit numbers of the standard */
static bool hbit(const u8 *p, unsigned n) { return p[n / 8] >> (n % 8) & 1; }
static void test_caps(void)
{
	const struct ieee80211_supported_band *b = S.hw->wiphy->bands[NL80211_BAND_5GHZ];
	u8 buf[256];
	struct out o = { buf, 0, sizeof buf, false };
	const struct element *e;
	unsigned n = 0;
	const u8 *he;
	put_rates(&o, b); put_caps(&o, b, true, true, true);
	OK(!o.over);
	e = cfg80211_find_elem(WLAN_EID_SUPP_RATES, buf, (int)o.n); OK(e && e->datalen == 8 && e->data[0] == 12 && e->data[7] == 108);
	e = cfg80211_find_elem(45, buf, (int)o.n); OK(e && e->datalen == 26 && e->data[3] == 0xff && e->data[4] == 0xff && e->data[5] == 0 && (e->data[2] & 3) == 3);
	OK(e && get_unaligned_le16(e->data) == 0x19ef);	/* what Linux sends with this driver: LDPC, 40 MHz, short guard interval 20 and 40, no SM power saving (bits 2-3) */
	e = cfg80211_find_elem(191, buf, (int)o.n); OK(e && e->datalen == 12 && get_unaligned_le16(e->data + 4) == 0xfffa);
	OK(e && (get_unaligned_le32(e->data) & 0x3f) == (2 | (WIDE == 160 ? 4 : 0) | 0x10 | 0x20));	/* 11454 octets, 160 MHz, LDPC, short interval at 80 */
	he = find_ext(35, buf, (int)o.n, &n); OK(he && n == 17 + (WIDE == 160 ? 8 : 4));
	if (!he)
		return;
	OK(hbit(he, 0));							/* +HTC-HE */
	OK(hbit(he + 6, 2) && hbit(he + 6, 3) == (WIDE == 160) && !hbit(he + 6, 4));	/* 40 and 80 MHz, 160 MHz, not 80+80 */
	OK(hbit(he + 6, 13) && hbit(he + 6, 32));				/* LDPC; SU beamformee */
	OK((he[6 + 9] >> 6) == 2);						/* nominal padding 16 us: bits 78 and 79 */
	/* the whole element for a two-stream 160 MHz station, bit by bit as in 9.4.2.248. MAC: HTC; 16 us padding of trigger frames (10-11);
	 * acknowledging all, buffer reports (17, 19); A-MPDU exponent +2 (27-28); OPS, A-MSDU in A-MPDU (37, 38); HT and VHT trigger frames (47).
	 * PHY: widths (2, 3); class A, LDPC, 1x LTF (12-14); NDP 4x, STBC both ways, Doppler (17-20); DCM 16-QAM and 2 streams out, 16-QAM in
	 * (24-28); beamformee, 4 streams at both widths (32, 34-39); Ng 16 (46, 47); codebooks, triggered feedback, extended range (48-50, 53);
	 * no PPE thresholds (55); power boost, 4x LTF with 0.8 us, Nc 2 (57-59); extended range, 20 and 80 in 160 MHz, DCM on 996 tones
	 * (64, 66-68, 70-71); long SIG-B, 1024-QAM on small units, full width as MU (72, 74-77), 16 us (78-79) */
	static const u8 want[25] = { 0x01, 0x08, 0x0a, 0x10, 0x60, 0x80, 0x0c, 0x70, 0x1e, 0x1f, 0x6d, 0xc0, 0x27, 0x0e, 0x9d, 0xbd, 0x00,
		0xfa, 0xff, 0xfa, 0xff, 0xfa, 0xff, 0xfa, 0xff };
	/* 80 MHz: what is about 160 MHz is gone (3; streams above 80 MHz, 37-39; 20 and 80 in 160 MHz, 66 and 67; the second pair of rates), and
	 * Ng 16 (46, 47), which Realtek takes away for revision B of the RTL8852A, the one of this test */
	static const u8 want80[21] = { 0x01, 0x08, 0x0a, 0x10, 0x60, 0x80, 0x04, 0x70, 0x1e, 0x1f, 0x0d, 0x00, 0x27, 0x0e, 0x91, 0xbd, 0x00,
		0xfa, 0xff, 0xfa, 0xff };
	OK(WIDE == 160 ? n == 25 && !memcmp(he, want, 25) : n == 21 && !memcmp(he, want80, 21));
	OK(get_unaligned_le16(he + 17) == 0xfffa && (WIDE == 80 || get_unaligned_le16(he + 21) == 0xfffa));	/* two streams, MCS 0-11 */
}

/* ---- efuse: Realtek's packed physical map to the logical one ---- */
/* the maker of a board writes its type into the card: each has to get power tables, its own or the general ones */
static void test_boards(void)
{
	const u32 off[] = { offsetof(struct rtw89_rfe_data, byrate), offsetof(struct rtw89_rfe_data, lmt_2ghz), offsetof(struct rtw89_rfe_data, lmt_5ghz),
		offsetof(struct rtw89_rfe_data, lmt_ru_2ghz), offsetof(struct rtw89_rfe_data, lmt_ru_5ghz) };
	struct rtw89_rfe_data *was = dev->rfe_data;
	u8 type = dev->efuse.rfe_type; u32 none = 0;
	host_quiet = 1;
	printf("  board types with tables of their own:");
	for (int r = 0; r < 256; r++) {
		u32 own = 0, any = 0;
		dev->rfe_data = NULL; dev->efuse.rfe_type = (u8)r;
		rtw89_fw_recognize_elements(dev);
		for (unsigned i = 0; i < ARRAY_SIZE(off); i++) {
			struct rtw89_txpwr_conf *c = (void *)((u8 *)dev->rfe_data + off[i]);
			any += rtw89_txpwr_conf_valid(c); own += rtw89_txpwr_conf_valid(c) && c->rfe_type == r;
		}
		if (own) printf(" %d (%u of 5)", r, own);
		none += any != ARRAY_SIZE(off);
		kfree(dev->rfe_data);
	}
	printf("; types without all of the tables: %u\n", none);
	OK(none == 0);
	host_quiet = 0;
	dev->rfe_data = was; dev->efuse.rfe_type = type;
}

static void test_efuse(void)
{
	static const u8 mac[6] = { 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56 };
	u32 base = dev->chip->sec_ctrl_efuse_size, o = base, block;
	int ret;
	memset(efuse_phy, 0xff, sizeof efuse_phy);
	/* a header is two bytes: 0x3n with the block's upper bits, then its lower bits and a mask of the 16-bit words left out */
	#define BLOCK(b, words) (block = (b), efuse_phy[o++] = (u8)(0x30 | block >> 4), efuse_phy[o++] = (u8)(block << 4 | (words)))
	{
		u32 at = offsetof(EFUSE, e.mac_addr);
		for (u32 k = at / 8; k <= (at + 5) / 8; k++) {
			BLOCK(k, 0);
			for (u32 i = 0; i < 8; i++)
				efuse_phy[o++] = k * 8 + i >= at && k * 8 + i < at + 6 ? mac[k * 8 + i - at] : 0xff;
		}
		at = offsetof(EFUSE, rfe_type);
		BLOCK(at / 8, 0xf & ~(1u << (at % 8 / 2)));		/* only the word that has it */
		efuse_phy[o++] = at % 2 ? 0xff : 0x01; efuse_phy[o++] = at % 2 ? 0x01 : 0xff;
		at = offsetof(EFUSE, country_code);
		OK(at != 0);
	}
	regs[8 / 4] = ~0u; regs[0] = ~0u;
	rtw_os_lock();
	ret = rtw89_parse_efuse_map_ax(dev);
	rtw_os_unlock();
	OK(ret == 0); OK(!memcmp(dev->efuse.addr, mac, 6)); OK(dev->efuse.rfe_type == 1);
}

/* ---- firmware file ---- */
static void test_firmware(void)
{
	struct rtw89_fw_suit *s = rtw89_fw_suit_get(dev, RTW89_FW_NORMAL);
	const struct firmware *f = dev->fw.req.firmware;
	int ret = rtw89_fw_recognize(dev);
	OK(ret == 0);
	printf("  firmware %u.%u.%u.%u, %u of %zu bytes, format %d\n", s->major_ver, s->minor_ver, s->sub_ver, s->sub_idex, s->size, f->size, dev->fw.fw_format);
	OK(s->major_ver == 0 && s->minor_ver == FW_MINOR && s->size > 100000 && s->size < f->size && s->data >= f->data && s->data + s->size <= f->data + f->size);
	OK(RTW89_CHK_FW_FEATURE(SCAN_OFFLOAD, &dev->fw)); OK(!RTW89_CHK_FW_FEATURE(BEACON_FILTER, &dev->fw) == !COUNTS_BEACONS);
	ret = rtw89_fw_recognize_elements(dev);
	OK(ret == 0);
}

/* ---- scan: what the firmware is told, by Realtek's code, for our request ---- */
static int scans_done, scan_result;
static void ev_scan(void *c, int e) { scans_done++; scan_result = e; }
static unsigned got_data; static u8 last_eth[14], last_byte; static u32 seen_seq[600]; static unsigned nmgmt;
static void ev_data(void *c, const u8 eth[14], const u8 *p, size_t n) { memcpy(last_eth, eth, 14); last_byte = n ? p[0] : 0; if (got_data < 600) seen_seq[got_data] = n ? p[0] : 0; got_data++; }
static void ev_mgmt(void *c, const u8 *f, size_t n, int sig, int ch) { nmgmt++; }

static u32 told_probe, told_listen;
static void look_at_scan_commands(unsigned from)
{
	for (unsigned i = from; i < ncmd; i++) {
		const u8 *d = cmd[i % 512].d;
		if (cmd[i % 512].cls != H2C_CL_MAC_FW_OFLD || cmd[i % 512].func != H2C_FUNC_ADD_SCANOFLD_CH)
			continue;
		d += 8;						/* command header */
		for (int k = 0; k < d[0]; k++) {
			const struct rtw89_h2c_chinfo_elem *e = (const void *)(d + sizeof(struct rtw89_h2c_chinfo) + (size_t)k * sizeof *e);
			u32 ch = le32_get_bits(e->w0, RTW89_H2C_CHINFO_W0_PRI_CH), band = le32_get_bits(e->w1, RTW89_H2C_CHINFO_W1_BAND);
			u32 np = le32_get_bits(e->w1, RTW89_H2C_CHINFO_W1_NUM_PKT), nul = le32_get_bits(e->w1, RTW89_H2C_CHINFO_W1_TX_NULL);
			int rule = rtw_sta_channel_rule((int)ch);
			OK(band == (ch > 14 ? RTW89_BAND_5G : RTW89_BAND_2G)); OK(rule != 0); OK(!nul);
			OK(!np || rule == 2);
			np ? told_probe++ : told_listen++;
		}
	}
}

static void finish_pass(void)
{
	for (int i = 0; i < 20000 && !(S.scan && dev->scanning); i++)
		usleep(100);
	rtw_os_lock(); wiphy_lock(rtw_wiphy);
	if (dev->scanning)
		rtw89_hw_scan_complete(dev, dev->scan_info.scanning_vif, false);
	wiphy_unlock(rtw_wiphy); rtw_os_unlock();
}

static void run_scan(const struct rtw_sta_scan *q, int passes)
{
	unsigned from = ncmd;
	int before = scans_done;
	told_probe = told_listen = 0;
	OK(rtw_sta_scan(q) == 0);
	OK(rtw_sta_scan(q) == -EBUSY);
	for (int p = 0; p < passes; p++) {
		finish_pass();
		for (int i = 0; i < 20000 && p + 1 < passes && S.scanning && !S.scan; i++)
			usleep(100);
	}
	for (int i = 0; i < 20000 && scans_done == before; i++)
		usleep(100);
	OK(scans_done == before + 1 && scan_result == 0);
	rtw_os_lock(); look_at_scan_commands(from); rtw_os_unlock();
}

static void test_scan(void)
{
	static const u8 odd[] = { 14, 6, 169, 173, 36, 200 }, none[] = { 14, 177 };
	struct rtw_sta_scan all = { 0 }, some = { odd, sizeof odd, (const u8 *)"net", 3, 0 }, no = { none, sizeof none, NULL, 0, 0 }, quiet = { .passive = 1 };
	run_scan(&all, 2);
	printf("  whole scan: %u channels with probes, %u listening only\n", told_probe, told_listen);
	OK(told_probe == 11 && told_listen == 27);
	run_scan(&some, 2); OK(told_probe == 1 && told_listen == 1);
	run_scan(&quiet, 1); OK(told_probe == 0 && told_listen == 38);
	OK(rtw_sta_scan(&no) == -EINVAL);
}

/* ---- joining, over Realtek's code ---- */
static const u8 ap[6] = { 2, 0, 0, 0, 0, 1 }, me[6] = { 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56 };
static struct sk_buff *air(u16 fc, const u8 *a1, const u8 *a2, const u8 *a3, u16 sn, const void *body, unsigned n, u32 flags, u16 freq)
{
	struct sk_buff *s = dev_alloc_skb(2000);
	struct ieee80211_hdr_3addr *h = skb_put_zero(s, 24);
	h->frame_control = fc; memcpy(h->addr1, a1, 6); memcpy(h->addr2, a2, 6); memcpy(h->addr3, a3, 6); h->seq_ctrl = (u16)(sn << 4);
	skb_put_data(s, body, n); skb_put_zero(s, 4);
	IEEE80211_SKB_RXCB(s)->flag = flags; IEEE80211_SKB_RXCB(s)->freq = freq; IEEE80211_SKB_RXCB(s)->signal = -50;
	return s;
}
static void rx(struct sk_buff *s) { rtw_os_lock(); ieee80211_rx_napi(S.hw, NULL, s, NULL); rtw_os_unlock(); }
static u16 again;	/* 0x0800: the access point says it sends this one again */
static void rx_data(u8 tid, u16 sn, u64 pn, u8 mark)
{
	u8 b[2 + 8 + 8 + 1 + 8] = { tid, 0, (u8)pn, (u8)(pn >> 8), 0, 0x20, (u8)(pn >> 16), (u8)(pn >> 24), (u8)(pn >> 32), (u8)(pn >> 40), 0xaa, 0xaa, 3, 0, 0, 0, 8, 0, mark };
	rx(air(0x4288 | again, me, ap, ap, sn, b, sizeof b, RX_FLAG_DECRYPTED, 5180));
}

static u8 ies80[] = { 1, 8, 0x8c, 18, 0x98, 36, 0xb0, 72, 96, 108, 5, 4, 0, 2, 0, 0, 127, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80,
	45, 26, 0x6f, 0, 0x17, 0xff, 0xff, [28 + 28] = 61, 22, 36, 5, [28 + 28 + 24] = 191, 12, 0x32, 0, 0x80, 3, 0xfa, 0xff, 0, 0, 0xfa, 0xff, 0, 0,
	192, 5, 1, 42, 50, 0, 0, 221, 24, 0, 0x50, 0xf2, 2, 1, 1, 0, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 94, 0, 0x62, 0x32, 47, 0 };

/* the last command of this class and function since FROM whose octet AT is V (AT < 0: any) */
static const u8 *find_cmd(unsigned from, u8 cls, u8 func, int at, u8 v)
{
	for (unsigned i = ncmd; i-- > from; )
		if (cmd[i % 512].cat == H2C_CAT_MAC && cmd[i % 512].cls == cls && cmd[i % 512].func == func && (at < 0 || cmd[i % 512].d[8 + at] == v))
			return cmd[i % 512].d + 8;
	return NULL;
}

/* what the card's address and key memories are told. An entry: word 2 bit 0 valid, our address in octets 16-21, the access point's in
 * 22-27, word 8 station number, word 9 association number, word 10 which of its seven keys are valid and where the first three are */
static void test_cams(unsigned from, const u8 *key)
{
	const u8 *a = find_cmd(from, H2C_CL_MAC_ADDR_CAM_UPDATE, H2C_FUNC_MAC_ADDR_CAM_UPD, -1, 0), *k0, *k1;
	OK(a != NULL);
	if (!a) return;
	OK((a[8] & 1) && !memcmp(a + 16, me, 6) && !memcmp(a + 22, ap, 6));
	OK((get_unaligned_le32(a + 36) & 0xfff) == 5);
	OK(hweight8(a[40]) == 2);						/* pairwise and group */
	OK(a[41] != a[42] || a[41] != a[43]);
	k0 = find_cmd(from, H2C_CL_MAC_SEC_CAM, H2C_FUNC_MAC_SEC_UPD, 0, 0); k1 = find_cmd(from, H2C_CL_MAC_SEC_CAM, H2C_FUNC_MAC_SEC_UPD, 0, 1);
	OK(k0 && k1);								/* two entries, 0 and 1, both CCMP-128 with the key as it is */
	if (!k0 || !k1) return;
	OK((k0[4] & 15) == RTW89_SEC_KEY_TYPE_CCMP128 && (k1[4] & 15) == RTW89_SEC_KEY_TYPE_CCMP128);
	OK(!memcmp(k0 + 8, key, 16) && !memcmp(k1 + 8, key, 16));
}

/* the power limits in the card's registers, 40 octets for one antenna and 40 for two, in half dBm: not above any single region's */
static void test_power(const char *what)
{
	static const u8 regions[] = { RTW89_FCC, RTW89_ETSI, RTW89_MKK };
	const struct rtw89_regd *own = dev->regulatory.regd;
	struct rtw89_regd one = *own;
	s8 ww[80], r[80]; int most = -128, least = 127, above = 0;
	OK(own->txpwr_regd[RTW89_BAND_2G] == RTW89_WW && own->txpwr_regd[RTW89_BAND_5G] == RTW89_WW);
	rtw_os_lock(); wiphy_lock(rtw_wiphy);
	rtw89_core_set_chip_txpwr(dev);
	memcpy(ww, (u8 *)regs + 0xd2ec, 80);
	for (unsigned k = 0; k < 3; k++) {
		one.txpwr_regd[RTW89_BAND_2G] = one.txpwr_regd[RTW89_BAND_5G] = regions[k];
		dev->regulatory.regd = &one;
		rtw89_core_set_chip_txpwr(dev);
		memcpy(r, (u8 *)regs + 0xd2ec, 80);
		for (int i = 0; i < 80; i++)
			above += ww[i] > r[i];
	}
	dev->regulatory.regd = own;
	rtw89_core_set_chip_txpwr(dev);
	OK(!memcmp(ww, (u8 *)regs + 0xd2ec, 80));
	wiphy_unlock(rtw_wiphy); rtw_os_unlock();
	for (int i = 0; i < 80; i++)
		if (ww[i]) { most = max_t(int, most, ww[i]); least = min_t(int, least, ww[i]); }
	printf("  %s: limits from %d.%d to %d.%d dBm, %d of 240 above a region's own\n", what, least / 2, least % 2 * 5, most / 2, most % 2 * 5, above);
	OK(above == 0 && most > 10 && most <= 46);
}

/* a block ack session for TID 0 from the access point */
static void session(u16 ssn, u16 size)
{
	u16 p = (u16)(3 | size << 6); unsigned before = nframes;
	u8 a[9] = { 3, 0, 7, (u8)p, (u8)(p >> 8), 0, 0, (u8)(ssn << 4), (u8)(ssn >> 4) };
	rx(air(0x00d0, me, ap, ap, 9, a, 9, 0, 5180));
	const u8 *d = NULL;						/* (our own request for a session may go out before or after the answer) */
	for (int i = 0; i < 100000 && !d; i++) {
		usleep(100); rtw_os_lock();
		for (unsigned k = before; k < nframes; k++) if (frame[k % 64].d[24] == 3 && frame[k % 64].d[25] == 1) d = frame[k % 64].d;
		rtw_os_unlock();
	}
	OK(d && nframes - before <= 2 && !d[27] && !(d[29] & 1));	/* yes, but no A-MSDUs */
	OK(S.rx_ba[0].r.on && S.rx_ba[0].r.head == ssn && S.rx_ba[0].r.size == size);
}
static void bare(u16 ssn)						/* a block ack request, which anybody can send */
{
	struct sk_buff *s = dev_alloc_skb(100);
	u8 b[20] = { 0x84, 0 }; memcpy(b + 4, me, 6); memcpy(b + 10, ap, 6); b[16] = 5; put_unaligned_le16((u16)(ssn << 4), b + 18);
	skb_put_data(s, b, 20); skb_put_zero(s, 4); memset(IEEE80211_SKB_RXCB(s), 0, sizeof(struct ieee80211_rx_status)); rx(s);
}
static void forged(u16 fc, u16 sn, u64 pn, u32 flags)			/* a frame in the access point's name that it didn't send */
{
	u8 b[2 + 8 + 8 + 1 + 8] = { 0, 0, (u8)pn, (u8)(pn >> 8), 0, 0x20, (u8)(pn >> 16), 0, 0, 0, 0xaa, 0xaa, 3, 0, 0, 0, 8, 0, 66 };
	rx(air(fc, me, ap, ap, sn, b, sizeof b, flags, 5180));
}

/* One wrong bit in the numbers of one frame, as a failing card or bus leaves it. In the sequence number: a few frames are lost. In
 * the packet number: the counter never goes back within a key, so nothing more is taken, and the link has to be made anew */
static void test_wrong_bit(void)
{
	u64 pn = S.rx_ptk.last[0] + 1000; u16 sn = 300; unsigned worst = 0;
	for (int bit = 0; bit < 7; bit++) {
		unsigned from = got_data;
		u64 bad = pn ^ 1ull << (14 + 5 * bit);
		session(sn, 64);
		rx_data(0, sn, bad, 1); usleep(20000); rtw_os_lock(); rtw_os_unlock();
		OK(got_data == from + 1 && S.rx_ptk.last[0] == bad);
		for (int s = 0; s < 6; s++) {
			for (int i = 0; i < 20; i++) rx_data(0, (u16)(sn + 1 + i), pn + 1 + i, 1);	/* genuine or not, one cannot tell */
			usleep(20000); rtw_os_lock();
			OK(!S.numbers_lost && S.rx_ptk.last[0] == bad);
			if (s == 5) OK(S.row.row[0][0] == ANX_ROW);
			anx_replay_row_anew(&S.row); rtw_os_unlock();
		}
		OK(got_data == from + 1);
		pn += 1000;
		rtw_os_lock(); anx_ccmp_replay_reset(&S.rx_ptk, 0); rtw_os_unlock();	/* the new link's key */
	}
	session(sn, 64);
	for (int bit = 0; bit < 12; bit++) {
		unsigned from = got_data, lost;
		for (int i = 0; i < 40; i++, sn++, pn++)
			rx_data(0, i == 5 ? sn ^ (u16)(1 << bit) : sn & 0xfff, pn, 1);
		usleep(150000); rtw_os_lock(); rtw_os_unlock();
		lost = 40 - min_t(unsigned, got_data - from, 40);
		if (lost > 5) printf("  sequence number, bit %d: %u of 40 frames lost\n", bit, lost);
		worst = max_t(unsigned, worst, lost);
	}
	printf("  one wrong bit in a frame's sequence number: at most %u of 40 frames lost\n", worst);
	OK(worst <= 5);
}

/* A stranger can send in the access point's name, repeat what he heard under another number, and ask for the window to move.
 * None of that may lose a genuine frame */
static void test_strangers(void)
{
	u64 pn = 1000;
	session(2000, 64); got_data = 0;
	rx_data(0, 2000, pn++, 1); OK(got_data == 1);
	forged(0x4288, 2500, 999999, 0);				/* not decrypted: he hasn't the key */
	forged(0x0288, 2600, 0, 0);					/* in clear */
	forged(0x4288, 2700, pn - 1, RX_FLAG_DECRYPTED);		/* the frame just now, repeated under another number */
	OK(got_data == 1 && S.rx_ba[0].r.head == 2001);
	rx_data(0, 2002, pn + 1, 3);					/* one waits; repeated under others, 64 on (the same place) too */
	forged(0x4288, 2003, pn + 1, RX_FLAG_DECRYPTED); forged(0x4288, 2002 + 64, pn + 1, RX_FLAG_DECRYPTED); forged(0x4288, 2900, pn + 1, RX_FLAG_DECRYPTED);
	OK(got_data == 1 && S.rx_ba[0].r.head == 2001);
	rx_data(0, 2001, pn, 2); OK(got_data == 3 && seen_seq[1] == 2 && seen_seq[2] == 3);
	bare(3500); pn += 2;						/* a request to move the window far ahead */
	for (int i = 0; i < 40; i++) rx_data(0, (u16)(2003 + (i ^ 1)), pn + (i ^ 1), (u8)(100 + (i ^ 1)));
	pn += 40; OK(got_data == 43); for (int i = 0; i < 40; i++) OK(seen_seq[3 + i] == 100u + i);
	/* a genuine one: behind what is there already, at once; before what comes later, with it */
	got_data = 0; rx_data(0, 2044, pn, 1); rx_data(0, 2045, pn + 1, 2); OK(got_data == 0); bare(2045); OK(got_data == 2 && S.rx_ba[0].r.head == 2046);
	bare(2048); OK(got_data == 2); rx_data(0, 2048, pn + 2, 3); OK(got_data == 3 && S.rx_ba[0].r.head == 2049);
	/* without a session: his number and the "again" bit, then the genuine frame, itself sent again */
	forged(0x4289 & ~1, 77, 999999, 0); forged(0x4a88, 78, 999999, 0);
	{ u8 b[2 + 8 + 8 + 1 + 8] = { 1, 0, 50, 0, 0, 0x20, 0, 0, 0, 0, 0xaa, 0xaa, 3, 0, 0, 0, 8, 0, 5 };
	  S.last_sc[1] = 0; { u8 c[sizeof b]; memcpy(c, b, sizeof b); rx(air(0x4288, me, ap, ap, 79, c, sizeof c, 0, 5180)); }
	  rx(air(0x4a88, me, ap, ap, 79, b, sizeof b, RX_FLAG_DECRYPTED, 5180)); OK(got_data == 4); }
}

/* A frame to us alone counts only under the pairwise key, number 0: one under the group key, which everybody on the network has,
 * is dropped before its packet number is remembered, in a block ack session and without one */
static void keyed(const u8 *to, u8 tid, u16 sn, u64 pn, u8 key, u8 mark)
{
	u8 b[2 + 8 + 8 + 1 + 8] = { tid, 0, (u8)pn, (u8)(pn >> 8), 0, (u8)(0x20 | key << 6), (u8)(pn >> 16), (u8)(pn >> 24), (u8)(pn >> 32), (u8)(pn >> 40),
	    0xaa, 0xaa, 3, 0, 0, 0, 8, 0, mark };
	rx(air(0x4288, to, ap, ap, sn, b, sizeof b, RX_FLAG_DECRYPTED, 5180));
}
static void test_key_number(void)
{
	static const u8 everybody[6] = { 255, 255, 255, 255, 255, 255 };
	session(3000, 64); got_data = 0;
	for (u8 tid = 0; tid < 6; tid += 5) {				/* 5 has no session */
		u64 pn = 100000; int before;
		keyed(me, tid, 3000, pn, 0, 1); OK(got_data == 1);
		keyed(everybody, tid, 100, pn, 1, 2); OK(got_data == 2);
		for (u8 k = 1; k < 4; k++) keyed(me, tid, (u16)(3000 + k), 0x7fffffffff00ull + k, k, 3);
		OK(got_data == 2); before = got_data;
		for (int i = 1; i <= 20; i++) keyed(me, tid, (u16)(3000 + i), pn + i, 0, 4);
		if (got_data != before + 20) printf("  TID %u: %d of 20 pairwise frames came in afterwards\n", tid, got_data - before);
		OK(got_data == before + 20); before = got_data;
		for (int i = 1; i <= 20; i++) keyed(everybody, tid, (u16)(100 + i), pn + i, 1, 5);
		OK(got_data == before + 20); got_data = 0;
	}
}

/* every size of a window, round the end of the numbers, in a mixed order that the window allows: all of it comes out, in order */
static void test_windows(void)
{
	static const u16 sizes[] = { 1, 2, 3, 5, 7, 12, 33, 63, 64 };
	u64 pn = 5000; int wrong = 0;
	for (unsigned k = 0; k < ARRAY_SIZE(sizes); k++) {
		u16 w = sizes[k], left = 0; bool sent[128] = { false }; unsigned first = 0;
		u32 x = 1 + k;
		session(4030, w); got_data = 0;
		for (unsigned done = 0; done < 128; done++, left++) {
			unsigned i;
			do { x = x * 1103515245 + 12345; i = first + (x >> 16) % w; } while (i >= 128 || sent[i]);
			sent[i] = true; rx_data(0, (u16)((4030 + i) & 0xfff), pn + i, (u8)i);
			while (first < 128 && sent[first]) first++;
		}
		OK(got_data == 128); for (unsigned i = 0; i < 128; i++) wrong += seen_seq[i] != i;
		if (got_data != 128 || wrong) printf("  window of %u: %u of 128, %d wrong\n", w, got_data, wrong);
		pn += 1000;
	}
	OK(wrong == 0);
}

/* a new pairwise key while frames of the old one wait for one that is missing, and while we send */
static bool sending; static unsigned in_clear;
static void on_old_key_out(void)
{
	static u8 eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	if (sending && S.assoc) { sending = false; for (int i = 0; i < 8; i++) tx_eth(eth, 60); }
}
static void test_new_key(void)
{
	static const u8 k2[16] = { 9, 9 };
	unsigned f0 = nframes;
	session(100, 64); got_data = 0;
	rx_data(0, 100, 900000, 1); rx_data(0, 102, 900002, 3); OK(got_data == 1);
	sending = true; OK(rtw_sta_set_key(1, 0, k2, NULL) == 0); OK(!sending);
	OK(got_data == 2);						/* what waited is still the old key's */
	rx_data(0, 103, 1, 4); rx_data(0, 105, 3, 6); rx_data(0, 104, 2, 5); OK(got_data == 5 && seen_seq[2] == 4 && seen_seq[4] == 6);
	for (int i = 0; i < 100000 && nframes < f0 + 1 + 8; i++) usleep(100); rtw_os_lock(); rtw_os_unlock();	/* (its copy is made by now) */
	OK(nframes >= f0 + 1 + 8);
	for (unsigned i = f0; i < nframes; i++) if ((frame[i % 64].d[0] & 0x0c) == 8 && (!(frame[i % 64].d[1] & 0x40) || !frame[i % 64].di.sec_en)) in_clear++;
	OK(in_clear == 0);
}

static void test_join(void)
{
	struct rtw_sta_bss b = { .channel = 36, .beacon_int = 100, .capability = 0x11, .ies = ies80, .ies_len = sizeof ies80 };
	u8 beacon[12 + sizeof ies80] = { 0 }, body[512], key[16] = { 1, 2, 3 }, eth[64] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45, 0xb8 };
	u8 addba[9] = { 3, 0, 7, 0x03, 0x10, 0, 0, 0x00, 0x64 };		/* TID 0, 64 frames, from 1600 */
	int n; unsigned f0, before, c0 = ncmd;
	memcpy(b.bssid, ap, 6); memcpy(beacon + 12, ies80, sizeof ies80);
	OK(rtw_sta_tx_mgmt(IEEE80211_STYPE_PROBE_REQ, body, 10) == -ENOTCONN);	/* no channel, no transmission */
	OK(rtw_sta_tx(eth, 60) == -ENOTCONN);
	OK(rtw_sta_join(&b) == -ENOENT);				/* a listening channel where this one was not heard */
	rx(air(0x0080, (const u8 *)"\xff\xff\xff\xff\xff\xff", ap, ap, 1, beacon, sizeof beacon, 0, 5180)); OK(nmgmt == 1);
	b.channel = 169; OK(rtw_sta_join(&b) == -EINVAL); b.channel = 14; OK(rtw_sta_join(&b) == -EINVAL);
	b.channel = 36; f0 = nframes;
	n = rtw_sta_join(&b); OK(n == 0);
	if (n) { printf("  join: %d\n", n); return; }
	OK(rtw89_chan_get(dev, RTW89_CHANCTX_0)->primary_channel == 36 && rtw89_chan_get(dev, RTW89_CHANCTX_0)->channel == (WIDE == 160 ? 50 : 42));	/* the driver is there, not only this file */
	OK(WIDE == 160 ? S.ctx->def.width == NL80211_CHAN_WIDTH_160 && S.ctx->def.center_freq1 == 5250 : S.ctx->def.width == NL80211_CHAN_WIDTH_80 && S.ctx->def.center_freq1 == 5210);
	OK(rtw_sta_tx_mgmt(IEEE80211_STYPE_ACTION, body, 30) == 0 && nframes == f0 + 1 && frame[f0].n == 54 && !memcmp(frame[f0].d + 4, ap, 6));
	OK(frame[f0].di.pkt_size == 54 && frame[f0].di.use_rate);
	/* the last word: were the channel to vanish from the table, nothing more goes out */
	{ struct ieee80211_channel *c = channel_at(WIDE == 160 ? 5300 : 5220); c->flags |= IEEE80211_CHAN_DISABLED;
	  OK(rtw_sta_tx_mgmt(IEEE80211_STYPE_ACTION, body, 30) == -ENOTCONN && nframes == f0 + 1); c->flags &= ~IEEE80211_CHAN_DISABLED; }
	got_data = 0; rx(air(0x0208, me, ap, ap, 3, "\xaa\xaa\x03\0\0\0\x88\x8e\x02", 9, 0, 5180)); OK(got_data == 0);
	OK(rtw_sta_authenticated() == 0);
	/* the first message of the key agreement follows the association response at once; nothing else is let in that early */
	rx(air(0x0208, me, ap, ap, 4, "\xaa\xaa\x03\0\0\0\x88\x8e\x02", 9, 0, 5180)); OK(got_data == 1 && last_byte == 2);
	rx(air(0x0208, me, ap, ap, 5, "\xaa\xaa\x03\0\0\0\x08\0\x02", 9, 0, 5180)); OK(got_data == 1);
	n = rtw_sta_assoc_body(body, sizeof body, (const u8 *)"net", 3, (const u8 *)"\x30\x02\x01\x00", 4);
	OK(n > 90 && cfg80211_find_elem(48, body + 4, n - 4) && cfg80211_find_elem(191, body + 4, n - 4) && cfg80211_find_elem(221, body + 4, n - 4));
	OK(rtw_sta_assoc_body(body, 50, (const u8 *)"net", 3, NULL, 0) == -ENOSPC);
	OK(rtw_sta_associated(0xc005, ies80, sizeof ies80) == 0);
	OK(S.sta->aid == 5 && S.sta->wme && S.sta->deflink.vht_cap.vht_supported && S.sta->deflink.rx_nss == 2 && S.sta->deflink.bandwidth == (WIDE == 160 ? IEEE80211_STA_RX_BW_160 : IEEE80211_STA_RX_BW_80));
	OK(rtw_sta_tx(eth, 60) == -ENOTCONN);					/* the port is closed */
	OK(rtw_sta_set_key(1, 0, key, NULL) == 0 && rtw_sta_set_key(0, 1, key, NULL) == 0);
	OK(rtw_sta_authorize() == 0);
	rtw_os_lock(); test_cams(c0, key); rtw_os_unlock(); test_power(WIDE == 160 ? "channel 36, 160 MHz" : "channel 36, 80 MHz");
	f0 = nframes; OK(rtw_sta_tx(eth, 60) == 0);
	for (int i = 0; i < 100000 && nframes < f0 + 2; i++) usleep(100); rtw_os_lock(); rtw_os_unlock();	/* (its copy is made by now) */
	/* ... and the driver asks for a block ack agreement for its TID; the two leave by different threads, in either order */
	{ unsigned q = frame[f0 % 64].d[0] == 0xd0 ? f0 : f0 + 1; const u8 *d = frame[q % 64].d;
	  OK(nframes == f0 + 2 && d[0] == 0xd0 && d[24] == 3 && d[25] == 0 && (d[27] >> 2 & 15) == 5);
	  f0 = q == f0 ? f0 + 1 : f0; }
	{ const u8 *d = frame[f0 % 64].d; struct rtw89_tx_desc_info *i = &frame[f0 % 64].di;
	  OK(d[0] == 0x88 && d[1] == 0x41 && !memcmp(d + 16, eth, 6) && d[24] == 5 && !memcmp(d + 26 + IV, "\xaa\xaa\x03\0\0\0\x08\0", 8));
	  OK(!IV || !memcmp(d + 26, "\1\0\0\x20\0\0\0\0", 8));		/* the CCMP header: packet number 1, key 0, "extended" */
	  OK(i->sec_en && (IV || i->sec_seq[0] == 1) && !i->is_bmc && i->pkt_size == 26 + IV + 8 + 46); }

	/* reception: order, replay, repeats, the block ack window */
	got_data = 0; rx_data(0, 1600, 1, 1); rx_data(0, 1601, 1, 2); OK(got_data == 1 && S.st.rx_replayed == 1 && last_eth[12] == 8 && last_byte == 1);
	rx(air(0x4208, me, ap, ap, 5, "\0\0\0", 3, RX_FLAG_DECRYPTED, 5180)); OK(got_data == 1);
	rx(air(0x0208, me, ap, ap, 6, "\xaa\xaa\x03\0\0\0\x08\0Z", 9, 0, 5180)); OK(got_data == 1);	/* in clear text: refused */
	OK(S.st.rx_clear == 1 && S.st.rx_twice == 0);
	{ u64 all = S.st.rx_dropped + S.st.rx_replayed, old = S.st.rx_replayed;	/* sent again, our Ack was lost: counted once, as that */
	  rx_data(0, 1601, 2, 2); got_data = 0; again = 0x0800; rx_data(0, 1601, 2, 2); again = 0;
	  OK(got_data == 0 && S.st.rx_twice == 1 && S.st.rx_replayed == old && S.st.rx_dropped + S.st.rx_replayed == all + 1); got_data = 1; }
	before = nframes; rx(air(0x00d0, me, ap, ap, 9, addba, 9, 0, 5180));
	for (int i = 0; i < 100000 && nframes == before; i++) usleep(100); rtw_os_lock(); rtw_os_unlock();	/* (its copy is made by now) */
	OK(nframes == before + 1 && frame[before % 64].d[24] == 3 && frame[before % 64].d[25] == 1 && frame[before % 64].d[26] == 7 && !frame[before % 64].d[27]);
	got_data = 0;
	rx_data(0, 1601, 12, 11); rx_data(0, 1602, 13, 12); OK(got_data == 0);	/* 1600 is missing */
	rx_data(0, 1600, 11, 10); OK(got_data == 3 && seen_seq[0] == 10 && seen_seq[1] == 11 && seen_seq[2] == 12);
	rx_data(0, 1601, 14, 99); OK(got_data == 3);				/* too late */
	rx_data(0, 1604, 16, 14);
	for (int i = 0; i < 20000 && got_data == 3; i++) usleep(100);
	OK(got_data == 4 && S.rx_ba[0].r.head == 1605);				/* after the wait it goes on without 1603 */
	rx_data(0, 1605 + 70, 90, 15); OK(got_data == 4 && S.rx_ba[0].r.head == 1605 + 70 - 63);
	test_strangers(); test_windows(); test_key_number(); test_new_key(); test_wrong_bit();
	rtw_sta_leave(0); OK(!S.sta && !S.ctx && S.vif && !S.assoc);
	OK(rtw_sta_tx(eth, 60) == -ENOTCONN);
	n = rtw_sta_join(&b); if (n) printf("  joined again: %d, %s\n", n, S.dead ? "the card is dead" : "it lives"); OK(n == 0); rtw_sta_leave(0);
	/* heard while the driver still took the card to be on the channel before: it names channel 36 itself */
	rx(air(0x0080, (const u8 *)"\xff\xff\xff\xff\xff\xff", ap, ap, 1, beacon, sizeof beacon, 0, 2462));
	OK(rtw_sta_join(&b) == 0); rtw_sta_leave(0);
	/* in a crowded place: 200 other networks heard after this one, on a channel where only a network that was heard may be joined */
	for (int i = 0; i < 1000; i++) {
		u8 other[6] = { 2, 0x77, 0, 0, (u8)(i >> 8), (u8)i };
		if (i == 200) { OK(rtw_sta_join(&b) == 0); rtw_sta_leave(0); }
		/* and 800 more, more than are remembered, while this one is heard now and then as in life */
		if (i > 200 && i % 100 == 0)
			rx(air(0x0080, (const u8 *)"\xff\xff\xff\xff\xff\xff", ap, ap, 1, beacon, sizeof beacon, 0, 5180));
		rx(air(0x0080, (const u8 *)"\xff\xff\xff\xff\xff\xff", other, other, 1, beacon, sizeof beacon, 0, 5180));
	}
	OK(rtw_sta_join(&b) == 0); rtw_sta_leave(0);
	{ static u8 ies24[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36, 50, 4, 48, 72, 96, 108, 3, 1, 11 }; u8 bc24[12 + sizeof ies24] = { 0 };
	  b.channel = 11; b.ies = ies24; b.ies_len = sizeof ies24; memcpy(bc24 + 12, ies24, sizeof ies24);
	  rx(air(0x0080, (const u8 *)"\xff\xff\xff\xff\xff\xff", ap, ap, 2, bc24, sizeof bc24, 0, 2462));
	  OK(rtw_sta_join(&b) == 0); test_power("channel 11, 20 MHz"); rtw_sta_leave(0); }
}

/* A card with a blank or damaged memory still gets the address of one station, given locally, the same at every start */
static void test_address(void)
{
	static const u8 of_nobody[3][6] = { { 255, 255, 255, 255, 255, 255 }, { 0 }, { 0x53, 0x54, 0, 0x12, 0x34, 0x57 } };
	u8 own[6], first[6], *a = S.hw->wiphy->perm_addr;
	memcpy(own, a, 6);
	for (int i = 0; i < 3; i++) {
		memcpy(a, of_nobody[i], 6);
		OK(ieee80211_register_hw(S.hw) == 0);
		OK((a[0] & 3) == 2); OK(memcmp(a, of_nobody[i], 6));
		if (!i) memcpy(first, a, 6);
		OK(!memcmp(a, first, 6));
	}
	memcpy(a, own, 6);
	OK(ieee80211_register_hw(S.hw) == 0); OK(!memcmp(a, own, 6));	/* a card's own stays */
}

/* Realtek's code up to where rtw_sta_start() leaves it. Not without the firmware file */
static bool begin(void)
{
	const struct rtw89_driver_info *info = (void *)DRIVER->id_table[0].driver_data;
	struct rtw_sta_events ev = { .scan_done = ev_scan, .mgmt = ev_mgmt, .data = ev_data };
	static struct device d = { .name = "test" };
	unsigned long t;
	host_fw_dir = getenv("RTW89_FW");
	rtw_lnx_start(); host_threads(); usleep(2000);
	test_helpers();
	if (!host_fw_dir)
		return false;
	S.ev = ev;
	rtw_os_lock();
	dev = rtw89_alloc_ieee80211_hw(&d, 65536, info);
	OK(dev != NULL); OK(!S.hw->ops->add_chanctx == !COUNTS_BEACONS);
	dev->hci.ops = &bus; dev->hci.type = RTW89_HCI_TYPE_PCIE;
	OK(rtw89_core_init(dev) == 0);
	dev->hal.cv = CHIP_CBV;				/* as the card's own answer would say; the firmware file has images by revision */
	rtw_os_unlock();
	pthread_create(&t, NULL, firmware_thread, NULL);
	test_firmware(); test_efuse();
	rtw_os_lock();
	set_bit(RTW89_FLAG_POWERON, dev->flags); set_bit(RTW89_FLAG_FW_RDY, dev->flags); set_bit(RTW89_FLAG_RUNNING, dev->flags);
	dev->hal.rx_nss = dev->hal.tx_nss = 2;
	dev->rfe_parms = rtw89_load_rfe_data_from_fw(dev, dev->chip->dflt_parms); OK(dev->rfe_parms != NULL);
	test_boards();
	OK(rtw89_core_register(dev) == 0);
	test_address();
	rtw_os_unlock();
	regs[R_AX_DMAC_FUNC_EN / 4] = regs[R_AX_CMAC_FUNC_EN / 4] = regs[R_AX_CK_EN / 4] = ~0u;	/* everything switched on */
	set_bit(RTW89_FLAG_DMAC_FUNC, dev->flags); set_bit(RTW89_FLAG_CMAC0_FUNC, dev->flags); set_bit(RTW89_FLAG_CMAC0_PWR, dev->flags);
	test_numbers(); test_channels(); test_caps();
	/* what rtw_sta_start() does, without the start of the card, which a register file can't play */
	rtw_os_lock(); wiphy_lock(rtw_wiphy);
	S.vif = rtw_kzalloc(sizeof *S.vif + (size_t)S.hw->vif_data_size);
	memcpy(S.vif->addr, me, 6); memcpy(S.vif->bss_conf.addr, me, 6); S.vif->type = NL80211_IFTYPE_STATION;
	S.vif->bss_conf.vif = S.vif; S.vif->bss_conf.bssid = S.zero_mac; S.vif->link_conf[0] = &S.vif->bss_conf; S.vif->txq = new_txq(NULL, 0);
	{ int r = S.hw->ops->add_interface(S.hw, S.vif); if (r) printf("  add_interface: %d\n", r); OK(r == 0); }
	anx_tx_meter_init(&S.meter, CARD_MAX);
	S.started = true;
	wiphy_unlock(rtw_wiphy); rtw_os_unlock();
	return true;
}

int main(void)
{
	if (!begin()) {
		printf("rtw89: %d checks, %d failed (RTW89_FW not set: the driver's own code was not run)\n", checks, bad);
		return bad != 0;
	}
	test_scan(); test_join();
	rtw_os_lock();
	printf("rtw89: %d checks, %d failed; %u commands, %u frames, %u packets not freed\n", checks, bad, ncmd, nframes, rtw_skb_outstanding());
	OK(rtw_skb_outstanding() == 0);
	rtw_os_unlock();
	exit(bad != 0);
}
