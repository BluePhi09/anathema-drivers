/*
 * dvm_sta.c: rtw89's station code (../rtw89/rtw89_sta.c) for this backend, with one thing put in between. Once it has given a card
 * up, for whatever reason, it frees the station without a word to the driver. This driver keeps lists of frames for that station and work
 * that comes back every so often and would go on with the memory, so it hears of it first. The "fatal" event is what every such end has
 * in common.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#undef rtw_sta_probe
#define rtw_sta_probe dv_sta_probe_shared
struct ieee80211_hw; void dvm_given_up(struct ieee80211_hw *hw);
/* told by fatal() below, and again right before the station is freed: until then frames still come in and name its queues to the driver, and
 * a card that keeps its frames is given up while leaving, without that event */
#define rtw_given_up(hw, sta) dvm_given_up(hw)
#include "../rtw89/rtw89_sta.c"
#undef rtw_sta_probe
#define rtw_sta_probe dv_rtw_sta_probe

int rtw_sta_probe(void *os, uint16_t vendor, uint16_t device, uint16_t subvendor, uint16_t subdevice, const struct rtw_sta_events *ev, void *ctx);

static struct { void (*fatal)(void *ctx); void *ctx; } told;
static void fatal(void *ctx)
{
	(void)ctx;
	dvm_given_up(S.hw);
	if (told.fatal)
		told.fatal(told.ctx);
}

int rtw_sta_probe(void *os, uint16_t vendor, uint16_t device, uint16_t subvendor, uint16_t subdevice, const struct rtw_sta_events *ev, void *ctx)
{
	struct rtw_sta_events mine = *ev;
	told.fatal = ev->fatal;
	told.ctx = ctx;
	mine.fatal = fatal;
	return dv_sta_probe_shared(os, vendor, device, subvendor, subdevice, &mine, ctx);
}
