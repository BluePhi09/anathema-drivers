/* SPDX-License-Identifier: BSD-2-Clause */
/* The core against the model: test_btfw DIR EXPECTED [seed]. EXPECTED: what FreeBSD's own programs did with the same chips
 * (oracle/run.sh), one line per chip. */
#include "../btfw.h"
#include "model.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *dir;
static struct model m;
static int fails, checks;
static char said[4096];
static long balance;
static bool lax;

static struct { char name[64]; uint8_t *data; size_t len; } files[256];
static unsigned nfiles;
/* a damaged copy in place of one file */
static const char *swap_name;
static uint8_t *swap_data;
static size_t swap_len;

static const char *base(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }

static int find(const char *name)
{
	char p[512], iml[64];
	for (unsigned i = 0; i < nfiles; i++)
		if (!strcmp(files[i].name, name))
			return files[i].data ? (int)i : -1;
	unsigned i = nfiles++;
	snprintf(files[i].name, sizeof files[i].name, "%s", name);
	/* our list leaves out what needs an intermediate loader */
	snprintf(iml, sizeof iml, "%.*s-iml.sfi", (int)strcspn(name, "."), name);
	snprintf(p, sizeof p, "%s/%s", dir, iml);
	if (!access(p, R_OK))
		return -1;
	snprintf(p, sizeof p, "%s/%s", dir, name);
	FILE *f = fopen(p, "rb");
	if (!f)
		return -1;
	uint8_t *b = malloc(4 << 20);
	files[i].len = fread(b, 1, 4 << 20, f);
	fclose(f);
	/* exactly as long as it is, so that a read behind it is seen */
	files[i].data = malloc(files[i].len);
	memcpy(files[i].data, b, files[i].len);
	free(b);
	return (int)i;
}

static int op_control(void *c, const uint8_t *d, uint32_t n, uint32_t ms) { (void)c; (void)ms; return model_control(&m, d, n); }
static int op_event(void *c, uint8_t *d, uint32_t n, uint32_t ms) { (void)c; int r = model_event(&m, d, n, ms); return r == M_TIMEOUT ? BTFW_TIMEOUT : r; }
static int op_out(void *c, const uint8_t *d, uint32_t n, uint32_t ms) { (void)c; (void)ms; return model_bulk_out(&m, d, n); }
static int op_in(void *c, uint8_t *d, uint32_t n, uint32_t ms) { (void)c; return model_bulk_in(&m, d, n, ms); }
static uint64_t op_now(void *c) { (void)c; return m.now; }
static bool op_known(void *c, const char *n) { (void)c; return find(n) >= 0; }
static bool op_file(void *c, const char *n, const uint8_t **d, size_t *len)
{
	(void)c;
	if (swap_name && !strcmp(n, swap_name)) {
		*d = swap_data;
		*len = swap_len;
		return true;
	}
	int i = find(n);
	if (i < 0)
		return false;
	*d = files[i].data;
	*len = files[i].len;
	return true;
}
static void *op_alloc(size_t n) { balance += (long)n; return malloc(n); }
static void op_release(void *p, size_t n) { balance -= (long)n; free(p); }
static void op_say(void *c, const char *t)
{
	(void)c;
	size_t n = strlen(said);
	snprintf(said + n, sizeof said - n, "%s\n", t);
}
static const struct btfw_ops ops = { op_control, op_event, op_out, op_in, 0, op_now, 0, op_known, op_file, op_alloc, op_release, op_say };

struct outcome { enum btfw_state state; int loaded; uint64_t ms; };

static struct btfw b;
static char chip[1024];

static void setup(const char *more)
{
	char s[1400], *save = 0;
	snprintf(s, sizeof s, "%s %s", chip, more);
	model_init(&m);
	said[0] = 0;
	for (char *w = strtok_r(s, " ", &save); w; w = strtok_r(0, " ", &save)) {
		char *v = strchr(w, '=');
		if (!v)
			continue;
		*v++ = 0;
		if (!strcmp(w, "file")) {
			int i = find(btfw_real_name(base(v)));
			if (i >= 0 && !lax) {
				m.fw = files[i].data;
				m.fw_len = files[i].len;
			}
		} else if (!model_set(&m, w, v)) {
			fprintf(stderr, "what is %s?\n", w);
			exit(2);
		}
	}
}

static struct outcome go(void)
{
	struct outcome o = { 0 };
	uint64_t t = m.now;
	btfw_init(&b, &ops, 0, m.kind == M_RTL ? BTFW_REALTEK : BTFW_INTEL, m.pid);
	o.state = btfw_identify(&b);
	o.loaded = 1;
	if (o.state == BTFW_NEEDS)
		o.loaded = btfw_load(&b);
	o.ms = m.now - t;
	if (!o.loaded)
		model_usb_reset(&m);
	return o;
}

#define CHECK(x, ...) do { checks++; if (!(x)) { fails++; if (fails < 30) { printf("FAIL %s:%d %s | ", chip, __LINE__, #x); \
	printf(__VA_ARGS__); printf("\n  %s | %s\n", m.violation, said); } } } while (0)

struct expected { bool running; unsigned long long trace; unsigned traced, resets; };

static void same(struct outcome o, const struct expected *e, const char *how)
{
	CHECK(!m.violation[0], "%s", how);
	CHECK(!balance, "%s: %ld bytes kept", how, balance);
	CHECK((o.loaded == 0) == (e->resets == 1), "%s: loaded %d", how, o.loaded);
	CHECK(m.running == e->running && m.trace == e->trace && m.traced == e->traced, "%s: running %d, %u transfers, FreeBSD %d, %u", how,
	    m.running, m.traced, e->running, e->traced);
}

static void one_chip(const struct expected *e)
{
	static const char *ways[] = { "", "packet=1", "packet=16", "packet=64 delay=3", "stray=1", "stray=1 packet=16 delay=1900" };
	char s[64];
	struct outcome o;
	if (!e->resets) {               /* FreeBSD has nothing for it either */
		setup("");
		o = go();
		CHECK(o.loaded != 0 && !m.running && !m.traced && !m.violation[0] && !balance, "loaded something FreeBSD does not");
		return;
	}
	for (unsigned i = 0; i < sizeof ways / sizeof ways[0]; i++) {
		if (strstr(chip, "kind=7260") && strstr(ways[i], "stray"))
			continue;       /* the files tell every event, nothing else may come */
		setup(ways[i]);
		same(go(), e, ways[i]);
	}
	/* a second time: nothing to do, or, where nothing changed, the same once more */
	o.state = btfw_identify(&b);
	CHECK(o.state == (e->running ? BTFW_RUNNING : BTFW_NEEDS), "again: %d", o.state);

	/* one thing goes wrong, early, late and in between */
	setup("");
	go();
	unsigned n = m.answers;
	static const char *faults[] = { "lose", "bad", "junk", "gone" };
	for (unsigned f = 0; f < 4; f++) {
		for (unsigned at = 1; at <= n; at += at < 14 || at + 14 > n ? 1 : n / 9 + 1) {
			snprintf(s, sizeof s, "%s=%u", faults[f], at);
			setup(s);
			o = go();
			CHECK(!m.violation[0] && !balance, "%s", s);
			CHECK(o.loaded || m.running == e->running, "%s: says loaded, is not", s);
			CHECK(o.ms < 30000, "%s: %llu ms", s, (unsigned long long)o.ms);
			CHECK(at > 1 || f == 3 || o.state == BTFW_NEEDS, "%s: given up after one answer", s);
			if (o.loaded == 0 || m.running)
				continue;
			/* and once more after a USB reset, without the fault */
			model_usb_reset(&m);
			m.lose = m.bad = m.junk = m.gone = 0;
			m.trace = m.traced = 0;
			o = go();
			CHECK(o.loaded == 0 && m.running == e->running && !m.violation[0] && m.trace == e->trace, "after %s: %d", s, o.loaded);
		}
	}
	setup("delay=2500");
	o = go();
	CHECK(o.state == BTFW_FAILED && !m.traced, "too slow: %d", o.state);
	setup("running=1");
	o = go();
	CHECK(o.state == BTFW_RUNNING && !m.traced && !m.violation[0], "running already: %d", o.state);
}

static void damaged(void)
{
	/* only that it comes back, touches nothing outside and keeps nothing: asan and the counts tell */
	setup("");
	btfw_init(&b, &ops, 0, m.kind == M_RTL ? BTFW_REALTEK : BTFW_INTEL, m.pid);
	if (btfw_identify(&b) != BTFW_NEEDS)
		return;
	int f = find(b.files[0]);
	char name[BTFW_NAME_MAX];
	strcpy(name, b.files[0]);
	for (int i = 0; i < 60; i++) {
		size_t len = files[f].len;
		bool cut = i % 3 == 0;
		if (cut)
			len = i < 30 ? (size_t)rand() % (len < 2000 ? len : 2000) : (size_t)rand() % len;
		swap_data = malloc(len ? len : 1);
		swap_len = len;
		memcpy(swap_data, files[f].data, len);
		for (int k = rand() % 6; !cut && k >= 0; k--) {
			size_t at = rand() % 2 ? (size_t)rand() % len : (size_t)rand() % (len < 1100 ? len : 1100);
			if (rand() % 4 == 0)
				at = len - 1 - (size_t)rand() % 12;
			swap_data[at] = rand() % 3 ? (uint8_t)rand() : 0xff;
		}
		swap_name = name;
		setup("");
		struct outcome o = go();
		CHECK(!balance, "damaged %s: %ld bytes kept", name, balance);
		CHECK(o.ms < 60000, "damaged");
		if (cut && len && m.kind != M_7260 && m.kind != M_RTL && len > 900) {
			/* cut inside a command, or before the address it starts at: not a byte may have gone out */
			uint32_t body, boot;
			CHECK(btfw_intel_check(&b, swap_data, len, &body, &boot) == 0 || !m.traced, "%u pieces of a bad file sent", m.traced);
		}
		swap_name = 0;
		free(swap_data);
	}
}

static void refused(const char *what, enum btfw_state want, const char *word)
{
	snprintf(chip, sizeof chip, "%s", what);
	setup("");
	struct outcome o = go();
	CHECK(o.state == want, "state %d", o.state);
	CHECK(o.loaded != 0 && !m.traced && !m.violation[0] && !balance, "sent something");
	CHECK(strstr(said, word), "no word about '%s'", word);
}

int main(int argc, char **argv)
{
	char line[1400], maker[16], run[16], why[200];
	struct expected e;
	if (argc < 3)
		return 2;
	dir = argv[1];
	srand(argc > 3 ? (unsigned)atoi(argv[3]) : 1);
	FILE *f = fopen(argv[2], "r");
	int chips = 0;
	while (f && fgets(line, sizeof line, f)) {
		char *r = strstr(line, " RESULT ");
		if (!r || sscanf(line, "%15s", maker) != 1)
			continue;
		*r = 0;
		if (sscanf(r + 8, "%15s %llx %u resets=%u %199s", run, &e.trace, &e.traced, &e.resets, why) != 5 || strcmp(why, "ok")) {
			printf("cannot use: %s\n", r + 8);
			return 2;
		}
		e.running = !strcmp(run, "running");
		snprintf(chip, sizeof chip, "%s", line + strlen(maker) + 1);
		if (strstr(chip, "lmp=0x1200"))
			continue;       /* below */
		one_chip(&e);
		lax = true;
		if (e.resets)
			damaged();
		lax = false;
		chips++;
	}
	CHECK(chips > 120, "%d chips", chips);

#define TLV "kind=tlv vid=0x8087 pid=0x0032 cnvi_top=0x400 cnvr_top=0x410 cnvi_bt=0x173700 "
	refused(TLV "cce=1", BTFW_REFUSED, "not supported");
	refused(TLV "sbe=2", BTFW_REFUSED, "not supported");
	refused("kind=tlv vid=0x8087 pid=0x0036 cnvi_top=0x2000a20 cnvr_top=0x1000a10 cnvi_bt=0x1d3700", BTFW_REFUSED, "ibt-02a2-01a1.sfi");
	refused("kind=tlv vid=0x8087 pid=0x0036 cnvi_top=0x400 cnvr_top=0x410 cnvi_bt=0x173800", BTFW_REFUSED, "platform 38");
	refused("kind=8260 vid=0x8087 pid=0x0a2b version=00370b01060100000000 revid=77", BTFW_REFUSED, "ibt-11-77.sfi");
	refused("kind=8260 vid=0x8087 pid=0x0a2b version=00370b01060100000000 revid=5 cce=1", BTFW_REFUSED, "another way");
	refused("kind=8260 vid=0x8087 pid=0x0a2b version=00370b01050100000000 revid=5", BTFW_REFUSED, "state 05");
	refused("kind=8260 vid=0x8087 pid=0x0a2b version=00373001060100000000 revid=5", BTFW_REFUSED, "controller 30");
	refused("kind=rtl vid=0x0bda pid=0x8771 lmp=0x8922 hci_rev=0xa hci_ver=0xc rom=0 key=3", BTFW_NEEDS, "key 3");
	refused("kind=rtl vid=0x0bda pid=0x8771 lmp=0x8761 hci_rev=0xb hci_ver=0xb rom=1", BTFW_RUNNING, "nothing to load");
	refused("kind=rtl vid=0x0bda pid=0x8771 lmp=0x8761 hci_rev=0xb hci_ver=0xa rom=9", BTFW_NEEDS, "nothing for this controller");

	/* 8723A: its file has no header. FreeBSD means to send it as it is, and never does (a flag with the value 0) */
	snprintf(chip, sizeof chip, "kind=rtl vid=0x0bda pid=0x8723 lmp=0x1200 hci_rev=0xb hci_ver=6 rom=0");
	setup("");
	struct outcome o = go();
	int i = find("rtl8723a_fw.bin");
	CHECK(i >= 0 && !o.loaded && m.running && m.pieces == files[i].len / 252 + 1, "8723A: %d", o.loaded);

	/* takes everything and is the same afterwards: the caller has to notice */
	snprintf(chip, sizeof chip, "%s", TLV "stubborn=1");
	int k = find(btfw_real_name("ibt-0040-0041.sfi"));
	setup("");
	m.fw = files[k].data;
	m.fw_len = files[k].len;
	o = go();
	CHECK(o.loaded == 0 && btfw_identify(&b) == BTFW_NEEDS, "stubborn");
	printf("%s: %d chips, %d checks, %d failed\n", fails ? "FAILED" : "ok", chips, checks, fails);
	return fails != 0;
}
