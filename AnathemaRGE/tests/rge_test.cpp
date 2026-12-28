/* Host test of the chip side (rge.cpp, rge_r26.cpp) against a simulated register file: run tests/run.sh.
 * The simulation knows only what the driver itself relies on (OpenBSD's rge(4)): the indirect MAC and PHY windows with
 * their busy bits, the reset and FIFO bits, and the PHY's patch handshake. It says nothing about real silicon. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../rge_var.h"

static uint8_t R[0x10000];
static uint16_t sram[0x10000];			/* the PHY's memory behind 0xa436 (address) and 0xa438 (data) */
static uint16_t mac[3][0x8000], phy[0x8000];	/* the MAC's microcode RAM has pages, picked by 0xe446 */
static uint32_t macocp, phyocp, ephyar, csiar, hwrev;
static unsigned long macwrites, badmac;
static int inputs, inputLen, inputCsum, errors, failures;

#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s (rev %08x)\n", __FILE__, __LINE__, #c, hwrev); } } while (0)

static uint64_t waited;				/* microseconds the driver has spun, with the work loop held */
static int gone, frozen; static uint32_t syserr;	/* the card is pulled or without power; its registers stand still; status bits that never clear */
static unsigned long resets; static uint32_t alive;
void IODelay(unsigned us) { waited += us; }
void IOSleep(unsigned ms) { waited += ms * 1000; }
static int page() { return mac[0][0xe446 >> 1] & 3; }
static uint16_t *macreg(uint32_t reg) { int p = reg >= 0xf800 && reg < 0xfa00 ? page() : 0; return &mac[p > 2 ? 2 : p][reg >> 1]; }

uint32_t fake_read(uint32_t reg, int size) {
	uint32_t v = 0;
	if (gone) return size == 4 ? 0xffffffff : size == 2 ? 0xffff : 0xff;
	if (reg == RGE_ISR && syserr) return syserr;
	if (reg == RGE_MACOCP) return *macreg((macocp >> 16 & 0x7fff) << 1);
	if (reg == RGE_PHYOCP) return phyocp;
	if (reg == RGE_EPHYAR) return ephyar;
	if (reg == RGE_CSIAR) return csiar;
	memcpy(&v, R + reg, size);
	if (reg <= RGE_TXCFG && reg + size > RGE_TXCFG) return (v & ~RGE_TXCFG_HWREV) | hwrev;
	if (reg == RGE_CMD) return v & ~RGE_CMD_RESET;
	if (reg == RGE_MCUCMD) return v | 0x32;		/* FIFOs empty, link list ready */
	if (reg == RGE_TWICMD) return v | 0x0200;
	return v;
}
void fake_write(uint32_t reg, uint32_t val, int size) {
	if (gone || frozen) return;
	if (reg == RGE_CMD && (val & RGE_CMD_RESET)) resets++;
	if (reg == RGE_MACOCP) {
		macocp = val;
		if (val & RGE_MACOCP_BUSY) {
			uint32_t r = (val >> 16 & 0x7fff) << 1;
			*macreg(r) = val; macwrites++;
			if (r >= 0xfa00 && r < 0xfc00) badmac++;	/* past the microcode RAM page */
		}
		return;
	}
	if (reg == RGE_PHYOCP) {
		uint32_t r = (val >> 16 & 0x7fff) << 1;
		if (val & RGE_PHYOCP_BUSY) {
			phy[r >> 1] = val; phyocp = 0;
			if (r == 0xa438) sram[phy[0xa436 >> 1]] = val;
			if (r == 0xb820) phy[0xb800 >> 1] = val & 0x10 ? 0x40 : 0;
			if (r == 0xa400) phy[r >> 1] &= ~0x8000;
		} else {
			phyocp = RGE_PHYOCP_BUSY | (r == 0xa420 ? 3 : r == 0xa438 ? sram[phy[0xa436 >> 1]] : phy[r >> 1]);
		}
		return;
	}
	if (reg == RGE_EPHYAR) { ephyar = val ^ RGE_EPHYAR_BUSY; return; }
	if (reg == RGE_CSIAR) { csiar = val ^ RGE_CSIAR_BUSY; return; }
	if (reg == RGE_ISR) { uint32_t v; memcpy(&v, R + reg, 4); v &= ~val; memcpy(R + reg, &v, 4); return; }
	memcpy(R + reg, &val, size);
}

static struct rge_softc sc;
static uint8_t txring[RGE_TX_CNT * 32], rxring[RGE_RX_CNT * 32], txbuf[RGE_TX_CNT * RGE_BUF_SIZE], rxbuf[RGE_RX_CNT * RGE_BUF_SIZE];
static uint32_t cfg(void *, int) { return 0; }
static void setcfg(void *, int, uint32_t) {}
static void in(void *, const uint8_t *, int len, int csum, int) { inputs++; inputLen = len; inputCsum = csum; }
static void ierr(void *) { errors++; }
static void oerr(void *, int) { errors++; }
static int wakes;
static void txdone(void *) { wakes++; }

static void rnd(void *b, unsigned n) { memset(b, 0xff, n); }

/* a card in D3 that loses its BARs on the way to D0 (No_Soft_Reset clear) */
static uint32_t C[0x100 / 4], early;
static uint32_t pciRead(void *, int off) { return C[off / 4]; }
static void pciWrite(void *, int off, uint32_t v) {
	if (off == 0x44) {
		if ((C[0x11] & 3) == 3 && !(v & 3)) for (int i = 1; i < 16; i++) if (i != 2 && i != 11) C[i] = 0;
		if (v & 0x8000) v &= ~0x8000;
	}
	if (off == 4 && (v & 6) && !C[6]) early++;	/* memory on before the BAR is back */
	C[off / 4] = v;
}
static void powerTest() {
	uint32_t want[16];
	for (int i = 0; i < 16; i++) want[i] = C[i] = 0x01010101u * (i + 1);
	want[1] = C[1] = 0x00100406; C[0x11] = 0x8103;
	CHECK(rge_power_up(pciRead, pciWrite, NULL, 0x40) == 1);
	CHECK((C[0x11] & 0x0103) == 0 && early == 0);
	want[1] &= 0xffff;
	CHECK(memcmp(want, C, sizeof want) == 0);
	CHECK(rge_power_up(pciRead, pciWrite, NULL, 0x40) == 0);	/* awake already */
	CHECK(rge_power_up(pciRead, pciWrite, NULL, 0) == 0);
}

static uint8_t perm[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55}, live[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
static int bring(uint32_t rev) {
	memset(R, 0, sizeof R); memset(mac, 0, sizeof mac); memset(phy, 0, sizeof phy); memset(&sc, 0, sizeof sc); sc.sc_card.alive = &alive;
	hwrev = rev; macwrites = badmac = 0;
	memcpy(R + 0x19e0, perm, 6); memcpy(R, live, 6);
	sc.sc_dev.dv_xname = "test"; sc.sc_input = in; sc.sc_ierror = ierr; sc.sc_oerror = oerr; sc.sc_txdone = txdone;
	sc.sc_cfg_read32 = cfg; sc.sc_cfg_write32 = setcfg;
	sc.rge_tx_list = (struct rge_tx_desc *)txring; sc.rge_rx_list = (struct rge_rx_desc *)rxring;
	sc.rge_tx_buf = txbuf; sc.rge_rx_buf = rxbuf; sc.rge_tx_buf_pa = 0x10000000;
	for (int i = 0; i < RGE_RX_PAGES; i++) sc.rge_rx_page_pa[i] = 0x200000000ull + (RGE_RX_PAGES - i) * 0x3000ull;	/* scattered */
	sc.rge_flags = RGE_FLAG_MSI; sc.sc_random = rnd;
	return rge_attach(&sc);
}

static uint32_t txcmd(int i) {
	return sc.rge_flags & RGE_FLAG_TXDESCV2 ? ((struct rge_tx_desc_v2 *)txring)[i].rge_cmdsts : ((struct rge_tx_desc *)txring)[i].rge_cmdsts;
}

/* a frame of LEN bytes in slot IDX, as the chip leaves it; ok = checksums good */
static void deliver(int idx, int len, int ok, int firstlast) {
	if (sc.rge_flags & RGE_FLAG_RXDESCV2) {
		struct rge_rx_desc_v2 *d = &((struct rge_rx_desc_v2 *)rxring)[idx];
		d->rx_qword0.rge_extsts = RGE_RDEXTSTS_IPV4;
		d->rx_qword0.rge_cmdsts = len | RGE_RDCMDSTS_TCPPKT_V2 | (firstlast & 2 ? RGE_RDCMDSTS_SOF_V2 : 0) | (firstlast & 1 ? RGE_RDCMDSTS_EOF_V2 : 0) | (ok ? 0 : RGE_RDCMDSTS_TCPCSUMERR_V2);
	} else {
		struct rge_rx_desc *d = &((struct rge_rx_desc *)rxring)[idx];
		d->hi_qword1.rx_qword4.rge_extsts = RGE_RDEXTSTS_IPV4 | RGE_RDEXTSTS_TCPPKT | (ok ? 0 : RGE_RDEXTSTS_TCPCSUMERR);
		d->hi_qword1.rx_qword4.rge_cmdsts = len | (firstlast & 2 ? RGE_RDCMDSTS_SOF : 0) | (firstlast & 1 ? RGE_RDCMDSTS_EOF : 0);
	}
}

/* the length the driver gives the chip for a frame of LEN bytes with this UDP destination port */
static int sent(int len, int port) {
	uint8_t *b = txbuf; memset(b, 0, 256);
	b[12] = 0x08; b[14] = 0x45; b[23] = 17; b[36] = port >> 8; b[37] = port;
	rge_encap(&sc, 0, len);
	return txcmd(0) & 0xffff;
}

/* The faults a PC sees: a card that is pulled, loses its power or stands still, at every moment; and one that comes back.
 * Nothing may hold the work loop for long (a whole setup of a healthy chip spins a few ms), and the pauses must grow. */
static void faultTest(uint32_t rev) {
	CHECK(bring(rev) == 0 && rge_init(&sc) == 0 && sc.sc_running);
	uint16_t st = RGE_PHYSTAT_LINK | RGE_PHYSTAT_1000MBPS; memcpy(R + RGE_PHYSTAT, &st, 2);
	int fdx = 0; CHECK(rge_link_speed(&sc, &fdx) == 1000);
	/* pulled while running */
	gone = 1; alive = ~0u; waited = 0;
	CHECK(!rge_get_link_status(&sc) && rge_link_speed(&sc, &fdx) == 0);
	CHECK(rge_recover(&sc) == -1 && !sc.sc_running);
	int lines = 0, tries = 0;
	for (int t = 0; t < 600; t++) { uint64_t w = waited; lines += rge_recover(&sc) != 0; tries += waited != w; CHECK(waited - w < 100000); }
	CHECK(lines == 0 && tries == 0);	/* one look at a register a second, no setup */
	CHECK(rge_init(&sc) != 0 && !sc.sc_running);			/* enable() or wake without a card */
	gone = 0; alive = 0;
	int back = 0; for (int t = 0; t < 61 && !back; t++) back = rge_recover(&sc) == 2;
	CHECK(back && sc.sc_running);
	int said = 0; for (int t = 0; t < 90; t++) said += rge_recover(&sc) == 1;
	CHECK(said == 1 && !sc.sc_card.pause);
	/* standing still, before and in the middle of a setup, with either answer of the PHY */
	for (int busy = 0; busy < 2; busy++) {
		phyocp = busy ? RGE_PHYOCP_BUSY : 0; frozen = 1; waited = 0;
		CHECK(rge_init(&sc) != 0 && !sc.sc_running);
		if (waited > 2500000) printf("  frozen (busy %d): %llu ms\n", busy, (unsigned long long)waited / 1000);
		CHECK(waited < 2500000);
		lines = tries = 0; sc.sc_card.pause = sc.sc_card.next = 0; sc.sc_goneSaid = 0;
		for (int t = 0; t < 600; t++) { uint64_t w = waited; lines += rge_recover(&sc) != 0; tries += waited != w; }
		if (tries < 35 || tries > 45) printf("  frozen (busy %d): %d tries in 10 minutes\n", busy, tries);
		CHECK(lines == 1 && tries >= 35 && tries <= 45);	/* pauses of 1, 2, 4, 8 and then 16 s: 40 */
		frozen = 0; CHECK(rge_init(&sc) == 0 && sc.sc_running); sc.sc_card.pause = 0; sc.sc_goneSaid = 0;
	}
	/* a bus error that never clears: set up again once at once, then after pauses */
	resets = 0; sc.sc_card.pause = 0; syserr = RGE_ISR_SYSTEM_ERR; sc.rge_intrs |= RGE_ISR_SYSTEM_ERR;
	for (int t = 0; t < 120; t++) { for (int i = 0; i < 100; i++) { rge_intr(&sc); sc.rge_intrs |= RGE_ISR_SYSTEM_ERR; } rge_recover(&sc); }
	if (!(resets > 4 && resets < 130)) printf("  %d resets\n", resets);
	CHECK(resets > 4 && resets < 130);
	/* a status bit that never clears and brings nothing: off after a while, on again with the tick */
	syserr = 0; sc.sc_card.pause = 0; CHECK(rge_init(&sc) == 0);
	syserr = RGE_ISR_PCS_TIMEOUT | (sc.rge_intrs & ~(RGE_ISR_SYSTEM_ERR | RGE_ISR_LINKCHG));
	uint32_t imr = 1; int n = 0;
	for (; n < 200000 && imr; n++) { rge_intr(&sc); memcpy(&imr, R + RGE_IMR, 4); }
	CHECK(n < 1000);
	syserr = 0; rge_tick(&sc); memcpy(&imr, R + RGE_IMR, 4); CHECK(imr == sc.rge_intrs);
	/* stop twice, and with the card gone */
	rge_stop(&sc); rge_stop(&sc); gone = 1; alive = ~0u; waited = 0; rge_stop(&sc); CHECK(waited < 100000); gone = 0; alive = 0;
}

int main() {
	static const struct { uint32_t rev; const char *name; int txv2, rxv2, macmcu; } chip[] = {
		{0x60900000, "RTL8125", 0, 0, 1}, {0x64100000, "RTL8125B", 0, 0, 1}, {0x68100000, "RTL8125BP", 0, 1, 1},
		{0x68800000, "RTL8125D", 0, 1, 1}, {0x68900000, "RTL8125D", 0, 1, 1},
		{0x64900000, "RTL8126", 1, 1, 1}, {0x64a00000, "RTL8126", 1, 1, 1},
	};
	for (auto &c : chip) {
		CHECK(rge_known(c.rev));
		CHECK(bring(c.rev) == 0);
		CHECK(!strcmp(sc.rge_chipname, c.name));
		CHECK(!!(sc.rge_flags & RGE_FLAG_TXDESCV2) == c.txv2 && !!(sc.rge_flags & RGE_FLAG_RXDESCV2) == c.rxv2);
		CHECK(sc.rge_flags & RGE_FLAG_MSI);	/* the flag bits must not overlap */
		CHECK(badmac == 0);
		CHECK(mac[0][0xfc26 >> 1] == 0x8000 && mac[0][0xfc48 >> 1] != 0);	/* microcode switched on */
		/* the version at the end of page 2 is what the driver compares before loading: a second init must not load */
		CHECK(mac[2][0xf9f8 >> 1] != 0);
		macwrites = 0;
		R[RGE_INT_CFG0] |= RGE_INT_CFG0_EN;	/* another system left one interrupt per MSI-X vector on */
		sram[0x801e] = 0x0123;						/* an older microcode, left by the firmware */
		phy[(0xa400 + 2 * 2) >> 1] = 0x001c; phy[(0xa400 + 3 * 2) >> 1] = 0xc849;
		CHECK(rge_init(&sc) == 0);
		CHECK(sc.rge_rcodefound == 0x0123);
		CHECK(!sc.rge_rcodewant || sc.rge_rcodenow == sc.rge_rcodewant);	/* the load took */
		CHECK(sc.rge_rcodewant || sc.rge_type == MAC_R25BP);
		struct rge_phystate ps;
		phy[(0xa400 + 5 * 2) >> 1] = 0; rge_phy_state(&sc, &ps);
		CHECK(ps.id == 0x001cc849 && !ps.partner);
		phy[(0xa400 + 5 * 2) >> 1] = 0x4de1; rge_phy_state(&sc, &ps);
		CHECK(ps.partner == 0x4de1);
		CHECK(!(R[RGE_INT_CFG0] & RGE_INT_CFG0_EN));
		CHECK(macwrites < 400);
		CHECK(sc.sc_running && (R[RGE_CMD] & (RGE_CMD_TXENB | RGE_CMD_RXENB)) == (RGE_CMD_TXENB | RGE_CMD_RXENB));
		CHECK((mac[0][0xeb58 >> 1] & 3) == (c.txv2 ? 2 : 1));
		CHECK(!!(R[RGE_RXCFG + 3] & (RGE_RXCFG_ENBDESCV1 >> 24)) == !c.rxv2);

		/* receive: good, bad checksum, a frame in two pieces, one after it, and the ring's wrap */
		inputs = errors = 0;
		deliver(0, 64 + 4, 1, 3); rge_rxeof(&sc);
		CHECK(inputs == 1 && inputLen == 64 && (inputCsum & RGE_RXCSUM_L4_OK) && (inputCsum & RGE_RXCSUM_IP4_OK));
		deliver(1, 64 + 4, 0, 3); rge_rxeof(&sc);
		CHECK(inputs == 2 && (inputCsum & RGE_RXCSUM_L4) && !(inputCsum & RGE_RXCSUM_L4_OK));
		deliver(2, 2048, 1, 2); deliver(3, 100, 1, 1); deliver(4, 100, 1, 3); rge_rxeof(&sc);
		CHECK(inputs == 3 && errors == 1);
		for (int i = 5; i < RGE_RX_CNT + 5; i++) { deliver(i % RGE_RX_CNT, 1518, 1, 3); rge_rxeof(&sc); }
		CHECK(inputs == 3 + RGE_RX_CNT && sc.rge_rxq_considx == 5);
		for (int i = 0; i < RGE_RX_CNT; i++) {			/* every slot back with the chip, at its own buffer */
			uint64_t pa = c.rxv2 ? ((struct rge_rx_desc_v2 *)rxring)[i].qword0.rge_addr : ((struct rge_rx_desc *)rxring)[i].hi_qword0.rge_addr;
			uint32_t st = c.rxv2 ? ((struct rge_rx_desc_v2 *)rxring)[i].rx_qword0.rge_cmdsts : ((struct rge_rx_desc *)rxring)[i].hi_qword1.rx_qword4.rge_cmdsts;
			CHECK(pa == 0x200000000ull + (RGE_RX_PAGES - i / 2) * 0x3000ull + (i & 1) * 2048 && (st & RGE_RDCMDSTS_OWN));
			CHECK(!(st & RGE_RDCMDSTS_EOR) == (i != RGE_RX_CNT - 1));
		}

		/* transmit: short frames are padded, the 8125 and 8125B also for the PTP ports */
		bool ptp = c.rev == 0x60900000 || c.rev == 0x64100000;
		CHECK(sent(42, 53) == RGE_MIN_FRAMELEN);
		CHECK(sent(74, 319) == (ptp ? 34 + RGE_MIN_PATCHLEN : 74));
		CHECK(sent(74, 320) == (ptp ? 34 + RGE_MIN_PATCHLEN : 74));
		CHECK(sent(74, 321) == 74);
		CHECK(sent(1514, 319) == 1514);
		rge_encap(&sc, RGE_TX_CNT - 1, 100);
		CHECK(txcmd(RGE_TX_CNT - 1) & RGE_TDCMDSTS_EOR);

		/* frames the chip still owns get another doorbell, a drained ring none and no watchdog */
		sc.rge_txq_considx = 0; sc.rge_txq_prodidx = 2; sc.sc_timer = 5;
		rge_encap(&sc, 0, 100); rge_encap(&sc, 1, 100);
		if (c.txv2) ((struct rge_tx_desc_v2 *)txring)[0].rge_cmdsts = 0; else ((struct rge_tx_desc *)txring)[0].rge_cmdsts = 0;
		memset(R + RGE_TXSTART, 0, 2);
		CHECK(rge_txeof(&sc) && sc.rge_txq_considx == 1 && (R[RGE_TXSTART] & RGE_TXSTART_START) && sc.sc_timer == 5);
		if (c.txv2) ((struct rge_tx_desc_v2 *)txring)[1].rge_cmdsts = 0; else ((struct rge_tx_desc *)txring)[1].rge_cmdsts = 0;
		memset(R + RGE_TXSTART, 0, 2);
		CHECK(rge_txeof(&sc) && sc.rge_txq_considx == 2 && !R[RGE_TXSTART] && sc.sc_timer == 0);
		CHECK(!rge_txeof(&sc));

		/* a chip that stops sending: noticed RGE_TX_TIMEOUT seconds after the last frame left, however often another one is
		 * queued or the ring is looked at, and a ring that does not move wakes no output queue (it would come straight back) */
		auto own = [&](int i, bool chip) {
			uint32_t w = chip ? RGE_TDCMDSTS_OWN : 0;
			if (c.txv2) ((struct rge_tx_desc_v2 *)txring)[i].rge_cmdsts = w; else ((struct rge_tx_desc *)txring)[i].rge_cmdsts = w;
		};
		auto queue = [&]() { sc.rge_txq_prodidx = (sc.rge_txq_prodidx + rge_encap(&sc, sc.rge_txq_prodidx, 100)) % RGE_TX_CNT; };
		auto second = [&]() { return sc.sc_timer > 0 && --sc.sc_timer == 0; };	/* AnathemaRGE::tick */
		sc.rge_txq_considx = sc.rge_txq_prodidx = 0; sc.sc_timer = 0; wakes = 0;
		int secs = 0;
		do { queue(); rge_txeof(&sc); secs++; } while (!second() && secs < 60);
		CHECK(secs == RGE_TX_TIMEOUT && wakes == 0);
		sc.sc_timer = RGE_TX_TIMEOUT;
		for (int i = 0; i < secs - 1; i++) { second(); second(); own(i, false); rge_txeof(&sc); CHECK(sc.sc_timer == RGE_TX_TIMEOUT && wakes == i + 1); }
		own(secs - 1, false); rge_txeof(&sc); CHECK(sc.sc_timer == 0);

		/* interrupts that never arrive */
		struct rge_lostintr l = {0, 0, 0, 0};
		uint32_t st, all = 0xffffffff, zero = 0;
		memcpy(R + RGE_IMR, &sc.rge_intrs, 4); memcpy(R + RGE_ISR, &zero, 4);
		CHECK(!rge_lost_intr(&sc, &l) && !rge_polling(&l));		/* an idle link */
		st = sc.rge_intrs; memcpy(R + RGE_ISR, &st, 4);
		CHECK(rge_lost_intr(&sc, &l) && rge_lost_intr(&sc, &l) && !rge_polling(&l));
		l.seen++;
		CHECK(!rge_lost_intr(&sc, &l) && l.missed == 0);		/* one came after all */
		memcpy(R + RGE_IMR, &zero, 4);
		CHECK(!rge_lost_intr(&sc, &l));				/* the filter has it already */
		memcpy(R + RGE_IMR, &sc.rge_intrs, 4);
		for (int i = 0; i < RGE_LOSTINTR_MAX; i++) rge_lost_intr(&sc, &l);
		CHECK(rge_polling(&l));
		memcpy(R + RGE_ISR, &all, 4);
		CHECK(!rge_lost_intr(&sc, &l));				/* the card is gone */

		/* only some get lost: a good second after every loss must not hide it; a loss now and then is not worth polling */
		memcpy(R + RGE_ISR, &st, 4); l = {0, 0, 0, 0};
		for (int i = 0; i < 8; i++) { rge_lost_intr(&sc, &l); l.seen++; rge_lost_intr(&sc, &l); }
		CHECK(rge_polling(&l) && l.missed == 0);
		for (int i = 0; i < 1000; i++) { l.seen++; rge_lost_intr(&sc, &l); }
		CHECK(rge_polling(&l));					/* stays: polling itself makes the checks good */
		l = {0, 0, 0, 0};
		for (int i = 0; i < 20; i++) { rge_lost_intr(&sc, &l); for (int k = 0; k < RGE_LOSTINTR_COST; k++) { l.seen++; rge_lost_intr(&sc, &l); } }
		CHECK(!rge_polling(&l));

		/* interrupts: all ones is a card that is gone, not a system error to reset it for; a link change is passed on */
		macwrites = 0; memcpy(R + RGE_ISR, &all, 4);
		CHECK(rge_intr(&sc) == 0 && macwrites == 0 && !sc.sc_linkchg);
		uint32_t linkBefore = sc.sc_linkintrs;
		st = RGE_ISR_LINKCHG; memcpy(R + RGE_ISR, &st, 4); sc.sc_masked = 1;
		rge_intr(&sc);
		memcpy(&st, R + RGE_ISR, 4);
		CHECK(sc.sc_linkchg && !sc.sc_masked && !st && sc.sc_linkintrs == linkBefore + 1);
		memcpy(&st, R + RGE_IMR, 4);
		CHECK(st == sc.rge_intrs && (st & RGE_ISR_LINKCHG));		/* back on, in either mode */

		memset(R + RGE_ISR, 0, 4);
		rge_stop(&sc);
		CHECK(!sc.sc_running);
		/* sleep: the microcode RAM is lost, the next init must load it again */
		memset(mac, 0, sizeof mac);
		CHECK(rge_init(&sc) == 0 && mac[0][0xfc48 >> 1] != 0 && mac[2][0xf9f8 >> 1] != 0);
		CHECK(sc.rge_rcodefound == 0x0123);			/* the first find stays */
	}
	/* the address: the permanent one, else the one the firmware set, else a made-up one */
	static const uint8_t none[6] = {0}, other[6] = {0x02, 9, 8, 7, 6, 5}, made[6] = {0xfe, 0xff, 0xff, 0xff, 0xff, 0xff};
	memcpy(live, other, 6);
	CHECK(bring(0x64100000) == 0 && !memcmp(sc.sc_enaddr, perm, 6) && !memcmp(R, perm, 6));
	uint8_t good[6]; memcpy(good, perm, 6); memcpy(perm, none, 6);
	CHECK(bring(0x64100000) == 0 && !memcmp(sc.sc_enaddr, other, 6));
	memcpy(live, none, 6);
	CHECK(bring(0x64100000) == 0 && !memcmp(sc.sc_enaddr, made, 6) && !memcmp(R, made, 6));
	memcpy(perm, good, 6); memcpy(live, good, 6);
	powerTest();
	for (auto &c : chip) faultTest(c.rev);

	CHECK(!rge_known(0x70800000));	/* RTL8125CP: Apple's driver */
	CHECK(!rge_known(0x54100000));	/* an RTL8168 */
	CHECK(bring(0x70800000) != 0);
	printf("%s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
