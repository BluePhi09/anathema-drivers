/*
 * A network's password and key do not stay in memory: not in the driver's object and not on its thread's stack after a join
 * that came to nothing, not in the object after the link is down. One maker per build, as test_keynum.cpp (-DREALTEK here
 * too); each driver's own ctlLoop() runs on a stack that is searched afterwards.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#if defined(REALTEK)
#define main other_main
#include "../rtw89/test_sending.cpp"
#undef main
typedef Rtw89Backend B;
#else
#define KEYNUM_ONLY_PARTS
#include "test_keynum.cpp"
#endif
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

static B *drv;
static unsigned ended;
struct Quits : WiFiBackendClient {
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t s, int) override { if (s == kLinkDown) { ended++; drv->quitting = true; } }
	void wifiRxPacket(const uint8_t *, size_t) override {}
	void wifiFatalError(int) override {}
};
static const char kPass[] = "Tr0ub4dor&3 zebra";
static uint8_t kPmk[32];
static int failed;
#define CHECK(c, ...) do { if (!(c)) { failed++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)

/* 8 bytes in a row are enough to be found: a copy may be cut up. The other thread's stack has the sanitizer's marks */
__attribute__((no_sanitize("address", "undefined"))) static bool holds(const void *mem, size_t n, const void *what, size_t len)
{
	const uint8_t *m = (const uint8_t *)mem, *w = (const uint8_t *)what;
	for (size_t i = 0; i + 8 <= n; i++)
		for (size_t j = 0; j + 8 <= len; j += 8) {
			size_t k = 0;
			while (k < 8 && m[i + k] == w[j + k]) k++;
			if (k == 8) return true;
		}
	return false;
}
/* what a password turns into where it is the key of an HMAC: the same bytes with one value over them */
static bool masked(const void *mem, size_t n)
{
	uint8_t w[2][16];
	for (int i = 0; i < 16; i++) { w[0][i] = kPass[i] ^ 0x36; w[1][i] = kPass[i] ^ 0x5c; }
	return holds(mem, n, w[0], 16) || holds(mem, n, w[1], 16);
}
static bool secret(const void *mem, size_t n) { return holds(mem, n, kPass, sizeof kPass - 1) || holds(mem, n, kPmk, 32); }

#if defined(INTEL)
static int saeForm = -1; static bool saeStarted; static struct anx_sae sae;
static const uint8_t kSaeUs[6] = { 2, 0, 0, 0, 0, 1 }, kSaeAp[6] = { 2, 0, 0, 0, 0, 2 };
#endif
/* (the room above: a thread that ends writes over the upper part of its stack, and with it over what the loop left there) */
__attribute__((noinline)) static void *thread(void *derive)
{
	volatile uint8_t room[64 << 10];
	room[0] = room[sizeof room - 1] = 1;
#if defined(INTEL)
	if (saeForm >= 0) {
		static char pass[64]; memcpy(pass, kPass, sizeof kPass);
		saeStarted = anx_sae_start(&sae, saeForm, kSaeUs, kSaeAp, (const uint8_t *)"nowhere", 7, pass, sizeof kPass - 1) == 0;
	} else
#endif
	if (derive) {
		static char pass[64]; memcpy(pass, kPass, sizeof kPass);
		anx_wpa_pmk_from_passphrase((uint8_t *)derive, pass, (const uint8_t *)"nowhere", 7);
	} else
		drv->ctlLoop();
	return room[0] ? nullptr : (void *)drv;
}

/* the front end asks for a join of a network nobody hears; WITH: a password, or the finished key */
static void unknown(bool withKey)
{
	const size_t n = 1 << 20;
	uint8_t *stack = (uint8_t *)mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	static WiFiJoinParams p;
	memset(&p, 0, sizeof p);
	memcpy(p.ssid, "nowhere", 7); p.ssidLen = 7; p.security = kWiFiSecWPA2PSK;
	if (withKey) { memcpy(p.pmk, kPmk, 32); p.hasPMK = 1; } else memcpy(p.passphrase, kPass, sizeof kPass);
	drv->up = true; drv->quitting = false; drv->linkState = kLinkDown; ended = 0;
	memcpy(drv->wpa.pmk, kPmk, 32);         /* as a join leaves it that ends before the card is asked */
	int r = drv->join(p);
	CHECK(r == kWiFiOK && secret(drv, sizeof *drv), "the join was not taken (%d)", r);      /* and the search finds what is there */
	pthread_attr_t a; pthread_t t;
	pthread_attr_init(&a); pthread_attr_setstack(&a, stack, n);
	pthread_create(&t, &a, thread, nullptr); pthread_join(t, nullptr);
	CHECK(ended == 1, "the join ended %u times", ended);
	CHECK(!secret(drv, sizeof *drv), "%s is still in the driver's object after a failed join", withKey ? "the key" : "the password");
	CHECK(!secret(stack, n), "%s is still on the thread's stack after a failed join", withKey ? "the key" : "the password");
	munmap(stack, n);
}

/* the key made of the password */
static void derived()
{
	const size_t n = 1 << 20;
	uint8_t *stack = (uint8_t *)mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	static uint8_t out[32];
	pthread_attr_t a; pthread_t t;
	pthread_attr_init(&a); pthread_attr_setstack(&a, stack, n);
	pthread_create(&t, &a, thread, out); pthread_join(t, nullptr);
	CHECK(out[0] | out[1] | out[2] | out[3], "no key came out");
	CHECK(!secret(stack, n), "the password is still on the stack after its key was made");
	CHECK(!masked(stack, n), "the password is still on the stack as the key of an HMAC");
	CHECK(!holds(stack, n, out, 32), "the finished key is still on the stack after it was made");
	munmap(stack, n);
}

#if defined(INTEL)
/* WPA3: the password element made of the password, both ways. The element is as good as the password for this network */
static void element(int form)
{
	const size_t n = 1 << 20;
	uint8_t *stack = (uint8_t *)mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	pthread_attr_t a; pthread_t t;
	saeForm = form;
	pthread_attr_init(&a); pthread_attr_setstack(&a, stack, n);
	pthread_create(&t, &a, thread, nullptr); pthread_join(t, nullptr);
	saeForm = -1;
	const char *what = form ? "hash-to-element" : "hunting";
	CHECK(saeStarted, "%s: no element came out", what);
	CHECK(!secret(stack, n) && !secret(&sae, sizeof sae), "%s: the password is still there after its element was made", what);
	CHECK(!masked(stack, n), "%s: the password is still on the stack as the key of an HMAC", what);
	CHECK(!holds(stack, n, sae.pwe + 1, 64), "%s: the element is still on the stack", what);
	uint8_t pt[65];                         /* the same for every station of the network */
	CHECK(!anx_sae_pt(pt, (const uint8_t *)"nowhere", 7, kPass, sizeof kPass - 1, nullptr, 0), "no element of the network");
	CHECK(!holds(stack, n, pt + 1, 64), "%s: the network's element is still on the stack", what);
	anx_sae_wipe(&sae);
	munmap(stack, n);
}
#endif

int main(int, char **argv)
{
	/* Everything is bound before the start: at the first call of a function the loader saves the vector registers on the stack,
	 * with what a memcpy left in them. A kext has no such loader, and its key code uses no such registers */
	if (!getenv("LD_BIND_NOW") && !setenv("LD_BIND_NOW", "1", 1)) execv("/proc/self/exe", argv);
	static Quits host;
	kitQuiet = !getenv("LOUD");
	for (int i = 0; i < 32; i++) kPmk[i] = (uint8_t)(0x91 + 7 * i);
	IOPCIDevice *pci = new IOPCIDevice;
#if defined(INTEL)
	pci = fakePci(kCards[1]);
	drv = (B *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &host);
#elif defined(MEDIATEK)
	drv = new B((IOService *)pci, pci, &host, 0x7961);
#elif defined(QUALCOMM)
	drv = new B((IOService *)pci, pci, &host);
#else
	card_begin();                           /* (without firmware the card can only fail to scan: enough here) */
	drv = new B(pci, &host, rtw89_card_find(DEVICE));
#endif
#if defined(MEDIATEK)
	drv->mcuLock = IOLockAlloc(); drv->txLock = IOSimpleLockAlloc(); drv->pnLock = IOSimpleLockAlloc(); drv->remapLock = IOSimpleLockAlloc();
#elif defined(QUALCOMM)
	drv->cardLock = IOLockAlloc();
#elif defined(REALTEK)
	drv->txLock = IOLockAlloc(); drv->pushLock = IOLockAlloc();
	drv->bss = (Bss *)calloc(kMaxScan, sizeof(Bss)); drv->cur = (Bss *)calloc(1, sizeof(Bss));
#endif
	if (!drv->evLock) drv->evLock = IOLockAlloc();
	unknown(false);
	unknown(true);
	derived();
#if defined(INTEL)
	element(0); element(1);
#endif
	/* the link of a network goes down */
	memcpy(drv->wpa.pmk, kPmk, 32); memcpy(drv->wpa.ptk, kPmk, 32); drv->wpa.ptk_set = 1; drv->linkState = kLinkUp;
	drv->setLink(kLinkDown, 3);
	CHECK(!secret(drv, sizeof *drv), "the key is still in the driver's object after the link went down");
	printf("test_secrets: %s\n", failed ? "FAILED" : "ok");
	return failed != 0;
}
