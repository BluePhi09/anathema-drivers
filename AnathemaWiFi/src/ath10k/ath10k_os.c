/*
 * ath10k_os.c: small helpers of Linux's that ath10k uses and rtw89 doesn't: a lock that may be held while sleeping, numbers for
 * pointers, elements of a frame, country rules, the SMBIOS table, and the driver's messages. Written from their use in athk/.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "core.h"
#include "debug.h"
#include "ath10k_card.h"

/* ---- the lock the driver holds while it sleeps (as ../rtw88/rtw88_mac.c) ---- */
void mutex_lock(struct ath10k_mutex *m)
{
	void *me = rtw_os_self();
	WARN_ON(m->owner == me);
	while (m->owner)
		rtw_os_wait(m, 100 * NSEC_PER_MSEC);
	m->owner = me;
}
void mutex_unlock(struct ath10k_mutex *m) { m->owner = NULL; rtw_os_wake(m); }

/* ---- a number for a pointer: always the lowest that is free, as the driver's tables are as long as the highest one ---- */
void idr_init(struct idr *t) { memset(t, 0, sizeof *t); }
void idr_destroy(struct idr *t) { kfree(t->slot); idr_init(t); }
int idr_alloc(struct idr *t, void *p, int from, int to, gfp_t g)
{
	int i = max_t(int, from, t->next);
	(void)g;
	if (from < 0 || WARN_ON(!p))
		return -EINVAL;
	while (i < t->size && t->slot[i])
		i++;
	if (to > 0 && i >= to)
		return -ENOSPC;
	if (i >= t->size) {
		int n = max_t(int, 64, t->size);
		void **more;
		while (n <= i)
			n *= 2;
		if (!(more = kcalloc((size_t)n, sizeof *more, 0)))
			return -ENOMEM;
		if (t->size)
			memcpy(more, t->slot, (size_t)t->size * sizeof *more);
		kfree(t->slot);
		t->slot = more;
		t->size = n;
	}
	t->slot[i] = p;
	if (from <= t->next)		/* everything below i is taken */
		t->next = i + 1;
	return i;
}
void *idr_find(struct idr *t, unsigned long id) { return id < (unsigned long)t->size ? t->slot[id] : NULL; }
void *idr_remove(struct idr *t, unsigned long id)
{
	void *p = idr_find(t, id);
	if (p) {
		t->slot[id] = NULL;
		t->next = min_t(int, t->next, (int)id);
	}
	return p;
}
int idr_for_each(struct idr *t, int (*f)(int, void *, void *), void *arg)
{
	int ret = 0;
	for (int i = 0; i < t->size && !ret; i++)
		if (t->slot[i])
			ret = f(i, t->slot[i], arg);
	return ret;
}

/* ---- packets ---- */
/* Buffers here never grow (they are cut from DMA blocks): it fits or it doesn't */
int pskb_expand_head(struct sk_buff *s, int head, int tail, gfp_t g)
{
	(void)g;
	return head > (int)skb_headroom(s) || tail > (int)skb_tailroom(s) ? -ENOMEM : 0;
}
struct sk_buff *ath10k_more_headroom(struct sk_buff *s, unsigned int n)
{
	struct sk_buff *c = dev_alloc_skb(n + s->len);
	if (!c)
		return NULL;
	skb_reserve(c, n);
	memcpy(skb_put(c, s->len), s->data, s->len);
	memcpy(c->cb, s->cb, sizeof c->cb);
	c->priority = s->priority;
	c->protocol = s->protocol;
	return c;
}

/* ---- elements (802.11-2024, 9.4.2.1: number, length, contents) ---- */
const u8 *cfg80211_find_ie(u8 id, const u8 *at, size_t len)
{
	for (; len >= 2 && len >= 2u + at[1]; len -= 2u + at[1], at += 2 + at[1])
		if (at[0] == id)
			return at;
	return NULL;
}
const u8 *cfg80211_find_vendor_ie(unsigned int oui, int type, const u8 *at, size_t len)
{
	const u8 *e;
	while ((e = cfg80211_find_ie(221, at, len))) {
		if (e[1] >= 4 && (e[2] << 16 | e[3] << 8 | e[4]) == (int)oui && (type < 0 || e[5] == type))
			return e;
		len -= (size_t)(e + 2 + e[1] - at);
		at = e + 2 + e[1];
	}
	return NULL;
}

/* ---- country rules: the station code puts its own world table over what they leave open ---- */
struct ieee80211_channel *ieee80211_get_channel(struct wiphy *w, int mhz)
{
	for (int b = 0; b < NUM_NL80211_BANDS; b++)
		for (int i = 0; w->bands[b] && i < w->bands[b]->n_channels; i++)
			if (w->bands[b]->channels[i].center_freq == (u32)mhz)
				return &w->bands[b]->channels[i];
	return NULL;
}
const struct ieee80211_reg_rule *freq_reg_info(struct wiphy *w, u32 khz)
{
	const struct ieee80211_regdomain *d = w->regd;
	for (u32 i = 0; d && i < d->n_reg_rules; i++) {
		const struct ieee80211_freq_range *r = &d->reg_rules[i].freq_range;
		if (khz >= r->start_freq_khz + 10000 && khz + 10000 <= r->end_freq_khz)		/* 20 MHz have to fit */
			return &d->reg_rules[i];
	}
	return ERR_PTR(-ERANGE);
}
void wiphy_apply_custom_regulatory(struct wiphy *w, const struct ieee80211_regdomain *d)
{
	w->regd = d;
	for (int b = 0; b < NUM_NL80211_BANDS; b++)
		for (int i = 0; w->bands[b] && i < w->bands[b]->n_channels; i++) {
			struct ieee80211_channel *c = &w->bands[b]->channels[i];
			const struct ieee80211_reg_rule *r = freq_reg_info(w, c->center_freq * 1000);
			if (IS_ERR(r)) {
				c->flags |= IEEE80211_CHAN_DISABLED;
				continue;
			}
			if (r->flags & NL80211_RRF_NO_IR)
				c->flags |= IEEE80211_CHAN_NO_IR;
			c->max_power = (int)r->power_rule.max_eirp / 100;
			c->max_antenna_gain = (int)r->power_rule.max_antenna_gain / 100;
		}
}

/* ---- the SMBIOS table (DMTF DSP0134, 6.1.2): structures of "length" bytes, each followed by strings and an empty one ---- */
int dmi_walk(void (*f)(const struct dmi_header *, void *), void *arg)
{
	size_t n = 0;
	const u8 *t = ath10k_os_smbios(&n), *end = t + n;
	if (!t) {
		rtw_os_log("ath10k: no SMBIOS table: board data without a variant\n");
		return -ENODEV;
	}
	while ((size_t)(end - t) > sizeof(struct dmi_header)) {
		const struct dmi_header *h = (const void *)t;
		const u8 *s = t + h->length;
		if (h->length < sizeof *h || h->length > end - t)
			break;
		while (end - s >= 2 && (s[0] || s[1]))
			s++;
		if (end - s < 2)			/* (so the strings do end inside the table) */
			break;
		f(h, arg);
		if (h->type == 127)
			break;
		t = s + 2;
	}
	return 0;
}

/* ---- messages ----
 * The kernel's own printf knows no %pM (an address), %pMF (with dashes), %pUl (a UUID) and %pad (a bus address behind a pointer) */
struct out { char *at; size_t left; };
static void put(struct out *o, const char *f, ...) __printf(2, 3);
static void put(struct out *o, const char *f, ...)
{
	va_list ap;
	int n;
	va_start(ap, f);
	n = vsnprintf(o->at, o->left, f, ap);
	va_end(ap);
	if (n < 0)
		return;
	n = min_t(int, n, (int)o->left - 1);
	o->at += n;
	o->left -= (size_t)n;
}
static void pointer(struct out *o, const char **f, const void *p)
{
	const u8 *b = p;
	if ((*f)[0] == 'a' && (*f)[1] == 'd') {
		*f += 2;
		put(o, "0x%llx", p ? (unsigned long long)*(const dma_addr_t *)p : 0ull);
	} else if (**f == 'M') {
		char dash = *++*f == 'F' ? '-' : ':';
		*f += dash == '-';
		for (int i = 0; p && i < 6; i++)
			i ? put(o, "%c%02x", dash, b[i]) : put(o, "%02x", b[i]);
	} else if ((*f)[0] == 'U' && (*f)[1] == 'l') {
		static const u8 order[] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
		*f += 2;
		for (int i = 0; p && i < 16; i++)
			put(o, i == 4 || i == 6 || i == 8 || i == 10 ? "-%02x" : "%02x", b[order[i]]);
	} else {
		put(o, "%p", p);
	}
}
static bool one_of(char c, const char *set)
{
	while (*set && *set != c)
		set++;
	return *set;
}
void ath10k_format(char *to, size_t size, const char *f, va_list ap)
{
	struct out o = { to, size };
	*to = 0;
	while (*f && o.left > 1) {
		char spec[24];
		size_t n = 0;
		int stars[2], ns = 0, longs = 0;
		if (*f != '%') {
			size_t run = 1;
			while (f[run] && f[run] != '%')
				run++;
			put(&o, "%.*s", (int)run, f);
			f += run;
			continue;
		}
		spec[n++] = *f++;
		while (one_of(*f, "-+ #0123456789.*lhzt") && n < sizeof spec - 2) {
			if (*f == '*' && ns < 2)
				stars[ns++] = va_arg(ap, int);
			longs += *f == 'l' || *f == 'z' || *f == 't';
			spec[n++] = *f++;
		}
		if (!*f)
			break;
		spec[n++] = *f;
		spec[n] = 0;
#define PUT(x) (ns == 2 ? put(&o, spec, stars[0], stars[1], x) : ns ? put(&o, spec, stars[0], x) : put(&o, spec, x))
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
		switch (*f++) {
		case '%': put(&o, "%%"); break;
		case 'p': pointer(&o, &f, va_arg(ap, const void *)); break;
		case 's': { const char *s = va_arg(ap, const char *); s = s ? s : "(null)"; PUT(s); break; }
		case 'c': case 'd': case 'i': case 'u': case 'x': case 'X': case 'o':
			if (longs) { unsigned long long v = va_arg(ap, unsigned long long); PUT(v); }	/* (long is as wide here) */
			else { unsigned int v = va_arg(ap, unsigned int); PUT(v); }
			break;
		default: put(&o, "%s", spec); return;		/* what follows can't be taken from ap any more */
		}
#pragma clang diagnostic pop
	}
}
#define SAY(what) do { char b[256]; va_list ap; (void)ar; va_start(ap, fmt); ath10k_format(b, sizeof b, fmt, ap); va_end(ap); \
	rtw_os_log("ath10k: " what "%s%s", b, *b && b[strlen(b) - 1] == '\n' ? "" : "\n"); } while (0)
void ath10k_info(struct ath10k *ar, const char *fmt, ...) { SAY(""); }
void ath10k_warn(struct ath10k *ar, const char *fmt, ...) { SAY("warning: "); }
void ath10k_err(struct ath10k *ar, const char *fmt, ...) { SAY("error: "); }

void ath10k_debug_print_hwfw_info(struct ath10k *ar)
{
	ath10k_info(ar, "%s, target 0x%08x, chip 0x%08x, card %04x:%04x of %04x:%04x, firmware %s\n", ar->hw_params.name, ar->target_version, ar->bus_param.chip_id,
	    ar->id.vendor, ar->id.device, ar->id.subsystem_vendor, ar->id.subsystem_device, ar->hw->wiphy->fw_version);
}
void ath10k_debug_print_board_info(struct ath10k *ar)
{
	ath10k_info(ar, "board data: %s, chip id %d, board id %d, variant '%s', %u bytes\n", ar->bd_api == 2 ? "board-2.bin" : "board.bin",
	    ar->id.bmi_chip_id, ar->id.bmi_board_id, ar->id.bdf_ext, (u32)ar->normal_mode_fw.board_len);
}
void ath10k_debug_print_boot_info(struct ath10k *ar)
{
	ath10k_info(ar, "htt %d.%d (%d), wmi %d, calibration %s\n", ar->htt.target_version_major, ar->htt.target_version_minor,
	    ar->normal_mode_fw.fw_file.htt_op_version, ar->normal_mode_fw.fw_file.wmi_op_version, ath10k_cal_mode_str(ar->cal_mode));
}
void ath10k_print_driver_info(struct ath10k *ar)
{
	ath10k_debug_print_hwfw_info(ar);
	ath10k_debug_print_board_info(ar);
	ath10k_debug_print_boot_info(ar);
}

/* ---- firmware ----
 * "ath10k/QCA6174/hw3.0/board-2.bin" lies on the disk, and in the list of files with their hashes, as "qca6174-hw3.0-board-2.bin" */
#undef request_firmware
int request_firmware(const struct firmware **fw, const char *name, struct device *d);
int ath10k_request_firmware(const struct firmware **fw, const char *name, struct device *d)
{
	char flat[64];
	size_t i;
	if (!memcmp(name, "ath10k/", 7))	/* (the shortest of them are longer) */
		name += 7;
	for (i = 0; name[i] && i < sizeof flat - 1; i++)
		flat[i] = name[i] == '/' ? '-' : name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i];
	if (name[i])
		return -ENOENT;
	flat[i] = 0;
	return a10_request_firmware(fw, flat, d);
}
