/*
 * AnxStaInterface: the station interface, a subclass of IO80211InfraProtocol (00 §1.2, 01 §5, 07 §6).
 * It owns the Skywalk pool and queues and the registration with Skywalk; every request slot is a thin thunk to
 * the controller (anx_infra_thunks.cpp, generated from the spec's slot table).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include "anx_abi_gen.h"
#include "anx_infra_thunks.h"
#include "AnxWiFiController.h"

class AnxWiFiController;

class AnxStaInterface : public IO80211InfraProtocol {
	OSDeclareDefaultStructors(AnxStaInterface)
public:
	bool startWith(AnxWiFiController *ctl, const uint8_t mac[6]);

	/* IOService */
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	void free() override;

	/* interface slots (01 §5) */
	IOReturn enableDatapath() override;
	IOReturn disableDatapath() override;
	IOReturn enable(unsigned int options) override;
	IOReturn disable(unsigned int options) override;
	IOReturn setRunningState(bool running) override;
	uint32_t getTxHeadroom() override { return kTxHeadroom; }
	IOSkywalkRxCompletionQueue *getRxCompQueue() override { return rxComp; }
	IOSkywalkTxCompletionQueue *getTxCompQueue() override { return txComp; }
	IOSkywalkTxSubmissionQueue *getTxSubQueue(int ac) override { return (ac >= 0 && ac < kNumTx) ? txSub[ac] : txSub[0]; }
	IOSkywalkPacketBufferPool *getTxPacketPool() override { return pool; }
	IOSkywalkPacketBufferPool *getRxPacketPool() override { return pool; }
	uint32_t getNumTxQueues() override { return kNumTx; }
	IOReturn setMulticastAddresses(const ether_addr *, unsigned int) override { return kIOReturnSuccess; }
	IOReturn setAllMulticastModeEnable(bool) override { return kIOReturnSuccess; }
	IOReturn setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state *d) override;
	IOReturn setMacAddress(mloAddrArray &addrs) override;

	ANX_INFRA_PROTOCOL_REQUEST_OVERRIDES

	IOReturn handleRequest(int slot, bool isSet, int request, void *data);

	/* data path, called by the controller on its work loop */
	void deliverRx(const uint8_t *frame, size_t len);
	void rxFlush();
	void postNow(uint32_t code, void *data, size_t len);
	IOReturn post(uint32_t code, void *data, size_t len);
	bool datapathEnabled() const { return dpEnabled; }

	static constexpr int kNumTx = 4;
	static constexpr uint32_t kTxHeadroom = 0;

private:
	static uint32_t txAction(OSObject *owner, IOSkywalkTxSubmissionQueue *q, IOSkywalkPacket *const *pkts,
	    uint32_t count, void *refcon);
	uint32_t transmit(IOSkywalkPacket *const *pkts, uint32_t count);

	AnxWiFiController *ctl = nullptr;
	uint8_t mac[6] = {};
	IOSkywalkPacketBufferPool *pool = nullptr;
	IOSkywalkTxSubmissionQueue *txSub[kNumTx] = {};
	IOSkywalkTxCompletionQueue *txComp = nullptr;
	IOSkywalkRxCompletionQueue *rxComp = nullptr;
	bool queuesOnLoop = false, dpEnabled = false;
	bool baseStarted = false;   /* the base class is between its start and its one stop */
	bool running = false, ifEnabled = false;
	IOReturn enableGated();
	IOReturn disableGated();
	IOSkywalkPacket *rxBatch[32];
	uint32_t rxBatchN = 0;
	uint32_t rxAllocFails = 0, txCompFails = 0, txCompOk = 0;
	uint8_t seenReq[1024 / 8] = {};
	uint8_t seenEv[64] = {};   /* requests already logged once */
public:
	uint64_t txPkts = 0, txDrops = 0, rxPkts = 0, rxDrops = 0;
};
