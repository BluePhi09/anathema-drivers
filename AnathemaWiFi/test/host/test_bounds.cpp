/*
 * What an Intel card writes and its driver reads (the driver's own source on kit.h): numbers outside what they may be, and
 * a card that is gone, whose registers read as all ones. No access outside the buffers (AddressSanitizer), no endless
 * loop (the alarm), and one line in the log, not one per look.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"
#include <initializer_list>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", card); printf(__VA_ARGS__); printf("\n"); } } while (0)
static const char *card;

/* the older cards' memory is read in pieces; every answer says that a whole piece came, BYTES are there */
static IwlGen1Backend *asks;
static unsigned asked, bytes;
static void answer()
{
	if (!asks->cmdWaiting) return;
	alignas(4) static uint8_t pkt[4 + sizeof(iwl_nvm_access_resp) + 896];
	uint32_t slot = (asks->cmdWrite - 1) & (kCmdQueueSize - 1);
	auto *c = (const iwl_nvm_access_cmd *)(asks->cmdBuf.va + (size_t)slot * kCmdBufSize + sizeof(iwl_cmd_header_wide));
	auto *a = (iwl_nvm_access_resp *)(pkt + 4);
	pkt[0] = NVM_ACCESS_CMD; pkt[1] = 0;
	memcpy(pkt + 2, &asks->cmdWaitSeq, 2);
	a->offset = c->offset; a->length = 896; a->type = c->type; a->status = READ_NVM_CHUNK_SUCCEED;
	asked++;
	asks->handlePacket(pkt, 4 + sizeof *a + bytes);
}

static void pieces(IwlBackend *b)
{
	static uint8_t out[1024];

	if (b->dev->gen != IWL_GEN1) return;
	asks = (IwlGen1Backend *)b;
	kitOnSleep = answer;
	for (unsigned n : { 0u, 1u, 896u }) {
		bytes = n; asked = 0;
		int got = asks->nvmSection(1, out, sizeof out);
		CHECK(asked && got == (n ? (int)sizeof out : 0), "%u bytes a piece: %d in %u pieces", n, got, asked);
	}
	kitOnSleep = nullptr;
}

static void fromMemory(IwlBackend *b)
{
	const uint32_t N = kRxQueueSize, before = b->rxWrite;
	uint8_t *rb = b->rxBufs.va;

	b->wl->gate++;
	/* buffer numbers and a fill level that the card may not give, over packets of every bad length */
	srand(1);
	for (unsigned k = 0; k < 4000; k++) {
		uint32_t fill = k < 3 ? 0xffffffff : rand();
		for (uint32_t i = 0; i < N; i++) {
			if (b->gen3) ((iwl_rx_completion_desc *)b->rxUsed.va)[i].rbid = (uint16_t)(k < 3 ? 0xffff : rand());
			else ((uint32_t *)b->rxUsed.va)[i] = k < 3 ? 0xffffffff : rand();
		}
		((iwl_rb_status *)b->rxStatus.va)->closed_rb_num = (uint16_t)fill;
		for (uint32_t i = 0; i < 16; i++) {
			uint8_t *p = rb + (rand() % N) * (size_t)kRbSize;
			for (uint32_t j = 0; j < 256; j++) p[j] = (uint8_t)rand();
			uint32_t len = k & 1 ? rand() % 300 : rand() % 5000;
			memcpy(p, &len, 4);
			static const uint8_t cmds[] = { REPLY_RX_MPDU_CMD, TX_CMD, UCODE_ALIVE_NTFY, SCAN_COMPLETE_UMAC, MCC_CHUB_UPDATE_CMD };
			p[4] = cmds[rand() % sizeof cmds]; p[5] = 0;
			if (p[4] != TX_CMD) p[7] |= 0x80;
			if (p[4] == TX_CMD) { p[6] = (uint8_t)rand(); p[7] = 1; }
		}
		b->rxHandle();
	}
	b->wl->gate--;
	CHECK(b->rxWrite - before > 4000, "only %u buffers were looked at", b->rxWrite - before);
	CHECK(b->dataRead < kDataQueueSize, "dataRead %u", b->dataRead);
}

static void sentPlace(IwlBackend *b)
{
	uint8_t p[256] = {};
	const bool old = b->dev->gen == IWL_GEN1;
	const uint32_t off = old ? TX_RESP_V3_SSN_OFF : TX_RESP_SSN_OFF;
	auto report = [&](uint32_t ssn) { memcpy(p + off, &ssn, 4); b->handleTxResp(p, sizeof p); };

	b->dataRead = 250; b->dataWrite = 260;
	report(0xffffffff);                     /* 255: queued */
	CHECK(b->dataRead == 255, "dataRead %u after a report for 255", b->dataRead);
	report(5);                              /* 4 is the last one queued */
	CHECK(b->txWaiting() <= 5, "%u frames waiting, 5 were queued", b->txWaiting());
}

static void gone(IwlBackend *b)
{
	b->up = true;
	b->events = 0;
	b->fwDead = false;
	b->hwErrOn = MSIX_HW_INT_CAUSES_REG_SW_ERR | MSIX_HW_INT_CAUSES_REG_HW_ERR;
	memset((void *)kitRegs, 0xff, kitRegsLen);
	kitLastLog[0] = 0;
	unsigned lines = 0;
	for (int i = 0; i < 200; i++) {
		b->interrupt(nullptr, 0);
		lines += kitLastLog[0] != 0;
		kitLastLog[0] = 0;
	}
	CHECK(b->fwDead && (b->events & EV_FW_ERROR), "nobody is told that the card is gone");
	CHECK(!(b->events & (EV_CT_KILL | EV_RF_KILL)), "too hot or switched off, says a card that is gone");
	CHECK(lines == 1, "%u lines in the log after 200 looks", lines);
}

int main()
{
	static void (*const parts[])(IwlBackend *) = { fromMemory, sentPlace, gone, pieces };
	int all = 0;

	for (auto &c : kCards)
		for (unsigned k = 0; k < 4; k++) {
			fflush(stdout);
			pid_t kid = fork();
			if (!kid) {
				card = c.name;
				alarm(60);
				FakeClient cl;
				IOPCIDevice *pci = fakePci(c);
				auto *b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
				if (!b) { printf("no backend: %s", kitLastLog); _exit(1); }
				b->transInit();
				b->addDataQueue();
				parts[k](b);
				fflush(stdout);
				_exit(bad != 0);
			}
			int st = 0;
			waitpid(kid, &st, 0);
			if (st) { all++; printf("FAIL %s part %u: %s %d\n", c.name, k, WIFSIGNALED(st) ? "signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st)); }
		}
	printf("test_bounds: %s\n", all ? "FAILED" : "ok");
	return all != 0;
}
