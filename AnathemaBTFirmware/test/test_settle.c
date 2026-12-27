/* btfw_settle(): whoever reads after it must begin at the beginning of an event, whatever the chip was doing. A chip made by hand: packets of 16 bytes */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../btfw.h"

static int fails, checks;
#define IS(a, b) do { long a_ = (long)(a), b_ = (long)(b); checks++; if (a_ != b_) { fails++; printf("%s:%d %s: %ld instead of %ld\n", what, __LINE__, #a, a_, b_); } } while (0)

static const char *what;
static struct { uint8_t d[16]; int n; } q[4096];
static unsigned head, tail;
static uint64_t now;
static bool searching;                  /* goes on telling of results until it is reset */
static int lost, refuse, broken, answer_status, resets, commands;

static void tell(const uint8_t *e, int n)
{
	for (int i = 0; i < n; i += 16) {
		int k = n - i < 16 ? n - i : 16;
		memcpy(q[tail % 4096].d, e + i, (size_t)k);
		q[tail++ % 4096].n = k;
	}
}
static bool small;                      /* results of one packet: a reader never loses its step */
static void result(void)
{
	if (small) { static const uint8_t one[9] = { 0xff, 7 }; tell(one, 9); return; }
	uint8_t e[2 + 43] = { 0x3e, 43, 2 };
	for (int i = 3; i < 45; i++)
		e[i] = (uint8_t)rand();
	tell(e, sizeof e);
}
static int control(void *c, const uint8_t *d, uint32_t n, uint32_t ms)
{
	(void)c; (void)ms;
	commands++;
	if (refuse)
		return -1;
	if (n == 3 && d[0] == 3 && d[1] == 0x0c) {
		resets++;
		if (lost > 0) { lost--; return (int)n; }
		searching = false;
		uint8_t e[6] = { 0x0e, 4, 1, 3, 0x0c, (uint8_t)answer_status };
		tell(e, 6);
	} else if (n == 3 && d[0] == 1 && d[1] == 0x10) {
		uint8_t e[14] = { 0x0e, 12, 1, 1, 0x10, 0 };
		tell(e, 14);
	}
	return (int)n;
}
static int event(void *c, uint8_t *d, uint32_t n, uint32_t ms)
{
	(void)c; (void)n;
	if (broken)
		return -1;
	if (head == tail && searching) { now += 10; result(); }
	if (head == tail) { now += ms; return BTFW_TIMEOUT; }
	now += 1;
	int k = q[head % 4096].n;
	memcpy(d, q[head++ % 4096].d, (size_t)k);
	return k;
}
static uint64_t now_ms(void *c) { (void)c; return now; }
static void say(void *c, const char *t) { (void)c; (void)t; }
static const struct btfw_ops ops = { .control = control, .event = event, .now_ms = now_ms, .say = say };

static struct btfw b;
static void fresh(const char *w)
{
	what = w; head = tail = 0; searching = small = false; lost = refuse = broken = answer_status = resets = commands = 0;
	btfw_init(&b, &ops, 0, BTFW_REALTEK, 0x8771);
}
/* like Apple's service: collects bytes, trusts the length at the start, never looks for its way again. Does it see the answer? */
static bool service(void)
{
	uint8_t e[4096], cmd[3] = { 1, 0x10, 0 };
	uint32_t have = 0;
	uint64_t end = now + 10000;
	control(0, cmd, 3, 0);
	while (now < end && have < 2048) {
		int n = event(0, e + have, 16, 1000);
		if (n < 0)
			return false;
		have += (uint32_t)n;
		while (have >= 2 && have >= 2u + e[1]) {
			if (e[0] == 0x0e && e[3] == 1 && e[4] == 0x10)
				return true;
			uint32_t l = 2u + e[1];
			memmove(e, e + l, have -= l);
		}
	}
	return false;
}

int main(void)
{
	int unsettled = 0;
	fresh("a quiet chip");
	IS(btfw_settle(&b), 0); IS(resets, 1); IS(head, tail); IS(service(), true);
	for (int i = 0; i < 300; i++) {
		fresh("cut off in the middle of a search");
		srand((unsigned)i);
		searching = i & 1;
		for (int k = 0; k < 1 + i % 40; k++)
			result();
		head += (unsigned)(1 + i % 2);  /* the rest of an event is what comes first */
		unsigned h = head;
		unsettled += !service();
		head = h; while (tail > h + 3) tail--;
		searching = i & 1;
		IS(btfw_settle(&b), 0); IS(head, tail); IS(b.evt_len, 0); IS(service(), true);
	}
	IS(unsettled > 200, true);      /* the fault itself: without it the same service is lost */
	fresh("the first answer gets lost"); lost = 1;
	IS(btfw_settle(&b), 0); IS(resets, 2);
	fresh("the first answer gets lost, search goes on"); lost = 1; searching = true;
	IS(btfw_settle(&b), 0); IS(service(), true);
	fresh("never an answer"); lost = 100; searching = true; now = 0;
	IS(btfw_settle(&b), BTFW_TIMEOUT); IS(now <= 2 * BTFW_CMD_MS + 100, true);
	fresh("never a word"); lost = 100; now = 0;
	IS(btfw_settle(&b), BTFW_TIMEOUT); IS(now <= 2 * BTFW_CMD_MS + 100, true);
	fresh("command refused"); refuse = 1; IS(btfw_settle(&b), -1); IS(commands, 1);
	fresh("pulled out"); broken = 1; IS(btfw_settle(&b), -1); IS(resets, 1);
	fresh("the chip says no"); answer_status = 0x0c; IS(btfw_settle(&b), -1);
	/* looking at a chip that never falls silent and answers nothing must end: start() waits for it */
	fresh("identify, a search without end"); lost = 100; searching = small = true; now = 0;
	struct btfw_ops deaf = ops; deaf.control = 0;
	extern int deaf_control(void *, const uint8_t *, uint32_t, uint32_t); deaf.control = deaf_control; b.ops = &deaf;
	IS(btfw_identify(&b), BTFW_FAILED); IS(now < 30000, true);
	printf("settle: %d checks, %d failed (a service without it lost its way in %d of 300)\n", checks, fails, unsettled);
	return fails != 0;
}
int deaf_control(void *c, const uint8_t *d, uint32_t n, uint32_t ms) { (void)c; (void)d; (void)ms; return (int)n; }
