/*
 * linux/efuse.c's choice of the fuse bank (RTL8852A): the register also holds what blowing fuses needs, so it is written only
 * from an answer that can be right, and only the bank changes.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/rtw89/linux/efuse.c"
int printf(const char *, ...);
int fflush(void *);

static u32 reg, ans[2], wrote;
static int bad, reads, writes, others;
static bool odd;
static u32 rd(struct rtw89_dev *d, u32 a)
{
	if (a != R_AX_EFUSE_CTRL_1) { others++; return ~0u; }
	return odd ? ans[reads++ & 1] : (reads++, reg);
}
static void wr(struct rtw89_dev *d, u32 a, u32 v)
{
	if (a != R_AX_EFUSE_CTRL_1) { others++; return; }
	writes++; reg = wrote = v;
}
static const struct rtw89_hci_ops ops = { .read32 = rd, .write32 = wr };
static const struct rtw89_io_ops io = { .write32 = wr };
static struct rtw89_chip_info chip;
static struct rtw89_dev dev;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); printf("\n"); fflush(NULL); } } while (0)

static int go(enum rtw89_core_chip_id id, u32 r, bool o, u32 a, u32 b)
{
	chip.chip_id = id; dev.chip = &chip; dev.hci.ops = &ops; dev.io = &io;
	reg = r; odd = o; ans[0] = a; ans[1] = b; reads = writes = 0; wrote = 0;
	return rtw89_switch_efuse_bank(&dev, RTW89_EFUSE_BANK_WIFI);
}

int main(void)
{
	u8 map[4];
	int r;

	r = go(RTL8852A, 0x5a5a5c5a, false, 0, 0);
	T(r == 0 && writes == 0, "the bank was right: %d, %d writes", r, writes);
	r = go(RTL8852A, 0x5a5a5d5a, false, 0, 0);
	T(r == 0 && writes == 1 && wrote == 0x5a5a5c5a, "the other bank: %d, %d writes, %08x", r, writes, wrote);
	r = go(RTL8852A, 0, true, ~0u, ~0u);
	T(r == -EIO && writes == 0, "all ones: %d, %d writes", r, writes);
	r = go(RTL8852A, 0, true, 0x5a5a5d5a, 0x7a5a5d5a);
	T(r == -EIO && writes == 0, "two answers: %d, %d writes", r, writes);
	r = go(RTL8852A, 0, true, 0x5a5a5d5a, ~0u);
	T(r == -EIO && writes == 0, "gone between the two: %d, %d writes", r, writes);
	r = go(RTL8852C, 0, true, ~0u, ~0u);
	T(r == 0 && reads == 0 && writes == 0, "another chip has no banks: %d, %d reads, %d writes", r, reads, writes);
	go(RTL8852A, 0, true, ~0u, ~0u);
	others = writes = 0;
	r = __rtw89_dump_physical_efuse_map(&dev, map, 0, sizeof(map), false);
	T(r == -EIO && writes == 0 && others == 0, "the map of a gone card: %d, %d writes, %d other registers used", r, writes, others);
	printf(bad ? "rtw89 fuse bank: FAILED\n" : "rtw89 fuse bank: ok\n");
	return bad != 0;
}
