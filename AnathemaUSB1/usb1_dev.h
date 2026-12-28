// SPDX-License-Identifier: BSD-2-Clause
// Part of struct Usb1 (usb1.h): ports, setting devices up, hubs, HID devices, and the turn of the thread.
// Port resets after uhci_portreset() and ohci_root_ctrl_start() of OpenBSD; hubs after chapter 11 of the USB 2.0 specification.

	int get(const Dev &d, unsigned a, uint8_t type, uint8_t req, uint16_t val, uint16_t idx, void *data, unsigned len)
	{
		return control((uint8_t)a, d.ls, d.mps, type, req, val, idx, data, len);
	}
	unsigned addr(const Dev &d) const { return (unsigned)(&d - dev) + 1; }

	// ---- ports, the controller's own and those of hubs
	enum { kPortOn = 1, kPortEnabled = 2, kPortSlow = 4, kPortBad = 8 };
	unsigned portState(uint8_t parent, unsigned port)
	{
		if (parent == 0xff) {
			if (ohci) {
				uint32_t v = r4(OHCI_RH_PORT_STATUS(port));
				if (v == 0xffffffff) return kPortBad;
				if (v & 0xffff0000) w4(OHCI_RH_PORT_STATUS(port), v & 0x001f0000);      // changes are cleared by writing them back
				return (v & 1 ? kPortOn : 0u) | (v & 2 ? kPortEnabled : 0u) | (v & 0x200 ? kPortSlow : 0u);
			}
			unsigned r = UHCI_PORTSC1 + 2 * (port - 1);
			uint32_t v = r2(r);
			if (v == 0xffff) return kPortBad;
			if (v & (UHCI_PORTSC_CSC | UHCI_PORTSC_POEDC)) w2(r, (v & UHCI_PORTSC_PE) | UHCI_PORTSC_CSC | UHCI_PORTSC_POEDC);
			return (v & UHCI_PORTSC_CCS ? kPortOn : 0u) | (v & UHCI_PORTSC_PE ? kPortEnabled : 0u) | (v & UHCI_PORTSC_LSDA ? kPortSlow : 0u);
		}
		Dev &d = dev[parent];
		uint8_t s[4];
		if (!d.used || get(d, addr(d), 0xa3, 0, 0, (uint16_t)port, s, 4) != 4) return kPortBad;
		for (unsigned b = 0; b < 5; b++)                                                // clear what changed
			if (s[2] & (1u << b)) get(d, addr(d), 0x23, 1, (uint16_t)(16 + b), (uint16_t)port, NULL, 0);
		return (s[0] & 1 ? kPortOn : 0u) | (s[0] & 2 ? kPortEnabled : 0u) | (s[1] & 2 ? kPortSlow : 0u);
	}

	bool portReset(uint8_t parent, unsigned port, bool *slow)
	{
		unsigned s = 0;
		if (parent != 0xff) {
			Dev &d = dev[parent];
			if (get(d, addr(d), 0x23, 3, 4, (uint16_t)port, NULL, 0) < 0) return false;
			for (int i = 0; i < 20; i++) {
				sleepFull(20);
				s = portState(parent, port);
				if (s & (kPortBad | kPortEnabled) || !(s & kPortOn)) break;
			}
		} else if (ohci) {
			w4(OHCI_RH_PORT_STATUS(port), 0x10);
			for (int i = 0; i < 10; i++) {
				sleepFull(10);
				if (!(r4(OHCI_RH_PORT_STATUS(port)) & 0x10)) break;
			}
			s = portState(parent, port);
		} else {
			unsigned r = UHCI_PORTSC1 + 2 * (port - 1);
			w2(r, UHCI_PORTSC_PR);
			sleepFull(50);
			w2(r, 0);
			hostSleep(h, 1);
			for (int i = 0; i < 10; i++) {                  // enabling it takes a few tries on some chips
				w2(r, UHCI_PORTSC_PE);
				sleepFull(10);
				s = portState(parent, port);
				if (s & (kPortBad | kPortEnabled) || !(s & kPortOn)) break;
			}
		}
		*slow = s & kPortSlow;
		sleepFull(10);
		return up && !(s & kPortBad) && (s & kPortOn) && (s & kPortEnabled);
	}

	void portOff(uint8_t parent, unsigned port)
	{
		if (!up) return;
		if (parent != 0xff) get(dev[parent], addr(dev[parent]), 0x23, 1, 1, (uint16_t)port, NULL, 0);
		else if (ohci) w4(OHCI_RH_PORT_STATUS(port), 1);
		else w2(UHCI_PORTSC1 + 2 * (port - 1), 0);
	}

	// ---- a device
	Dev *child(uint8_t parent, unsigned port)
	{
		for (auto &d : dev) if (d.used && d.parent == parent && d.port == port) return &d;
		return NULL;
	}

	void drop(Dev &d)
	{
		uint8_t me = (uint8_t)(&d - dev);
		for (auto &p : pipe) if (p.used && p.dev == me) {
			letGo(p);
			void *hid = p.hid;
			p.hid = NULL;
			closePipe(p);
			for (auto &k : hids) if (hid && k.hid == hid) { k.hid = NULL; hostHidGone(h, hid); }
		}
		for (auto &c : dev) if (c.used && c.parent == me && c.depth > d.depth) drop(c);         // five hubs deep at the most
		d.used = false;
	}

	// everything the controller knew is gone; macOS keeps its HID devices until `ms` from now
	void park(unsigned ms)
	{
		for (auto &p : pipe) { if (p.used) letGo(p); p.used = p.armed = false; p.hid = NULL; }
		for (auto &d : dev) d.used = false;
		for (auto &k : hids) k.here = false;
		parkedUntil = hostNow(h) + ms;
	}

	void unpark(bool all)
	{
		for (auto &k : hids) if (k.hid && !k.here && (all || hostNow(h) >= parkedUntil)) { void *hid = k.hid; k.hid = NULL; hostHidGone(h, hid); }
	}

	// 1: works, 0: nothing for us, below 0: failed, may work at another try
	int attach(uint8_t parent, unsigned port)
	{
		Dev *d = NULL;
		for (auto &f : dev) if (!f.used) { d = &f; break; }
		if (!d) { hostLog(h, "too many devices: one is left out"); return 0; }
		memset(d, 0, sizeof(*d));
		d->parent = parent; d->port = (uint8_t)port; d->mps = 8;
		d->depth = parent == 0xff ? 0 : (uint8_t)(dev[parent].depth + 1);
		d->path = parent == 0xff ? port : dev[parent].path << 4 | port;
		if (d->depth > 5) return 0;
		if (!portReset(parent, port, &d->ls)) return kErrIO;
		d->used = true;
		int r = configure(*d);
		if (r <= 0) { if (d->used) drop(*d); if (up) portOff(parent, port); }
		return r;
	}

	int configure(Dev &d)
	{
		uint8_t b[18] = {};
		unsigned a = addr(d);
		int r = get(d, 0, 0x80, 6, 0x100, 0, b, 8);
		if (r < 0) return r;
		if (r < 8 || b[1] != 1 || (b[7] != 8 && (d.ls || (b[7] != 16 && b[7] != 32 && b[7] != 64)))) return kErrOdd;
		d.mps = b[7];
		if ((r = get(d, 0, 0x00, 5, (uint16_t)a, 0, NULL, 0)) < 0) return r;
		sleepFull(10);
		if ((r = get(d, a, 0x80, 6, 0x100, 0, b, 18)) < 0) return r;
		if (r < 18) return kErrOdd;
		d.vendor = (uint16_t)(b[8] | b[9] << 8); d.product = (uint16_t)(b[10] | b[11] << 8);
		uint8_t dclass = b[4], iname = b[15];
		uint16_t release = (uint16_t)(b[12] | b[13] << 8);

		uint8_t c[1024];
		if ((r = get(d, a, 0x80, 6, 0x200, 0, c, 9)) < 0) return r;
		unsigned total = (unsigned)(c[2] | c[3] << 8);
		if (r < 9 || c[1] != 2 || total < 9) return kErrOdd;
		if (total > sizeof(c)) total = sizeof(c);
		if ((r = get(d, a, 0x80, 6, 0x200, 0, c, total)) < 0) return r;
		if (r < 9 || c[1] != 2) return kErrOdd;
		total = (unsigned)r;
		if ((r = get(d, a, 0x00, 9, c[5], 0, NULL, 0)) < 0) return r;
		if (dclass == 9) return hub(d, c, total);

		char name[64] = "";
		if (iname) string(d, iname, name, sizeof(name));
		int found = 0;
		bool refused = false;
		const uint8_t *in = NULL, *hd = NULL;
		for (unsigned i = 0; i + 2 <= total && c[i] >= 2 && c[i] <= total - i; i += c[i]) {
			const uint8_t *e = c + i;
			if (e[1] == 4) { in = e[0] >= 9 && e[5] == 3 && !e[3] ? e : NULL; hd = NULL; }
			else if (e[1] == 0x21 && in && e[0] >= 9 && e[6] == 0x22) hd = e;
			else if (e[1] == 5 && in && hd && e[0] >= 7 && (e[2] & 0x80) && (e[3] & 3) == 3) {
				r = hid(d, in, hd, e, release, name);
				in = NULL;
				if (r == kErrNotTaken) { refused = true; continue; }    // its other half may do
				if (r < 0) return r;
				found += r;
			}
		}
		if (!found && refused) return kErrNotTaken;             // a moment without memory: port() tries again
		if (!found) hostLog(h, "%04x:%04x is no keyboard, mouse or hub: left alone", d.vendor, d.product);
		return found ? 1 : 0;
	}

	void string(Dev &d, uint8_t index, char *out, unsigned size)
	{
		uint8_t s[128];
		int r = get(d, addr(d), 0x80, 6, (uint16_t)(0x300 | index), 0x409, s, 126);
		if (r < 4 || s[1] != 3) return;
		unsigned n = (unsigned)r < s[0] ? (unsigned)r : s[0], o = 0;
		for (unsigned i = 2; i + 1 < n && o + 1 < size; i += 2) out[o++] = s[i + 1] || s[i] < 32 || s[i] > 126 ? '?' : (char)s[i];
		out[o] = 0;
	}

	Pipe *newPipe(Dev &d, const uint8_t *e)
	{
		unsigned mps = (unsigned)(e[4] | e[5] << 8) & 0x7ff;
		if (!mps || mps > (d.ls ? 8u : 64u) || !(e[2] & 15)) return NULL;
		for (auto &p : pipe) if (!p.used) {
			memset(&p, 0, sizeof(p));
			p.dev = (uint8_t)(&d - dev); p.ep = e[2] & 15; p.mps = (uint8_t)mps;
			openPipe(p, e[6] ? e[6] : 1);
			return &p;
		}
		return NULL;
	}

	int hid(Dev &d, const uint8_t *in, const uint8_t *hd, const uint8_t *e, uint16_t release, const char *name)
	{
		static uint8_t desc[2][kCtlData];               // two controllers may do this at once
		static uint8_t busy[2];
		unsigned n = (unsigned)(hd[7] | hd[8] << 8), a = addr(d), iface = in[2];
		if (!n || n > kCtlData) return 0;
		unsigned which = 0;
		while (__atomic_exchange_n(&busy[which], 1, __ATOMIC_ACQUIRE)) {
			which ^= 1;
			if (!which) hostSleep(h, 5);
			if (hostStopping(h)) return kErrGone;
		}
		uint8_t *rd = desc[which];
		get(d, a, 0x21, 0x0a, 0, (uint16_t)iface, NULL, 0);                             // speak only when something changes; many don't know it
		int r = in[6] ? get(d, a, 0x21, 0x0b, 1, (uint16_t)iface, NULL, 0) : 0;        // full reports, not the firmware's short ones
		if (r == kErrStall || r >= 0) r = get(d, a, 0x81, 6, 0x2200, (uint16_t)iface, rd, n);
		int done = r;
		if (r > 0) done = publish(d, in, hd, e, release, name, rd, (unsigned)r);
		else if (!r) done = kErrOdd;
		__atomic_store_n(&busy[which], 0, __ATOMIC_RELEASE);
		return done;
	}

	// false: the controller went away meanwhile, so it has to be said again. A device that refuses is not asked twice.
	bool send(Parked &k, OutReport &o)
	{
		Dev &d = dev[pipe[k.pipe].dev];
		get(d, addr(d), 0x21, 9, (uint16_t)(o.type << 8 | o.id), k.interface, o.data, o.bytes);
		return up;
	}
	int publish(Dev &d, const uint8_t *in, const uint8_t *hd, const uint8_t *e, uint16_t release, const char *name, const uint8_t *rd, unsigned n)
	{
		ReportSizes sizes;
		if (!reportSizes(rd, n, &sizes)) { hostLog(h, "%04x:%04x describes its reports wrongly: left alone", d.vendor, d.product); return 0; }
		uint32_t sum = 2166136261u;
		for (unsigned i = 0; i < n; i++) sum = (sum ^ rd[i]) * 16777619u;
		Parked *slot = NULL;
		for (auto &k : hids) if (k.hid && !k.here && k.path == d.path && k.vendor == d.vendor && k.product == d.product && k.interface == in[2] && k.sum == sum) slot = &k;
		bool again = slot;
		if (!slot) for (auto &k : hids) if (!k.hid) { slot = &k; break; }
		Pipe *p = slot ? newPipe(d, e) : NULL;
		if (!p) { hostLog(h, "no room for %04x:%04x", d.vendor, d.product); return 0; }
		p->sizes = sizes;
		if (!again) {
			HidInfo i = { d.vendor, d.product, release, in[6], in[7], in[2], hd[4], 0x55000000u | (d.path & 0xffffff), name, rd, n };
			slot->hid = hostHidNew(h, &i);
			if (!slot->hid) { closePipe(*p); return up ? kErrNotTaken : kErrGone; }
			slot->kept[0].bytes = 0; slot->due[0] = slot->due[1] = false;
			slot->path = d.path; slot->vendor = d.vendor; slot->product = d.product; slot->interface = in[2]; slot->sum = sum;
		}
		if (!up) return kErrGone;                       // the slot stays parked
		slot->here = true;
		if (slot->kept[0].bytes) slot->due[0] = true;   // macOS believes its lights are as it set them
		slot->pipe = (uint8_t)(p - pipe);
		p->hid = slot->hid;
		return 1;
	}

	int hub(Dev &d, const uint8_t *c, unsigned total)
	{
		uint8_t b[16] = {};
		int r = get(d, addr(d), 0xa0, 6, 0x2900, 0, b, 9);
		if (r < 0) return r;
		if (r < 7 || !b[2] || b[2] > 15) return kErrOdd;
		d.nports = b[2];
		for (unsigned p = 1; p <= d.nports; p++) if ((r = get(d, addr(d), 0x23, 3, 8, (uint16_t)p, NULL, 0)) < 0) return r;
		sleepFull(2u * b[5] + 20);
		for (unsigned i = 0; i + 2 <= total && c[i] >= 2 && c[i] <= total - i; i += c[i])
			if (c[i + 1] == 5 && c[i] >= 7 && (c[i + 2] & 0x80) && (c[i + 3] & 3) == 3) {
				Pipe *p = newPipe(d, c + i);
				if (!p) return 0;
				p->isHub = true;
				break;
			}
		d.hub = true;
		d.check = ~0u;
		return up ? 1 : kErrGone;
	}

	// a stalled or failing report pipe
	void mend()
	{
		for (auto &p : pipe) {
			if (!up || !p.used || p.armed) continue;
			if (p.errors >= 20) {
				// it answers nothing, yet nobody pulled it: once more from the start
				Dev d = dev[p.dev];
				drop(dev[p.dev]);           // its port is looked at again: enabled, but nobody there
				if (d.parent != 0xff && dev[d.parent].used) dev[d.parent].check |= 1u << d.port;
				continue;
			}
			if (p.retryAt != ~0ULL) continue;
			Dev &d = dev[p.dev];
			int r = get(d, addr(d), 0x02, 1, 0, 0x80 | p.ep, NULL, 0);
			if (!up || !p.used) return;
			unsigned u = kUPipe + 3 * (unsigned)(&p - pipe);
			p.toggle = 0;
			if (ohci) m->u[u].w[2] = m->u[u].w[2] & ~(uint32_t)OHCI_TOGGLECARRY;
			p.retryAt = hostNow(h) + (r < 0 ? 200 : 20u * p.errors);
		}
	}

	// `tries` counts per port until something else is plugged in: 3 = failed, from now on once in ten seconds; kNotOurs = works, but is nothing for us
	enum { kNotOurs = 255 };
	void port(uint8_t parent, unsigned n, uint8_t &tries)
	{
		unsigned s = portState(parent, n);
		if (s & kPortBad || !up) return;
		Dev *d = child(parent, n);
		if (d && (!(s & kPortOn) || !(s & kPortEnabled))) { drop(*d); d = NULL; tries = 0; if (!up) return; }
		if (!(s & kPortOn)) { tries = 0; return; }
		if (d || tries == kNotOurs || (tries >= 3 && !again)) return;
		sleepFull(100);                                 // the plug bounces
		if (!up || !(portState(parent, n) & kPortOn)) return;
		int r = attach(parent, n);
		if (r == 1) { tries = 0; return; }
		if (!up) return;
		if (r == 0) { tries = kNotOurs; return; }
		if (tries < 4 && ++tries == 3) hostLog(h, "a device in port %u can't be set up (%d): tried again every 10 seconds", n, r);
	}

	bool stillUp()
	{
		uint64_t now = hostNow(h);
		if (!answers()) { fail("the controller answered nothing"); return false; }
		uint32_t f = frameNow();
		if (f != frame) frame = f, frameAt = now;
		else if (now - frameAt > 100) { fail(!ohci && (r2(UHCI_STS) & (UHCI_STS_HSE | UHCI_STS_HCPE)) ? "the controller stopped after an error" : "the controller stands still"); return false; }
		if (broken && now - upSince > 60000) broken = 0;
		return true;
	}

	// One round. Returns how long the thread may sleep.
	unsigned turn()
	{
		if (asleep) return 1000;
		if (!up) {
			unpark(false);
			if (hostNow(h) < recoverAt) return 100;
			if (!hostBack(h)) { recoverAt = hostNow(h) + 1000; return 100; }
			resets++;
			if (!begin()) return 100;
		}
		service();
		if (!up || !stillUp()) return 100;
		OutReport o;
		for (int i = 0; i < 8 && up && hostNextOut(h, &o); i++)
			for (auto &k : hids) if (k.hid && k.hid == o.hid && o.bytes <= sizeof(o.data)) {
				bool feature = o.type == 3;
				k.kept[feature] = o;
				k.due[feature] = !k.here || !send(k, o);
				break;
			}
		// what was said while its controller was asleep or reset, and the lights a port reset has put out
		for (auto &k : hids) for (int f = 0; f < 2 && up; f++) if (k.hid && k.here && k.due[f]) k.due[f] = !send(k, k.kept[f]);
		mend();
		again = up && hostNow(h) >= againAt;
		if (again) {
			againAt = hostNow(h) + 10000;
			portsAt = 0;
			for (auto &d : dev) if (d.used && d.hub) for (unsigned n = 1; n <= d.nports; n++) if (d.tries[n] >= 3 && d.tries[n] != kNotOurs) d.check |= 1u << n;
		}
		if (up && hostNow(h) >= portsAt) {
			portsAt = hostNow(h) + 100;
			for (unsigned n = 1; n <= nports && up && !hostStopping(h); n++) port(0xff, n, rootTries[n]);
		}
		for (auto &d : dev) {
			if (!up || !d.used || !d.hub || !d.check) continue;
			uint32_t c = d.check;
			d.check = 0;
			for (unsigned n = 1; n <= d.nports && up && d.used && !hostStopping(h); n++) if (c & (1u << n)) {
				port((uint8_t)(&d - dev), n, d.tries[n]);
				if (up && d.used && d.tries[n] && d.tries[n] < 3) d.check |= 1u << n;
			}
		}
		if (up) unpark(false);
		return clocked ? 8 : 50;
	}

	void sleepNow()
	{
		if (asleep) return;
		if (up) { up = false; halt(); }
		park(8000);
		asleep = true;
	}
	void wakeNow()
	{
		if (!asleep) return;
		asleep = false;
		broken = 0;
		parkedUntil = hostNow(h) + 8000;                // the USB 2.0 controller first has to hand the port over again
		recoverAt = 0;
	}
	void finish()
	{
		if (up) { up = false; halt(); }
		park(0);
		unpark(true);
	}
