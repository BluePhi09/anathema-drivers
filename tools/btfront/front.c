/* SPDX-License-Identifier: MIT */
#include "front.h"
#include <string.h>
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

void front_init(struct front *f, void *ctx, void (*to_chip)(void *, const uint8_t *, size_t), void (*to_host)(void *, bool, const uint8_t *, size_t)) {
	memset(f, 0, sizeof *f); f->ctx = ctx; f->to_chip = to_chip; f->to_host = to_host; f->replay = -1;
}

/* answered by Command Status, not Command Complete */
static bool by_status(uint16_t op) {
	static const uint16_t t[] = { 0x0401, 0x0403, 0x0405, 0x0406, 0x0409, 0x040a, 0x040f, 0x0411, 0x0413, 0x0415, 0x0417, 0x0419, 0x041b, 0x041c, 0x041d, 0x041f, 0x0428, 0x0429,
		0x042a, 0x043d, 0x043e, 0x0801, 0x0803, 0x0804, 0x0805, 0x0807, 0x0810, 0x0811, 0x200d, 0x2013, 0x2016, 0x2019, 0x2025, 0x2026, 0x2032, 0x2043, 0x2044, 0x205e, 0x2085 };
	for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (t[i] == op) return true;
	return false;
}
static void fail(struct front *f, uint16_t op, uint8_t status) {
	uint8_t c[] = { 0x0e, 4, 1, (uint8_t)op, (uint8_t)(op >> 8), status }, s[] = { 0x0f, 4, status, 1, (uint8_t)op, (uint8_t)(op >> 8) };
	f->failed++; f->to_host(f->ctx, false, by_status(op) ? s : c, 6);
}

/* Which settings a chip needs again after a new start. Actions, questions and answers about one connection are not settings. */
static bool setting(uint16_t op) {
	if (by_status(op)) return false;
	switch (op) {
	case 0x0c03: case 0x0c08: case 0x0c35: case 0x0c0d: case 0x0c12:        /* reset, flush, host's credits, stored link keys read or removed */
	case 0x2017: case 0x2018: case 0x201a: case 0x201b: case 0x201c: case 0x201d: case 0x201e: case 0x201f: case 0x2020: case 0x2021: case 0x200e: case 0x2045: return false;
	case 0x080f: return true;                                               /* default link policy */
	}
	return op >> 10 == 3 || op >> 10 == 8;
}
/* lists the service fills entry by entry: every entry counts */
static bool additive(uint16_t op) { return op == 0x2011 || op == 0x2027 || op == 0x0c05 || op == 0x0c11; }
static void drop(struct front *f, int i) { memmove(&f->kept[i], &f->kept[i + 1], (size_t)(--f->nkept - i) * sizeof *f->kept); }
static void keep(struct front *f, const struct front_cmd *c) {
	uint16_t op = le16(c->b), gone = op == 0x2010 || op == 0x2012 ? 0x2011 : op == 0x2029 || op == 0x2028 ? 0x2027 : 0;
	if (gone) {                                             /* list emptied, or one entry out of it: type and address decide */
		bool all = op == 0x2010 || op == 0x2029;
		for (int i = f->nkept; i-- > 0;) if (le16(f->kept[i].b) == gone && (all || (c->len >= 10 && f->kept[i].len >= 10 && !memcmp(f->kept[i].b + 3, c->b + 3, 7)))) drop(f, i);
		return;
	}
	if (!setting(op)) return;
	size_t key = additive(op) ? c->len : op >= 0x2035 && op <= 0x2038 ? 4 : 2;      /* 2035 to 2038 are for one advertising set */
	for (int i = f->nkept; i-- > 0;) if (f->kept[i].len >= key && c->len >= key && !memcmp(f->kept[i].b, c->b, 2) && !memcmp(f->kept[i].b + 3, c->b + 3, key > 3 ? key - 3 : 0)) drop(f, i);
	if (f->nkept == FRONT_KEPT) drop(f, 0);
	f->kept[f->nkept++] = *c;
}

static void send(struct front *f, const struct front_cmd *c, uint64_t now) {
	if (le16(c->b) == 0x0c03) { f->nopen = 0; }             /* a reset ends everything the chip was asked before */
	if (f->nopen == FRONT_HELD) { f->odd++; memmove(f->open, f->open + 1, sizeof f->open - sizeof *f->open); f->nopen--; }
	f->open[f->nopen] = *c; f->open[f->nopen++].at = now;
	f->to_chip(f->ctx, c->b, c->len);
}
void front_command(struct front *f, const uint8_t *p, size_t len, uint64_t now) {
	if (len < 3 || len > 258 || p[2] != len - 3) { f->odd++; if (len >= 2) fail(f, le16(p), 0x12); return; }
	struct front_cmd c; memset(&c, 0, sizeof c); c.len = (uint16_t)len; memcpy(c.b, p, len); c.at = now;
	if (f->here) { send(f, &c, now); return; }
	if (le16(p) == 0x0c03) f->nheld = 0;
	if (f->nheld == FRONT_HELD) { fail(f, le16(p), 0x03); return; }
	f->held[f->nheld++] = c;
}

static void next(struct front *f, uint64_t now) {       /* the next setting; after the last one the waiting commands */
	if (f->replay >= 0 && f->replay < f->nkept) { f->replay_at = now; f->to_chip(f->ctx, f->kept[f->replay].b, f->kept[f->replay].len); return; }
	f->replay = -1; f->here = true;
	int n = f->nheld; f->nheld = 0; for (int i = 0; i < n; i++) send(f, &f->held[i], now);
}
static void answered(struct front *f, uint16_t op, int status) {
	for (int i = 0; i < f->nopen; i++) if (le16(f->open[i].b) == op) {
		if (op == 0x0c03 && !status) { f->nkept = 0; f->nconn = 0; } else if (!status) keep(f, &f->open[i]);
		memmove(&f->open[i], &f->open[i + 1], (size_t)(--f->nopen - i) * sizeof *f->open); return;
	}
}
static void joined(struct front *f, uint16_t h) {
	h &= 0xfff; for (int i = 0; i < f->nconn; i++) if (f->conn[i] == h) return;
	if (f->nconn < FRONT_CONNS) f->conn[f->nconn++] = h; else f->odd++;
}
static void whole(struct front *f, const uint8_t *e, size_t n, uint64_t now) {
	uint8_t c = e[0]; const uint8_t *p = e + 2; size_t l = n - 2;
	if ((c == 0x0e && l >= 3) || (c == 0x0f && l >= 4)) {
		uint16_t op = le16(p + (c == 0x0e ? 1 : 2)); int status = c == 0x0f ? p[0] : l >= 4 ? p[3] : 0;
		if (f->replay >= 0 && op) {                     /* only our own commands are out while settings are repeated */
			if (f->replay < f->nkept && op == le16(f->kept[f->replay].b)) { if (status) f->refused++; f->replay++; next(f, now); }
			return;
		}
		if (op) answered(f, op, status);
	}
	else if ((c == 0x03 || c == 0x2c) && l >= 3 && !p[0]) joined(f, le16(p + 1));
	else if (c == 0x3e && l >= 4 && (p[0] == 1 || p[0] == 0x0a || p[0] == 0x29) && !p[1]) joined(f, le16(p + 2));
	else if (c == 0x05 && l >= 3 && !p[0]) { uint16_t h = le16(p + 1) & 0xfff; for (int i = 0; i < f->nconn; i++) if (f->conn[i] == h) { f->conn[i] = f->conn[--f->nconn]; break; } }
	f->to_host(f->ctx, false, e, n);
}
void front_event(struct front *f, const uint8_t *p, size_t len, uint64_t now) {
	if (!f->here && f->replay < 0) return;
	if (f->evt_len && now - f->evt_at > 1000) { f->evt_len = 0; f->odd++; }         /* its rest never came */
	while (len) {
		size_t want = f->evt_len < 2 ? 2 : 2 + (size_t)f->evt[1], n = want - f->evt_len; if (n > len) n = len;
		memcpy(f->evt + f->evt_len, p, n); f->evt_len += n; f->evt_at = now; p += n; len -= n;
		if (f->evt_len >= 2 && f->evt_len == 2 + (size_t)f->evt[1]) { uint8_t e[257]; size_t l = f->evt_len; memcpy(e, f->evt, l); f->evt_len = 0; whole(f, e, l, now); }
	}
}
void front_acl(struct front *f, const uint8_t *p, size_t len, uint64_t now) {
	if (!f->here) return;
	if ((f->acl_len || f->acl_skip) && now - f->acl_at > 1000) { f->acl_len = f->acl_skip = 0; f->odd++; }
	f->acl_at = now;
	while (len) {
		size_t n;
		if (f->acl_skip) { n = f->acl_skip < len ? f->acl_skip : len; f->acl_skip -= n; p += n; len -= n; continue; }
		size_t want = f->acl_len < 4 ? 4 : 4 + (size_t)le16(f->acl + 2); n = want - f->acl_len; if (n > len) n = len;
		memcpy(f->acl + f->acl_len, p, n); f->acl_len += n; p += n; len -= n;
		if (f->acl_len < 4) continue;
		want = 4 + (size_t)le16(f->acl + 2);
		if (want > sizeof f->acl) { f->acl_skip = want - 4; f->acl_len = 0; f->odd++; continue; }       /* no chip has such buffers */
		if (f->acl_len == want) { f->acl_len = 0; f->to_host(f->ctx, true, f->acl, want); }
	}
}
void front_lost(struct front *f, uint64_t now) {
	bool was = f->here; f->here = false; f->replay = -1; f->evt_len = f->acl_len = f->acl_skip = 0; f->lost++;
	if (!was) return;
	int n = f->nconn; f->nconn = 0;
	for (int i = 0; i < n; i++) { uint8_t e[] = { 0x05, 4, 0, (uint8_t)f->conn[i], (uint8_t)(f->conn[i] >> 8), 0x08 }; f->to_host(f->ctx, false, e, 6); }
	/* what it was asked and hadn't answered: asked again when it is back, but not an attempt to connect or a question about a connection */
	n = f->nopen; f->nopen = 0; f->nheld = 0;
	for (int i = 0; i < n; i++) { uint16_t op = le16(f->open[i].b); if (op == 0x0c03 || setting(op)) { f->held[f->nheld] = f->open[i]; f->held[f->nheld++].at = now; } else fail(f, op, 0x03); }
}
void front_back(struct front *f, uint64_t now) {
	f->back++; f->here = false; f->evt_len = f->acl_len = f->acl_skip = 0;
	for (int i = 0; i < f->nheld; i++) if (le16(f->held[i].b) == 0x0c03) f->nkept = 0;      /* the service sets it up anew itself */
	f->replay = 0; next(f, now);
}
bool front_tick(struct front *f, uint64_t now) {
	if (f->here) return !(f->nopen && now - f->open[0].at > FRONT_REPLY_MS);
	if (f->replay >= 0) return now - f->replay_at <= FRONT_REPLY_MS;
	while (f->nheld && le16(f->held[0].b) != 0x0c03 && now - f->held[0].at > FRONT_HOLD_MS) {
		uint16_t op = le16(f->held[0].b); memmove(f->held, f->held + 1, sizeof f->held - sizeof *f->held); f->nheld--; fail(f, op, 0x03); }
	return true;
}
