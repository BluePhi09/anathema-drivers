// SPDX-License-Identifier: MIT
// What macOS may ask of a network card (part of harness.cpp): another address, everybody's frames, multicast, a tag for a virtual
// network, a fixed speed. Each is judged by the frames that come through afterwards, never by what the driver answers; and again after
// down and up and after sleep, asked twice, and asked while the card is down.
static std::vector<uint8_t> to(const uint8_t *dst, uint32_t n) { auto f = frame(false, n); f.resize(200); memcpy(&f[0], dst, 6); return f; }
static bool takes(const uint8_t *dst) {   // three tries: a frame may meet a chip that is just starting
	for (int i = 0; i < 3; i++) { auto f = to(dst, serial++); up.clear(); toCard(f); for (int k = 0; k < 10; k++) { usleep(1500); go(5); } for (auto &g : up) if (g.size() >= f.size() && !memcmp(&g[0], &f[0], f.size())) return true; }
	return false;
}
static void sleepWake() { drv->disable(nif); drv->setPowerState(0, drv); uint32_t c = ccfg(4, 2); qmpDo("\"system_reset\""); usleep(100000); setupDevice(c); drv->setPowerState(1, drv); }
static void upAgain() { enable(); linkWait(12000); go(1200); }
static void downUp() { drv->disable(nif); upAgain(); }
static const uint8_t stranger[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

static void everybody() {
	check(!takes(stranger) && takes(mac), "a frame for somebody else isn't taken, ours is");
	drv->setPromiscuousMode(true); check(takes(stranger) && takes(mac), "promiscuous: somebody else's too");
	drv->setPromiscuousMode(true); downUp(); check(takes(stranger), "promiscuous after down and up");
	sleepWake(); upAgain(); check(takes(stranger), "promiscuous after sleep");
	drv->setPromiscuousMode(false); check(!takes(stranger) && takes(mac), "no longer promiscuous");
	drv->disable(nif); drv->setPromiscuousMode(true); upAgain(); check(takes(stranger), "promiscuous, asked while down");
	for (int i = 0; i < 9; i++) drv->setPromiscuousMode(i & 1); check(!takes(stranger) && takes(mac), "on and off quickly, off in the end"); traffic("after promiscuous mode"); }

static void groups() {
	IOEthernetAddress l[3] = {{{0x01, 0, 0x5e, 0, 0, 0xfb}}, {{0x33, 0x33, 0, 0, 0, 0xfb}}, {{0x01, 0, 0x5e, 0x7f, 0xff, 0xfa}}}; static const uint8_t all[6] = {255, 255, 255, 255, 255, 255};
	auto got = [&] { return (int)takes(l[0].bytes) + takes(l[1].bytes) + takes(l[2].bytes); };
	drv->setMulticastMode(false); check(takes(all), "broadcast"); int none = got(); printf("note  groups: %d of 3 taken with an empty list\n", none);
	drv->setMulticastMode(true); drv->setMulticastList(l, 3); check(got() == 3, "the three groups asked for are taken"); downUp(); check(got() == 3, "after down and up"); sleepWake(); upAgain(); check(got() == 3, "after sleep");
	drv->setMulticastList(l, 1); check(takes(l[0].bytes), "one left of three"); int rest = (int)takes(l[1].bytes) + takes(l[2].bytes); printf("note  groups: %d of 2 that were given up still taken\n", rest);
	std::vector<IOEthernetAddress> many(600); for (size_t i = 0; i < many.size(); i++) many[i] = {{0x33, 0x33, 1, 2, (uint8_t)(i >> 8), (uint8_t)i}};
	drv->setMulticastList(&many[0], many.size()); check(takes(many[0].bytes) && takes(many[299].bytes) && takes(many[599].bytes), "600 groups");
	drv->setPromiscuousMode(true); drv->setPromiscuousMode(false); check(takes(many[599].bytes) && !takes(stranger), "the groups outlive promiscuous mode");
	drv->disable(nif); drv->setMulticastList(l, 2); upAgain(); check(takes(l[1].bytes), "asked while down"); drv->setMulticastMode(false); check(takes(all) && takes(mac), "without groups"); traffic("after the groups"); }

static void address() {
	uint8_t own[6]; memcpy(own, mac, 6); IOEthernetAddress a = {{0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0x01}}, b = {{0x06, 0x12, 0x34, 0x56, 0x78, 0x9a}}, o; memcpy(o.bytes, own, 6);
	auto now = [&](const IOEthernetAddress &x) { memcpy(mac, x.bytes, 6); };
	check(drv->setHardwareAddress(&a) == kIOReturnSuccess, "another address: the driver takes it"); linkWait(12000); go(1200); now(a); check(takes(a.bytes) && !takes(own), "frames for the new address are taken, for the old one not"); traffic("with another address");
	drv->setHardwareAddress(&a); linkWait(12000); go(1200); check(takes(a.bytes), "the same once more"); downUp(); check(takes(a.bytes) && !takes(own), "after down and up"); sleepWake(); upAgain(); check(takes(a.bytes) && !takes(own), "after sleep");
	drv->disable(nif); drv->setHardwareAddress(&b); upAgain(); now(b); check(takes(b.bytes) && !takes(a.bytes), "asked while down");
	drv->setHardwareAddress(&a); drv->setHardwareAddress(&b); drv->setHardwareAddress(&o); linkWait(12000); go(1200); now(o); check(takes(own) && !takes(b.bytes), "three quickly, the card's own in the end"); traffic("with its own address"); }

static void tagged() {
	check(drv->getFeatures() & kIONetworkFeatureSoftwareVlan, "macOS is told that frames with a tag fit (getFeatures)");
	auto tag = [](std::vector<uint8_t> f, size_t n) { f.resize(n); for (size_t i = 60; i < n; i++) f[i] = (uint8_t)(i * 5); static const uint8_t t[4] = {0x81, 0, 0x60, 0x2a}; memcpy(&f[12], t, 4); f[16] = 0x88; f[17] = 0xb5; return f; };
	auto bare = [](std::vector<uint8_t> f) { f.erase(f.begin() + 12, f.begin() + 16); return f; };      // Linux takes the tag out before a tap's reader sees the frame
	for (size_t n : {64, 600, 1514, 1515, 1517, 1518}) { bool in = false, out = false;
		for (int i = 0; i < 3 && !(in && out); i++) { auto f = tag(frame(false, serial++), n), g = tag(frame(true, serial++), n); up.clear(); wire.clear(); toCard(f); auto *m = new fake_mbuf; m->d = g; waiting.push_back(m); drain();
			for (int k = 0; k < 10; k++) { usleep(1500); go(5); } for (auto &u : up) in |= u == f; for (auto &w : wire) out |= w == (tap ? bare(g) : g); }
		check(in && out, "tagged, %zu bytes: %s, %s", n, out ? "sent whole" : "NOT sent whole", in ? "received whole" : "NOT received whole"); }
	traffic("after tagged frames"); }

static void speeds() {
	std::vector<const IONetworkMedium *> all(IONetworkMedium::offered, IONetworkMedium::offered + IONetworkMedium::offers); check(!drv->badMedium, "the link is reported with a medium that is offered"); unsigned n = 0;
	for (auto *m : all) { IOReturn r = drv->selectMedium(m); if (r != kIOReturnSuccess) { printf("note  speeds: %llu Mbit/s, type %#x refused (%#x)\n", (unsigned long long)m->speed / 1000000, m->type, r); continue; }
		n++; go(200); bool is = linkWait(12000); if (!is && !strcmp(chip->name, "igb") && m->speed && m->speed < 1000000000) { printf("note  speeds: %llu Mbit/s: QEMU's igb says link in the PHY but not in STATUS\n", (unsigned long long)m->speed / 1000000); continue; } check(is, "%llu Mbit/s, type %#x: a link", (unsigned long long)m->speed / 1000000, m->type);
		if (is && m->speed && drv->speed != m->speed) printf("note  speeds: asked for %llu, the link says %llu Mbit/s\n", (unsigned long long)m->speed / 1000000, (unsigned long long)drv->speed / 1000000); if (is) traffic("at this speed", 10); }
	if (!strcmp(chip->name, "aq")) { lieAt = 0x370; lieBits = 0; for (unsigned bit = 4; bit <= 11; bit++) { drv->disable(nif); lieBits = 1u << bit; enable(); go(2500); } drv->disable(nif); lieBits = 0; upAgain();   // the link at every speed, also one this chip isn't made for
		check(!drv->badMedium, "a link faster than the chip: no medium that isn't offered"); drv->badMedium = false; }
	check(n > 0, "%u of %zu speeds taken", n, all.size()); for (int k = 0; k < 2; k++) for (auto *m : all) drv->selectMedium(m);
	drv->disable(nif); for (auto *m : all) drv->selectMedium(m); drv->selectMedium(all[0]); check(all[0]->type == kIOMediumEthernetAuto, "the first is automatic"); upAgain(); traffic("automatic again, asked while down"); check(!drv->badMedium, "each link was reported with a medium that is offered"); }

static void often() {
	check(drv->enable(nif) == kIOReturnSuccess, "enable() a second time"); traffic("after up, up"); for (int i = 0; i < 12; i++) { drv->disable(nif); if (drv->fq) drv->fq->running = false; enable(); if (i & 1) go(i * 7); } traffic("12 times down and up quickly");
	drv->disable(nif); drv->setPowerState(0, drv); touched = 0; IOEthernetAddress g = {{0x01, 0, 0x5e, 0, 0, 0xfb}}, a = {{0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0x02}}, o; memcpy(o.bytes, mac, 6);
	drv->setPromiscuousMode(true); drv->setMulticastMode(true); drv->setMulticastList(&g, 1); drv->setHardwareAddress(&a); drv->selectMedium(IONetworkMedium::offered[0]); if (touched) printf("note  often: asked while asleep: %u accesses\n", touched);   /* harmless while it has power: the scenario d3 judges a card that has none */
	uint32_t c = ccfg(4, 2); qmpDo("\"system_reset\""); usleep(100000); setupDevice(c); drv->setPowerState(1, drv); upAgain(); check(takes(stranger) && takes(g.bytes) && takes(a.bytes), "asked while asleep, done after waking");
	drv->setPromiscuousMode(false); drv->setMulticastMode(false); drv->setHardwareAddress(&o); linkWait(12000); go(1200); traffic("as before"); }

static const struct { const char *name; void (*run)(); } commands[] = {{"everybody", everybody}, {"groups", groups}, {"address", address}, {"tagged", tagged}, {"speeds", speeds}, {"often", often}};
