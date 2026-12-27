// SPDX-License-Identifier: MIT
// The upper side of btfront: a controller with one port and the made-up adapter in it. Part of main.m.
@interface Ep : NSObject { @public IOUSBHostCIEndpointStateMachine *sm; uint8_t setup[8]; NSMutableData *data; NSUInteger off; bool stall; } @end
@implementation Ep @end
static IOUSBHostControllerInterface *hc; static NSMutableDictionary<NSNumber *, IOUSBHostCIDeviceStateMachine *> *dsm; static NSMutableDictionary<NSNumber *, Ep *> *eps; static bool shown; static uint8_t config, alts[8];
static mach_timebase_info_data_t tb; static uint64_t t0;

static bool trace;                                        // --trace: what macOS asks of the controller; kinds and numbers, no contents
static int latency = 1, fast, sco, rate, tmo = 1, attr, intv, isz;                        // tests only: 2^latency ms told to macOS; high speed; sco 1: interface 1 without endpoints, 2: its endpoints as interrupt pipes, 3: no interface 1
static NSData *shape(NSData *c) {
	NSMutableData *o = [NSMutableData data]; const uint8_t *p = c.bytes; int n = (int)c.length, itf = -1; uint8_t e[9];
	for (int i = 0; i + 2 <= n && p[i] >= 2 && i + p[i] <= n; i += p[i]) { int l = p[i], t = p[i + 1]; if (t == 4 && l >= 9) itf = p[i + 2]; if (t == 11 && l >= 8) itf = p[i + 2];
		if (sco == 3 && itf >= 1) continue; if (sco == 1 && itf == 1 && t == 5) continue;
		if (l > 9 || (t != 4 && t != 5)) { [o appendBytes:p + i length:l]; continue; } memcpy(e, p + i, l); if (sco == 1 && itf == 1 && t == 4) e[4] = 0; if (sco == 2 && itf == 1 && t == 5) { e[3] = 3; if (!(e[4] | e[5])) e[4] = 1; } if (itf == 1 && t == 5) { if (attr) e[3] = (uint8_t)attr; if (intv) e[6] = (uint8_t)intv; if (isz) e[4] = (uint8_t)isz, e[5] = isz >> 8; } if (fast && t == 5 && (e[3] & 3) == 2) e[4] = 0, e[5] = 2; [o appendBytes:e length:l]; }
	uint8_t *q = o.mutableBytes; q[2] = (uint8_t)o.length; q[3] = o.length >> 8; if (sco == 3) q[4] = 1; return o;
}
static void request(Ep *e) {                             // the setup packet is there
	const uint8_t *s = e->setup; int val = s[2] | s[3] << 8, want = s[6] | s[7] << 8; e->data = [NSMutableData data]; e->off = 0; e->stall = false;
	if (trace && (s[0] & 0x60) != 0x20) LOG("ask %02x %02x value %04x index %04x length %d", s[0], s[1], val, s[4] | s[5] << 8, want);
	if ((s[0] & 0x60) == 0x20) { if (s[0] & 0x80) e->stall = true; return; }          // a command: its bytes follow
	switch (s[0] << 8 | s[1]) {
	case 0x8006: switch (val >> 8) {
		case 1: { uint8_t d[18]; memcpy(d, devDesc.bytes, 18); d[8] = (uint8_t)showVendor; d[9] = showVendor >> 8; d[10] = (uint8_t)showProduct; d[11] = showProduct >> 8; d[14] = 1; d[15] = 2; d[16] = 0; d[17] = 1; [e->data appendBytes:d length:18]; break; }
		case 2: [e->data appendData:cfgDesc]; break;
		case 3: if (!(val & 255)) { [e->data appendBytes:"\4\3\11\4" length:4]; break; }
			{ const char *t = (val & 255) == 1 ? "Anathema" : product ? product : "Bluetooth adapter"; uint8_t h[2] = { (uint8_t)(2 + 2 * strlen(t)), 3 }; [e->data appendBytes:h length:2]; for (; *t; t++) [e->data appendBytes:(char[2]){ *t, 0 } length:2]; break; }
		default: e->stall = true; } break;
	case 0x0009: config = (uint8_t)val; break; case 0x8008: [e->data appendBytes:&config length:1]; break;
	case 0x8000: case 0x8100: case 0x8200: [e->data appendBytes:"\0\0" length:2]; break;
	case 0x010b: alts[s[4] & 7] = (uint8_t)val; break; case 0x810a: [e->data appendBytes:&alts[s[4] & 7] length:1]; break;
	case 0x0001: case 0x0003: case 0x0101: case 0x0103: case 0x0201: case 0x0203: break;
	default: e->stall = true; }                      // makers' own requests: none, the chip isn't the one the number says
	if ((int)e->data.length > want) e->data.length = want;
}
static void pump(Ep *e) {
	while (e->sm.endpointState == IOUSBHostCIEndpointStateActive) {
		const IOUSBHostCIMessage *m = e->sm.currentTransferMessage; if (!m || !(m->control & IOUSBHostCIMessageControlValid)) return;
		IOUSBHostCIMessageStatus st = IOUSBHostCIMessageStatusSuccess; NSUInteger n = 0, room = m->data0 & IOUSBHostCINormalTransferData0Length; NSError *err = nil; uint8_t *p = (uint8_t *)(uintptr_t)m->data1; int a = (int)e->sm.endpointAddress;
		switch (IOUSBHostCIMessageTypeFromMessage(m)) {
		case IOUSBHostCIMessageTypeSetupTransfer: memcpy(e->setup, &m->data1, 8); request(e); break;
		case IOUSBHostCIMessageTypeStatusTransfer: if (e->stall) st = IOUSBHostCIMessageStatusStallError; else if ((e->setup[0] & 0xe0) == 0x20) front_command(&F, e->data.bytes, e->data.length, ms()); break;
		case IOUSBHostCIMessageTypeNormalTransfer:
			if (!(a & 15)) { if (e->stall) { st = IOUSBHostCIMessageStatusStallError; break; }
				if (e->setup[0] & 0x80) { n = MIN(room, e->data.length - e->off); memcpy(p, (uint8_t *)e->data.bytes + e->off, n); e->off += n; } else if (e->data.length + room <= 4096) { n = room; [e->data appendBytes:p length:n]; } else st = IOUSBHostCIMessageStatusStallError; break; }
			if (a == 0x81 || a == 0x82) { NSMutableArray<NSData *> *l = toHost[a == 0x82]; NSData *d = l.firstObject; if (!d) return;       // nothing to say: the transfer stays
				n = MIN(room, d.length - e->off); memcpy(p, (uint8_t *)d.bytes + e->off, n); e->off += n; if (e->off == d.length) { [l removeObjectAtIndex:0]; e->off = 0; } break; }
			if (a == 0x02) { Real *r = real; n = room; if (!r || !F.here || !n) break;                     // no adapter: its connections are gone too
				if (r->outs >= 8) return; NSError *x = nil; r->outs++;
				if (![r->out enqueueIORequestWithData:[NSMutableData dataWithBytes:p length:n] completionTimeout:0 error:&x completionHandler:^(IOReturn s, NSUInteger k) { dispatch_async(q, ^{ r->outs--; if (s && s != kIOReturnAborted && !r->dead && ++r->errors > 20) again(r, "data not taken"); pumpAll(); }); }]) r->outs--; break; }
			return;
		default: if (trace) LOG("%s waits at %#x", IOUSBHostCIMessageTypeToString(IOUSBHostCIMessageTypeFromMessage(m)), a); return; }                       // Link: the next doorbell. Isochronous (the microphone's way): not yet, it stays
		if (![e->sm enqueueTransferCompletionForMessage:m status:st transferLength:n error:&err]) { LOG("completion refused: %#lx", (long)err.code); return; }
	}
}
static void pumpAll(void) { for (Ep *e in eps.allValues) pump(e); Real *r = real; for (int k = 0; r && k < 2; k++) while (r->parked[k] && toHost[k].count < 128) { r->parked[k]--; arm(r, k); } }
static void setLink(IOUSBHostCIPortStateMachine *p, IOUSBHostCILinkState l) { NSError *e = nil;
	if (![p updateLinkState:l speed:!shown ? IOUSBHostCIDeviceSpeedNone : fast ? IOUSBHostCIDeviceSpeedHigh : IOUSBHostCIDeviceSpeedFull inhibitLinkStateChange:YES error:&e]) LOG("link state refused: %#lx", (long)e.code); }
static void showDevice(void) { if (shown || !hc) return; shown = true; cfgDesc = shape(cfgDesc); NSError *e = nil; IOUSBHostCIPortStateMachine *p = [hc getPortStateMachineForPort:1 error:&e]; if (p.powered) { p.connected = YES; setLink(p, IOUSBHostCILinkStatePolling); } LOG("shown to macOS as %04x:%04x", showVendor, showProduct); }

static void frames(void) {                               // the controller's clock; macOS asks for it itself only now and then, and reads 0 until it knows it
	uint64_t u = 1000000ull * tb.denom / tb.numer, f = (mach_absolute_time() - t0) / u; IOUSBHostCIControllerStateMachine *s = hc.controllerStateMachine; NSError *e = nil;
	if (s.controllerState == IOUSBHostCIControllerStateActive && ![s enqueueUpdatedFrame:f timestamp:t0 + f * u error:&e] && trace) LOG("clock refused: %#lx", (long)e.code);
}
static void command(IOUSBHostCIMessage c) {
	IOUSBHostCIMessageType t = IOUSBHostCIMessageTypeFromMessage(&c); NSError *e = nil; IOUSBHostCIMessageStatus ok = IOUSBHostCIMessageStatusSuccess; BOOL r = NO; int a = c.data0 & 255; NSNumber *k = @(c.data0 & 0xffff);
	if (trace) LOG("%s %#x %#llx", IOUSBHostCIMessageTypeToString(t), c.data0, t >= IOUSBHostCIMessageTypeEndpointCreate ? 0ull : (unsigned long long)c.data1);
	if (t <= IOUSBHostCIMessageTypeControllerFrameNumber) { IOUSBHostCIControllerStateMachine *s = hc.controllerStateMachine; if ([s inspectCommand:&c error:&e]) {
		if (t == IOUSBHostCIMessageTypeControllerFrameNumber) { uint64_t u = 1000000ull * tb.denom / tb.numer, f = (mach_absolute_time() - t0) / u; r = [s respondToCommand:&c status:ok frame:f timestamp:t0 + f * u error:&e]; } else r = [s respondToCommand:&c status:ok error:&e]; } }
	else if (t <= IOUSBHostCIMessageTypePortStatus) { IOUSBHostCIPortStateMachine *p = [hc getPortStateMachineForCommand:&c error:&e]; bool on = false; if (p && [p inspectCommand:&c error:&e]) { switch (t) {
		case IOUSBHostCIMessageTypePortPowerOn: p.powered = YES; on = shown; break; case IOUSBHostCIMessageTypePortPowerOff: p.powered = NO; break;
		case IOUSBHostCIMessageTypePortResume: setLink(p, IOUSBHostCILinkStateU0); break; case IOUSBHostCIMessageTypePortReset: config = 0; memset(alts, 0, sizeof alts); setLink(p, shown ? IOUSBHostCILinkStateU0 : IOUSBHostCILinkStateRxDetect); break;
		case IOUSBHostCIMessageTypePortSuspend: setLink(p, IOUSBHostCILinkStateU3); break; case IOUSBHostCIMessageTypePortDisable: [p updateLinkState:IOUSBHostCILinkStateDisabled speed:IOUSBHostCIDeviceSpeedNone inhibitLinkStateChange:YES error:&e]; break; default: break; }
		r = [p respondToCommand:&c status:ok error:&e]; if (on) { p.connected = YES; setLink(p, IOUSBHostCILinkStatePolling); } } }
	else if (t == IOUSBHostCIMessageTypeDeviceCreate) { IOUSBHostCIDeviceStateMachine *s = [[IOUSBHostCIDeviceStateMachine alloc] initWithInterface:hc command:&c error:&e]; int n = 1; while (dsm[@(n)] && n < 127) n++; if (s) { dsm[@(n)] = s; r = [s respondToCommand:&c status:ok deviceAddress:n error:&e]; } }
	else if (t <= IOUSBHostCIMessageTypeDeviceUpdate) { IOUSBHostCIDeviceStateMachine *s = dsm[@(a)]; if (s && [s inspectCommand:&c error:&e]) { r = [s respondToCommand:&c status:ok error:&e]; if (t == IOUSBHostCIMessageTypeDeviceDestroy) [dsm removeObjectForKey:@(a)]; } }
	else if (t == IOUSBHostCIMessageTypeEndpointCreate) { Ep *p = [Ep new]; p->sm = [[IOUSBHostCIEndpointStateMachine alloc] initWithInterface:hc command:&c error:&e]; if (p->sm) { eps[k] = p; r = [p->sm respondToCommand:&c status:ok error:&e]; } }
	else { Ep *p = eps[k]; if (p && [p->sm inspectCommand:&c error:&e]) { r = [p->sm respondToCommand:&c status:ok error:&e]; if (t == IOUSBHostCIMessageTypeEndpointDestroy) [eps removeObjectForKey:k]; else if (t == IOUSBHostCIMessageTypeEndpointReset || t == IOUSBHostCIMessageTypeEndpointSetNextTransfer) p->off = 0; } }
	if (!r) { LOG("%s not answered properly: %#lx", IOUSBHostCIMessageTypeToString(t), (long)e.code); IOUSBHostCIMessage m = { t | IOUSBHostCIMessageStatusError << IOUSBHostCIMessageControlStatusPhase | IOUSBHostCIMessageControlValid, c.data0, 0 }; [hc enqueueInterrupt:&m error:&e]; }
}
static io_connect_t power;
static void sleeping(void *x, io_service_t s, uint32_t t, void *arg) {       // on q
	if (t == kIOMessageCanSystemSleep) IOAllowPowerChange(power, (long)arg);
	else if (t == kIOMessageSystemWillSleep) { LOG("sleep"); front_lost(&F, ms()); IOAllowPowerChange(power, (long)arg); }
	else if (t == kIOMessageSystemHasPoweredOn) { LOG("awake"); if (real) again(real, "after sleep"); }        // it may have lost its firmware and its settings
}
int main(int argc, char **argv) { @autoreleasepool {
	for (int i = 1; i + 1 < argc; i += 2) if (!strcmp(argv[i], "--firmware")) fwdir = argv[i + 1]; else if (!strcmp(argv[i], "--product")) product = argv[i + 1]; else if (!strcmp(argv[i], "--trace")) trace = atoi(argv[i + 1]); else if (!strcmp(argv[i], "--latency")) latency = atoi(argv[i + 1]); else if (!strcmp(argv[i], "--fast")) fast = atoi(argv[i + 1]); else if (!strcmp(argv[i], "--sco")) sco = atoi(argv[i + 1]); else if (!strcmp(argv[i], "--rate")) rate = atoi(argv[i + 1]); else if (!strcmp(argv[i], "--tmo")) tmo = atoi(argv[i + 1]); else if (!strcmp(argv[i], "--attr")) attr = atoi(argv[i + 1]); else if (!strcmp(argv[i], "--intv")) intv = atoi(argv[i + 1]); else if (!strcmp(argv[i], "--isz")) isz = atoi(argv[i + 1]);        // --product: tests only
	mach_timebase_info(&tb); t0 = mach_absolute_time(); dsm = [NSMutableDictionary new]; eps = [NSMutableDictionary new]; toHost[0] = [NSMutableArray new]; toHost[1] = [NSMutableArray new];
	q = dispatch_queue_create("btfront", DISPATCH_QUEUE_SERIAL); front_init(&F, 0, toChip, toMac); NSError *e = nil;
	IOUSBHostCIMessage caps[2] = { { IOUSBHostCIMessageTypeControllerCapabilities | IOUSBHostCIMessageControlNoResponse | IOUSBHostCIMessageControlValid | 1 << IOUSBHostCICapabilitiesMessageControlPortCountPhase, tmo << IOUSBHostCICapabilitiesMessageData0CommandTimeoutThresholdPhase | latency << IOUSBHostCICapabilitiesMessageData0ConnectionLatencyPhase, 0 },
		{ IOUSBHostCIMessageTypePortCapabilities | IOUSBHostCIMessageControlNoResponse | IOUSBHostCIMessageControlValid | 1 << IOUSBHostCIPortCapabilitiesMessageControlPortNumberPhase, 500 / 8, 0 } };
	dispatch_suspend(q); hc = [[IOUSBHostControllerInterface alloc] initWithCapabilities:[NSData dataWithBytes:caps length:sizeof caps] queue:q interruptRateHz:rate error:&e commandHandler:^(IOUSBHostControllerInterface *c, IOUSBHostCIMessage m) { command(m); }
		doorbellHandler:^(IOUSBHostControllerInterface *c, IOUSBHostCIDoorbell *b, uint32_t n) { for (uint32_t i = 0; i < n; i++) { Ep *p = eps[@(b[i] & 0xffff)]; NSError *x = nil; if (p && [p->sm processDoorbell:b[i] error:&x]) pump(p); } } interestHandler:nil]; dispatch_resume(q);
	if (!hc) { LOG("controller refused: %#lx", (long)e.code); return 1; }
	LOG("controller made"); IONotificationPortRef np = 0; io_object_t no = 0; power = IORegisterForSystemPower(0, &np, sleeping, &no); if (power) IONotificationPortSetDispatchQueue(np, q);
	dispatch_source_t tick = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q); dispatch_source_set_timer(tick, DISPATCH_TIME_NOW, 250 * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC); static int n;
	dispatch_source_set_event_handler(tick, ^{ if (!front_tick(&F, ms()) && real) { Real *r = real; front_lost(&F, ms()); again(r, "no answer to a command"); } look(); if (!(n % 4)) frames(); if (!(++n % 240)) LOG("lost %lu back %lu failed %lu refused %lu odd %lu settings %d", F.lost, F.back, F.failed, F.refused, F.odd, F.nkept); }); dispatch_resume(tick);
	dispatch_main();
} }
