/*
 * The card's control channel (MHI), through if_qwx_pci.c itself: a place in the event ring or in a message ring that is none
 * must not make the walk endless, and one that nothing was sent from must not be handed on. The next right event goes on.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/queue.h>
#include <unistd.h>
#define PAGE_SIZE 4096
#ifndef TAILQ_FOREACH_SAFE
#define TAILQ_FOREACH_SAFE(v, h, f, t) for ((v) = TAILQ_FIRST(h); (v) && ((t) = TAILQ_NEXT(v, f), 1); (v) = (t))
#endif
#include "../../src/qwx/if_qwx_pci.c"
#undef printf
#undef free
#undef malloc

static int bad, checks, got, freed;
void qwx_os_printf(const char *f, ...) { }
void qwx_qrtr_recv_msg(struct qwx_softc *s, struct mbuf *m) { got++; }
void qwx_m_freem(struct mbuf *m) { freed += m != NULL; }
/* no time passes here and there is no memory: a start ends early, but it has read the places by then */
static uint32_t *ctrl;
void qwx_os_delay(uint32_t us) { if (ctrl) *ctrl &= ~MHI_CTRL_RESET_MASK; }	/* the card's reset is over */
int qwx_os_tsleep(void *o, void *chan, const char *w, uint64_t ns) { return EWOULDBLOCK; }
void qwx_os_wakeup(void *chan) { }
struct qwx_dmamem *qwx_dmamem_alloc(bus_dma_tag_t t, bus_size_t size, bus_size_t align) { return NULL; }
int qwx_loadfirmware(struct qwx_softc *s, int w, const char *n, u_char **d, size_t *l) { return EIO; }
void *qwx_os_malloc(size_t n, int zero) { return NULL; }
void qwx_os_free(void *p, size_t n) { }
void qwx_glue_fw_crash(void *os) { }
#define T(c, ...) do { checks++; if (!(c)) { bad++; printf("FAIL mhi: " __VA_ARGS__); puts(""); } } while (0)

enum { N = 16, EL = sizeof(struct qwx_mhi_ring_element) };
static struct qwx_pci_softc *psc;
static struct qwx_mhi_event_ctxt ctx;
static struct qwx_mhi_chan_ctxt chan[2];
static struct qwx_dmamap maps[8];
static struct qwx_dmamem dm[8];
static struct qwx_mhi_ring_element ev[N], el[2][N];
static struct mbuf mb[2][N];
enum { ROOM = 4096, BAR = 0x2000 };	/* bytes of registers, with words around them that nobody may touch */
static uint32_t regs[ROOM + BAR / 4 + ROOM];

static struct qwx_dmamem *mem(int i, uint64_t dva, void *kva, size_t size)
{
	maps[i].dm_segs[0].ds_addr = dva; dm[i].map = &maps[i]; dm[i].kva = kva; dm[i].size = size;
	return &dm[i];
}
static struct qwx_pci_event_ring *er;
static struct qwx_pci_xfer_ring *in, *out;

static void begin(void)
{
	memset(psc, 0, sizeof *psc); memset(&ctx, 0, sizeof ctx); memset(ev, 0, sizeof ev); memset(mb, 0, sizeof mb);
	got = freed = 0;
	psc->sc_regs = (void *)(regs + ROOM); psc->sc_mapsize = BAR;
	psc->event_ctxt = mem(0, 0x1000, &ctx, sizeof ctx); psc->chan_ctxt = mem(1, 0x2000, chan, sizeof chan);
	er = &psc->event_rings[0]; er->dmamem = mem(2, 0x10000, ev, sizeof ev); er->size = sizeof ev; er->event_ctxt = &ctx;
	er->rp = 0x10000; er->wp = 0x10000 + sizeof ev - EL; er->db_addr = 0x100;
	ctx.rp = er->rp; ctx.wp = er->wp;
	for (int k = 0; k < 2; k++) {
		struct qwx_pci_xfer_ring *x = &psc->xfer_rings[k];
		x->dmamem = mem(3 + k, 0x20000 + 0x1000 * k, el[k], sizeof el[k]); x->size = sizeof el[k];
		x->mhi_chan_id = 20 + k; x->chan_ctxt = &chan[k]; x->db_addr = 0x200 + 0x10 * k;
		x->mhi_chan_direction = k ? MHI_CHAN_TYPE_INBOUND : MHI_CHAN_TYPE_OUTBOUND;
		x->rp = x->wp = 0x20000 + 0x1000 * k;
		for (int i = 0; i < N; i++) {
			x->data[i].map = &maps[5];
			if (k || i < 3) { x->data[i].m = &mb[k][i]; mb[k][i].m_pkthdr.len = 64; }	/* 3 are sent, all wait for messages */
		}
	}
	out = &psc->xfer_rings[0]; in = &psc->xfer_rings[1]; out->queued = 3; out->wp += 3 * EL;
}

/* the same with everything that a start looks at */
static void whole(void)
{
	static uint64_t events[64], chans[128 * 8], cmd[64];
	begin();
	psc->event_ctxt = mem(0, 0x1000, events, sizeof events); psc->chan_ctxt = mem(1, 0x2000, chans, sizeof chans);
	psc->cmd_ctxt = mem(6, 0x3000, cmd, sizeof cmd); psc->max_chan = 128;
	for (unsigned i = 0; i < nitems(psc->event_rings); i++) psc->event_rings[i].dmamem = mem(2, 0x10000, ev, sizeof ev);
	psc->cmd_ring.dmamem = mem(7, 0x30000, ev, sizeof ev);
}

static int e;	/* the card's next event */
static void tell(int k, uint64_t ptr)
{
	ev[e].ptr = ptr;
	ev[e].dword[0] = (MHI_EV_CC_EOT << MHI_TRE0_EV_CODE_SHFT) | 32;
	ev[e].dword[1] = (MHI_PKT_TYPE_TX_EVENT << MHI_TRE1_EV_TYPE_SHFT) | ((20 + k) << MHI_TRE1_EV_CHID_SHFT);
	e = (e + 1) % N; ctx.rp = 0x10000 + e * EL;
}
static void look(void) { qwx_pci_intr_data_event(psc, er, 0); }

int main(void)
{
	alarm(60);
	psc = calloc(1, sizeof *psc);
	static const uint64_t none[] = { 1, 4, 8, 12, 3 * EL + 8, sizeof ev - 1, sizeof ev, sizeof ev + EL, 1ull << 40, ~0ull - 0x20000 };
	for (unsigned i = 0; i < nitems(none); i++) {
		/* the place in the event ring */
		begin(); e = 0;
		tell(1, 0x21000); look(); T(got == 1, "a message: %d", got);
		uint64_t right = ctx.rp;
		ctx.rp = 0x10000 + none[i];
		look(); T(got == 1 && er->rp == right, "event place 0x%llx is believed", (unsigned long long)none[i]);
		T(!qwx_pci_intr_ctrl_event(psc, er, 1) && er->rp == right, "control event place 0x%llx is believed", (unsigned long long)none[i]);
		tell(1, 0x21000 + EL); look(); T(got == 2, "the next message after 0x%llx: %d", (unsigned long long)none[i], got);
		/* the place in the message ring */
		tell(1, 0x21000 + none[i]); look(); T(got == 2, "message place 0x%llx is believed", (unsigned long long)none[i]);
		tell(1, 0x21000 + 3 * EL); look(); T(got == 4, "both messages after 0x%llx: %d", (unsigned long long)none[i], got);
	}
	/* sent: 3; the card says 7 are done */
	begin(); e = 0;
	tell(0, 0x20000); look(); T(freed == 1 && out->queued == 2, "one sent: %d", freed);
	tell(0, 0x20000 + 6 * EL); look();
	T(freed == 3 && out->queued == 0 && out->rp == out->wp, "never sent, but done: %d free, %d wait", freed, out->queued);
	/* round the end */
	begin(); e = 0;
	for (int i = 0; i < 5 * N; i++) { tell(1, 0x21000 + (i % N) * EL); look(); }
	T(got == 5 * N, "%d messages in a row: %d", 5 * N, got);
	/* the places of its registers that the card names itself */
	static const uint32_t place[] = { 0x1653e605, BAR, BAR - 4, BAR - 0x20, BAR + 0x1000, BAR - QWX_MHI_GROUP + 4, 0x101, 0x102, 0x7ffffffc,
		0x80000000, 0xffffe000, 0xfffffffc, 0xffffffe0, 0xffffffff };
	for (unsigned i = 0; i < nitems(place); i++) {
		static const int name[] = { MHI_BHI_OFFSET, MHI_BHIE_OFFSET, MHI_CHDBOFF, MHI_ERDBOFF };
		for (unsigned k = 0; k < nitems(name); k++) {
			struct qwx_softc *sc = &psc->sc_sc;
			whole();
			for (unsigned w = 0; w < nitems(regs); w++) regs[w] = 0x5a5a5a5a;
			uint32_t *r = regs + ROOM; ctrl = &r[MHI_CTRL / 4];
			r[MHI_BHI_OFFSET / 4] = r[MHI_BHIE_OFFSET / 4] = r[MHI_CHDBOFF / 4] = r[MHI_ERDBOFF / 4] = 0x1000;
			r[MHI_STATUS / 4] = r[MHI_CTRL / 4] = 0;
			r[name[k] / 4] = place[i];
			uint32_t before[4]; memcpy(before, r, sizeof before);	/* offset + something, round the end: the first registers */
			psc->bhi_off = 0;
			if (name[k] == MHI_BHI_OFFSET) {
				qwx_mhi_reset_device(sc, 1);
				T(psc->bhi_off == QWX_MHI_NOWHERE, "BHI place 0x%x is believed", place[i]);
				r[(0x1000 + MHI_BHI_EXECENV) / 4] = 0; qwx_mhi_start(psc);
				T(psc->bhi_off == QWX_MHI_NOWHERE, "BHI place 0x%x is believed at the start", place[i]);
				psc->bhi_off = 0; qwx_pci_intr(psc);
				T(psc->bhi_off == QWX_MHI_NOWHERE, "BHI place 0x%x is believed by a message", place[i]);
			} else if (name[k] == MHI_BHIE_OFFSET) {
				qwx_mhi_start(psc);
				T(psc->bhie_off == QWX_MHI_NOWHERE, "BHIE place 0x%x is believed", place[i]);
			} else {
				qwx_mhi_init_mmio(psc);
				static uint32_t was[nitems(regs)]; memcpy(was, regs, sizeof was);
				if (name[k] == MHI_CHDBOFF) qwx_mhi_ring_doorbell(sc, psc->wake_db, 1);
				if (name[k] == MHI_CHDBOFF) for (unsigned x = 0; x < nitems(psc->xfer_rings); x++) qwx_mhi_ring_doorbell(sc, psc->xfer_rings[x].db_addr, ~0ull);
				else for (unsigned x = 0; x < nitems(psc->event_rings); x++) qwx_mhi_ring_doorbell(sc, psc->event_rings[x].db_addr, ~0ull);
				T(!memcmp(was, regs, sizeof was), "doorbells at 0x%x of register 0x%x are rung", place[i], name[k]);
			}
			int touched = 0;
			for (unsigned w = 0; w < nitems(regs); w++) touched += (w < ROOM || w >= ROOM + BAR / 4) && regs[w] != 0x5a5a5a5a;
			T(!touched && !memcmp(before, r, sizeof before), "place 0x%x of register 0x%x: %d words written outside, or the first ones",
			    place[i], name[k], touched);
		}
	}
	/* and one that can be, up to the very end */
	whole(); regs[ROOM + MHI_CHDBOFF / 4] = regs[ROOM + MHI_ERDBOFF / 4] = BAR - QWX_MHI_GROUP;
	qwx_mhi_init_mmio(psc); qwx_mhi_ring_doorbell(&psc->sc_sc, psc->wake_db, 0x1122334455667788ull);
	T(regs[ROOM + BAR / 4 - 1] == 0x11223344 && regs[ROOM + BAR / 4 - 2] == 0x55667788, "the last doorbell is not rung");
	printf("test_mhi_qwx: %d checks, %d bad\n", checks, bad);
	return bad != 0;
}
