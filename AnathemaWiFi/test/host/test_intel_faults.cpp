/*
 * A start during which something goes wrong late (the driver's own source on kit.h):
 *  - the firmware dies while the last commands of its set-up go out, whose refusal is no reason to give up: the start must
 *    fail, or the front end be told, and never end "up" with a dead card, which no command and no scan reaches any more;
 *  - one register read of the card's address gives nonsense: the address stays the one the interface was made with.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <stdint.h>
static uint32_t fakeRd(uint32_t r);
static void fakeWr(uint32_t r, uint32_t v);
static void fakeWr8(uint32_t r, uint8_t v);
#define ANX_IWL_FAKE_REGS
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"
#include <sys/wait.h>
#include <unistd.h>

static int oddAt = -1, macReads;        /* this read of the address gives something else */
static uint32_t oddly;
static uint32_t fakeRd(uint32_t r)
{
	uint32_t v; memcpy(&v, kitRegs + r, 4);
	if (r == CSR_MAC_ADDR0_STRAP || r == CSR_MAC_ADDR1_STRAP || r == CSR_MAC_ADDR0_OTP || r == CSR_MAC_ADDR1_OTP)
		if (macReads++ == oddAt) return oddly;
	return v;
}

static void fakeWr(uint32_t r, uint32_t v) { memcpy(kitRegs + r, &v, 4); }
static void fakeWr8(uint32_t r, uint8_t v) { kitRegs[r] = v; }

static int bad;
static const char *card;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", card); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct Told : FakeClient { int fatal = 0; void wifiFatalError(int) override { fatal++; } };

struct Late : IwlBackend {
	using IwlBackend::IwlBackend;
	int dieAt = -1, sent = 0, stops = 0;
	bool taken = false;    /* the control thread had the news already, and nothing was up yet */
	bool transInit() override { fwDead = false; sent = 0; post(EV_ALIVE | EV_INIT_COMPLETE); return true; }
	void transStop() override { stops++; }
	void die() { fwDead = true; if (!taken) post(EV_FW_ERROR); }
	int sendCmd(uint16_t id, uint8_t, const void *, uint32_t, void *resp, uint32_t *n, uint32_t) override
	{
		if (fwDead) return kWiFiErrIO;
		if (sent++ == dieAt) { die(); return kWiFiErrIO; }
		if (resp && id == WIDE_ID(REGULATORY_AND_NVM_GROUP, NVM_GET_INFO)) memset(resp, 0, *n);
		else if (n) *n = 0;
		return 0;
	}
	int fwInit() override
	{
		if (dev->gen != IWL_GEN1) return IwlBackend::fwInit();
		for (int i = 0; i < 8; i++) sendCmd(0, 0, nullptr, 0, nullptr, nullptr, 0);      /* (that class is final; start() is this one) */
		return 0;
	}
};

static void lateDeath(IOPCIDevice *pci, const iwl_pci_dev *d)
{
	int all = 0;
	for (int taken = 0; taken < 2; taken++)
		for (int at = -1; at < 40; at++) {
			Told cl;
			auto *b = new Late((IOService *)pci, pci, &cl, d);
			CHECK(b->attach(), "no backend: %s", kitLastLog);
			b->dieAt = at; b->taken = taken;
			int r = b->start();
			if (at < 0) { all = b->sent; CHECK(!r && b->up && !b->stops && all > 4, "a healthy start: %d, %d commands", r, all); }
			else if (at < all) {
				CHECK(r, "dead at command %d of %d%s: the start says that all is well", at, all, taken ? ", the news is gone" : "");
				CHECK(!b->up && b->stops == 1, "dead at command %d: up %d, stopped %d times", at, b->up, b->stops);
			}
			b->up = false;
			delete b;
			if (at >= all && at >= 0) break;
		}
}

static void read(IwlBackend *b)
{
	if (b->dev->gen == IWL_GEN1) ((IwlGen1Backend *)b)->findMac(nullptr, 0);
	else b->readMac();
}

/* the address, at the first start and at a later one, with every single read of it wrong */
static void address(IwlBackend *b)
{
	static const uint8_t want[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
	static const uint32_t odd[] = { 0x52540012, 0x0000066b, 0xffffffff, 0, 0x01020304 };
	for (int late = 0; late < 2; late++)
		for (uint32_t v : odd)
			for (int at = -1; at < 12; at++) {
				if (!late) b->macRead = false;
				macReads = 0; oddAt = at; oddly = v;
				memset(b->mac, 0, 6);
				read(b);
				CHECK(!memcmp(b->mac, want, 6), "%s start, read %d gave 0x%08x: address %02x:%02x:%02x:%02x:%02x:%02x", late ? "a later" : "the first", at, v,
				    b->mac[0], b->mac[1], b->mac[2], b->mac[3], b->mac[4], b->mac[5]);
			}
	/* a card that says another address every time after a good start */
	oddAt = -1;
	uint32_t other = 0x02998877; memcpy(kitRegs + CSR_MAC_ADDR0_OTP, &other, 4);
	read(b);
	CHECK(!memcmp(b->mac, want, 6), "another address later on: the interface keeps its own");
	static const uint8_t user[6] = { 0x06, 1, 2, 3, 4, 5 };
	memcpy(b->userMac, user, 6); b->userMacSet = true;
	read(b);
	CHECK(!memcmp(b->mac, user, 6) && !memcmp(b->permMac, want, 6), "the address set by the user is lost");
}

int main()
{
	int all = 0;
	for (auto &c : kCards)
		for (int part = 0; part < 2; part++) {
			fflush(stdout);
			pid_t kid = fork();
			if (!kid) {
				card = c.name;
				alarm(60);
				IOPCIDevice *pci = fakePci(c);
				const iwl_pci_dev *d = iwl_pci_lookup(c.device);
				if (part) {
					Told cl;
					auto *b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
					if (!b) { printf("no backend: %s", kitLastLog); _exit(1); }
					address(b);
				} else lateDeath(pci, d);
				fflush(stdout);
				_exit(bad != 0);
			}
			int st = 0;
			waitpid(kid, &st, 0);
			if (st) { all++; printf("FAIL %s part %d: %s %d\n", c.name, part, WIFSIGNALED(st) ? "signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st)); }
		}
	printf("test_intel_faults: %s\n", all ? "FAILED" : "ok");
	return all != 0;
}
