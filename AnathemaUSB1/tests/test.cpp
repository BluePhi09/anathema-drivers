// SPDX-License-Identifier: MIT
#include "fake.h"
#include "../handover.h"
static bool verbose;
struct Rig {
	Host *h; Usb1 *u;
	Rig(bool ohci) { h = new Host(ohci); h->quietLog = !verbose; u = new Usb1; u->init(h, h->pool, h->pa, ohci); h->u = u; }
	~Rig() { if (!h->stop) { h->stop = true; end(); } delete u; delete h; }
	void run(unsigned ms) { uint64_t e = h->now + ms; while (h->now < e && !h->stop) { unsigned n = u->turn(); hostSleep(h, n < e - h->now ? n : (unsigned)(e - h->now)); } }
	void end() { u->finish(); CHECK(!h->alive()); CHECK(h->fault || h->hurtMem || (h->ohci ? (h->r[OHCI_CONTROL] & 0xc0) != 0x80 : !(h->cmd & 1))); }
};
static Bytes key(uint8_t k) { return Bytes { 0, 0, k, 0, 0, 0, 0, 0 }; }
static Bytes move(uint8_t x) { return Bytes { 3, 0, x, 0, 1, 0, 0, 0, 0, 0 }; }
static bool ohci;
static void type(Rig &r, FakeDev *k, uint8_t c)
{
	FakeHid *h = r.h->hid(k->pid); CHECK(h);
	size_t n = h->got.size();
	k->in.push_back(key(c)); k->in.push_back(key(0));
	r.run(200);
	h = r.h->hid(k->pid); CHECK(h);
	if (h->got.size() != n + 2) DIE("%zu reports instead of 2", h->got.size() - n);
	CHECK(h->got[n] == key(c)); CHECK(h->got[n + 1] == key(0));
}

static void t_keys() { for (int s = 0; s < 2; s++) { Rig r(ohci); auto *k = FakeDev::make("kbd", s); r.h->plug(1, k); r.run(1000); CHECK(r.h->hid(1)->rep == k->rep); for (uint8_t i = 4; i < 40; i++) type(r, k, i); CHECK(k->resets == 1); } }
static void t_mouse() { Rig r(ohci); auto *m = FakeDev::make("mouse", true); r.h->plug(2, m); r.run(1000); auto *h = r.h->hid(2); CHECK(h); for (uint8_t i = 0; i < 100; i++) m->in.push_back(move(i)); r.run(3000); CHECK(h->got.size() == 100); for (uint8_t i = 0; i < 100; i++) CHECK(h->got[i] == move(i)); }
static void t_two() { Rig r(ohci); auto *k = FakeDev::make("kbd", true), *m = FakeDev::make("mouse", false); r.h->plug(1, k); r.h->plug(2, m); r.run(1500); for (uint8_t i = 1; i < 30; i++) { m->in.push_back(move(i)); type(r, k, i); } CHECK(r.h->hid(2)->got.size() == 29); }
static void t_replug() { Rig r(ohci); for (int i = 0; i < 20; i++) { auto *k = FakeDev::make("kbd", i & 1); r.h->plug(1, k); r.run(900); type(r, k, 5); r.h->unplug(1); r.run(300); CHECK(!r.h->alive()); } }
static void t_hub()
{
	Rig r(ohci); auto *hub = FakeDev::make("hub", false), *hub2 = FakeDev::make("hub", false), *k = FakeDev::make("kbd", true), *m = FakeDev::make("mouse", true);
	hub->kid[1] = k; r.h->plug(1, hub); r.run(2000); type(r, k, 9);
	hub->plug(3, m); r.run(1500); CHECK(r.h->hid(2)); m->in.push_back(move(7)); type(r, k, 10); CHECK(r.h->hid(2)->got.size() == 1);
	hub->unplug(1); r.run(500); CHECK(r.h->alive() == 1);
	hub2->kid[4] = k; hub->plug(2, hub2); r.run(3000); type(r, k, 11);
	r.h->unplug(1); r.run(500); CHECK(!r.h->alive());
}
static void t_light() { Rig r(ohci); auto *k = FakeDev::make("kbd", true); r.h->plug(1, k); r.run(1000); for (uint8_t v = 0; v < 8; v++) { OutReport o = { r.h->hid(1), 2, 0, 1, { v } }; r.h->outs.push_back(o); type(r, k, 5); CHECK(k->led == v); } }
static void t_stick() { Rig r(ohci); auto *k = FakeDev::make("stick", false); r.h->plug(1, k); r.run(3000); CHECK(!r.h->alive() && k->resets == 1); r.h->unplug(1); r.run(300); auto *b = FakeDev::make("kbd", false); r.h->plug(1, b); r.run(1000); type(r, b, 4); }
static void t_sleep()
{
	Rig r(ohci); auto *k = FakeDev::make("kbd", true), *m = FakeDev::make("mouse", true); r.h->plug(1, k); r.h->plug(2, m); r.run(1500); void *was = r.h->hid(1);
	k->in.push_back(key(4)); r.run(50);             // held down while going to sleep
	r.u->sleepNow(); CHECK(r.h->hid(1)->got.back() == key(0));
	auto regs = r.h->cmd; r.run(5000); CHECK(regs == r.h->cmd); r.h->unplug(2);
	r.u->wakeNow(); r.run(2000); CHECK(r.h->hid(1) == was); type(r, k, 6); r.run(9000); CHECK(r.h->alive() == 1);
	for (int i = 0; i < 30; i++) { r.u->sleepNow(); r.run(100); r.u->wakeNow(); r.run((unsigned)(i * 37)); } r.run(3000); type(r, k, 6); CHECK(r.h->hid(1) == was);
}
static void t_mute()
{
	for (int m = 1; m <= 3; m++) { Rig r(ohci); auto *k = FakeDev::make("kbd", true), *o = FakeDev::make("mouse", true); r.h->plug(2, o); r.run(1000); k->mute = m; r.h->plug(1, k);
		uint64_t t = 0; for (int i = 0; i < 100; i++) { o->in.push_back(move((uint8_t)i)); r.run(100); if (o->in.size() > t) t = o->in.size(); }
		CHECK(r.h->hid(2)->got.size() == 100 && t < 4); CHECK(k->resets <= (m == 3 ? 40 : 3)); r.h->unplug(1); r.run(500); k->mute = 0; r.h->plug(1, k); r.run(1000); type(r, k, 5); }
}
static void t_stall() { Rig r(ohci); auto *k = FakeDev::make("kbd", true); r.h->plug(1, k); r.run(1000); for (int i = 0; i < 10; i++) { k->stallIn = true; r.run(500); CHECK(!k->stallIn); type(r, k, 8); } k->mute = 1; r.run(100); k->mute = 0; r.run(800); type(r, k, 9); }
static void t_silent() { Rig r(ohci); auto *k = FakeDev::make("kbd", true); r.h->plug(1, k); r.run(1000); k->mute = 1; r.run(20000); k->mute = 0; r.h->unplug(1); r.run(300); r.h->plug(1, k); r.run(1500); type(r, k, 9); }
static void t_dead()      // the controller answers nothing, or zero, or stands still; then it comes back
{
	for (int f : { 1, 2, 4 }) { Rig r(ohci); auto *k = FakeDev::make("kbd", true); r.h->plug(1, k); r.run(1000); void *was = r.h->hid(1); r.h->fault = f; r.run(1500); CHECK(!r.u->up); size_t l = r.h->logs.size(); r.run(100000); CHECK(r.h->logs.size() - l < 4); r.h->fault = 0; r.run(63000); (void)was; type(r, k, 5); }
	Rig r(ohci); auto *k = FakeDev::make("kbd", true); r.h->plug(1, k); r.run(1000); void *was = r.h->hid(1); r.h->fault = 1; r.run(200); r.h->fault = 0; r.run(2500); CHECK(r.h->hid(1) == was); type(r, k, 5);
}
static void t_irq() { for (int m = 0; m < 2; m++) { Rig r(ohci); (m ? r.h->stuckIrq : r.h->noIrq) = true; auto *k = FakeDev::make("kbd", true); r.h->plug(1, k); r.run(2000); for (int i = 0; i < 10; i++) type(r, k, 5); if (!m) CHECK(r.u->clocked); } }
static void t_pull()      // pulled at every single millisecond of being set up, behind a hub too
{
	for (unsigned at = 0; at < 700; at += 3) { Rig r(ohci); auto *k = FakeDev::make("kbd", at & 1); r.h->plug(1, k); r.run(at); r.h->unplug(1); r.run(1500); CHECK(!r.h->alive()); r.h->plug(1, k); r.run(1500); type(r, k, 5); }
	for (unsigned at = 0; at < 1500; at += 11) { Rig r(ohci); auto *hub = FakeDev::make("hub", false), *k = FakeDev::make("kbd", true); hub->kid[2] = k; r.h->plug(1, hub); r.run(at); if (at & 1) r.h->unplug(1); else hub->unplug(2); r.run(3000); CHECK(!r.h->alive()); if (at & 1) r.h->plug(1, hub); else hub->plug(2, k); hub->kid[2] = k; r.run(3000); type(r, k, 5); }
}
static void t_stop() { for (unsigned at = 1; at < 900; at += 2) { Rig r(ohci); auto *k = FakeDev::make("kbd", true); r.h->plug(1, k); r.h->stopAt = r.h->now + at; r.run(2000); uint64_t t = r.h->now; r.end(); CHECK(r.h->now - t < 200); } }
static void t_odd()       // devices that answer nonsense, or longer than asked
{
	srand(1);
	for (int i = 0; i < 1500; i++) { Rig r(ohci); auto *k = FakeDev::make(i & 1 ? "kbd" : "hub", i & 2); int what = i % 5; if (what == 0) k->garbage = true; if (what == 1) k->endless = true;
		if (what > 1) for (int n = 1 + rand() % 3; n--;) { Bytes &b = what == 2 ? k->dev : what == 3 ? k->conf : i & 1 ? k->rep : k->hubd; if (b.size()) b[(size_t)rand() % b.size()] = (uint8_t)rand(); }
		r.h->plug(1, k); r.run(3000); for (int n = 0; n < 5; n++) { Bytes b((size_t)(1 + rand() % 8)); for (auto &x : b) x = (uint8_t)rand(); k->in.push_back(b); } r.run(500);
		r.h->unplug(1); r.run(500); auto *g = FakeDev::make("mouse", true); r.h->plug(1, g); r.run(1200); CHECK(r.h->hid(2)); }
}
static void t_chaos()     // wrong words from registers and in memory; afterwards everything works again
{
	for (int i = 0; i < 400; i++) { srand((unsigned)i); if (verbose) printf("  case %d\n", i); Rig r(ohci); auto *hub = FakeDev::make("hub", false), *k = FakeDev::make("kbd", true), *m = FakeDev::make("mouse", true); hub->kid[1] = k; r.h->plug(1, hub); r.h->plug(2, m); r.run(i % 7 * 300u);
		if (i & 1) r.h->hurtMem = true; else { r.h->fault = 3; r.h->chance = 3 + (unsigned)rand() % 300; }
		for (int n = 0; n < 30; n++) { k->in.push_back(key(5)); m->in.push_back(move(3)); r.run(100); }
		if (i % 5 == 0) { r.h->stop = true; r.end(); continue; }
		r.h->hurtMem = false; r.h->fault = 0; k->in.clear(); m->in.clear(); r.h->unplug(1); r.h->unplug(2); r.run(70000); r.h->plug(1, hub); r.h->plug(2, m); r.run(4000); k->in.clear(); r.run(200); type(r, k, 5); CHECK(r.h->hid(2)); }
}
static void t_lost()      // OHCI: a finished transfer that is never reported
{
	if (!ohci) return;
	Rig r(true); auto *k = FakeDev::make("kbd", true); r.h->plug(1, k); r.run(1000); r.h->loseDone = 1; k->in.push_back(key(4)); r.run(6000); type(r, k, 5);
	Rig s(true); s.h->smm = true; s.h->r[OHCI_CONTROL] = OHCI_IR | OHCI_RWC; s.run(200); CHECK(!s.h->smm && (s.h->r[OHCI_CONTROL] & OHCI_RWC));
	Rig q(true); q.h->smm = true; q.h->smmStuck = 1; q.h->r[OHCI_CONTROL] = OHCI_IR; q.h->plug(1, k); q.run(1500); CHECK(q.h->hid(1));
}
static void t_many() { Rig r(ohci); FakeDev *hub = FakeDev::make("hub", false), *root = hub, *last = hub; for (int d = 0; d < 7; d++) { for (unsigned p = 1; p < 4; p++) last->kid[p] = FakeDev::make("mouse", true); auto *n = FakeDev::make("hub", false); last->kid[4] = n; last = n; } r.h->plug(1, root); r.run(20000); CHECK(r.h->alive() >= 9); r.h->unplug(1); r.run(3000); CHECK(!r.h->alive()); auto *k = FakeDev::make("kbd", true); r.h->plug(1, k); r.run(1000); type(r, k, 5); }

static void t_hand()
{
	struct { const char *name; bool fast, slow; } devs[] = { { "fast", true, false }, { "slow", false, true }, { "full", false, false } };
	for (auto &d : devs) for (int resets = 0; resets < 3; resets++) {
		HandPort p = {}; bool soon = false; uint64_t t = 1000; bool given = false; uint32_t idle = kPsPower | kPsConnect | 2 | (d.slow ? 1u << 10 : 2u << 10);
		auto see = [&](uint32_t v, unsigned ms) { for (unsigned i = 0; i < ms; i += 8, t += 8) { uint32_t w = p.look(v, t, &soon); if (w) { CHECK(w & kPsOwner); CHECK(!(w & kPsChanges)); CHECK(!(v & (kPsReset | kPsEnabled))); given = true; return; } } };
		see(kPsPower, 50); CHECK(!given); see(idle, 60); CHECK(!given);
		for (int i = 0; i <= resets && !given; i++) { see(kPsPower | kPsConnect | kPsReset, 50); CHECK(!given); see(d.fast ? kPsPower | kPsConnect | kPsEnabled : kPsPower | kPsConnect | 8, 40); }
		CHECK(given == !d.fast);
		if (d.fast) { see(kPsPower | kPsConnect, 5000); CHECK(!given); see(kPsPower, 100); see(kPsPower | kPsConnect | 1u << 10, 300); CHECK(given); }
	}
	HandPort p = {}; bool soon = false; for (int t = 0; t < 1000; t++) { CHECK(!p.look(0xffffffff, (uint64_t)t, &soon)); CHECK(!p.look(0, (uint64_t)t, &soon)); CHECK(!p.look(kPsPower | kPsConnect | kPsOwner | 1u << 10, (uint64_t)t, &soon)); }
	p = {}; for (uint64_t t = 0; t < 1000; t += 8) CHECK(!p.look(t % 64 < 56 ? kPsPower | kPsConnect | 1u << 10 : kPsPower, t, &soon));        // a bouncing plug
}
static void t_sizes()
{
	ReportSizes s; srand(3);
	for (int i = 0; i < 300000; i++) { Bytes b((size_t)rand() % 80); for (auto &x : b) x = (uint8_t)(rand() % 3 ? (int[]){ 0x75, 0x95, 0x81, 0x85, 0xa4, 0xb4, 8, 1 }[rand() % 8] : rand()); if (reportSizes(b.data(), (unsigned)b.size(), &s)) for (int k = 0; k < s.count; k++) CHECK(s.r[k].bytes <= kMaxReport); }
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	struct { const char *n; void (*f)(); } all[] = { { "hand", t_hand }, { "sizes", t_sizes }, { "keys", t_keys }, { "mouse", t_mouse }, { "two", t_two }, { "replug", t_replug }, { "hub", t_hub }, { "light", t_light }, { "stick", t_stick },
		{ "sleep", t_sleep }, { "mute", t_mute }, { "stall", t_stall }, { "silent", t_silent }, { "dead", t_dead }, { "irq", t_irq }, { "pull", t_pull }, { "stop", t_stop }, { "lost", t_lost }, { "many", t_many }, { "odd", t_odd }, { "chaos", t_chaos } };
	int n = 0; verbose = getenv("V");
	for (int o = 0; o < 2; o++) for (auto &t : all) { if (argc > 1 && strcmp(argv[1], t.n)) continue; if (argc > 2 && atoi(argv[2]) != o) continue; ohci = o; printf("%s %s\n", o ? "OHCI" : "UHCI", t.n); t.f(); n++; }
	if (!n) DIE("no such test");
	printf("ok, %d tests\n", n);
}
