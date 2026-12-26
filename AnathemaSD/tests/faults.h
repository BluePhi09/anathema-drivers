// SPDX-License-Identifier: MIT
// What a missing, slow, frozen or mad controller shows the driver, laid over the strict pretend ones of test_sd.cpp and test_rtsx.cpp.
// While `lax` is set, a broken rule of theirs doesn't end the test: on wrong values anything can be asked, and the request is lost.
// Included twice: first (FAULTS_FIRST) before the pretend controller, then after its Bench.
#ifdef FAULTS_FIRST
#undef FAULTS_FIRST
#include <map>
static bool lax, inside;
static uint64_t hurry;
#define NEED(c) do { if (!(c)) { if (inside) { if (getenv("V")) printf("asked wrongly, line %d: %s\n", __LINE__, #c); throw 1; } printf("FAIL %s: line %d: %s\n", test, __LINE__, #c); exit(1); } } while (0)
#define sdRead mockRead
#define sdWrite mockWrite
#define sdDelay mockDelay
#define sdSleep mockSleep
#define sdWaitIrq mockWaitIrq
#else
#undef sdRead
#undef sdWrite
#undef sdDelay
#undef sdSleep
#undef sdWaitIrq
enum Odd { NONE, ONES, ZERO, FROZEN, DEAF, RANDOM };
static Odd odd;
static uint64_t onesAt = ~0ULL;                                         // from then on
static int once;                                                        // so many reads give ones, then it's over
static uint32_t often, seed = 1;                                        // per cent
static std::map<uint32_t, uint32_t> last;
static sd_os *giver;
static uint8_t *listMemory; static size_t listBytes;
static uint32_t rnd() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static void lost(sd_os *o);                                             // the pretend controller gives the request up
template <class F> static void in(F f, sd_os *o = NULL) { inside = lax; try { f(); } catch (int) { if (o) lost(o); } inside = false; }
bool sdHurry(struct sd_os *) { return hurry && now > hurry; }
void sdDelay(uint32_t us) { in([&] { mockDelay(us); }, giver); }
void sdSleep(uint32_t ms) { in([&] { mockSleep(ms); }, giver); }
void sdWaitIrq(struct sd_os *o, uint32_t ms) { uint64_t t = now; in([&] { mockWaitIrq(o, ms); }, o); if (now == t) now++; }
uint32_t sdRead(struct sd_os *o, uint32_t reg, int n) {
	uint32_t all = 0xffffffffU >> (32 - 8 * n), v = 0;
	if (now >= onesAt) odd = ONES;
	if (once) { once--; return all; }
	if (odd == ONES) return all;
	if (odd == ZERO) return 0;
	if (odd == FROZEN && last.count(reg)) return last[reg];
	in([&] { v = mockRead(o, reg, n); }, o);
	if (odd == RANDOM && rnd() % 100 < often) {
		v = rnd() & all;
		if (listMemory) listMemory[rnd() % listBytes] = (uint8_t)rnd();
	}
	return last[reg] = v;
}
void sdWrite(struct sd_os *o, uint32_t reg, int n, uint32_t v) {
	if (odd == ONES || odd == ZERO || odd == FROZEN || odd == DEAF) return;
	in([&] { mockWrite(o, reg, n, v); }, o);
}

static void restart(sd_os *o);                                          // the pretend controller after its power was off, the card still in

struct Slot : Bench {                                                   // AnathemaSD.cpp's look(), without macOS
	SDAlive alive; bool online = false; int again = 0;
	Slot() { odd = NONE; lax = false; hurry = 0; last.clear(); alive.init(); giver = &o; }
	SDAlive::State look() {
		SDAlive::State s = alive.look(&h);
		if (s != SDAlive::UP) online = false;
		if (s == SDAlive::AGAIN) again++;
		if (s != SDAlive::DOWN) {
			if (h.cardChanged() || !h.present()) online = false;
			for (int i = 0; i < 2 && !online && h.present(); i++) {
				int e = c.identify(); if (getenv("V")) printf("identify %d\n", e);
				if (!e) online = true;
				else if (!i && h.start()) { alive.lost(); break; }
			}
		}
		now += 500000;
		return s;
	}
	void well(int looks, bool all = true) { odd = NONE; for (int i = 0; i < looks && !online; i++) look(); NEED(online); lax = false; if (all) sweep(); else { for (int w = 0; w < 2; w++) NEED(c.transfer(w, 70, 9) == 0); NEED(!memcmp(buf.data(), &o.mem[70 * 512], 9 * 512)); } }
};
#define S(name) test = name; for (Slot *B = new Slot; B; delete B, B = nullptr, printf("ok   %s\n", name))

static void faults() {
	S("the controller is gone and comes back without its state") { NEED(B->up() == 0); B->online = true; for (int i = 0; i < 25; i++) NEED(B->look() == SDAlive::UP && B->online);
		said = 0; odd = ONES; uint64_t t = now; for (int i = 0; i < 500; i++) NEED(B->look() == SDAlive::DOWN && !B->online); NEED(!said && now - t < 251000000);
		restart(&B->o); B->well(66); NEED(B->again == 1 && !said); }
	S("the controller goes in the middle") { NEED(B->up() == 0); (void)B->h.cardChanged(); B->o.hang = 1; onesAt = now + 5000; int e = B->c.transfer(false, 0, 8); onesAt = ~0ULL; NEED(e == SD_ENXIO && now < 200000000 && B->h.cardChanged()); restart(&B->o); B->o.hang = 0; NEED(!B->h.started()); lax = true; B->well(3); }
	S("nobody saw that its power was off") { NEED(B->up() == 0); B->online = true; B->look(); restart(&B->o); B->online = false; lax = true; B->well(2); }
	S("slow after waking") { NEED(B->up() == 0); B->h.quiet(); odd = ONES; NEED(B->h.start() != 0); B->alive.lost(); for (int i = 0; i < 6; i++) NEED(B->look() == SDAlive::DOWN); restart(&B->o); B->well(9); }
	S("a loose contact doesn't fill the log") { NEED(B->up() == 0); for (int i = 0; i < 1500; i++) { odd = i % 3 ? NONE : ONES; if (!(i % 3)) restart(&B->o); B->look(); } NEED(B->again < 40); B->well(66); }
	S("one odd value is no proof") { NEED(B->up() == 0); B->online = true; for (int k = 1; k < 3; k++) { (void)B->h.cardChanged(); once = k; NEED(B->alive.look(&B->h) == SDAlive::UP && !once); } }
	S("a controller that doesn't take its settings hasn't started") { NEED(B->up() == 0); for (Odd k : { ONES, ZERO }) { odd = k; said = 0; uint64_t t = now; NEED(B->h.start() != 0); NEED(k == ZERO || (!said && now - t < 20000)); }
		B->alive.lost(); for (int i = 0; i < 4; i++) NEED(B->look() == SDAlive::DOWN); odd = NONE; restart(&B->o); for (int i = 0; i < 20 && B->alive.look(&B->h) == SDAlive::DOWN; i++) {} NEED(B->alive.up() && B->h.started()); }
	S("sleep doesn't wait for a card that doesn't answer") { for (int k = 0; k < 4; k++) { restart(&B->o); NEED(B->up() == 0); B->o.slowWrite = k == 1 ? 1 << 30 : 0; B->o.hang = k == 3 ? 1 << 30 : 0; if (!k) odd = DEAF; lax = true;
			hurry = now + 300000; int e = k == 2 ? (odd = DEAF, B->c.identify()) : B->c.transfer(true, 0, 8); NEED(e); NEED(now < hurry + 1000000); uint32_t n = B->o.cmds; NEED(B->c.transfer(true, 0, 8)); NEED(B->o.cmds == n);
			odd = NONE; hurry = 0; B->o.slowWrite = B->o.hang = 0; lax = false; } }
	static const char *what[] = { "", "all ones", "all zero", "frozen", "deaf", "random" };
	for (int k = ONES; k <= RANDOM; k++) for (int phase = 0; phase < 5; phase++) for (int s = 0; s < (k == RANDOM ? 24 : 2); s++) {
		static char nm[80]; snprintf(nm, sizeof(nm), "%s, phase %d, round %d", what[k], phase, s); test = nm;
		Slot *B = new Slot; listMemory = (uint8_t *)MEMORY; listBytes = sizeof(MEMORY); seed = 1 + s * 7919 + phase; often = s % 3 ? s % 3 == 1 ? 2 : 20 : 100;
		if (phase) NEED(B->up() == 0); else { odd = (Odd)k; lax = true; (void)B->up(); }
		odd = (Odd)k; lax = true; said = 0; uint64_t t = now;
		if (phase == 1) for (int i = 0; i < 6; i++) { (void)B->c.transfer(i & 1, i * 64, 64); NEED(now - t < 40000000); t = now; }
		if (phase == 2) { B->h.quiet(); NEED(now - t < 1000000); if (B->h.start()) B->alive.lost(); NEED(now - t < 3000000); }
		if (phase == 3) for (int i = 0; i < 30; i++) { B->look(); NEED(now - t < 60000000); t = now; }
		if (phase == 4) { B->h.quiet(); NEED(now - t < 1000000); }
		NEED(said < 40);
		listMemory = NULL; restart(&B->o); B->online = false;
		if (phase) B->well(68, !s); else { odd = NONE; lax = false; NEED(B->up() == 0); B->sweep(); }       // not started: macOS asks anew
		delete B;
	}
	printf("ok   all ones, all zero, frozen, deaf and random, at the start, in use, over sleep, idle and at the end\n");
}
#endif
