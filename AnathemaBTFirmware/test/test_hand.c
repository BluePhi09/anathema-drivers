/* SPDX-License-Identifier: BSD-2-Clause */
/* The core with files and answers made here, one odd thing in each: needs no firmware. What real files and a chip that keeps
 * to the rules never show. */
#include "../btfw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(x) do { checks++; if (!(x)) { fails++; printf("FAIL %s:%d %s | %s\n", __func__, __LINE__, #x, said); } } while (0)

/* ---- the outside: a queue of transfers, filled by answer() on every command ---- */
static char said[2048];
static uint8_t queue[64][300], *file_data;
static size_t queue_len[64], file_len;
static unsigned head, tail;
static uint64_t now;
static long balance;
static uint8_t sent[400000], bulk[400000];      /* commands and pieces, each with its length in front */
static size_t sent_len, bulk_len;
static const char *missing;             /* a file the list does not have */
static bool drip;                       /* transfers without a byte, for ever */
static uint8_t bulk_status;
static void (*answer)(const uint8_t *cmd, uint32_t len);

static void push(const void *d, size_t n) { memcpy(queue[tail % 64], d, n); queue_len[tail++ % 64] = n; }
#define PUSH(...) do { const uint8_t d_[] = { __VA_ARGS__ }; push(d_, sizeof d_); } while (0)
static void complete(uint16_t op, const void *d, uint8_t n)
{
	uint8_t e[260] = { 0x0e, (uint8_t)(3 + n), 1, (uint8_t)op, (uint8_t)(op >> 8) };
	memcpy(e + 5, d, n);
	push(e, 5u + n);
}
static void note(uint8_t *log, size_t *at, const uint8_t *d, uint32_t n)
{
	if (*at + n + 2 > sizeof sent)
		abort();
	log[(*at)++] = (uint8_t)n;
	log[(*at)++] = (uint8_t)(n >> 8);
	memcpy(log + *at, d, n);
	*at += n;
}
static int op_control(void *c, const uint8_t *d, uint32_t n, uint32_t ms) { (void)c; (void)ms; note(sent, &sent_len, d, n); if (answer) answer(d, n); return (int)n; }
static int op_event(void *c, uint8_t *d, uint32_t n, uint32_t ms)
{
	(void)c;
	if (drip) {
		if (now > 100000)
			abort();        /* the core never gives up */
		now += 7;
		return 0;
	}
	if (head == tail) {
		now += ms;
		return BTFW_TIMEOUT;
	}
	size_t l = queue_len[head % 64];
	if (l > n)
		return -5;
	memcpy(d, queue[head++ % 64], l);
	return (int)l;
}
static int op_out(void *c, const uint8_t *d, uint32_t n, uint32_t ms) { (void)c; (void)ms; note(bulk, &bulk_len, d, n); return (int)n; }
static int op_in(void *c, uint8_t *d, uint32_t n, uint32_t ms)
{
	(void)c; (void)n; (void)ms;
	const uint8_t e[6] = { 0x0e, 4, 1, 0x09, 0xfc, bulk_status };
	memcpy(d, e, 6);
	return 6;
}
static uint64_t op_now(void *c) { (void)c; return now; }
static bool op_known(void *c, const char *n) { (void)c; return !missing || strcmp(n, missing); }
static bool op_file(void *c, const char *n, const uint8_t **d, size_t *len) { (void)c; (void)n; *d = file_data; *len = file_len; return true; }
static void *op_alloc(size_t n) { balance += (long)n; return malloc(n); }
static void op_release(void *p, size_t n) { balance -= (long)n; free(p); }
static void op_say(void *c, const char *t) { (void)c; size_t n = strlen(said); snprintf(said + n, sizeof said - n, "%s\n", t); }
static const struct btfw_ops ops = { op_control, op_event, op_out, op_in, 0, op_now, 0, op_known, op_file, op_alloc, op_release, op_say };
static struct btfw b;

static void fresh(enum btfw_maker maker, uint16_t product)
{
	CHECK(balance == 0);
	head = tail = 0;
	sent_len = bulk_len = 0;
	answer = 0;
	drip = false;
	missing = 0;
	bulk_status = 0;
	said[0] = 0;
	now = 5;
	btfw_init(&b, &ops, 0, maker, product);
}
/* exactly as long as it is, so that a read behind it is seen */
static void file(const uint8_t *d, size_t n)
{
	free(file_data);
	file_data = malloc(n ? n : 1);
	memcpy(file_data, d, n);
	file_len = n;
}
#define SENT(...) ({ const uint8_t d_[] = { __VA_ARGS__ }; bool y_ = false; \
	for (size_t i_ = 0; i_ < sent_len; i_ += 2u + btfw_le16(sent + i_)) \
		y_ |= btfw_le16(sent + i_) == sizeof d_ && !memcmp(sent + i_ + 2, d_, sizeof d_); y_; })

/* ---- events and commands ---- */
static void events(void)
{
	const uint8_t *r;
	fresh(BTFW_REALTEK, 1);
	PUSH(0x0e, 4, 1, 0x01, 0x10, 0);
	CHECK(btfw_event(&b, 100) == 6);
	fresh(BTFW_REALTEK, 1);         /* one byte at a time */
	PUSH(0x0e); PUSH(4); PUSH(1, 0x01); PUSH(0x10, 0);
	CHECK(btfw_event(&b, 100) == 6);
	fresh(BTFW_REALTEK, 1);         /* the length is only known with the second byte: the old event's must not count */
	PUSH(0x0f, 0); PUSH(0xff); PUSH(2, 6, 0);
	CHECK(btfw_event(&b, 100) == 2 && btfw_event(&b, 100) == 4 && b.evt[2] == 6);
	fresh(BTFW_REALTEK, 1);         /* one byte too many */
	PUSH(0x0e, 4, 1, 0x01, 0x10, 0, 9);
	CHECK(btfw_event(&b, 100) == -1);
	fresh(BTFW_REALTEK, 1);
	drip = true;
	CHECK(btfw_event(&b, 100) == BTFW_TIMEOUT && now < 200);
	fresh(BTFW_REALTEK, 1);         /* an earlier command's answer first */
	complete(0x0c03, "\0", 1);
	complete(0x1001, "\0\7", 2);
	CHECK(btfw_command(&b, 0x1001, 0, 0, false, &r) == 2 && r[1] == 7);
	fresh(BTFW_REALTEK, 1);         /* an answer too short to have a command in it */
	b.evt[3] = 0x01; b.evt[4] = 0x10;
	PUSH(0x0e, 1, 1);
	CHECK(btfw_command(&b, 0x1001, 0, 0, false, &r) == BTFW_TIMEOUT);
	fresh(BTFW_REALTEK, 1);         /* the maker's own event is an answer only where it is asked for */
	PUSH(0xff, 1, 2);
	CHECK(btfw_command(&b, 0x1001, 0, 0, false, &r) == BTFW_TIMEOUT);
	for (unsigned p = 0; p < 0x10000; p++) {
		btfw_init(&b, &ops, 0, BTFW_INTEL, (uint16_t)p);
		CHECK(b.reset_first == (p == 0x07dc || p == 0x0a2a || p == 0x0aa7));
	}
	btfw_init(&b, &ops, 0, BTFW_REALTEK, 0x07dc);
	CHECK(!b.reset_first);
}

/* ---- Intel ---- */
static uint8_t tlv[80];
static uint8_t tlv_len;
static void answer_tlv(const uint8_t *cmd, uint32_t len) { (void)len; complete(btfw_le16(cmd), tlv, tlv_len); }
static enum btfw_state tlv_state(uint8_t image, uint8_t cce, uint8_t sbe, int cut)
{
	const uint8_t t[] = { 0, 0x10, 4, 0x10, 0x04, 0x01, 0, 0x11, 4, 0x01, 0x04, 0x01, 0, 0x12, 4, 0, 0x37, 0x17, 0,
	    0x1c, 1, image, 0x2e, 1, cce, 0x2f, 1, sbe };
	fresh(BTFW_INTEL, 0x32);
	memcpy(tlv, t, sizeof t);
	tlv_len = (uint8_t)(sizeof t - (unsigned)cut);
	answer = answer_tlv;
	return btfw_identify(&b);
}
static uint8_t old[10];
static void answer_old(const uint8_t *cmd, uint32_t len) { (void)len; complete(btfw_le16(cmd), old, btfw_le16(cmd) == 0xfc05 ? 10 : 1); }

static void intel_identify(void)
{
	CHECK(tlv_state(1, 0, 0, 0) == BTFW_NEEDS && b.nfiles == 2);
	CHECK(tlv_state(1, 0, 1, 0) == BTFW_NEEDS && b.sbe_type == 1);
	CHECK(tlv_state(3, 0, 0, 0) == BTFW_RUNNING);
	CHECK(tlv_state(2, 0, 0, 0) == BTFW_REFUSED);
	CHECK(tlv_state(1, 1, 0, 0) == BTFW_REFUSED);
	CHECK(tlv_state(1, 0, 2, 0) == BTFW_REFUSED);
	CHECK(tlv_state(1, 0, 0, 1) == BTFW_FAILED);    /* the last element goes one byte over the end */
	tlv_state(1, 0, 0, 0);
	missing = b.files[1][0] ? strdup(b.files[1]) : "";
	const char *ddc = missing;
	fresh(BTFW_INTEL, 0x32);
	missing = ddc;
	answer = answer_tlv;
	CHECK(btfw_identify(&b) == BTFW_NEEDS && b.nfiles == 1);        /* no settings: fine */
	free((char *)ddc);

	const uint8_t v[10] = { 0, 0x37, 7, 0x10, 1, 0, 1, 0x2d, 0xd, 0 };
	memcpy(old, v, 10);
	fresh(BTFW_INTEL, 0x07dc);
	answer = answer_old;
	CHECK(btfw_identify(&b) == BTFW_NEEDS && !strcmp(b.files[0], "ibt-hw-37.7.10-fw-1.0.1.2d.d.bseq"));
	old[9] = 1;                     /* one patch is enough */
	fresh(BTFW_INTEL, 0x07dc);
	answer = answer_old;
	CHECK(btfw_identify(&b) == BTFW_RUNNING);
}

static uint8_t reply_byte;
static void answer_bseq(const uint8_t *cmd, uint32_t len)
{
	(void)len;
	complete(btfw_le16(cmd), btfw_le16(cmd) == 0xfc2f ? &reply_byte : (const uint8_t *)"", 1);
}
static int bseq(const uint8_t *f, size_t n, uint8_t reply)
{
	fresh(BTFW_INTEL, 0x07dc);
	answer = answer_old;
	old[9] = 0;
	btfw_identify(&b);
	sent_len = 0;
	file(f, n);
	reply_byte = reply;
	answer = answer_bseq;
	return btfw_load(&b);
}
static void intel_bseq(void)
{
	static const uint8_t f[] = { 1, 0x2f, 0xfc, 1, 0x55, 2, 0x0e, 4, 1, 0x2f, 0xfc, 0 };
	static const uint8_t patch[] = { 1, 0x8e, 0xfc, 1, 0x55, 2, 0x0e, 4, 1, 0x8e, 0xfc, 0 };
	CHECK(bseq(f, sizeof f, 0) == 0 && SENT(0x11, 0xfc, 2, 0, 0) && !SENT(0x11, 0xfc, 2, 0, 1) && !SENT(0x11, 0xfc, 2, 0, 2));
	CHECK(bseq(patch, sizeof patch, 0) == 0 && SENT(0x11, 0xfc, 2, 0, 2) && !SENT(0x11, 0xfc, 2, 0, 1));
	/* another answer than the file's: out again, with a restart that forgets everything */
	CHECK(bseq(f, sizeof f, 1) < 0 && SENT(0x2f, 0xfc, 1, 0x55) && SENT(0x11, 0xfc, 2, 0, 1) && !SENT(0x11, 0xfc, 2, 0, 0));
	/* a file that ends anywhere else: not a byte is sent */
	for (size_t n = 0; n < sizeof f; n++)
		if (n != 5)             /* only the command: a whole file */
			CHECK(bseq(f, n, 0) < 0 && !sent_len);
}

enum { SFI = 644 };
static void answer_sfi(const uint8_t *cmd, uint32_t len)
{
	(void)len;
	if (btfw_le16(cmd) == 0xfc01)
		PUSH(0xff, 1, 2);
	else
		complete(btfw_le16(cmd), "", 1);
}
/* `variant` decides about the header; the body is what follows it */
static size_t sfi(uint8_t *f, uint8_t variant, const uint8_t *body, size_t n)
{
	size_t h = variant >= 0x17 ? 964 : 644;
	memset(f, 0, h);
	f[10] = 1;
	if (variant >= 0x17) {
		f[644] = 6;
		f[654] = 2;
	}
	for (size_t i = 0; i < 644; i++)
		if (i < 8 || i > 11)
			f[i] = (uint8_t)(i * 7 + i / 256);
	memcpy(f + h, body, n);
	return h + n;
}
static int check(uint8_t variant, uint8_t sbe, const uint8_t *body, size_t n, uint32_t *boot)
{
	uint8_t f[4096];
	uint32_t at;
	fresh(BTFW_INTEL, 0x32);
	b.hw_variant = variant;
	b.sbe_type = sbe;
	size_t l = sfi(f, variant, body, n);
	file(f, l);
	return btfw_intel_check(&b, file_data, file_len, &at, boot);
}
static void intel_sfi(void)
{
	static const uint8_t body[] = { 0x8e, 0xfc, 1, 5, 0x0e, 0xfc, 5, 0x78, 0x56, 0x34, 0x12, 9 };
	static const uint8_t no_boot[] = { 0x8e, 0xfc, 1, 5 };
	static const uint8_t short_boot[] = { 0x0e, 0xfc, 5, 0x78, 0x56, 0x34, 0x12, 9, 0x0e, 0xfc, 3, 1, 2, 3 };
	uint32_t boot = 0;
	CHECK(check(0x11, 0, body, sizeof body, &boot) == 0 && boot == 0x12345678);
	CHECK(check(0x17, 0, body, sizeof body, &boot) == 0);
	CHECK(check(0x17, 1, body, sizeof body, &boot) == 0);
	CHECK(check(0x11, 1, body, sizeof body, &boot) < 0);
	CHECK(check(0x15, 0, body, sizeof body, &boot) < 0);
	CHECK(check(0x11, 0, body, sizeof body - 1, &boot) < 0);
	boot = 0xaa;
	CHECK(check(0x11, 0, no_boot, sizeof no_boot, &boot) < 0);
	CHECK(check(0x11, 0, short_boot, sizeof short_boot, &boot) == 0 && boot == 0x12345678);

	/* a whole download. The word that all has arrived comes with one the chip says by itself in front of it */
	for (int slow = 0; slow < 2; slow++) {
		CHECK(check(0x11, 0, body, sizeof body, &boot) == 0);
		b.kind = 2;
		b.nfiles = 1;
		answer = answer_sfi;
		PUSH(0xff, 1, 0x0a);
		PUSH(0xff, 1, 0x06);
		if (slow)               /* "started" does not come: the answer to the command is another event of the maker's */
			PUSH(0xff, 1, 0x0b);
		int r = btfw_load(&b);
		CHECK(r == 0 && SENT(0x01, 0xfc, 8, 0, 0, 0, 1, 0x78, 0x56, 0x34, 0x12));
	}
	CHECK(check(0x11, 0, body, sizeof body, &boot) == 0);   /* never "started" */
	b.kind = 2;
	b.nfiles = 1;
	PUSH(0xff, 1, 0x06);
	PUSH(0xff, 1, 0x0b);
	CHECK(btfw_load(&b) < 0);
	CHECK(check(0x11, 0, body, sizeof body, &boot) == 0);   /* a piece refused: nothing after it */
	b.kind = 2;
	b.nfiles = 1;
	answer = answer_sfi;
	bulk_status = 0x12;
	PUSH(0xff, 1, 0x06);
	CHECK(btfw_load(&b) < 0 && bulk_len == 2 + 4 + 128 && !sent_len);
}

/* the settings, which go through the same file op: here the "firmware" is not looked at any more */
static const uint8_t *ddc;
static size_t ddc_len;
static uint8_t *ddc_copy;
static bool two_files(void *c, const char *n, const uint8_t **d, size_t *len)
{
	if (!strstr(n, ".ddc"))
		return op_file(c, n, d, len);
	free(ddc_copy);
	ddc_copy = malloc(ddc_len ? ddc_len : 1);
	memcpy(ddc_copy, ddc, ddc_len);
	*d = ddc_copy;
	*len = ddc_len;
	return true;
}
static void intel_ddc(void)
{
	static const uint8_t body[] = { 0x0e, 0xfc, 4, 1, 0, 0, 0 };
	static const uint8_t good[] = { 2, 0xa, 0xb, 1, 0xc }, cut[] = { 2, 0xa, 0xb, 3, 0xc, 0xd };
	uint32_t boot;
	struct btfw_ops o = ops;
	o.file = two_files;
	for (int i = 0; i < 2; i++) {
		CHECK(check(0x11, 0, body, sizeof body, &boot) == 0);
		b.ops = &o;
		b.kind = 2;
		b.nfiles = 2;
		strcpy(b.files[1], "x.ddc");
		ddc = i ? cut : good;
		ddc_len = i ? sizeof cut : sizeof good;
		answer = answer_sfi;
		PUSH(0xff, 1, 0x06);
		CHECK(btfw_load(&b) == 0 && SENT(0x8b, 0xfc, 3, 2, 0xa, 0xb));
		CHECK(SENT(0x8b, 0xfc, 2, 1, 0xc) == !i && !!strstr(said, "settings") == i);
		CHECK(SENT(0x52, 0xfc, 8, 0x87, 0x0c, 0, 0, 0, 0, 0, 0));
	}
	free(ddc_copy);
	ddc_copy = 0;
}

/* ---- Realtek ---- */
static uint8_t local[9] = { 0, 0x0a, 0x0b, 0, 0x0a, 0x5d, 0, 0x61, 0x87 };
static uint8_t key_id, piece_status;
static void answer_rtl(const uint8_t *cmd, uint32_t len)
{
	uint16_t op = btfw_le16(cmd);
	(void)len;
	if (op == 0x1001)
		complete(op, local, 9);
	else if (op == 0xfc6d)
		complete(op, "\0\1", 2);
	else if (op == 0xfc61) {
		uint8_t r[3] = { 0, key_id, 0 };
		complete(op, r, 3);
	} else if (op == 0xfc20) {
		uint8_t r[2] = { cmd[3] & 0x80 ? piece_status : 0, cmd[3] };
		complete(op, r, 2);
	}
}
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static const uint8_t tail_end[4] = { 0x51, 0x04, 0xfd, 0x77 };

/* one patch of n bytes for ROM version 1, said to lie at `at` with `say` bytes */
static size_t v1(uint8_t *f, size_t n, uint32_t at, uint16_t say, uint8_t project)
{
	memcpy(f, "Realtech\1\2\3\4\1\0\2\0", 16);
	f[16] = (uint8_t)say;
	f[17] = (uint8_t)(say >> 8);
	put32(f + 18, at);
	for (size_t i = 0; i < n; i++)
		f[22 + i] = (uint8_t)(i * 5 + i / 200);
	uint8_t *e = f + 22 + n;
	e[0] = project;
	e[1] = 1;
	e[2] = 0;
	memcpy(e + 3, tail_end, 4);
	return 22 + n + 7;
}
static int rtl(const uint8_t *f, size_t n)
{
	fresh(BTFW_REALTEK, 1);
	missing = "rtl8761bu_config.bin";
	answer = answer_rtl;
	CHECK(btfw_identify(&b) == BTFW_NEEDS && b.nfiles == 1);
	file(f, n);
	sent_len = 0;
	return btfw_load(&b);
}
/* what went over, without the numbers of the pieces */
static size_t arrived(uint8_t *out, unsigned *pieces)
{
	size_t n = 0;
	*pieces = 0;
	for (size_t i = 0; i < sent_len; i += 2u + btfw_le16(sent + i)) {
		const uint8_t *c = sent + i + 2;
		if (btfw_le16(c) != 0xfc20)
			continue;
		++*pieces;
		memcpy(out + n, c + 4, c[2] - 1u);
		n += c[2] - 1u;
	}
	return n;
}

static void realtek_v1(void)
{
	static uint8_t f[80000], got[80000];
	unsigned pieces;
	static const size_t sizes[] = { 4, 5, 251, 252, 253, 504, 505, 40000 };
	for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
		size_t n = sizes[i], l = v1(f, n, 22, (uint16_t)n, 14);
		CHECK(rtl(f, l) == 0);
		CHECK(arrived(got, &pieces) == n && pieces == n / 252 + 1);     /* the last one may be empty */
		CHECK(!memcmp(got, f + 22, n - 4) && !memcmp(got + n - 4, "\1\2\3\4", 4));
	}
	CHECK(rtl(f, v1(f, 100, 22, 3, 14)) < 0);               /* no room for the version */
	CHECK(rtl(f, v1(f, 100, 22 + 107 - 99, 100, 14)) < 0);  /* over the end by one */
	CHECK(rtl(f, v1(f, 100, 22 + 108, 4, 14)) < 0);         /* begins behind it */
	CHECK(rtl(f, v1(f, 100, 0xfffffff0, 100, 14)) < 0);
	CHECK(rtl(f, v1(f, 100, 22, 100, 1)) < 0);              /* a file for the 8723B */
	CHECK(!SENT(0x20, 0xfc, 5, 0x80));
	size_t l = v1(f, 100, 22, 100, 14);
	f[l - 5] = 5;
	f[l - 6] = 200;                                         /* the project's length reaches in front of the header */
	CHECK(rtl(f, l) < 0);
	l = v1(f, 0, 22, 100, 14);                              /* more patches than there are places for their list */
	f[12] = f[13] = 0xff;
	CHECK(rtl(f, l) < 0);
	piece_status = 1;
	CHECK(rtl(f, v1(f, 100, 22, 100, 14)) < 0);
	piece_status = 0;
}

static size_t section(uint8_t *f, uint32_t what, const uint8_t *subs, unsigned nsubs)
{
	/* subs: eco, priority, length, first byte */
	uint8_t *p = f + 8;
	p[0] = (uint8_t)nsubs;
	p[1] = p[2] = p[3] = 0;
	p += 4;
	for (unsigned i = 0; i < nsubs; i++, subs += 4) {
		p[0] = subs[0];
		p[1] = subs[1];
		p[2] = p[3] = 0;
		put32(p + 4, subs[2]);
		for (unsigned k = 0; k < subs[2]; k++)
			p[8 + k] = (uint8_t)(subs[3] + k);
		p += 8 + subs[2];
	}
	put32(f, what);
	put32(f + 4, (uint32_t)(p - f - 8));
	return (size_t)(p - f);
}
static size_t v2(uint8_t *f, const uint8_t *body, size_t n, unsigned sections)
{
	memcpy(f, "RTBTCore\1\2\3\4\5\6\7\10", 16);
	put32(f + 16, sections);
	memcpy(f + 20, body, n);
	f += 20 + n;
	f[0] = 14;
	f[1] = 1;
	f[2] = 0;
	memcpy(f + 3, tail_end, 4);
	return 20 + n + 7;
}
static void realtek_v2(void)
{
	uint8_t s[400], f[500], got[500];
	unsigned pieces;
	/* ROM version 1 is eco 2. By priority, among equal ones the last first; kind 2 counts as well, kind 3 does not */
	size_t n = section(s, 1, (const uint8_t[]){ 2, 9, 2, 0x10, 2, 1, 3, 0x20, 1, 0, 4, 0x30, 2, 1, 1, 0x40 }, 4);
	n += section(s + n, 3, (const uint8_t[]){ 2, 0, 2, 0x50 }, 1);
	n += section(s + n, 2, (const uint8_t[]){ 2, 0, 2, 0x60 }, 1);
	key_id = 0;
	CHECK(rtl(f, v2(f, s, n, 3)) == 0);
	CHECK(arrived(got, &pieces) == 8 && !memcmp(got, "\x60\x61\x40\x20\x21\x22\x10\x11", 8));
	key_id = 1;
	CHECK(rtl(f, v2(f, s, n, 3)) < 0 && arrived(got, &pieces) == 0 && strstr(said, "signed"));
	key_id = 0;
	/* lengths that go over the end: what came before counts, as with FreeBSD */
	n = section(s, 1, (const uint8_t[]){ 2, 0, 2, 0x10, 2, 0, 2, 0x20 }, 2);
	put32(s + 8 + 4 + 10 + 4, 3);
	CHECK(rtl(f, v2(f, s, n, 1)) == 0 && arrived(got, &pieces) == 2 && got[0] == 0x10);
	n = section(s, 1, (const uint8_t[]){ 2, 0, 2, 0x10 }, 1);
	put32(s + 4, 15);
	CHECK(rtl(f, v2(f, s, n, 1)) < 0);
	put32(s + 4, 3);
	CHECK(rtl(f, v2(f, s, n, 1)) < 0);
	CHECK(rtl(f, v2(f, s, 0, 0xffffffff)) < 0);
}

static void realtek_identify(void)
{
	static const uint8_t c8822b[9] = { 0, 7, 0x0b, 0, 7, 0x5d, 0, 0x22, 0x88 };
	uint8_t keep[9];
	memcpy(keep, local, 9);
	memcpy(local, c8822b, 9);
	fresh(BTFW_REALTEK, 1);
	answer = answer_rtl;
	CHECK(btfw_identify(&b) == BTFW_NEEDS && b.nfiles == 2);
	fresh(BTFW_REALTEK, 1);         /* this one needs its settings */
	answer = answer_rtl;
	missing = "rtl8822b_config.bin";
	CHECK(btfw_identify(&b) == BTFW_RUNNING);
	local[7]++;
	fresh(BTFW_REALTEK, 1);
	answer = answer_rtl;
	CHECK(btfw_identify(&b) == BTFW_RUNNING && strstr(said, "nothing to load"));
	memcpy(local, keep, 9);
}

int main(void)
{
	events();
	intel_identify();
	intel_bseq();
	intel_sfi();
	intel_ddc();
	realtek_v1();
	realtek_v2();
	realtek_identify();
	CHECK(balance == 0);
	free(file_data);
	printf("%s: by hand, %d checks, %d failed\n", fails ? "FAILED" : "ok", checks, fails);
	return fails != 0;
}
