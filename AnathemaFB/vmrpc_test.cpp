// The window size channel (vmrpc_core.h) against a made-up VMware host. The port instructions themselves run: a normal program may not
// touch ports, so each one traps, and the trap handler plays the host with the registers exactly as the CPU had them.
#include <stdio.h>
#if !defined(__linux__) || !defined(__x86_64__)
int main() { printf("vmrpc: skipped, needs Linux on x86-64\n"); }
#else
#include "vmrpc_core.h"
#include <deque>
#include <signal.h>
#include <stdlib.h>
#include <string>
#include <ucontext.h>
#include <vector>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("vmrpc_test.cpp:%d: %s\n", __LINE__, #x); bad++; } } while (0)
#define HOST(x) do { if (!(x)) { printf("vmrpc_test.cpp:%d: host refuses: %s\n", __LINE__, #x); bad++; return false; } } while (0)

struct Chan { bool open = false, down = false; uint32_t c1 = 0, c2 = 0, sendLeft = 0; bool handed = false, owes = false, idle = false; std::string msg; uint32_t data = 0; };
struct Host {
	bool there = true, rpc = true;
	int failGetLength = 0, failSend = 0, failOpen = 0, failEnd = 0, failBulk = 0;   // failBulk: which one from now on fails
	Chan ch[8];
	std::deque<std::string> queue;               // for the guest
	std::vector<std::string> asked, answers;     // RPCI requests, TCLO answers
	std::string refuse;
	int opens = 0, ports = 0;
	static const uint32_t high = 0xabcd0000;

	static uint32_t lo(greg_t v) { return (uint32_t)v; }
	void put(greg_t &r, uint32_t v) { r = (greg_t)(0xdead000000000000ull | v); }      // the upper halves are nobody's promise

	bool said(uint32_t id, const std::string &m)
	{
		Chan &c = ch[id];
		if (id & 1) {                                // guest to host
			asked.push_back(m);
			c.msg = m == refuse ? "0 Unknown command" : "1 ";
			c.handed = false;
			return true;
		}
		if (m.empty()) { HOST(!c.owes && !c.idle); c.idle = true; return true; }
		HOST(c.owes);
		answers.push_back(m);
		c.owes = false;
		c.idle = true;
		return true;
	}

	bool port(greg_t *g)
	{
		ports++;
		const uint32_t a = lo(g[REG_RAX]), b = lo(g[REG_RBX]), cmd = lo(g[REG_RCX]) & 0xffff, what = lo(g[REG_RCX]) >> 16, d = lo(g[REG_RDX]);
		HOST(a == 0x564D5868);
		HOST((d & 0xffff) == 0x5658);
		if (!there) { put(g[REG_RAX], 0xffffffff); g[REG_RAX] = 0xffffffff; return true; }
		g[REG_RBP] = 0x1111;                         // whatever the host leaves there must not hurt the caller
		if (cmd == 0x0a) { put(g[REG_RAX], 6); put(g[REG_RBX], 0x564D5868); return true; }
		HOST(cmd == 0x1e);
		if (!rpc) return true;                       // an emulation that knows the port, not the channel: registers unchanged
		const uint32_t id = d >> 16;
		if (what == 0) {
			HOST(b == (0x49435052 | 0x80000000u) || b == (0x4F4C4354 | 0x80000000u));
			if (failOpen > 0) { failOpen--; put(g[REG_RCX], 0x1e); put(g[REG_RDX], 0); return true; }
			const bool toHost = b == (0x49435052 | 0x80000000u);
			uint32_t n = toHost ? 1 : 2;
			while (n < 8 && ch[n].open) n += 2;
			HOST(n < 8);                             // channels are few: they must be closed again
			ch[n] = Chan();
			ch[n].open = true;
			ch[n].c1 = 0x10000000u + ++opens;
			ch[n].c2 = 0x20000000u + opens;
			ch[n].owes = !toHost;                    // the first word is the guest's: "OK ATR toolbox"
			put(g[REG_RCX], 0x10000 | 0x1e);
			put(g[REG_RDX], n << 16);
			put(g[REG_RSI], ch[n].c1);
			put(g[REG_RDI], ch[n].c2);
			return true;
		}
		HOST(id < 8 && ch[id].open);
		Chan &c = ch[id];
		HOST((uint64_t)g[REG_RSI] == c.c1 && (uint64_t)g[REG_RDI] == c.c2);
		uint32_t st = 1;
		if (what == 1) {
			if (failSend > 0) { failSend--; st = 0; }
			else if (b) { st |= 0x80; c.sendLeft = b; }
			else if (!said(id, "")) return false;
		} else if (what == 3) {
			HOST(!c.sendLeft && !c.handed);
			HOST(id & 1 || c.idle);                      // it must have answered, or said that it has nothing to say
			if (failGetLength > 0) { failGetLength--; st = 0; }
			else {
				if (!(id & 1)) { c.idle = false; c.msg.clear(); if (!queue.empty()) { c.msg = queue.front(); queue.pop_front(); } }
				st |= 0x80;
				if (!c.msg.empty()) {
					st |= 2;
					c.handed = true;
					c.data = 0x4000 + opens;
					put(g[REG_RBX], (uint32_t)c.msg.size());
					put(g[REG_RDX], c.data << 16);
				} else put(g[REG_RBX], 77);          // no message: the length means nothing
			}
		} else if (what == 5) {
			HOST(c.handed && b == c.data && c.msg.empty());
			c.handed = false;
			c.owes = !(id & 1);
			if (failEnd > 0) { failEnd--; st = 0; }
		} else if (what == 6) c.open = false;
		else HOST(!"a step this host doesn't know");
		put(g[REG_RCX], st << 16 | 0x1e);
		return true;
	}

	bool bulk(greg_t *g, bool out)
	{
		ports++;
		HOST(lo(g[REG_RAX]) == 0x564D5868 && lo(g[REG_RBX]) == 0x00010000);
		HOST((lo(g[REG_RDX]) & 0xffff) == 0x5659);
		HOST(!(g[REG_EFL] & 0x400));
		const uint32_t id = lo(g[REG_RDX]) >> 16;
		const uint64_t n = (uint64_t)g[REG_RCX];
		HOST(id < 8 && ch[id].open);
		Chan &c = ch[id];
		if (out) {
			HOST((uint64_t)g[REG_RBP] == c.c1 && (uint64_t)g[REG_RDI] == c.c2);
			HOST(c.sendLeft && n == c.sendLeft);
			c.sendLeft = 0;
			if (!said(id, std::string((const char *)g[REG_RSI], n))) return false;
			g[REG_RSI] += n;
		} else {
			HOST((uint64_t)g[REG_RBP] == c.c2 && (uint64_t)g[REG_RSI] == c.c1);
			HOST(c.handed && n && n <= c.msg.size());
			memcpy((void *)g[REG_RDI], c.msg.data(), n);
			c.msg.clear();
			g[REG_RDI] += n;
		}
		g[REG_RCX] = 0;
		if (failBulk > 0 && !--failBulk) put(g[REG_RBX], 0); else put(g[REG_RBX], 0x00010000);
		g[REG_RBP] = 0x2222;
		return true;
	}
};
static Host *host;

static void trap(int, siginfo_t *, void *u)
{
	greg_t *g = ((ucontext_t *)u)->uc_mcontext.gregs;
	const uint8_t *i = (const uint8_t *)g[REG_RIP];
	bool ok;
	if (i[0] == 0xed) { ok = host->port(g); g[REG_RIP] += 1; }
	else if (i[0] == 0xf3 && (i[1] == 0x6e || i[1] == 0x6c)) { ok = host->bulk(g, i[1] == 0x6e); g[REG_RIP] += 2; }
	else { printf("a real crash at %p\n", (void *)i); _exit(3); }
	if (!ok) { printf("stopped\n"); fflush(stdout); _exit(2); }
}

static bool has(const std::vector<std::string> &v, const char *s) { for (auto &x : v) if (x == s) return true; return false; }

int main()
{
	static uint8_t stack[1 << 16];
	stack_t ss = {};
	ss.ss_sp = stack; ss.ss_size = sizeof stack;
	sigaltstack(&ss, nullptr);
	struct sigaction sa = {};
	sa.sa_sigaction = trap; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigaction(SIGSEGV, &sa, nullptr);
	uint32_t w = 0, h = 0;

	{   // no host behind the port; a host without the channel (QEMU): said once, asked four times, then never again
		Host a; host = &a; a.there = false;
		CHECK(!VmChannel::present());
		a.there = true; a.rpc = false;
		CHECK(VmChannel::present());
		VmScreenTools t;
		CHECK(t.tick() == 15000); CHECK(t.tick() == 15000); CHECK(t.tick() == 15000); CHECK(t.tick() == 0);
		CHECK(!t.size(&w, &h));
	}
	{   // the whole exchange
		Host a; host = &a; VmScreenTools t;
		a.queue = {"reset", "ping", "Capabilities_Register"};
		CHECK(t.tick() == 500);
		CHECK((a.answers == std::vector<std::string>{"OK ATR toolbox", "OK ATR toolbox", "OK ", "OK "}));
		CHECK((a.asked == std::vector<std::string>{"tools.capability.resolution_set 1", "tools.capability.resolution_server toolbox 1", "tools.set.version 2147483647"}));
		CHECK(t.told && !t.size(&w, &h));
		for (int i = 0; i < 50; i++) CHECK(t.tick() == 500);   // quiet
		a.answers.clear();
		a.queue = {"Resolution_Set 1280 800", "Resolution_Set 1300 811", "Resolution_Set 1601 1001"};   // the edge dragged
		CHECK(t.tick() == 500);
		CHECK(t.size(&w, &h) && w == 1601 && h == 1001 && !t.size(&w, &h));
		CHECK(a.answers.size() == 3 && a.answers[2] == "OK ");
		// nonsense is answered, never taken
		a.answers.clear();
		a.queue = {"Resolution_Set", "Resolution_Set ", "Resolution_Set 12", "Resolution_Set x 5", "Resolution_Set 0 600", "Resolution_Set 800 0", "Resolution_Set 4294968096 600",
		           "Resolution_Set -5 600", "OS_Halt", "resetting", std::string(3000, 'x'), "Unity_Enter"};
		CHECK(t.tick() == 500);
		CHECK(!t.size(&w, &h) && a.answers.size() == 12);
		for (auto &s : a.answers) CHECK(s == "ERROR Unknown command");
		// a flood doesn't hold the kernel's thread for ever
		for (int i = 0; i < 1000; i++) a.queue.push_back("ping");
		CHECK(t.tick() == 500 && a.queue.size() > 900);
		t.in.stop();
		CHECK(!a.ch[2].open);
	}
	{   // the host refuses our capability: known, and nothing else changes
		for (const char *what : {"tools.capability.resolution_set 1", "tools.capability.resolution_server toolbox 1"}) {
			Host a; host = &a; VmScreenTools t; a.refuse = what;
			a.queue = {"Capabilities_Register", "Capabilities_Register", "Capabilities_Register"};
			CHECK(t.tick() == 500 && !t.told);
		}
	}
	for (int k = 0; k < 6; k++) {   // each kind of failure once: closed, opened again, the next size arrives
		Host a; host = &a; VmScreenTools t;
		CHECK(t.tick() == 500);
		int *f[] = {&a.failGetLength, &a.failSend, &a.failEnd, &a.failBulk, &a.failSend, &a.failBulk};
		*f[k] = k == 5 ? 2 : 1;                                       // 5: the answer to "ping"
		if (k != 1) a.queue = {"ping"};
		CHECK(t.tick() == 1000 && !t.in.open && !a.ch[2].open);
		if (k == 4) a.failOpen = 9;                                   // after a sleep the host may take its time: never given up
		if (k == 4) for (int i = 0; i < 9; i++) CHECK(t.tick() == 15000);
		a.queue = {"reset", "Capabilities_Register", "Resolution_Set 1024 768"};
		CHECK(t.tick() == 500 && t.size(&w, &h) && w == 1024 && h == 768 && has(a.asked, "tools.capability.resolution_set 1"));
	}
	{   // broken for good: slow, not a loop
		Host a; host = &a; VmScreenTools t; a.failSend = 1000;
		uint32_t ms = 0; for (int i = 0; i < 10; i++) ms = t.tick();
		CHECK(ms == 15000);
		a.failSend = 0;
		CHECK(t.tick() == 500 && !t.errors);
	}
	printf(bad ? "vmrpc: %d FAILED\n" : "vmrpc: ok\n", bad);
	return bad != 0;
}
#endif
