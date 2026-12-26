/* SPDX-License-Identifier: BSD-2-Clause */
#include "model.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool gone(struct model *m);
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }

static void violation(struct model *m, const char *fmt, ...)
{
	va_list a;
	if (m->violation[0])
		return;
	va_start(a, fmt);
	vsnprintf(m->violation, sizeof m->violation, fmt, a);
	va_end(a);
}

static void trace(struct model *m, char what, const uint8_t *d, uint32_t len)
{
	uint64_t h = 0xcbf29ce484222325u;
	for (uint32_t i = 0; i < len; i++)
		h = (h ^ d[i]) * 0x100000001b3u;
	m->trace = (m->trace * 31 + (uint8_t)what) * 0x100000001b3u ^ h;
	m->traced++;
	if (m->log) {
		char s[96];
		snprintf(s, sizeof s, "%c %u %02x %02x %02x %02x %016llx", what, len, d[0], d[1], d[2], len > 3 ? d[3] : 0, (unsigned long long)h);
		m->log(s);
	}
}

void model_init(struct model *m)
{
	memset(m, 0, sizeof *m);
	m->now = 1000;
}

static void hex(uint8_t *p, size_t n, const char *s)
{
	unsigned v;
	for (size_t i = 0; i < n && sscanf(s + 2 * i, "%2x", &v) == 1; i++)
		p[i] = (uint8_t)v;
}

bool model_set(struct model *m, const char *k, const char *s)
{
	unsigned long v = strtoul(s, 0, 0);
#define IS(x) (!strcmp(k, #x))
#define NUM(x) if (IS(x)) { m->x = (__typeof__(m->x))v; return true; }
	if (IS(kind)) {
		m->kind = !strcmp(s, "7260") ? M_7260 : !strcmp(s, "8260") ? M_8260 : !strcmp(s, "tlv") ? M_TLV : !strcmp(s, "mtk") ? M_MTK : !strcmp(s, "qca") ? M_QCA : M_RTL;
		return true;
	}
	if (IS(version)) { hex(m->version, 10, s); return true; }
	NUM(vid) NUM(pid) NUM(revid) NUM(cnvi_top) NUM(cnvr_top) NUM(cnvi_bt) NUM(sbe) NUM(cce) NUM(lmp) NUM(hci_rev) NUM(hci_ver)
	NUM(rom) NUM(key) NUM(packet) NUM(delay) NUM(stray) NUM(stubborn) NUM(liar) NUM(lose) NUM(bad) NUM(junk) NUM(gone) NUM(running)
	NUM(chip) NUM(revision) NUM(flavor) NUM(busy) NUM(empty) NUM(clock) NUM(forget) NUM(eager)
	if (IS(mode)) { m->mode = m->state = (uint8_t)v; return true; }
	return false;
}

static void queue(struct model *m, struct m_event *q, unsigned *n, unsigned max, const uint8_t *b, uint32_t len)
{
	if (*n == max || len > sizeof q->b) {
		violation(m, "more answers waiting than anybody reads");
		return;
	}
	q[*n].due = m->now + m->delay;
	q[*n].len = (uint16_t)len;
	q[*n].at = 0;
	memcpy(q[*n].b, b, len);
	++*n;
}

static void event(struct model *m, uint8_t code, const uint8_t *d, uint32_t len)
{
	static const uint8_t other[] = { 0x0f, 4, 0, 1, 0x05, 0x04 };
	uint8_t b[257] = { code, (uint8_t)len };
	int n = (int)++m->answers;
	memcpy(b + 2, d, len);
	if (n == m->lose)
		return;
	if (m->stray)
		queue(m, m->ev, &m->nev, 16, other, sizeof other);
	if (n == m->bad)
		b[2 + (code == 0x0e ? 3 : 0)] ^= 0x1f;
	queue(m, m->ev, &m->nev, 16, b, len + 2 + (n == m->junk ? 1 : 0));
}

static void complete(struct model *m, uint16_t op, const uint8_t *ret, uint32_t len)
{
	uint8_t d[255] = { 1, (uint8_t)op, (uint8_t)(op >> 8) };
	memcpy(d + 3, ret, len);
	event(m, 0x0e, d, 3 + len);
}

static void status(struct model *m, uint16_t op, uint8_t s) { complete(m, op, &s, 1); }

static uint32_t tlv(uint8_t *p, uint32_t n, uint8_t type, uint32_t v, uint8_t size)
{
	uint8_t b[4];
	put32(b, v);
	p[n] = type;
	p[n + 1] = size;
	memcpy(p + n + 2, b, size);
	return n + 2 + size;
}

/* 7260: the file is a play for two, and the chip knows its part */
static void play(struct model *m, const uint8_t *cmd, uint32_t len)
{
	const uint8_t *f = m->fw + m->played;
	size_t left = m->fw_len - m->played;
	if (left < len + 1 || f[0] != 1 || memcmp(f + 1, cmd, len)) {
		violation(m, "command %04x is not the next one of the file (at %zu)", le16(cmd), m->played);
		status(m, le16(cmd), 1);
		return;
	}
	if (le16(cmd) == 0xfc8e)
		m->loaded = true;
	m->played += len + 1;
	while (m->played + 3 <= m->fw_len && m->fw[m->played] == 2) {
		const uint8_t *e = m->fw + m->played + 1;
		event(m, e[0], e + 2, e[1]);
		m->played += 3u + e[1];
	}
}

static void intel(struct model *m, uint16_t op, const uint8_t *cmd, uint32_t len)
{
	const uint8_t *d = cmd + 3;
	uint8_t r[64] = { 0 };
	uint32_t n;
	switch (op) {
	case 0x0c03:
		status(m, op, 0);
		return;
	case 0xfc05:
		if (len == 4 && d[0] != 0xff)
			violation(m, "version asked for with %02x", d[0]);
		if (m->kind != M_TLV) {
			memcpy(r, m->version, 10);
			if (m->running && m->kind == M_7260)
				r[9] = 0x31;
			else if (m->running)
				r[4] = 0x23;
			complete(m, op, r, 10);
			return;
		}
		if (len != 4) {
			violation(m, "the old question to a new chip");
			status(m, op, 0x12);
			return;
		}
		n = tlv(r, 1, 0x10, m->cnvi_top, 4);
		n = tlv(r, n, 0x11, m->cnvr_top, 4);
		n = tlv(r, n, 0x12, m->cnvi_bt, 4);
		n = tlv(r, n, 0x16, 0x1234, 2);
		n = tlv(r, n, 0x1c, m->running ? 3 : 1, 1);
		n = tlv(r, n, 0x77, 0x01010101, 4);
		n = tlv(r, n, 0x2e, m->cce, 1);
		n = tlv(r, n, 0x2f, m->sbe, 1);
		complete(m, op, r, n);
		return;
	case 0xfc0d:
		if (m->kind != M_8260 || m->running)
			violation(m, "boot parameters asked for at the wrong time");
		r[4] = (uint8_t)m->revid;
		r[5] = (uint8_t)(m->revid >> 8);
		r[21] = m->cce;
		complete(m, op, r, 23);
		return;
	case 0xfc11:
		/* the files leave the mode themselves near their end; leaving it once more does no harm */
		if (m->kind == M_7260 && m->fw && m->played < m->fw_len && m->fw_len - m->played > len && !memcmp(m->fw + m->played + 1, cmd, len)) {
			m->manufacturer = d[0];
			break;
		}
		if (m->kind != M_7260 || len != 5 || (d[0] && m->manufacturer) || d[1] > 2 || (d[0] && d[1])) {
			violation(m, "fc11 %02x %02x out of place", d[0], d[1]);
			break;
		}
		m->manufacturer = d[0];
		if (!d[0] && d[1] == 1)
			m->played = 0, m->loaded = m->running = false;
		if (!d[0] && d[1] == 2) {
			if (m->fw && (m->played != m->fw_len || !m->loaded))
				violation(m, "patches switched on after %zu of %zu bytes", m->played, m->fw_len);
			m->running = !m->stubborn;
		}
		status(m, op, 0);
		return;
	case 0xfc01:            /* FreeBSD sends 00 00 00 01 and Linux 00 01 00 01, both with success on real chips */
		if (m->kind == M_7260 || !m->loaded || m->running || len != 11 || d[0] || d[1] > 1 || d[2] || d[3] != 1) {
			violation(m, "start out of place");
			break;
		}
		/* Linux starts the 8260 and 8265 at 0, FreeBSD at the address in the file; both have users with these chips */
		if (m->fw && le32(d + 4) != m->boot && (le32(d + 4) || m->kind != M_8260)) {
			violation(m, "start at %08x instead of %08x", le32(d + 4), m->boot);
			return;         /* never heard of again */
		}
		m->running = !m->stubborn;
		m->booting = true;
		r[0] = 2;
		event(m, 0xff, r, 7);
		return;
	case 0xfc8b:
		if (m->kind == M_7260 ? !m->manufacturer : !m->booting || len < 5 || d[0] != len - 4)
			violation(m, "setting with a wrong length or before the start");
		if (m->kind == M_7260)
			break;
		r[1] = d[1];
		r[2] = d[2];
		complete(m, op, r, 3);
		return;
	case 0xfc52:
		if (len != 11 || (m->kind == M_7260 ? !m->manufacturer : !m->booting))
			violation(m, "event mask out of place");
		if (m->kind == M_7260 && m->fw && m->played != m->fw_len)
			break;
		m->masks++;
		status(m, op, 0);
		return;
	}
	if (m->kind == M_7260 && m->fw) {
		play(m, cmd, len);
		return;
	}
	violation(m, "command %04x out of place", op);
	status(m, op, 1);
}

static void realtek(struct model *m, uint16_t op, const uint8_t *cmd, uint32_t len)
{
	const uint8_t *d = cmd + 3;
	uint8_t r[9] = { 0 };
	switch (op) {
	case 0x1001: {
		uint16_t lmp = m->running ? 0xd922 : m->lmp, rev = m->running ? 0x0999 : m->hci_rev;
		if (m->pieces && !m->last)
			violation(m, "a question in the middle of the firmware");
		r[1] = m->hci_ver; r[2] = (uint8_t)rev; r[3] = (uint8_t)(rev >> 8); r[4] = m->hci_ver;
		r[5] = 0x5d; r[7] = (uint8_t)lmp; r[8] = (uint8_t)(lmp >> 8);
		complete(m, op, r, 9);
		return;
	}
	case 0xfc6d:
		r[1] = m->rom;
		complete(m, op, r, 2);
		return;
	case 0xfc61:
		if (len != 8 || memcmp(d, "\x10\xa4\x0d\x00\xb0", 5))
			violation(m, "another register asked for");
		r[1] = m->key;
		complete(m, op, r, 3);
		return;
	case 0xfc20: {
		unsigned want = m->pieces < 0x80 ? m->pieces : (m->pieces - 0x80) % 0x7f + 1;
		if (len < 4 || len > 3 + 253 || m->running || m->last || (d[0] & 0x7f) != want || (len != 3 + 253 && !(d[0] & 0x80))) {
			violation(m, "piece %u has number %02x and %u bytes", m->pieces, d[0], len - 4);
			break;
		}
		m->pieces++;
		m->last = d[0] & 0x80;
		m->running = m->last && !m->stubborn;
		r[1] = d[0];
		complete(m, op, r, 2);
		return;
	}
	}
	violation(m, "command %04x out of place", op);
	status(m, op, 1);
}

/* MediaTek. Written from btmtk.c (ISC) like the driver itself: that both agree proves less than with the other makers */
static const uint8_t *mtk_map(const struct model *m) { return m->fw + 96 + 64 * m->at_section; }
static void mtk_skip(struct model *m)
{
	while (m->at_section < le32(m->fw + 44) && !le32(mtk_map(m) + 16))
		m->at_section++;
}
static void mtk_reply(struct model *m, uint8_t op, uint8_t flag)
{
	const uint8_t r[7] = { 0xe4, 5, 2, op, 1, 0, flag };
	int n = (int)++m->answers;
	if (m->reply_len)
		violation(m, "command %u before the last answer was fetched", op);
	if (n == m->lose)
		return;
	memcpy(m->reply, r, sizeof r);
	m->reply_len = 7;
	if (n == m->junk && n % 2)
		m->reply[1] = 9;                /* says it is longer than it is */
	else if (n == m->junk) {
		m->reply_len = 5;               /* whole, but without the part that counts */
		m->reply[1] = 3;
	}
	if (n == m->bad)
		m->reply[3] ^= 0x40;
	m->fetches = m->empty;
}
static void mediatek(struct model *m, uint16_t op, const uint8_t *cmd, uint32_t len)
{
	const uint8_t *d = cmd + 8;
	uint32_t n = len - 8;
	if (op == 0x0c03 && len == 3) {
		if (m->enabled)
			status(m, op, 0);
		return;
	}
	if (op != 0xfc6f || len < 9 || cmd[3] != 1 || le16(cmd + 5) != n + 1) {
		violation(m, "command %04x is none of MediaTek's", op);
		return;
	}
	if (cmd[4] == 6 && cmd[7] == 0 && n == 1) {
		mtk_skip(m);
		if (!m->running && m->at_section != le32(m->fw + 44))
			violation(m, "switched on without its firmware");
		m->enabled = d[0] && !m->stubborn;
		m->running |= m->enabled;
		mtk_reply(m, 6, m->enabled && m->liar != 1 ? 0 : 1);
		if (m->liar > 1 && m->reply_len == 7) {
			m->reply[1] = 7;
			m->reply[7] = 4;
			m->reply[8] = m->liar == 3 ? 4 : 0x20;
			m->reply_len = 9;
		}
		return;
	}
	if (cmd[4] != 1) {
		violation(m, "operation %u, flag %u", cmd[4], cmd[7]);
		return;
	}
	if (cmd[7] == 0) {                      /* have you got this part? */
		mtk_skip(m);
		if (n != 53 || d[0])
			violation(m, "a question of %u bytes", n);
		else if (m->running)
			mtk_reply(m, 1, 2);
		else if (m->at_section >= le32(m->fw + 44) || memcmp(d + 1, mtk_map(m) + 12, 52))
			violation(m, "asks for another part than %u", m->at_section);
		else if (m->busy > 0) {
			m->busy--;
			mtk_reply(m, 1, 1);
		} else {
			m->asked = true;
			m->got = 0;
			mtk_reply(m, 1, 0);
		}
		return;
	}
	uint32_t size = m->asked ? le32(mtk_map(m) + 16) : 0;
	uint8_t want = !m->got ? 1 : m->got + n == size ? 3 : 2;
	if (!m->asked || !n || n > 250 || m->got + n > size || cmd[7] != want || (n < 250 && m->got + n != size) ||
	    memcmp(d, m->fw + le32(mtk_map(m) + 4) + m->got, n)) {
		violation(m, "part %u at %zu: %u wrong bytes, flag %u instead of %u", m->at_section, m->got, n, cmd[7], want);
		return;
	}
	m->got += n;
	m->pieces++;
	if (m->got == size) {
		m->asked = false;
		m->at_section++;
	}
	mtk_reply(m, 1, 2);
}

/* Qualcomm Atheros AR3012. Its own requests, all of them without value and index: 1 the first 20 bytes of a file (the rest comes on
 * the bulk pipe), 5 the state, 7 "normal mode", 9 the versions, 10 "be the finished device": it leaves the bus and comes back. */
enum { Q_PATCH = 0x80, Q_SETTINGS = 0x40, Q_MODE = 0x3f, Q_NORMAL = 0x0e, Q_HEAD = 20 };

static int qualcomm(struct model *m, uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint8_t *buf, uint32_t len)
{
	static const struct { uint8_t type, len; } form[11] = { [1] = { 0x40, Q_HEAD }, [5] = { 0xc0, 1 }, [7] = { 0x40, 0 }, [9] = { 0xc0, 20 }, [10] = { 0x40, 0 } };
	int n = (int)++m->answers;
	if (value || index || request > 10 || !form[request].type || form[request].type != type || form[request].len != len) {
		violation(m, "request %02x %02x %04x %04x, %u bytes", type, request, value, index, len);
		return M_STALL;
	}
	if (m->down)
		violation(m, "request %u after %zu of %zu bytes", request, m->got, m->want);
	if (n == m->lose)
		return M_TIMEOUT;
	if (type == 0x40 && n == m->bad)
		return M_STALL;
	if (request == 5)
		buf[0] = m->running ? Q_PATCH | Q_SETTINGS | Q_NORMAL : m->state;
	else if (request == 9) {
		memset(buf, 0, 20);
		put32(buf, m->chip);
		put32(buf + 4, m->revision);
		put32(buf + 8, m->flavor);
		buf[12] = m->clock;
	} else if (m->running) {
		violation(m, "request %u to a finished device", request);
	} else if (request == 1) {
		bool second = m->state & Q_PATCH;
		const uint8_t *f = second ? m->fw2 : m->fw;
		size_t fl = second ? m->fw2_len : m->fw_len;
		trace(m, 'q', buf, len);
		m->want = le32(buf + 8);
		if (f && (memcmp(buf, f, Q_HEAD) || m->want != fl - Q_HEAD))
			violation(m, "not the head of the %s", second ? "settings" : "patch");
		m->down = true;
		m->hole = false;
		m->got = 0;
	} else if (request == 7) {
		if ((m->state & (Q_PATCH | Q_SETTINGS)) != (Q_PATCH | Q_SETTINGS) || (m->state & Q_MODE) == Q_NORMAL)
			violation(m, "normal mode in state %02x", m->state);
		m->state = (uint8_t)((m->state & ~Q_MODE) | Q_NORMAL);
	} else if ((m->state & Q_MODE) != Q_NORMAL)
		violation(m, "to be the finished device in state %02x", m->state);
	if (!m->running && (request == 10 || (request == 7 && m->eager))) {
		m->away = true;
		m->running = !m->stubborn;
		if (m->stubborn)
			m->state = m->mode;
	}
	if (type == 0xc0 && n == m->bad)
		buf[0] ^= 0x91;
	if (n == m->junk)
		return type == 0x40 ? M_TIMEOUT : (int)len - 1;        /* done, but nobody hears of it; or an answer cut short */
	return (int)len;
}

static int qualcomm_data(struct model *m, const uint8_t *d, uint32_t len)
{
	bool second = m->state & Q_PATCH;
	const uint8_t *f = second ? m->fw2 : m->fw;
	int n = (int)++m->answers;
	if (!m->down || !len || len > m->want - m->got || len > 4096 || (len % 64 && len != m->want - m->got)) {
		if (!m->hole)
			violation(m, "%u bytes of a file, %zu of %zu are here", len, m->got, m->want);
		return M_STALL;
	}
	if (n == m->lose)
		return M_TIMEOUT;
	if (n == m->bad)
		return M_STALL;
	if (f && !m->hole && memcmp(f + Q_HEAD + m->got, d, len))
		violation(m, "wrong bytes from %zu", m->got);
	trace(m, 'b', d, len);
	if (n == m->junk) {
		len /= 2;
		m->hole = true;         /* nobody can be told over USB: all that follows lies in the wrong place, and is not the driver's fault */
	}
	m->got += len;
	m->pieces++;
	if (m->got == m->want) {
		m->down = false;
		m->state |= second ? Q_SETTINGS : Q_PATCH;
	}
	return (int)len;
}

int model_setup(struct model *m, uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint8_t *buf, uint32_t len)
{
	uint32_t reg = (uint32_t)value << 16 | index;
	if (gone(m))
		return M_GONE;
	if (m->kind == M_QCA)
		return qualcomm(m, type, request, value, index, buf, len);
	if (m->kind != M_MTK)
		return M_STALL;
	if (type == 0xc0 && request == 1 && value == 48 && !index && len == 64) {
		if (!m->reply_len || m->fetches) {
			m->fetches -= m->fetches != 0;
			return 0;
		}
		uint32_t n = m->reply_len;
		memcpy(buf, m->reply, n);
		m->reply_len = 0;
		return (int)n;
	}
	if (type == 0xc0 && request == 0x63 && len == 4) {
		put32(buf, reg == 0x70010200 ? m->chip : reg == 0x80021004 ? m->revision : reg == 0x70010020 ? m->flavor : 0);
		return 4;
	}
	if (type == 0xde && request == 1 && len == 4) {
		put32(buf, reg == 0x70002510 ? 0x100 : reg == 0x70002610 || reg == 0x70028610 ? m->reg_rst : 0);
		return 4;
	}
	if (type == 0x5e && request == 2 && len == 4) {
		uint32_t v = le32(buf);
		if (reg == 0x70002610 || reg == 0x70028610) {
			if (v & 1) {            /* the Bluetooth half starts from nothing */
				m->running = m->enabled = m->asked = false;
				m->at_section = m->reply_len = 0;
				m->got = 0;
				m->resets++;
			}
			m->reg_rst = v;
		} else if (reg != 0x74011890 && reg != 0x74000024 && reg != 0x74000308)
			violation(m, "writes register %08x", reg);
		return 4;
	}
	violation(m, "control transfer %02x %02x", type, request);
	return M_STALL;
}

static bool gone(struct model *m)
{
	return m->away || (m->gone && (int)++m->transfers >= m->gone);
}

int model_control(struct model *m, const uint8_t *cmd, uint32_t len)
{
	if (gone(m))
		return M_GONE;
	if (len < 3 || len != 3u + cmd[2]) {
		violation(m, "a command of %u bytes", len);
		return M_STALL;
	}
	uint16_t op = le16(cmd);
	bool harmless = op == 0xfc05 || op == 0xfc0d || op == 0x1001 || op == 0x0c03 || op == 0xfc6d || op == 0xfc61;
	if (m->kind == M_QCA) {
		if (m->running)
			status(m, op, op != 0x0c03);
		else
			violation(m, "command %04x to the ROM", op);
		return m->running ? (int)len : M_STALL;
	}
	if (m->nev && !m->stray && !m->delay && !m->bad && !m->junk)
		violation(m, "command %04x before the last answer was read", op);
	if (!harmless)
		trace(m, 'c', cmd, len);
	if (m->kind == M_MTK)
		mediatek(m, op, cmd, len);
	else if (m->kind == M_RTL)
		realtek(m, op, cmd, len);
	else
		intel(m, op, cmd, len);
	return (int)len;
}

int model_event(struct model *m, uint8_t *buf, uint32_t size, uint32_t ms)
{
	if (gone(m))
		return M_GONE;
	if (!m->nev || m->ev[0].due > m->now + ms) {
		m->now += ms;
		return M_TIMEOUT;
	}
	struct m_event *e = &m->ev[0];
	uint32_t n = (uint32_t)e->len - e->at;
	if (e->due > m->now)
		m->now = e->due;
	if (m->packet && n > m->packet)
		n = m->packet;
	if (n > size) {
		if (!m->junk)
			violation(m, "room for %u bytes of an event, %u came", size, n);
		return M_STALL;
	}
	memcpy(buf, e->b + e->at, n);
	e->at += (uint16_t)n;
	if (e->at == e->len)
		memmove(m->ev, m->ev + 1, --m->nev * sizeof m->ev[0]);
	return (int)n;
}

/* the bytes of the file that go to the chip, one after the other, and with which type */
static bool expected(const struct model *m, size_t got, uint8_t *type, size_t *at, size_t *left)
{
	static const struct { uint16_t at, len; uint8_t type; } rsa[] = {
		{ 0, 128, 0 }, { 128, 256, 3 }, { 388, 256, 2 } }, ec[] = { { 644, 128, 0 }, { 772, 96, 3 }, { 868, 96, 2 } };
	for (int i = 0; i < 3; i++) {
		uint32_t n = m->sbe ? ec[i].len : rsa[i].len;
		if (got < n) {
			*type = m->sbe ? ec[i].type : rsa[i].type;
			*at = (m->sbe ? ec[i].at : rsa[i].at) + got;
			*left = n - got;
			return true;
		}
		got -= n;
	}
	*type = 1;
	*at = (m->kind == M_TLV && (m->cnvi_bt >> 16 & 0x3f) >= 0x17 ? 964 : 644) + got;
	*left = *at < m->fw_len ? m->fw_len - *at : 0;
	return *left > 0;
}

int model_bulk_out(struct model *m, const uint8_t *d, uint32_t len)
{
	uint8_t r[6] = { 0x0e, 4, 1, 0x09, 0xfc, 0 }, type = 0;
	size_t at = 0, left = 0;
	int n = (int)++m->answers;
	if (gone(m))
		return M_GONE;
	if (m->kind == M_QCA) {
		m->answers--;
		return qualcomm_data(m, d, len);
	}
	trace(m, 'b', d, len);
	if (m->kind == M_RTL || m->kind == M_7260 || m->running || m->loaded)
		violation(m, "bulk data out of place");
	if (len < 5 || le16(d) != 0xfc09 || d[2] != len - 3 || (len - 4) % 4 || len > 256)
		violation(m, "a piece of %u bytes", len);
	if (m->nin)
		violation(m, "a piece before the last answer was read");
	len -= 4;
	if (m->fw) {
		if (!expected(m, m->got, &type, &at, &left) || type != d[3] || left < len || memcmp(m->fw + at, d + 4, len)) {
			violation(m, "piece %u, type %u, %u bytes: expected type %u from %zu", m->pieces, d[3], len, type, at);
			r[5] = 1;
		}
	}
	m->got += len;
	m->pieces++;
	if (n == m->bad)
		r[5] = 0x1f;
	if (r[5])
		m->failed = true;
	if (n != m->lose)
		queue(m, m->in, &m->nin, 4, r, sizeof r);
	/* without a file to compare with: a short piece after the first ones could be the last, m->fw_len says */
	if (!m->failed && (m->fw ? !expected(m, m->got, &type, &at, &left) : m->got >= m->fw_len && m->fw_len)) {
		static const uint8_t done[] = { 6, 0, 0, 0, 0 };
		m->loaded = true;
		for (size_t i = m->kind == M_TLV && (m->cnvi_bt >> 16 & 0x3f) >= 0x17 ? 964 : 644; m->fw && i + 7 <= m->fw_len; i += 3u + m->fw[i + 2])
			if (le16(m->fw + i) == 0xfc0e && m->fw[i + 2] >= 4)
				m->boot = le32(m->fw + i + 3);
		event(m, 0xff, done, sizeof done);
	}
	return (int)len + 4;
}

int model_bulk_in(struct model *m, uint8_t *buf, uint32_t size, uint32_t ms)
{
	if (gone(m))
		return M_GONE;
	if (!m->nin || m->in[0].due > m->now + ms) {
		m->now += ms;
		return M_TIMEOUT;
	}
	int n = m->in[0].len;
	if (m->in[0].due > m->now)
		m->now = m->in[0].due;
	if ((uint32_t)n > size)
		return M_STALL;
	memcpy(buf, m->in[0].b, (size_t)n);
	memmove(m->in, m->in + 1, --m->nin * sizeof m->in[0]);
	return n;
}

void model_usb_reset(struct model *m)
{
	m->resets++;
	m->nev = m->nin = 0;
	m->away = m->down = false;
	if (m->forget)
		m->state = m->mode;
	if (m->running)
		return;
	/* half a firmware is none */
	m->got = m->played = 0;
	m->pieces = m->at_section = m->reply_len = 0;
	m->asked = false;
	m->loaded = m->booting = m->manufacturer = m->last = m->failed = false;
}

void model_power_off(struct model *m)
{
	m->running = false;
	m->state = m->mode;
	model_usb_reset(m);
}
