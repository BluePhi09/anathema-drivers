/* Host test of the parts of re.cpp that notice a chip or an interrupt that has gone quiet: run tests/run.sh.
 * The registers are plain memory and the descriptors are changed by hand, so it says nothing about real silicon. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>
#include <libkern/OSByteOrder.h>
#include "../re_var.h"

static uint8_t R[256], txbuf[RE_TX_DESC_CNT * RE_BUF_SIZE], rxbuf[RE_RX_DESC_CNT * RE_BUF_SIZE];
static struct rl_desc tx[RE_TX_DESC_CNT], rx[RE_RX_DESC_CNT];
static struct rl_softc sc;
static int failures, done;

#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* the chip's extended registers behind ERIDR and ERIAR, and its reset: they answer while the driver waits */
static uint32_t E[0x800 / 4];
static bool quiet;	/* reset, and no right to transfer given since */
static uint32_t &reg32(int r) { return *(uint32_t *)(R + r); }
static uint32_t stuck;
static bool gone, frozen;	/* pulled or without power: only ones; or its registers stand still */
static int pullAt;	/* pulled at this wait from now on, 0: not */
/* the revision in TXCFG can only be read: what the driver writes over it does not stay */
static uint32_t chip;
static void keepRev() { if (chip && !gone) reg32(RL_TXCFG) = (reg32(RL_TXCFG) & ~RL_TXCFG_HWREV) | (chip & RL_TXCFG_HWREV); }
#define re_recover(s) (keepRev(), re_recover(s))
#define re_tick(s) (keepRev(), re_tick(s))
#define re_init(s) (keepRev(), re_init(s))
static uint64_t waited; static int resets;	/* microseconds spun with the work loop held */
void IODelay(unsigned us) {
	waited += us;
	if (pullAt && --pullAt == 0) gone = true;
	if (gone) { memset(R, 0xff, sizeof R); return; }
	keepRev();
	if (frozen) { reg32(RL_PHYAR) = stuck; return; }
	if (R[RL_COMMAND] & RL_CMD_RESET) resets++;
	uint32_t a = reg32(RL_ERIAR);
	if ((a & RL_ERIAR_BYTES) == RL_ERIAR_BYTES) {
		if (a & RL_ERIAR_FLAG) E[(a & 0xfff) / 4] = reg32(RL_ERIDR);
		else reg32(RL_ERIDR) = E[(a & 0xfff) / 4];
		reg32(RL_ERIAR) = (a & 0xfff) | (~a & RL_ERIAR_FLAG);
	}
	reg32(RL_PHYAR) ^= RL_PHYAR_BUSY;
	if (R[RL_COMMAND] & RL_CMD_RESET) { R[RL_COMMAND] = 0; quiet = true; }
}
void IOSleep(unsigned ms) { IODelay(ms * 1000); }
static void input(void *, const uint8_t *, int, int) {}
static void txdone(void *) { done++; }
static void ierror(void *) {}
static void oerror(void *, int) {}

/* the chip may only transfer by itself between "reset, our ring addresses in" and the reset after the stop */
static int master, turnedOn, turnedOff;
static void busmaster(void *, int on) {
	if (gone || frozen) { CHECK(!on || !sc.sc_card.gone); master = on; return; }
	CHECK(quiet && R[RL_COMMAND] == 0);
	if (on) { quiet = false; uint32_t a[4]; memcpy(a, R + RL_TXLIST_ADDR_LO, 8); memcpy(a + 2, R + RL_RXLIST_ADDR_LO, 8);
		CHECK(a[0] == (uint32_t)sc.rl_tx_list_pa && a[1] == sc.rl_tx_list_pa >> 32 && a[2] == (uint32_t)sc.rl_rx_list_pa && a[3] == sc.rl_rx_list_pa >> 32); turnedOn++; }
	else turnedOff++;
	master = on;
}

static void fresh() {
	memset(R, 0, sizeof R); chip = RL_HWREV_8168H; keepRev(); memset(tx, 0, sizeof tx); memset(rx, 0, sizeof rx); memset(&sc, 0, sizeof sc);
	sc.rl_regs = R; sc.sc_name = "test"; sc.sc_hwrev = RL_HWREV_8168H; sc.rl_flags = RL_FLAG_PCIE | RL_FLAG_DESCV2 | RL_FLAG_LINK;
	sc.rl_tx_list = tx; sc.rl_rx_list = rx; sc.rl_tx_buf = txbuf; sc.rl_rx_buf = rxbuf;
	sc.rl_tx_desc_cnt = RE_TX_DESC_CNT; sc.rl_rx_desc_cnt = RE_RX_DESC_CNT; sc.rl_tx_ndescs = 2; sc.rl_txstart = RL_GTXSTART;
	sc.rl_intrs = RL_INTRS_TIMER; sc.sc_running = 1;
	sc.sc_input = input; sc.sc_txdone = txdone; sc.sc_busmaster = busmaster; sc.sc_ierror = ierror; sc.sc_oerror = oerror;
	for (auto &d : rx) d.rl_cmdstat = RL_RDESC_CMD_OWN;
	done = 0;
}
static void queue() { sc.rl_txq_prodidx = (sc.rl_txq_prodidx + re_encap(&sc, sc.rl_txq_prodidx, 100, 0)) % sc.rl_tx_desc_cnt; }
static void sent(int i) { tx[i].rl_cmdstat &= ~RL_TDESC_CMD_OWN; }
/* the clock's second, as AnathemaRE::tick() counts it */
static bool second() { return sc.sc_timer > 0 && --sc.sc_timer == 0; }

/* attach and start a chip whose TXCFG says rev; every register starts as ones, so that what is left alone shows */
static void start(uint32_t rev, uint16_t product) {
	fresh();
	static struct re_stats st;
	memset(&sc, 0, sizeof sc);
	memset(R, 0xff, sizeof R); memset(E, 0xff, sizeof E);
	reg32(RL_ERIAR) = 0; *(uint16_t *)(R + RL_ISR) = 0; reg32(RL_PHYAR) = 0;
	sc.rl_regs = R; sc.sc_name = "test"; sc.sc_product = product; sc.rl_flags = RL_FLAG_PCIE | RL_FLAG_MSI;
	sc.rl_tx_list = tx; sc.rl_rx_list = rx; sc.rl_tx_buf = txbuf; sc.rl_rx_buf = rxbuf; sc.rl_stats = &st;
	sc.sc_input = input; sc.sc_txdone = txdone; sc.sc_busmaster = busmaster; sc.sc_ierror = ierror; sc.sc_oerror = oerror;
	sc.rl_tx_list_pa = 0x111111000ull; sc.rl_rx_list_pa = 0x222222000ull;
	reg32(RL_TXCFG) = rev | 0x000fffff; chip = rev;
	re_attach(&sc);
	re_init(&sc);
}

/* what Realtek's driver leaves in the chip at MTU 1500; the numbers are written out again here on purpose */
static void fifo(uint32_t rev, uint16_t product, uint32_t cc, uint32_t d0, uint32_t e5f0, uint32_t e2fc, uint32_t e1b0) {
	start(rev, product);
	int before = failures;
	CHECK(E[0xc8 / 4] == 0x00080002 && E[0xe8 / 4] == 0x00100006);
	CHECK(E[0xcc / 4] == cc && E[0xd0 / 4] == d0);
	CHECK(E[0x5f0 / 4] == e5f0 && E[0x2fc / 4] == e2fc && E[0x1b0 / 4] == e1b0);
	CHECK((R[0x1b] & 7) == 0 && R[0x57] == 4 && R[0xec] == 0x3f);
	CHECK((reg32(RL_TXCFG) & 0x780) == 0x780);
	CHECK((reg32(RL_RXCFG) & 0xff00) == 0x8f00);
	CHECK(!(R[RL_CFG3] & 0x04) && !(R[RL_CFG4] & 0x02));
	if (failures != before) printf("  ... chip %08x\n", rev);
}

/* a card that is pulled, loses its power or stands still; one that comes back; status bits that never clear */
static void faults() {
	uint8_t was[sizeof R]; start(0x54100000, 0x8168); sc.sc_up = 1;
	CHECK(sc.sc_running); memcpy(was, R, sizeof R);
	gone = true; memset(R, 0xff, sizeof R); waited = 0;
	CHECK(re_gone(&sc) && re_intr(&sc) == 0);
	memset(R, 0xff, sizeof R); re_tick(&sc); CHECK(!(sc.rl_flags & RL_FLAG_LINK));
	CHECK(waited < 100000);
	memset(R, 0xff, sizeof R); CHECK(re_recover(&sc) == -1 && !sc.sc_running);
	int lines = 0, tries = 0;
	for (int t = 0; t < 600; t++) { uint64_t w = waited; memset(R, 0xff, sizeof R); lines += re_recover(&sc) != 0; tries += waited != w; CHECK(waited - w < 100000); }
	CHECK(lines == 0 && tries == 0);	/* one look at a register a second, no setup */
	memset(R, 0xff, sizeof R); re_stop(&sc); re_stop(&sc);
	gone = false; memcpy(R, was, sizeof R); reg32(RL_ERIAR) = 0; quiet = true; R[RL_COMMAND] = 0;
	int back = 0; for (int t = 0; t < 61 && !back; t++) back = re_recover(&sc) == 2;
	CHECK(back && sc.sc_running);
	int said = 0; for (int t = 0; t < 90; t++) said += re_recover(&sc) == 1;
	CHECK(said == 1 && !sc.sc_card.pause);
	/* standing still */
	for (int busy = 0; busy < 2; busy++) {
		frozen = true; stuck = reg32(RL_PHYAR) = busy ? RL_PHYAR_BUSY : 0; waited = 0;
		CHECK(re_init(&sc) != 0 && !sc.sc_running && !master);
		if (waited > 500000) printf("  frozen: %llu ms\n", (unsigned long long)waited / 1000);
		CHECK(waited < 500000);
		lines = tries = 0; sc.sc_card.pause = sc.sc_card.next = 0; sc.sc_goneSaid = 0;
		for (int t = 0; t < 600; t++) { uint64_t w = waited; lines += re_recover(&sc) != 0; tries += waited != w; }
		if (tries < 35 || tries > 45) printf("  frozen (busy %d): %d tries in 10 minutes\n", busy, tries);
		CHECK(lines == 1 && tries >= 35 && tries <= 45);	/* pauses of 1, 2, 4, 8 and then 16 s: 40 */
		frozen = false; R[RL_COMMAND] = 0; quiet = true; CHECK(re_init(&sc) == 0 && sc.sc_running); sc.sc_card.pause = 0; sc.sc_goneSaid = 0;
	}
	/* pulled in the middle of the setup: a setup that saw it must not say that the card runs */
	int saw = 0;
	for (int n = 1; n < 4000; n++) {
		pullAt = n; int r = re_init(&sc); saw += sc.sc_card.gone; CHECK(!sc.sc_card.gone || (r != 0 && !sc.sc_running));
		bool end = pullAt; pullAt = 0; gone = false; memcpy(R, was, sizeof R); reg32(RL_ERIAR) = 0; quiet = true; R[RL_COMMAND] = 0;
		if (end) break;
	}
	CHECK(saw > 5); CHECK(re_init(&sc) == 0 && sc.sc_running);
	/* one access lost now and then is no reason to stop */
	for (int t = 0; t < 20; t++) { sc.sc_waitfails++; re_tick(&sc); re_tick(&sc); re_tick(&sc); CHECK(re_recover(&sc) == 0 && sc.sc_running); }
	frozen = true; stuck = reg32(RL_PHYAR) = 0; waited = 0; re_tick(&sc); re_tick(&sc); CHECK(waited < 100000 && re_recover(&sc) == -1 && !sc.sc_running);
	sc.sc_goneSaid = 0; sc.sc_card.pause = 0; frozen = false; R[RL_COMMAND] = 0; quiet = true; CHECK(re_init(&sc) == 0 && sc.sc_running);
	/* a bus error that never clears */
	resets = 0; sc.sc_card.pause = 0;
	for (int t = 0; t < 120; t++) { for (int i = 0; i < 100; i++) { *(uint16_t *)(R + RL_ISR) = RL_ISR_SYSTEM_ERR; re_intr(&sc); } re_recover(&sc); }
	CHECK(resets > 4 && resets < 100);	/* every 4 s at most, two resets each */
	/* a bit that never clears and brings nothing: off after a while, on again with the tick */
	sc.sc_card.pause = 0; CHECK(re_init(&sc) == 0);
	int n = 0; uint16_t *imr = (uint16_t *)(R + RL_IMR);
	for (*imr = 1; n < 200000 && *imr; n++) { *(uint16_t *)(R + RL_ISR) = RL_ISR_TX_ERR; re_intr(&sc); }
	CHECK(n < 1000);
	*(uint16_t *)(R + RL_ISR) = 0; re_tick(&sc); CHECK(*imr == sc.rl_intrs);
}

int main() {
	faults();
	for (uint32_t rev : {0x4c000000u, 0x4c100000u, 0x50800000u, 0x50900000u, 0x5c800000u})
		fifo(rev, rev >> 20 == 0x508 ? RT_DEVICEID_8101E : 0x8168, 0xffff0038, 0xffff0048, 0xffff4f87, 0xfffffff9, 0xffffefff);
	for (uint32_t rev : {0x54000000u, 0x54100000u})
		fifo(rev, 0x8168, 0xffff0038, 0xffff0048, 0xfffff0f0, 0xfffffff9, 0xffffefff);

	/* a chip without an entry gets none of it: a new revision of the G, the 8168E, the PCI 8169 */
	for (uint32_t rev : {0x4c700000u, 0x2c100000u, 0x10000000u}) {
		start(rev, 0x8168);
		bool left = R[0x57] == 0xff && !(reg32(RL_TXCFG) & 0x80);
		for (uint32_t e : E) left = left && e == 0xffffffff;
		CHECK(left);
	}

	/* a dead transmitter is noticed although a new frame is queued every second */
	fresh();
	int s = 0;
	do { queue(); s++; } while (!second() && s < 60);
	CHECK(s == RE_TX_TIMEOUT);

	/* ... and although the driver keeps looking for finished frames */
	fresh();
	for (s = 0; s < 60; ) { queue(); re_txeof(&sc); s++; if (second()) break; }
	CHECK(s == RE_TX_TIMEOUT);

	/* a full ring that does not move wakes nobody: the queue would only come back with the same frame */
	fresh();
	queue(); queue(); done = 0;
	CHECK(re_txeof(&sc) && done == 0);
	sent(0);
	CHECK(re_txeof(&sc) && done == 1);

	/* a slow one that still sends is left alone, and an empty ring stops the count */
	fresh();
	for (int i = 0; i < 20; i++) queue();
	for (int i = 0; i < 20; i++) {
		CHECK(!second() && !second() && !second());
		sent(i); re_txeof(&sc);
	}
	CHECK(sc.sc_timer == 0 && done > 0);
	queue();
	CHECK(sc.sc_timer == RE_TX_TIMEOUT);

	/* what an interrupt should have told: a pending cause, a frame received, a frame sent; and nothing else */
	fresh();
	CHECK(!re_unserved(&sc));
	queue();
	CHECK(!re_unserved(&sc));
	sent(0);
	CHECK(re_unserved(&sc));
	re_txeof(&sc);
	CHECK(!re_unserved(&sc));
	rx[0].rl_cmdstat = 64;
	CHECK(re_unserved(&sc));
	rx[0].rl_cmdstat = RL_RDESC_CMD_OWN;
	*(uint16_t *)(R + RL_ISR) = RL_ISR_TIMEOUT_EXPIRED;
	CHECK(re_unserved(&sc));
	*(uint16_t *)(R + RL_ISR) = RL_ISR_TX_OK;	/* not one we asked for while the timer moderates */
	CHECK(!re_unserved(&sc));
	*(uint16_t *)(R + RL_ISR) = 0xffff;		/* the card is gone */
	CHECK(!re_unserved(&sc));

	/* the previous owner's ring addresses are still in the chip */
	fresh(); memset(R + RL_TXLIST_ADDR_LO, 0x66, 8); memset(R + RL_RXLIST_ADDR_LO, 0x66, 8);
	sc.rl_tx_list_pa = 0x111111000ull; sc.rl_rx_list_pa = 0x222222000ull; turnedOn = turnedOff = 0;
	re_init(&sc);
	CHECK(turnedOn == 1 && master && (R[RL_COMMAND] & (RL_CMD_TX_ENB | RL_CMD_RX_ENB)));
	re_stop(&sc);
	CHECK(turnedOff == 2 && !master && quiet && R[RL_COMMAND] == 0);

	/* ... and ours are in once the driver has looked at the chip: macOS lets it transfer when the interrupt is registered, right after that */
	fresh(); memset(R + RL_TXLIST_ADDR_LO, 0x66, 8); memset(R + RL_RXLIST_ADDR_LO, 0x66, 8);
	sc.rl_tx_list_pa = 0x111111000ull; sc.rl_rx_list_pa = 0x222222000ull; turnedOn = 0;
	re_attach(&sc);
	CHECK(turnedOn == 0 && !memcmp(R + RL_TXLIST_ADDR_LO, &sc.rl_tx_list_pa, 8) && !memcmp(R + RL_RXLIST_ADDR_LO, &sc.rl_rx_list_pa, 8));

	printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures != 0;
}
