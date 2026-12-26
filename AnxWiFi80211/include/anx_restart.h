/* How long to wait before the next try to start a card that failed. SPDX-License-Identifier: BSD-3-Clause */
#pragma once

/*
 * A card that is gone for a while (no answer after sleep, a slot without power) may answer again a minute later: four
 * quick tries, then further and further apart, the last one ten minutes after the first. Then no more: each try writes
 * a few lines to the log and holds the work loop. fails = tries that failed in a row; milliseconds, 0 = give up.
 */
static inline unsigned anxRestartWait(int fails)
{
	static const unsigned short s[] = { 2, 2, 2, 2, 10, 20, 40, 80, 160, 300 };
	return fails < 1 ? 500 : fails <= (int)(sizeof s / sizeof *s) ? s[fails - 1] * 1000u : 0;
}

/*
 * A card that starts well and fails again soon after, time and time again: every such round loads the firmware, scans
 * and joins, so the next start waits longer each time as above, but at the longest wait it goes on (the card does
 * start). A card that ran for two minutes, or Wi-Fi switched on by the user, begins anew.
 */
struct AnxShortRuns {
	unsigned long long started = 0;         /* when the last restart went well, ms; 0 = none since the last failure */
	int count = 0;
	void startedWell(unsigned long long now) { started = now ? now : 1; }
	/* the running card failed: milliseconds to wait before it is started again */
	unsigned failed(unsigned long long now)
	{
		if (started)
			count = now - started < 120000 ? count + 1 : 0;
		started = 0;                    /* a second report of the same failure does not count */
		return anxRestartWait(count > 10 ? 10 : count);
	}
	void anew() { started = 0; count = 0; }
};
