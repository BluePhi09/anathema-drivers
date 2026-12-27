/*
 * test_pci.c: the RTL8852CE driver, and with -DCARD_8852A the RTL8852AE one, over a made-up card at the level of its registers and rings: switching it on, the firmware
 * download, commands, transmission and reception with rings that fill up and wrap, and all of it taken down again. The card
 * is strict: it finds memory by bus address only and complains about every descriptor or register access it can't make sense
 * of. Where a register's place matters it is written here as a number, not taken from the driver.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define SENT_EXTERN
#include "../host/unset.h"
#include "../../src/rtw89/rtw89_sta.c"
#include "../../src/rtw89/linux/core.h"
#include "../../src/rtw89/linux/ser.h"
#include "../../src/rtw89/linux/fw.h"
#include "../../src/rtw89/linux/mac.h"
#include "../../src/rtw89/linux/pci.h"
#include "../../src/rtw89/linux/phy.h"
#include "../../src/rtw89/linux/rtw8852c.h"
#include "../../src/rtw89/linux/rtw8852a.h"
#include "os_host.h"
int printf(const char *, ...); int fprintf(void *, const char *, ...); void *fopen(const char *, const char *); int fclose(void *); void exit(int) __attribute__((noreturn)); char *getenv(const char *); int usleep(unsigned);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);

static int bad, checks;
#define OK(c) do { checks++; if (!(c)) { bad++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)
static unsigned faults;
#define FAULT(f, ...) do { if (faults++ < 30) printf("card: " f "\n", ##__VA_ARGS__); } while (0)
#define dev ((struct rtw89_dev *)S.hw->priv)

/* ---- the card ---- */
#define R(a) (*(u32 *)(card + (a)))
static u8 card[1 << 20] __aligned(4);
static u8 efuse[2048];
/* the transmit channels 0-12 and the two receive queues: number of descriptors, indexes, address */
#ifdef CARD_8852A
static const struct { u16 num, idx, base; } txr[13] = {
	{ 0x1024, 0x1058, 0x1110 }, { 0x1026, 0x105c, 0x1118 }, { 0x1028, 0x1060, 0x1120 }, { 0x102a, 0x1064, 0x1128 },
	{ 0x102c, 0x1068, 0x1130 }, { 0x102e, 0x106c, 0x1138 }, { 0x1030, 0x1070, 0x1140 }, { 0x1032, 0x1074, 0x1148 },
	{ 0x1034, 0x1078, 0x1150 }, { 0x1036, 0x107c, 0x1158 }, { 0x1338, 0x137c, 0x1358 }, { 0x133a, 0x1380, 0x1360 },
	{ 0x1038, 0x1080, 0x1160 } }, rxr[2] = { { 0x1020, 0x1050, 0x1100 }, { 0x1022, 0x1054, 0x1108 } };
enum { DEVICE = 0x8852, TX_ON = 1u << 11, RX_ON = 1u << 13, CLEAR_TX2 = 0x1314, CLEAR_RX = 0x1018, MAILBOX = 0x8140, PAGES = 0x8a00,
	OURS_TO_COUNT = 1, BODY = 24, IV = 8 /* the driver puts the CCMP header into the frame */ };
static u32 stopped(void) { return *(u32 *)(card + 0x1010) & 1u << 20; }
#define EFUSE struct rtw8852a_efuse
#else
static const struct { u16 num, idx, base; } txr[13] = {
	{ 0x1024, 0x1058, 0x1230 }, { 0x1026, 0x105c, 0x1238 }, { 0x1028, 0x1060, 0x1240 }, { 0x102a, 0x1064, 0x1248 },
	{ 0x102c, 0x1068, 0x1250 }, { 0x102e, 0x106c, 0x1258 }, { 0x1030, 0x1070, 0x1260 }, { 0x1032, 0x1074, 0x1268 },
	{ 0x1034, 0x1078, 0x1270 }, { 0x1036, 0x107c, 0x1278 }, { 0x1438, 0x11d0, 0x1458 }, { 0x143a, 0x11d4, 0x1460 },
	{ 0x1038, 0x1080, 0x1280 } }, rxr[2] = { { 0x1210, 0x1218, 0x1220 }, { 0x1212, 0x121c, 0x1228 } };
enum { DEVICE = 0xc852, TX_ON = 1u << 7, RX_ON = 1u << 15, CLEAR_TX2 = 0x11c4, CLEAR_RX = 0x1200, MAILBOX = 0x7140, PAGES = 0x1700,
	OURS_TO_COUNT = 0, BODY = 32, IV = 0 /* the card makes the CCMP header */ };
static u32 stopped(void) { return *(u32 *)(card + 0x1000) & 1u << 17; }
#define EFUSE struct rtw8852c_efuse
#endif
static u32 txhw[13], rxhw[2];
static struct { u32 fw_bytes, fw_gaps, downloads, h2c, frames, kicks, rx_full, irqs, releases; } n;
static const u8 *fwpos; static bool fw_header;
static int fw_fault;					/* 1: no path for commands, 2: bad checksum, 3: silent mailbox */
static bool hold;					/* releases wait */
static volatile bool away; static u32 scans;		/* the firmware has the card on another channel; scans begun */
static bool hung;					/* the firmware answers nothing any more */
static struct { u16 seq; u8 qsel, macid; } rel[8192]; static u32 nrel, relout;
static struct { u8 ch, qsel; u32 len, w[14]; u8 d[1700]; } sent[2048]; static u32 nsent;

static u16 num(u32 a) { return *(u16 *)(card + a); }
static void irq_raise(u32 haxi) { R(0x10b4) |= haxi; }
static bool irq_line(void)
{
#ifdef CARD_8852A
	return R(0x10b4) & R(0x10b0) || R(0x1a4) & R(0x1a0) || R(0x13b4) & R(0x13b0);
#endif
	u32 top = (R(0x10b4) & R(0x10b0) ? 1u << 29 : 0) | (R(0x1a4) & R(0x1a0) ? 1u << 24 : 0) | (R(0x1ac) & R(0x1a8) ? 1u << 25 : 0);
	R(0x30b4) = top;
	return top & R(0x30b0);
}

/* one buffer into receive queue Q: 0 frames and events, 1 release reports. TYPE: the descriptor's packet type */
static bool card_rx(int q, u32 type, u32 dw1, u32 dw3, const void *p, u32 len)
{
	u32 host = R(rxr[q].idx) & 0xfff, next = (rxhw[q] + 1) % num(rxr[q].num);
	const u8 *bd; u8 *buf; u16 size, opt; u32 lo, desc[4];
	if (!(R(0x1000) & RX_ON) || stopped())
		return false;
	if (next == host) {
		n.rx_full++;
		irq_raise(1u << 19);
		return false;
	}
	if (!host_master || !(bd = host_dma((u64)R(rxr[q].base + 4) << 32 | (R(rxr[q].base) + rxhw[q] * 8), 8))) {
		FAULT("receive queue %d: descriptor %u isn't in memory", q, rxhw[q]);
		return false;
	}
	size = get_unaligned_le16(bd); opt = get_unaligned_le16(bd + 2); lo = get_unaligned_le32(bd + 4);
	if (20 + len > size || !(buf = host_dma((u64)(opt >> 6 & 0xff) << 32 | lo, size))) {
		FAULT("receive queue %d: buffer %u, %u bytes at %x for %u", q, rxhw[q], size, lo, 20 + len);
		return false;
	}
	memset(buf, 0xee, size);
	put_unaligned_le32(1u << 15 | 1u << 14 | (20 + len), buf);
	desc[0] = len | type << 24; desc[1] = dw1; desc[2] = 0; desc[3] = dw3;
	memcpy(buf + 4, desc, 16);
	memcpy(buf + 20, p, len);
	rxhw[q] = next;
	R(rxr[q].idx) = host | next << 16;
	irq_raise(q ? 1u << 2 : 1u << 0);
	return true;
}

static void card_release(void)
{
	while (!hold && relout != nrel) {
		u32 w[8], k = 0;
		for (; k < 8 && relout + k != nrel; k++)
			w[k] = (u32)rel[(relout + k) % 8192].seq << 16 | (u32)rel[(relout + k) % 8192].qsel << 8 | rel[(relout + k) % 8192].macid;
		if (!card_rx(1, 7, 0, 0, w, 4 * k))
			return;
		relout += k;
		n.releases += k;
	}
}

/* RTW89_TRACE=file: every command in the form of our QEMU card's trace, to compare it with what Linux sends (byte for byte) */
static void *trace;
static void trace_command(const u8 *b, u32 len)
{
	static unsigned at;
	u32 w = get_unaligned_le32(b);
	fprintf(trace, "rtl8852ce %u.0: h2c %x.%02x.%02x len %u seq %u \nrtl8852ce: trace h2c %u:", ++at, w & 3, w >> 2 & 63, w >> 8 & 255, len - 8, w >> 24, len);
	for (u32 i = 0; i < len; i++) fprintf(trace, "%s%02x", i % 4 ? "" : " ", b[i]);
	fprintf(trace, "\n");
}

/* A new pairwise key in the middle of a transfer. The card takes the old key out when it comes to that command: until then, and in its
 * ring, are frames under the old one, with high numbers; one is even a little behind the answer. Under the new key they begin with 1 */
static struct { int step; bool late; u64 due; u32 old_out, new_out, sn, pn; } rk;
static void rekey_frame(u32 pn)
{
	u8 f[42 + 20 + 12] = { 0x88, 0x42, 0, 0, 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 9 };
	f[29] = 0x20; memcpy(f + 34, "\xaa\xaa\x03\0\0\0\x08\0", 8);
	put_unaligned_le16((u16)(rk.sn++ << 4), f + 22);
	f[26] = (u8)pn; f[27] = (u8)(pn >> 8); f[30] = (u8)(pn >> 16);
	put_unaligned_le32(pn, f + 42);
	if (!card_rx(0, 0, 4u << 16, 1u | 1u << 2, f, sizeof f)) FAULT("no room for a frame");
}
static void rekey_command(u32 what)
{
	if (what != (1u | 6u << 2) || !rk.step)				/* the address memory: which keys are in use */
		return;
	if (rk.step++ == 1) {
		for (int i = 0; i < 40; i++) { rekey_frame(rk.pn++); rk.old_out++; }
		if (rk.late) rk.due = rtw_os_now_ns() + 300000000;	/* a slow one: it takes the key out 300 ms later */
	} else if (rk.step == 3)
		for (u32 i = 1; i <= 40; i++) { rekey_frame(i); rk.new_out++; }
}

static void rekey_done(u32 w)
{
	static u32 word;
	u32 c[3] = { 1 | 1 << 8, 12 };
	if (w) word = w;
	if (w && rk.due) return;
	c[2] = (word & 0xffff) | (word & 0xff000000);			/* "done": class, function, no error, number */
	card_rx(0, 10, 0, 0, c, 12);
	if (rk.step == 2 && rk.old_out == 40) { rekey_frame(rk.pn++); rk.old_out++; }
}
static void rekey_later(bool now) { if (rk.due && (now || rtw_os_now_ns() > rk.due)) { rk.due = 0; rekey_done(0); } }

static void card_command(const u8 *b, u32 len)
{
#ifdef CARD_8852A			/* the same descriptor as a frame's: channel 12, bit 20 for a piece of the firmware file */
	u32 dw0 = get_unaligned_le32(b), type = dw0 >> 20 & 1 ? 14 : 13, size = get_unaligned_le32(b + 8) & 0x3fff, desc = 24;
	if ((dw0 >> 16 & 15) != 12 || dw0 & (1u << 22 | 1u << 7))
		FAULT("command: descriptor %x", dw0);
#else
	u32 dw0 = get_unaligned_le32(b), type = dw0 >> 24 & 15, size = dw0 & 0x3fff, desc = 16;
#endif
	if (len < desc || size != len - desc)
		FAULT("command: says %u bytes, has %u", size, len - desc);
	b += desc; len -= desc;
	if (type == 13 && !(R(0x1e0) >> 1 & 1) && !fw_header)
		FAULT("a command without firmware");
	if (type == 13 && (R(0x1e0) >> 5 & 7) == 7) {
		n.h2c++;
		if ((get_unaligned_le32(b) & 0xffff) == (1 | 9 << 2 | 0x17 << 8) && (b[8 + 2] & 0x30) == 0x10) {	/* scan, operation 1: begin (another one ends it) */
			if (nrel != relout) FAULT("a scan begins while %u frames are in the card", nrel - relout);
			away = true; scans++;
		}
		if (!hung && get_unaligned_le32(b + 4) >> 14 & 1) {	/* "received", with the command's first word */
			u32 c[3] = { 1, 12, get_unaligned_le32(b) };
			card_rx(0, 10, 0, 0, c, 12);
		}
		rekey_later(true);					/* one after the other */
		rekey_command(get_unaligned_le32(b) & 0xffff);
		if (!hung && get_unaligned_le32(b + 4) >> 15 & 1) rekey_done(get_unaligned_le32(b));
		if (trace) trace_command(b, len);
		if ((get_unaligned_le32(b + 4) & 0x3fff) != len)
			FAULT("command header: %u bytes of %u", get_unaligned_le32(b + 4) & 0x3fff, len);
		return;
	}
	const struct rtw89_fw_suit *s = rtw89_fw_suit_get(dev, RTW89_FW_NORMAL);
	if (type == 13) {				/* the header of the firmware file */
		if (fw_header || len < 8 + 32 || memcmp(b + 8, s->data, 16))
			FAULT("firmware header: %u bytes", len);
		fw_header = true;
		fwpos = s->data + (len - 8);
		if (fw_fault != 4)
			R(0x1e0) |= 4;
		return;
	}
	if (type != 14 || !(R(0x1e0) & 4) || (R(0x1e0) >> 5 & 7) == 7) {
		FAULT("packet type %u in state %x", type, R(0x1e0));
		return;
	}
	/* a piece of a section: the next bytes of the file, or a part of it further on */
	while (fwpos + len <= s->data + s->size && memcmp(fwpos, b, len)) {
		fwpos++;
		n.fw_gaps++;
	}
	if (fwpos + len > s->data + s->size) {
		FAULT("firmware: %u bytes that aren't in the file", len);
		fwpos = s->data;
		return;
	}
	fwpos += len;
	n.fw_bytes += len;
}

static void card_tx(int ch)
{
	u32 host = R(txr[ch].idx) & 0xfff, count = num(txr[ch].num);
	n.kicks++;
	if (host >= count) {
		FAULT("channel %d: index %u of %u", ch, host, count);
		return;
	}
	if (!(R(0x1000) & TX_ON) || stopped()) {
		FAULT("channel %d started while transmission is off", ch);
		return;
	}
	while (txhw[ch] != host) {
		const u8 *bd = host_dma((u64)R(txr[ch].base + 4) << 32 | (R(txr[ch].base) + txhw[ch] * 8), 8), *b;
		u16 len = bd ? get_unaligned_le16(bd) : 0, opt = bd ? get_unaligned_le16(bd + 2) : 0;
		u32 size, off, np, got = 0;
		if (!host_master || !bd || !(opt & 1u << 14) || !(b = host_dma((u64)(opt >> 6 & 0xff) << 32 | get_unaligned_le32(bd + 4), len)) || len < 16) {
			FAULT("channel %d: descriptor %u, %u bytes, options %x", ch, txhw[ch], len, opt);
			return;
		}
		sentLook("descriptor", bd, 8);
		txhw[ch] = (txhw[ch] + 1) % count;
		if (ch == 12) {
			sentKind("command", b, len, 0, 4);
			card_command(b, len);
			continue;
		}
		u32 w0 = get_unaligned_le32(b), w1 = get_unaligned_le32(b + 4), w2 = get_unaligned_le32(b + 8);
		size = w2 & 0x3fff; np = IV ? 1 : w1 >> 26; off = BODY + (w0 >> 22 & 1 ? 24 : 0);
		u16 seq = get_unaligned_le16(b + off);
		if (!(w0 & 1u << 7) || (int)(w0 >> 16 & 15) != ch || !(seq & 0x8000) || !np || off + 8 + (IV ? 8 : 6 * np) != len || size > 1700)
			FAULT("channel %d: page %08x %08x %08x, number %x, %u bytes", ch, w0, w1, w2, seq, len);
		u32 at = nsent % 2048;
		sentLook("frame's page", b, len);
		for (u32 i = 0; i < np; i++) {
#ifdef CARD_8852A			/* one piece: length, 0x8000 | 1 | upper address bits, address */
			const u8 *a = b + off + 8;
			u16 opt = get_unaligned_le16(a + 2), lo = opt & 0x8000; u32 l = get_unaligned_le16(a);
			const u8 *p = host_dma((u64)(opt >> 6 & 0xff) << 32 | get_unaligned_le32(a + 4), l);
			if ((opt & 0xc03f) != 0x8001) p = NULL;
#else
			const u8 *a = b + off + 8 + 6 * i;
			u16 lo = get_unaligned_le16(a); u32 l = lo & 0x7ff;
			const u8 *p = host_dma((u64)(lo >> 11 & 15) << 32 | get_unaligned_le16(a + 2) | (u32)get_unaligned_le16(a + 4) << 16, l);
#endif
			if (!p || !l || (lo >> 15 != (i == np - 1)) || got + l > sizeof sent[0].d) {
				FAULT("channel %d: piece %u of %u, %u bytes", ch, i, np, l);
				return;
			}
			sentLook("frame", p, l);
			memcpy(sent[at].d + got, p, l);
			got += l;
		}
		if (away) FAULT("channel %d: a frame while the card is on another channel: %02x%02x, body %02x %02x; hold %d, in flight %u", ch, sent[at].d[0], sent[at].d[1], sent[at].d[24], sent[at].d[25], S.hold, S.in_flight);
		if (got != size)
			FAULT("channel %d: frame of %u bytes, pieces of %u", ch, size, got);
		memcpy(sent[at].w, b, BODY + (w0 >> 22 & 1 ? 24 : 0));
		sent[at].ch = (u8)ch; sent[at].qsel = w2 >> 17 & 63; sent[at].len = got;
		nsent++; n.frames++;
		if (nrel - relout >= 8192) {
			FAULT("more than 8192 frames not released");
			return;
		}
		rel[nrel % 8192].seq = seq & 0x7fff; rel[nrel % 8192].qsel = w2 >> 17 & 63; rel[nrel % 8192].macid = w2 >> 24 & 127;
		nrel++;
	}
	R(txr[ch].idx) = host | txhw[ch] << 16;
	card_release();
}

static void card_wrote(u32 a, u32 old)
{
	for (int c = 0; c < 13; c++)
		if (a == txr[c].idx) {
			card_tx(c);
			return;
		}
	for (int q = 0; q < 2; q++)
		if (a == rxr[q].idx) {
			if ((R(a) & 0xfff) >= num(rxr[q].num))
				FAULT("receive queue %d: index %u", q, R(a) & 0xfff);
			R(a) = (R(a) & 0xffff) | rxhw[q] << 16;
			card_release();
			return;
		}
	switch (a) {
	case 0x04: R(a) &= ~(1u << 8 | 1u << 9); R(a) |= 1u << 17; break;	/* on, or off, at once */
#ifdef CARD_8852A			/* the registers of its PCIe transceiver, and those of its configuration space, one behind the other */
	case 0x10a0: {
		static u16 phy[4][32];
		u16 *r = &phy[R(a) >> 12 & 3][R(a) & 31];
		if (R(a) & 1u << 8) *r = (u16)R(0x10a4);
		if (R(a) & 1u << 9) R(0x10a4) = (R(0x10a4) & 0xffff) | (u32)*r << 16;
		R(a) &= ~(3u << 8);
		break;
	}
	case 0x1090: {
		static u8 cfg[4096];
		u32 at = R(a) & 0xffc;
		for (u32 i = 0; i < 4; i++)
			if (R(a) & 1u << 16 && R(a) >> 12 >> i & 1) cfg[at + i] = card[0x1094 + i];
		if (R(a) & 1u << 17) memcpy(card + 0x1098, cfg + at, 4);
		R(a) &= 0xffff;
		break;
	}
#endif
	case 0x270:							/* the serial bus to the crystal: done; the efuse behind it is empty */
		if (R(a) >> 31) {
			u32 v = R(a) & 0x7fffffff, mode = v >> 24 & 3, off = v & 0xff;
			if (mode == XTAL_SI_NORMAL_READ)
				v = (v & 0xffff00ff) | (off == XTAL_SI_READ_VAL ? 0xff00 : off == XTAL_SI_CTRL ? XTAL_SI_RDY << 8 : 0);
			R(a) = v;
		}
		break;
	case 0x88:
		if (~old & R(a) & 2) {					/* the processor starts */
			n.downloads++; fw_header = false; fwpos = NULL;
			if ((R(0x1e0) & 1) && fw_fault != 1)
				R(0x1e0) |= 2;
		}
		if (old & ~R(a) & 2)
			R(0x1e0) = 0;
		break;
	case MAILBOX + 0x20:						/* mailbox: what the card can do */
		if (!(R(a) & 0xff) || fw_fault == 3)
			break;
		if ((R(0x1e0) >> 5 & 7) != 7)
			FAULT("a mailbox question without firmware");
		if ((R(MAILBOX) & 0x7f) == RTW89_FWCMD_H2CREG_FUNC_GET_FEATURE) {
			R(MAILBOX + 0x10) = RTW89_FWCMD_C2HREG_FUNC_PHY_CAP | 4u << 8 | 2u << 16;
			R(MAILBOX + 0x14) = 2 | 3u << 8; R(MAILBOX + 0x18) = 0; R(MAILBOX + 0x1c) = 2u << 8 | 2u << 16;
			R(MAILBOX + 0x24) = 1;
		} else if ((R(MAILBOX) & 0x7f) == RTW89_FWCMD_H2CREG_FUNC_SCH_TX_EN) {	/* who may send: the RTL8852A asks this way */
			u32 mask = R(MAILBOX + 4) & 0xffff;
			if (R(MAILBOX + 4) >> 16) FAULT("the second half of the card is asked to send");
			R(R_AX_CTN_TXEN) = (R(R_AX_CTN_TXEN) & ~mask) | (R(MAILBOX) >> 16 & mask);
			R(MAILBOX + 0x10) = RTW89_FWCMD_C2HREG_FUNC_TX_PAUSE_RPT | 2u << 8;
			R(MAILBOX + 0x24) = 1;
		}
		R(a) = 0;
		break;
	case 0x1a4: case 0x1ac: case 0x10b4: case 0x13b4: R(a) = old & ~R(a); break;	/* write one to clear */
	case 0x1014: if (R(a)) for (int c = 0; c < 13; c++) if (c != 10 && c != 11) { txhw[c] = 0; R(txr[c].idx) = 0; } R(a) = 0; break;
	case CLEAR_TX2: if (R(a)) for (int c = 10; c < 12; c++) { txhw[c] = 0; R(txr[c].idx) = 0; } R(a) = 0; break;
	case CLEAR_RX: if (R(a)) for (int q = 0; q < 2; q++) { rxhw[q] = 0; R(rxr[q].idx) = 0; } R(a) = 0; break;
	}
}

/* what is always finished at once: the memories set up, queues empty, schedulers ready, calibrations through (PHY at 0x10000) */
static const struct { u32 at, set, clear; } done[] = {
	{ 0x8d00, 3, 0 }, { 0x9100, 3, 0 }, { 0x9804, 1u << 31, 0 }, { 0x9824, 1u << 31, 0 }, { 0x981c, 1u << 31, 0 }, { 0x983c, 1u << 31, 0 },
	{ 0x8430, ~0u, 0 }, { 0x8434, ~0u, 0 }, { 0x9e10, 1u << 31, 0 }, { 0xce34, 0, 1u << 8 }, { 0xce3c, 0, 3 }, { 0xdaf0, 1u << 29, 0 },
	{ 0x1000, 0, 1u << 3 }, { 0x1174c, 1u << 26 | 0xfffff, 3u << 24 }, { 0x18080, 4, ~4u }, { 0x1bff8, 0x55, 0xaa }, { 0x1c0fc, 1, 0 }, { 0x1c1fc, 1, 0 }, { 0x1c0c8, 8, 0 },
	{ 0x1c040, 1u << 31, 0 }, { 0x1c064, 1u << 31, 0 }, { 0x1c05c, 1u << 31, 0 }, { 0x1c080, 1u << 31, 0 }, { 0x1c140, 1u << 31, 0 }, { 0x1c164, 1u << 31, 0 },
	{ 0x1c15c, 1u << 31, 0 }, { 0x1c180, 1u << 31, 0 } };
static u32 polled_at, polls;
static volatile bool vanished; static volatile int last_irqs;	/* off the bus (pulled, no power): reads are all ones, writes go nowhere */
static volatile bool all_zero;			/* reads are zeros, writes arrive */
u32 host_mmio_read(const volatile void *p, int size)
{
	u32 a = (u32)((const volatile char *)p - host_bar), v;
	if (!host_locked())
		FAULT("read of %x without the lock", a);
	if (a >= sizeof card || a % (u32)size) {
		FAULT("read of %d bytes at %x", size, a);
		return ~0u;
	}
	if (vanished)
		return ~0u >> (32 - 8 * size);
	if (all_zero)
		return 0;
	if ((a & ~3u) == polled_at) polls++; else polled_at = a & ~3u, polls = 0;
	if ((a & ~3u) == 0x30) {
		u32 at = R(0x30) >> 16 & 0x7ff;
		R(0x30) = (R(0x30) & 0x7ff0000) | 1u << 29 | efuse[at];
	} else if ((a & ~3u) == 0x1e0 && fw_header && (R(0x1e0) & 4) && polls > 2 && (R(0x1e0) >> 5 & 7) != 7) {
		R(0x1e0) = (R(0x1e0) & ~0xe0u) | (fw_fault == 2 ? 2u : 7u) << 5;
	} else if ((a & ~3u) == PAGES + 0x9c) {	/* pages: all free */
		R(PAGES + 0x9c) = R(PAGES + 0x94) & 0x1fff;
	} else if ((a & ~3u) == PAGES + 0xa8 || (a >= PAGES + 0x50 && a < PAGES + 0x8c)) {
		R(a & ~3u) = 0x200u << 16 | (a >= PAGES + 0xa8 ? 0x200 : 0);
	} else if ((a & ~3u) == 0x30b4) {
		irq_line();
	}
	for (unsigned i = 0; i < ARRAY_SIZE(done); i++)
		if ((a & ~3u) == done[i].at)
			R(done[i].at) = (R(done[i].at) & ~done[i].clear) | done[i].set;
	v = 0;
	memcpy(&v, card + a, (size_t)size);
	if (a == 0x60 && (R(0x2d4) >> 4 & 15) != 15)
		v &= ~2u;					/* the pin of the radio switch: an input only when made one */
	return v;
}

void host_mmio_write(volatile void *p, int size, u32 v)
{
	u32 a = (u32)((volatile char *)p - host_bar), old;
	if (!host_locked())
		FAULT("write of %x without the lock", a);
	if (a >= sizeof card || a % (u32)size) {
		FAULT("write of %d bytes at %x", size, a);
		return;
	}
	if (vanished)
		return;
	old = R(a & ~3u);
	memcpy(card + a, &v, (size_t)size);
	card_wrote(a & ~3u, old);
}

/* Time is the card's: it goes on by a tenth of a millisecond with every turn of the thread that brings its interrupts, for the driver as for
 * the tests. With the PC's clock a busy PC gave that thread no turn during a wait, and what the card had said counted as never said */
#define TURN_US 100
extern u64 (*host_clock)(void); extern bool (*host_sleeps)(u64 us); void host_settle(void);
static u64 turns; static __thread bool is_card;
static u64 card_turns(void) { return __atomic_load_n(&turns, __ATOMIC_ACQUIRE); }
static u64 card_clock(void) { return 1000000000000ull + card_turns() * TURN_US * 1000; }	/* (not from 0: the PC's doesn't either) */
static bool card_time(u64 us)						/* until so much of it is over; not for the card's own thread */
{
	if (is_card) return false;
	for (u64 end = card_turns() + us / TURN_US + 1; card_turns() < end; ) usleep(20);
	return true;
}

/* the interrupt thread, as in rtw89_xnu.cpp */
static volatile bool irqs_on = true;
static volatile bool slow, jam;		/* frames go out some time after they were handed over; the air is taken, nothing gets out */
/* the air fills the receive ring during a start, before the driver fetches frames, and macOS's look every 100 ms falls into it */
static bool early; static u32 early_frames;
static bool ring_full(void)
{
	static const u8 f[40] = { 0x80, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	while (card_rx(0, 0, 4u << 16, 1u | 1u << 2, f, sizeof f)) early_frames++;
	return (rxhw[0] + 1) % num(rxr[0].num) == (R(rxr[0].idx) & 0xfff);
}
static void frames_early(void)
{
	if (!early || !host_master || !(R(0x1000) & RX_ON) || stopped() || ((struct rtw89_pci *)dev->priv)->running)
		return;
	if (ring_full() && early_frames) { early = false; rtw_lnx_interrupt(1); }
}
/* as that look does it: how many frames still wait in the ring */
static u32 frames_wait(void)
{
	u32 left = 0;
	for (int i = 0; i < 20; i++) {
		rtw_os_lock();
		for (int r = rtw_lnx_interrupt(1); r & RTW_LNX_MORE;) { rtw_os_unlock(); rtw_os_lock(); r = rtw_lnx_interrupt(0); }
		left = (rxhw[0] + num(rxr[0].num) - (R(rxr[0].idx) & 0xfff)) % num(rxr[0].num);
		rtw_os_unlock();
		if (!left) break;
		card_time(1000);
	}
	return left;
}
static void *irq_thread_main(void *x)
{
	is_card = true;
	for (;;) {
		rtw_os_lock();
		u64 turn = __atomic_add_fetch(&turns, 1, __ATOMIC_RELEASE);
		if (slow && !jam && turn % (1500 / TURN_US) == 0) { hold = false; card_release(); hold = true; }	/* as in life */
		rekey_later(false);
		frames_early();
		bool line = irqs_on && (vanished ? last_irqs > 0 && last_irqs-- : irq_line());
		if (line || host_kicked) {
			int r;
			host_kicked = 0;
			n.irqs += line;
			r = rtw_lnx_interrupt(line);
			while (r & RTW_LNX_MORE) {
				rtw_os_unlock();
				rtw_os_lock();
				r = rtw_lnx_interrupt(0);
			}
		}
		/* the firmware's answers to commands that are waited for */
		if (S.hw && S.registered) {
			struct rtw89_completion_data ok = { .err = false };
			int c = atomic_read(&dev->mac.fw_ofld_wait.cond);
			if (c != RTW89_WAIT_COND_IDLE)
				rtw89_complete_cond(&dev->mac.fw_ofld_wait, (unsigned)c, &ok);
		}
		rtw_os_unlock();
		usleep(20);
	}
	return x;
}

/* all the card has said is heard, and the driver's own threads have done what follows from it */
static void all_heard(void)
{
	bool more = true;
	while (more) {
		card_time(2 * TURN_US);
		host_settle();
		rtw_os_lock(); more = host_kicked || (irqs_on && !vanished && irq_line()); rtw_os_unlock();
	}
}

/* ---- the tests ---- */
static volatile u32 scan_ends; static int scan_error;
static void ev_scan(void *c, int e) { scan_error = e; scan_ends++; }
static u32 rx_got, rx_wrong; static u32 rx_next;
static u32 new_seen, old_seen; static bool watch_keys;
static void ev_data(void *c, const u8 eth[14], const u8 *p, size_t len)
{
	if (watch_keys) { u32 v = get_unaligned_le32(p); if (v >= 0x20000) old_seen++; else new_seen++; return; }
	u32 i = len >= 4 ? get_unaligned_le32(p) : ~0u;
	bool good = i >= rx_next && len >= 4;
	for (size_t k = 4; k < len; k++)
		good &= p[k] == (u8)(i * 7 + k);
	rx_wrong += !good;
	rx_next = i + 1;
	rx_got++;
}
static void ev_mgmt(void *c, const u8 *f, size_t len, int sig, int ch) { }
static volatile u32 died;
static void ev_fatal(void *c) { died++; }
static volatile int space;
static void ev_space(void *c) { space = 1; }
static u32 lost; static void ev_lost(void *c) { lost++; }
static const struct rtw_sta_events ev = { .scan_done = ev_scan, .beacon_loss = ev_lost, .mgmt = ev_mgmt, .data = ev_data, .tx_space = ev_space, .fatal = ev_fatal };

static void make_efuse(void)
{
	static const u8 mac[6] = { 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56 };
	u32 o = 4, at = offsetof(EFUSE, e.mac_addr);
	memset(efuse, 0xff, sizeof efuse);
	for (u32 k = at / 8; k <= (at + 5) / 8; k++) {
		efuse[o++] = (u8)(0x30 | k >> 4); efuse[o++] = (u8)(k << 4);
		for (u32 i = 0; i < 8; i++, o++)
			if (k * 8 + i >= at && k * 8 + i < at + 6)
				efuse[o] = mac[k * 8 + i - at];
	}
	at = offsetof(EFUSE, rfe_type);
	efuse[o++] = (u8)(0x30 | at / 8 >> 4); efuse[o++] = (u8)(at / 8 << 4 | (0xf & ~(1u << (at % 8 / 2))));
	efuse[o + at % 2] = 1;
}

static int probe(void)
{
	int r;
	memset(card, 0, sizeof card);
	memset(txhw, 0, sizeof txhw); memset(rxhw, 0, sizeof rxhw);
	nrel = relout = 0;
	R(0x60) = 2; R(0xf0) = 1u << 12; /* cut B, as the QEMU card */						/* (the radio switch: on) */
	R(0x04) = 1u << 17; R(0x08) = ~0u; R(0x0a) |= 0x20;
	r = rtw_sta_probe(NULL, 0x10ec, DEVICE, 0x10ec, DEVICE, &ev, NULL);
	return r;
}


/* the card may use the bus only while its rings are memory of ours: switched on behind them, off before they go */
static unsigned master_on, master_off;
static void on_master(int on)
{
	on ? master_on++ : master_off++;
	for (int i = 0; i < 15 && (on || R(rxr[0].base)); i++) {
		u32 base = i < 13 ? txr[i].base : rxr[i - 13].base;
		if (!host_dma((u64)R(base + 4) << 32 | R(base), 8)) {
			bad++; printf("FAIL: bus mastering %s, ring 0x%x is no memory of ours\n", on ? "on" : "off too late", base);
		}
	}
}

/* everything the driver had is given back */
static void gone(int line)
{
	rtw_os_lock();
	bool ok = rtw_skb_outstanding() == 0;
	rtw_skb_free_all();
	ok &= host_dma_blocks == 0 && !host_master;
	if (!ok) printf("  left behind: %u packets, %u blocks\n", rtw_skb_outstanding(), host_dma_blocks);
	rtw_os_unlock();
	checks++;
	if (!ok) { bad++; printf("FAIL line %d: something was not given back\n", line); }
}

static void test_download(void)
{
	host_quiet = 1;
	for (fw_fault = 1; fw_fault <= 4; fw_fault++) {
		int r = probe();
		OK(r == (fw_fault == 2 ? -22 : -110));
		if (!r) rtw_sta_remove();
		gone(__LINE__);
	}
	fw_fault = 0;
	/* no memory for the first, second, ... ring or buffer */
	int k = 1, r = -1, survived = 0;
	for (; k < 400; k++) {
		host_dma_fail = k;
		r = probe();
		if (r == 0) { survived++; rtw_sta_remove(); }
		gone(__LINE__);
		if (host_dma_fail) break;
	}
	OK(r == 0 && k > 20 && k < 400);
	printf("  probe needs %d blocks of memory; without one it fails cleanly, without %d of them it goes on\n", k - 1, survived - 1);
	/* The memory is taken when the card is seen, the firmware file comes later: the first start asks for nothing. When a piece was not
	 * to be had, the start asks for it, or fails and gives everything back; the next try is as good as the first */
	host_dma_fail = 0; OK(rtw_lnx_reserve() == 0);
	{ unsigned all = host_dma_blocks; OK(rtw_lnx_reserve() == 0 && host_dma_blocks == all); }
	host_dma_fail = -1; r = probe(); OK(r == 0);
	if (!r) { OK(rtw_sta_start(NULL) == 0); rtw_sta_stop(); rtw_sta_remove(); }
	host_dma_fail = 0; gone(__LINE__);
	for (k = 1; ; k++) {
		unsigned missing;
		host_dma_fail = k; missing = rtw_lnx_reserve();
		if (host_dma_fail) break;
		OK(missing > 0);
		host_dma_fail = -1;					/* and none for the start either */
		r = probe();
		if (r == 0) rtw_sta_remove();
		OK(rtw_skb_outstanding() == 0);
		host_dma_fail = 0;
		OK(rtw_lnx_reserve() == 0); OK(probe() == 0); rtw_sta_remove();
		gone(__LINE__);
		if (k > 4 && k < 140) k += 9;
	}
	host_dma_fail = 0; gone(__LINE__);
	printf("  %u pieces of memory taken when the card is seen\n", k - 1);
	/* the same for what the start asks for after the probe */
	for (k = 1; k < 50; k++) {
		host_dma_fail = 0;
		OK(probe() == 0);
		host_dma_fail = k;
		if (rtw_sta_start(NULL) == 0) rtw_sta_stop();
		rtw_sta_remove();
		gone(__LINE__);
		if (host_dma_fail) break;
	}
	printf("  start after the probe needs %d more\n", k - 1);
	/* after sleep, a crash or a failed start the card is given up and found again: on a PC that has run for long the system
	 * may have no such memory left by then, so nothing new may be asked for */
	host_dma_fail = 0;
	OK(probe() == 0); OK(rtw_sta_start(NULL) == 0);
	rtw_sta_stop(); rtw_sta_remove();
	unsigned had = host_dma_blocks;
	for (k = 0; k < 3; k++) {
		host_dma_fail = -1;
		r = probe();
		OK(r == 0);
		if (r) break;
		OK(rtw_sta_start(NULL) == 0);
		rtw_sta_stop(); rtw_sta_remove();
		OK(host_dma_blocks == had);
	}
	host_dma_fail = 0;
	gone(__LINE__);
	host_quiet = 0;
	memset(&n, 0, sizeof n);
	OK(probe() == 0);
	OK(n.downloads == 1 && n.fw_bytes > 300000 && !faults);
	{ const struct rtw89_fw_suit *f = rtw89_fw_suit_get(dev, RTW89_FW_NORMAL);
	  printf("  firmware: %u bytes in order, %u skipped, %u of the file's %u left\n", n.fw_bytes, n.fw_gaps, (u32)(f->data + f->size - fwpos), f->size); }
}

static u8 ap[6] = { 2, 0, 0, 0, 0, 1 };
static u8 beacon[24 + 12 + 40] = { 0x80, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 1,
	[36] = 1, 8, 0x8c, 18, 0x98, 36, 0xb0, 72, 96, 108, 221, 24, 0, 0x50, 0xf2, 2, 1, 1, 0, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 94, 0, 0x62, 0x32, 47, 0 };

#define S_MACID(d) ((u32)rtw89_sta_get_link_inst((struct rtw89_sta *)S.sta->drv_priv, 0)->mac_id)
static bool wait_until(volatile u32 *v, u32 want)
{
	for (int i = 0; i < 30000 && *v < want; i++)
		card_time(100);
	return *v >= want;
}

static int one_command(void)
{
	static const u8 raw[60];
	struct sk_buff *s = rtw89_fw_h2c_alloc_skb_with_hdr(dev, 60);
	int r;
	skb_put_data(s, raw, 60);
	rtw89_h2c_pkt_set_hdr(dev, s, FWCMD_TYPE_H2C, H2C_CAT_TEST, 1, 1, 0, 0, 60);
	if ((r = rtw89_h2c_tx(dev, s, false)))
		dev_kfree_skb_any(s);
	return r;
}

static void test_commands(void)
{
	u32 before = n.h2c, sent_ok = 0;
	host_quiet = 1;
	for (int i = 0; i < 1500; i++) {
		rtw_os_lock();
		sent_ok += one_command() == 0;
		rtw_os_unlock();
	}
	host_quiet = 0;
	OK(sent_ok == 1500 && n.h2c == before + 1500);			/* six times round the ring */
	/* the watch: quiet while the firmware answers, and with nothing to do; loud after 16 commands and 8 seconds without a word */
	for (int i = 0; i < 20; i++) {
		rtw_os_lock(); for (int k = 0; k < 7 && i < 10; k++) one_command(); rtw_os_delay_us(1000000); rtw_os_unlock();
		all_heard(); rtw_sta_poll();
	}
	OK(!died);
	hung = true;
	for (int i = 0; i < 12 && !died; i++) {
		rtw_os_lock(); one_command(); one_command(); rtw_os_delay_us(1000000); rtw_os_unlock();
		all_heard(); rtw_sta_poll(); OK(!died == (i < 9));	/* eight seconds, and one look more (silent_twice) */
	}
	rtw_sta_poll(); OK(died == 1);					/* said once */
	hung = false;
}

static void test_transmit(void)
{
	u8 eth[1514] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	u64 last_pn = 0;
	u32 from = nsent, next = 0, refused = 0, released;
	int i;
	/* 1000 frames of every size while no release report comes: the driver stops by itself, and the queue says it is full */
	hold = true; space = 0; S.meter.limit = CARD_MAX;			/* (a fast link so far) */
	for (i = 0; i < 1500; i++) {
		put_unaligned_le32((u32)i, eth + 40);
		u32 len = 60 + (u32)i % 1455;
		for (u32 k = 44; k < len; k++) eth[k] = (u8)(i + k);
		int r = rtw_sta_tx(eth, len);
		OK(r == 0 || r == -EBUSY);
		if (r) { refused++; break; }
	}
	for (int k = 0, last = -1; k < 200 && last != (int)nsent; k++) { last = (int)nsent; all_heard(); }
	printf("  %d frames taken, %u on the air without one release, then full\n", i, nsent - from);
	OK(refused && nsent - from < 1024 && nsent - from > 100 && faults == 0);
	released = n.releases;
	rtw_os_lock(); hold = false; card_release(); rtw_os_unlock();
	for (int k = 0; k < 30000 && !space; k++) card_time(100);
	OK(space);
	for (int tries = 0; i < 6000; ) {
		put_unaligned_le32((u32)i, eth + 40);
		u32 len = 60 + (u32)i % 1455;
		for (u32 k = 44; k < len; k++) eth[k] = (u8)(i + k);
		int r = rtw_sta_tx(eth, len);
		if (r == 0) { i++; tries = 0; } else if (r == -EBUSY && tries++ < 20000) card_time(50); else { OK(!"stuck"); break; }
		/* what was sent, in order and whole (no more than the ring of records behind) */
		rtw_os_lock();
		while (from != nsent) {
			const u8 *d = sent[from % 2048].d;
			if (d[0] == 0x88 && !(d[4] & 1)) {
				u32 l = 60 + next % 1455;
				bool ok = get_unaligned_le32(d + 26 + IV + 8 + 26) == next && sent[from % 2048].len == 26 + IV + 8 + l - 14;
				for (u32 k = 44; ok && k < l; k++) ok = d[26 + IV + 8 - 14 + k] == (u8)(next + k);
				/* the packet number, in words 4 and 5, is one more each time; encrypt: key found by the station's entry, CCMP */
				const u32 *w = sent[from % 2048].w;
				u64 pn = (w[4] >> 16 & 0xff) | (w[4] >> 24) << 8 | (u64)w[5] << 16;
#ifdef CARD_8852A			/* it is in the frame, as the standard has it; the descriptor's second half says encrypt, and how */
				pn = d[26] | (u64)d[27] << 8 | (u64)get_unaligned_le32(d + 30) << 16;
				ok &= pn > last_pn && pn <= last_pn + 3 && !d[28] && d[29] == 0x20 && (d[1] & 0x40) && (w[0] >> 22 & 1) && !(w[0] >> 24) &&
				    (w[8] >> 8 & 1) && (w[8] >> 9 & 15) == RTW89_SEC_KEY_TYPE_CCMP128 && !memcmp(d + 34, "\xaa\xaa\x03\0\0\0\x08", 7);
#else
				ok &= pn > last_pn && pn <= last_pn + 3 && (w[1] & 15) == RTW89_SEC_KEY_TYPE_CCMP128 && (d[1] & 0x40) && (w[0] >> 24 & 31) == 1;
#endif
				ok &= !(w[2] >> 24 & 127) == !S_MACID(dev);
				last_pn = pn;
				if (!ok) { OK(!"frame out of order or damaged"); printf("  frame %u: %u\n", next, get_unaligned_le32(d + 60 + IV)); rtw_os_unlock(); return; }
				next++;
			}
			from++;
		}
		rtw_os_unlock();
	}
	for (int k = 0; k < 30000 && relout != nrel; k++) card_time(100);
	all_heard(); card_time(20000);
	for (; from != nsent; from++) next += sent[from % 2048].d[0] == 0x88;
	OK(next == 6000 && n.releases > released && relout == nrel);
	printf("  %u data frames out, %u release reports, %u interrupts\n", next, n.releases, n.irqs);
}

/* scans while joined, and frames all the time */
static volatile bool keep_sending; static volatile u32 taken, busy;
static void *sender(void *x)
{
	u8 eth[600] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	while (keep_sending) {
		int r = rtw_sta_tx(eth, 600);
		if (r == 0) taken++; else busy++;
		card_time(50);
	}
	return x;
}
static void test_scan_joined(void)
{
	static const u8 body[4] = { 3, 0, 1, 2 };
	struct rtw_sta_scan all = { 0 };
	unsigned long t;
	u32 first = scans, from, pieces = 0, moved = 0, late = 0, tries = 0;
	keep_sending = true;
	rtw_os_lock(); hold = slow = true; rtw_os_unlock();
	pthread_create(&t, NULL, sender, NULL);
	card_time(20000);
	scan_ends = 0;
	OK(rtw_sta_scan(&all) == 0);
	for (int i = 0; i < 400000 && !scan_ends; i++) {
		if (jam && S.scan_tries > tries) { jam = false; late++; }	/* this piece had to wait: the next try finds the card empty */
		if (away) {
			from = nsent;
			if (pieces == 2) OK(rtw_sta_tx_mgmt(0xd0, body, 4) == 0);	/* waits like the others */
			card_time(3000); host_settle();
			OK(nsent == from);
			rtw_os_lock(); wiphy_lock(rtw_wiphy);
			away = false;
			if (dev->scanning) rtw89_hw_scan_complete(dev, dev->scan_info.scanning_vif, false);
			wiphy_unlock(rtw_wiphy); rtw_os_unlock();
			pieces++;
			for (int k = 0; k < 20000 && nsent == from && !scan_ends; k++) card_time(50);
			moved += nsent != from;
			tries = S.scan_tries;
			jam = pieces >= 4 && pieces < 16;
		}
		card_time(50);
	}
	jam = false; keep_sending = false; card_time(20000); rtw_os_lock(); slow = hold = false; card_release(); rtw_os_unlock();
	OK(late == 12);						/* more than ten late pieces in one scan don't end it */
	OK(scan_ends == 1 && scan_error == 0);
	OK(pieces == scans - first && pieces == 6 + 27);	/* 11 channels with probes two by two, 27 without one by one: nobody waits for more */
	OK(moved >= pieces - 1);				/* frames went out after each */
	printf("  a scan while sending: %u pieces, %u frames taken meanwhile\n", pieces, taken);
	/* and called off in the middle, between two pieces too */
	for (int k = 0; k < 2; k++) {
		scan_ends = 0;
		OK(rtw_sta_scan(&all) == 0);
		for (int i = 0; i < 20000 && !away; i++) card_time(50);
		if (k) { rtw_os_lock(); wiphy_lock(rtw_wiphy); away = false; rtw89_hw_scan_complete(dev, dev->scan_info.scanning_vif, false); wiphy_unlock(rtw_wiphy); rtw_os_unlock(); }
		away = false;
		rtw_sta_scan_abort();
		for (int i = 0; i < 40000 && !scan_ends; i++) card_time(50);
		OK(scan_ends == 1 && scan_error == -ECANCELED); OK(!S.hold && !S.scanning);
		away = false;
	}
}

static void test_receive(void)
{
	u8 f[1640] = { 0x88, 0x42, 0, 0, 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 9 };
	u32 i = 0, full = 0;
	f[29] = 0x20; memcpy(f + 34, "\xaa\xaa\x03\0\0\0\x08\0", 8);
	rx_next = rx_got = rx_wrong = 0;
	/* 5000 frames in bursts larger than the ring of 256 */
	while (i < 5000) {
		rtw_os_lock();
		for (u32 k = 0; k < 400 && i < 5000; k++) {
			u32 len = 4 + i % 1500;
			put_unaligned_le16((u16)(i << 4), f + 22);
			f[26] = (u8)(i + 1); f[27] = (u8)((i + 1) >> 8);		/* the packet number; the card leaves it and the checksum in place */
			put_unaligned_le32(i, f + 42);
			for (u32 b = 4; b < len; b++) f[42 + b] = (u8)(i * 7 + b);
			if (!card_rx(0, 0, 4u << 16, 1u | 1u << 2, f, 42 + len + 8 + 4)) { full++; break; }
			i++;
		}
		rtw_os_unlock();
		card_time(100);
	}
	OK(wait_until(&rx_got, 5000)); OK(rx_wrong == 0 && full);
	printf("  %u frames in, %u wrong, the ring was full %u times\n", rx_got, rx_wrong, n.rx_full);
}

static void test_rekey(void)
{
	static u8 key[16];
	for (int round = 0; round < 20; round++) {
		rtw_os_lock();
		memset(&rk, 0, sizeof rk); rk.pn = 0x20000 + (u32)round * 1000; rk.sn = 3000 + (u32)round * 100; rk.step = 1;
		rk.late = round % 3 == 1; irqs_on = round % 3 != 2;	/* a slow card; interrupts that come late */
		new_seen = old_seen = 0; watch_keys = true;
		rtw_os_unlock();
		/* other commands since the last key, some ten a second in life. Their numbers have eight bits: after 128 of them the card's
		 * answer to the last change of a key looks as if it came after this one */
		rtw_os_lock(); dev->fw.h2c_seq += (u8)(round * 37); rtw_os_unlock();
		key[0] = (u8)(20 + round);
		OK(rtw_sta_set_key(1, 0, key, NULL) == 0);
		irqs_on = true;
		wait_until(&new_seen, 40);
		OK(rk.new_out == 40 && new_seen == 40); OK(old_seen == 41);
		if (new_seen != 40 || old_seen != 41) { printf("  key %d: %u of 40 frames under the new key came through, %u of %u under the old one\n", round, new_seen, old_seen, rk.old_out); break; }
	}
	watch_keys = false; rk.step = 0;
}

/* what Linux did in the reference run: up, two scans, WPA2 on channel 36, some data, away and down */
/* The access point falls silent. The RTL8852C's firmware counts beacons itself and reports it, once for each time it is told to watch:
 * we pass it on, have it watch again, and don't count a second time. The RTL8852A's doesn't count, so rtw89_sta.c does, every second */
static void firmware_missed(u32 macid, u32 type)
{
	u32 c[3] = { 1 | 1u << 2 | 0xdu << 8, 12, macid | type << 8 };	/* MAC, offload, beacon filter */
	rtw_os_lock(); card_rx(0, 10, 0, 0, c, 12); rtw_os_unlock();
	all_heard();
}
static void a_beacon(void)
{
	rtw_os_lock();
	struct sk_buff *s = dev_alloc_skb(500);
	skb_put_data(s, beacon, 72); skb_put_zero(s, 4);
	memset(IEEE80211_SKB_RXCB(s), 0, sizeof(struct ieee80211_rx_status)); IEEE80211_SKB_RXCB(s)->freq = 5180;
	ieee80211_rx_napi(S.hw, NULL, s, NULL);
	rtw_os_unlock();
}
static void seconds(int n, bool beacons, bool scanning)
{
	for (int i = 0; i < n; i++) {
		if (beacons) a_beacon();
		rtw_os_lock(); S.scanning = scanning; rtw_os_delay_us(1000000); rtw_os_unlock(); all_heard(); rtw_sta_poll();
	}
	rtw_os_lock(); S.scanning = false; rtw_os_unlock();
}
static void test_ap_silent_uncounted(void)
{
	lost = 0;
	seconds(10, true, false); OK(!lost);
	seconds(4, false, false); OK(!lost);
	seconds(1, true, false); seconds(4, false, false); OK(!lost);		/* it was there: from the start again */
	seconds(10, false, true); OK(!lost);				/* on other channels: it can't hear any. But what was counted stays, */
	seconds(1, false, false); OK(lost == 1);			/* or macOS, which looks around all the time, never notices */
	seconds(5, false, false); OK(lost == 2);				/* and again, should it stay */
	seconds(10, true, false); OK(lost == 2);
	printf("  an access point without power: noticed after 5 seconds, %u of 2 times\n", lost);
}
static void test_ap_silent(void)
{
	u32 me, commands;
	if (OURS_TO_COUNT) { test_ap_silent_uncounted(); return; }
	rtw_os_lock(); me = S_MACID(dev); rtw_os_unlock();
	lost = 0;
	for (int i = 0; i < 20; i++) { rtw_os_lock(); rtw_os_delay_us(1000000); rtw_os_unlock(); all_heard(); rtw_sta_poll(); }
	OK(!lost);
	firmware_missed(me + 1, RTW89_BCN_FLTR_BEACON_LOSS); OK(!lost);	/* somebody else's */
	firmware_missed(me, RTW89_BCN_FLTR_NOTIFY); OK(!lost);
	commands = n.h2c;
	firmware_missed(me, RTW89_BCN_FLTR_BEACON_LOSS); OK(lost == 1); OK(n.h2c > commands);
	firmware_missed(me, RTW89_BCN_FLTR_BEACON_LOSS); OK(lost == 2);
	printf("  an access point without power: the firmware's report passed on %u of 2 times\n", lost);
}

/* a block ack session is asked for with frames on their way: not before they are out, else the access point drops them */
static u32 requests(u32 from) { u32 k = 0; for (; from != nsent; from++) k += sent[from % 2048].d[0] == 0xd0 && sent[from % 2048].d[24] == 3 && !sent[from % 2048].d[25]; return k; }
static void test_session(void)
{
	u8 eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	u32 from = nsent, early;
	hold = true;
	rtw_os_lock(); S.sta->deflink.ht_cap.ht_supported = true;	/* (it was joined without, so the driver doesn't ask any more) */
	clear_bit(RTW89_TXQ_F_BLOCK_BA, &((struct rtw89_txq *)S.sta->txq[0]->drv_priv)->flags); rtw_os_unlock();
	for (int i = 0; i < 20; i++) rtw_sta_tx(eth, 60);
	for (int i = 0; i < 20000 && !S.tx_ba[0].late && !requests(from); i++) card_time(100);
	early = requests(from);
	OK(!early && S.tx_ba[0].state == BA_NONE && S.tx_ba[0].late);
	rtw_os_lock(); hold = false; card_release(); rtw_os_delay_us(6000000); rtw_os_unlock();
	for (int i = 0; i < 20000 && !requests(from); i++) { if (i % 20 == 0) rtw_sta_tx(eth, 60); card_time(100); }
	OK(requests(from) == early + 1);
	printf("  a block ack session: %u requests with frames on their way, %u after them\n", early, requests(from) - early);
}

static void finish_scan(void)
{
	for (int p = 0; p < 2; p++) {
		for (int i = 0; i < 20000 && !(S.scan && dev->scanning); i++) card_time(100);
		card_time(3000);
		rtw_os_lock(); wiphy_lock(rtw_wiphy);
		away = false;
		if (dev->scanning) rtw89_hw_scan_complete(dev, dev->scan_info.scanning_vif, false);
		wiphy_unlock(rtw_wiphy); rtw_os_unlock();
		for (int i = 0; i < 20000 && p == 0 && S.scanning && !S.scan; i++) card_time(100);
	}
	for (int i = 0; i < 20000 && S.scanning; i++) card_time(100);
}
static void hear(struct rtw_sta_bss *b)
{
	struct sk_buff *s;
	memcpy(b->bssid, ap, 6);
	rtw_os_lock();
	s = dev_alloc_skb(500);
	skb_put_data(s, beacon, 72); skb_put_zero(s, 4);
	memset(IEEE80211_SKB_RXCB(s), 0, sizeof(struct ieee80211_rx_status)); IEEE80211_SKB_RXCB(s)->freq = 5180; IEEE80211_SKB_RXCB(s)->signal = -45;
	ieee80211_rx_napi(S.hw, NULL, s, NULL);
	rtw_os_unlock();
}
static void trace_run(const char *file)
{
	static const u8 mac[6] = { 0x52, 0x54, 0x00, 0x88, 0x52, 0x0c }, tk[16] = { 1 }, gtk[16] = { 2 }, rsc[6] = { 0 };
	static const u8 rates[] = { 1, 8, 0x8c, 18, 0x98, 36, 0xb0, 72, 96, 108, 221, 24, 0, 0x50, 0xf2, 2, 1, 1, 0, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 0x5e, 0, 0x62, 0x32, 0x2f, 0 };
	struct rtw_sta_bss b = { .channel = 36, .beacon_int = 100, .capability = 0x11, .ies = rates, .ies_len = sizeof rates };
	struct rtw_sta_scan all = { 0 };
	u8 body[300], eth[600] = { 2, 0, 0, 0, 0, 9, 0x52, 0x54, 0, 0x88, 0x52, 0x0c, 8, 0, 0x45 };
	static const u8 open[6] = { 0, 0, 1, 0, 0, 0 };
	memcpy(ap, "\x02\x61\x6e\x61\x74\x07", 6); memcpy(beacon + 10, ap, 6); memcpy(beacon + 16, ap, 6);	/* the QEMU card's network */
	trace = fopen(file, "w");
	OK(probe() == 0); OK(rtw_sta_start(mac) == 0);
	for (int k = 0; k < 2; k++) { OK(rtw_sta_scan(&all) == 0); finish_scan(); }
	hear(&b);
	OK(rtw_sta_join(&b) == 0); OK(rtw_sta_tx_mgmt(0xb0, open, 6) == 0); OK(rtw_sta_authenticated() == 0);
	OK(rtw_sta_assoc_body(body, sizeof body, (const u8 *)"anathema-5g-wpa", 15, (const u8 *)"\x30\x02\x01\x00", 4) > 0);
	OK(rtw_sta_associated(1, rates, sizeof rates) == 0);
	OK(rtw_sta_set_key(1, 0, tk, NULL) == 0); OK(rtw_sta_set_key(0, 1, gtk, rsc) == 0); OK(rtw_sta_authorize() == 0);
	for (int i = 0; i < 300; i++) { rtw_sta_tx(eth, 600); card_time(1000); }
	card_time(100000);
	rtw_sta_leave(0); rtw_sta_stop(); rtw_sta_remove(); gone(__LINE__);
	fclose(trace); trace = NULL;
}

#include "stand.h"
void rtw_firmware_spoke(struct rtw89_dev *d, const struct sk_buff *c2h);	/* rtw89_watch.c */
static void commands_unanswered(void) { dev->fw.h2c_seq += 20; }
static void commands_answered(void) { struct sk_buff *s = dev_alloc_skb(16); memset(skb_put(s, 16), 0, 16); for (int i = 0; i < 40; i++) rtw_firmware_spoke(dev, s); dev_kfree_skb(s); }
/* The firmware goes silent and is given up. Until the card starts anew its rings stay as they are, and once it can write to memory
 * again it hands in what it has received. By then the station, its queues, the keys and the scan are freed: nothing of the driver may
 * still point at them (seen in macOS: a panic in the receive path). STEP 1 with a scan under way */
static void give_up_joined(struct rtw_sta_bss *b, int step)
{
	static const u8 key[16] = { 7, 7 };
	struct rtw_sta_scan all = { 0 };
	struct rtw89_sta_link *link;
	u8 f[142] = { 0x88, 0x42, 0, 0, 0x00, 0xe0, 0x4c, 0x12, 0x34, 0x56, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 9 };
	u32 in = 0, id;
	f[29] = 0x20;
	OK(rtw_sta_start(NULL) == 0);
	a_beacon();
	OK(rtw_sta_join(b) == 0); OK(rtw_sta_authenticated() == 0); OK(rtw_sta_associated(1, beacon + 36, 36) == 0); OK(rtw_sta_set_key(1, 0, key, NULL) == 0); OK(rtw_sta_authorize() == 0);
	test_receive();
	if (!step) { ENTER(); commands_answered(); LEAVE(); test_stand(commands_unanswered, commands_answered, 33); }
	scan_ends = 0;
	if (step) {
		away = false;
		OK(rtw_sta_scan(&all) == 0);
		for (int i = 0; i < 40000 && !away; i++) card_time(50);
		OK(away && dev->scanning);
	}
	rtw_os_lock(); wiphy_lock(rtw_wiphy);
	link = rtw89_sta_get_link_inst((struct rtw89_sta *)S.sta->drv_priv, 0); id = link->mac_id;
	OK(dev->assoc_link_on_macid[id] == link);
	list_add_tail(&((struct rtw89_txq *)S.sta->txq[0]->drv_priv)->list, &dev->ba_list);		/* a block ack session is due */
	ieee80211_restart_hw(S.hw);
	wiphy_unlock(rtw_wiphy); rtw_os_unlock();
	if (step) rtw_sta_scan_abort();
	rtw_sta_leave(0);
	for (int i = 0; i < 100; i++) {
		rtw_os_lock();
		put_unaligned_le16((u16)(i << 4), f + 22);
		in += card_rx(0, 0, 4u << 16, 1u | 1u << 2, f, sizeof f);
		rtw_os_unlock();
		card_time(100);
	}
	OK(in == 100);
	rtw_os_lock();
	OK(!dev->assoc_link_on_macid[id] && list_empty(&dev->ba_list) && list_empty(&dev->hal.entity_mgnt.active_list) && !dev->total_sta_assoc);
	OK(bitmap_empty(dev->cam_info.sec_cam_map, RTW89_MAX_SEC_CAM_NUM) && bitmap_empty(dev->hal.entity_map, NUM_OF_RTW89_CHANCTX));
	rtw_os_unlock();
	rtw_sta_stop(); rtw_os_bus_master(NULL, false);
	OK(!dev->scanning && !dev->scan_info.scanning_vif && list_empty(&dev->scan_info.chan_list));
	away = false;
	OK(!step || (scan_ends == 1 && scan_error == -ECANCELED));
	/* and it works again */
	OK(rtw_sta_start(NULL) == 0);
	OK(rtw_sta_scan(&all) == 0);
	finish_scan();
	a_beacon();
	OK(rtw_sta_join(b) == 0); OK(rtw_sta_authenticated() == 0); OK(rtw_sta_associated(1, beacon + 36, 36) == 0); OK(rtw_sta_set_key(1, 0, key, NULL) == 0); OK(rtw_sta_authorize() == 0);
	test_receive();
	rtw_sta_stop(); rtw_os_bus_master(NULL, false);
}

/* the same in a scan without a network */
static void give_up_scanning(void)
{
	struct rtw_sta_scan all = { 0 };
	scan_ends = 0; away = false;
	OK(rtw_sta_start(NULL) == 0);
	OK(rtw_sta_scan(&all) == 0);
	for (int i = 0; i < 40000 && !away; i++) card_time(50);
	OK(away && dev->scanning);
	rtw_os_lock(); wiphy_lock(rtw_wiphy); ieee80211_restart_hw(S.hw); wiphy_unlock(rtw_wiphy); rtw_os_unlock();
	rtw_sta_stop(); rtw_os_bus_master(NULL, false);
	OK(scan_ends == 1 && scan_error == -ECANCELED);
	OK(!dev->scanning && !dev->scan_info.scanning_vif && list_empty(&dev->scan_info.chan_list));
	away = false;
	OK(rtw_sta_start(NULL) == 0);
	OK(rtw_sta_scan(&all) == 0);
	finish_scan();
	rtw_sta_stop(); rtw_os_bus_master(NULL, false);
	OK(scan_ends == 2 && scan_error == 0);
}

/* ---- works left behind. The driver's memory is freed while the two worker threads live on: whatever is still queued is freed memory in
 * their lists, and the next look at the list is a panic ---- */
static volatile int walked, late_runs;
static void walk_fn(struct work_struct *w) { walked++; }
static void walk_wiphy_fn(struct wiphy *y, struct wiphy_work *w) { walked++; }
static void spy_fn(struct work_struct *w) { if (!dev->fw.req.firmware) late_runs++; else rtw_work_queue(w, 0, false); }
static const struct pci_driver *real_drv;
static void spied_remove(struct pci_dev *p)		/* a work that is due all the time while the driver goes (queued here: before, its thread would hardly let go of the lock) */
{
	INIT_WORK(&dev->ba_work, spy_fn); rtw_work_queue(&dev->ba_work, 0, false);
	real_drv->remove(p);
	/* our own works, queued after ieee80211_unregister_hw() took them out: nothing we know of does that today, but the next probe would wipe them in the list */
	struct work_struct *ours[] = { &S.scan_work.work.w, &S.mlme.work.w, &S.ba_work.work.w, &S.reorder_work.work.w };
	for (u32 i = 0; i < ARRAY_SIZE(ours); i++) OK(rtw_work_queue(ours[i], 60000, true));
}

static void walk(void)			/* both threads go through their lists */
{
	static struct work_struct a; static struct wiphy_work b;
	rtw_os_lock();
	walked = 0;
	INIT_WORK(&a, walk_fn); wiphy_work_init(&b, walk_wiphy_fn);
	rtw_work_queue(&a, 0, false); rtw_work_queue(&b.w, 0, false);
	rtw_os_unlock();
	for (int i = 0; i < 20000 && walked < 2; i++) card_time(100);
	OK(walked == 2);
}

static void joined(struct rtw_sta_bss *b)
{
	static const u8 key[16] = { 7, 7 };
	OK(rtw_sta_start(NULL) == 0);
	a_beacon();
	OK(rtw_sta_join(b) == 0); OK(rtw_sta_authenticated() == 0); OK(rtw_sta_associated(1, beacon + 36, 36) == 0); OK(rtw_sta_set_key(1, 0, key, NULL) == 0); OK(rtw_sta_authorize() == 0);
}

/* the firmware crashes during a fast upload: the driver stops the core by itself (level 2), frames still wait, and only then is the card given up */
static void crash_sending(struct rtw_sta_bss *b)
{
	u8 eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	bool armed = false, stopped = false; int after = 0;
	OK(probe() == 0); joined(b);
	rtw_os_lock();
	hold = true;
	rtw89_sta_get_link_inst((struct rtw89_sta *)S.sta->drv_priv, 0)->max_agg_wait = 4;	/* as the card's report of a fast rate sets it */
	rtw89_ser_notify(dev, MAC_AX_ERR_L2_ERR_AH_DMA);
	rtw_os_unlock();
	for (int i = 0; i < 40000 && !armed && after < 200; i++) {
		for (int k = 0; k < 4; k++) rtw_sta_tx(eth, 60);
		rtw_os_lock();
		dev->stats.tx_tfc_lv = RTW89_TFC_HIGH;
		stopped = !test_bit(RTW89_FLAG_RUNNING, dev->flags);
		after += stopped;
		armed = stopped && dev->txq_reinvoke_work.work.pending;
		if (armed) mod_delayed_work(dev->txq_wq, &dev->txq_reinvoke_work, 60000);	/* the thread that is due comes late */
		rtw_os_unlock();
		card_time(100);
	}
	for (int i = 0; i < 40000 && !S.dead; i++) card_time(100);		/* the driver has asked for a restart: only then is it stopped from outside */
	OK(stopped); OK(!armed); OK(S.dead); printf("  crash while sending: core stopped, %d looks later, FW_RDY %d\n", after, test_bit(RTW89_FLAG_FW_RDY, dev->flags));
	rtw_sta_stop(); rtw_os_bus_master(NULL, false); hold = false;
	rtw_sta_remove(); gone(__LINE__); walk();
}

/* the memory goes while a work inside it runs: asleep it lets go of the lock, and before it ends it queues itself once more */
static struct sleeper { struct work_struct w; int in, out; } *sleeper;
static void sleeper_fn(struct work_struct *w)
{
	struct sleeper *s = container_of(w, struct sleeper, w);
	s->in++;
	msleep(20);
	if (s->in == 1) rtw_work_queue(w, 60000, false);
	s->out++;
}
static void freed_running(void)
{
	rtw_os_lock();
	sleeper = kzalloc(sizeof *sleeper, GFP_KERNEL);
	INIT_WORK(&sleeper->w, sleeper_fn); rtw_work_queue(&sleeper->w, 0, false);
	rtw_os_unlock();
	for (int i = 0; i < 20000 && !READ_ONCE(sleeper->in); i++) card_time(20);
	rtw_os_lock();
	OK(sleeper->in == 1 && !sleeper->out);		/* or this proves nothing */
	rtw_works_forget(sleeper, sizeof *sleeper);
	OK(sleeper->out == 1); OK(!sleeper->w.pending);
	if (sleeper->out == 1 && !sleeper->w.pending) kfree(sleeper);
	rtw_os_unlock();
	walk();
}

static const struct ieee80211_ops *real_ops;
static struct work_struct *of_vif[4];
static void queue_of_vif(void) { for (u32 i = 0; i < ARRAY_SIZE(of_vif); i++) OK(rtw_work_queue(of_vif[i], 60000, true)); }
static void late_stop(struct ieee80211_hw *hw, bool suspend)	/* the interface's works, queued after the driver's remove_interface cancelled them: as above, only our own rule is left to find them */
{
	real_ops->stop(hw, suspend);
	queue_of_vif();
}

/* every work there is, still queued as the card is given up */
static void works_left(struct rtw_sta_bss *b)
{
	struct rtw89_vif_link *l; struct ieee80211_ops ops;
	OK(probe() == 0); joined(b);
	rtw_os_lock();
	l = rtw89_vif_get_link_inst((struct rtw89_vif *)S.vif->drv_priv, 0);
	of_vif[0] = &l->update_beacon_work.w; of_vif[1] = &l->csa_beacon_work.work.w; of_vif[2] = &l->mcc_gc_detect_beacon_work.work.w;
	of_vif[3] = &((struct rtw89_vif *)S.vif->drv_priv)->roc.roc_work.work.w;
	queue_of_vif();
	real_ops = S.hw->ops; ops = *real_ops; ops.stop = late_stop; S.hw->ops = &ops;
	rtw_os_unlock();
	rtw_sta_stop(); rtw_os_bus_master(NULL, false); walk();
	rtw_os_lock();
	S.hw->ops = real_ops;
	struct work_struct *of_dev[] = { &dev->ba_work, &dev->txq_work, &dev->txq_reinvoke_work.work, &dev->forbid_ba_work.work, &dev->load_firmware_work, &dev->ser.ser_hdl_work, &dev->ser.ser_alarm_work.work,
		&dev->track_work.work.w, &dev->track_ps_work.work.w, &dev->chanctx_work.work.w, &dev->coex_act1_work.work.w, &dev->coex_bt_devinfo_work.work.w, &dev->coex_rfk_chk_work.work.w,
		&dev->cfo_track_work.work.w, &dev->mcc_prepare_done_work.work.w, &dev->tx_wait_work.work.w, &dev->antdiv_work.work.w, &dev->c2h_work.w, &dev->ips_work.w, &dev->cancel_6ghz_probe_work.w,
		&dev->btc.eapol_notify_work.w, &dev->btc.arp_notify_work.w, &dev->btc.dhcp_notify_work.w, &dev->btc.icmp_notify_work.w, &S.scan_work.work.w, &S.mlme.work.w, &S.ba_work.work.w, &S.reorder_work.work.w };
	for (u32 i = 0; i < ARRAY_SIZE(of_dev); i++) { rtw_work_queue(of_dev[i], 60000, true); OK(of_dev[i]->pending); }
	rtw_os_unlock();
	rtw_sta_remove(); gone(__LINE__); walk();
	/* and one that queues itself again and again must not run on what is freed already */
	OK(probe() == 0);
	rtw_os_lock();
	late_runs = 0; real_drv = S.drv;
	struct pci_driver spied = *real_drv; spied.remove = spied_remove; S.drv = (void *)&spied;
	rtw_os_unlock();
	rtw_sta_remove(); S.drv = (void *)real_drv;
	gone(__LINE__); OK(!late_runs); walk();
	OK(probe() == 0); walk();		/* and the next start, which wipes our own */
	rtw_sta_remove(); gone(__LINE__); walk();
	freed_running();
}

/* the card is given up in the middle of leaving, while the driver waits for the answer to a key */
static int dying_set_key(struct ieee80211_hw *hw, enum set_key_cmd cmd, struct ieee80211_vif *v, struct ieee80211_sta *s, struct ieee80211_key_conf *k)
{
	if (cmd == DISABLE_KEY && !S.dead) ieee80211_restart_hw(hw);
	return real_ops->set_key(hw, cmd, v, s, k);
}
static void dies_leaving(struct rtw_sta_bss *b)
{
	struct ieee80211_ops ops; u32 id;
	OK(probe() == 0); joined(b);
	rtw_os_lock();
	id = rtw89_sta_get_link_inst((struct rtw89_sta *)S.sta->drv_priv, 0)->mac_id;
	list_add_tail(&((struct rtw89_txq *)S.sta->txq[0]->drv_priv)->list, &dev->ba_list);
	real_ops = S.hw->ops; ops = *real_ops; ops.set_key = dying_set_key; S.hw->ops = &ops;
	rtw_os_unlock();
	rtw_sta_leave(0);
	rtw_os_lock();
	OK(S.dead); OK(!dev->assoc_link_on_macid[id] && list_empty(&dev->ba_list) && !dev->total_sta_assoc);
	S.hw->ops = real_ops;
	rtw_os_unlock();
	rtw_sta_stop(); rtw_os_bus_master(NULL, false); rtw_sta_remove(); gone(__LINE__); walk();
}

#include "nomem.h"
int main(void)
{
	struct rtw_sta_bss b = { .channel = 36, .beacon_int = 100, .capability = 1, .ies = beacon + 36, .ies_len = 36 };
	static const u8 key[16] = { 7, 7 };
	unsigned long t;
	int r;
	host_fw_dir = getenv("RTW89_FW");
	if (!host_fw_dir)
		return 0;
	make_efuse(); host_on_master = on_master;
	host_clock = card_clock; host_sleeps = card_time;
	rtw_lnx_start(); host_threads();
	pthread_create(&t, NULL, irq_thread_main, NULL);
	if (getenv("RTW89_TRACE")) {
		trace_run(getenv("RTW89_TRACE"));
		printf("rtw89 trace: %d of %d checks failed, %u complaints\n", bad, checks, faults);
		exit(bad || faults);
	}
	if (getenv("NOMEM_ONLY")) {
		memcpy(b.bssid, ap, 6); test_nomem(&b);
		printf("rtw89 no memory: %d checks, %d failed, %u complaints of the card\n", checks, bad, faults);
		exit(bad || faults);
	}
	test_download();
	if (getenv("STAND_ONLY")) {			/* mutants_stand.sh */
		memcpy(b.bssid, ap, 6); give_up_joined(&b, 0);
		printf("rtw89 stand: %d checks, %d failed, %u complaints of the card\n", checks, bad, faults);
		exit(bad || faults);
	}
	for (int round = 0; round < 3; round++) {
		early = round == 1; early_frames = 0;
		r = rtw_sta_start(NULL);
		if (r) printf("  start: %d; last register %x, %u times; last word: %s", r, polled_at, polls, host_last);
		OK(r == 0);
		if (r) break;
		if (round == 1) {
			u32 left = frames_wait(), came = early_frames;
			OK(!early && came > 100); OK(left == 0);
			/* and the news of a frame gets lost, whatever the way, with the ring full: none is ever reported again */
			irqs_on = false;
			rtw_os_lock(); bool full = ring_full(); R(0x10b4) = 0; rtw_os_unlock();
			u32 lost_news = frames_wait();
			irqs_on = true;
			OK(full); OK(lost_news == 0);
			printf("  %u frames came during the start, %u of them wait for ever; the ring full without a word: %u\n", came, left, lost_news);
			test_commands();
		}
		if (round == 2) {
			memcpy(b.bssid, ap, 6);
			a_beacon();
			OK((r = rtw_sta_join(&b)) == 0); OK(rtw_sta_authenticated() == 0); OK(rtw_sta_associated(1, beacon + 36, 36) == 0); OK(rtw_sta_set_key(1, 0, key, NULL) == 0); OK(rtw_sta_authorize() == 0);
			test_transmit(); test_scan_joined(); test_receive(); test_rekey(); test_ap_silent(); test_session();
			/* and out of the middle of it all */
			hold = true;
			u8 eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
			for (int i = 0; i < 100; i++) rtw_sta_tx(eth, 60);
		}
		rtw_sta_stop(); rtw_os_bus_master(NULL, false);		/* as rtw_xnu_run(false) */
		hold = false;
	}
	give_up_joined(&b, 0); give_up_joined(&b, 1); give_up_scanning();
	/* the card vanishes in the middle of a transfer. What it had read as an index into a ring was all ones, far behind the ring's end */
	OK(rtw_sta_start(NULL) == 0);
	a_beacon();
	OK((r = rtw_sta_join(&b)) == 0); if (r) printf("  join: %d\n", r); OK(rtw_sta_authenticated() == 0); OK(rtw_sta_associated(1, beacon + 36, 36) == 0); OK(rtw_sta_set_key(1, 0, key, NULL) == 0); OK(rtw_sta_authorize() == 0);
	test_receive();
	rtw_os_lock(); last_irqs = 50; vanished = true; u32 were = n.irqs; rtw_os_unlock();
	for (int i = 0; i < 300; i++) { u8 eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 }; rtw_sta_tx(eth, 60); host_kicked = 1; card_time(1000); }
	OK(n.irqs - were >= 50); OK(rx_got == 5000 && rx_wrong == 0);
	rtw_sta_poll(); rtw_sta_stop(); rtw_os_bus_master(NULL, false);
	rtw_sta_remove(); gone(__LINE__); walk(); OK(master_on >= 3 && master_off >= 3);
	vanished = false; last_irqs = 0;
	if (!getenv("WORKS")) test_nomem(&b);
	{ int only = getenv("WORKS") ? *getenv("WORKS") - 48 : 0;	/* 1, 2, 3: one of them */
	if (!only || only == 1) crash_sending(&b);
	if (!only || only == 2) works_left(&b);
	if (!only || only == 3) dies_leaving(&b); }
	printf("rtw89 pci: %d checks, %d failed, %u complaints of the card\n", checks, bad, faults);
	exit(sentEnd("rtw89 unset", 500) || bad || faults);
}
