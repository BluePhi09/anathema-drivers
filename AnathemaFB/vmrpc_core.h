// VMware's message channel between a virtual machine and its host, as far as the screen needs it: the host says which size its window
// has ("Resolution_Set W H"), we say that we can follow. Header-only so the host test (vmrpc_test.cpp) runs the same code as the kext,
// the port instructions included.
//
// The port protocol and the order of the exchange follow OpenBSD's vmt(4), sys/dev/pv/vmt.c 1.34:
//
//   Copyright (c) 2007 David Crawshaw <david@zentus.com>
//   Copyright (c) 2008 David Gwynne <dlg@openbsd.org>
//
//   Permission to use, copy, modify, and distribute this software for any
//   purpose with or without fee is hereby granted, provided that the above
//   copyright notice and this permission notice appear in all copies.
//
//   THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
//   WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
//   MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
//   ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
//   WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
//   ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
//   OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
//
// The names of the screen's capabilities are those of VMware's SVGA Device Developer Kit (resolution-set.c, Copyright (C) 1998-2009
// VMware, Inc., MIT license).
#pragma once
#include <stdint.h>
#include <string.h>

struct VmRegs { uint64_t a, b, c, d, si, di, bp; };

// The host reads and writes the whole register set, rbp included: hence by hand. Outside a VM of this kind the port reads as ones.
#define VM_PORT_OP(name, insn)                                                                                                       \
	static inline void name(VmRegs *r)                                                                                               \
	{                                                                                                                                \
		__asm__ volatile("pushq %%rbp\n\tpushq %%rax\n\t"                                                                            \
		                 "movq 8(%%rax), %%rbx\n\tmovq 16(%%rax), %%rcx\n\tmovq 24(%%rax), %%rdx\n\t"                               \
		                 "movq 32(%%rax), %%rsi\n\tmovq 40(%%rax), %%rdi\n\tmovq 48(%%rax), %%rbp\n\tmovq (%%rax), %%rax\n\t"        \
		                 "cld\n\t" insn "\n\t"                                                                                       \
		                 "xchgq %%rax, (%%rsp)\n\t"                                                                                  \
		                 "movq %%rbx, 8(%%rax)\n\tmovq %%rcx, 16(%%rax)\n\tmovq %%rdx, 24(%%rax)\n\t"                               \
		                 "movq %%rsi, 32(%%rax)\n\tmovq %%rdi, 40(%%rax)\n\tmovq %%rbp, 48(%%rax)\n\t"                              \
		                 "popq %%rbx\n\tmovq %%rbx, (%%rax)\n\tpopq %%rbp"                                                          \
		                 : "+a"(r) : : "rbx", "rcx", "rdx", "rsi", "rdi", "memory", "cc");                                           \
	}
VM_PORT_OP(vmPort, "inl %%dx, %%eax")
VM_PORT_OP(vmPortOut, "rep outsb")
VM_PORT_OP(vmPortIn, "rep insb")
#undef VM_PORT_OP

enum : uint32_t {
	kVmMagic = 0x564D5868, kVmPort = 0x5658, kVmPortBulk = 0x5659,
	kVmGetVersion = 0x0a, kVmRpc = 0x1e,
	kVmRpcOpen = 0x00, kVmRpcSetLength = 0x01, kVmRpcGetLength = 0x03, kVmRpcGetEnd = 0x05, kVmRpcClose = 0x06,
	kVmRpcOK = 0x1, kVmRpcWaiting = 0x2,
	kVmRpcToHost = 0x49435052 | 0x80000000u, kVmRpcFromHost = 0x4F4C4354 | 0x80000000u, kVmRpcBulk = 0x00010000,
};

struct VmChannel {
	bool open = false;
	uint32_t id = 0, cookie1 = 0, cookie2 = 0;

	static void command(VmRegs *r, uint32_t cmd, uint32_t channel)
	{
		r->a = kVmMagic;
		r->c = cmd;
		r->d = channel << 16 | kVmPort;
		vmPort(r);
	}
	static uint32_t status(const VmRegs &r) { return (uint32_t)r.c >> 16; }

	static bool present()
	{
		VmRegs r = {};
		r.b = ~kVmMagic;
		command(&r, kVmGetVersion, 0);
		return (uint32_t)r.b == kVmMagic;          // a port without anybody behind it changes eax alone
	}

	bool start(uint32_t proto)
	{
		VmRegs r = {};
		r.b = proto;
		command(&r, kVmRpcOpen << 16 | kVmRpc, 0);
		if (status(r) != 1 || (r.d & 0xffff)) return false;
		id = (uint32_t)r.d >> 16;
		cookie1 = (uint32_t)r.si;
		cookie2 = (uint32_t)r.di;
		return open = true;
	}

	uint32_t step(uint32_t what, uint32_t value, VmRegs *r)
	{
		*r = {};
		r->b = value;
		r->si = cookie1;
		r->di = cookie2;
		command(r, what << 16 | kVmRpc, id);
		return status(*r);
	}

	void stop()
	{
		VmRegs r;
		if (open) step(kVmRpcClose, 0, &r);
		open = false;
	}

	// n = 0: nothing to say, but the host wants to hear that before it hands out its next message
	bool send(const char *p, uint32_t n)
	{
		VmRegs r;
		if (!(step(kVmRpcSetLength, n, &r) & kVmRpcOK)) return false;
		if (!n) return true;
		r = {};
		r.a = kVmMagic;
		r.b = kVmRpcBulk;
		r.c = n;
		r.d = id << 16 | kVmPortBulk;
		r.si = (uint64_t)(uintptr_t)p;
		r.di = cookie2;
		r.bp = cookie1;
		vmPortOut(&r);
		return (uint32_t)r.b == kVmRpcBulk;
	}
	bool send(const char *s) { return send(s, (uint32_t)strlen(s)); }

	// *n = 0: no message. A longer one than fits is cut off. p gets a 0 at its end.
	bool receive(char *p, uint32_t size, uint32_t *n)
	{
		VmRegs r;
		*n = 0;
		const uint32_t st = step(kVmRpcGetLength, 0, &r);
		if (!(st & kVmRpcOK)) return false;
		if (!(st & kVmRpcWaiting) || !(uint32_t)r.b) return true;
		const uint32_t len = (uint32_t)r.b < size ? (uint32_t)r.b : size - 1, data = (uint32_t)r.d >> 16;
		memset(p, 0, size);
		r = {};
		r.a = kVmMagic;
		r.b = kVmRpcBulk;
		r.c = len;
		r.d = id << 16 | kVmPortBulk;
		r.si = cookie1;
		r.di = (uint64_t)(uintptr_t)p;
		r.bp = cookie2;
		vmPortIn(&r);
		if ((uint32_t)r.b != kVmRpcBulk) return false;
		if (!(step(kVmRpcGetEnd, data, &r) & kVmRpcOK)) return false;
		*n = len;
		return true;
	}
};

// Polled: tick() says in how many ms it wants to run again (0: never, nobody is there)
struct VmScreenTools {
	enum { kPollMs = 500, kErrorMs = 1000, kReopenMs = 15000, kTries = 4, kBurst = 64 };
	VmChannel in;
	bool greeted = false, empty = false, wanted = false, told = false;
	uint32_t failed = 0, errors = 0, w = 0, h = 0;
	char buf[512];

	// one request to the host on a channel of its own; its answer starts with "1 " if it took it
	bool ask(const char *s)
	{
		VmChannel out;
		uint32_t n = 0;
		if (!out.start(kVmRpcToHost)) return false;
		const bool ok = out.send(s) && out.receive(buf, sizeof buf, &n) && n >= 1 && buf[0] == '1';
		out.stop();
		return ok;
	}

	static bool number(const char **p, uint32_t *v)
	{
		while (**p == ' ') ++*p;
		if (**p < '0' || **p > '9') return false;
		for (*v = 0; **p >= '0' && **p <= '9'; ++*p) {
			*v = *v * 10 + (uint32_t)(**p - '0');
			if (*v > 65535) return false;
		}
		return true;
	}

	bool answer()
	{
		if (!strcmp(buf, "reset")) return in.send("OK ATR toolbox");
		if (!strcmp(buf, "ping")) return in.send("OK ");
		if (!strcmp(buf, "Capabilities_Register")) {
			if (!in.send("OK ")) return false;
			told = ask("tools.capability.resolution_set 1");
			told = ask("tools.capability.resolution_server toolbox 1") && told;
			ask("tools.set.version 2147483647");           // "managed by the guest": the host does not offer its own tools
			return true;
		}
		static const char size[] = "Resolution_Set ";
		if (!strncmp(buf, size, sizeof size - 1)) {
			const char *p = buf + sizeof size - 1;
			uint32_t a, b;
			if (number(&p, &a) && number(&p, &b) && a && b) {
				w = a;
				h = b;
				wanted = true;
				return in.send("OK ");
			}
		}
		return in.send("ERROR Unknown command");
	}

	uint32_t lost()
	{
		in.stop();
		return ++errors > 5 ? kReopenMs : kErrorMs;
	}

	uint32_t tick()
	{
		if (!in.open) {
			if (!in.start(kVmRpcFromHost)) return !greeted && ++failed >= kTries ? 0 : kReopenMs;
			greeted = true;
			empty = false;
			if (!in.send("OK ATR toolbox")) return lost();
		}
		// all that is waiting at once: while somebody drags the window's edge only the last size counts
		for (int i = 0; i < kBurst; i++) {
			uint32_t n;
			if (empty && !in.send("", 0)) return lost();
			if (!in.receive(buf, sizeof buf, &n)) return lost();
			empty = !n;
			if (!n) break;
			if (!answer()) return lost();
		}
		errors = 0;
		return kPollMs;
	}

	bool size(uint32_t *a, uint32_t *b)
	{
		if (!wanted) return false;
		wanted = false;
		*a = w;
		*b = h;
		return true;
	}
};
