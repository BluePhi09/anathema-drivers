/*
 * AnxStaInterface: the station interface (IO80211InfraProtocol subclass).
 * Bring-up: 05 §1.1. Data path: 04. Requests: thunks (generated) -> handleRequest -> the controller.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "AnxStaInterface.h"
#include "AnxWiFiController.h"
#include "anx_sleep_open.h"

#define super IO80211InfraProtocol
OSDefineMetaClassAndStructors(AnxStaInterface, IO80211InfraProtocol)

/* service classes of the four WMM TX queues (04 §3.1): BE, BK, VI, VO */
static const uint32_t kSvc[AnxStaInterface::kNumTx] = { 0x0, 0x100080, 0x380100, 0x400180 };

bool AnxStaInterface::startWith(AnxWiFiController *c, const uint8_t m[6])
{
	ctl = c;
	memcpy(mac, m, 6);
	return start(c);
}

/* The controller starts us by hand and IOKit calls no stop() after a failed start(): once the base class has
 * started, every failure below goes through our own stop(), which takes the queues off the work loop if they are
 * on it and stops the base. What was allocated (pool, queues) is released in free(). */
bool AnxStaInterface::start(IOService *provider)
{
	IOWorkLoop *wl = ctl ? (IOWorkLoop *)ctl->getWorkQueue() : nullptr;
	if (!wl) {
		ALOG("iface: no work queue");
		return false;
	}
	deferBSDAttach(true);                                         /* 05 §1.1 step 1 */
	if (!super::start(provider)) {                                /* step 2 */
		ALOG("iface: IO80211InfraInterface::start failed");
		return false;
	}
	baseStarted = true;
	ALOG("iface: base start ok");

	/* step 3: pool and queues (04 §2-3) */
	AnxPoolOptions po;
	bzero(&po, sizeof po);
	po.packetCount = po.bufferCount = 7936;
	po.bufferSize = 2048;
	po.maxBuffersPerPacket = 1;
	po.flags = 1;
	pool = anx_Pool_withName("AnxWiFiSkywalkPool", ctl, 1, &po);
	if (!pool) {
		ALOG("iface: packet pool creation failed");
		stop(provider);
		return false;
	}
	for (int i = 0; i < kNumTx; i++) {
		txSub[i] = anx_TxSub_withPool(pool, 0x300, i, this, nullptr, &AnxStaInterface::txAction, nullptr, 0, kSvc[i]);
		if (!txSub[i]) {
			ALOG("iface: TX queue %d creation failed", i);
			stop(provider);
			return false;
		}
	}
	txComp = anx_TxComp_withPool(pool, 0x300, kNumTx, this, nullptr, nullptr, 0);
	rxComp = anx_RxComp_withPool(pool, 0x800, kNumTx + 1, this, nullptr, nullptr, 0);
	if (!txComp || !rxComp) {
		ALOG("iface: completion queue creation failed");
		stop(provider);
		return false;
	}
	IOSkywalkPacketQueue *qs[kNumTx + 2];
	for (int i = 0; i < kNumTx; i++)
		qs[i] = txSub[i];
	qs[kNumTx] = txComp;
	qs[kNumTx + 1] = rxComp;
	for (int i = 0; i < kNumTx + 2; i++)
		wl->addEventSource(qs[i]);
	queuesOnLoop = true;

	/* step 4: RegistrationInfo (01 §7) */
	uint8_t ri[kRI_Size];
	bzero(ri, sizeof ri);
	anx_initRegistrationInfo(this, ri, 1, kRI_Size);
	*(uint32_t *)(ri + kRI_SubFamily) = 3;
	*(uint32_t *)(ri + kRI_WakeFlags) = 0;
	*(uint32_t *)(ri + kRI_MediaCount) = 2;
	*(uint32_t *)(ri + kRI_ActiveMedium) = 0x80;
	*(uint32_t *)(ri + kRI_CurrentMedium) = 0x80;
	*(uint16_t *)(ri + kRI_TxHeadroom) = kTxHeadroom;
	*(uint32_t *)(ri + kRI_MTU) = 1500;
	*(uint32_t *)(ri + kRI_MaxMTU) = 1500;
	memcpy(ri + kRI_MAC, mac, 6);

	/* step 5. The return type is not in the spec (SPEC-QUESTIONS Q3): logged, and taken as IOReturn. */
	IOReturn r = anx_registerInfraEthernetInterface(this, ri, qs, kNumTx + 2, pool, pool);
	ALOG("iface: registerInfraEthernetInterface -> 0x%x", r);
	if (r != kIOReturnSuccess && r != 1) {
		stop(provider);
		return false;
	}
	registerService();                                            /* step 6 */
	setRunningState(false);                                       /* step 7 */
	deferBSDAttach(false);                                        /* step 8: en<N> appears */
	ALOG("iface: started, BSD attach released");
	return true;
}

/*
 * The glue the family made for this interface, retained, or null. The family has no getter for it, so this reads the
 * private field where a scan of a running 27.3 (26C62) found it. Each step is checked; with another family it finds
 * nothing, and the driver merely can't be unloaded.
 */
enum { kFamilyPart = 0x130, kFamilyVars = 0x120, kGlueInVars = 0xd8 };

static OSObject *takeGlue(OSObject *iface)
{
	if (IO80211InfraProtocol::metaClass->getClassSize() != kFamilyPart)
		return nullptr;
	uintptr_t vars = *(uintptr_t *)((uint8_t *)iface + kFamilyVars);
	if (!vars || (vars & 7) || !kvtophys(vars + kGlueInVars))
		return nullptr;
	uintptr_t glue = *(uintptr_t *)(vars + kGlueInVars);
	if (!glue || (glue & 7) || !kvtophys(glue) || *(uintptr_t *)glue != (uintptr_t)(anx_IO80211Glue_vtable + 2))
		return nullptr;
	((OSObject *)glue)->retain();
	return (OSObject *)glue;
}

/*
 * The family's interface stop() queues the glue's stop() for the work loop, which ends two of its four event sources.
 * The other two go in its freeResources(), which only its free() calls: but they hold it, so that never comes, and
 * with the glue stay its log pipe and the controller. Break the circle, once the queued stop has run, and with the gate
 * closed: after a failed start the work loop's thread may be in one of those sources.
 */
static IOReturn emptyGlue(OSObject *glue, void *, void *, void *, void *)
{
	anx_IO80211Glue_freeResources(glue);
	return kIOReturnSuccess;
}

static void endGlue(OSObject *glue, IOWorkLoop *wl)
{
	if (!wl || !anxLoopTurn(wl))                    /* taking it apart under a stop still to come is a page fault */
		ALOG("iface: the work loop does not turn; the family's glue stays, and the driver can't be unloaded");
	else
		wl->runAction(emptyGlue, glue);
	glue->release();
}

void AnxStaInterface::stop(IOService *provider)
{
	IOWorkLoop *wl = ctl ? (IOWorkLoop *)ctl->getWorkQueue() : nullptr;
	if (queuesOnLoop && wl) {
		for (int i = 0; i < kNumTx; i++)
			if (txSub[i]) wl->removeEventSource(txSub[i]);
		if (txComp) wl->removeEventSource(txComp);
		if (rxComp) wl->removeEventSource(rxComp);
		queuesOnLoop = false;
	}
	/* When macOS takes the card away or the driver is unloaded, IOKit stops this interface itself, and then the
	 * controller, whose teardown() stops the interface again. A second stop of the base class is a page fault in
	 * IO80211Family (27.3). */
	if (!baseStarted) {
		ALOG("iface: already stopped");
		return;
	}
	baseStarted = false;
	OSObject *glue = takeGlue(this);
	super::stop(provider);
	if (glue)
		endGlue(glue, wl);
	else
		ALOG("iface: the family's glue was not found; the driver can't be unloaded");
}

void AnxStaInterface::free()
{
	for (int i = 0; i < kNumTx; i++)
		OSSafeReleaseNULL(txSub[i]);
	OSSafeReleaseNULL(txComp);
	OSSafeReleaseNULL(rxComp);
	OSSafeReleaseNULL(pool);
	super::free();
}

/*
 * 04 §3.6 / 05 §1.2: every Skywalk queue starts disabled and only the driver enables it. Skywalk calls
 * setRunningState(true) and then enable() at IFF_UP; the family never calls 441/442, we do.
 */
IOReturn AnxStaInterface::setRunningState(bool r)
{
	running = r;
	super::setRunningState(r);
	ALOG("iface: setRunningState(%d)", r);
	return kIOReturnSuccess;   /* Skywalk sets IFF_RUNNING only on 0 */
}

IOReturn AnxStaInterface::enable(unsigned int options)
{
	IOReturn r = super::enable(options);
	ALOG("iface: enable(0x%x) base 0x%x, running %d, radio %d", options, r, running, ctl && ctl->radioIsOn());
	if (!running)
		return kIOReturnBusy;   /* 0xe00002d5, as Apple's driver ("interface is not running") */
	if (ctl)
		ctl->workQueue()->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnxStaInterface::enableGated), this);
	return r;
}

IOReturn AnxStaInterface::enableGated()
{
	ifEnabled = true;
	if (ctl && ctl->radioIsOn())
		enableDatapath();
	return kIOReturnSuccess;
}

IOReturn AnxStaInterface::disable(unsigned int options)
{
	IOReturn r = super::disable(options);
	ALOG("iface: disable(0x%x) base 0x%x", options, r);
	if (ctl)
		ctl->workQueue()->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnxStaInterface::disableGated), this);
	return r;
}

IOReturn AnxStaInterface::disableGated()
{
	disableDatapath();
	ifEnabled = false;
	return kIOReturnSuccess;
}

IOReturn AnxStaInterface::enableDatapath()
{
	if (!ifEnabled)
		return kIOReturnError;   /* 0xe00002bc (04 §3.6): not enabled yet */
	/* completion queues first, so the first TX action can already complete packets */
	txComp->enable();
	rxComp->enable();
	for (int i = 0; i < kNumTx; i++) {
		txSub[i]->enable();
		anx_TxSub_requestDequeue(txSub[i], nullptr, 0);
	}
	dpEnabled = true;
	ALOG("iface: enableDatapath: queues enabled (txComp %d rxComp %d txSub0 %d)", txComp->isEnabled(),
	    rxComp->isEnabled(), txSub[0]->isEnabled());
	return kIOReturnSuccess;
}

IOReturn AnxStaInterface::disableDatapath()
{
	if (!dpEnabled)
		return kIOReturnSuccess;
	dpEnabled = false;
	for (int i = 0; i < kNumTx; i++)
		txSub[i]->disable();
	/* we hold no TX packets (transmit completes them at once); flush pending RX before the RX queue goes */
	rxFlush();
	rxComp->disable();
	txComp->disable();
	ALOG("iface: disableDatapath: queues disabled");
	return kIOReturnSuccess;
}

IOReturn AnxStaInterface::setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state *d)
{
	if (ctl && d)
		ctl->linkStateUpdate(d);
	if (ctl && d && !d->link_up && ctl->testLinkHeld()) {
		ALOG("test hook: ignoring WCL's link down for the test link");
		return kIOReturnSuccess;
	}
	IOReturn r = super::setWCL_LINK_STATE_UPDATE(d);   /* sets the BSD link state (02 §4.8) */
	ALOG("WCL_LINK_STATE_UPDATE link_up %u set_link_up %u -> 0x%x", d ? d->link_up : 0, d ? d->set_link_up : 0, r);
	return r;
}

IOReturn AnxStaInterface::setMacAddress(mloAddrArray &addrs)
{
	return ctl ? ctl->setStationMac((const uint8_t *)&addrs) : kAnxNotReady;
}

IOReturn AnxStaInterface::handleRequest(int slot, bool isSet, int request, void *data)
{
	IOReturn r = ctl ? ctl->infraRequest(isSet, request, data) : kAnxNotReady;
	unsigned bit = (unsigned)request * 2 + (isSet ? 1 : 0);
	if (bit < sizeof seenReq * 8 && !(seenReq[bit / 8] & (1 << (bit % 8)))) {
		seenReq[bit / 8] |= (uint8_t)(1 << (bit % 8));
		ALOG("request %s %d (slot %d) -> 0x%x (first)", isSet ? "set" : "get", request, slot, r);
	}
	return r;
}

IOReturn AnxStaInterface::post(uint32_t code, void *data, size_t len)
{
	/* every event but 49 {1} is queued by the family and may be posted from any context (03 §1.0) */
	postNow(code, data, len);
	return kIOReturnSuccess;
}

void AnxStaInterface::postNow(uint32_t code, void *data, size_t len)
{
	/* IOKit stops the interface before the controller. What the card still reports in between (the lost link) must not reach the
	 * base class: stop() has emptied its glue, and postMessage() goes through it (page fault in IO80211Glue::routeEventToWcl) */
	if (!baseStarted) {
		ALOG("iface: event %u after the stop, dropped", code);
		return;
	}
	if (code < sizeof seenEv * 8 && !(seenEv[code / 8] & (1 << (code % 8)))) {
		seenEv[code / 8] |= (uint8_t)(1 << (code % 8));
		ALOG("event %u len %lu (first)", code, (unsigned long)len);
	}
	postMessage(code, data, len, true);   /* toWcl = true (03 §1) */
}

/* ---- TX (04 §4) ---- */
uint32_t AnxStaInterface::txAction(OSObject *owner, IOSkywalkTxSubmissionQueue *, IOSkywalkPacket *const *pkts,
    uint32_t count, void *)
{
	return ((AnxStaInterface *)owner)->transmit(pkts, count);
}

uint32_t AnxStaInterface::transmit(IOSkywalkPacket *const *pkts, uint32_t count)
{
	if (!txPkts && !txDrops)
		ALOG("iface: first TX action (%u packets, datapath %s)", count, dpEnabled ? "enabled" : "not enabled");
	/* the backend copies each frame (tx never blocks), so every packet is completed right away; a full TX ring
	 * (kWiFiErrBusy, backend 1.3) is a drop, not a stall, so we need no wifiTxSpace() restart */
	for (uint32_t i = 0; i < count; i++) {
		IOSkywalkPacket *p = pkts[i];
		const uint8_t *f = (const uint8_t *)anx_Pkt_getDataVirtualAddress(p) + anx_Pkt_getDataOffset(p);
		uint32_t len = anx_Pkt_getDataLength(p);
		if (len >= 14 && ctl->portOpenFor(f, len) && ctl->backendTx(f, len) == 0)
			txPkts++;
		else
			txDrops++;
	}
	if (count) {
		/* count must be below the queue capacity (0x300); the action never gets more than its ring */
		IOReturn r = anx_TxComp_enqueuePackets(txComp, pkts, count, 0);
		if (r != kIOReturnSuccess) {
			if (txCompFails++ < 5)
				ALOG("tx completion enqueue failed 0x%x (%u packets)", r, count);
		} else if (!txCompOk++) {
			ALOG("iface: first TX completion: enqueuePackets(%u) -> 0x%x (tx %llu, drops %llu)", count, r, txPkts,
			    txDrops);
		}
	}
	return count;
}

/* ---- RX (04 §5): on the work loop ---- */
void AnxStaInterface::deliverRx(const uint8_t *frame, size_t len)
{
	if (!dpEnabled || len < 14 || len > 2048) {
		if (!rxDrops)
			ALOG("iface: dropping RX (datapath %s, len %lu)", dpEnabled ? "enabled" : "not enabled", (unsigned long)len);
		rxDrops++;
		return;
	}
	const bool first = !rxPkts && !rxDrops && !rxBatchN;
	IOSkywalkPacket *p = nullptr;
	/* step 1: flag 1 = don't sleep; a non-zero result means the pool is empty: drop */
	IOReturn r = anx_Pool_allocatePacket(pool, &p, 1);
	if (r != kIOReturnSuccess || !p) {
		if (rxAllocFails++ < 5)
			ALOG("iface: RX allocatePacket failed 0x%x", r);
		rxDrops++;
		return;
	}
	/* step 2: an allocated packet has no buffer until it is prepared (runs clean-d1/d2 panicked in
	 * getDataVirtualAddress). Queue NULL: the RX completion queue as source would panic on delivery. */
	IOReturn pr = anx_Pkt_prepareWithQueue(p, nullptr, 2, 0);
	uintptr_t va = pr == kIOReturnSuccess ? anx_Pkt_getDataVirtualAddress(p) : 0;
	if (first)
		ALOG("iface: first RX: prepare 0x%x, buffers %u, va %s", pr, anx_Pkt_getPacketBufferCount(p),
		    va ? "non-NULL" : "NULL");
	if (pr != kIOReturnSuccess || !va) {
		anx_Pool_deallocatePacket(pool, p);
		rxDrops++;
		return;
	}
	/* steps 3-6: the backend hands over 802.3 frames; write at offset 0 (no headroom needed) */
	memcpy((void *)va, frame, len);
	IOReturn sr = anx_Pkt_setDataOffsetAndLength(p, 0, (uint32_t)len);
	IOReturn lr = anx_NetPkt_setLinkHeaderOffset((IOSkywalkNetworkPacket *)p, 0);
	if (first)
		ALOG("iface: first RX: len %lu, setDataOffsetAndLength 0x%x, getDataLength %u, setLinkHeaderOffset 0x%x",
		    (unsigned long)len, sr, anx_Pkt_getDataLength(p), lr);
	if (sr != kIOReturnSuccess || lr != kIOReturnSuccess) {
		anx_Pool_deallocatePacket(pool, p);   /* safe on a prepared packet (step 9) */
		rxDrops++;
		return;
	}
	rxBatch[rxBatchN++] = p;
	if (rxBatchN == sizeof rxBatch / sizeof rxBatch[0])
		rxFlush();
}

void AnxStaInterface::rxFlush()
{
	if (!rxBatchN)
		return;
	/* step 8: rxBatch (32) is far below the queue capacity (0x800); after a 0 return the stack owns them */
	IOReturn r = anx_RxComp_enqueuePackets(rxComp, rxBatch, rxBatchN, 0);
	if (r != kIOReturnSuccess) {
		for (uint32_t i = 0; i < rxBatchN; i++)
			anx_Pool_deallocatePacket(pool, rxBatch[i]);
		rxDrops += rxBatchN;
		static int logged;
		if (logged++ < 5)
			ALOG("rx enqueue failed 0x%x", r);
	} else {
		uint64_t before = rxPkts;
		rxPkts += rxBatchN;
		/* log the first enqueue and then at each power of two, so serial shows RX keeps flowing */
		if (!before || (rxPkts & (rxPkts - 1)) == 0 || (before ^ rxPkts) > before)
			ALOG("iface: RX enqueue %u -> 0x%x (rx %llu, rx drops %llu, tx %llu, tx drops %llu)", rxBatchN, r,
			    rxPkts, rxDrops, txPkts, txDrops);
	}
	rxBatchN = 0;
}
