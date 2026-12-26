// SPDX-License-Identifier: MIT
// AnathemaBGE's own ring code with ring indices no chip should write: it must come back, and touch nothing for them.
#include "../../AnathemaBGE/bge.cpp"
#include "check.h"
uint32_t bge_pci_conf_read(void *, int) { return 0; }
void bge_pci_conf_write(void *, int, uint32_t) {}
static struct bge_softc sc; static struct bge_status_block sb; static struct bge_rx_bd ret[1024];
static uint8_t regs[0x8000], buf[2048]; static int in, done;
static void input(void *, const uint8_t *, int, int) { in++; }
static void txdone(void *) { done++; }
int main() {
	sc.bge_bhandle = (bus_space_handle_t)regs; sc.bge_status_block = &sb; sc.bge_rx_return_ring = ret; sc.bge_return_ring_cnt = 512;
	sc.bge_rx_std_len = 1600; sc.sc_input = input; sc.sc_txdone = txdone; sc.sc_running = 1;
	for (auto &b : sc.bge_rx_buf) b = buf;
	for (auto &r : ret) r.bge_idx = 0xffff;
	alarm(5);
	for (unsigned v : {512u, 1024u, 0x7fffu, 0xffffu}) {
		sb.bge_idx[0].bge_rx_prod_idx = v; bge_rxeof(&sc); CHECK(sc.bge_rx_saved_considx == 0 && in == 0);
		sc.bge_txcnt = 5; sb.bge_idx[0].bge_tx_cons_idx = v; bge_txeof(&sc); CHECK(sc.bge_tx_saved_considx == 0 && sc.bge_txcnt == 5 && !done);
	}
	sb.bge_idx[0].bge_tx_cons_idx = 6; bge_txeof(&sc); CHECK(sc.bge_txcnt == 5 && !done);	/* one more than queued */
	sb.bge_idx[0].bge_tx_cons_idx = 5; bge_txeof(&sc); CHECK(sc.bge_txcnt == 0 && done == 1);
	sc.bge_tx_saved_considx = 510; sc.bge_txcnt = 4; sb.bge_idx[0].bge_tx_cons_idx = 2; bge_txeof(&sc); CHECK(sc.bge_txcnt == 0 && done == 2);
	return result();
}
