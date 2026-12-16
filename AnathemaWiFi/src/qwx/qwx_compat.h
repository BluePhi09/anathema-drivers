/*
 * qwx_compat.h: the OpenBSD kernel interfaces that qwx(4) uses, on top of a few functions of our own (qwx_os_*,
 * in QwxBackend.cpp), so that qwx.c and if_qwx_pci.c stay close to OpenBSD's text.
 *
 *  - Exclusion: OpenBSD runs this driver at splnet with sleeping tsleep_nsec(). Here one mutex per card takes that
 *    place: whoever calls into the driver holds it (the backend's control thread, the interrupt path, tx), tsleep_nsec()
 *    gives it up while it sleeps, and splnet()/splx() are nothing.
 *  - mbufs are our own one-piece buffers in DMA memory below 4 GiB, not xnu's: the interface to the front end has
 *    flat Ethernet frames, so no chain ever reaches the driver.
 *  - a DMA map holds the bus address of one such buffer; caches are coherent on x86, so the syncs are only barriers.
 *  - the part of net80211 the chip code reads (the channel list, the BSS node, keys) is a cut-down ieee80211com, node
 *    and key structure. The station logic itself is in QwxBackend.cpp.
 *
 * The net80211 names, values and the small conversion functions follow OpenBSD sys/net80211 ieee80211_var.h,
 * ieee80211_node.h, ieee80211_crypto.h (src 60b29d91):
 * Copyright (c) 2001 Atsushi Onoe
 * Copyright (c) 2002, 2003 Sam Leffler, Errno Consulting
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * and (the key structure and the ciphers, from ieee80211_crypto.h)
 * Copyright (c) 2007,2008 Damien Bergamini <damien.bergamini@free.fr>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#ifndef QWX_COMPAT_H
#define QWX_COMPAT_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <sys/types.h>
#include <sys/errno.h>
#include <sys/queue.h>
#include <libkern/libkern.h>

struct qwx_softc;
struct mbuf;

/* ---- the services under the driver (QwxBackend.cpp). CTX is qwx_softc's sc_os ---- */
void	qwx_os_printf(const char *, ...) __attribute__((format(printf, 1, 2)));
void	*qwx_os_malloc(size_t, int zero);
void	qwx_os_free(void *, size_t);
int	qwx_os_tsleep(void *ctx, void *chan, const char *wmesg, uint64_t nsecs); /* 0 or EWOULDBLOCK; drops the lock */
void	qwx_os_wakeup(void *chan);
void	qwx_os_delay(uint32_t usecs);
uint32_t qwx_os_random(void);
/* contiguous, below 4 GiB, aligned, zeroed; *HANDLE for the free */
void	*qwx_os_dma_alloc(size_t size, size_t align, uint64_t *paddr, void **handle);
void	qwx_os_dma_free(void *handle);
uint32_t qwx_os_pci_read(void *ctx, uint32_t off);
void	qwx_os_pci_write(void *ctx, uint32_t off, uint32_t val);
/* the embedded firmware image NAME ("WCN6855/hw2.1" + "/" + "amss"), 0 or ENOENT */
int	qwx_os_firmware(const char *name, const uint8_t **data, size_t *len);
/* the Nth SMBIOS structure of TYPE, with the first string after it, zeros behind. 0, or ENOENT */
int	qwx_os_smbios(uint8_t type, int nth, uint8_t *buf, size_t len);
uint64_t qwx_os_uptime_ns(void);
void	qwx_os_timer_kick(void *ctx, uint64_t msecs);	/* qwx_card_timeouts() is wanted in MSECS */
void	qwx_os_bug(const char *, ...) __attribute__((format(printf, 1, 2)));

#define printf		qwx_os_printf

/* ---- types and small macros ---- */
typedef uint64_t	bus_addr_t;
typedef uint64_t	bus_size_t;
typedef void		*bus_dma_tag_t;
typedef uint32_t	pcireg_t;

#undef __packed
#define __packed	__attribute__((__packed__))
#undef __aligned
#define __aligned(x)	__attribute__((__aligned__(x)))
#define nitems(a)	(sizeof((a)) / sizeof((a)[0]))
#ifndef roundup
#define roundup(x, y)	((((x) + ((y) - 1)) / (y)) * (y))
#endif
#ifndef howmany
#define howmany(x, y)	(((x) + ((y) - 1)) / (y))
#endif
#define powerof2(x)	((((x) - 1) & (x)) == 0)
#undef NBBY
#define NBBY		8
#undef setbit
#undef clrbit
#undef isset
#undef isclr
#define setbit(a, i)	((a)[(i) / NBBY] |= 1 << ((i) % NBBY))
#define clrbit(a, i)	((a)[(i) / NBBY] &= ~(1 << ((i) % NBBY)))
#define isset(a, i)	((a)[(i) / NBBY] & (1 << ((i) % NBBY)))
#define isclr(a, i)	(((a)[(i) / NBBY] & (1 << ((i) % NBBY))) == 0)
#undef ffs
#undef fls
#define ffs(x)		__builtin_ffs(x)
static inline int qwx_fls(uint32_t x) { return x ? 32 - __builtin_clz(x) : 0; }
#define fls(x)		qwx_fls(x)
#ifndef MIN
#define MIN(a, b)	(((a) < (b)) ? (a) : (b))
#define MAX(a, b)	(((a) > (b)) ? (a) : (b))
#endif
#define SEC_TO_NSEC(s)	((uint64_t)(s) * 1000000000ULL)
#define MSEC_TO_NSEC(s)	((uint64_t)(s) * 1000000ULL)
#undef KASSERT
#define KASSERT(e)	do { if (!(e)) printf("qwx: assertion \"%s\" failed, line %d\n", #e, __LINE__); } while (0)
#ifndef ESHUTDOWN
#define ESHUTDOWN	58
#endif

/* x86: the device's byte order is ours */
#undef htole16
#undef htole32
#undef htole64
#undef le16toh
#undef le32toh
#undef le64toh
#define htole16(x)	((uint16_t)(x))
#define htole32(x)	((uint32_t)(x))
#define htole64(x)	((uint64_t)(x))
#define le16toh(x)	((uint16_t)(x))
#define le32toh(x)	((uint32_t)(x))
#define le64toh(x)	((uint64_t)(x))
#define letoh16(x)	((uint16_t)(x))
#define letoh32(x)	((uint32_t)(x))
#define letoh64(x)	((uint64_t)(x))

#define M_DEVBUF	0
#define M_WAITOK	0
#define M_NOWAIT	0
#define M_ZERO		8
#define M_CANFAIL	0
#define malloc(sz, t, fl)		qwx_os_malloc((sz), 1)
#define mallocarray(n, sz, t, fl)	qwx_os_malloc((size_t)(n) * (sz), 1)
#define free(p, t, sz)			qwx_os_free((void *)(p), (sz))

#define splnet()	0
#define splx(s)		((void)(s))
#define DELAY(us)	qwx_os_delay(us)
#define delay(us)	qwx_os_delay(us)
/* every function that sleeps has the softc in "sc" */
#define tsleep_nsec(chan, pri, msg, ns)	qwx_os_tsleep(sc->sc_os, (void *)(chan), (msg), (ns))
#undef wakeup
#define wakeup(chan)	qwx_os_wakeup((void *)(chan))
#define arc4random_uniform(n)	(qwx_os_random() % (n))
#define arc4random_buf(p, n)	do { for (size_t _i = 0; _i < (n); _i++) ((uint8_t *)(p))[_i] = (uint8_t)qwx_os_random(); } while (0)

struct device { char dv_xname[16]; };

/* ---- timeouts: the backend's control thread runs them with the lock held ---- */
struct timeout {
	void	(*to_func)(void *);
	void	*to_arg;
	uint64_t to_due;		/* ms since boot, 0: not pending */
	struct timeout *to_next;	/* list of all the card's timeouts */
	int	to_listed;
	struct qwx_softc *to_sc;
};
void	qwx_timeout_set(struct qwx_softc *, struct timeout *, void (*)(void *), void *);
void	qwx_timeout_add_msec(struct timeout *, uint64_t);
#define timeout_set(to, fn, arg)	qwx_timeout_set(sc, (to), (fn), (arg))
#define timeout_set_proc(to, fn, arg)	qwx_timeout_set(sc, (to), (fn), (arg))
#define timeout_add_msec(to, ms)	qwx_timeout_add_msec((to), (ms))
#define timeout_del(to)			((to)->to_due = 0)
#define timeout_pending(to)		((to)->to_due != 0)

/* ---- mbufs: one piece, DMA memory ---- */
struct mbuf {
	struct mbuf	*m_nextpkt;
	uint8_t		*m_data;
	int		m_len;
	int		m_flags;
	struct { int len; void *ph_cookie; } m_pkthdr;
	uint8_t		*m_buf;
	uint32_t	m_size;
	int		m_class;
	uint64_t	m_paddr;	/* of m_buf */
	void		*m_handle;
	uint64_t	m_aux[2];	/* the backend's notes on a received frame */
};
#undef M_EXT
#undef M_DONTWAIT
#undef mtod
#undef MCLGETL
#undef MCLGET
#undef MCLBYTES
#define M_EXT		1
#define M_DONTWAIT	0
#define MT_DATA		1
#define MT_HEADER	1
#define MCLBYTES	2048
#define mtod(m, t)	((t)((m)->m_data))
#define m_gethdr(how, type)	qwx_m_gethdr()
#define MCLGETL(m, how, size)	qwx_m_clget((m), (size))
#define MCLGET(m, how)		qwx_m_clget((m), MCLBYTES)
#define m_freem(m)		qwx_m_freem(m)
#define m_free(m)		qwx_m_freem(m)
#define m_makespace(m, loc, n, off)	qwx_m_makespace((m), (loc), (n), (off))
#define m_copyback(m, off, len, src, how)	qwx_m_copyback((m), (off), (len), (src))
#define m_copydata(m, off, len, dst)	memcpy((dst), mtod(m, uint8_t *) + (off), (len))
#define m_adj(m, n)		qwx_m_adj((m), (n))
#define m_pullup(m, n)		(m)
#define m_defrag(m, how)	(1)
struct mbuf	*qwx_m_gethdr(void);
void		qwx_m_clget(struct mbuf *, uint32_t);
void		qwx_m_freem(struct mbuf *);
struct mbuf	*qwx_m_makespace(struct mbuf *, int, int, int *);
int		qwx_m_copyback(struct mbuf *, int, int, const void *);
struct mbuf_list { struct mbuf *ml_head, *ml_tail; };
#define MBUF_LIST_INITIALIZER()	{ NULL, NULL }
static inline void ml_enqueue(struct mbuf_list *ml, struct mbuf *m)
{
	m->m_nextpkt = NULL;
	if (ml->ml_tail)
		ml->ml_tail->m_nextpkt = m;
	else
		ml->ml_head = m;
	ml->ml_tail = m;
}
static inline struct mbuf *ml_dequeue(struct mbuf_list *ml)
{
	struct mbuf *m = ml->ml_head;
	if (m) {
		ml->ml_head = m->m_nextpkt;
		if (!ml->ml_head)
			ml->ml_tail = NULL;
		m->m_nextpkt = NULL;
	}
	return m;
}
static inline void ml_purge(struct mbuf_list *ml)
{
	struct mbuf *m;
	while ((m = ml_dequeue(ml)))
		qwx_m_freem(m);
}
static inline void qwx_m_adj(struct mbuf *m, int n)
{
	if (n >= 0) {
		if (n > m->m_len)
			n = m->m_len;
		m->m_data += n;
		m->m_len -= n;
	} else {
		m->m_len = -n > m->m_len ? 0 : m->m_len + n;
	}
	m->m_pkthdr.len = m->m_len;
}

/* ---- DMA maps ---- */
struct qwx_dmamap {
	struct { bus_addr_t ds_addr; bus_size_t ds_len; } dm_segs[1];
	int		dm_nsegs;
	bus_size_t	dm_mapsize;
};
typedef struct qwx_dmamap *bus_dmamap_t;
#define BUS_DMA_WAITOK		0
#define BUS_DMA_NOWAIT		0
#define BUS_DMA_ALLOCNOW	0
#define BUS_DMA_COHERENT	0
#define BUS_DMA_ZERO		0
#define BUS_DMA_READ		0
#define BUS_DMA_WRITE		0
#define BUS_DMASYNC_PREREAD	0
#define BUS_DMASYNC_PREWRITE	0
#define BUS_DMASYNC_POSTREAD	0
#define BUS_DMASYNC_POSTWRITE	0
static inline int bus_dmamap_create(bus_dma_tag_t t, bus_size_t size, int n, bus_size_t max, bus_size_t bound, int fl,
    bus_dmamap_t *mp)
{
	(void)t; (void)size; (void)n; (void)max; (void)bound; (void)fl;
	*mp = (bus_dmamap_t)qwx_os_malloc(sizeof(**mp), 1);
	return *mp ? 0 : ENOMEM;
}
#define bus_dmamap_destroy(t, m)	qwx_os_free((m), sizeof(*(m)))
#define bus_dmamap_sync(t, m, o, l, op)	__asm__ volatile("mfence" ::: "memory")
#define bus_dmamap_unload(t, m)		((m)->dm_nsegs = 0, (m)->dm_mapsize = 0)
static inline int bus_dmamap_load_mbuf(bus_dma_tag_t t, bus_dmamap_t map, struct mbuf *m, int fl)
{
	(void)t; (void)fl;
	map->dm_segs[0].ds_addr = m->m_paddr + (uint64_t)(m->m_data - m->m_buf);
	map->dm_segs[0].ds_len = map->dm_mapsize = (bus_size_t)m->m_pkthdr.len;
	map->dm_nsegs = 1;
	return 0;
}

/* ---- net80211 ---- */
#define _KERNEL 1
#include "ieee80211.h"

#define IEEE80211_CHAN_MAX	255
struct ieee80211_channel {
	uint16_t	ic_freq;
	uint16_t	ic_flags;
	uint32_t	ic_xflags;
	/* (not OpenBSD's) from the radio rule: most power (dBm), antenna gain (dBi), the reason for CHAN_PASSIVE */
	uint8_t		ic_power, ic_antgain, ic_radar, ic_noir;
};
#define IEEE80211_CHAN_CCK	0x0020
#define IEEE80211_CHAN_OFDM	0x0040
#define IEEE80211_CHAN_2GHZ	0x0080
#define IEEE80211_CHAN_5GHZ	0x0100
#define IEEE80211_CHAN_PASSIVE	0x0200
#define IEEE80211_CHAN_DYN	0x0400
#define IEEE80211_CHAN_HT	0x2000
#define IEEE80211_CHAN_VHT	0x4000
#define IEEE80211_CHAN_40MHZ	0x8000
#define IEEE80211_IS_CHAN_CCK(c) (((c)->ic_flags & IEEE80211_CHAN_CCK) != 0)
#define IEEE80211_CHAN_40MHZ_ALLOWED(c) (((c)->ic_flags & IEEE80211_CHAN_40MHZ) != 0)
#define IEEE80211_CHAN_A	(IEEE80211_CHAN_5GHZ | IEEE80211_CHAN_OFDM)
#define IEEE80211_CHAN_B	(IEEE80211_CHAN_2GHZ | IEEE80211_CHAN_CCK)
#define IEEE80211_CHAN_G	(IEEE80211_CHAN_2GHZ | IEEE80211_CHAN_DYN)
#define IEEE80211_IS_CHAN_2GHZ(c) (((c)->ic_flags & IEEE80211_CHAN_2GHZ) != 0)
#define IEEE80211_IS_CHAN_5GHZ(c) (((c)->ic_flags & IEEE80211_CHAN_5GHZ) != 0)
#define IEEE80211_IS_CHAN_A(c)	(((c)->ic_flags & IEEE80211_CHAN_A) == IEEE80211_CHAN_A)
#define IEEE80211_IS_CHAN_B(c)	(((c)->ic_flags & IEEE80211_CHAN_B) == IEEE80211_CHAN_B)
#define IEEE80211_IS_CHAN_G(c)	(((c)->ic_flags & IEEE80211_CHAN_G) == IEEE80211_CHAN_G)

enum ieee80211_phymode {
	IEEE80211_MODE_AUTO	= 0,
	IEEE80211_MODE_11A	= 1,
	IEEE80211_MODE_11B	= 2,
	IEEE80211_MODE_11G	= 3,
	IEEE80211_MODE_11N	= 4,
	IEEE80211_MODE_11AC	= 5,
};
enum ieee80211_opmode { IEEE80211_M_STA = 1, IEEE80211_M_MONITOR = 8 };
enum ieee80211_state {
	IEEE80211_S_INIT = 0, IEEE80211_S_SCAN = 1, IEEE80211_S_AUTH = 2, IEEE80211_S_ASSOC = 3, IEEE80211_S_RUN = 4
};
enum ieee80211_protmode { IEEE80211_PROT_NONE = 0, IEEE80211_PROT_CTSONLY = 1, IEEE80211_PROT_RTSCTS = 2 };
enum ieee80211_cipher {
	IEEE80211_CIPHER_NONE		= 0x00000000,
	IEEE80211_CIPHER_USEGROUP	= 0x00000001,
	IEEE80211_CIPHER_WEP40		= 0x00000002,
	IEEE80211_CIPHER_TKIP		= 0x00000004,
	IEEE80211_CIPHER_CCMP		= 0x00000008,
	IEEE80211_CIPHER_WEP104		= 0x00000010,
	IEEE80211_CIPHER_BIP		= 0x00000020
};
#define IEEE80211_PROTO_RSN	(1 << 0)
#define IEEE80211_PROTO_WPA	(1 << 1)
struct ieee80211_key {
	uint8_t		k_id;
	enum ieee80211_cipher k_cipher;
	u_int		k_flags;
#define IEEE80211_KEY_GROUP	0x00000001
#define IEEE80211_KEY_TX	0x00000002
#define IEEE80211_KEY_IGTK	0x00000004
#define IEEE80211_KEY_SWCRYPTO	0x00000080
	u_int		k_len;
	uint64_t	k_rsc[IEEE80211_NUM_TID];
	uint64_t	k_mgmt_rsc;
	uint64_t	k_tsc;
	uint8_t		k_key[32];
	void		*k_priv;
};
struct ieee80211_rateset {
	uint8_t		rs_nrates;
	uint8_t		rs_rates[IEEE80211_RATE_MAXSIZE];
};
struct ieee80211_rxinfo {
	uint32_t	rxi_flags;
	uint32_t	rxi_tstamp;
	int		rxi_rssi;
	uint8_t		rxi_chan;
};
#define IEEE80211_RXI_HWDEC		0x00000001
#define IEEE80211_RXI_AMPDU_DONE	0x00000002
#define IEEE80211_RXI_SAME_SEQ		0x00000008
#define IEEE80211_RXI_HWDEC_SAME_PN	0x00000004

struct ieee80211_node {
	uint8_t		ni_macaddr[IEEE80211_ADDR_LEN];
	uint8_t		ni_bssid[IEEE80211_ADDR_LEN];
	struct ieee80211_channel *ni_chan;
	struct ieee80211_rateset ni_rates;
	int		ni_txrate;
	int8_t		ni_rssi;
	uint16_t	ni_intval;
	uint16_t	ni_capinfo;
	uint16_t	ni_associd;
	uint32_t	ni_flags;
#define IEEE80211_NODE_QOS		0x0002
#define IEEE80211_NODE_ERP		0x0004
#define IEEE80211_NODE_HT		0x0400
#define IEEE80211_NODE_HTCAP		0x0800
#define IEEE80211_NODE_VHT		0x10000
#define IEEE80211_NODE_VHTCAP		0x20000
#define IEEE80211_NODE_MFP		0x0080
#define IEEE80211_NODE_TXRXPROT		0x0200
	u_int		ni_rsnprotos;
	uint16_t	ni_htcaps;
	uint8_t		ni_rxmcs[howmany(80, NBBY)];
	uint8_t		ni_txmcs[howmany(80, NBBY)];
	uint8_t		ni_ampdu_param;
	uint8_t		ni_htop0;
	int		ni_port_valid;
	struct ieee80211_key ni_pairwise_key;
};

struct ifnet { void *if_softc; uint64_t if_ierrors, if_oerrors; uint32_t if_flags; int if_timer; };
#define IFF_UP		0x1
#define IFF_RUNNING	0x40

struct ieee80211com {
	struct ifnet	ic_if;
	enum ieee80211_opmode ic_opmode;
	enum ieee80211_state ic_state;
	enum ieee80211_phymode ic_curmode;
	uint8_t		ic_myaddr[IEEE80211_ADDR_LEN];
	struct ieee80211_channel ic_channels[IEEE80211_CHAN_MAX + 1];
	struct ieee80211_node *ic_bss;
	uint32_t	ic_flags;
#define IEEE80211_F_WEPON	0x00000100
#define IEEE80211_F_RSNON	0x00200000
#define IEEE80211_F_SHPREAMBLE	0x00040000
#define IEEE80211_F_SHSLOT	0x00020000
#define IEEE80211_F_USEPROT	0x00100000
	uint32_t	ic_xflags;
	uint16_t	ic_rtsthreshold;
	int		ic_def_txkey;
	uint8_t		ic_dtim_period, ic_lintval;
	uint8_t		ic_sup_mcs[howmany(80, NBBY)];
	uint8_t		ic_des_esslen;
	uint8_t		ic_des_essid[IEEE80211_NWID_LEN];
	struct { uint64_t is_ccmp_dec_errs, is_rx_locmicfail, is_rx_wepfail, is_rx_decryptcrc, is_rx_decap; } ic_stats;
	void		*ic_softc;
};

static inline u_int ieee80211_ieee2mhz(u_int chan, u_int flags)
{
	if (flags & IEEE80211_CHAN_2GHZ) {
		if (chan == 14)
			return 2484;
		return chan < 14 ? 2407 + chan * 5 : 2512 + ((chan - 15) * 20);
	}
	return 5000 + chan * 5;
}
static inline u_int ieee80211_mhz2ieee(u_int freq, u_int flags)
{
	if (flags & IEEE80211_CHAN_2GHZ) {
		if (freq == 2484)
			return 14;
		return freq < 2484 ? (freq - 2407) / 5 : 15 + ((freq - 2512) / 20);
	}
	return (freq - 5000) / 5;
}
static inline u_int ieee80211_chan2ieee(struct ieee80211com *ic, const struct ieee80211_channel *c)
{
	return (u_int)(c - ic->ic_channels);
}
static inline enum ieee80211_phymode ieee80211_chan2mode(struct ieee80211com *ic, const struct ieee80211_channel *c)
{
	(void)ic;
	return IEEE80211_IS_CHAN_5GHZ(c) ? IEEE80211_MODE_11A :
	    c->ic_flags & (IEEE80211_CHAN_OFDM | IEEE80211_CHAN_DYN) ? IEEE80211_MODE_11G : IEEE80211_MODE_11B;
}

#define IEEE80211_ADDR_EQ(a, b)		(memcmp((a), (b), IEEE80211_ADDR_LEN) == 0)
#define IEEE80211_ADDR_COPY(d, s)	memcpy((d), (s), IEEE80211_ADDR_LEN)
static const uint8_t etheranyaddr[IEEE80211_ADDR_LEN] __attribute__((unused)) = { 0 };
static const uint8_t etherbroadcastaddr[IEEE80211_ADDR_LEN] __attribute__((unused)) =
    { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
#define ieee80211_node_supports_ht(ni)	((ni)->ni_rxmcs[0] != 0)
#define ieee80211_node_supports_ht_chan40(ni) (ieee80211_node_supports_ht(ni) && \
	((ni)->ni_htcaps & IEEE80211_HTCAP_CBW20_40))
#define ieee80211_node_supports_ht_sgi20(ni) (ieee80211_node_supports_ht(ni) && \
	((ni)->ni_htcaps & IEEE80211_HTCAP_SGI20))
#define ieee80211_node_supports_ht_sgi40(ni) (ieee80211_node_supports_ht(ni) && \
	((ni)->ni_htcaps & IEEE80211_HTCAP_SGI40))
/* (500 kb/s units) the lowest rate the AP calls basic; with none, the lowest every network of the band has */
static inline int ieee80211_min_basic_rate(struct ieee80211com *ic)
{
	const struct ieee80211_rateset *rs = &ic->ic_bss->ni_rates;
	int i, rate, min = 0;

	for (i = 0; i < rs->rs_nrates; i++) {
		rate = rs->rs_rates[i] & IEEE80211_RATE_VAL;
		if ((rs->rs_rates[i] & IEEE80211_RATE_BASIC) && (min == 0 || rate < min))
			min = rate;
	}
	if (min)
		return min;
	return IEEE80211_IS_CHAN_5GHZ(ic->ic_bss->ni_chan) ? 12 : 2;
}
static inline u_int ieee80211_get_hdrlen(const struct ieee80211_frame *wh)
{
	u_int size = sizeof(*wh);
	if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_CTL)
		return sizeof(struct ieee80211_frame_min);
	if (ieee80211_has_addr4(wh))
		size += IEEE80211_ADDR_LEN;
	if (ieee80211_has_qos(wh))
		size += sizeof(uint16_t);
	if (ieee80211_has_htc(wh))
		size += sizeof(uint32_t);
	return size;
}

#define ether_sprintf(a)	qwx_ether_sprintf(a)
const char *qwx_ether_sprintf(const uint8_t *);

#endif /* QWX_COMPAT_H */
