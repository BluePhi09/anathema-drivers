/*
 * rtw89_lnx.c: the part of rtw89_os.h that is more than a macro and needs no real system: bitmaps, sorting, packet
 * buffers, completions, work queues, NAPI, device memory, PCI capabilities. The kext and the host tests build this file.
 * Everything runs with the card lock held (rtw89_os.h, top), so nothing here locks.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#if defined(__has_feature)
#if __has_feature(memory_sanitizer)
#include <sanitizer/msan_interface.h>
#endif
#endif
#include "rtw89_80211.h"
#include "rtw89_sta.h"

/* ---- bitmaps, bytes, sorting ---- */
static unsigned long next_bit(const unsigned long *p, unsigned long n, unsigned long from, unsigned long flip)
{
	while (from < n) {
		unsigned long w = (p[from / 64] ^ flip) >> (from % 64);
		if (w) {
			from += __ffs(w);
			return from < n ? from : n;
		}
		from = (from | 63) + 1;
	}
	return n;
}

unsigned long find_next_bit(const unsigned long *p, unsigned long n, unsigned long from) { return next_bit(p, n, from, 0); }
unsigned long find_next_zero_bit(const unsigned long *p, unsigned long n, unsigned long from) { return next_bit(p, n, from, ~0UL); }

void bitmap_fill(unsigned long *p, unsigned int n)
{
	memset(p, 0, BITS_TO_LONGS(n) * 8);
	for (unsigned int i = 0; i < n; i++)
		p[i / 64] |= 1UL << (i % 64);
}

void bitmap_or(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int n)
{
	for (unsigned int i = 0; i < BITS_TO_LONGS(n); i++)
		d[i] = a[i] | b[i];
}

unsigned int bitmap_weight(const unsigned long *p, unsigned int n)
{
	unsigned int c = 0;
	for (unsigned long i = find_next_bit(p, n, 0); i < n; i = find_next_bit(p, n, i + 1))
		c++;
	return c;
}

void *memchr_inv(const void *p, int c, size_t n)
{
	const u8 *b = p;
	for (size_t i = 0; i < n; i++)
		if (b[i] != (u8)c)
			return (void *)(uintptr_t)(b + i);
	return NULL;
}

static void swap_bytes(u8 *a, u8 *b, size_t n)
{
	while (n--) {
		u8 t = *a;
		*a++ = *b;
		*b++ = t;
	}
}

/* heap sort: no recursion, no memory */
void sort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *), void (*swp)(void *, void *, int))
{
	u8 *b = base;
	size_t start = n / 2, end = n;
	if (n < 2)
		return;
	while (end > 1) {
		size_t root, child;
		if (start) {
			start--;
		} else {
			end--;
			if (swp)
				swp(b, b + end * size, (int)size);
			else
				swap_bytes(b, b + end * size, size);
		}
		for (root = start; (child = 2 * root + 1) < end; root = child) {
			if (child + 1 < end && cmp(b + child * size, b + (child + 1) * size) < 0)
				child++;
			if (cmp(b + root * size, b + child * size) >= 0)
				break;
			if (swp)
				swp(b + root * size, b + child * size, (int)size);
			else
				swap_bytes(b + root * size, b + child * size, size);
		}
	}
}

int scnprintf(char *b, size_t n, const char *f, ...)
{
	va_list ap;
	int r;
	if (!n)
		return 0;
	va_start(ap, f);
	r = vsnprintf(b, n, f, ap);
	va_end(ap);
	return r < 0 ? 0 : (size_t)r >= n ? (int)n - 1 : r;
}

void get_random_mask_addr(u8 *buf, const u8 *addr, const u8 *mask)
{
	for (int i = 0; i < 6; i++)
		buf[i] = (u8)((addr[i] & mask[i]) | (rtw_os_random() & ~mask[i]));
}

/* ---- memory: the size is kept in front, because the system wants it back ---- */
struct mem { size_t n; u64 magic; };
#define MEM_MAGIC 0x72747738396d656dULL
_Static_assert(sizeof(struct mem) == 16, "keeps 16-byte alignment");

void *rtw_kzalloc(size_t n)
{
	struct mem *m;
	if (n > 1ULL << 30)
		return NULL;
	m = rtw_os_alloc(n + sizeof *m);
	if (!m)
		return NULL;
	memset(m, 0, n + sizeof *m);
	m->n = n;
	m->magic = MEM_MAGIC;
	return m + 1;
}

void kfree(const void *p)
{
	struct mem *m;
	if (!p)
		return;
	m = (struct mem *)(uintptr_t)p - 1;
	if (m->magic != MEM_MAGIC) {
		rtw_os_log(RTW_LOG_NAME ": freeing %p, which isn't allocated\n", p);	/* leak it: better than a damaged heap */
		return;
	}
	m->magic = 0;
	rtw_os_free(m, m->n + sizeof *m);
}

void *kmemdup(const void *p, size_t n, gfp_t g)
{
	void *d = rtw_kzalloc(n);
	(void)g;
	if (d)
		memcpy(d, p, n);
	return d;
}

struct devm { struct list_head l; };
static LIST_HEAD(devm_list);
_Static_assert(sizeof(struct devm) == 16, "keeps 16-byte alignment");

void *rtw_devm(struct device *d, const void *copy, size_t n)
{
	struct devm *m = rtw_kzalloc(sizeof *m + n);
	(void)d;
	if (!m)
		return NULL;
	list_add(&m->l, &devm_list);
	if (copy)
		memcpy(m + 1, copy, n);
	return m + 1;
}

void devm_kfree(struct device *d, const void *p)
{
	struct devm *m;
	(void)d;
	if (!p)
		return;
	m = (struct devm *)(uintptr_t)p - 1;
	list_del(&m->l);
	kfree(m);
}

void rtw_devm_free_all(void)
{
	while (!list_empty(&devm_list))
		devm_kfree(NULL, list_first_entry(&devm_list, struct devm, l) + 1);
}

/* ---- DMA memory and packet buffers ----
 * A buffer belongs to its sk_buff for good; free ones wait on a list per size. Buffers are cut from 64 KB blocks, so
 * that the system isn't asked for DMA memory while packets flow. blk[] is sorted by address, for dma_map_single(). */
struct blk { u8 *va; u64 bus; size_t n; void *handle; };
#define MAX_BLK 1024
static struct blk blk[MAX_BLK];
static unsigned nblk;
/* The rings of a driver that was given up (sleep, a crash, a failed start) wait here for the next one: on a system that has
 * run for long, 64 KB in one piece below 4 GB may not be had again. All of it goes back in rtw_skb_free_all(). */
static struct blk spare[256];
static unsigned nspare;
static const u32 cls_size[] = { 2048, 4096, 16384 };
static struct sk_buff *cls_free[ARRAY_SIZE(cls_size)];
#define CLS_OWN ARRAY_SIZE(cls_size)			/* a buffer with a block of its own */
static unsigned skb_out;				/* handed out and not yet back */

static struct blk *blk_find(const void *p)
{
	unsigned lo = 0, hi = nblk;
	while (lo < hi) {
		unsigned m = (lo + hi) / 2;
		if ((const u8 *)p < blk[m].va)
			hi = m;
		else if ((const u8 *)p >= blk[m].va + blk[m].n)
			lo = m + 1;
		else
			return &blk[m];
	}
	return NULL;
}

static u8 *blk_new(size_t n, u64 *bus)
{
	struct blk b = { .n = n };
	unsigned i;
	if (nblk == MAX_BLK)
		return NULL;
	for (i = 0; i < nspare && spare[i].n != n; i++)
		;
	if (i < nspare) {
		b = spare[i];
		spare[i] = spare[--nspare];
		memset(b.va, 0, n);
	} else if (!(b.va = rtw_os_dma_alloc(n, &b.bus, &b.handle))) {
		return NULL;
	}
	if (b.bus + n > 1ULL << 32) {
		/* a descriptor could hold 36 bits, but everything here was promised to lie below 4 GB */
		rtw_os_log(RTW_LOG_NAME ": DMA memory at %llx, out of reach\n", (unsigned long long)b.bus);
		rtw_os_dma_free(b.handle);
		return NULL;
	}
	for (i = nblk++; i && blk[i - 1].va > b.va; i--)
		blk[i] = blk[i - 1];
	blk[i] = b;
	*bus = b.bus;
	return b.va;
}

/* What the first start takes, asked for when the card is first seen: its firmware file may arrive minutes later, when the system
 * may have no such pieces left. The two rings, the 142 blocks of packets that a start fills, and a few for traffic. A piece that
 * can't be had is asked for again by the next call, or by the start itself */
unsigned rtw_lnx_reserve(void)
{
	static const struct { u32 n, count; } want[] = { { 26624, 1 }, { 4096, 1 }, { 65536, 142 + 8 } };
	unsigned missing = 0;
	for (unsigned w = 0; w < ARRAY_SIZE(want); w++) {
		unsigned have = 0;
		for (unsigned i = 0; i < nspare; i++)
			have += spare[i].n == want[w].n;
		for (unsigned i = 0; i < nblk; i++)
			have += blk[i].n == want[w].n;
		for (; have < want[w].count && nspare < ARRAY_SIZE(spare); have++) {
			struct blk b = { .n = want[w].n };
			if ((b.va = rtw_os_dma_alloc(b.n, &b.bus, &b.handle)) && b.bus + b.n <= 1ULL << 32) {
				spare[nspare++] = b;
				continue;
			}
			if (b.va)
				rtw_os_dma_free(b.handle);
			missing += want[w].count - have;
			break;					/* the next one would fail as well */
		}
	}
	return missing;
}

static void blk_free(const void *p, bool keep)
{
	struct blk *b = blk_find(p);
	if (!b || b->va != p) {
		rtw_os_log(RTW_LOG_NAME ": %p isn't DMA memory\n", p);
		return;
	}
	if (keep && nspare < ARRAY_SIZE(spare))
		spare[nspare++] = *b;
	else
		rtw_os_dma_free(b->handle);
	for (nblk--; b < blk + nblk; b++)
		b[0] = b[1];
}

void *dma_alloc_coherent(struct device *d, size_t n, dma_addr_t *a, gfp_t g)
{
	(void)d; (void)g;
	return blk_new(n, a);
}

void dma_free_coherent(struct device *d, size_t n, void *p, dma_addr_t a)
{
	(void)d; (void)n; (void)a;
	if (p)
		blk_free(p, true);
}

dma_addr_t dma_map_single(struct device *d, void *p, size_t n, enum dma_data_direction dir)
{
	struct blk *b = blk_find(p);
	(void)d; (void)dir;
	if (!b || (size_t)(b->va + b->n - (u8 *)p) < n)
		return 0;				/* dma_mapping_error() */
	wmb();
	return b->bus + (u64)((u8 *)p - b->va);
}

static bool cls_grow(unsigned c)
{
	u64 bus;
	u8 *va = blk_new(65536, &bus);
	if (!va)
		return false;
	for (u32 o = 0; o < 65536; o += cls_size[c]) {
		struct sk_buff *s = rtw_kzalloc(sizeof *s);
		if (!s)
			return o != 0;
		s->head = va + o;
		s->end = s->head + cls_size[c];
		s->dma = bus + o;
		s->os = (void *)(uintptr_t)c;
		s->next = cls_free[c];
		cls_free[c] = s;
	}
	return true;
}

struct sk_buff *dev_alloc_skb(unsigned int n)
{
	unsigned c;
	size_t want = (size_t)n + NET_SKB_PAD;
	struct sk_buff *s;
	for (c = 0; c < CLS_OWN && cls_size[c] < want; c++)
		;
	if (c < CLS_OWN) {
		if (!cls_free[c] && !cls_grow(c))
			return NULL;
		s = cls_free[c];
		cls_free[c] = s->next;
		s->next = NULL;
		s->len = 0;
		s->priority = 0;
		s->protocol = 0;
		s->network = s->transport = 0;
		memset(s->cb, 0, sizeof s->cb);
	} else {
		if (want > 1 << 20 || !(s = rtw_kzalloc(sizeof *s)))
			return NULL;
		want = ALIGN(want, 4096);
		s->head = blk_new(want, &s->dma);
		if (!s->head) {
			kfree(s);
			return NULL;
		}
		s->end = s->head + want;
		s->os = (void *)(uintptr_t)c;
	}
	s->data = s->head + NET_SKB_PAD;
#if defined(__has_feature)
#if __has_feature(memory_sanitizer)
	__msan_allocated_memory(s->head, (size_t)(s->end - s->head));	/* host tests: what an older packet left in it isn't written by this one */
#endif
#endif
	skb_out++;
	return s;
}

void kfree_skb(struct sk_buff *s)
{
	uintptr_t c;
	if (!s)
		return;
	c = (uintptr_t)s->os;
	if (!s->data) {
		rtw_os_log(RTW_LOG_NAME ": packet %p freed twice\n", (void *)s);
		return;
	}
	s->data = NULL;
	skb_out--;
	if (c < CLS_OWN) {
		s->next = cls_free[c];
		s->prev = NULL;
		cls_free[c] = s;
	} else {
		blk_free(s->head, false);
		kfree(s);
	}
}

unsigned rtw_skb_outstanding(void) { return skb_out; }

/* after the driver is gone: every free buffer and its block */
void rtw_skb_free_all(void)
{
	if (skb_out)
		rtw_os_log(RTW_LOG_NAME ": %u packets were never freed\n", skb_out);
	for (unsigned c = 0; c < CLS_OWN; c++)
		while (cls_free[c]) {
			struct sk_buff *s = cls_free[c];
			cls_free[c] = s->next;
			kfree(s);
		}
	if (!skb_out)
		while (nblk)
			blk_free(blk[nblk - 1].va, false);
	while (nspare)
		rtw_os_dma_free(spare[--nspare].handle);
}

void *skb_put(struct sk_buff *s, unsigned int n)
{
	u8 *p = skb_tail_pointer(s);
	if (n > skb_tailroom(s)) {
		/* the caller writes there whatever comes back; end in the log and a panic, not in another packet's memory */
		rtw_os_log(RTW_LOG_NAME ": %u bytes don't fit behind %u\n", n, s->len);
		__builtin_trap();
	}
	s->len += n;
	return p;
}

void *skb_push(struct sk_buff *s, unsigned int n)
{
	if (n > skb_headroom(s)) {
		rtw_os_log(RTW_LOG_NAME ": %u bytes don't fit in front\n", n);
		__builtin_trap();
	}
	s->data -= n;
	s->len += n;
	return s->data;
}

struct sk_buff *skb_copy(const struct sk_buff *s, gfp_t g)
{
	unsigned int room = skb_headroom(s);
	struct sk_buff *n = dev_alloc_skb(room + s->len);
	(void)g;
	if (!n)
		return NULL;
	skb_reserve(n, room);
	memcpy(skb_put(n, s->len), s->data, s->len);
	n->priority = s->priority;
	n->protocol = s->protocol;
	n->network = (u16)(s->network + NET_SKB_PAD);
	n->transport = (u16)(s->transport + NET_SKB_PAD);
	memcpy(n->cb, s->cb, sizeof n->cb);
	return n;
}

/* ---- completions: jiffies are milliseconds ---- */
void complete(struct completion *c)
{
	if (c->done < UINT_MAX / 2)
		c->done++;
	rtw_os_wake(c);
}

void complete_all(struct completion *c)
{
	c->done = UINT_MAX / 2;
	rtw_os_wake(c);
}

/* waits until COND, at most until END (0: for ever); false when the time is over */
#define WAIT(chan, cond, end) ({ \
	bool __ok; \
	while (!(__ok = (cond))) { \
		u64 __now = rtw_os_now_ns(); \
		if ((end) && __now >= (end)) \
			break; \
		(void)rtw_os_wait(chan, (end) && (end) - __now < NSEC_PER_SEC ? (end) - __now : NSEC_PER_SEC); } \
	__ok; })

#define STOOD_NS (NSEC_PER_SEC / 2)		/* so much too late is no ordinary delay */
unsigned long wait_for_completion_timeout(struct completion *c, unsigned long ms)
{
	u64 now = rtw_os_now_ns(), end = ms > 1UL << 40 ? 0 : now + ms * NSEC_PER_MSEC + 1;
	if (!WAIT(c, c->done, end)) {
		/* The PC stood still over the end of the wait (a paused VM, a long hold of all processors). The answer may be in the card with
		 * nobody to take it yet: once more, and only once */
		now = rtw_os_now_ns();
		if (now - end < STOOD_NS)
			return 0;
		end = now + ms * NSEC_PER_MSEC + 1;
		if (!WAIT(c, c->done, end))
			return 0;
	}
	if (c->done < UINT_MAX / 2)
		c->done--;
	now = rtw_os_now_ns();
	return !end ? ms : now >= end ? 1 : (unsigned long)((end - now) / NSEC_PER_MSEC) + 1;
}

/* ---- the wiphy mutex ---- */
struct wiphy *rtw_wiphy;
static void *wiphy_owner;
static char wiphy_chan;

void wiphy_lock(struct wiphy *w)
{
	(void)w;
	if (wiphy_owner == rtw_os_self()) {
		rtw_os_log(RTW_LOG_NAME ": wiphy lock taken twice\n");
		__builtin_trap();
	}
	(void)WAIT(&wiphy_chan, !wiphy_owner, 0ULL);
	wiphy_owner = rtw_os_self();
}

void wiphy_unlock(struct wiphy *w)
{
	(void)w;
	wiphy_owner = NULL;
	rtw_os_wake(&wiphy_chan);
}

bool rtw_wiphy_held(void) { return wiphy_owner == rtw_os_self(); }

/* ---- works: queue 0 the ordinary ones, queue 1 the wiphy's, which run with the wiphy mutex held ---- */
static struct workq { struct list_head l; struct work_struct *running; void *thread; } wq[2] = {
	{ LIST_HEAD_INIT(wq[0].l), NULL, NULL }, { LIST_HEAD_INIT(wq[1].l), NULL, NULL } };
static bool wq_stop = true;
static unsigned wq_threads;
static struct workqueue_struct the_wq;

void rtw_work_init(struct work_struct *w, work_func_t f, u8 wiphy)
{
	/* rtw89 initializes some works again for each new interface: one that waits must not lose its list */
	if (w->func == f && w->pending)
		rtw_work_cancel(w, false);
	w->func = f;
	w->wiphy = wiphy;
	w->pending = 0;
}

bool rtw_work_queue(struct work_struct *w, unsigned long ms, bool again)
{
	struct workq *q = &wq[w->wiphy];
	bool was = w->pending;
	if (was && !again)
		return false;
	if (!w->func) {
		rtw_os_log(RTW_LOG_NAME ": a work without a function\n");
		return false;
	}
	w->due = rtw_os_now_ns() + (u64)ms * NSEC_PER_MSEC;
	if (!was) {
		w->pending = 1;
		list_add_tail(&w->entry, &q->l);
	}
	rtw_os_wake(q);
	return !was;
}

static bool work_unlist(struct work_struct *w)
{
	if (!w->pending)
		return false;
	list_del(&w->entry);
	w->pending = 0;
	return true;
}

bool rtw_work_cancel(struct work_struct *w, bool sync)
{
	struct workq *q = &wq[w->wiphy];
	bool was = work_unlist(w);
	while (sync && q->running == w && q->thread != rtw_os_self()) {
		(void)WAIT(&q->running, q->running != w, 0ULL);
		work_unlist(w);				/* it may have queued itself again */
	}
	return was;
}

/* MEM is about to be freed: no work inside it may stay in a list, whoever queued it and whatever stop left out. One that runs ends first */
void rtw_works_forget(const void *mem, size_t size)
{
	struct work_struct *w, *next;
	for (int i = 0; i < 2; i++) {
		struct workq *q = &wq[i];
		list_for_each_entry_safe(w, next, &q->l, entry)
			if ((uintptr_t)w - (uintptr_t)mem < size)
				work_unlist(w);
		w = q->running;
		if (w && (uintptr_t)w - (uintptr_t)mem < size && q->thread != rtw_os_self()) {
			(void)WAIT(&q->running, q->running != w, 0ULL);
			i = -1;				/* it may have queued itself or others again */
		}
	}
}

void rtw_work_flush(struct work_struct *w)
{
	struct workq *q = &wq[w->wiphy];
	if (q->thread == rtw_os_self()) {		/* the only thread that could run it: do it here */
		if (work_unlist(w))
			w->func(w);
		return;
	}
	if (w->pending) {
		w->due = 0;
		rtw_os_wake(q);
	}
	(void)WAIT(&q->running, (!w->pending && q->running != w) || wq_stop, 0ULL);
}

void wiphy_delayed_work_flush(struct wiphy *w, struct wiphy_delayed_work *d)
{
	/* the caller holds the wiphy mutex, so the thread can't be running it */
	if (work_unlist(&d->work.w))
		((wiphy_work_func_t)(void *)d->work.w.func)(w, &d->work);
}

static struct work_struct *work_due(struct workq *q, u64 *next)
{
	struct work_struct *w, *best = NULL;
	list_for_each_entry(w, &q->l, entry)
		if (!best || w->due < best->due)
			best = w;
	*next = best ? best->due : 0;
	return best && best->due <= rtw_os_now_ns() ? best : NULL;
}

struct workqueue_struct *alloc_workqueue(const char *name, unsigned flags, int max, ...)
{
	(void)name; (void)flags; (void)max;
	return &the_wq;
}

void flush_workqueue(struct workqueue_struct *w)
{
	u64 next;
	(void)w;
	if (wq[0].thread == rtw_os_self())
		return;
	(void)WAIT(&wq[0].running, (!wq[0].running && !work_due(&wq[0], &next)) || wq_stop, 0ULL);
}

void rtw_lnx_worker(int wiphy)
{
	struct workq *q = &wq[wiphy];
	q->thread = rtw_os_self();
	wq_threads++;
	while (!wq_stop) {
		u64 next, now;
		struct work_struct *w = work_due(q, &next);
		if (!w) {
			now = rtw_os_now_ns();
			(void)rtw_os_wait(q, next > now && next - now < NSEC_PER_SEC ? next - now : NSEC_PER_SEC);
			continue;
		}
		if (wiphy) {
			/* first the mutex, then the choice: whoever holds it may be cancelling this work */
			wiphy_lock(rtw_wiphy);
			w = wq_stop ? NULL : work_due(q, &next);
		}
		if (w) {
			work_unlist(w);
			q->running = w;
			if (wiphy)
				((wiphy_work_func_t)(void *)w->func)(rtw_wiphy, container_of(w, struct wiphy_work, w));
			else
				w->func(w);
			q->running = NULL;		/* W may be freed by now: only its address was used */
			rtw_os_wake(&q->running);
		}
		if (wiphy)
			wiphy_unlock(rtw_wiphy);
	}
	q->thread = NULL;
	wq_threads--;
	rtw_os_wake(&wq_threads);
}

void rtw_lnx_start(void) { wq_stop = false; }

void rtw_lnx_stop(void)
{
	wq_stop = true;
	for (int i = 0; i < 2; i++) {
		rtw_os_wake(&wq[i]);
		rtw_os_wake(&wq[i].running);
	}
	(void)WAIT(&wq_threads, !wq_threads, 0ULL);
	for (int i = 0; i < 2; i++)
		while (!list_empty(&wq[i].l))
			work_unlist(list_first_entry(&wq[i].l, struct work_struct, entry));
}

/* ---- interrupt and NAPI ---- */
static struct { irq_handler_t hard, thread; void *arg; } irq;
static struct napi_struct *napis[4];
static unsigned nnapi;
static void *irq_thread;

int devm_request_threaded_irq(struct device *d, int n, irq_handler_t h, irq_handler_t t, unsigned long f, const char *name, void *arg)
{
	(void)d; (void)n; (void)f; (void)name;
	irq.arg = arg;
	irq.thread = t;
	irq.hard = h;
	return 0;
}

void devm_free_irq(struct device *d, int n, void *arg)
{
	(void)d; (void)n; (void)arg;
	irq.hard = irq.thread = NULL;
}

void rtw_napi_add(struct napi_struct *n, int (*poll)(struct napi_struct *, int))
{
	unsigned i;
	n->poll = poll;
	n->on = n->scheduled = n->running = 0;
	for (i = 0; i < nnapi; i++)
		if (napis[i] == n)
			return;
	if (nnapi < ARRAY_SIZE(napis))
		napis[nnapi++] = n;
}

void rtw_napi_forget(void) { nnapi = 0; }

bool napi_schedule(struct napi_struct *n)
{
	if (!n->on || n->scheduled)
		return false;
	n->scheduled = 1;
	if (irq_thread != rtw_os_self())
		rtw_os_kick();
	return true;
}

bool napi_complete_done(struct napi_struct *n, int work)
{
	(void)work;
	n->scheduled = 0;
	rtw_os_wake(n);
	return true;
}

void napi_enable(struct napi_struct *n)
{
	n->scheduled = 0;
	n->on = 1;
}

void napi_synchronize(struct napi_struct *n)
{
	if (irq_thread != rtw_os_self())
		(void)WAIT(n, !n->running && (!n->scheduled || !n->on), rtw_os_now_ns() + NSEC_PER_SEC);
}

void napi_disable(struct napi_struct *n)
{
	n->on = 0;
	n->scheduled = 0;
	if (irq_thread != rtw_os_self())
		(void)WAIT(n, !n->running, 0ULL);
}

/* one round, so that the caller can give up the card lock and hand on what came in before the next */
int rtw_lnx_interrupt(int hard)
{
	int r = 0;
	irq_thread = rtw_os_self();
	if (hard && irq.hard && irq.hard(0, irq.arg) == IRQ_WAKE_THREAD && irq.thread)
		irq.thread(0, irq.arg);
	for (unsigned i = 0; i < nnapi; i++) {
		struct napi_struct *n = napis[i];
		if (!n->on || !n->scheduled)
			continue;
		n->running = 1;
		int found = n->poll(n, NAPI_POLL_WEIGHT);
		if (found)
			r = (r | RTW_LNX_WORK) + (found << 8);
		n->running = 0;
		rtw_os_wake(n);
		if (i < nnapi && n->on && n->scheduled)
			r |= RTW_LNX_MORE;
	}
	irq_thread = NULL;
	return r;
}

/* The interrupt thread reads the rings to their end once more. Not from that thread */
void rtw_lnx_receive_all(void)
{
	for (unsigned i = 0; i < nnapi; i++)
		if (napis[i]->on) {
			napi_schedule(napis[i]);
			napi_synchronize(napis[i]);
		}
}

/* ---- PCI capabilities ---- */
static int pcie_cap(struct pci_dev *p)
{
	int o = (int)(rtw_os_cfg_read(p->os, 0x34, 1) & 0xfc);
	for (int i = 0; o >= 0x40 && i < 48; i++) {
		u32 v = rtw_os_cfg_read(p->os, o, 2);
		if ((v & 0xff) == 0x10)
			return o;
		o = (int)(v >> 8 & 0xfc);
	}
	return 0;
}

int pcie_capability_read_word(struct pci_dev *p, int off, u16 *v)
{
	int c = pcie_cap(p);
	*v = c ? (u16)rtw_os_cfg_read(p->os, c + off, 2) : 0;
	return c ? 0 : -EINVAL;
}

static int pcie_change(struct pci_dev *p, int off, u16 clr, u16 set)
{
	int c = pcie_cap(p);
	if (!c)
		return -EINVAL;
	rtw_os_cfg_write(p->os, c + off, 2, (rtw_os_cfg_read(p->os, c + off, 2) & ~(u32)clr) | set);
	return 0;
}

int pcie_capability_set_word(struct pci_dev *p, int off, u16 set) { return pcie_change(p, off, 0, set); }
int pcie_capability_clear_word(struct pci_dev *p, int off, u16 clr) { return pcie_change(p, off, clr, 0); }

int pci_find_ext_capability(struct pci_dev *p, int id)
{
	int o = 0x100;
	for (int i = 0; o >= 0x100 && i < 960; i++) {
		u32 v = rtw_os_cfg_read(p->os, o, 4);
		if (!v || v == ~0U)			/* none, or no extended config space here */
			return 0;
		if ((int)(v & 0xffff) == id)
			return o;
		o = (int)(v >> 20 & 0xffc);
	}
	return 0;
}

/* ---- firmware ---- */
int request_firmware(const struct firmware **fw, const char *name, struct device *d)
{
	struct firmware *f = rtw_kzalloc(sizeof *f);
	(void)d;
	*fw = NULL;
	if (!f)
		return -ENOMEM;
	if (rtw_os_firmware(name, &f->data, &f->size)) {
		kfree(f);
		return -ENOENT;
	}
	*fw = f;
	return 0;
}

void release_firmware(const struct firmware *fw) { kfree(fw); }
