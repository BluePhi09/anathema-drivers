/* SPDX-License-Identifier: BSD-2-Clause */
/* MediaTek against the model: test_mtk [DIR of the real files]. Without DIR a file made by hand. */
#include "../btfw.h"
#include "model.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct model m;
static struct btfw b;
static uint8_t *file;
static size_t file_len;
static int fails, checks;
static char said[8192];
static bool have = true;

static int op_control(void *c, const uint8_t *d, uint32_t n, uint32_t ms) { (void)c; (void)ms; return model_control(&m, d, n); }
static int op_event(void *c, uint8_t *d, uint32_t n, uint32_t ms) { (void)c; int r = model_event(&m, d, n, ms); return r == M_TIMEOUT ? BTFW_TIMEOUT : r; }
static int op_out(void *c, const uint8_t *d, uint32_t n, uint32_t ms) { (void)c; (void)ms; return model_bulk_out(&m, d, n); }
static int op_in(void *c, uint8_t *d, uint32_t n, uint32_t ms) { (void)c; return model_bulk_in(&m, d, n, ms); }
static int op_setup(void *c, uint8_t t, uint8_t r, uint16_t v, uint16_t i, uint8_t *d, uint32_t n, uint32_t ms) { (void)c; (void)ms; return model_setup(&m, t, r, v, i, d, n); }
static uint64_t op_now(void *c) { (void)c; return m.now; }
static void op_sleep(void *c, uint32_t ms) { (void)c; m.now += ms; }
static bool op_known(void *c, const char *n) { (void)c; (void)n; return have; }
static bool op_file(void *c, const char *n, const uint8_t **d, size_t *len) { (void)c; (void)n; *d = file; *len = file_len; return file; }
static void *op_alloc(size_t n) { return malloc(n); }
static void op_release(void *p, size_t n) { (void)n; free(p); }
static void op_say(void *c, const char *t) { (void)c; size_t n = strlen(said); snprintf(said + n, sizeof said - n, "%s\n", t); }
static const struct btfw_ops ops = { .control = op_control, .event = op_event, .bulk_out = op_out, .bulk_in = op_in, .setup = op_setup,
	.now_ms = op_now, .sleep = op_sleep, .known = op_known, .file = op_file, .alloc = op_alloc, .release = op_release, .say = op_say };

static const struct chip { const char *id, *version, *flavor, *name; } chips[] = {
	{ "0x7961", "0x1", "0", "BT_RAM_CODE_MT7961_1_2_hdr.bin" }, { "0x7961", "0x1", "0x80", "BT_RAM_CODE_MT7961_1a_2_hdr.bin" },
	{ "0x7922", "0x0", "0", "BT_RAM_CODE_MT7922_1_1_hdr.bin" }, { "0x7925", "0x0", "0", "BT_RAM_CODE_MT7925_1_1_hdr.bin" },
};
static const struct chip *chip;
#define CHECK(x) do { checks++; if (!(x)) { if (fails++ < 30) printf("FAIL %s:%d %s\n  %s | %s\n", chip->name, __LINE__, #x, m.violation, said); } } while (0)

static void start(void)
{
	model_init(&m);
	model_set(&m, "kind", "mtk");
	model_set(&m, "chip", chip->id);
	model_set(&m, "revision", chip->version);
	model_set(&m, "flavor", chip->flavor);
	m.fw = file;
	m.fw_len = file_len;
	said[0] = 0;
}
static enum btfw_state identify(void) { btfw_init(&b, &ops, 0, BTFW_MEDIATEK, 0x7961); return btfw_identify(&b); }
static int load(void) { return identify() == BTFW_NEEDS ? btfw_load(&b) : 99; }
static void put(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void by_hand(void)
{
	static const uint32_t size[4] = { 1, 250, 0, 777 };
	uint32_t at = 96 + 4 * 64;
	file_len = at + 1028;
	file = calloc(1, file_len);
	put(file + 44, 4);
	for (int i = 0; i < 4; i++) {
		uint8_t *s = file + 96 + 64 * i;
		put(s + 4, at);
		put(s + 12, 0x900000 + (uint32_t)i * 0x1000);
		put(s + 16, size[i]);
		at += size[i];
	}
	for (size_t i = 96 + 4 * 64; i < file_len; i++)
		file[i] = (uint8_t)(i * 7);
}

static void one(void)
{
	start();
	m.gone = 1 << 30;               /* so that it counts transfers */
	CHECK(identify() == BTFW_NEEDS && b.nfiles == 1 && !strcmp(b.files[0], chip->name));
	CHECK(btfw_load(&b) == 0 && m.running && m.enabled && !m.violation[0] && !m.resets);
	unsigned answers = m.answers, transfers = m.transfers, pulled = 0;
	CHECK(answers > 4 && transfers > 2 * answers);
	CHECK(load() == 0 && b.sent == 0 && m.enabled && !m.violation[0]);      /* warm: nothing sent twice */

	start(); m.empty = 3; m.busy = 5;
	CHECK(load() == 0 && m.enabled && !m.violation[0]);
	start(); m.busy = 1000;
	CHECK(load() < 0 && !m.enabled && !m.violation[0]);
	start(); m.stubborn = true;             /* takes everything and stays off: not to be handed over */
	CHECK(load() < 0 && !m.enabled && !m.violation[0] && strstr(said, "not on"));
	for (unsigned i = 1; i <= 3; i++) {
		start(); m.liar = i;            /* on, whatever it says; nothing is asked if it says so */
		CHECK(load() == 0 && m.enabled && !m.violation[0] && !strstr(said, "not on") == (i == 3));
	}
	have = false; start();
	CHECK(identify() == BTFW_REFUSED && !m.answers);
	have = true;
	static const char *const odd[][2] = { { "0x6639", "0" }, { "0x7935", "0" }, { "0", "0" }, { "0xffffffff", "0xffffffff" }, { "0x7961", "0x7" }, { "0x7961", "0" }, { "0x7925", "0x1" } };
	for (unsigned i = 0; i < sizeof odd / sizeof *odd; i++) {
		start();
		model_set(&m, "chip", odd[i][0]);
		model_set(&m, "revision", odd[i][1]);
		CHECK(identify() == BTFW_REFUSED && !m.answers && said[0]);
	}
	/* each answer once lost, wrong, cut short; then pulled out at each transfer (many: a sample) */
	for (unsigned n = 1; n <= answers; n += answers > 200 && n > 20 && n + 40 < answers ? 37 : 1)
		for (int f = 0; f < 3; f++) {
			start();
			*(f == 0 ? &m.lose : f == 1 ? &m.bad : &m.junk) = (int)n;
			CHECK(load() < 0 && !m.violation[0] && m.resets == 1 && m.now < 10000);
			m.lose = m.bad = m.junk = 0;
			CHECK(load() == 0 && m.enabled && !m.violation[0]);     /* and the next try works */
		}
	for (unsigned n = 1; n <= transfers; n += transfers > 200 && n > 20 && n + 60 < transfers ? 41 : 1) {
		pulled++;
		start();
		m.gone = (int)n;
		int r = load();
		/* only at the last one, the answer to "on", is it on already */
		CHECK(r && m.enabled == (n == transfers) && !m.violation[0] && m.now < 10000);
	}
	CHECK(pulled > 20);
	/* damaged files: never a read outside (the sanitizer sees it), never a byte to the chip from a file that is cut */
	uint8_t *whole = file;
	size_t len = file_len;
	for (size_t n = 0; n < len; n += n < 400 ? 1 : 1 + len / 97) {
		start();
		file = malloc(n ? n : 1);
		memcpy(file, whole, n);
		file_len = n;
		CHECK(load() < 0 && !m.answers && !m.enabled);
		free(file);
	}
	static const uint32_t evil[] = { 0, 1, 65, 0x7fffffff, 0x80000000, 0xffffffff, 0xffffff00 };
	for (int f = 0; f < 3; f++)
		for (unsigned i = 0; i < sizeof evil / sizeof *evil; i++) {
			file = malloc(len);
			memcpy(file, whole, len);
			file_len = len;
			put(file + (f == 0 ? 44 : f == 1 ? 96 + 4 : 96 + 16), evil[i]);
			start();
			m.fw = whole;           /* the chip wants the right one */
			identify();
			int n = btfw_mtk_check(&b, file, len);
			CHECK(evil[i] < 0x7fffffff || n < 0);
			free(file);
		}
	file_len = 96 + 65 * 64 + 1;
	file = calloc(1, file_len);
	for (int i = 0; i < 65; i++) {
		put(file + 96 + 64 * i + 4, (uint32_t)file_len - 1);
		put(file + 96 + 64 * i + 16, 1);
	}
	put(file + 44, 64);
	CHECK(btfw_mtk_check(&b, file, file_len) == 64);
	put(file + 44, 65);
	CHECK(btfw_mtk_check(&b, file, file_len) < 0);
	free(file);
	file = whole;
	file_len = len;
}

int main(int argc, char **argv)
{
	unsigned kinds = 0;
	for (unsigned i = 0; i < sizeof chips / sizeof *chips; i++) {
		chip = &chips[i];
		if (argc > 1) {
			char p[600];
			snprintf(p, sizeof p, "%s/%s", argv[1], chip->name);
			FILE *f = fopen(p, "rb");
			if (!f) {
				printf("no %s\n", p);
				return 1;
			}
			file = malloc(4 << 20);
			file_len = fread(file, 1, 4 << 20, f);
			file = realloc(file, file_len);
			fclose(f);
		} else
			by_hand();
		one();
		printf("%s: %zu bytes, %u parts\n", chip->name, file_len, btfw_le32(file + 44));
		free(file);
		kinds++;
	}
	printf("mediatek: %u chips, %d checks, %d failed\n", kinds, checks, fails);
	return fails != 0;
}
