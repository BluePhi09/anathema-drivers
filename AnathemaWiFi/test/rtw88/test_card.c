/*
 * test_card.c: the driver for Realtek's Wi-Fi 5 cards over a made-up card at the level of its registers and rings: switching it on, the
 * firmware download, keys, transmission with and without reports, reception with a ring that fills up and wraps, a scan, and all of it
 * taken down again. The card is strict: it finds memory by bus address only and complains about every access it can't make sense of.
 * Where a register's place matters it is written here as a number, not taken from the driver.
 * CHIP=8821c (default), 8822b, 8822c, 8723d, 8723b; RTW88_FW=directory with linux-firmware's rtw88/, unpacked.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define SENT_EXTERN
#include "../host/unset.h"
#include "../../src/rtw88/rtw88_sta.c"
#include "../rtw89/os_host.h"
int printf(const char *, ...); void exit(int) __attribute__((noreturn)); char *getenv(const char *); int usleep(unsigned); int strcmp(const char *, const char *);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
int snprintf(char *, size_t, const char *, ...); char *strstr(const char *, const char *);
extern u32 rtw88_reports_waiting(struct ieee80211_hw *hw);

static int bad, checks;
#define OK(c) do { checks++; if (!(c)) { bad++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)
static unsigned faults, lies;
#define FAULT(f, ...) do { if (faults++ < 30) printf("card: " f "\n", ##__VA_ARGS__); } while (0)

/* ---- the card ---- */
static const struct chip { const char *name, *fw; u16 id; u32 rf[2], sipi[2], efuse_size, mac_at, rfe_at, tx_desc; u8 report, rfe; bool old, driver_iqk, linked; } chips[] = {
	{ "8821c", "rtw8821c_fw.bin", 0xc821, { 0x2800, 0x2c00 }, { 0xc90, 0xe90 }, 512, 0xd0, 0xca, 48, 3, 2 },
	{ "8822b", "rtw8822b_fw.bin", 0xb822, { 0x2800, 0x2c00 }, { 0xc90, 0xe90 }, 1024, 0xd0, 0xca, 48, 3, 2 },
	{ "8822c", "rtw8822c_fw.bin", 0xc822, { 0x3c00, 0x4c00 }, { 0x1808, 0x4108 }, 512, 0x120, 0xca, 48, 0xf, 1, false, true },
	{ "8723d", "rtw8723d_fw.bin", 0xd723, { 0, 0 }, { 0x840, 0x844 }, 512, 0xd0, 0xca, 40, 3, 2, true, true },
	{ "8723b", "rtl8723befw_36.bin", 0xb723, { 0, 0 }, { 0x840, 0x844 }, 512, 0xd0, 0xca, 40, 3, 2, true, true, true },
}, *C = chips;
#define BAR 0x10000			/* this much is all the driver asks for */
#define R(a) (*(u32 *)(card + (a)))
#define R16(a) (*(u16 *)(card + (a)))
static u8 card[0x10000] __aligned(4), efuse[2048], txbuf[2048 * 128 + 8192], fwmem[3][0x40000];
/* the queues: address, number of descriptors, index, bit in the interrupt cause */
static const struct { u16 base, num, idx; u8 irq; const char *name; } txr[7] = { { 0x330, 0x38a, 0x3ac, 5, "bk" }, { 0x328, 0x388, 0x3a8, 4, "be" },
	{ 0x320, 0x386, 0x3a4, 3, "vi" }, { 0x318, 0x384, 0x3a0, 2, "vo" }, { 0x310, 0x380, 0x3b0, 6, "mg" }, { 0x340, 0x38c, 0x3b8, 7, "hi" }, { 0x1320, 0x1328, 0x132c, 16, "h2c" } };
#define RXBASE (C->linked ? 0x340u : 0x338u)
#define RXNUM 0x382
#define RXIDX 0x3b4
/* The 8723BE's rings have no index: descriptors with an owner bit, each naming the next. Where the card is, and its "look at this queue" bits.
 * (FreeBSD: sys/dev/rtwn/rtl8723b/pci) */
static const struct { u16 base; u8 kick; } lnk[7] = { { 0x338, 0 }, { 0x330, 1 }, { 0x328, 2 }, { 0x320, 3 }, { 0x318, 6 }, { 0x310, 7 } };
static u32 txat[7], rxat, forget_rx, forget_tx;		/* forget_: that many finished places are not said to be finished */
static u32 txhw[7], rxhw, rxtag, index_lie;		/* index_lie: 0x1000 | what the next question about the receive index gets */
static struct { u32 fw_bytes, downloads, h2c, boxes, frames, rx_full, irqs, reports, pages, cam; } n;
static u32 old_at;				/* 8723D: the next byte of the firmware */
static bool on, running, hung, stuck, absent, hold, lose;		/* power; the firmware; it is dead; reports wait; interrupts for sent frames are lost */
static int fw_fault;					/* 1: bad checksum, 2: the firmware doesn't start, 3: the packet buffer never answers */
static u8 rep[256]; static u32 nrep, repout;
static u32 cam[256];
static struct { u8 q, rpt; u32 len, w[10]; u16 chan; u8 d[1700]; } sent[2048]; static u32 nsent;

static bool irq_line(void) { return on && (R(0xb4) & R(0xb0) || R(0xbc) & R(0xb8) || R(0x10bc) & R(0x10b8)); }

static u8 page_next[256]; static bool page_known[256];
/* one chain from page 0 to the first reserved page (0x209), that ends, and a circle through all the others */
static bool pages_linked(void)
{
	u32 first = card[0x209], i, p;
	for (i = p = 0; i < 256 && page_known[p] && page_next[p] != 0xff; i++) p = page_next[p];
	if (i != first - 1 || !page_known[p]) return false;
	for (i = 0, p = first; i < 256 - first; i++) { if (!page_known[p] || (!i != (p == first))) return false; p = page_next[p]; }
	return p == first;
}
static u32 txbase(int q) { return R(C->linked ? lnk[q].base : txr[q].base); }
/* has the driver given this queue something the card has not fetched? */
static bool tx_waits(int q)
{
	if (!C->linked) return txhw[q] != (R16(txr[q].idx) & 0xfff);
	const u8 *d = q == 6 ? NULL : host_dma(txat[q], 64);
	return d && get_unaligned_le32(d) >> 31;
}
/* frames received and not yet fetched by the driver */
static u32 rx_left(void)
{
	u32 left = 0;
	if (!C->linked) return (rxhw + (R16(RXNUM) & 0xfff) - (R16(RXIDX) & 0xfff)) % (R16(RXNUM) & 0xfff);
	for (int i = 0; i < 512; i++) { const u8 *d = host_dma(R(RXBASE) + i * 32, 32); left += d && !(get_unaligned_le32(d) >> 31); }
	return left;
}
static bool lnk_rx(u32 w0, u32 w1, u32 w2, u32 w3, const void *p, u32 len)
{
	u32 desc[5] = { (w0 & 0x0fffc000) | 3u << 28 | len, w1, w2, w3, 0 }, own, size;
	u8 *d, *buf;
	if (!on || !(R(0x100) & 2) || !host_master || card[0x301] || !rxat)
		return false;
	if (!(d = host_dma(rxat, 32))) { FAULT("receive: descriptor at %x isn't in memory", rxat); return false; }
	own = get_unaligned_le32(d);
	if (!(own >> 31)) { n.rx_full++; R(0xb4) |= 2; return false; }
	size = own & 0x3fff;
	if (get_unaligned_le32(d + 28) || len > size || !(buf = host_dma(get_unaligned_le32(d + 24), size)) || (own >> 30 & 1) != (rxhw == 511)) {
		FAULT("receive: place %u, %08x, %u bytes for %u", rxhw, own, size, len);
		return false;
	}
	memset(buf, 0xee, len + 8 < size ? len + 8 : size);
	memcpy(buf, p, len); memcpy(d + 4, desc + 1, 16); put_unaligned_le32(0x12345678, d + 20);
	if (forget_rx) forget_rx--; else put_unaligned_le32(desc[0] | (own & 1u << 30), d);
	rxhw = own >> 30 & 1 ? 0 : rxhw + 1; rxat = R(RXBASE) + rxhw * 32;
	R(0xb4) |= 1;
	return true;
}

static bool card_rx(u32 w0, u32 w1, u32 w2, u32 w3, const void *p, u32 len)
{
	u32 host = R16(RXIDX) & 0xfff, count = R16(RXNUM) & 0xfff, next = count ? (rxhw + 1) % count : 0, desc[6] = { w0 | len, w1, w2, w3, 0, 0 };
	u8 *bd, *buf; u16 size;
	if (C->linked)
		return lnk_rx(w0, w1, w2, w3, p, len);
	if (!on || !(R(0x100) & 2) || !host_master || !count)
		return false;
	if (next == host) {
		n.rx_full++; R(0xb4) |= 2;
		return false;
	}
	if (!(bd = host_dma(R(RXBASE) + rxhw * 8, 8))) {
		FAULT("receive: descriptor %u isn't in memory", rxhw);
		return false;
	}
	size = get_unaligned_le16(bd);
	if (24 + len > size || !(buf = host_dma(get_unaligned_le32(bd + 4), size))) {
		FAULT("receive: buffer %u, %u bytes for %u", rxhw, size, 24 + len);
		return false;
	}
	memset(buf, 0xee, 24 + len + 8 < size ? 24 + len + 8 : size);
	memcpy(buf, desc, 24); memcpy(buf + 24, p, len);
	put_unaligned_le16((u16)rxtag, bd + 2);
	rxtag = (rxtag + 1) % 8192;
	rxhw = next;
	R16(RXIDX + 2) = (u16)next;
	R(0xb4) |= 1;
	return true;
}

static void card_report(void)
{
	while (!hold && repout != nrep) {
		u8 c[16] = { C->report, 0 };
		c[2 + (C->report == 3 ? 6 : 8)] = rep[repout % 256];
		if (!card_rx(0, 0, 1u << 28, 0, c, 14))
			return;
		repout++; n.reports++;
	}
}

/* one frame of a queue of linked descriptors: checked, copied to head and data, and the place given back */
static u32 lnk_fetch(int q, u32 *at, u8 head[40], const u8 **data)
{
	u8 *d = host_dma(*at, 64); u32 w0 = d ? get_unaligned_le32(d) : 0, len = w0 & 0xffff;
	if (!host_master || !d || !(w0 >> 31)) return 0;
	sentLook("descriptor", d, 64);
	if ((w0 >> 26 & 3) != 3 || (w0 >> 16 & 0xff) != 40 || !len || get_unaligned_le16(d + 28) != len || get_unaligned_le32(d + 44) || get_unaligned_le32(d + 52)
	 || !(*data = host_dma(get_unaligned_le32(d + 40), len)) || !host_dma(get_unaligned_le32(d + 48), 64)) {
		FAULT("queue %d: descriptor at %x: %08x, %u bytes at %x, next %x", q, *at, w0, get_unaligned_le16(d + 28), get_unaligned_le32(d + 40), get_unaligned_le32(d + 48));
		return 0;
	}
	memcpy(head, d, 40);
	if (q < 7 && forget_tx) forget_tx--; else put_unaligned_le32(w0 & ~(1u << 31), d);
	*at = get_unaligned_le32(d + 48);
	return len;
}
static void lnk_page(void)
{
	u32 at = (R(0x208) >> 8 & 0xff) * 128, from = R(0x308), len; const u8 *b; u8 head[40];
	if (!(len = lnk_fetch(7, &from, head, &b)) || len < 24 || at + 40 + len > sizeof txbuf || from != R(0x308)) { FAULT("beacon queue: %u bytes to page %x, next %x", len, at / 128, from); return; }
	sentLook("page", b, len);
	memcpy(txbuf + at, head, 40); memcpy(txbuf + at + 40, b, len);
	n.pages++;
	if (fw_fault != 3) R(0x208) |= 1u << 16;
}

/* the reserved pages: one descriptor of the beacon queue into the packet memory */
static void card_page(void)
{
	const u8 *bd = host_dma(R(0x308), 16), *b[2];
	u32 at = (R16(0x204) & 0xfff) * 128;
	if (C->old) at = R(0x208) >> 8 & 0xff ? (R(0x208) >> 8 & 0xff) * 128 : 0;
	if (!host_master || !bd || !(get_unaligned_le16(bd + 2) & 0x8000) || get_unaligned_le16(bd) != C->tx_desc) {
		FAULT("beacon queue: bus %d, ring %x, descriptor %08x %08x", host_master, R(0x308), bd ? get_unaligned_le32(bd) : 0, bd ? get_unaligned_le32(bd + 4) : 0);
		return;
	}
	u32 len = get_unaligned_le16(bd + 8);
	b[0] = host_dma(get_unaligned_le32(bd + 4), C->tx_desc); b[1] = host_dma(get_unaligned_le32(bd + 12), len);
	if (!b[0] || !b[1] || !len || at + C->tx_desc + len > sizeof txbuf || (get_unaligned_le32(b[0]) & 0xffff) != len) {
		FAULT("beacon queue: %u bytes to page %x", len, at / 128);
		return;
	}
	sentLook("page's descriptor", bd, 16); sentLook("page's head", b[0], C->tx_desc); sentLook("page", b[1], len);
	memcpy(txbuf + at, b[0], C->tx_desc); memcpy(txbuf + at + C->tx_desc, b[1], len);
	n.pages++;
	if (fw_fault != 3) { if (C->old) R(0x208) |= 1u << 16; else R16(0x204) |= 0x8000; }
}

static u8 *cpu_memory(u32 a, u32 len)
{
	static const u32 at[3] = { 0, 0x200000, 0x100000 };		/* as the headers of the firmware files have them */
	for (int i = 0; i < 3; i++)
		if (a >= at[i] && a + len <= at[i] + sizeof fwmem[0])
			return fwmem[i] + (a - at[i]);
	return NULL;
}
static void card_copy(void)					/* DDMA: packet memory to the processor's */
{
	u32 src = R(0x1200), dst = R(0x1204), c = R(0x1208), len = c & 0x3ffff;
	u8 *d = cpu_memory(dst, len);
	if (!d || src < 0x18780000 || src - 0x18780000 + len > sizeof txbuf || running)
		FAULT("copy of %u bytes from %x to %x", len, src, dst);
	else { memcpy(d, txbuf + (src - 0x18780000), len); n.fw_bytes += len; }
	R(0x1208) = (c & ~(1u << 31)) | (fw_fault == 1 ? 1u << 27 : 0);
}

/* is everything the file has in the processor's memory? (header: linux-firmware's rtw88 files, places at 32, 56, 60, sizes at 36, 52, 48) */
static const u8 *fwfile; static size_t fwlen;
static bool fw_whole(void)
{
	const u8 *p = fwfile + 64;
	u32 dmem = get_unaligned_le32(fwfile + 36) + 8, imem = get_unaligned_le32(fwfile + 48) + 8, emem = fwfile[24] & 16 ? get_unaligned_le32(fwfile + 52) + 8 : 0;
	const u8 *d = cpu_memory(get_unaligned_le32(fwfile + 32) & 0x7fffffff, dmem), *i = cpu_memory(get_unaligned_le32(fwfile + 60) & 0x7fffffff, imem);
	const u8 *e = emem ? cpu_memory(get_unaligned_le32(fwfile + 56) & 0x7fffffff, emem) : p;
	return 64 + dmem + imem + emem == fwlen && d && i && e && !memcmp(d, p, dmem) && !memcmp(i, p + dmem, imem) && (!emem || !memcmp(e, p + dmem + imem, emem));
}
static void features(void) { static const u8 r[15] = { 0x19, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }; memcpy(card + 0x1a0, r, 15); }
static void card_cpu(bool run)
{
	if (!run) { running = false; return; }
	if (C->old) {
		if ((R16(0x80) & 3) != 2) return;
		n.downloads++;
		if (memcmp(fwmem[0], fwfile + 32, fwlen - 32)) { FAULT("the firmware in the card's memory isn't the file"); return; }
		if (fw_fault != 2) { running = true; R16(0x80) |= 0xc0; features(); }
		return;
	}
	if (!(R16(0x80) & 0x4000))
		return;
	n.downloads++;
	if (!fw_whole()) { FAULT("the firmware in the card's memory isn't the file"); return; }
	if ((R16(0x80) & 0x78) != 0x78) { FAULT("started with flags %x", R16(0x80)); return; }
	if (fw_fault == 2) return;
	running = true; R16(0x80) |= 0x8000;
	features();
}

/* the 8822C's firmware scans by itself: a list of channels and the probe requests lie in the packet memory, each behind a descriptor's
 * place, and it tells which channel it goes to, which it is on, and when it is done. One step each time the air thread comes by */
static struct { bool on, told; u8 list[256], left, seq; u32 at, step, used; const u8 *probe; } fws;
static void scan_say(u8 what, u8 a, u8 b, u8 c)
{
	u8 m[14] = { 0xff, fws.seq++, what, 0, a, b, c };
	card_rx(0, 0, 1u << 28, 0, m, sizeof m);
}
static void fw_scan(const u8 *p, u32 len)
{
	u32 base = R16(0x204) & 0xfff, size = get_unaligned_le16(p + 10), sum = 0, k = 0;
	const u8 *l = txbuf + (base + p[12]) * 128 + C->tx_desc;
	if (!(p[8] & 1)) { fws.on = false; return; }
	fws.probe = txbuf + (base + p[21]) * 128 + C->tx_desc;
	if (len < 24 || fws.on || !p[9] || size > sizeof fws.list) { FAULT("scan: %u channels in %u bytes, running %d", p[9], size, fws.on); return; }
	for (; k < p[9] && sum < size; k++) {
		if (!l[sum] || l[sum] > 177 || (l[sum] > 14 && l[sum] < 36) || !l[sum + 2]) FAULT("scan: channel %u, %u ms", l[sum], l[sum + 2]);
		sum += l[sum + 3] & 0x80 ? 6u + l[sum + 5] : 4;
	}
	if (k != p[9] || sum != size) FAULT("scan: %u channels said, %u found, %u of %u bytes", p[9], k, sum, size);
	if (p[20] >> 4 && fws.probe[0] != 0x40) FAULT("scan: no probe request at page %u: %02x", p[21], fws.probe[0]);
	memcpy(fws.list, l, size); fws.left = p[9]; fws.at = fws.step = 0; fws.on = true; fws.used++;
}
static void fw_scan_step(void)
{
	const u8 *l = fws.list + fws.at;
	if (!fws.on || hung) return;
	if (!fws.left) { fws.on = false; if (!hold) scan_say(3, 0, 0, 0); return; }
	switch (fws.step++) {
	case 0: scan_say(0x22, l[0], 0, 0); break;
	case 1: scan_say(0x22, l[0], 1, 0); break;
	case 2: if ((l[3] & 0x7f) == 1) { sent[nsent % 2048].len = 24; memcpy(sent[nsent % 2048].d, fws.probe, 24); nsent++; } break;
	case 40: fws.step = 0; fws.left--; fws.at += l[3] & 0x80 ? 6u + l[5] : 4;
	}
}
/* a slow link: frames stay in the packet memory, 30 at most, and leave it one by one. Management frames have a queue of their own and
 * overtake them; an access point asked for a block ack session drops what comes later with a number from before it */
static struct { bool on, sending; u32 ms, q[64], in, out, old, sessions, frames, gaps; u16 last; u64 due; } slow;

static void slow_request(const u8 *d)
{
	u8 a[33 + 4] = { 0xd0, 0, 0, 0, 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 1, 0, 0, 3, 1, d[26] };
	u16 ssn = get_unaligned_le16(d + 31) >> 4;
	for (u32 i = slow.out; i != slow.in; i++) {
		const u8 *f = sent[slow.q[i % 64]].d;
		slow.old += f[0] == 0x88 && (f[24] & 7) == (d[27] >> 2 & 15) && ((get_unaligned_le16(f + 22) >> 4) - ssn & 0xfff) >= 2048;
	}
	put_unaligned_le16((u16)(2 | (d[27] & 0x3c) | 64 << 6), a + 29);
	slow.sessions++;
	card_rx(0, 0, 0, 4, a, sizeof a);
}
static void card_tx(int q)
{
	u32 w0len, len, w[10];
	u32 host = C->linked ? 0 : R16(txr[q].idx) & 0xfff, count = C->linked ? 1 : R16(txr[q].num) & 0xfff;
	if (host >= count || !on || !(R(0x100) & 1)) {
		FAULT("queue %s: index %u of %u, CR %x", txr[q].name, host, count, R(0x100));
		return;
	}
	if (stuck && q != 6)					/* it answers, but fetches no frame any more */
		return;
	if (C->linked && card[0x301]) return;
	if (C->linked && !pages_linked()) { FAULT("queue %d: a frame, but the pages are not linked", q); return; }
	while (tx_waits(q) && !(slow.on && q < 4 && slow.in - slow.out >= 30)) {
		const u8 *bd, *d, *p; u8 head[40];
		if (C->linked) {
			u32 len = lnk_fetch(q, &txat[q], head, &p), at = nsent % 2048;
			if (!len || len > sizeof sent[0].d) { FAULT("queue %d: %u bytes", q, len); return; }
			txhw[q] = (txat[q] - txbase(q)) / 64;
			sentLook("frame", p, len);
			memcpy(sent[at].d, p, len); memcpy(sent[at].w, head, 40);
			d = head; w0len = len;
			goto taken;
		}
		bd = host_dma(R(txr[q].base) + txhw[q] * 16, 16);
		len = bd ? get_unaligned_le16(bd + 8) : 0;
		if (!host_master || !bd || get_unaligned_le16(bd) != C->tx_desc || !(d = host_dma(get_unaligned_le32(bd + 4), C->tx_desc)) || !len || !(p = host_dma(get_unaligned_le32(bd + 12), len))) {
			FAULT("queue %s: descriptor %u, %u bytes", txr[q].name, txhw[q], len);
			return;
		}
		txhw[q] = (txhw[q] + 1) % count;
		sentLook("descriptor", bd, 16); sentLook(q == 6 ? "command's head" : "frame's head", d, C->tx_desc);
		if (q == 6) sentKind("command", p, len, 0, 3); else sentLook("frame", p, len);
		memcpy(w, d, 40);
		if ((w[0] & 0xffff) != len || (w[0] >> 16 & 0xff) != (q == 6 ? 0 : C->tx_desc) || (get_unaligned_le16(bd + 2) & 0x7fff) != (len + C->tx_desc + 127) / 128 || len > sizeof sent[0].d)
			FAULT("queue %s: %08x %08x for %u bytes, %u units", txr[q].name, w[0], w[1], len, get_unaligned_le16(bd + 2));
		if (q == 6) {
			if (!running) FAULT("a command without firmware");
			n.h2c++;
			if (len >= 8 && p[0] == 1 && p[1] == 0xff && p[2] == 0x19) fw_scan(p, len);
			if (len >= 8 && p[0] == 1 && p[1] == 0xff && p[2] == 0xe && !hung) R(C->rf[0] + 4 * 8) = 0xabcde;	/* calibrated */
			continue;
		}
		memcpy(sent[nsent % 2048].d, p, len); memcpy(sent[nsent % 2048].w, w, 40);
		w0len = len;
	taken:;
		u32 at = nsent % 2048; memcpy(w, sent[at].w, 40);
		sent[at].q = (u8)q; sent[at].len = w0len; sent[at].rpt = w[2] >> 19 & 1;
		nsent++; n.frames++;
		if (sent[at].rpt) rep[nrep++ % 256] = (u8)w[6];
		if (slow.on && q < 4) {
			if (slow.in == slow.out) slow.due = rtw_os_now_ns() + slow.ms * 1000000ull;
			slow.q[slow.in++ % 64] = at;
		}
		if (slow.on && p[0] == 0xd0 && p[24] == 3 && p[25] == 0) slow_request(p);
	}
	if (!C->linked) R16(txr[q].idx + 2) = (u16)txhw[q];
	if (q == 6) R(0x10bc) |= 1u << 16; else if (!lose) R(0xb4) |= 1u << txr[q].irq;
	card_report();
}

/* the PCI Express side with the rings has power without the rest: the driver writes the addresses before it switches the card on */
static bool pcie(u32 a) { return a < 0x100 || (a >= 0x300 && a < 0x400) || (a >= 0x1320 && a < 0x1334); }
#define FUSE_OTHER 0x05a40000u
#define LDO25 R(C->id == 0xc822 ? 0x28 : 0x34)
#define LDO25_ON (C->id == 0xc822 ? 1u << 8 : 1u << 31)
static void reset_card(void)
{
	running = false; nrep = repout = 0; fws.on = false; old_at = 0; memset(page_known, 0, sizeof page_known);
	for (u32 a = 0; a < sizeof card; a += 4) if (!pcie(a)) R(a) = 0;
	R16(0x80) = 0;
}
static void card_wrote(u32 a, u32 old)
{
	if (C->linked && a >= 0x300 && a < 0x400) {
		if (a == 0x300) {
			u32 look = R(a) & 0xff;
			if (R(a) >> 20 & 1) FAULT("the 8723BE has no such bit: %08x", R(a));
			card[0x300] = 0;
			if (look & 1 << 4) lnk_page();
			for (int q = 0; q < 6; q++) if (look >> lnk[q].kick & 1) card_tx(q);
		} else if (a >= 0x308 && a <= 0x340) {
			if ((host_master && card[0x301] != 0xff) || a % 8) FAULT("ring address %x written while the card uses it", a);
			for (int q = 0; q < 6; q++) if (a == lnk[q].base) { txat[q] = R(a); txhw[q] = 0; }
			if (a == RXBASE) { rxat = R(a); rxhw = 0; }
		} else if (a >= 0x344 && a < 0x3f0 && a != 0x384) FAULT("the 8723BE has no register %x", a);
		return;
	}
	for (int q = 0; q < 7; q++)
		if (a == txr[q].idx) { R16(a + 2) = (u16)txhw[q]; card_tx(q); return; }
	for (int p = 0; p < 2; p++)
		if (a == C->sipi[p] && C->rf[p]) { R(C->rf[p] + (R(a) >> 20 & 0xff) * 4) = R(a) & 0xfffff; return; }
	switch (a) {
	case 0x04:
		if (R(a) >> 8 & 1) { if (!on) { reset_card(); on = true; R(0x30) = FUSE_OTHER; LDO25 |= LDO25_ON; } R(a) &= ~0x100u; }		/* on, and at once */
		if (R(a) >> 9 & 1) { on = false; reset_card(); R(a) &= ~0x200u; }			/* off */
		break;
	case 0x30:						/* the fuses: never the command that burns, never with the voltage on */
		if (R(a) >> 31 || (R(a) & 0x7ffc0000) != FUSE_OTHER || LDO25 & LDO25_ON) FAULT("fuse command %08x, voltage %x", R(a), LDO25 & LDO25_ON);
		break;
	case 0x00:
		if ((old ^ R(a)) >> 26 & 1) card_cpu(R(a) >> 26 & 1);
		break;
	case 0x80: if (running) R16(a) |= 0x8000; break;
	case 0xb4: case 0xbc: case 0x10bc: R(a) = old & ~R(a); break;		/* write one to clear */
	case 0x1cc: R(a) = old; break;
	case 0x1d0: case 0x1d4: case 0x1d8: case 0x1dc:			/* a mailbox (while answers are wrong, this one may be: "empty") */
		if (!running) FAULT("mailbox %u without firmware", (a - 0x1d0) / 4);
		if (R(0x1cc) >> (a - 0x1d0) / 4 & 1 && !lies) FAULT("mailbox %u written while it is full", (a - 0x1d0) / 4);
		n.boxes++;
		if (C->linked && (R(a) & 0xff) == 0x6d) card[0x1e7] = R(a) >> 8 & 1;		/* a calibration begins: the firmware agrees */
		R(0x1cc) |= 1u << (a - 0x1d0) / 4;
		break;
	case 0x200:						/* pages for each queue, and all of them free */
		if (C->old && R(a) >> 31) { R16(0x204) = R16(a); card[0x215] = card[0x214]; card[0x217] = card[0x216]; }
		break;
	case 0x204: if (C->old) R16(a) = (u16)old; else R(a) = (R(a) & ~0x8000u) | (old & ~R(a) & 0x8000); break;
	case 0x208: if (!C->old) R(a) &= ~1u; else R(a) = (R(a) & ~0x10000u) | (old & ~R(a) & 0x10000); break;
	case 0x224: if (!C->linked) R(a) &= ~0x10000u; break;		/* the 8723BE's pages are linked by hand */
	case 0x1e0: if (C->linked && R(a) >> 30 == 1) { page_next[R(a) >> 8 & 0xff] = (u8)R(a); page_known[R(a) >> 8 & 0xff] = on; R(a) &= 0x3fffffff; } break;
	case 0x22c: for (int i = 0; i < 5; i++) R16(0x232 + 4 * i) = R16(0x230 + 4 * i); break;
	case 0x380: if (R(a) >> 24 & 0x10) { R(a) &= ~0x10000000u; card_page(); } break;
	case 0x39c: for (int q = 0; q < 6; q++) { txhw[q] = 0; R(txr[q].idx) = 0; } rxhw = 0; R(RXIDX) = 0; R(a) = 0; break;
	case 0x300: if (R(a) >> 20 & 1) rxtag = 0; R(a) &= ~(1u << 20); break;
	case 0x1330: if (R(a) >> 8 & 1) txhw[6] = 0, R(0x132c) = 0; R(a) &= ~0x10100u; break;
	case 0x3b4: if ((R(a) & 0xfff) >= (R16(RXNUM) & 0xfff)) FAULT("receive: index %u", R(a) & 0xfff); R16(a + 2) = (u16)rxhw; card_report(); break;
	case 0x3f0: R(a) &= ~0x30000u; break;
	case 0x3f4: R(a) &= ~0x60u; break;
	case 0x670:
		if (R(a) >> 31) { if (R(a) >> 16 & 1) cam[R(a) & 0xff] = R(0x674); if (R(a) >> 30 & 1) memset(cam, 0, sizeof cam); n.cam++; R(a) &= 0x3fffffff; }
		break;
	case 0x1208: if (R(a) >> 31) card_copy(); break;
	case 0x1700:
		if (R(a) >> 24 == 0xc0) R(0x8f00 + (R(a) & 0xfc)) = R(0x1704); else R(0x1708) = R(0x8f00 + (R(a) & 0xfc));
		break;
	}
}

static void slow_step(void)
{
	u64 now = rtw_os_now_ns();
	for (; slow.in != slow.out && now >= slow.due; slow.due += slow.ms * 1000000ull) {
		const u8 *f = sent[slow.q[slow.out++ % 64]].d;
		u16 sn = get_unaligned_le16(f + 22) >> 4;
		if (f[0] == 0x88) { slow.gaps += slow.frames && sn != ((slow.last + 1) & 0xfff); slow.last = sn; slow.frames++; }
		for (int q = 0; q < 4; q++) if (tx_waits(q)) card_tx(q);
	}
	/* pages reserved and free: one less in the first class that has any, while something is left */
	bool some = slow.in != slow.out;
	if (C->old) { card[0x204] = card[0x200]; card[0x205] = card[0x201]; if (card[0x200]) card[0x204] -= some; else card[0x205] -= some; }
	else for (int i = 0; i < 5; i++) { R16(0x232 + 4 * i) = R16(0x230 + 4 * i) - (some && R16(0x230 + 4 * i)); some &= !R16(0x230 + 4 * i); }
}
static void *slow_air(void *x)
{
	while (slow.sending) { rtw_os_lock(); slow_step(); rtw_os_unlock(); usleep(20); }
	return x;
}

static u32 polled_at, polls, lie, ring_lies; static bool deaf_reg, two_radios;
static bool switch_off; static int switch_lie;		/* the RTL8723BE's pin with the machine's radio switch; so many wrong answers about it */
u32 host_mmio_read(const volatile void *p, int size)
{
	u32 a = (u32)((const volatile char *)p - host_bar), v;
	if (!host_locked())
		FAULT("read of %x without the lock", a);
	if (a >= (C->linked ? 0x4000 : BAR) || a % (u32)size) {	/* the 8723BE has 16 KB */
		FAULT("read of %d bytes at %x", size, a);
		return ~0u;
	}
	if (absent)						/* pulled out, or fallen off the bus */
		return ~0u >> (32 - 8 * size);
	if (lies && (!(++lie % lies) || a == 0x383))		/* one answer in LIES is wrong, and always the one about the ring's length */
		return (lie * 2654435761u ^ 0x5bd1e995u) >> (32 - 8 * size);
	if (ring_lies && a == RXBASE && !(++lie % ring_lies))	/* one answer in RING_LIES about the ring's place is wrong, all others are right */
		return 0x5bd1e995;
	if (deaf_reg && a == RXBASE)
		return 0;
	if (C->linked && a == 0x60 && size == 1) return (u32)(switch_lie > 0 && switch_lie-- ? switch_off : !switch_off) << 1;
	if ((a & ~3u) == polled_at) polls++; else polled_at = a & ~3u, polls = 0;
	if (!on && !pcie(a))
		return a == 0x100 ? 0xea : 0xeaeaeaeau >> (32 - 8 * size);
	switch (a & ~3u) {
	case 0x04: R(4) |= 1u << 17; break;					/* the clock is there */
	case 0x80: if (C->old && (R(0x80) & 1) && old_at + 32 == fwlen && fw_fault != 1 && fw_fault != 3) R(0x80) |= 4; break;	/* all there */
	case 0x30: R(0x30) = (R(0x30) & ~0xffu) | 1u << 31 | efuse[(R(0x30) >> 8 & 0x3ff) % C->efuse_size]; break;
	case 0x1cc: if (running && !hung && polls > 1) R(0x1cc) = 0; break;
	case 0x1700: R(0x1700) |= 1u << 29; break;
	}
	v = 0;
	memcpy(&v, card + a, (size_t)size);
	if (a == 0x3b4 && size == 4 && index_lie) { v = (v & 0xffff) | (index_lie & 0xfff) << 16; index_lie = 0; }
	return v;
}
void host_mmio_write(volatile void *p, int size, u32 v)
{
	u32 a = (u32)((volatile char *)p - host_bar), old;
	if (!host_locked())
		FAULT("write of %x without the lock", a);
	if (a >= (C->linked ? 0x4000 : BAR) || a % (u32)size) {	/* the 8723BE has 16 KB */
		FAULT("write of %d bytes at %x", size, a);
		return;
	}
	if (absent)
		return;
	if (!on && !pcie(a))
		return;
	if (C->old && a >= 0x1000 && a < 0x2000 && R(0x80) & 1) {	/* the processor's memory, a page at a time, in order */
		u32 to = (R(0x80) >> 16 & 7) * 0x1000 + a - 0x1000;
		if (to != old_at) FAULT("firmware: %u bytes to %x, expected at %x", size, to, old_at);
		memcpy(fwmem[0] + to, &v, (size_t)size); old_at = to + (u32)size; n.fw_bytes += (u32)size;
		return;
	}
	old = R(a & ~3u);
	memcpy(card + a, &v, (size_t)size);
	if (C->old && (a & ~3u) == 0x80 && R(0x80) & 1) { R(0x80) &= ~4u; if (!(old & 1)) old_at = 0; }	/* bit 2 is the card's word */
	card_wrote(a & ~3u, old);
}

/* the air fills the ring during a start, before the driver can fetch frames; and the interrupt thread's look every 100 ms falls into it */
static bool early; static u32 early_frames;
static void frames_early(void)
{
	static const u8 f[40] = { 0x80, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	if (!early || !running || !(R(0x100) & 2) || !host_master || R(0xb0)) return;
	early = false;
	while (card_rx(0, 0, 0, 0, f, sizeof f)) early_frames++;
	rtw_lnx_interrupt(1);
}
/* the news of a frame got lost, whatever the way, and then the ring ran full */
static void ring_ran_full(void)
{
	static const u8 f[40] = { 0x80, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	rtw_os_lock();
	while (card_rx(0, 0, 0, 0, f, sizeof f)) {}
	R(0xb4) &= ~1u;
	rtw_os_unlock();
}
/* as the look every 100 ms does. How many frames wait after it */
static u32 frames_wait(void)
{
	u32 left = 0;
	for (int i = 0; i < 20; i++) {
		rtw_os_lock();
		for (int r = rtw_lnx_interrupt(1); r & RTW_LNX_MORE;) { rtw_os_unlock(); rtw_os_lock(); r = rtw_lnx_interrupt(0); }
		left = rx_left();
		rtw_os_unlock();
		if (!left) break;
		usleep(1000);
	}
	return left;
}

/* the interrupt thread, as in rtw89_xnu.cpp */
static void *irq_thread_main(void *x)
{
	for (;;) {
		rtw_os_lock();
		frames_early();
		bool line = irq_line();
		if (line || host_kicked) {
			int r;
			host_kicked = 0;
			n.irqs += line;
			r = rtw_lnx_interrupt(line);
			int again = 0;			/* (512 places in the ring, 64 frames a time) */
			while (r & RTW_LNX_MORE && ++again < 10000) { rtw_os_unlock(); rtw_os_lock(); r = rtw_lnx_interrupt(0); }
			if (again == 10000) { printf("FAIL the interrupt thread does not come to an end%s\n", absent ? ", the card is gone" : ""); exit(1); }
		}
		rtw_os_unlock();
		usleep(20);
	}
	return x;
}

/* ---- the tests ---- */
static volatile u32 scan_ends; static int scan_error;
static void ev_scan(void *c, int e) { scan_error = e; scan_ends++; }
static volatile u32 rx_got; static u32 rx_wrong, rx_next;
static void ev_data(void *c, const u8 eth[14], const u8 *p, size_t len)
{
	u32 i = len >= 4 ? get_unaligned_le32(p) : ~0u;
	bool good = i == rx_next && len == 4 + i % 1500;
	for (size_t k = 4; k < len; k++) good &= p[k] == (u8)(i * 7 + k);
	rx_wrong += !good; rx_next = i + 1; rx_got++;
}
static volatile u32 mgmt_seen; static u32 mgmt_channels;
static void ev_mgmt(void *c, const u8 *f, size_t len, int sig, int ch) { mgmt_seen++; if (ch == 36) mgmt_channels |= 1; }
static volatile u32 died; static void ev_fatal(void *c) { died++; }
static volatile int space; static void ev_space(void *c) { space = 1; }
static u32 lost; static void ev_lost(void *c) { lost++; }
static const struct rtw_sta_events ev = { .scan_done = ev_scan, .beacon_loss = ev_lost, .mgmt = ev_mgmt, .data = ev_data, .tx_space = ev_space, .fatal = ev_fatal };

static void efuse_put(u32 *o, u32 at, const u8 *p, u32 len)
{
	for (u32 k = at / 8; k <= (at + len - 1) / 8; k++) {
		u32 en = 0;
		for (u32 w = 0; w < 4; w++) if (k * 8 + w * 2 + 1 >= at && k * 8 + w * 2 < at + len) en |= 1u << w;
		efuse[(*o)++] = (u8)(0x0f | (k & 7) << 5); efuse[(*o)++] = (u8)((k >> 3) << 4 | (~en & 15));
		for (u32 i = 0; i < 8; i++) if (en >> i / 2 & 1) { efuse[*o] = k * 8 + i >= at && k * 8 + i < at + len ? p[k * 8 + i - at] : 0xff; (*o)++; }
	}
}
static const u8 mymac[6] = { 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56 };
static void make_efuse(void)
{
	u32 o = 0;
	memset(efuse, 0xff, sizeof efuse);
	if (C->linked) efuse_put(&o, 0, (const u8[]){ 0x29, 0x81 }, 2);
	efuse_put(&o, C->rfe_at, &C->rfe, 1);
	efuse_put(&o, C->mac_at, mymac, 6);
}
struct ieee80211_sta *rtw88_station(void);
static int probe(void)
{
	on = false; memset(card, 0, sizeof card); reset_card(); memset(txat, 0, sizeof txat); rxat = 0; memset(txhw, 0, sizeof txhw); rxhw = 0;
	R(0xf0) = 1u << 12 | (u32)two_radios << 27; R(0x04) = 1u << 17;
	return rtw_sta_probe(NULL, 0x10ec, C->id, 0x10ec, C->id, &ev, NULL);
}

/* the card may use the bus only while its rings are memory of ours: switched on behind them, off before they go */
extern struct _IO_FILE *stdout; void setlinebuf(struct _IO_FILE *);
static unsigned master_on, master_off, waiting;		/* frames the card had not fetched when it lost the bus */
static void on_master(int m)
{
	m ? master_on++ : master_off++;
	for (int i = 0; i < 8 && (m || R(RXBASE)); i++) {		/* (they are in before the card has power) */
		if (i == 6 && C->old) continue;
		u32 base = i == 7 ? RXBASE : C->linked ? lnk[i].base : txr[i].base;
		if (!host_dma(R(base), 8)) { bad++; printf("FAIL: bus mastering %s, ring 0x%x is no memory of ours\n", m ? "on" : "off too late", base); return; }
		if (i >= 6 || m) continue;
		if (C->linked) {
			u32 at = txat[i];
			for (const u8 *d; (d = host_dma(at, 64)) && get_unaligned_le32(d) >> 31; at = get_unaligned_le32(d + 48)) {
				waiting++;
				if (!host_dma(get_unaligned_le32(d + 40), get_unaligned_le16(d + 28))) { bad++; printf("FAIL: bus mastering off too late, a frame of queue %s is gone\n", txr[i].name); return; }
			}
			continue;
		}
		for (u32 at = txhw[i], host = R16(txr[i].idx) & 0xfff, count = R16(txr[i].num) & 0xfff; at != host && host < count; at = (at + 1) % count) {
			const u8 *bd = host_dma(R(base) + at * 16, 16);
			waiting++;
			if (!bd || !host_dma(get_unaligned_le32(bd + 12), get_unaligned_le16(bd + 8))) { bad++; printf("FAIL: bus mastering off too late, a frame of queue %s is gone\n", txr[i].name); return; }
		}
	}
}
static void gone(int line)
{
	rtw_os_lock();
	bool ok = rtw_skb_outstanding() == 0;
	rtw_skb_free_all();
	ok &= host_dma_blocks == 0 && !host_master;
	if (!ok) printf("  left behind: %u packets, %u blocks, bus %d\n", rtw_skb_outstanding(), host_dma_blocks, host_master);
	rtw_os_unlock();
	checks++;
	if (!ok) { bad++; printf("FAIL line %d: something was not given back\n", line); }
}

static void test_download(void)
{
	int k = 1, r = -1, survived = 0;
	host_quiet = 1;
	for (fw_fault = 1; fw_fault <= 3; fw_fault++) {
		host_awaits = C->fw; host_heard = 0;
		r = probe(); OK(r < 0);
		OK(host_heard == 1);				/* one line that names the file */
		if (!r) rtw_sta_remove();
		gone(__LINE__);
	}
	fw_fault = 0;
	for (; k < 2000; k++) {					/* no memory for the first, second, ... ring or buffer */
		host_dma_fail = k; r = probe();
		if (r == 0) { survived++; rtw_sta_remove(); }
		gone(__LINE__);
		if (host_dma_fail) break;
		if (k > 30 && k < 500) k += 37;
	}
	host_dma_fail = 0;
	OK(r == 0 && k > 10); OK(survived == 1);
	printf("  probe needs %d blocks of memory; without one it fails cleanly\n", k - 1);
	host_quiet = 0; memset(&n, 0, sizeof n);
	OK(probe() == 0); OK(n.downloads == 1 && n.fw_bytes == fwlen - (C->old ? 32 : 64)); OK(!faults);
	printf("  firmware: %u bytes in %u pages\n", n.fw_bytes, n.pages);
}

static u8 ap[6] = { 2, 0, 0, 0, 0, 1 };
static u8 beacon[24 + 12 + 36] = { 0x80, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 1,
	[36] = 1, 8, 0x8c, 18, 0x98, 36, 0xb0, 72, 96, 108, 221, 24, 0, 0x50, 0xf2, 2, 1, 1, 0, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 94, 0, 0x62, 0x32, 47, 0 };

/* the driver's own word that a ring is full (the linker sends the call by here) */
static bool ring_full;
void __real_ieee80211_stop_queue(struct ieee80211_hw *hw, int ac);
void __wrap_ieee80211_stop_queue(struct ieee80211_hw *hw, int ac) { ring_full = true; __real_ieee80211_stop_queue(hw, ac); }
static u32 numbered(u8 *eth, u32 i)
{
	const u32 len = 60 + i % 1455;
	put_unaligned_le32(i, eth + 40);
	for (u32 k = 44; k < len; k++) eth[k] = (u8)(i + k);
	return len;
}
static void test_transmit(void)
{
	u8 eth[1514] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	u32 from = nsent, next = 0, unread = 0, busy = 0; u64 last_pn = 0;
	u32 left = 0, waited = 0;
	/* to the last frame, and without the look every second, which would hide that the queue had stopped. That it does stop: the card
	 * reports nothing until the driver says that the ring is full, and may have as many frames as it holds. No room at the station alone
	 * doesn't mean that: on a busy PC it's there before the driver's thread gets a turn, and so it is here, every time */
	bool full = false; u32 i = 0;
	rtw_os_lock(); lose = true; ring_full = false; S.meter.limit = S.meter.most;
	while (i < 6000 && !tx_eth(eth, numbered(eth, i))) i++;
	rtw_os_unlock();
	for (; i < 6000 || from != nsent || (left && waited < 10000); ) {
		if (i < 6000) {
			int r = rtw_sta_tx(eth, numbered(eth, i));
			if (r == -EBUSY && lose && ring_full) { rtw_os_lock(); full = S.in_flight > 200; lose = false; for (int q = 0; q < 4; q++) R(0xb4) |= 1u << txr[q].irq; rtw_os_unlock(); }
			if (r == 0) { i++; busy = 0; } else if (r == -EBUSY && busy++ < 200000) usleep(50); else { OK(!"stuck"); printf("  after %u frames, %u on the air: %d\n", i, nsent, r); return; }
		}
		rtw_os_lock();
		for (; from != nsent; from++) {
			const u8 *d = sent[from % 2048].d; const u32 *w = sent[from % 2048].w;
			if (nsent - from > 2048) { unread++; continue; }
			if (d[0] != 0x88 || (d[4] & 1)) continue;
			/* header, CCMP header made by the host with a number that grows, data; no MIC, the card is told to make it */
			u32 l = 60 + next % 1455;
			u64 pn = d[26] | (u64)d[27] << 8 | (u64)get_unaligned_le32(d + 30) << 16;
			bool ok = sent[from % 2048].len == 26 + 8 + 8 + l - 14 && get_unaligned_le32(d + 26 + 8 + 8 + 26) == next && (d[1] & 0x40) && d[29] == 0x20;
			for (u32 k = 44; ok && k < l; k++) ok = d[26 + 8 + 8 - 14 + k] == (u8)(next + k);
			ok &= pn > last_pn && pn <= last_pn + 3 && (w[1] >> 22 & 3) == 3; last_pn = pn;
			if (!ok) { OK(!"frame out of order or damaged"); printf("  frame %u: %u, %u bytes, w1 %08x\n", next, get_unaligned_le32(d + 68), sent[from % 2048].len, w[1]); rtw_os_unlock(); return; }
			next++;
		}
		left = S.queued + S.in_flight;
		rtw_os_unlock();
		if (i == 6000) { usleep(2000); waited++; }
	}
	OK(next == 6000 && !unread && !left && full);
	if (left || unread) printf("  %u frames left after %u ms, %u not looked at\n", left, waited * 2, unread);
	printf("  %u data frames out in order, %u ms after the last one was given, %u interrupts\n", next, waited * 2, n.irqs);
	bool idle = false;
	for (int k = 0; k < 20000 && !idle; k++) { rtw_os_lock(); idle = rtw_tx_idle(S.hw); rtw_os_unlock(); usleep(100); }
	OK(idle);
}

/* one wrong bit in the number of a frame, too often for the counter to be put back (ccmp_replay.h): all that comes after it counts as
 * sent before, and nothing but a new key ends that. rtw_sta_numbers_lost() has to say so, once, and not for a few old frames */
static bool feed;
static void *air(void *x);
/* one frame comes in, and the driver's thread has looked at it (how long that takes on a busy PC is not the question here) */
static u64 looked_at(void) { rtw_os_lock(); u64 k = rx_got + S.st.rx_replayed + S.st.rx_twice; rtw_os_unlock(); return k; }
static void comes_in(u8 *f)
{
	u64 before = looked_at(); u32 ms = 0;
	rtw_os_lock(); OK(card_rx(4u << 20, 0, 0, 4, f, 42 + 50 + 8 + 4)); rtw_os_unlock();
	while (looked_at() == before && ms++ < 20000) usleep(1000);
	OK(looked_at() == before + 1);
}
static void numbers_go_wrong(u8 *f, u32 pn)
{
	static const u8 key[16] = { 7, 7, 1, 2, 3 };
	unsigned long t; u32 got = rx_got, seconds = 0;
	feed = true; pthread_create(&t, NULL, air, NULL);	/* its beacons go on */
	for (int bad = 0; bad <= 9; bad++)
		for (int k = 0; k < (bad == 9 ? 60 : 5); k++) {
			bool wrong = bad < 9 && !k; u64 at = ++pn | (wrong ? 1ull << (30 + bad) : 0);
			put_unaligned_le16((u16)(pn << 4), f + 22); f[26] = (u8)at; f[27] = (u8)(at >> 8); f[29] = 0x20; put_unaligned_le32((u32)(at >> 16), f + 30);
			comes_in(f);
			if (bad == 9 && k == 7) { for (int s = 0; s < 8; s++) rtw_sta_poll(); OK(!rtw_sta_numbers_lost()); }	/* twelve refused: too few */
		}
	usleep(5000); got = rx_got - got;
	for (int s = 0; s < 20; s++) rtw_sta_poll();		/* nothing comes in any more: nothing is lost either */
	OK(!rtw_sta_numbers_lost());
	while (seconds < 20 && !rtw_sta_numbers_lost()) {	/* the genuine frames go on, one a second */
		pn++; put_unaligned_le16((u16)(pn << 4), f + 22); f[26] = (u8)pn; f[27] = (u8)(pn >> 8); put_unaligned_le32(pn >> 16, f + 30);
		comes_in(f); rtw_sta_poll(); seconds++;
	}
	printf("  wrong bits in packet numbers: %u of 105 frames taken, said to be lost after %u s\n", got, seconds);
	OK(got < 60); OK(seconds == 4 || seconds == 5);	/* (the frames before count as one second, if they were enough) */ OK(!rtw_sta_numbers_lost());
	feed = false; usleep(2000);
	OK(rtw_sta_set_key(1, 0, key, NULL) == 0);
}

static void test_receive(void)
{
	u8 f[1640] = { 0x88, 0x42, 0, 0, 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 9 };
	u32 i = 0, full = 0;
	f[29] = 0x20; memcpy(f + 34, "\xaa\xaa\x03\0\0\0\x08\0", 8);
	rx_next = rx_got = rx_wrong = 0;
	while (i < 5000) {					/* bursts larger than the ring of 512 */
		rtw_os_lock();
		for (u32 k = 0; k < 700 && i < 5000; k++) {
			u32 len = 4 + i % 1500;
			put_unaligned_le16((u16)(i << 4), f + 22);
			f[26] = (u8)(i + 1); f[27] = (u8)((i + 1) >> 8);
			put_unaligned_le32(i, f + 42);
			for (u32 b = 4; b < len; b++) f[42 + b] = (u8)(i * 7 + b);
			if (!card_rx(4u << 20, 0, 0, 4, f, 42 + len + 8 + 4)) { full++; break; }	/* decrypted, with MIC and checksum */
			i++;
		}
		rtw_os_unlock();
		usleep(100);
	}
	for (int k = 0; k < 30000 && rx_got < 5000; k++) usleep(100);
	OK(rx_got == 5000); OK(rx_wrong == 0 && full);
	/* to us alone but under a group key, with a high number: refused, and what comes under our own key still does */
	for (u32 k = 1; k < 24; k++) {
		bool own = k > 3; u32 pn = own ? i + 1 : 0x7fffff00 + k, len = 4 + i % 1500;
		put_unaligned_le16((u16)(i << 4), f + 22); f[26] = (u8)pn; f[27] = (u8)(pn >> 8); f[29] = own ? 0x20 : (u8)(0x20 | k << 6); put_unaligned_le32(pn >> 16, f + 30);
		put_unaligned_le32(i, f + 42); for (u32 b = 4; b < len; b++) f[42 + b] = (u8)(i * 7 + b);
		rtw_os_lock(); OK(card_rx(4u << 20, 0, 0, 4, f, 42 + len + 8 + 4)); rtw_os_unlock(); i += own; usleep(own ? 500 : 20000);
		if (k == 3) OK(rx_got == 5000);
	}
	for (int k = 0; k < 3000 && rx_got < 5020; k++) usleep(100);
	if (rx_got != 5020) printf("  frames to us under the group key: %u frames instead of 5020\n", rx_got);
	OK(rx_got == 5020 && rx_wrong == 0);
	printf("  %u frames in, %u wrong, the ring was full %u times\n", rx_got, rx_wrong, n.rx_full);
	numbers_go_wrong(f, i);
}

/* one wrong answer about the card's place in the ring: we go ahead of the card, once round the ring through frames we have had. Under a new
 * key they'd count as new, with high numbers, and shut out all that comes after them */
static void old_frames_again(u8 *f)
{
	static const u8 key[16] = { 7, 7, 1, 2, 3 };
	u32 i = 0, had, full = 0;
	if (C->linked) return;				/* it has no index that could be read wrong */
	OK(rtw_sta_set_key(1, 0, key, NULL) == 0); rtw_os_lock(); had = rx_got; index_lie = 0x1000 | (rxhw + 300) % 512; R(0xb4) |= 1; rtw_os_unlock();
	for (int k = 0; k < 2000 && index_lie; k++) usleep(100);
	OK(!index_lie); usleep(20000);
	if (rx_got != had) printf("  %u old frames taken once more\n", rx_got - had);
	OK(rx_got == had); rx_next = 0; rx_wrong = 0;
	for (; i < 1200; i++) {
		u32 len = 4 + i % 1500;
		put_unaligned_le16((u16)(i << 4), f + 22); f[26] = (u8)(i + 1); f[27] = (u8)((i + 1) >> 8); f[29] = 0x20; put_unaligned_le32(0, f + 30);
		put_unaligned_le32(i, f + 42); for (u32 b = 4; b < len; b++) f[42 + b] = (u8)(i * 7 + b);
		rtw_os_lock(); bool in = card_rx(4u << 20, 0, 0, 4, f, 42 + len + 8 + 4); rtw_os_unlock();
		if (!in) { if (++full > 20000) break; i--; usleep(100); }
	}
	usleep(20000);
	if (rx_got != had + 1200 || rx_wrong) printf("  after it %u of 1200 new frames, %u wrong\n", rx_got - had, rx_wrong);
	OK(rx_got == had + 1200 && !rx_wrong);
	OK(rtw_sta_set_key(1, 0, key, NULL) == 0);
}

static bool silent;
static void *air(void *x)					/* a beacon from time to time */
{
	while (feed) {
		rtw_os_lock();
		u8 b[sizeof beacon + 4] = { 0 }; memcpy(b, beacon, sizeof beacon);
		if (!silent) card_rx(0, 0, 0, 4, b, sizeof b);
		fw_scan_step();
		rtw_os_unlock();
		usleep(300);
	}
	return x;
}
static void test_scan(bool joined)
{
	struct rtw_sta_scan all = { 0 };
	unsigned long t; u32 from = nsent, probes = 0, nulls[2] = { 0 };
	feed = true; pthread_create(&t, NULL, air, NULL);
	scan_ends = 0; mgmt_seen = mgmt_channels = 0;
	OK(rtw_sta_scan(&all) == 0);
	for (int i = 0; i < 100000 && !scan_ends; i++) usleep(100);
	feed = false; usleep(2000);
	OK(scan_ends == 1 && scan_error == 0); OK(mgmt_seen > 0);
	for (; from != nsent; from++) {
		const u8 *d = sent[from % 2048].d;
		probes += d[0] == 0x40;
		if (d[0] == 0x48 || d[0] == 0xc8) nulls[d[1] >> 4 & 1]++;
	}
	OK(probes >= 11 && probes < 40);
	if (joined && !fws.used) OK(nulls[1] >= 1 && nulls[0] >= 1);	/* told the access point: away, back again */
	printf("  a scan%s: %u probe requests, %u beacons passed on\n", joined ? " while joined" : "", probes, mgmt_seen);
	scan_ends = 0;						/* called off in the middle */
	OK(rtw_sta_scan(&all) == 0); usleep(1000); rtw_sta_scan_abort();
	for (int i = 0; i < 40000 && !scan_ends; i++) usleep(50);
	OK(scan_ends == 1 && scan_error == -ECANCELED);
}

static void a_second(void) { rtw_os_lock(); rtw_os_delay_us(1000000); rtw_os_unlock(); usleep(3000); rtw_sta_poll(); }
/* Some answers of the card are wrong for 30 s, while it scans and pages are written into it: the ring keeps its length, and
 * once the answers are right again the driver wants a new start. Not before that, not for one wrong answer, and not for a
 * register that never tells what was written. Rare wrong answers leave many a look right by chance: that is not right again */
static u32 until_wanted(void) { u32 s = 0; for (; s < 60 && !rtw_sta_start_anew(); s++) a_second(); return s; }
static void test_wrong_answers(void)
{
	struct rtw_sta_scan all = { 0 };
	u32 seconds, len = R16(RXNUM) & 0xfff, longer = 0;
	for (int i = 0; i < 20; i++) a_second();
	OK(!rtw_sta_start_anew());
	deaf_reg = true; for (int i = 0; i < 20; i++) a_second();
	deaf_reg = false; OK(until_wanted() == 60);		/* a start that is wanted comes after 6 to 14 s: 8 were too few to see it */
	host_quiet = 1;
	lie = 0; lies = 23; for (int i = 0; i < 30; i++) {	/* some of the 32 of every look */
		if (!(i % 6)) { scan_ends = 0; rtw_sta_scan(&all); }
		a_second(); longer += (R16(RXNUM) & 0xfff) != len;
	}
	OK(!rtw_sta_start_anew());
	lies = 0; ring_lies = 200; { u32 early = 0; for (int i = 0; i < 200; i++) { a_second(); early += rtw_sta_start_anew(); } OK(!early); }
	ring_lies = 0; seconds = until_wanted();
	lies = 23; for (int i = 0; i < 4; i++) a_second();
	OK(!rtw_sta_start_anew());				/* wrong again before anybody did it: not now */
	lies = 0; { u32 again = until_wanted(); OK(again >= 6 && again <= 14); }
	host_quiet = 0;
	OK(seconds >= 1 && seconds <= 14); OK(!longer);	/* (the last of the short looks may have been right by chance) */
	printf("  wrong answers for 30 s: a new start wanted %u s after them; the ring's length was wrong %u times\n", seconds, longer);
	rtw_sta_scan_abort(); usleep(20000);
}

/* the card sends, but its interrupts get lost: the look every second finds that out */
static void test_interrupts_lost(void)
{
	u8 eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	u32 out, seconds = 0;
	lose = true;
	for (int i = 0; i < 20; i++) rtw_sta_tx(eth, 60);
	usleep(5000);
	rtw_os_lock(); out = S.in_flight; rtw_os_unlock();
	OK(out > 0);						/* else this shows nothing */
	for (; S.in_flight && seconds < 20; seconds++) { rtw_os_lock(); rtw_os_delay_us(1000000); rtw_os_unlock(); usleep(3000); rtw_sta_poll(); }
	printf("  %u frames sent without an interrupt, back after %u looks\n", out, seconds);
	OK(S.in_flight == 0 && seconds <= 5 && !died);
	lose = false;
}

/* the card has finished a place, and its word for it never reaches memory: the next place tells that it is past it */
static void test_places_lost(void)
{
	u8 b[sizeof beacon + 4] = { 0 }, eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	u32 seconds = 0, seen = mgmt_seen, out;
	if (!C->linked) return;
	memcpy(b, beacon, sizeof beacon);
	rtw_os_lock(); forget_rx = 1; for (int i = 0; i < 11; i++) OK(card_rx(0, 0, 0, 4, b, sizeof b)); rtw_os_unlock();
	usleep(20000); OK(!forget_rx && mgmt_seen == seen + 10 && !rx_left());
	rtw_os_lock(); forget_tx = 1; rtw_os_unlock();
	for (int i = 0; i < 20; i++) rtw_sta_tx(eth, 60);
	usleep(20000); rtw_os_lock(); out = S.in_flight; rtw_os_unlock(); OK(!forget_tx);
	for (seconds = 0; S.in_flight && seconds < 20; seconds++) a_second();
	OK(!S.in_flight && seconds < 5 && !died); printf("  places never reported done: %u sent frames waited, for %u looks\n", out, seconds);
}

static void second(void) { rtw_os_lock(); rtw_os_delay_us(1000000); rtw_os_unlock(); usleep(3000); rtw_sta_poll(); }
static void second_with_beacon(void) { u32 m = mgmt_seen; for (int i = 0; i < 100000 && mgmt_seen == m; i++) usleep(100); second(); }
/* The access point loses its power and says nothing. A firmware that watches the beacons itself reports it, and gets
 * more time for it (the made-up one never does, as one that lost its state); for all others the station code has to notice */
#include "../rtw89/stand.h"
void rtw88_command_taken(bool taken);
static void commands_unanswered(void) { for (int i = 0; i < 5; i++) rtw88_command_taken(false); }
static void commands_answered(void) { rtw88_command_taken(true); }
static void test_ap_silent(void)
{
	struct rtw_sta_scan all = { 0 };
	unsigned long t; u32 seconds = 0;
	bool own = S.vif->driver_flags & IEEE80211_VIF_BEACON_FILTER;
	test_stand(commands_unanswered, commands_answered, 9);
	silent = false; feed = true; pthread_create(&t, NULL, air, NULL);
	lost = 0;
	for (int i = 0; i < 20; i++) second_with_beacon();
	OK(!lost);						/* it is there */
	silent = true; usleep(20000);
	for (; !lost && seconds < 60; seconds++) second();
	OK(lost == 1 && seconds >= (own ? 28 : 3) && seconds <= (own ? 32 : 7));
	printf("  an access point without power: %s after %u s\n", lost ? "noticed" : "NOT noticed", seconds);
	for (int i = 0; i < (own ? 35 : 10); i++) second();
	OK(lost >= 2);				/* and said again */
	lost = 0; scan_ends = 0;				/* on other channels nobody can hear it */
	OK(rtw_sta_scan(&all) == 0);
	for (int i = 0; i < 30 && !scan_ends; i++) { rtw_os_lock(); if (S.scanning) for (int k = 0; k < 2; k++) listen_for_ap(); rtw_os_unlock(); usleep(500); }
	OK(!lost);
	silent = false;
	for (int i = 0; i < 100000 && !scan_ends; i++) usleep(100);
	OK(scan_ends == 1); lost = 0;
	for (int i = 0; i < 10; i++) second_with_beacon();
	OK(!lost);						/* it is back */
	feed = false; usleep(2000);
}

static void slow_send(u32 frames, u64 for_ns)
{
	static u8 eth[1514] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	u64 end = rtw_os_now_ns() + for_ns;
	for (u32 i = 0; i < frames && rtw_os_now_ns() < end; ) if (!rtw_sta_tx(eth, 1514)) i++; else { usleep(50); rtw_os_lock(); rtw_os_delay_us(1000); rtw_os_unlock(); }
}
static void slow_empty(void)
{
	for (int i = 0; i < 40000; i++) {
		rtw_os_lock(); bool left = S.queued + S.in_flight || slow.in != slow.out; rtw_os_delay_us(1000); rtw_os_unlock();
		if (!left) return;
		usleep(50);
	}
	OK(!"what waited is never sent"); printf("  %u waiting, %u in flight\n", S.queued, S.in_flight);
}
/* a block ack session begins on a slow link, 30 frames on their way: none of them may be left behind it */
static void test_session(void)
{
	unsigned long t; u32 asked = 0; u64 last = 0, since;
	memset(&slow, 0, sizeof slow);
	slow.on = slow.sending = true; slow.ms = 60;		/* too slow: they take 1.8 seconds, nobody waits that long */
	pthread_create(&t, NULL, slow_air, NULL);
	/* it is full before the first session is asked for */
	rtw_os_lock(); S.tx_ba[0].late = last = rtw_os_now_ns(); rtw_os_unlock();
	for (int i = 0; i < 400 && slow.in - slow.out < 28; i++) slow_send(20, 50000000);
	since = rtw_os_now_ns();
	for (int i = 0; i < 400; i++) {
		slow_send(20, 50000000);
		rtw_os_lock(); if (S.tx_ba[0].late != last) { last = S.tx_ba[0].late; asked++; } rtw_os_unlock();
	}
	since = (rtw_os_now_ns() - since) / NSEC_PER_SEC;
	printf("  a link much too slow: no session, tried %u times in %u s, %u requests, %u frames sent\n", asked, (u32)since, slow.sessions, slow.frames);
	OK(!slow.old && !slow.sessions && slow.in - slow.out > 20 && asked && asked <= since / 5 + 1);
	slow.ms = 8;						/* 240 ms, and as much again in the ring */
	for (int i = 0; i < 400 && S.tx_ba[0].state != BA_ON; i++) slow_send(20, 100000000);
	OK(S.tx_ba[0].state == BA_ON);
	slow_send(200, 20ull * NSEC_PER_SEC); slow_empty();
	OK(slow.sessions == 1 && !slow.old && !slow.gaps && slow.frames > 200);
	printf("  a slow link: %u session, %u frames, %u from before it came too late, %u gaps\n", slow.sessions, slow.frames, slow.old, slow.gaps);
	slow.sending = false; usleep(2000); rtw_os_lock(); slow.on = false; rtw_os_unlock();
}

static void test_hang(void)
{
	OK(!died);
	for (int i = 0; i < 30; i++) { rtw_os_lock(); rtw_os_delay_us(1000000); rtw_os_unlock(); usleep(3000); rtw_sta_poll(); }
	OK(!died);						/* it answers all the time */
	hung = true; host_quiet = 1;
	for (int i = 0; i < 60 && !died; i++) { rtw_os_lock(); rtw_os_delay_us(1000000); rtw_os_unlock(); usleep(3000); rtw_sta_poll(); }
	host_quiet = 0;
	OK(died == 1);
	hung = false;
}
/* the firmware answers, the rings stand still: the station code gives up by itself, without asking the driver */
static void test_stuck(void)
{
	u8 eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	stuck = true; host_quiet = 1;
	for (int i = 0; i < 60 && !died; i++) { rtw_sta_tx(eth, 60); rtw_os_lock(); rtw_os_delay_us(1000000); rtw_os_unlock(); usleep(3000); rtw_sta_poll(); }
	host_quiet = 0;
	OK(died == 1);
}

int main(void)
{
	struct rtw_sta_bss b = { .channel = 36, .beacon_int = 100, .capability = 1, .ies = beacon + 36, .ies_len = 36 };
	static const u8 key[16] = { 7, 7, 1, 2, 3 }, gtk[16] = { 9 }, rsc[6] = { 0 };
	unsigned long t; int r; u32 before_gone;
	const char *want = getenv("CHIP");
	host_fw_dir = getenv("RTW88_FW");
	if (!host_fw_dir) { printf("rtw88: no RTW88_FW, nothing tested\n"); return 2; }
	for (unsigned i = 0; want && i < ARRAY_SIZE(chips); i++) if (!strcmp(chips[i].name, want)) C = &chips[i];
	if (rtw_os_firmware(C->fw, &fwfile, &fwlen)) { printf("no %s\n", C->fw); return 1; }
	if (C->id == 0xb822 || C->id == 0xc821) beacon[0] = 0x80;
	setlinebuf(stdout);					/* a test that hangs has said why */
	make_efuse(); host_on_master = on_master;
	rtw_lnx_start(); host_threads();
	pthread_create(&t, NULL, irq_thread_main, NULL);
	test_download();
	if (!S.hw) { printf("rtw88 %s: not found, last word: %s; register %x, %u times\n", C->name, host_last, polled_at, polls); exit(1); }
	{ u8 mac[6]; char fw[32]; unsigned bands; rtw_sta_info(mac, fw, &bands); OK(!memcmp(mac, mymac, 6)); printf("  firmware %s, bands %u\n", fw, bands); }
	if (C->old) { b.channel = 1; }
	for (int round = 0; round < 6; round++) {
		died = 0;
		if (round == 1) {				/* a start that fails leaves the bus alone */
			fw_fault = 1; host_quiet = 1;
			OK(rtw_sta_start(NULL) < 0); OK(!host_master);
			fw_fault = 0; host_quiet = 0;
		}
		if (round == 1) { lie = 0; ring_lies = 200; }
		early = round == 2; early_frames = 0;
		r = rtw_sta_start(NULL);
		if (r) printf("  start: %d; last register %x, %u times; last word: %s", r, polled_at, polls, host_last);
		OK(r == 0);
		if (r) break;
		if (round == 2) {
			u32 left = frames_wait();
			printf("  %u frames came during the start, %u of them wait for ever\n", early_frames, left);
			OK(!early && early_frames > 100); OK(left == 0);
			ring_ran_full(); left = frames_wait();
			printf("  the ring ran full without a word: %u frames wait for ever\n", left); OK(left == 0);
		}
		OK(!(LDO25 & LDO25_ON));			/* the voltage for the fuses goes off at every start */
		if (round == 0) { test_scan(false); test_wrong_answers(); }
		if (round == 1 || round == 2) OK(!rtw_sta_start_anew());	/* the new start has settled it */
		if (round == 1) {				/* but this one was made while answers were wrong: another one, once they are right */
			ring_lies = 0; r = until_wanted(); OK(r >= 6 && r <= 14);
			printf("  started under wrong answers: a new start wanted %d s after them\n", r); r = 0;
		}
		if (round >= 2) {
			static u8 ht[36 + 28 + 24] = { [36] = 45, 26, 0x6f, 0, 0x17, 0xff, [64] = 61, 22 };
			memcpy(ht, beacon + 36, 36); ht[66] = (u8)b.channel;
			b.ies = round == 3 ? ht : beacon + 36; b.ies_len = round == 3 ? sizeof ht : 36;
			memcpy(b.bssid, ap, 6);
			rtw_os_lock();
			struct sk_buff *s = dev_alloc_skb(500);
			skb_put_data(s, beacon, sizeof beacon); skb_put_zero(s, 4);
			memset(IEEE80211_SKB_RXCB(s), 0, sizeof(struct ieee80211_rx_status)); IEEE80211_SKB_RXCB(s)->freq = C->old ? 2412 : 5180; IEEE80211_SKB_RXCB(s)->band = C->old ? 0 : 1;
			ieee80211_rx_napi(S.hw, NULL, s, NULL);
			rtw_os_unlock();
			OK((r = rtw_sta_join(&b)) == 0); OK(rtw_sta_authenticated() == 0); OK(rtw_sta_associated(1, b.ies, b.ies_len) == 0);
			u32 before = n.cam;
			OK(rtw_sta_set_key(1, 0, key, NULL) == 0); OK(rtw_sta_set_key(0, 1, gtk, rsc) == 0); OK(rtw_sta_authorize() == 0);
			bool found = false;				/* the key lies in the card's table */
			for (int i = 0; i < 256; i += 8) found |= !memcmp(&cam[i + 2], key, 16) && (cam[i] >> 16 | cam[i + 1] << 16) == get_unaligned_le32(ap);
			OK(n.cam > before && found);
			if (round == 2) { test_transmit(); test_scan(true); test_receive(); { u8 f[1640] = { 0x88, 0x42, 0, 0, 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 9 }; memcpy(f + 34, "\xaa\xaa\x03\0\0\0\x08\0", 8); old_frames_again(f); } test_interrupts_lost(); test_places_lost(); test_ap_silent(); test_hang(); }
			else if (round == 3) test_session();
			else if (round == 4) test_stuck();
			else stuck = true;
			lose = true;					/* and out of the middle of it all */
			u8 eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
			for (int i = 0; i < 100; i++) rtw_sta_tx(eth, 60);
		}
		if (round == 5) {				/* a card that is pulled out with frames in it */
			for (int i = 0; i < 1000 && !S.in_flight; i++) usleep(1000);
			OK(S.in_flight); host_quiet = 1;
			rtw_os_lock(); absent = true; R(0xb4) |= 1; R(0xb0) |= 1; before_gone = n.irqs; rtw_os_unlock();	/* and an interrupt for a received frame */
			for (int i = 0; i < 1000 && n.irqs == before_gone; i++) usleep(1000);
			OK(n.irqs != before_gone);
		}
		if (round >= 3) {				/* the station's memory goes, and the driver has heard of it */
			rtw_sta_leave(3); OK(!S.sta); OK(!rtw88_station());
		}
		rtw_sta_stop(); OK(!host_master); rtw_os_bus_master(NULL, false);		/* as rtw_xnu_run(false) */
		OK(!stuck || waiting);
		lose = stuck = false; host_quiet = absent;		/* (one that is gone stays gone) */
	}
	rtw_sta_remove(); gone(__LINE__); OK(master_on >= 3 && master_off >= 3);
	printf("rtw88 %s: %d checks, %d failed, %u complaints of the card\n", C->name, checks, bad, faults);
	exit(sentEnd("rtw88 unset", 500) || bad || faults);
}
