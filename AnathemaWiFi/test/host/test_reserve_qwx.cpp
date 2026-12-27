/*
 * The memory set aside for the Qualcomm card (QwxBackend.cpp) outlives the kext: a load after an unload gets the same piece
 * though there is no second one, only one piece ever exists, and what a card may still write to is not handed on.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define main lost_main
#include "test_lost_qwx.cpp"
#undef main
static int checks;
#define R(c, ...) do { checks++; if (!(c)) { bad++; printf("FAIL reserve: "); printf(__VA_ARGS__); putchar('\n'); } } while (0)

/* the kext goes and its successor comes with empty variables */
static void unload() { reserve = nullptr; reserveN = 0; poolLock = nullptr; keptDma = nullptr; leftLoose = false; }

int main()
{
	kitQuiet = !getenv("LOUD");
	IOService *pl = IOService::getPlatform();
	const size_t all = kitDmaMax;
	uint64_t pa = 0, first = 0; void *h = nullptr;
	for (int load = 0; load < 6; load++) {
		if (load) kitDmaMax = 65536;                            /* minutes after the start: nothing large is left */
		takeReserve();
		R(reserve, "load %d: no memory", load);
		if (!reserve) break;
		if (!load) first = reserve->pa;
		R(reserve->pa == first && reserve->size == 32u << 20, "load %d: another piece", load);
		uint8_t *va = (uint8_t *)qwx_os_dma_alloc(4988928, 4096, &pa, &h);
		R(va && pa >= first && pa + 4988928 <= first + (32u << 20) && kitDma(pa, 4988928) == va, "load %d: the image has no place", load);
		if (va) { R(!va[0] && !va[4988927], "load %d: the last load's bytes are in it", load); memset(va, 0xa5, 4988928); qwx_os_dma_free(h); }
		R(kitDmaLive == 1, "load %d: %d pieces", load, (int)kitDmaLive);
		FakeClient cl; IOPCIDevice pci; pci.cfg[0] = 0xcb; pci.cfg[1] = 0x17;
		QwxBackend *b = new QwxBackend(nullptr, &pci, &cl);
		delete b;                                               /* the card confirms that it is off the bus */
		R(pl->props.size() == 1, "load %d: the memory isn't left for the next one", load);
		unload();
	}
	/* a card that ran and is taken out of its slot: ones for an answer, and macOS has ended its device */
	takeReserve();
	{
		FakeClient cl; IOPCIDevice pci;
		QwxBackend *b = new QwxBackend(nullptr, &pci, &cl); b->ran = true;
		kitCfg = [](int, UInt16) -> UInt16 { return 0xffff; }; pci.inactive = true;
		delete b; kitCfg = nullptr;
		R(pl->props.size() == 1 && leftLoose, "taken out: %d left, loose %d", (int)pl->props.size(), leftLoose);
		unload();
	}
	/* a card that ran and doesn't confirm */
	takeReserve();
	{
		FakeClient cl; IOPCIDevice pci;
		kitCfg = [](int, UInt16) -> UInt16 { return 0xffff; };
		QwxBackend *b = new QwxBackend(nullptr, &pci, &cl); b->ran = true;
		delete b; kitCfg = nullptr;
		R(pl->props.empty(), "memory a card may write to is handed on");
	}
	/* something else under that name */
	unload(); kitDmaMax = all;
	OSObject *odd = new OSObject; pl->setProperty(kReserveKey, odd);
	takeReserve(); R(reserve && reserve->pa != first, "odd property: no memory of its own"); R(odd->refs == 1, "odd property: %d counts", odd->refs);
	printf("test_reserve_qwx: %d checks, %d bad\n", checks, bad);
	return bad != 0;
}
