/* Host test of the parts of re.cpp that notice a chip or an interrupt that has gone quiet: run tests/run.sh.
 * The registers are plain memory and the descriptors are changed by hand, so it says nothing about real silicon. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libkern/OSByteOrder.h>
#include "../re_var.h"

static uint8_t R[256], txbuf[RE_TX_DESC_CNT * RE_BUF_SIZE], rxbuf[RE_RX_DESC_CNT * RE_BUF_SIZE];
static struct rl_desc tx[RE_TX_DESC_CNT], rx[RE_RX_DESC_CNT];
static struct rl_softc sc;
static int failures, done;

#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

void IODelay(unsigned us) { (void)us; }
static void input(void *, const uint8_t *, int, int) {}
static void txdone(void *) { done++; }
static void ierror(void *) {}
static void oerror(void *, int) {}

/* the chip may only transfer by itself between "reset, our ring addresses in" and the reset after the stop */
static int master, turnedOn, turnedOff;
static void busmaster(void *, int on) {
	CHECK(R[RL_COMMAND] == RL_CMD_RESET);
	if (on) { uint32_t a[4]; memcpy(a, R + RL_TXLIST_ADDR_LO, 8); memcpy(a + 2, R + RL_RXLIST_ADDR_LO, 8);
		CHECK(a[0] == 0x11111000 && a[1] == 1 && a[2] == 0x22222000 && a[3] == 2); turnedOn++; }
	else turnedOff++;
	master = on;
}

static void fresh() {
	memset(R, 0, sizeof R); memset(tx, 0, sizeof tx); memset(rx, 0, sizeof rx); memset(&sc, 0, sizeof sc);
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

int main() {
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
	CHECK(turnedOff == 2 && !master && R[RL_COMMAND] == RL_CMD_RESET);

	/* ... and ours are in once the driver has looked at the chip: macOS lets it transfer when the interrupt is registered, right after that */
	fresh(); memset(R + RL_TXLIST_ADDR_LO, 0x66, 8); memset(R + RL_RXLIST_ADDR_LO, 0x66, 8);
	sc.rl_tx_list_pa = 0x111111000ull; sc.rl_rx_list_pa = 0x222222000ull; turnedOn = 0;
	re_attach(&sc);
	CHECK(turnedOn == 0 && !memcmp(R + RL_TXLIST_ADDR_LO, &sc.rl_tx_list_pa, 8) && !memcmp(R + RL_RXLIST_ADDR_LO, &sc.rl_rx_list_pa, 8));

	printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures != 0;
}
