/* Host test of the CCMP replay counters (src/wpa/ccmp_replay.h): frames of different TIDs carry packet numbers that
 * are not ordered among themselves and must all be accepted; on one TID a PN seen before, or 64 or more behind, is a replay.
 * SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <string.h>
#include "../src/wpa/replay_row.h"

static int fails;
static void check(const char *what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		fails++;
}

/* an 802.11 data header as the AP sends it (FromDS), with a QoS control field when TID >= 0 */
static size_t hdr(uint8_t *h, int tid, int four_addr)
{
	size_t n = four_addr ? 30 : 24;
	memset(h, 0, 32);
	h[0] = tid >= 0 ? 0x88 : 0x08;
	h[1] = four_addr ? 0x43 : 0x42;       /* protected, FromDS (and ToDS) */
	if (tid >= 0) {
		h[n] = (uint8_t)tid;
		n += 2;
	}
	return n;
}

/* what the receive path does with one protected frame */
static int rx(struct anx_ccmp_replay *r, int tid, uint64_t pn)
{
	uint8_t h[32], c[8] = { (uint8_t)pn, (uint8_t)(pn >> 8), 0, 0x20, (uint8_t)(pn >> 16), (uint8_t)(pn >> 24),
	    (uint8_t)(pn >> 32), (uint8_t)(pn >> 40) };
	size_t n = hdr(h, tid, 0);
	return anx_ccmp_replay_check(r, anx_ccmp_replay_counter(h, n), anx_ccmp_hdr_pn(c));
}

int main(void)
{
	static struct anx_ccmp_replay r, g;
	uint8_t h[32];
	size_t n;

	/* which counter a frame belongs to */
	n = hdr(h, -1, 0);
	check("non-QoS data uses its own counter", anx_ccmp_replay_counter(h, n) == ANX_CCMP_CTR_NONQOS);
	n = hdr(h, 5, 0);
	check("QoS data uses its TID's counter", anx_ccmp_replay_counter(h, n) == 5);
	check("a QoS header cut before the QoS control field has none", anx_ccmp_replay_counter(h, 24) == -1);
	n = hdr(h, 6, 1);
	check("four-address QoS data: the TID after address 4", anx_ccmp_replay_counter(h, n) == 6);
	n = hdr(h, 15, 0);
	h[24] = 0xff;                             /* EOSP, ack policy, A-MSDU bits set: only the low four are the TID */
	check("only the TID bits of the QoS control field count", anx_ccmp_replay_counter(h, n) == 15);
	memset(h, 0, sizeof h);
	h[0] = 0xc0;                              /* deauthentication */
	check("management frames use the management counter", anx_ccmp_replay_counter(h, 24) == ANX_CCMP_CTR_MGMT);
	h[0] = 0xd4;                              /* ACK */
	check("control frames have no counter", anx_ccmp_replay_counter(h, 24) == -1);
	{
		const uint8_t c[8] = { 0x01, 0x02, 0x00, 0x60, 0x03, 0x04, 0x05, 0x06 };
		const uint8_t rsc[6] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06 };
		check("PN from a CCMP header (key id and reserved byte skipped)", anx_ccmp_hdr_pn(c) == 0x060504030201ull);
		check("PN from an RSC", anx_ccmp_pn_le(rsc) == 0x060504030201ull);
	}

	/* the case the single counter got wrong: voice (TID 6) overtakes best effort (TID 0) on the air */
	anx_ccmp_replay_reset(&r, 0);
	{
		int ok = rx(&r, 0, 1) && rx(&r, 6, 5) && rx(&r, 6, 6) && rx(&r, 0, 2) && rx(&r, 0, 3) && rx(&r, 6, 9) &&
		    rx(&r, 0, 4) && rx(&r, -1, 7) && rx(&r, 3, 8) && rx(&r, 0, 10);
		check("interleaved TIDs with independent packet numbers are all accepted", ok);
	}
	check("the same PN again on its TID is a replay", !rx(&r, 6, 9));
	check("a lower PN seen before on its TID is a replay", !rx(&r, 6, 5) && !rx(&r, 0, 3));
	check("a replay on the non-QoS counter is caught", !rx(&r, -1, 7));
	check("a rejected frame does not move the counter", r.last[6] == 9 && r.last[0] == 10 && rx(&r, 6, 10));
	check("the first frame of every TID is accepted, and only once", ({
		int ok = 1;
		anx_ccmp_replay_reset(&r, 0);
		for (int t = -1; t < ANX_CCMP_TIDS; t++)
			ok = ok && rx(&r, t, 1) && !rx(&r, t, 1);
		ok;
	}));
	check("PN 0 is never accepted after a reset to 0", (anx_ccmp_replay_reset(&r, 0), !rx(&r, 2, 0)));
	check("48-bit packet numbers compare in full", rx(&r, 2, 0xffffffffff00ull) && !rx(&r, 2, 0x0000ffffffffull) &&
	    rx(&r, 2, 0xffffffffffffull));

	/* without block ack nothing may be late, seen before or not */
	anx_ccmp_replay_reset(&r, 0);
	check("no block ack: a PN skipped before is refused", rx(&r, 0, 1) && rx(&r, 0, 5) && !rx(&r, 0, 3) && rx(&r, 0, 6));
	anx_ccmp_replay_late(&r, 0, 1);
	check("block ack on one TID leaves the others strict", rx(&r, 0, 4) && rx(&r, 3, 9) && !rx(&r, 3, 8));
	anx_ccmp_replay_late(&r, 0, 0);
	check("block ack ended: strict again", rx(&r, 0, 20) && !rx(&r, 0, 19));
	anx_ccmp_replay_late(&r, ANX_CCMP_CTR_NONQOS, 1);
	anx_ccmp_replay_late(&r, -1, 1);
	check("only a TID can be made to take late frames", !r.late);
	anx_ccmp_replay_late(&r, 0, 1);
	anx_ccmp_replay_late(&g, 0, 1);

	/* aggregation: frames sent again arrive behind later ones, within the window */
	anx_ccmp_replay_reset(&r, 0);
	check("a late PN never seen is accepted once", rx(&r, 0, 1) && rx(&r, 0, 5) && rx(&r, 0, 3) && !rx(&r, 0, 3) &&
	    !rx(&r, 0, 1) && !rx(&r, 0, 5) && rx(&r, 0, 2) && rx(&r, 0, 4) && !rx(&r, 0, 2) && r.last[0] == 5);
	check("63 behind is inside the window, 64 behind is not", rx(&r, 0, 100) && rx(&r, 0, 37) && !rx(&r, 0, 37) && !rx(&r, 0, 36));
	check("a jump past the window forgets nothing it must remember", rx(&r, 0, 1000) && !rx(&r, 0, 1000) && !rx(&r, 0, 100) &&
	    rx(&r, 0, 999) && !rx(&r, 0, 999));
	check("the window ends where the key started", (anx_ccmp_replay_reset(&g, 0x100), rx(&g, 0, 0x110)) && !rx(&g, 0, 0x100) &&
	    !rx(&g, 0, 0xff) && rx(&g, 0, 0x101) && !rx(&g, 0, 0x101));

	/* key install: a rekeyed pairwise key starts from 0 on every TID; a group key from the AP's RSC */
	anx_ccmp_replay_reset(&r, 0);
	rx(&r, 0, 1000);
	rx(&r, 6, 2000);
	rx(&r, -1, 3000);
	anx_ccmp_replay_reset(&r, 0);
	check("after a rekey every TID accepts PN 1 again", rx(&r, 0, 1) && rx(&r, 6, 1) && rx(&r, -1, 1));
	anx_ccmp_replay_reset(&g, 0x100);
	check("a group key starts from its RSC on every counter", !rx(&g, -1, 0x100) && !rx(&g, 4, 0xff) &&
	    rx(&g, -1, 0x101) && rx(&g, 4, 0x101));
	check("the keys' counters are independent", (anx_ccmp_replay_reset(&r, 0), rx(&r, 4, 1)) && g.last[4] == 0x101);
	check("an unknown counter is refused", !anx_ccmp_replay_check(&r, -1, 99) &&
	    !anx_ccmp_replay_check(&r, ANX_CCMP_NCTR, 99));

	/* one damaged number, far too high: no counter ever goes back; the link is made anew after some seconds. Recorded frames
	 * never bring that about, however many, on however quiet a link */
	for (int bit = 5; bit < 48; bit++) {
		struct anx_replay_row row = { 0 };
		int said = 0, early = 0, taken = 0;
		uint64_t pn;
		anx_ccmp_replay_reset(&r, 0);
		anx_ccmp_replay_late(&r, 0, 0);
		for (pn = 1; pn < 1000; pn++)
			anx_replay_row_note(&row, &r, 0, 0, pn, rx(&r, 0, pn));
		for (int s = 0; s < 60; s++) {
			for (int i = 1; i < 1000; i++) {
				int ok = rx(&r, 0, (uint64_t)i);
				taken += ok;
				anx_replay_row_note(&row, &r, 0, 0, (uint64_t)i, ok);
			}
			early += anx_replay_row_second(&row);
		}
		if (taken || early) printf("  %d recorded frames taken, %d new links\n", taken, early), fails++;
		taken = rx(&r, 0, pn ^ 1ull << bit);             /* (a flip that makes it smaller is refused) */
		for (int s = 0; s < 8; s++) {
			for (int i = 0; i < 20; i++) {
				int ok = rx(&r, 0, ++pn);
				anx_replay_row_note(&row, &r, 0, 0, pn, ok);
			}
			said += anx_replay_row_second(&row);
			early += said && s < 4;
		}
		if (early || said > 1 || (bit >= 8 && taken && !said)) printf("  bit %d: new link said %d times, %d too early\n", bit, said, early), fails++;
		for (int i = 1; i < 1000; i++)
			if (rx(&r, 0, (uint64_t)i)) printf("  bit %d: %d taken twice\n", bit, i), fails++;
	}
	/* sixteen refused ones and then silence are no reason yet */
	{
		struct anx_replay_row row = { 0 };
		int said = 0;
		anx_ccmp_replay_reset(&r, 0);
		rx(&r, 0, 1ull << 40);
		for (int i = 1; i < 21; i++) anx_replay_row_note(&row, &r, 0, 0, (uint64_t)i, rx(&r, 0, (uint64_t)i));
		for (int s = 0; s < 60; s++) said += anx_replay_row_second(&row);
		check("a few refused frames, then silence: the link stays", !said);
	}
	puts(fails ? "FAILED" : "all passed");
	return fails != 0;
}
