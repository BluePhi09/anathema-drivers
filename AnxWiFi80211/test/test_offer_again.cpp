// SPDX-License-Identifier: BSD-3-Clause
// see test_offer_again.sh. The kernel's side of an unload by hand is played as seen in macOS 27.3: end the objects, take the personalities
// out, look for objects that are left ("in use or retained"), else run the stop routine
#define main fw_file_main
#include "../../shared/tests/fw_file_test.cpp"
#undef main
typedef int32_t SInt32;
struct OSDictionary : OSObject { static OSDictionary *withCapacity(int) { return new OSDictionary; } void setObject(const char *, OSObject *) {} };
struct OSOrderedSet : OSArray { OSObject *getObject(unsigned i) { return v[i]; } };
static const char *gIOModuleIdentifierKey = "CFBundleIdentifier";
struct IOWorkLoop; struct Wq : OSObject { void *getThread() { return this; } }; typedef Wq IO80211WorkQueue;
static IO80211WorkQueue *anx_IO80211WorkQueue_workQueue() { return new Wq; }
static bool anxOff(const char *) { return false; }
static const char *OSKextGetCurrentIdentifier() { return "ours"; }
#define ALOG(...) ((void)0)
#define OSDynamicCast(t, o) ((t *)(o))
#define override
static std::atomic<int> buses;
struct Card;
struct Catalogue {                       // ours: in the catalogue or not. A card that is matched gets a bus object when they are
	std::mutex m; std::vector<OSObject *> in; int added = 0;
	OSOrderedSet *findDrivers(OSDictionary *, SInt32 *g) { std::lock_guard<std::mutex> l(m); *g = 1; auto *s = new OSOrderedSet; for (auto *o : in) s->setObject(o); return s; }
	bool addDrivers(OSArray *a, bool match) { here("addDrivers"); T(match, "added without a match"); std::lock_guard<std::mutex> l(m); added++; for (auto *o : a->v) { bool dup = false; for (auto *p : in) dup |= p == o; if (!dup) { o->retain(); in.push_back(o); } } return true; }
	void remove() { std::lock_guard<std::mutex> l(m); for (auto *o : in) o->release(); in.clear(); }
	unsigned count() { std::lock_guard<std::mutex> l(m); return in.size(); }
} theCatalogue, *gIOCatalogue = &theCatalogue;
struct AnxWiFiBus;
struct IOPCIDevice : IOService { std::atomic<AnxWiFiBus *> bus{nullptr}; void registerService() override; };
struct AnxWiFiBus : IOService {
	bool start(IOService *provider); void stop(IOService *provider); void free(); IOPCIDevice *pci = nullptr; IO80211WorkQueue *wq = nullptr;
	void registerService() override {} AnxWiFiBus() { buses++; } ~AnxWiFiBus() { free(); buses--; }
};
void IOPCIDevice::registerService()
{
	registered++; if (bus || !theCatalogue.count()) return;
	auto *b = new AnxWiFiBus; if (b->start(this)) bus = b; else b->release();
}
#include "offer_again.inc"

static IOPCIDevice *card, *second; static OSObject *personality[2];
static void drop() { for (auto *&p : personality) { T(p->refs == 1, "a personality is held %d times after the unload", p->refs.load()); p->release(); p = nullptr; } }
static void load() { for (auto *&p : personality) { p = new OSObject; p->retain(); std::lock_guard<std::mutex> l(theCatalogue.m); theCatalogue.in.push_back(p); } }
static void end(IOPCIDevice *c) { if (AnxWiFiBus *b = c->bus.exchange(nullptr)) { b->stop(c); b->inactive = true; b->release(); } }
/* true: accepted */
static bool byHand()
{
	end(card); end(second); theCatalogue.remove();
	if (buses) return false;
	anxFwStop(); anxForgetPersonalities(); gone = true; return true;
}
static bool back(IOPCIDevice *c) { for (int i = 0; i < 100 && !c->bus; i++) ms(5); return c->bus; }
int main()
{
	setvbuf(stdout, nullptr, _IONBF, 0); card = new IOPCIDevice; second = new IOPCIDevice;
	for (int round = 0; round < 4; round++) {
		load(); card->registerService(); if (round & 1) second->registerService();
		for (int n = 0; n < 3; n++) {
			AnxWiFiBus *b = card->bus; T(b, "no driver at the card"); if (!b) return 1; b->retain();     /* another program holds it */
			T(!byHand(), "accepted though the bus object is held"); T(!card->bus, "a driver in the middle of the unload");
			ms(20); T(!card->bus && !theCatalogue.count(), "started again before the unload can be over");
			if (n == 1) T(!byHand(), "accepted in the pause");
			T(back(card), "refused, and the card has no driver any more"); T(!(round & 1) || back(second), "refused, and the second card has no driver any more");
			T(theCatalogue.count() == 2, "%u personalities after a refused unload", theCatalogue.count()); b->release();
		}
		for (int i = 0; i < 100 && alive; i++) ms(1);
		T(byHand(), "not accepted though nobody holds anything"); registered = 0; ms(80); gone = false;  /* longer than the pause */
		T(!card->bus && !registered && !theCatalogue.count(), "back after an accepted unload"); T(!alive, "a thread is left"); T(!memory, "%d pieces of memory left", memory.load());
		T(card->refs == 1, "the card is held %d times", card->refs.load()); drop();
	}
	/* pulled out */
	load(); card->registerService(); AnxWiFiBus *b = card->bus; b->retain(); card->inactive = true; end(card); ms(80); T(!card->bus, "a driver for a card that is gone"); T(card->refs == 2, "the card that went is held"); b->release();
	anxFwStop(); anxForgetPersonalities(); theCatalogue.remove(); drop(); T(!memory, "memory left"); card->release(); second->release();
	printf("offer again: %s\n", bad ? "FAILED" : "ok"); return bad != 0;
}
