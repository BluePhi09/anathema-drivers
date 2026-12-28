/*
 * The driver for Realtek's Wi-Fi 5 cards never sends the command that burns a byte into the card's fuses: linux/efuse.c itself
 * over the few registers it uses, with right answers, all ones, and one odd answer in fifty. The bytes it reads are the card's.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/rtw88/linux/efuse.c"
bool rtw88_may_say(void) { return false; }
int printf(const char *, ...);
int puts(const char *);

static u64 clock_ns;
u64 rtw_os_now_ns(void) { return clock_ns += 1000; }
void rtw_os_delay_us(u32 us) { clock_ns += us * 1000ull; }
void rtw_os_sleep_us(u64 us) { clock_ns += us * 1000ull; }
void rtw_os_log(const char *f, ...) { }

static const struct { const char *name; int id; u32 size, ldo, on; } chips[] = {
	{ "8821c", RTW_CHIP_TYPE_8821C, 512, 0x34, 1u << 31 }, { "8822b", RTW_CHIP_TYPE_8822B, 1024, 0x34, 1u << 31 },
	{ "8822c", RTW_CHIP_TYPE_8822C, 512, 0x28, 1u << 8 }, { "8723d", RTW_CHIP_TYPE_8723D, 512, 0x34, 1u << 31 },
	{ "8723b", RTW_CHIP_TYPE_8723B, 512, 0x34, 1u << 31 } }, *C;
#define OTHER 0x05a40000u		/* bits 18 to 30 of the command register: must stay */
#define LDO 0x35630012u			/* other fields next to the voltage: must stay */
static u8 fuse[1024];
static u32 reg30, regs[2], seed;	/* 0x30; 0x28 and 0x34 */
static unsigned bad, burnt, spoilt, hot, writes, odd, access;
static bool gone;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", C->name); printf(__VA_ARGS__); puts(""); } } while (0)

static u32 rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }
static u32 rd32(struct rtw_dev *d, u32 a)
{
	u32 v = a == 0x28 ? regs[0] : a == 0x34 ? regs[1] : 0;
	if (a == 0x30) v = reg30 = OTHER | (reg30 & 0x3ff00) | fuse[(reg30 >> 8 & 0x3ff) % C->size] | 1u << 31;	/* read: the flag is up */
	if (gone) return ~0u;
	if (odd && rnd() % odd == 0) return rnd() & 1 ? ~0u : rnd() << 12 ^ rnd();
	return v;
}
static u8 rd8(struct rtw_dev *d, u32 a) { return (u8)(rd32(d, a & ~3u) >> (a & 3) * 8); }
static void wr32(struct rtw_dev *d, u32 a, u32 v)
{
	u32 volt = regs[C->ldo == 0x34];
	writes++;
	if (a == 0x30) {
		burnt += v >> 31; hot += (volt & C->on) != 0;
		spoilt += (v & 0x7ffc0000) != OTHER;
		reg30 = v;
	} else {
		u32 *r = &regs[a == 0x34];
		spoilt += (v ^ *r) & ~(a == C->ldo ? C->on : 0) & ~(a == 0x34 ? 0x300u : 0) ? 1 : 0;
		hot += a == C->ldo && v & C->on & ~*r;		/* switched on */
		*r = v;
	}
}
static void wr8(struct rtw_dev *d, u32 a, u8 v)
{
	u32 s = (a & 3) * 8, w = a >> 2 == 0x28 >> 2 ? regs[0] : regs[1];
	if (a == 0xcf) { access = v; return; }
	wr32(d, a & ~3u, (w & ~(0xffu << s)) | (u32)v << s);
}
static void grant(struct rtw_dev *d, bool on) { rtw_write8(d, 0xcf, on ? 0x69 : 0); }
static void ldo25(struct rtw_dev *d, bool on)		/* as the chips' files do it; for the driver as it was */
{
	u32 at = C->ldo == 0x34 ? 0x37 : 0x29; u8 bit = C->ldo == 0x34 ? 0x80 : 1, v = rtw_read8(d, at);
	rtw_write8(d, at, on ? v | bit : v & ~bit);
}
static void power_on(void) { regs[0] = LDO; regs[1] = LDO; regs[C->ldo == 0x34] |= C->on; reg30 = OTHER; }

int main(void)
{
	static struct rtw_dev d; static struct rtw_chip_info ci; static struct rtw_chip_ops co; static struct rtw_hci_ops ho;
	static u8 map[1024];
	ho.read32 = rd32; ho.read8 = rd8; ho.write32 = wr32; ho.write8 = wr8; co.cfg_ldo25 = ldo25;
	d.hci.ops = &ho; d.chip = &ci; ci.ops = &co;
	for (C = chips; C < chips + ARRAY_SIZE(chips); C++) {
		unsigned good = 0, failed = 0; u8 b;
		ci.id = C->id; d.efuse.physical_size = C->size; co.efuse_grant = C->id == RTW_CHIP_TYPE_8723D || C->id == RTW_CHIP_TYPE_8723B ? grant : NULL;
		seed = 1; for (u32 i = 0; i < C->size; i++) fuse[i] = (u8)rnd();
		burnt = spoilt = hot = odd = 0; gone = false;
		/* right answers: all the bytes, one after the other and singly, right after each other */
		power_on(); regs[1] |= 0x100;			/* the other bank */
		T(!rtw_dump_physical_efuse_map(&d, map) && !memcmp(map, fuse, C->size), "the map is not the card's");
		T(!(regs[1] & 0x300), "the bank was not switched");
		for (u32 i = 0; i < C->size; i++) T(!rtw_read8_physical_efuse(&d, (u16)i, &b) && b == fuse[i], "byte %u is %02x, not %02x", i, b, fuse[i]);
		T(!burnt && !spoilt && !hot, "%u commands burn, %u writes spoil other fields, %u with the voltage on", burnt, spoilt, hot);
		/* the voltage at a later start, without a map being read; and nothing written when it is off */
		power_on(); T(!rtw_efuse_ldo25_off(&d) && !(regs[C->ldo == 0x34] & C->on), "the voltage stays on");
		writes = 0; T(!rtw_efuse_ldo25_off(&d) && !writes, "the voltage was off, and written");
		/* a card that is gone: nothing is written, and it does not take long */
		power_on(); gone = true; writes = 0; access = 0;
		T(rtw_dump_physical_efuse_map(&d, map) && rtw_read8_physical_efuse(&d, 5, &b) && b == EFUSE_READ_FAIL && rtw_efuse_ldo25_off(&d), "a gone card is no error");
		T(!writes && !access, "%u writes to a gone card, access %x", writes, access);
		/* one odd answer in fifty */
		gone = false; odd = 50; burnt = spoilt = hot = 0;
		for (int r = 0; r < 300; r++) {
			power_on();
			if (rtw_efuse_ldo25_off(&d) || rtw_dump_physical_efuse_map(&d, map)) { failed++; continue; }
			good++;
			for (u32 i = 0; i < 19; i++) rtw_read8_physical_efuse(&d, (u16)(i * 7), &b);
		}
		T(!burnt, "odd answers: %u commands burn", burnt);
		T(!spoilt && !hot, "odd answers: %u writes spoil other fields, %u with the voltage on", spoilt, hot);
		T(good && failed, "odd answers: %u starts, %u refused", good, failed);
		printf("rtw88 fuses %s: %s (with odd answers %u of 300 starts refused)\n", C->name, bad ? "FAILED" : "ok", failed);
	}
	return bad != 0;
}
