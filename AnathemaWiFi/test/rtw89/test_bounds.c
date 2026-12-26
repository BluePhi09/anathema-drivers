// What the card writes is not to be believed: a ring index, a length or a count that cannot be must not lead the driver out of its memory
// nor into a loop without end (a card that is gone reads as all ones; damaged firmware can say anything). Each case runs in a process of
// its own, with the memory behind the received bytes poisoned, so that one fault does not hide the next. Our test, BSD-3-Clause.
#include "../../src/rtw89/linux/pci.c"
#include "ps.h"
#include "phy.h"
#include "fw.h"
#include <sanitizer/asan_interface.h>
#include <sys/wait.h>
#include <unistd.h>
#undef printf
int printf(const char *, ...); void *calloc(size_t, size_t);
extern const struct rtw89_chip_info rtw8852c_chip_info;
static struct rtw89_dev *dev;

static struct sk_buff *event(const void *p, u32 len, u32 room)	/* received bytes; behind them only room bytes may be touched */
{
	struct sk_buff *s = dev_alloc_skb(len);
	memcpy(skb_put(s, len), p, len);
	__asan_poison_memory_region(s->data + len + room, skb_tailroom(s) - room);
	return s;
}
static bool rfk_log(u8 func, u32 said, u32 len, u8 type, u16 content, u32 first)		/* an event of the calibration log */
{
	u8 b[64] = { 0 };
	((__le32 *)b)[0] = cpu_to_le32(RTW89_C2H_CAT_OUTSRC | RTW89_PHY_C2H_RFK_LOG << 2 | func << 8);
	((__le32 *)b)[1] = cpu_to_le32(said);
	b[8] = type; b[9] = (u8)content; b[10] = content >> 8; memcpy(b + 11, &first, 4);
	rtw89_fw_c2h_irqsafe(dev, event(b, len, 256));
	rtw89_fw_c2h_work(dev->hw->wiphy, &dev->c2h_work);
	return true;
}
static bool ppdu(u32 w0, u32 len, bool mac)
{
	struct rtw89_rx_desc_info d = { .pkt_type = RTW89_CORE_RX_TYPE_PPDU_STAT, .mac_info_valid = mac };
	u32 b[8] = { cpu_to_le32(w0) };
	rtw89_core_rx(dev, &d, event(b, len, 0));
	return true;
}

static bool c_index(void)
{
	struct rtw89_pci_dma_ring r = { .len = 256, .wp = 5, .rp = 5 };
	return rtw89_pci_dma_recalc(dev, &r, 0xffffffff, true) == 0 && r.rp == 5 && r.wp == 5 &&
	       rtw89_pci_dma_recalc(dev, &r, 0xffffffff, false) == 0 && r.rp == 5 && r.wp == 5 &&
	       rtw89_pci_dma_recalc(dev, &r, 256u << 16, false) == 0 && r.wp == 5 && rtw89_pci_dma_recalc(dev, &r, 9u << 16, false) == 4;
}
static bool c_segment(void)
{
	struct sk_buff *s = dev_alloc_skb(RTW89_PCI_RX_BUF_SIZE);
	struct rtw89_pci_rx_info *i = RTW89_PCI_RX_SKB_CB(s);
	*(__le32 *)s->data = cpu_to_le32(0xffffffff); rtw89_pci_rxbd_info_update(dev, s);
	if (i->len > RTW89_PCI_RX_BUF_SIZE) return false;
	*(__le32 *)s->data = cpu_to_le32(FIELD_PREP(RTW89_PCI_RXBD_WRITE_SIZE, 1500)); rtw89_pci_rxbd_info_update(dev, s);
	return i->len == 1500;
}
static bool c_offset(void)	/* a segment shorter than the headers it is said to have: nothing is taken from it */
{
	struct rtw89_pci_rx_info i = { .len = 8 }; struct rtw89_rx_desc_info d = { .pkt_size = 1000 };
	struct sk_buff *from = dev_alloc_skb(2000), *to = dev_alloc_skb(1000);
	return !rtw89_skb_put_rx_data(dev, true, true, to, from, 20, &i, &d) && to->len == 0 &&
	       (i.len = 1020, rtw89_skb_put_rx_data(dev, true, true, to, from, 20, &i, &d)) && to->len == 1000;
}
static bool c_short_event(void) { u32 w = cpu_to_le32(0xffffffff); rtw89_fw_c2h_irqsafe(dev, event(&w, 4, 0)); return true; }
static bool c_event_long(void) { return rfk_log(0, 16383, 16, 1, 0, 0); }		/* says it is longer than it is */
static bool c_event_none(void) { return rfk_log(0, 0, 16, 1, 0, 0); }		/* shorter than its header */
static bool c_event_loop(void) { return rfk_log(0, 32, 32, 0, 0xfffd, 0); }		/* a piece whose length and header make 65536 */
static bool c_event_good(void) { return rfk_log(0, 32, 32, 1, 4, 0); }
static bool c_users(void) { return ppdu(RTW89_RXINFO_W0_USR_NUM, 8, true) && ppdu(FIELD_PREP(RTW89_RXINFO_W0_USR_NUM, 4), 8, true); }
static bool c_no_status(void) { return ppdu(0, 0, false); }
static bool c_second_header(void) { return ppdu(RTW89_PHY_STS_HDR_W0_VALID | RTW89_PHY_STS_HDR_W0_HDR_2_EN | FIELD_PREP(RTW89_PHY_STS_HDR_W0_LEN, 1), 8, false); }
static bool c_history(void)
{
	u32 n = sizeof(struct rtw89_c2h_rf_tas_rpt_log);
	dev->tas.enable = true; dev->sar.src = RTW89_SAR_SOURCE_NR - 1;
	return rfk_log(RTW89_PHY_C2H_RFK_LOG_FUNC_TAS_PWR, 11 + n, 11 + n, RTW89_RF_RPT_LOG, n, cpu_to_le32(0x7fffffff));
}

int main(int argc, char **argv)
{
	static const struct { const char *name; bool (*run)(void); } t[] = {
		{ "ring index", c_index }, { "segment longer than its buffer", c_segment }, { "segment shorter than its headers", c_offset },
		{ "event without a header", c_short_event }, { "event says it is longer", c_event_long }, { "event says it is shorter than its header", c_event_none },
		{ "log piece of 65536 bytes", c_event_loop }, { "whole log piece", c_event_good }, { "users of a report", c_users },
		{ "empty report", c_no_status }, { "second header of a report", c_second_header }, { "count of a history", c_history },
	};
	static const struct rtw89_pci_info info;
	int bad = 0;
	struct ieee80211_hw *hw = calloc(1, sizeof(*hw)); struct wiphy *wiphy = calloc(1, sizeof(*wiphy));
	dev = calloc(1, sizeof(*dev)); hw->wiphy = wiphy; dev->hw = hw; dev->chip = &rtw8852c_chip_info; dev->pci_info = &info;
	skb_queue_head_init(&dev->c2h_queue);
	for (int i = 0; i < RTW89_PHY_NUM; i++) skb_queue_head_init(&dev->ppdu_sts.rx_queue[i]);
	set_bit(RTW89_FLAG_RUNNING, dev->flags);
	for (unsigned i = 0; i < ARRAY_SIZE(t); i++) {
		int st; pid_t p = fork();
		if (!p) { alarm(10); if (argc < 2) { close(2); } _exit(t[i].run() ? 0 : 3); }
		waitpid(p, &st, 0);
		if (st) { bad++; printf("FAILED: %s: %s\n", t[i].name, WIFSIGNALED(st) ? "no end" : WEXITSTATUS(st) == 3 ? "wrong answer" : "outside its memory"); }
	}
	printf("%s: %d cases of what a card can say, %d bad\n", bad ? "FAILED" : "ok", (int)ARRAY_SIZE(t), bad);
	return bad != 0;
}
