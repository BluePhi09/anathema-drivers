/* Host test: whatever the card answers, no command that writes, erases or unlocks reaches its EEPROM. The driver's own source
 * runs against made-up registers with a 93C46/93C56 behind EECMD; one read in 50 is nonsense. It says nothing about real silicon. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>
#include <libkern/OSByteOrder.h>
#include "../re_var.h"

static uint32_t rd(int reg, int len);
static void wr(int reg, int len, uint32_t v);
#undef CSR_READ_1
#undef CSR_READ_2
#undef CSR_READ_4
#undef CSR_WRITE_1
#undef CSR_WRITE_2
#undef CSR_WRITE_4
#define CSR_READ_1(sc, r) ((uint8_t)rd(r, 1))
#define CSR_READ_2(sc, r) ((uint16_t)rd(r, 2))
#define CSR_READ_4(sc, r) rd(r, 4)
#define CSR_WRITE_1(sc, r, v) wr(r, 1, (uint8_t)(v))
#define CSR_WRITE_2(sc, r, v) wr(r, 2, (uint16_t)(v))
#define CSR_WRITE_4(sc, r, v) wr(r, 4, v)
#include "../re.cpp"
#include "../rgephy.cpp"

static uint8_t R[256];
static struct rl_desc tx[RE_TX_DESC_CNT], rx[RE_RX_DESC_CNT];
static uint8_t txbuf[RE_TX_DESC_CNT * RE_BUF_SIZE], rxbuf[RE_RX_DESC_CNT * RE_BUF_SIZE];
static struct re_stats st;
static int oneIn, failures;	/* one read in so many is nonsense; 0: none */
static uint32_t chip;
static const uint8_t addr[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static uint32_t seed;
static uint32_t rnd() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

/* the EEPROM: what its pins see */
static struct { int width, bits, clk, sel; uint32_t in, out; int left; uint16_t mem[256]; bool open; } ee;
static struct { long read, write, erase, unlock, lock, damaged, touched; } n;
static void pins(uint8_t v) {
	bool on = (v & RL_EE_MODE) == RL_EEMODE_PROGRAM && (v & RL_EE_SEL);
	if ((v & RL_EE_MODE) == RL_EEMODE_PROGRAM) n.touched++;
	int clk = on && (v & RL_EE_CLK), full = 3 + ee.width;
	if (!on) {
		uint32_t op = ee.in >> ee.width, a = ee.in & ((1 << ee.width) - 1);
		if (ee.sel && ee.bits >= full) {	/* erase and write begin when the select goes */
			if (op == 7) { n.erase++; n.damaged += ee.open; }
			else if (op == 5) { n.write++; n.damaged += ee.open; }
			else if (op == 4) switch (a >> (ee.width - 2)) {
				case 3: n.unlock++; ee.open = true; break;
				case 0: n.lock++; ee.open = false; break;
				case 1: n.write++; n.damaged += ee.open; break;	/* the whole memory */
				case 2: n.erase++; n.damaged += ee.open; break;
			}
		}
		ee.bits = 0; ee.in = 0; ee.left = 0;
	} else if (clk && !ee.clk) {
		if (ee.bits < full) {
			int d = !!(v & RL_EE_DATAIN);
			if (ee.bits || d) { ee.in = ee.in << 1 | d; ee.bits++; }	/* zeros before the start bit don't count */
			if (ee.bits == full && ee.in >> ee.width == 6) { n.read++; ee.out = ee.mem[ee.in & ((1 << ee.width) - 1)]; ee.left = 16; }
		} else if (ee.left) ee.left--;
	}
	ee.sel = on; ee.clk = clk;
}

static const uint8_t *idr;	/* what stands in the address registers instead, for the first idrLate reads (-1: for good) */
static int idrLate;
static bool restless;
static uint32_t rd(int reg, int len) {
	uint32_t v = 0; memcpy(&v, R + reg, len);
	if (idr && reg >= RL_IDR0 && reg < RL_IDR0 + 6 && idrLate) { v = idr[reg - RL_IDR0]; if (idrLate > 0) idrLate--; }
	if (restless && reg == RL_TXCFG) v = rnd();
	if (reg == RL_EECMD) v = (v & ~RL_EE_DATAOUT) | (ee.bits >= 3 + ee.width && ee.left < 16 && (ee.out >> ee.left & 1));
	if (oneIn && rnd() % oneIn == 0) switch (rnd() % 4) {
		case 0: v = 0; break; case 1: v = ~0u; break; case 2: v = rnd(); break; case 3: v ^= 1u << rnd() % (len * 8);
	}
	return len == 4 ? v : v & ((1u << len * 8) - 1);
}
static void wr(int reg, int len, uint32_t v) {
	if (reg == RL_EECMD) pins(v);
	if (reg == RL_COMMAND) v &= ~RL_CMD_RESET;
	if (reg == RL_PHYAR) v ^= RL_PHYAR_BUSY;
	if (reg == RL_ERIAR) v ^= RL_ERIAR_FLAG;
	memcpy(R + reg, &v, len);
	if (reg == RL_TXCFG) memcpy(R + reg, &chip, 4);
}
void IODelay(unsigned) {}
void IOSleep(unsigned) {}
static void input(void *, const uint8_t *, int, int) {}
static void nothing(void *) {}
static void oerror(void *, int) {}
static void master(void *, int) {}

static struct rl_softc sc;
static int attach(uint32_t txcfg, uint16_t product, int width) {
	memset(&sc, 0, sizeof sc); memset(R, 0, sizeof R); memset(&ee, 0, sizeof ee); ee.width = width;
	chip = txcfg; memcpy(R + RL_TXCFG, &chip, 4); memcpy(R + RL_IDR0, addr, 6);
	ee.mem[0] = 0x8129; memcpy(&ee.mem[RL_EE_EADDR], addr, 6);
	sc.sc_name = "test"; sc.sc_product = product; sc.rl_flags = RL_FLAG_PCIE | RL_FLAG_MSI; sc.rl_regs = R;
	sc.rl_tx_list = tx; sc.rl_rx_list = rx; sc.rl_tx_buf = txbuf; sc.rl_rx_buf = rxbuf; sc.rl_stats = &st;
	sc.sc_input = input; sc.sc_txdone = nothing; sc.sc_busmaster = master; sc.sc_ierror = nothing; sc.sc_oerror = oerror;
	return re_attach(&sc);
}

int main(int argc, char **argv) {
	static const uint16_t ids[] = { 0x8168, 0x8161, 0x2502, 0x2600, 0x8136, 0x8169, 0x8167, 0xc107, 0x4300, 0x4302, 0x0116, 0x000a };
	/* 1. every value the revision can have, on every id, all answers right. Compare this list with an older driver's. */
	seed = 1;
	for (uint16_t id : ids) for (int i = 0; i < 66; i++) {
		bool modern = id == 0x8168 || id == 0x8161 || id == 0x2502 || id == 0x2600;
		uint32_t rev = (uint32_t)(i >> 1) << 26 | (uint32_t)(i & 1) << 23, word = rev | 0x03000700;
		if (i >= 64) word = rev = i == 64 ? 0 : ~0u;
		const char *name = NULL;
		for (const struct re_revision *r = re_revisions; r->re_name; r++) if ((r->re_chipid & RL_TXCFG_HWREV) == (rev & RL_TXCFG_HWREV)) { name = r->re_name; break; }
		memset(&n, 0, sizeof n);
		int r = attach(word, id, 6);
		bool right = !memcmp(sc.sc_enaddr, addr, 6);
		if (r) printf("%04x %08x refused\n", id, word);
		else printf("%04x %08x taken, %s, flags %x mtu %d fifo %d mask %x start %x imtype %d, address from %s%s\n", id, word, name ? name : "unknown", sc.rl_flags,
		    sc.rl_max_mtu, sc.sc_fifo != NULL, sc.rl_rxlenmask, sc.rl_txstart, sc.rl_imtype, n.touched ? "eeprom" : "registers", right ? "" : " WRONG");
		if (!argv[1]) {
			CHECK((r == 0) == (word != ~0u && (word != 0 || !modern) && (name != NULL || modern))); CHECK(r || right);
			CHECK(!modern || !n.touched); CHECK(!r || !n.touched);
		}
		CHECK(!n.write && !n.erase && !n.unlock);
	}
	/* 1b. an 8168B, or an unknown 8168, whose registers hold no address: refused, and the EEPROM isn't asked; one that comes late is taken */
	static const uint8_t none[][6] = { { 0 }, { 255, 255, 255, 255, 255, 255 }, { 0x53, 0x54, 0, 0x12, 0x34, 0x56 } };
	for (uint32_t rev : { 0x30000000u, 0x38000000u, 0x38800000u, 0x6c000000u }) for (int k = 0; k < 6; k++) {
		memset(&n, 0, sizeof n); idr = none[k % 3]; idrLate = k < 3 ? -1 : 30;
		int r = attach(rev | 0x03000700, 0x8168, 6);
		idr = NULL;
		if (argv[1]) { printf("%08x, registers %02x:%02x..., %s: %s, address %02x:%02x:%02x:%02x:%02x:%02x\n", rev, none[k % 3][0], none[k % 3][1], k < 3 ? "for good" : "at first",
		    r ? "refused" : "taken", sc.sc_enaddr[0], sc.sc_enaddr[1], sc.sc_enaddr[2], sc.sc_enaddr[3], sc.sc_enaddr[4], sc.sc_enaddr[5]); continue; }
		CHECK((r == 0) == (k >= 3)); CHECK(r || !memcmp(sc.sc_enaddr, addr, 6)); CHECK(!n.touched);
	}
	/* 1c. a revision that is never the same twice */
	for (uint16_t id : ids) if (!argv[1]) { restless = true; CHECK(attach(0x54100700, id, 6) != 0); restless = false; }
	/* 2. a card that is not there */
	for (uint32_t v : { 0u, 0xffffffffu }) for (uint16_t id : ids) {
		memset(&n, 0, sizeof n); oneIn = 0; chip = v; attach(v, id, 6);
		memset(&n, 0, sizeof n); struct rl_softc keep = sc; memset(R, v, sizeof R); chip = v;
		sc = keep; int r = re_attach(&sc);
		if (!argv[1]) { CHECK(r != 0); CHECK(!n.touched); }
	}
	/* 3. one answer in 50 is nonsense */
	int starts = 20000;
	for (uint16_t id : ids) {
		static const uint32_t newer[] = { 0x54100000, 0x4c000000, 0x2c800000, 0x28000000, 0x30000000, 0x38000000, 0x3c000000 },
		    older[] = { 0x00000000, 0x04000000, 0x10000000, 0x18000000, 0x98000000, 0x7cc00000 }, fast[] = { 0x34000000, 0x30800000, 0x44800000 };
		bool modern = id == 0x8168 || id == 0x8161 || id == 0x2502 || id == 0x2600;
		memset(&n, 0, sizeof n); int refused = 0, wrong = 0;
		for (int i = 0; i < starts; i++) {
			seed = 0x9e3779b9u * (i + 1) ^ id; oneIn = 50;
			uint32_t rev = modern ? newer[i % 7] : id == 0x8136 ? fast[i % 3] : older[i % 6];
			if (attach(rev | 0x03000700, id, 6 + 2 * (i / 6 % 2)) != 0) refused++;
			else wrong += sc.sc_hwrev != (rev & RL_TXCFG_HWREV);
		}
		oneIn = 0;
		printf("%04x: %d starts, %d refused, %d taken for another chip; EEPROM touched %ld times, read %ld, write %ld, erase %ld, unlock %ld, damaged %ld\n",
		    id, starts, refused, wrong, n.touched, n.read, n.write, n.erase, n.unlock, n.damaged);
		CHECK(!n.write && !n.erase && !n.unlock);
		CHECK(!modern || !n.touched); CHECK((refused < starts / 1000 && wrong < starts / 1000) || argv[1]);
	}
	printf("%d failures\n", failures);
	return failures != 0;
}
