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
#define T(c, ...) do { checks++; if (!(c)) { bad++; printf("FAIL mhi: " __VA_ARGS__); puts(""); } } while (0)

enum { N = 16, EL = sizeof(struct qwx_mhi_ring_element) };
static struct qwx_pci_softc *psc;
static struct qwx_mhi_event_ctxt ctx;
static struct qwx_mhi_chan_ctxt chan[2];
static struct qwx_dmamap maps[8];
static struct qwx_dmamem dm[8];
static struct qwx_mhi_ring_element ev[N], el[2][N];
static struct mbuf mb[2][N];
static uint32_t regs[1024];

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
	psc->sc_regs = (void *)regs;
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
	printf("test_mhi_qwx: %d checks, %d bad\n", checks, bad);
	return bad != 0;
}
