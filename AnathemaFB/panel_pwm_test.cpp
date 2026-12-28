// Host test of panel_pwm.h: the registers are a table that notes the order of writes
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <vector>
#include "panel_pwm.h"
#define CHECK(c) do { if (!(c)) { printf("panel_pwm_test.cpp:%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef PanelPWM P;
struct Chip {
	std::map<uint32_t, uint32_t> r;
	std::vector<uint32_t> order;
	bool gone = false;
	static uint32_t rd(void *c, uint32_t reg) { Chip *k = (Chip *)c; return k->gone ? ~0u : k->r[reg]; }
	static void wr(void *c, uint32_t reg, uint32_t v)
	{
		Chip *k = (Chip *)c;
		CHECK(!k->gone);
		CHECK(reg == P::CTL1 || reg == P::CTL2 || reg == P::CPU_CTL || reg == P::CPU_DATA);
		if (reg == P::CTL2) CHECK((v & 0xffff) <= v >> 16 && v >> 16);
		if (reg == P::CTL1) CHECK(!(v & 0x1fffffff) && (k->r[P::CTL2] >> 16));
		k->order.push_back(reg);
		k->r[reg] = v;
	}
	PanelIO io() { return PanelIO{this, rd, wr}; }
	uint32_t light() { return r[P::CTL2] & 0xffff; }
	uint32_t cpu() { return r[P::CPU_DATA] & 0xffff; }
};
static const uint32_t SKL = 0x9d488086, HSW = 0x9c438086;
static Chip skylake(uint32_t period, uint32_t duty)
{
	Chip c; c.r = {{P::PP_STATUS, 1u << 31}, {P::CTL1, 1u << 31 | 1u << 29}, {P::CTL2, period << 16 | duty}}; return c;
}
static Chip haswell(bool override)
{
	Chip c = skylake(1000, override ? 600 : 1000);
	c.r[P::CTL1] = 1u << 31 | (override ? 1u << 30 : 0);
	c.r[P::CPU_CTL] = 0xe0000000; c.r[P::CPU_DATA] = 777u << 16 | 600;
	return c;
}
static bool taken(Chip &c, bool hsw = false, uint32_t pch = SKL) { P p{}; bool ok = !p.take(c.io(), hsw, pch); CHECK(c.order.empty()); return ok; }

int main()
{
	// arithmetic: every period, every level
	for (uint32_t p = 1; p <= 0xffff; p += p < 300 ? 1 : 97) {
		uint32_t before = 0;
		for (uint32_t l = 0; l <= 100; l++) {
			uint32_t d = P::duty(l, p);
			CHECK(d >= 1 && d <= p && d >= before && d * 20ull >= p);
			CHECK(P::duty(P::levelOf(d, p), p) == d);
			before = d;
		}
		CHECK(P::duty(100, p) == p && P::duty(4000000000u, p) == p);
		CHECK(P::levelOf(0, p) == 0 && P::levelOf(p + 9, p) == 100);
	}
	// which chipset: also what an 8th generation laptop may have
	for (uint32_t id : {0xa14eu, 0xa152u, 0x9d43u, 0x9d58u, 0x9d4eu, 0xa2c5u}) { CHECK(P::known(false, id << 16 | 0x8086)); CHECK(!P::known(true, id << 16 | 0x8086)); }
	for (uint32_t id : {0x8c4bu, 0x9c43u}) { CHECK(P::known(true, id << 16 | 0x8086)); CHECK(!P::known(false, id << 16 | 0x8086)); }
	for (uint32_t id : {0x9d84u, 0xa303u, 0xa30du, 0x0284u, 0x068du, 0xa3c8u, 0x9cc3u, 0x8cc4u, 0x2918u, 0u, 0xffffu}) CHECK(!P::known(false, id << 16 | 0x8086) && !P::known(true, id << 16 | 0x8086));
	CHECK(!P::known(false, 0x9d481022) && !P::known(false, ~0u));

	// what is left alone, without a single write
	{ Chip c = skylake(1000, 500); CHECK(taken(c)); CHECK(!taken(c, false, 0x9d848086)); }
	{ Chip c = skylake(1000, 500); c.gone = true; CHECK(!taken(c)); }
	for (uint32_t reg : {P::PP_STATUS, P::CTL1, P::CTL2}) { Chip c = skylake(1000, 500); c.r[reg] = ~0u; CHECK(!taken(c)); }
	{ Chip c = skylake(1000, 500); c.r[P::PP_STATUS] = 0; CHECK(!taken(c)); }
	{ Chip c = skylake(1000, 500); c.r[P::CTL1] &= ~(1u << 31); CHECK(!taken(c)); }
	{ Chip c = skylake(0, 500); CHECK(!taken(c)); }
	{ Chip c = skylake(1000, 0); CHECK(!taken(c)); }
	for (uint32_t reg : {P::CPU_CTL, P::CPU_DATA}) for (uint32_t v : {0u, ~0u}) { Chip c = haswell(false); c.r[reg] = v; CHECK(!taken(c, true, HSW)); }

	// Skylake: the slider, off and on, and back to the firmware's
	{
		Chip c = skylake(1000, 500); P p{}; CHECK(!p.take(c.io(), false, SKL));
		CHECK(p.giveBack() && c.order.empty());                   // never touched: nothing to give back
		uint32_t l; bool others;
		CHECK(p.look(&l, &others) && others && l == p.level);
		p.level = 0; CHECK(p.show(true)); CHECK(c.light() == 50 && c.r[P::CTL2] >> 16 == 1000);
		CHECK(p.look(&l, &others) && !others && l == 0);
		p.level = 100; CHECK(p.show(true)); CHECK(c.light() == 1000);
		CHECK(p.show(false)); CHECK(c.light() == 0);
		CHECK(p.show(true)); CHECK(c.light() == 1000);
		CHECK(c.order.size() == 4);                               // the enable bit was never touched
		CHECK(p.show(false)); CHECK(p.giveBack()); CHECK(c.light() == 500);
	}
	// a duty above the period is full light, and never written back
	{ Chip c = skylake(1000, 5000); P p{}; CHECK(!p.take(c.io(), false, SKL)); CHECK(p.level == 100); uint32_t l; bool o; CHECK(p.look(&l, &o) && l == 100); CHECK(p.show(false) && p.giveBack()); CHECK(c.light() == 1000); }
	// the firmware changes duty, then frequency, behind our back
	{
		Chip c = skylake(1000, 500); P p{}; CHECK(!p.take(c.io(), false, SKL)); p.level = 100; CHECK(p.show(true));
		c.r[P::CTL2] = 1000u << 16 | P::duty(30, 1000); uint32_t l; bool others; CHECK(p.look(&l, &others) && others && l == 30);
		c.r[P::CTL2] = 200u << 16 | 100; CHECK(p.show(true)); CHECK(c.r[P::CTL2] == (200u << 16 | 200));
		p.level = 0; CHECK(p.show(true)); CHECK(c.light() == 10);
		CHECK(p.giveBack()); CHECK(c.r[P::CTL2] == (200u << 16 | 200));   // 500 of 1000 would be above the new period
	}
	// power lost: all registers 0. Everything comes back, the enable bit last, with its polarity
	{
		Chip c = skylake(1000, 500); P p{}; CHECK(!p.take(c.io(), false, SKL)); p.level = 100; CHECK(p.show(true));
		c.r.clear(); c.order.clear(); uint32_t l; bool others; CHECK(!p.look(&l, &others));
		CHECK(p.show(true)); CHECK(c.r[P::CTL2] == (1000u << 16 | 1000) && c.r[P::CTL1] == 0xa0000000);
		CHECK((c.order == std::vector<uint32_t>{P::CTL2, P::CTL1}));
		c.r[P::CTL1] = 0; CHECK(p.show(true)); CHECK(c.r[P::CTL1] == 0xa0000000);          // only the enable bit was lost
		c.r[P::CTL2] = 0; CHECK(p.show(true)); CHECK(c.r[P::CTL2] == (1000u << 16 | 1000)); // power lost between the two writes
		c.r.clear(); CHECK(p.giveBack()); CHECK(c.r[P::CTL2] == (1000u << 16 | 500) && c.r[P::CTL1] == 0xa0000000);
	}
	// gone: no write (the chip checks), and well again afterwards
	{
		Chip c = skylake(1000, 500); P p{}; CHECK(!p.take(c.io(), false, SKL)); p.level = 100; CHECK(p.show(true));
		c.gone = true; uint32_t l; bool others; CHECK(!p.show(false) && !p.look(&l, &others) && !p.giveBack());
		c.gone = false; CHECK(p.show(true) && c.light() == 1000);
		for (uint32_t reg : {P::CTL1, P::CTL2}) { uint32_t was = c.r[reg]; size_t n = c.order.size(); c.r[reg] = ~0u; CHECK(!p.show(true) && !p.look(&l, &others) && c.order.size() == n); c.r[reg] = was; }
	}
	// Haswell with the override: as Skylake
	{ Chip c = haswell(true); P p{}; CHECK(!p.take(c.io(), true, HSW)); p.level = 0; CHECK(p.show(true)); CHECK(c.light() == 50 && c.cpu() == 600 && c.r[P::CTL1] == 0xc0000000); CHECK(p.giveBack() && c.light() == 600); }
	// Haswell without: the CPU's register, its upper half and the PCH's stay
	{
		Chip c = haswell(false); P p{}; CHECK(!p.take(c.io(), true, HSW)); CHECK(p.firmware == 600);
		uint32_t l; bool others; CHECK(p.look(&l, &others) && l == p.level);
		p.level = 0; CHECK(p.show(true)); CHECK(c.r[P::CPU_DATA] == (777u << 16 | 50) && c.light() == 1000);
		CHECK(p.look(&l, &others) && !others && l == 0);
		for (uint32_t reg : {P::CPU_CTL, P::CPU_DATA}) { uint32_t was = c.r[reg]; size_t n = c.order.size(); c.r[reg] = ~0u; CHECK(!p.show(true) && c.order.size() == n); if (reg == P::CPU_DATA) CHECK(!p.look(&l, &others)); c.r[reg] = was; }
		c.r.clear(); c.order.clear(); p.level = 100; CHECK(p.show(true));
		CHECK(c.r[P::CPU_DATA] == (777u << 16 | 1000) && c.r[P::CPU_CTL] == 0xe0000000 && c.r[P::CTL2] == (1000u << 16 | 600) && c.r[P::CTL1] == 0x80000000);
		CHECK(c.order.back() == P::CTL1);
		CHECK(p.giveBack() && c.cpu() == 600);
	}
	puts("panel_pwm: ok");
}
