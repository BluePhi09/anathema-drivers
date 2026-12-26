/*
 * No contiguous memory (host test, the driver's own source on kit.h): every DMA request of a start and a join fails once,
 * each in its own process; the next start and join must find all blocks, without a crash and without a leak. And the
 * large ones must be taken at attach, not at the first join.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"
#include <sys/wait.h>
#include <unistd.h>

static bool complete(IwlBackend *b)
{
	if (b->dev->gen == IWL_GEN1) {
		auto *g = (IwlGen1Backend *)b;
		return b->rxFree.va && b->rxUsed.va && b->rxStatus.va && b->rxBufs.va && g->cmdRing.va && g->dataRing.va &&
		    g->idleRing.va && g->kwPage.va && g->scdBc.va && b->cmdBuf.va && b->dataBuf.va && g->fwBuf.va;
	}
	return b->rxFree.va && b->rxUsed.va && b->rxStatus.va && b->rxBufs.va && b->cmdTfd.va && b->cmdBuf.va &&
	    b->dataTfd.va && b->dataBc.va && b->dataBuf.va && b->ctxt.va && b->nFwSec == b->fw.n_rt &&
	    (!b->gen3 || (b->prphScratch.va && b->prphInfo.va && b->iml.va));
}

/* exit status: 0 fine, 1 a wrong result; a signal: the driver used what it had not got */
static int one(const FakeCard &c, long fail, long *calls)
{
	FakeClient cl;
	IOPCIDevice *pci = fakePci(c);
	kitDmaFail = fail;
	IwlBackend *b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
	if (!b) { printf("%s: no backend: %s", c.name, kitLastLog); return 1; }
	long atAttach = kitDmaCalls;
	if (!fail && !b->dataBuf.va) { printf("%s: the transmit buffers are not taken at attach\n", c.name); return 1; }
	for (int i = 0; i < 2; i++) {           /* the first of them may meet the failure */
		b->transInit();
		b->addDataQueue();
	}
	if (!complete(b)) { printf("%s, request %ld refused: blocks missing after the second start\n", c.name, fail); return 1; }
	if (calls) { *calls = kitDmaCalls; printf("%s: %ld requests, %ld of them at attach\n", c.name, kitDmaCalls, atAttach); }
	b->ctlRunning = false; delete b;
	if (kitDmaLive) { printf("%s, request %ld refused: %ld DMA blocks never freed\n", c.name, fail, kitDmaLive); return 1; }
	return 0;
}

/* the firmware comes from files that are read later: the start without them leaves its large pieces to the next one */
static int late(const FakeCard &c)
{
	FakeClient cl;
	IOPCIDevice *pci = fakePci(c);
	char name[sizeof fakeFwName];
	memcpy(name, fakeFwName, sizeof name);
	strcpy(fakeFwName, "none");
	if (anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl)) { printf("%s: started without firmware\n", c.name); return 1; }
	memcpy(fakeFwName, name, sizeof name);
	kitDmaMax = kKeepFrom - 1;              /* and by then no large piece is left */
	IwlBackend *b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
	if (!b) { printf("%s: no backend: %s", c.name, kitLastLog); return 1; }
	b->transInit();
	b->addDataQueue();
	if (!complete(b)) { printf("%s: blocks missing at the start after the files came\n", c.name); return 1; }
	b->ctlRunning = false; delete b;
	if (kitDmaLive) { printf("%s: %ld DMA blocks never freed\n", c.name, kitDmaLive); return 1; }
	return 0;
}

int main()
{
	int bad = 0;
	for (auto &c : kCards) {
		fflush(stdout);
		pid_t k = fork();
		if (!k) { int r = late(c); fflush(stdout); _exit(r); }
		int st = 0;
		waitpid(k, &st, 0);
		if (st) { bad++; printf("FAIL %s, firmware from files\n", c.name); }
	}
	for (auto &c : kCards) {
		int p[2]; long calls = 0;
		if (pipe(p)) return 1;
		for (long n = 0; n == 0 || n <= calls; n++) {
			fflush(stdout);
			pid_t k = fork();
			if (!k) {
				long all = 0;
				int r = one(c, n, n ? nullptr : &all);
				if (!n && write(p[1], &all, sizeof all) != sizeof all) r = 1;
				fflush(stdout);
				_exit(r);
			}
			int st = 0;
			waitpid(k, &st, 0);
			if (!n && !WIFSIGNALED(st) && read(p[0], &calls, sizeof calls) != sizeof calls) return 1;
			if (st) { bad++; printf("FAIL %s, request %ld refused: %s %d\n", c.name, n, WIFSIGNALED(st) ? "signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st)); }
			if (!n && !calls) break;
		}
	}
	printf("test_alloc: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
