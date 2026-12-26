/*
 * rtw88_sta.c: rtw89's station code (../rtw89/rtw89_sta.c) for this backend, with one thing put in between. Once it has given a card
 * up, for whatever reason, it frees the station without a word to the driver. rtw88 has a list of queues with something to send and
 * work every two seconds that would go on with that memory, so it hears of it first. The "fatal" event is what every such end has in
 * common, but for a card that can't be muted (rtw_mute() in rtw88_card.c sees to that).
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#undef rtw_sta_probe
#define rtw_sta_probe r88_sta_probe_shared
#define rtw_given_up(hw, sta) ((void)0)		/* told by fatal() below */
#include "../rtw89/rtw89_sta.c"
#undef rtw_sta_probe
#define rtw_sta_probe r88_rtw_sta_probe

void rtw88_given_up(struct ieee80211_hw *hw);
int rtw_sta_probe(void *os, uint16_t vendor, uint16_t device, uint16_t subvendor, uint16_t subdevice, const struct rtw_sta_events *ev, void *ctx);

static struct { void (*fatal)(void *ctx); void *ctx; } told;
static void fatal(void *ctx)
{
	(void)ctx;
	rtw88_given_up(S.hw);
	if (told.fatal)
		told.fatal(told.ctx);
}

int rtw_sta_probe(void *os, uint16_t vendor, uint16_t device, uint16_t subvendor, uint16_t subdevice, const struct rtw_sta_events *ev, void *ctx)
{
	struct rtw_sta_events mine = *ev;
	told.fatal = ev->fatal;
	told.ctx = ctx;
	mine.fatal = fatal;
	return r88_sta_probe_shared(os, vendor, device, subvendor, subdevice, &mine, ctx);
}
