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
