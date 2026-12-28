// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/* Copyright(c) 2018-2019  Realtek Corporation
 */

#include <linux/iopoll.h>

#include "main.h"
#include "efuse.h"
#include "reg.h"
#include "debug.h"

#define RTW_EFUSE_BANK_WIFI		0x0

static int switch_efuse_bank(struct rtw_dev *rtwdev)	/* ANX: not with an odd answer */
{
	u32 val = rtw_read32(rtwdev, REG_LDO_EFUSE_CTRL);
	u32 again = rtw_read32(rtwdev, REG_LDO_EFUSE_CTRL);

	if (val == ~0u || val != again)
		return -EIO;
	if (u32_get_bits(val, BIT_MASK_EFUSE_BANK_SEL) != RTW_EFUSE_BANK_WIFI)
		rtw_write32(rtwdev, REG_LDO_EFUSE_CTRL,
			    (val & ~BIT_MASK_EFUSE_BANK_SEL) |
			    u32_encode_bits(RTW_EFUSE_BANK_WIFI, BIT_MASK_EFUSE_BANK_SEL));
	return 0;
}

#define invalid_efuse_header(hdr1, hdr2) \
	((hdr1) == 0xff || (((hdr1) & 0x1f) == 0xf && (hdr2) == 0xff))
#define invalid_efuse_content(word_en, i) \
	(((word_en) & BIT(i)) != 0x0)
#define get_efuse_blk_idx_2_byte(hdr1, hdr2) \
	((((hdr2) & 0xf0) >> 1) | (((hdr1) >> 5) & 0x07))
#define get_efuse_blk_idx_1_byte(hdr1) \
	(((hdr1) & 0xf0) >> 4)
#define block_idx_to_logical_idx(blk_idx, i) \
	(((blk_idx) << 3) + ((i) << 1))

/* efuse header format
 *
 * | 7        5   4    0 | 7        4   3          0 | 15  8  7   0 |
 *   block[2:0]   0 1111   block[6:3]   word_en[3:0]   byte0  byte1
 * | header 1 (optional) |          header 2         |    word N    |
 *
 * word_en: 4 bits each word. 0 -> write; 1 -> not write
 * N: 1~4, depends on word_en
 */
static int rtw_dump_logical_efuse_map(struct rtw_dev *rtwdev, u8 *phy_map,
				      u8 *log_map)
{
	u32 physical_size = rtwdev->efuse.physical_size;
	u32 protect_size = rtwdev->efuse.protect_size;
	u32 logical_size = rtwdev->efuse.logical_size;
	u32 phy_idx, log_idx;
	u8 hdr1, hdr2;
	u8 blk_idx;
	u8 word_en;
	int i;

	for (phy_idx = 0; phy_idx < physical_size - protect_size;) {
		hdr1 = phy_map[phy_idx];
		hdr2 = phy_map[phy_idx + 1];
		if (invalid_efuse_header(hdr1, hdr2))
			break;

		if ((hdr1 & 0x1f) == 0xf) {
			/* 2-byte header format */
			blk_idx = get_efuse_blk_idx_2_byte(hdr1, hdr2);
			word_en = hdr2 & 0xf;
			phy_idx += 2;
		} else {
			/* 1-byte header format */
			blk_idx = get_efuse_blk_idx_1_byte(hdr1);
			word_en = hdr1 & 0xf;
			phy_idx += 1;
		}

		for (i = 0; i < 4; i++) {
			if (invalid_efuse_content(word_en, i))
				continue;

			log_idx = block_idx_to_logical_idx(blk_idx, i);
			if (phy_idx + 1 > physical_size - protect_size ||
			    log_idx + 1 > logical_size)
				return -EINVAL;

			log_map[log_idx] = phy_map[phy_idx];
			log_map[log_idx + 1] = phy_map[phy_idx + 1];
			phy_idx += 2;
		}
	}
	return 0;
}

/* ANX: from here to rtw_parse_efuse_map() is ours where it says so.
 *
 * BIT_EF_FLAG written as 1 is, as far as we know (the original does not say
 * so), the command that burns a byte into the fuses, and the card answers with
 * the bit at 1 when a byte has been read. So no word that was read is written
 * back with it: a command is the address, the flag and the data at 0, and the
 * bits between (18 to 30: the original does not say what they are and leaves
 * them as it finds them) as the register had them before the first command, if
 * it was read right.
 */
#define EFUSE_CTL_OTHER	(~(BIT_EF_FLAG | BITS_EF_ADDR | BIT_MASK_EF_DATA))

static int rtw_efuse_ctl_other(struct rtw_dev *rtwdev, u32 *other)
{
	u32 ctl = rtw_read32(rtwdev, REG_EFUSE_CTRL);
	u32 again = rtw_read32(rtwdev, REG_EFUSE_CTRL);

	if (ctl == ~0u || again == ~0u || (ctl ^ again) & EFUSE_CTL_OTHER)
		return -EIO;

	*other = ctl & EFUSE_CTL_OTHER;
	return 0;
}

static void rtw_efuse_ask(struct rtw_dev *rtwdev, u32 other, u32 addr)
{
	rtw_write32(rtwdev, REG_EFUSE_CTRL,
		    other | (addr & BIT_MASK_EF_ADDR) << BIT_SHIFT_EF_ADDR);
}

/* ANX: the 2.5 V for burning fuses goes off, at every power-on. Its register
 * has other fields, so it is written only when the voltage is on, and never
 * with an answer that cannot be right.
 */
int rtw_efuse_ldo25_off(struct rtw_dev *rtwdev)
{
	bool c = rtwdev->chip->id == RTW_CHIP_TYPE_8822C;
	u32 reg = c ? 0x0028 : REG_LDO_EFUSE_CTRL;	/* cfg_ldo25: 0x29 bit 0, 0x37 bit 7 */
	u32 on = c ? BIT(8) : BIT(31), byte = c ? 1 : 3;
	u32 val = rtw_read32(rtwdev, reg), again = rtw_read32(rtwdev, reg);

	if (val == ~0u || again == ~0u || (u8)((val ^ again) >> byte * 8)) {
		rtw_err(rtwdev, "fuse voltage register 0x%x reads 0x%x, then 0x%x: left alone\n",
			reg, val, again);
		return -EIO;
	}
	if (val & on)
		rtw_write8(rtwdev, reg + byte, (u8)((val & ~on) >> byte * 8));

	return 0;
}

static int rtw_dump_physical_efuse_map(struct rtw_dev *rtwdev, u8 *map)
{
	u32 size = rtwdev->efuse.physical_size;
	u32 efuse_ctl, other;
	u32 addr;
	u32 cnt, odd;
	u32 left = 1000000;	/* ANX: for all of them together, or a slow card takes minutes */
	int ret;

	rtw_chip_efuse_grant_on(rtwdev);

	/* disable 2.5V LDO */
	ret = rtw_efuse_ldo25_off(rtwdev);
	if (!ret)
		ret = switch_efuse_bank(rtwdev);
	if (!ret)
		ret = rtw_efuse_ctl_other(rtwdev, &other);
	if (ret)
		goto out;

	for (addr = 0; addr < size; addr++) {
		rtw_efuse_ask(rtwdev, other, addr);

		cnt = 100000;
		odd = 0;
		do {
			udelay(1);
			efuse_ctl = rtw_read32(rtwdev, REG_EFUSE_CTRL);
			if (--cnt == 0 || --left == 0) {
				ret = -EBUSY;
				goto out;
			}
			if (efuse_ctl == ~0u && ++odd == 10) {	/* the card is gone */
				ret = -EIO;
				goto out;
			}
		} while (efuse_ctl == ~0u || !(efuse_ctl & BIT_EF_FLAG));

		*(map + addr) = (u8)(efuse_ctl & BIT_MASK_EF_DATA);
	}

out:	/* ANX: after a failure too */
	rtw_chip_efuse_grant_off(rtwdev);

	return ret;
}

int rtw_read8_physical_efuse(struct rtw_dev *rtwdev, u16 addr, u8 *data)
{
	u32 efuse_ctl, other;
	int ret;

	*data = EFUSE_READ_FAIL;

	ret = rtw_efuse_ctl_other(rtwdev, &other);
	if (ret)
		return ret;

	rtw_efuse_ask(rtwdev, other, addr);

	ret = read_poll_timeout(rtw_read32, efuse_ctl,
				efuse_ctl != ~0u && efuse_ctl & BIT_EF_FLAG,
				1000, 100000, false, rtwdev, REG_EFUSE_CTRL);
	if (ret)
		return ret;

	*data = (u8)(efuse_ctl & BIT_MASK_EF_DATA);

	return 0;
}
EXPORT_SYMBOL(rtw_read8_physical_efuse);

int rtw_parse_efuse_map(struct rtw_dev *rtwdev)
{
	const struct rtw_chip_info *chip = rtwdev->chip;
	struct rtw_efuse *efuse = &rtwdev->efuse;
	u32 phy_size = efuse->physical_size;
	u32 log_size = efuse->logical_size;
	u8 *phy_map = NULL;
	u8 *log_map = NULL;
	int ret = 0;

	phy_map = kmalloc(phy_size, GFP_KERNEL);
	log_map = kmalloc(log_size, GFP_KERNEL);
	if (!phy_map || !log_map) {
		ret = -ENOMEM;
		goto out_free;
	}

	ret = rtw_dump_physical_efuse_map(rtwdev, phy_map);
	if (ret) {
		rtw_err(rtwdev, "failed to dump efuse physical map\n");
		goto out_free;
	}

	memset(log_map, 0xff, log_size);
	ret = rtw_dump_logical_efuse_map(rtwdev, phy_map, log_map);
	if (ret) {
		rtw_err(rtwdev, "failed to dump efuse logical map\n");
		goto out_free;
	}

	ret = chip->ops->read_efuse(rtwdev, log_map, phy_map);
	if (ret) {
		rtw_err(rtwdev, "failed to read efuse map\n");
		goto out_free;
	}

out_free:
	kfree(log_map);
	kfree(phy_map);

	return ret;
}
